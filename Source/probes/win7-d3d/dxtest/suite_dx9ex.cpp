/*
 * suite_dx9ex.cpp - DX9Ex, cross-device OpenResource, PresentEx rects,
 * D3D10Level9 (FL 9_1 / 9_2 / 9_3 HAL vs WARP), and DXVA2/YUV NV12 probes.
 */
#include "vag_dxtest.h"
#include "shaders_dxtest.h"
#include <d3d9.h>
#include <d3d11.h>

namespace vag {
namespace {

using PFN_Direct3DCreate9Ex = HRESULT (WINAPI *)(UINT, IDirect3D9Ex **);
using PFN_D3D11CreateDevice = HRESULT (WINAPI *)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

static bool create_device9ex(IDirect3D9Ex *d3d, HWND hwnd, uint32_t w, uint32_t h, IDirect3DDevice9Ex **out) {
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    pp.BackBufferWidth = w;
    pp.BackBufferHeight = h;
    pp.hDeviceWindow = hwnd;
    HRESULT hr = d3d->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                     D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
                                     &pp, nullptr, out);
    if (FAILED(hr)) {
        hr = d3d->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                 D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
                                 &pp, nullptr, out);
    }
    return SUCCEEDED(hr) && *out != nullptr;
}

static bool flush_device9_gpu(IDirect3DDevice9Ex *dev, HRESULT *outHr = nullptr) {
    IDirect3DQuery9 *q = nullptr;
    HRESULT hr = dev->CreateQuery(D3DQUERYTYPE_EVENT, &q);
    if (SUCCEEDED(hr) && q) {
        hr = q->Issue(D3DISSUE_END);
        BOOL done = FALSE;
        if (SUCCEEDED(hr)) {
            for (int i = 0; i < 2000; ++i) {
                hr = q->GetData(&done, sizeof(done), D3DGETDATA_FLUSH);
                if (hr == S_OK) break;
                if (hr != S_FALSE) break;
                Sleep(1);
            }
        }
        q->Release();
        if (outHr) *outHr = hr;
        return hr == S_OK;
    }
    if (outHr) *outHr = hr;
    return false;
}

static bool readback_surf9(IDirect3DDevice9Ex *dev, IDirect3DSurface9 *rt, uint32_t w, uint32_t h, Image &out) {
    IDirect3DSurface9 *sys = nullptr;
    if (FAILED(dev->CreateOffscreenPlainSurface(w, h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr)))
        return false;
    HRESULT hr = dev->GetRenderTargetData(rt, sys);
    if (FAILED(hr)) { sys->Release(); return false; }
    D3DLOCKED_RECT lr = {};
    if (FAILED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) { sys->Release(); return false; }
    out = Image(w, h);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
        for (uint32_t x = 0; x < w; ++x)
            out.set(x, y, row[x * 4 + 2], row[x * 4 + 1], row[x * 4 + 0], row[x * 4 + 3]);
    }
    sys->UnlockRect();
    sys->Release();
    return true;
}

/* ----------------------------------------------------------------------------
 * Test 1: dx9ex.presentex_and_state
 * Direct3DCreate9Ex + CreateDeviceEx + Clear + PresentEx(src/dst rects) + CheckDeviceState
 * ---------------------------------------------------------------------------- */
