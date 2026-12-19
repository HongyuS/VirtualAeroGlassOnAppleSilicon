/*
 * suite_dx8.cpp - Legacy Direct3D 8 (x86-only) pixel-differential tests:
 *   1. dx8.xyzrhw_and_tl        (XYZRHW + 3D FF T&L draw + CopyRects readback)
 *   2. dx8.tss_modulate_managed (D3DPOOL_MANAGED texture + TSS MODULATE)
 *   3. dx8.stateblock_copyrects (StateBlock apply + TFACTOR + partial CopyRects)
 */
#include "vag_dxtest.h"

#ifndef _WIN64
#include "d3d8_min.h"

namespace vag {
namespace {

using PFN_Direct3DCreate8 = IDirect3D8 *(WINAPI *)(UINT);

struct D3D8Env {
    HMODULE     hD3D8 = nullptr;
    HMODULE     hRef  = nullptr;
    IDirect3D8 *d3d   = nullptr;
    HiddenWindow wnd;
    D3DFORMAT   backFmt = D3DFMT_X8R8G8B8;
    bool        refLoaded = false;

    bool init() {
        hD3D8 = LoadLibraryA("d3d8.dll");
        if (!hD3D8) return false;
        auto create8 = (PFN_Direct3DCreate8)(void *)GetProcAddress(hD3D8, "Direct3DCreate8");
        if (!create8) return false;
        d3d = create8(D3D_SDK_VERSION);
        if (!d3d) return false;
        if (!wnd.create(64, 64)) return false;

        D3DDISPLAYMODE dm = {};
        if (SUCCEEDED(d3d->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &dm)))
            backFmt = dm.Format;

        hRef = LoadLibraryA("C:\\vag\\ref\\d3dref8.dll");
        if (!hRef) hRef = LoadLibraryA("d3dref8.dll");
        refLoaded = (hRef != nullptr);
        return true;
    }

    IDirect3DDevice8 *create_device(D3DDEVTYPE dt, uint32_t w = 64, uint32_t h = 64) {
        if (!d3d) return nullptr;
        D3DPRESENT_PARAMETERS pp = {};
        pp.Windowed = TRUE;
        pp.SwapEffect = D3DSWAPEFFECT_COPY;
        pp.BackBufferFormat = backFmt;
        pp.BackBufferWidth = w;
        pp.BackBufferHeight = h;
        pp.hDeviceWindow = wnd.hwnd;
        DWORD flags = (dt == D3DDEVTYPE_REF)
            ? D3DCREATE_SOFTWARE_VERTEXPROCESSING
            : (D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE);
        IDirect3DDevice8 *dev = nullptr;
        HRESULT hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, dt, wnd.hwnd, flags, &pp, &dev);
        if (FAILED(hr) && dt == D3DDEVTYPE_HAL) {
            hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, dt, wnd.hwnd,
                                   D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev);
        }
        return SUCCEEDED(hr) ? dev : nullptr;
    }

    ~D3D8Env() {
        if (d3d) d3d->Release();
        if (hRef) FreeLibrary(hRef);
        if (hD3D8) FreeLibrary(hD3D8);
    }
};

static bool readback_backbuf8(IDirect3DDevice8 *dev, D3DFORMAT fmt, uint32_t w, uint32_t h, Image &out) {
    if (fmt != D3DFMT_A8R8G8B8 && fmt != D3DFMT_X8R8G8B8)
        return false;
    IDirect3DSurface8 *bb = nullptr, *sys = nullptr;
    if (FAILED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb)
        return false;
    if (FAILED(dev->CreateImageSurface(w, h, fmt, &sys)) || !sys) {
        bb->Release(); return false;
    }
    HRESULT hr = dev->CopyRects(bb, nullptr, 0, sys, nullptr);
    bb->Release();
    if (FAILED(hr)) { sys->Release(); return false; }

    D3DLOCKED_RECT lr = {};
    if (FAILED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) { sys->Release(); return false; }
    out = Image(w, h);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = (const uint8_t *)lr.pBits + (size_t)y * lr.Pitch;
        for (uint32_t x = 0; x < w; ++x)
            out.set(x, y, row[x * 4 + 2], row[x * 4 + 1], row[x * 4 + 0], 255);
    }
    sys->UnlockRect();
    sys->Release();
    return true;
}

static void setup_base8(IDirect3DDevice8 *dev, uint32_t w, uint32_t h) {
    D3DVIEWPORT8 vp = { 0, 0, w, h, 0.0f, 1.0f };
    dev->SetViewport(&vp);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    D3DMATRIX id = {};
    id._11 = id._22 = id._33 = id._44 = 1.0f;
    dev->SetTransform(D3DTS_WORLD, &id);
    dev->SetTransform(D3DTS_VIEW, &id);
    dev->SetTransform(D3DTS_PROJECTION, &id);
    dev->SetTexture(0, nullptr);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
}