static TestResult test_dx9ex_presentex(const TestContext &ctx) {
    const char *name = "dx9ex.presentex_and_state";
    DllGuard h9("d3d9.dll");
    if (!h9) return ctx.skip(name, "dx9ex", "NONE", "d3d9.dll missing");
    auto create9Ex = h9.sym<PFN_Direct3DCreate9Ex>("Direct3DCreate9Ex");
    if (!create9Ex) return ctx.skip(name, "dx9ex", "NONE", "Direct3DCreate9Ex not exported");

    IDirect3D9Ex *d3d = nullptr;
    HRESULT hr = create9Ex(D3D_SDK_VERSION, &d3d);
    if (FAILED(hr) || !d3d) return ctx.fail(name, "dx9ex", "NONE", fmt_str("Direct3DCreate9Ex hr=0x%08lx", (unsigned long)hr));

    HiddenWindow wnd;
    if (!wnd.create(64, 64)) { d3d->Release(); return ctx.fail(name, "dx9ex", "NONE", "CreateWindow failed"); }

    IDirect3DDevice9Ex *dev = nullptr;
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_COPY; // COPY allows PresentEx sub-rects
    pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    pp.BackBufferWidth = 64;
    pp.BackBufferHeight = 64;
    pp.hDeviceWindow = wnd.hwnd;
    hr = d3d->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, wnd.hwnd,
                             D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
                             &pp, nullptr, &dev);
    if (FAILED(hr) || !dev) {
        d3d->Release();
        return ctx.fail(name, "dx9ex", "NONE", fmt_str("CreateDeviceEx(COPY) hr=0x%08lx", (unsigned long)hr));
    }

    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 32, 160, 224), 1.0f, 0);
    RECT sr = { 0, 0, 32, 32 };
    RECT dr = { 0, 0, 32, 32 };
    HRESULT hrPres = dev->PresentEx(&sr, &dr, wnd.hwnd, nullptr, 0);
    HRESULT hrState = dev->CheckDeviceState(wnd.hwnd);

    dev->Release();
    d3d->Release();

    if (FAILED(hrPres))
        return ctx.fail(name, "dx9ex", "NONE", fmt_str("PresentEx(subrect) failed hr=0x%08lx", (unsigned long)hrPres));
    if (FAILED(hrState) && hrState != S_PRESENT_OCCLUDED)
        return ctx.fail(name, "dx9ex", "NONE", fmt_str("CheckDeviceState failed hr=0x%08lx", (unsigned long)hrState));
    return ctx.pass(name, "dx9ex", "NONE", fmt_str("PresentEx=0x%08lx CheckDeviceState=0x%08lx", (unsigned long)hrPres, (unsigned long)hrState));
}

/* ----------------------------------------------------------------------------
 * Test 2: dx9ex.shared_texture_openresource
 * Device A creates shared A8R8G8B8 RT -> fills teal (0,192,128,255) -> GPU flush.
 * Device B opens pSharedHandle -> StretchRect -> readback -> exact golden check.
 * ---------------------------------------------------------------------------- */
static TestResult test_dx9ex_shared_openresource(const TestContext &ctx) {
    const char *name = "dx9ex.shared_texture_openresource";
    DllGuard h9("d3d9.dll");
    if (!h9) return ctx.skip(name, "dx9ex", "GOLDEN", "d3d9.dll missing");
    auto create9Ex = h9.sym<PFN_Direct3DCreate9Ex>("Direct3DCreate9Ex");
    if (!create9Ex) return ctx.skip(name, "dx9ex", "GOLDEN", "Direct3DCreate9Ex missing");

    IDirect3D9Ex *d3d = nullptr;
    if (FAILED(create9Ex(D3D_SDK_VERSION, &d3d)) || !d3d)
        return ctx.fail(name, "dx9ex", "GOLDEN", "Direct3DCreate9Ex failed");

    HiddenWindow wndA, wndB;
    IDirect3DDevice9Ex *devA = nullptr, *devB = nullptr;
    if (!wndA.create(32, 32) || !wndB.create(32, 32) ||
        !create_device9ex(d3d, wndA.hwnd, 32, 32, &devA) ||
        !create_device9ex(d3d, wndB.hwnd, 32, 32, &devB)) {
        if (devA) devA->Release();
        if (devB) devB->Release();
        d3d->Release();
        return ctx.fail(name, "dx9ex", "GOLDEN", "CreateDeviceEx A/B failed");
    }

    HANDLE hShared = nullptr;
    IDirect3DTexture9 *texA = nullptr, *texB = nullptr;
    HRESULT hrA = devA->CreateTexture(32, 32, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                      D3DPOOL_DEFAULT, &texA, &hShared);
    if (FAILED(hrA) || !texA || !hShared) {
        if (texA) texA->Release();
        devA->Release(); devB->Release(); d3d->Release();
        return ctx.fail(name, "dx9ex", "GOLDEN", fmt_str("CreateTexture(shared) hr=0x%08lx handle=%p", (unsigned long)hrA, hShared));
    }

    IDirect3DSurface9 *surfA = nullptr;
    texA->GetSurfaceLevel(0, &surfA);
    HRESULT hrFill = devA->ColorFill(surfA, nullptr, D3DCOLOR_ARGB(255, 0, 192, 128));
    HRESULT hrFlush = S_OK;
    bool flushed = flush_device9_gpu(devA, &hrFlush);
    surfA->Release();
    if (FAILED(hrFill) || !flushed) {
        texA->Release(); devA->Release(); devB->Release(); d3d->Release();
        return ctx.fail(name, "dx9ex", "GOLDEN",
                        fmt_str("Device A ColorFill=0x%08lx EventQueryFlush=%d(hr=0x%08lx)",
                                (unsigned long)hrFill, flushed ? 1 : 0, (unsigned long)hrFlush));
    }

    HRESULT hrB = devB->CreateTexture(32, 32, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                      D3DPOOL_DEFAULT, &texB, &hShared);
    if (FAILED(hrB) || !texB) {
        texA->Release(); devA->Release(); devB->Release(); d3d->Release();
        return ctx.fail(name, "dx9ex", "GOLDEN", fmt_str("OpenResource(CreateTexture with hShared) hr=0x%08lx", (unsigned long)hrB));
    }

    IDirect3DSurface9 *surfB = nullptr, *localRtB = nullptr;
    texB->GetSurfaceLevel(0, &surfB);
    Image halImg;
    bool ok = false;
    if (SUCCEEDED(devB->CreateRenderTarget(32, 32, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &localRtB, nullptr))) {
        if (SUCCEEDED(devB->StretchRect(surfB, nullptr, localRtB, nullptr, D3DTEXF_POINT)))
            ok = readback_surf9(devB, localRtB, 32, 32, halImg);
        localRtB->Release();
    }
    if (!ok) ok = readback_surf9(devB, surfB, 32, 32, halImg);
    surfB->Release();

    texB->Release(); texA->Release();
    devB->Release(); devA->Release();
    d3d->Release();

    if (!ok)
        return ctx.fail(name, "dx9ex", "GOLDEN", "Device B readback of opened shared texture failed");

    Image golden(32, 32);
    golden.fill(0, 192, 128, 255);
    return ctx.check_pixels(name, "dx9ex", "GOLDEN", halImg, golden, ctx.cfg.tol);
}

/* ----------------------------------------------------------------------------
 * Test 3: dx9ex.d3d10level9_fl9x
 * Renders a triangle on D3D_FEATURE_LEVEL_9_1, 9_2, and 9_3 using Aon9+SHDR
 * shaders on BOTH HAL and WARP, stitching [FL9_1 | FL9_2 | FL9_3] into 192x64
 * for live HAL-vs-WARP pixel diff.
 * ---------------------------------------------------------------------------- */