using RenderFn8 = bool (*)(IDirect3DDevice8 *dev, D3DFORMAT fmt, uint32_t w, uint32_t h, Image &out);

static TestResult run_dx8_test(const TestContext &ctx, const char *name,
                               RenderFn8 fn, const Image &golden, uint32_t tol) {
    D3D8Env env;
    if (!env.init())
        return ctx.skip(name, "dx8", "NONE", "d3d8.dll unavailable");
    if (env.backFmt != D3DFMT_A8R8G8B8 && env.backFmt != D3DFMT_X8R8G8B8)
        return ctx.skip(name, "dx8", "NONE", fmt_str("unsupported desktop format %u (need 32-bit)", (unsigned)env.backFmt));

    IDirect3DDevice8 *hal = env.create_device(D3DDEVTYPE_HAL, 64, 64);
    if (!hal) return ctx.fail(name, "dx8", "NONE", "CreateDevice(D3D8 HAL) failed");
    Image halImg;
    bool halOk = fn(hal, env.backFmt, 64, 64, halImg);
    hal->Release();
    if (!halOk) return ctx.fail(name, "dx8", "NONE", "HAL render/CopyRects readback failed");

    if (env.refLoaded) {
        IDirect3DDevice8 *ref = env.create_device(D3DDEVTYPE_REF, 64, 64);
        if (ref) {
            Image refImg;
            bool refOk = fn(ref, env.backFmt, 64, 64, refImg);
            ref->Release();
            if (refOk)
                return ctx.check_pixels(name, "dx8", "REF", halImg, refImg, tol);
        }
    }
    return ctx.check_pixels(name, "dx8", "GOLDEN", halImg, golden, tol);
}