static bool render_fl9_one(PFN_D3D11CreateDevice create11, D3D_DRIVER_TYPE dt,
                           D3D_FEATURE_LEVEL reqFl, Image &out, Str &err) {
    ID3D11Device *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    D3D_FEATURE_LEVEL gotFl = D3D_FEATURE_LEVEL_9_1;
    HRESULT hr = create11(nullptr, dt, nullptr, 0, &reqFl, 1, D3D11_SDK_VERSION, &dev, &gotFl, &ctx);
    if (FAILED(hr) || !dev || !ctx) {
        err = fmt_str("D3D11CreateDevice(dt=%d, fl=0x%x) hr=0x%08lx", (int)dt, (unsigned)reqFl, (unsigned long)hr);
        return false;
    }

    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11InputLayout *il = nullptr;
    ID3D11Texture2D *rt = nullptr, *stg = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    ID3D11Buffer *vb = nullptr;
    bool ok = false;

    do {
        hr = dev->CreateVertexShader(kDXBC_VS_9_1_Pass, sizeof(kDXBC_VS_9_1_Pass), nullptr, &vs);
        if (FAILED(hr)) { err = fmt_str("CreateVS(fl9) hr=0x%08lx", (unsigned long)hr); break; }
        hr = dev->CreatePixelShader(kDXBC_PS_9_1_Solid, sizeof(kDXBC_PS_9_1_Solid), nullptr, &ps);
        if (FAILED(hr)) { err = fmt_str("CreatePS(fl9) hr=0x%08lx", (unsigned long)hr); break; }
        D3D11_INPUT_ELEMENT_DESC ied = { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
        hr = dev->CreateInputLayout(&ied, 1, kDXBC_VS_9_1_Pass, sizeof(kDXBC_VS_9_1_Pass), &il);
        if (FAILED(hr)) { err = fmt_str("CreateInputLayout(fl9) hr=0x%08lx", (unsigned long)hr); break; }

        D3D11_TEXTURE2D_DESC td = {};
        td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &rt)) ||
            FAILED(dev->CreateRenderTargetView(rt, nullptr, &rtv))) { err = "CreateRT failed"; break; }

        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &stg))) { err = "CreateStaging failed"; break; }

        const float tri[3 * 4] = {
             0.0f,  0.75f, 0.5f, 1.0f,
             0.75f,-0.75f, 0.5f, 1.0f,
            -0.75f,-0.75f, 0.5f, 1.0f,
        };
        D3D11_BUFFER_DESC vbd = {};
        vbd.ByteWidth = sizeof(tri); vbd.Usage = D3D11_USAGE_IMMUTABLE; vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vsd = { tri, 0, 0 };
        if (FAILED(dev->CreateBuffer(&vbd, &vsd, &vb))) { err = "CreateVB failed"; break; }

        float clr[4] = { 16.0f/255.0f, 32.0f/255.0f, 48.0f/255.0f, 1.0f };
        ctx->ClearRenderTargetView(rtv, clr);
        D3D11_VIEWPORT vp = { 0, 0, 64, 64, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        UINT stride = 16, off = 0;
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->Draw(3, 0);
        ctx->CopyResource(stg, rt);
        ctx->Flush();

        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) { err = "Map staging failed"; break; }
        out = Image(64, 64);
        for (uint32_t y = 0; y < 64; ++y)
            memcpy(out.px(0, y), (const uint8_t *)m.pData + (size_t)y * m.RowPitch, 64 * 4);
        ctx->Unmap(stg, 0);
        ok = true;
    } while (false);

    if (vb) vb->Release();
    if (stg) stg->Release();
    if (rtv) rtv->Release();
    if (rt) rt->Release();
    if (il) il->Release();
    if (ps) ps->Release();
    if (vs) vs->Release();
    ctx->Release();
    dev->Release();
    return ok;
}