/* 1) XYZRHW (left [8..23] green) + 3D FF T&L (right [40..55] cyan via scale matrix) */
static bool render_dx8_xyzrhw_tl(IDirect3DDevice8 *dev, D3DFORMAT fmt, uint32_t w, uint32_t h, Image &out) {
    setup_base8(dev, w, h);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(32, 16, 48), 1.0f, 0);
    dev->BeginScene();

    struct V2D { float x, y, z, rhw; D3DCOLOR c; };
    V2D q2d[4] = {
        {  7.5f,  7.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        { 23.5f,  7.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        {  7.5f, 23.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        { 23.5f, 23.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
    };
    dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q2d, sizeof(V2D));

    // 3D FF T&L: translate right half via World matrix (maps [-0.25..0.25] -> [0.25..0.75] NDC = [40..55] px)
    D3DMATRIX wm = {};
    wm._11 = 1.0f; wm._22 = 1.0f; wm._33 = 1.0f; wm._44 = 1.0f;
    wm._41 = 0.5f - (0.5f / 32.0f); // center at 47.5 px -> [39.5..55.5]
    wm._42 = 0.5f + (0.5f / 32.0f); // center at 15.5 px -> [7.5..23.5]
    dev->SetTransform(D3DTS_WORLD, &wm);

    struct V3D { float x, y, z; D3DCOLOR c; };
    const float hw = 0.25f;
    V3D q3d[4] = {
        { -hw,  hw, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
        {  hw,  hw, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
        { -hw, -hw, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
        {  hw, -hw, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
    };
    dev->SetVertexShader(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q3d, sizeof(V3D));

    dev->EndScene();
    return readback_backbuf8(dev, fmt, w, h, out);
}

static TestResult test_dx8_xyzrhw_tl(const TestContext &ctx) {
    Image golden(64, 64);
    golden.fill(32, 16, 48, 255);
    golden.fill_rect( 8, 8, 24, 24, 0, 255,   0, 255);
    golden.fill_rect(40, 8, 56, 24, 0, 255, 255, 255);
    return run_dx8_test(ctx, "dx8.xyzrhw_and_tl", render_dx8_xyzrhw_tl, golden, ctx.cfg.tol);
}

/* 2) D3DPOOL_MANAGED texture (128,255,64) * diffuse (255,128,255) via D3DTOP_MODULATE -> (128,128,64) */
static bool render_dx8_tss_modulate(IDirect3DDevice8 *dev, D3DFORMAT fmt, uint32_t w, uint32_t h, Image &out) {
    IDirect3DTexture8 *tex = nullptr;
    if (FAILED(dev->CreateTexture(16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) || !tex)
        return false;
    D3DLOCKED_RECT lr = {};
    if (SUCCEEDED(tex->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < 16; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
            for (int x = 0; x < 16; ++x) row[x] = D3DCOLOR_ARGB(255, 128, 255, 64);
        }
        tex->UnlockRect(0);
    }

    setup_base8(dev, w, h);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
    dev->SetTexture(0, tex);
    dev->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTEXF_POINT);
    dev->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTEXF_POINT);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);

    struct V2DUv { float x, y, z, rhw; D3DCOLOR c; float u, v; };
    V2DUv q[4] = {
        {  7.5f,  7.5f, 0.5f, 1.0f, D3DCOLOR_ARGB(255, 255, 128, 255), 0.0f, 0.0f },
        { 55.5f,  7.5f, 0.5f, 1.0f, D3DCOLOR_ARGB(255, 255, 128, 255), 1.0f, 0.0f },
        {  7.5f, 55.5f, 0.5f, 1.0f, D3DCOLOR_ARGB(255, 255, 128, 255), 0.0f, 1.0f },
        { 55.5f, 55.5f, 0.5f, 1.0f, D3DCOLOR_ARGB(255, 255, 128, 255), 1.0f, 1.0f },
    };
    dev->BeginScene();
    dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V2DUv));
    dev->EndScene();

    bool ok = readback_backbuf8(dev, fmt, w, h, out);
    tex->Release();
    return ok;
}

static TestResult test_dx8_tss_modulate(const TestContext &ctx) {
    Image golden(64, 64);
    golden.fill(0, 0, 0, 255);
    golden.fill_rect(8, 8, 56, 56, 128, 128, 64, 255);
    return run_dx8_test(ctx, "dx8.tss_modulate_managed", render_dx8_tss_modulate, golden, ctx.cfg.tol);
}

/* 3) StateBlock recording TFACTOR + D3DTA_TFACTOR, then sub-rect CopyRects into backbuffer */
static bool render_dx8_stateblock_copyrects(IDirect3DDevice8 *dev, D3DFORMAT fmt, uint32_t w, uint32_t h, Image &out) {
    setup_base8(dev, w, h);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(20, 20, 20), 1.0f, 0);

    DWORD sb = 0;
    if (FAILED(dev->BeginStateBlock())) return false;
    dev->SetRenderState(D3DRS_TEXTUREFACTOR, D3DCOLOR_ARGB(255, 240, 128, 32));
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
    if (FAILED(dev->EndStateBlock(&sb)) || !sb) return false;

    // Clobber state before applying StateBlock to prove ApplyStateBlock restores it
    dev->SetRenderState(D3DRS_TEXTUREFACTOR, D3DCOLOR_ARGB(255, 0, 0, 0));
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    dev->ApplyStateBlock(sb);
    dev->DeleteStateBlock(sb);

    struct V2D { float x, y, z, rhw; D3DCOLOR c; };
    V2D q[4] = {
        {  7.5f,  7.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 0, 255) },
        { 31.5f,  7.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 0, 255) },
        {  7.5f, 31.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 0, 255) },
        { 31.5f, 31.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 0, 255) },
    };
    dev->BeginScene();
    dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V2D));
    dev->EndScene();

    // Also test sub-rect CopyRects from [8..32)x[8..32) to [36..60)x[36..60) on backbuffer
    IDirect3DSurface8 *bb = nullptr;
    if (SUCCEEDED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
        RECT srcR = { 8, 8, 32, 32 };
        POINT dstP = { 36, 36 };
        dev->CopyRects(bb, &srcR, 1, bb, &dstP);
        bb->Release();
    }
    return readback_backbuf8(dev, fmt, w, h, out);
}

static TestResult test_dx8_stateblock_copyrects(const TestContext &ctx) {
    Image golden(64, 64);
    golden.fill(20, 20, 20, 255);
    golden.fill_rect( 8,  8, 32, 32, 240, 128, 32, 255);
    golden.fill_rect(36, 36, 60, 60, 240, 128, 32, 255);
    return run_dx8_test(ctx, "dx8.stateblock_copyrects", render_dx8_stateblock_copyrects, golden, ctx.cfg.tol);
}

} // namespace

void register_dx8_tests(Vec<TestCase> &out) {
    out.push_back({ "dx8.xyzrhw_and_tl",         "dx8", test_dx8_xyzrhw_tl });
    out.push_back({ "dx8.tss_modulate_managed",  "dx8", test_dx8_tss_modulate });
    out.push_back({ "dx8.stateblock_copyrects",  "dx8", test_dx8_stateblock_copyrects });
}

} // namespace vag

#else /* _WIN64: D3D8 is x86-only */
namespace vag {
void register_dx8_tests(Vec<TestCase> &) {}
}
#endif