static TestResult test_dx9ex_d3d10level9(const TestContext &ctx) {
    const char *name = "dx9ex.d3d10level9_fl9x";
    DllGuard h11("d3d11.dll");
    if (!h11) return ctx.skip(name, "dx9ex", "WARP", "d3d11.dll missing");
    auto create11 = h11.sym<PFN_D3D11CreateDevice>("D3D11CreateDevice");
    if (!create11) return ctx.skip(name, "dx9ex", "WARP", "D3D11CreateDevice missing");

    static const D3D_FEATURE_LEVEL kFls[3] = {
        D3D_FEATURE_LEVEL_9_1, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_3
    };
    Image halAll(192, 64), warpAll(192, 64);
    for (int i = 0; i < 3; ++i) {
        Image hImg, wImg;
        Str err;
        if (!render_fl9_one(create11, D3D_DRIVER_TYPE_HARDWARE, kFls[i], hImg, err))
            return ctx.fail(name, "dx9ex", "WARP", fmt_str("HAL fl=0x%x: %s", (unsigned)kFls[i], err.c_str()));
        if (!render_fl9_one(create11, D3D_DRIVER_TYPE_WARP, kFls[i], wImg, err))
            return ctx.skip(name, "dx9ex", "WARP", fmt_str("WARP fl=0x%x unavailable: %s", (unsigned)kFls[i], err.c_str()));
        for (uint32_t y = 0; y < 64; ++y) {
            memcpy(halAll.px((uint32_t)(i * 64), y),  hImg.px(0, y), 64 * 4);
            memcpy(warpAll.px((uint32_t)(i * 64), y), wImg.px(0, y), 64 * 4);
        }
    }
    return ctx.check_pixels(name, "dx9ex", "WARP", halAll, warpAll, ctx.cfg.tol);
}

/* ----------------------------------------------------------------------------
 * Test 4: dx9ex.dxva2_nv12_probe
 * Probes NV12 surface support + StretchRect NV12->A8R8G8B8 conversion:
 *   Top half    : BT.601 studio red (Y=81, U=90, V=240) -> high R, low G/B
 *   Bottom half : neutral bright gray (Y=200, U=128, V=128) -> balanced gray
 * ---------------------------------------------------------------------------- */
static TestResult test_dx9ex_nv12_probe(const TestContext &ctx) {
    const char *name = "dx9ex.dxva2_nv12_probe";
    DllGuard h9("d3d9.dll");
    if (!h9) return ctx.skip(name, "dx9ex", "GOLDEN", "d3d9.dll missing");
    auto create9Ex = h9.sym<PFN_Direct3DCreate9Ex>("Direct3DCreate9Ex");
    if (!create9Ex) return ctx.skip(name, "dx9ex", "GOLDEN", "Direct3DCreate9Ex missing");

    IDirect3D9Ex *d3d = nullptr;
    if (FAILED(create9Ex(D3D_SDK_VERSION, &d3d)) || !d3d)
        return ctx.fail(name, "dx9ex", "GOLDEN", "Direct3DCreate9Ex failed");

    const D3DFORMAT kFmtNV12 = (D3DFORMAT)MAKEFOURCC('N', 'V', '1', '2');
    HRESULT hrFmt = d3d->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                                           0, D3DRTYPE_SURFACE, kFmtNV12);
    HRESULT hrConv = d3d->CheckDeviceFormatConversion(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL,
                                                      kFmtNV12, D3DFMT_A8R8G8B8);
    if (FAILED(hrFmt) || FAILED(hrConv)) {
        d3d->Release();
        return ctx.fail(name, "dx9ex", "GOLDEN",
                        fmt_str("NV12 caps unsupported: CheckDeviceFormat=0x%08lx CheckConv=0x%08lx",
                                (unsigned long)hrFmt, (unsigned long)hrConv));
    }

    HiddenWindow wnd;
    IDirect3DDevice9Ex *dev = nullptr;
    if (!wnd.create(64, 64) || !create_device9ex(d3d, wnd.hwnd, 64, 64, &dev)) {
        d3d->Release();
        return ctx.fail(name, "dx9ex", "GOLDEN", "CreateDeviceEx failed");
    }

    IDirect3DSurface9 *nv12 = nullptr, *rt = nullptr;
    HRESULT hrS = dev->CreateOffscreenPlainSurface(64, 64, kFmtNV12, D3DPOOL_DEFAULT, &nv12, nullptr);
    HRESULT hrR = dev->CreateRenderTarget(64, 64, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr);
    if (FAILED(hrS) || !nv12 || FAILED(hrR) || !rt) {
        if (nv12) nv12->Release();
        if (rt) rt->Release();
        dev->Release(); d3d->Release();
        return ctx.fail(name, "dx9ex", "GOLDEN", fmt_str("Create NV12/RT failed hrS=0x%08lx hrR=0x%08lx", (unsigned long)hrS, (unsigned long)hrR));
    }

    D3DLOCKED_RECT lr = {};
    if (FAILED(nv12->LockRect(&lr, nullptr, 0))) {
        nv12->Release(); rt->Release(); dev->Release(); d3d->Release();
        return ctx.fail(name, "dx9ex", "GOLDEN", "NV12 LockRect failed");
    }
    uint8_t *base = (uint8_t *)lr.pBits;
    // Y plane: 64 rows
    for (int y = 0; y < 64; ++y)
        memset(base + (size_t)y * lr.Pitch, (y < 32) ? 81 : 200, 64);
    // Interleaved UV plane: 32 rows immediately after Y plane
    uint8_t *uvBase = base + (size_t)64 * lr.Pitch;
    for (int y = 0; y < 32; ++y) {
        uint8_t *row = uvBase + (size_t)y * lr.Pitch;
        uint8_t u = (y < 16) ? 90 : 128;
        uint8_t v = (y < 16) ? 240 : 128;
        for (int x = 0; x < 64; x += 2) { row[x] = u; row[x + 1] = v; }
    }
    nv12->UnlockRect();

    HRESULT hrBlt = dev->StretchRect(nv12, nullptr, rt, nullptr, D3DTEXF_POINT);
    Image img;
    bool rbOk = SUCCEEDED(hrBlt) && readback_surf9(dev, rt, 64, 64, img);
    nv12->Release(); rt->Release(); dev->Release(); d3d->Release();

    if (!rbOk)
        return ctx.fail(name, "dx9ex", "GOLDEN", fmt_str("StretchRect(NV12->ARGB) failed hr=0x%08lx", (unsigned long)hrBlt));

    const uint8_t *topPx = img.px(32, 16);
    const uint8_t *botPx = img.px(32, 48);
    bool topRedOk  = (topPx[0] >= 190 && topPx[1] <= 60 && topPx[2] <= 60);
    bool botGrayOk = (botPx[0] >= 180 && botPx[0] <= 245 &&
                      abs((int)botPx[0] - (int)botPx[1]) <= 12 &&
                      abs((int)botPx[0] - (int)botPx[2]) <= 12);
    if (!topRedOk || !botGrayOk) {
        Image expected(64, 64);
        expected.fill_rect(0,  0, 64, 32, 240,  16,  16, 255);
        expected.fill_rect(0, 32, 64, 64, 214, 214, 214, 255);
        TestResult r = ctx.check_pixels(name, "dx9ex", "GOLDEN", img, expected, 32);
        r.status = TestStatus::FAIL;
        r.detail = fmt_str("NV12 conversion bad: top=(%u,%u,%u) [expect red], bot=(%u,%u,%u) [expect gray]",
                           topPx[0], topPx[1], topPx[2], botPx[0], botPx[1], botPx[2]);
        return r;
    }

    TestResult r = ctx.pass(name, "dx9ex", "GOLDEN",
                            fmt_str("NV12->ARGB OK top=(%u,%u,%u) bot=(%u,%u,%u)",
                                    topPx[0], topPx[1], topPx[2], botPx[0], botPx[1], botPx[2]));
    r.hal_crc = img.crc32();
    r.ref_crc = r.hal_crc;
    r.has_crc = true;
    return r;
}

} // namespace

void register_dx9ex_tests(Vec<TestCase> &out) {
    out.push_back({ "dx9ex.presentex_and_state",         "dx9ex", test_dx9ex_presentex });
    out.push_back({ "dx9ex.shared_texture_openresource", "dx9ex", test_dx9ex_shared_openresource });
    out.push_back({ "dx9ex.d3d10level9_fl9x",            "dx9ex", test_dx9ex_d3d10level9 });
    out.push_back({ "dx9ex.dxva2_nv12_probe",            "dx9ex", test_dx9ex_nv12_probe });
}

} // namespace vag
