/*
 * suite_dx9_align.cpp - The 6 audit-derived DX9 pixel-alignment & state micro-tests:
 *   1. dx9_align.ff_vs_halfpixel
 *   2. dx9_align.vs_alignment_parity
 *   3. dx9_align.border_sampler_right_edge
 *   4. dx9_align.tss_tex_transform_and_const
 *   5. dx9_align.vpos_center
 *   6. dx9_align.partial_texblt_and_x8r8g8b8
 *
 * Oracle: tries live D3DDEVTYPE_REF (via --ref-dll or C:\vag\ref\d3dref9.dll or
 * d3dref9.dll on PATH) -> [ORACLE=REF]; automatically degrades to exact analytical
 * pixel expectations -> [ORACLE=GOLDEN] when d3dref9.dll is absent.
 *
 * Note on Win7 WDDM d3d9.dll: when a UMD advertises SM 2.0+, stock Win7/Vista
 * d3d9.dll enables its built-in Fixed-Function -> SM 2.0 VS/PS converter by
 * default (even overriding D3DCREATE_PUREDEVICE). On stock Win7, non-POSITIONT
 * FF draws arrive at the UMD as runtime-synthesized vs_2_0/ps_2_0 shaders
 * (fl(ff=0/0)), while POSITIONT (XYZRHW) still hits tritonDDI9_ff.c directly.
 * These tests still validate end-to-end pixel alignment on Win7 and directly
 * catch tritonDDI9_ff.c / tr9_SetTextureStageState bugs whenever the FF
 * converter is bypassed (e.g. D3D8, Wine, or non-converter paths).
 */
#include "vag_dxtest.h"
#include "shaders_dxtest.h"
#include <d3d9.h>

namespace vag {
namespace {

using PFN_Direct3DCreate9 = IDirect3D9 *(WINAPI *)(UINT);

struct D3D9Env {
    HMODULE     hD3D9 = nullptr;
    HMODULE     hRef  = nullptr;
    IDirect3D9 *d3d   = nullptr;
    HiddenWindow wnd;
    bool        refLoaded = false;

    bool init(const TestConfig &cfg) {
        hD3D9 = LoadLibraryA("d3d9.dll");
        if (!hD3D9) return false;
        auto create9 = (PFN_Direct3DCreate9)(void *)GetProcAddress(hD3D9, "Direct3DCreate9");
        if (!create9) return false;
        d3d = create9(D3D_SDK_VERSION);
        if (!d3d) return false;
        if (!wnd.create(64, 64)) return false;

        // Pre-load optional d3dref9.dll so D3DDEVTYPE_REF resolves inside d3d9.dll
        if (!cfg.ref_dll.empty())
            hRef = LoadLibraryA(cfg.ref_dll.c_str());
        if (!hRef)
            hRef = LoadLibraryA("C:\\vag\\ref\\d3dref9.dll");
        if (!hRef)
            hRef = LoadLibraryA("d3dref9.dll");
        refLoaded = (hRef != nullptr);
        return true;
    }

    IDirect3DDevice9 *create_device(D3DDEVTYPE devType, uint32_t w = 64, uint32_t h = 64) {
        if (!d3d) return nullptr;
        D3DPRESENT_PARAMETERS pp = {};
        pp.Windowed = TRUE;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp.BackBufferFormat = D3DFMT_A8R8G8B8;
        pp.BackBufferWidth = w;
        pp.BackBufferHeight = h;
        pp.hDeviceWindow = wnd.hwnd;

        DWORD flags = (devType == D3DDEVTYPE_REF)
            ? (D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE)
            : (D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE);
        IDirect3DDevice9 *dev = nullptr;
        HRESULT hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, devType, wnd.hwnd, flags, &pp, &dev);
        if (FAILED(hr) && devType == D3DDEVTYPE_HAL) {
            hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, devType, wnd.hwnd,
                                   D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, &dev);
        }
        return SUCCEEDED(hr) ? dev : nullptr;
    }

    ~D3D9Env() {
        if (d3d) d3d->Release();
        if (hRef) FreeLibrary(hRef);
        if (hD3D9) FreeLibrary(hD3D9);
    }
};

static bool readback_rt9(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, uint32_t w, uint32_t h, Image &out) {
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
        for (uint32_t x = 0; x < w; ++x) {
            // D3DFMT_A8R8G8B8 memory layout is B, G, R, A
            out.set(x, y, row[x * 4 + 2], row[x * 4 + 1], row[x * 4 + 0], row[x * 4 + 3]);
        }
    }
    sys->UnlockRect();
    sys->Release();
    return true;
}

static void setup_base_state9(IDirect3DDevice9 *dev, uint32_t w, uint32_t h) {
    D3DVIEWPORT9 vp = { 0, 0, w, h, 0.0f, 1.0f };
    dev->SetViewport(&vp);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
    dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    D3DMATRIX id = {};
    id._11 = id._22 = id._33 = id._44 = 1.0f;
    dev->SetTransform(D3DTS_WORLD, &id);
    dev->SetTransform(D3DTS_VIEW, &id);
    dev->SetTransform(D3DTS_PROJECTION, &id);
    dev->SetVertexShader(nullptr);
    dev->SetPixelShader(nullptr);
    dev->SetTexture(0, nullptr);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
}

static inline float px_to_ndc_x(float px, float w) { return (2.0f * px) / w - 1.0f; }
static inline float px_to_ndc_y(float py, float h) { return 1.0f - (2.0f * py) / h; }

struct VtxPosCol { float x, y, z; D3DCOLOR color; };
struct VtxPosTCol { float x, y, z, rhw; D3DCOLOR color; };
struct VtxPosUvCol { float x, y, z; D3DCOLOR color; float u, v; };
struct VtxProg { float x, y, z, w; float u, v; D3DCOLOR color; };

using RenderFn9 = bool (*)(IDirect3DDevice9 *dev, uint32_t w, uint32_t h, Image &out);

static TestResult run_dx9_test(const TestContext &ctx, const char *name,
                               uint32_t w, uint32_t h,
                               RenderFn9 renderFn, const Image &golden,
                               uint32_t tol, bool checkAlpha = false) {
    D3D9Env env;
    if (!env.init(ctx.cfg))
        return ctx.skip(name, "dx9", "NONE", "d3d9.dll unavailable or Direct3DCreate9 failed");

    IDirect3DDevice9 *halDev = env.create_device(D3DDEVTYPE_HAL, w, h);
    if (!halDev)
        return ctx.fail(name, "dx9", "NONE", "CreateDevice(D3DDEVTYPE_HAL) failed");

    Image halImg;
    bool halOk = renderFn(halDev, w, h, halImg);
    halDev->Release();
    if (!halOk)
        return ctx.fail(name, "dx9", "NONE", "HAL render/readback failed");

    // Try live D3DDEVTYPE_REF oracle if d3dref9.dll is present
    if (env.refLoaded) {
        IDirect3DDevice9 *refDev = env.create_device(D3DDEVTYPE_REF, w, h);
        if (refDev) {
            Image refImg;
            bool refOk = renderFn(refDev, w, h, refImg);
            refDev->Release();
            if (refOk)
                return ctx.check_pixels(name, "dx9", "REF", halImg, refImg, tol, checkAlpha);
        }
    }

    return ctx.check_pixels(name, "dx9", "GOLDEN", halImg, golden, tol, checkAlpha);
}

/* ----------------------------------------------------------------------------
 * Test 1: dx9_align.ff_vs_halfpixel
 * Non-POSITIONT FF VS quad spanning D3D9 edges [7.5, 23.5] x [7.5, 23.5]
 * must cover exact pixel centers [8..23] x [8..23].
 * Catches tritonDDI9_ff.c:108-113 inverted sign (-1/vpW, +1/vpH) immediately!
 * ---------------------------------------------------------------------------- */
static bool render_ff_vs_halfpixel(IDirect3DDevice9 *dev, uint32_t w, uint32_t h, Image &out) {
    IDirect3DSurface9 *rt = nullptr;
    if (FAILED(dev->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr)))
        return false;
    dev->SetRenderTarget(0, rt);
    setup_base_state9(dev, w, h);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 255, 0, 0), 1.0f, 0);

    float x0 = px_to_ndc_x(7.5f, (float)w), x1 = px_to_ndc_x(23.5f, (float)w);
    float y0 = px_to_ndc_y(7.5f, (float)h), y1 = px_to_ndc_y(23.5f, (float)h);
    VtxPosCol quad[4] = {
        { x0, y0, 0.5f, 0xFFFFFFFFu },
        { x1, y0, 0.5f, 0xFFFFFFFFu },
        { x0, y1, 0.5f, 0xFFFFFFFFu },
        { x1, y1, 0.5f, 0xFFFFFFFFu },
    };
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(VtxPosCol));
    dev->EndScene();

    bool ok = readback_rt9(dev, rt, w, h, out);
    rt->Release();
    return ok;
}

static TestResult test_ff_vs_halfpixel(const TestContext &ctx) {
    Image golden(64, 64);
    golden.fill(255, 0, 0, 255);
    golden.fill_rect(8, 8, 24, 24, 255, 255, 255, 255);
    return run_dx9_test(ctx, "dx9_align.ff_vs_halfpixel", 64, 64, render_ff_vs_halfpixel, golden, 0);
}

/* ----------------------------------------------------------------------------
 * Test 2: dx9_align.vs_alignment_parity
 * Draws 3 16x16 quads clipped to their exact scissor rects:
 *   Left  [4..19]x[8..23]:  POSITIONT (green)
 *   Mid   [24..39]x[8..23]: vs_2_0 + ps_2_0 (blue)
 *   Right [44..59]x[8..23]: non-POSITIONT FF VS (white)
 * Under buggy tritonDDI9_ff.c:108-113, Left & Mid pass cleanly while Right
 * shifts (-1,-1) leaving a 1px red right/bottom edge inside the scissor rect!
 * ---------------------------------------------------------------------------- */
static bool render_vs_alignment_parity(IDirect3DDevice9 *dev, uint32_t w, uint32_t h, Image &out) {
    IDirect3DSurface9 *rt = nullptr;
    if (FAILED(dev->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr)))
        return false;
    dev->SetRenderTarget(0, rt);
    setup_base_state9(dev, w, h);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 255, 0, 0), 1.0f, 0);

    IDirect3DVertexShader9 *vs = nullptr;
    IDirect3DPixelShader9 *ps = nullptr;
    IDirect3DVertexDeclaration9 *decl = nullptr;
    D3DVERTEXELEMENT9 elems[] = {
        { 0,  0, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 16, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        { 0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    0 },
        D3DDECL_END()
    };
    if (FAILED(dev->CreateVertexShader((const DWORD *)kD3D9_VS20_PosUvCol, &vs)) ||
        FAILED(dev->CreatePixelShader((const DWORD *)kD3D9_PS20_Color, &ps)) ||
        FAILED(dev->CreateVertexDeclaration(elems, &decl))) {
        if (vs) vs->Release();
        if (ps) ps->Release();
        if (decl) decl->Release();
        rt->Release();
        return false;
    }

    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    dev->BeginScene();

    // 1) POSITIONT -> [4..19] x [8..23] (green)
    {
        RECT sc = { 4, 8, 20, 24 };
        dev->SetScissorRect(&sc);
        VtxPosTCol q[4] = {
            {  3.5f,  7.5f, 0.5f, 1.0f, D3DCOLOR_ARGB(255, 0, 255, 0) },
            { 19.5f,  7.5f, 0.5f, 1.0f, D3DCOLOR_ARGB(255, 0, 255, 0) },
            {  3.5f, 23.5f, 0.5f, 1.0f, D3DCOLOR_ARGB(255, 0, 255, 0) },
            { 19.5f, 23.5f, 0.5f, 1.0f, D3DCOLOR_ARGB(255, 0, 255, 0) },
        };
        dev->SetVertexShader(nullptr);
        dev->SetPixelShader(nullptr);
        dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(VtxPosTCol));
    }

    // 2) Programmable vs_2_0 + ps_2_0 -> [24..39] x [8..23] (blue)
    {
        RECT sc = { 24, 8, 40, 24 };
        dev->SetScissorRect(&sc);
        float x0 = px_to_ndc_x(23.5f, (float)w), x1 = px_to_ndc_x(39.5f, (float)w);
        float y0 = px_to_ndc_y( 7.5f, (float)h), y1 = px_to_ndc_y(23.5f, (float)h);
        VtxProg q[4] = {
            { x0, y0, 0.5f, 1.0f, 0, 0, D3DCOLOR_ARGB(255, 0, 0, 255) },
            { x1, y0, 0.5f, 1.0f, 1, 0, D3DCOLOR_ARGB(255, 0, 0, 255) },
            { x0, y1, 0.5f, 1.0f, 0, 1, D3DCOLOR_ARGB(255, 0, 0, 255) },
            { x1, y1, 0.5f, 1.0f, 1, 1, D3DCOLOR_ARGB(255, 0, 0, 255) },
        };
        dev->SetVertexDeclaration(decl);
        dev->SetVertexShader(vs);
        dev->SetPixelShader(ps);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(VtxProg));
    }

    // 3) Non-POSITIONT FF VS -> [44..59] x [8..23] (white)
    {
        RECT sc = { 44, 8, 60, 24 };
        dev->SetScissorRect(&sc);
        float x0 = px_to_ndc_x(43.5f, (float)w), x1 = px_to_ndc_x(59.5f, (float)w);
        float y0 = px_to_ndc_y( 7.5f, (float)h), y1 = px_to_ndc_y(23.5f, (float)h);
        VtxPosCol q[4] = {
            { x0, y0, 0.5f, 0xFFFFFFFFu },
            { x1, y0, 0.5f, 0xFFFFFFFFu },
            { x0, y1, 0.5f, 0xFFFFFFFFu },
            { x1, y1, 0.5f, 0xFFFFFFFFu },
        };
        dev->SetVertexShader(nullptr);
        dev->SetPixelShader(nullptr);
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(VtxPosCol));
    }

    dev->EndScene();
    bool ok = readback_rt9(dev, rt, w, h, out);
    vs->Release(); ps->Release(); decl->Release(); rt->Release();
    return ok;
}

static TestResult test_vs_alignment_parity(const TestContext &ctx) {
    Image golden(64, 64);
    golden.fill(255, 0, 0, 255);
    golden.fill_rect( 4, 8, 20, 24,   0, 255,   0, 255);
    golden.fill_rect(24, 8, 40, 24,   0,   0, 255, 255);
    golden.fill_rect(44, 8, 60, 24, 255, 255, 255, 255);
    return run_dx9_test(ctx, "dx9_align.vs_alignment_parity", 64, 64, render_vs_alignment_parity, golden, 0);
}

/* ----------------------------------------------------------------------------
 * Test 3: dx9_align.border_sampler_right_edge
 * 16x16 white texture with AddressU=BORDER (BorderColor=0x00000000), AddressV=CLAMP.
 * 4 quads: top=POINT, bottom=LINEAR; left=vs_2_0+ps_2_0, right=FF VS+FF PS.
 * All 4 quads must be solid white with zero right-edge black border bleed.
 * ---------------------------------------------------------------------------- */
static bool render_border_sampler_right_edge(IDirect3DDevice9 *dev, uint32_t w, uint32_t h, Image &out) {
    IDirect3DSurface9 *rt = nullptr;
    IDirect3DTexture9 *tex = nullptr;
    IDirect3DVertexShader9 *vs = nullptr;
    IDirect3DPixelShader9 *ps = nullptr;
    IDirect3DVertexDeclaration9 *decl = nullptr;

    if (FAILED(dev->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr)))
        return false;
    if (FAILED(dev->CreateTexture(16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr))) {
        rt->Release(); return false;
    }
    D3DLOCKED_RECT lr = {};
    if (SUCCEEDED(tex->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < 16; ++y)
            memset((uint8_t *)lr.pBits + y * lr.Pitch, 0xFF, 16 * 4);
        tex->UnlockRect(0);
    }

    D3DVERTEXELEMENT9 elems[] = {
        { 0,  0, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 16, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        { 0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    0 },
        D3DDECL_END()
    };
    if (FAILED(dev->CreateVertexShader((const DWORD *)kD3D9_VS20_PosUvCol, &vs)) ||
        FAILED(dev->CreatePixelShader((const DWORD *)kD3D9_PS20_Tex, &ps)) ||
        FAILED(dev->CreateVertexDeclaration(elems, &decl))) {
        if (vs) vs->Release();
        if (ps) ps->Release();
        if (decl) decl->Release();
        tex->Release(); rt->Release();
        return false;
    }

    dev->SetRenderTarget(0, rt);
    setup_base_state9(dev, w, h);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 64, 64, 64), 1.0f, 0);

    dev->SetTexture(0, tex);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(0, D3DSAMP_BORDERCOLOR, 0x00000000u);
    dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);

    auto draw_pair = [&](float topPx, DWORD filt) {
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, filt);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, filt);

        // Left: prog vs_2_0 + ps_2_0 at [8..23]
        float x0 = px_to_ndc_x(7.5f, (float)w), x1 = px_to_ndc_x(23.5f, (float)w);
        float y0 = px_to_ndc_y(topPx - 0.5f, (float)h), y1 = px_to_ndc_y(topPx + 15.5f, (float)h);
        VtxProg qp[4] = {
            { x0, y0, 0.5f, 1.0f, 0.0f, 0.0f, 0xFFFFFFFFu },
            { x1, y0, 0.5f, 1.0f, 1.0f, 0.0f, 0xFFFFFFFFu },
            { x0, y1, 0.5f, 1.0f, 0.0f, 1.0f, 0xFFFFFFFFu },
            { x1, y1, 0.5f, 1.0f, 1.0f, 1.0f, 0xFFFFFFFFu },
        };
        dev->SetVertexDeclaration(decl);
        dev->SetVertexShader(vs);
        dev->SetPixelShader(ps);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qp, sizeof(VtxProg));

        // Right: non-POSITIONT FF VS + FF PS at [36..51]
        float fx0 = px_to_ndc_x(35.5f, (float)w), fx1 = px_to_ndc_x(51.5f, (float)w);
        VtxPosUvCol qf[4] = {
            { fx0, y0, 0.5f, 0xFFFFFFFFu, 0.0f, 0.0f },
            { fx1, y0, 0.5f, 0xFFFFFFFFu, 1.0f, 0.0f },
            { fx0, y1, 0.5f, 0xFFFFFFFFu, 0.0f, 1.0f },
            { fx1, y1, 0.5f, 0xFFFFFFFFu, 1.0f, 1.0f },
        };
        dev->SetVertexShader(nullptr);
        dev->SetPixelShader(nullptr);
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qf, sizeof(VtxPosUvCol));
    };

    dev->BeginScene();
    draw_pair( 8.0f, D3DTEXF_POINT);
    draw_pair(36.0f, D3DTEXF_LINEAR);
    dev->EndScene();

    bool ok = readback_rt9(dev, rt, w, h, out);
    vs->Release(); ps->Release(); decl->Release(); tex->Release(); rt->Release();
    return ok;
}

static TestResult test_border_sampler_right_edge(const TestContext &ctx) {
    Image golden(64, 64);
    golden.fill(64, 64, 64, 255);
    golden.fill_rect( 8,  8, 24, 24, 255, 255, 255, 255);
    golden.fill_rect(36,  8, 52, 24, 255, 255, 255, 255);
    golden.fill_rect( 8, 36, 24, 52, 255, 255, 255, 255);
    golden.fill_rect(36, 36, 52, 52, 255, 255, 255, 255);
    return run_dx9_test(ctx, "dx9_align.border_sampler_right_edge", 64, 64, render_border_sampler_right_edge, golden, 0);
}

/* ----------------------------------------------------------------------------
 * Test 4: dx9_align.tss_tex_transform_and_const
 * Left half [0..31]: D3DTSS_TEXTURETRANSFORMFLAGS=COUNT2 + D3DTS_TEXTURE0 scale(0.5)
 *   maps U=[0..1] into [0..0.5] (green half of a half-green/half-red texture).
 * Right half [32..63]: D3DTSS_CONSTANT=0xFF0080FF + D3DTA_CONSTANT -> blue-cyan.
 * Catches tritonDDI9_state.c:704-731 dropping TSS >= 13 immediately!
 * ---------------------------------------------------------------------------- */
static bool render_tss_tex_transform_and_const(IDirect3DDevice9 *dev, uint32_t w, uint32_t h, Image &out) {
    IDirect3DSurface9 *rt = nullptr;
    IDirect3DTexture9 *tex = nullptr;
    if (FAILED(dev->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr)))
        return false;
    if (FAILED(dev->CreateTexture(16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr))) {
        rt->Release(); return false;
    }
    D3DLOCKED_RECT lr = {};
    if (SUCCEEDED(tex->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < 16; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
            for (int x = 0; x < 16; ++x)
                row[x] = (x < 8) ? D3DCOLOR_ARGB(255, 0, 255, 0) : D3DCOLOR_ARGB(255, 255, 0, 0);
        }
        tex->UnlockRect(0);
    }

    dev->SetRenderTarget(0, rt);
    setup_base_state9(dev, w, h);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 0, 0, 0), 1.0f, 0);

    dev->BeginScene();

    // Left half [0..31] x [0..63]: POSITIONT quad with UVs [0..1] scaled by 0.5 via D3DTS_TEXTURE0
    // (Use non-POSITIONT? No, POSITIONT isolates TSS 24 & TSS 32 cleanly without Bug #1's -1px shift!)
    // Wait: D3D9 applies D3DTSS_TEXTURETRANSFORMFLAGS even on POSITIONT vertices?
    // Per D3D9 spec, texture transforms apply ONLY to untransformed (non-POSITIONT) vertices!
    // So draw a generous overscan non-POSITIONT quad clipped to scissor [0..32) so even a -1px shift
    // still covers [0..31], purely isolating TSS 24 (TEXTURETRANSFORMFLAGS)!
    {
        RECT sc = { 0, 0, 32, 64 };
        dev->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
        dev->SetScissorRect(&sc);
        dev->SetTexture(0, tex);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);
        D3DMATRIX tm = {};
        tm._11 = 0.5f; tm._22 = 1.0f; tm._33 = 1.0f; tm._44 = 1.0f;
        dev->SetTransform(D3DTS_TEXTURE0, &tm);

        // Quad spans [-4..36] in X and [-4..68] in Y (scissor clips to [0..31]x[0..63])
        // with U running 0.1..0.9 across [0..31] -> scaled by 0.5 => [0.05..0.45] (100% green!)
        float x0 = px_to_ndc_x(-4.0f, (float)w), x1 = px_to_ndc_x(36.0f, (float)w);
        float y0 = px_to_ndc_y(-4.0f, (float)h), y1 = px_to_ndc_y(68.0f, (float)h);
        VtxPosUvCol q[4] = {
            { x0, y0, 0.5f, 0xFFFFFFFFu, 0.0f, 0.0f },
            { x1, y0, 0.5f, 0xFFFFFFFFu, 1.0f, 0.0f },
            { x0, y1, 0.5f, 0xFFFFFFFFu, 0.0f, 1.0f },
            { x1, y1, 0.5f, 0xFFFFFFFFu, 1.0f, 1.0f },
        };
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(VtxPosUvCol));
    }

    // Right half [32..63] x [0..63]: POSITIONT quad using D3DTSS_CONSTANT = (0, 128, 255)
    {
        RECT sc = { 32, 0, 64, 64 };
        dev->SetScissorRect(&sc);
        dev->SetTexture(0, nullptr);
        dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_CONSTANT);
        dev->SetTextureStageState(0, D3DTSS_CONSTANT, D3DCOLOR_ARGB(255, 0, 128, 255));
        VtxPosTCol q[4] = {
            { 31.5f, -0.5f, 0.5f, 1.0f, 0xFFFFFFFFu },
            { 63.5f, -0.5f, 0.5f, 1.0f, 0xFFFFFFFFu },
            { 31.5f, 63.5f, 0.5f, 1.0f, 0xFFFFFFFFu },
            { 63.5f, 63.5f, 0.5f, 1.0f, 0xFFFFFFFFu },
        };
        dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(VtxPosTCol));
    }

    dev->EndScene();
    bool ok = readback_rt9(dev, rt, w, h, out);
    tex->Release(); rt->Release();
    return ok;
}

static TestResult test_tss_tex_transform_and_const(const TestContext &ctx) {
    Image golden(64, 64);
    golden.fill_rect( 0, 0, 32, 64, 0, 255,   0, 255);
    golden.fill_rect(32, 0, 64, 64, 0, 128, 255, 255);
    return run_dx9_test(ctx, "dx9_align.tss_tex_transform_and_const", 64, 64, render_tss_tex_transform_and_const, golden, 0);
}

/* ----------------------------------------------------------------------------
 * Test 5: dx9_align.vpos_center
 * ps_3_0 outputting float4(vPos.x/16.0, vPos.y/16.0, 0, 1) on a 16x16 RT.
 * Pixel (0,0) must be (0,0,0) and (15,15) must be (~239,~239,0).
 * ---------------------------------------------------------------------------- */
static bool render_vpos_center(IDirect3DDevice9 *dev, uint32_t w, uint32_t h, Image &out) {
    IDirect3DSurface9 *rt = nullptr;
    IDirect3DVertexShader9 *vs = nullptr;
    IDirect3DPixelShader9 *ps = nullptr;
    IDirect3DVertexDeclaration9 *decl = nullptr;

    if (FAILED(dev->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr)))
        return false;
    D3DVERTEXELEMENT9 elems[] = {
        { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        D3DDECL_END()
    };
    if (FAILED(dev->CreateVertexShader((const DWORD *)kD3D9_VS30_Pos, &vs)) ||
        FAILED(dev->CreatePixelShader((const DWORD *)kD3D9_PS30_VPos, &ps)) ||
        FAILED(dev->CreateVertexDeclaration(elems, &decl))) {
        if (vs) vs->Release();
        if (ps) ps->Release();
        if (decl) decl->Release();
        rt->Release();
        return false;
    }

    dev->SetRenderTarget(0, rt);
    setup_base_state9(dev, w, h);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 255, 0, 255), 1.0f, 0);

    // Full-screen NDC quad covering [-1.5, 1.5] so every pixel 0..15 is cleanly covered
    float quad[4 * 4] = {
        -1.5f,  1.5f, 0.5f, 1.0f,
         1.5f,  1.5f, 0.5f, 1.0f,
        -1.5f, -1.5f, 0.5f, 1.0f,
         1.5f, -1.5f, 0.5f, 1.0f,
    };
    dev->BeginScene();
    dev->SetVertexDeclaration(decl);
    dev->SetVertexShader(vs);
    dev->SetPixelShader(ps);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, 16);
    dev->EndScene();

    bool ok = readback_rt9(dev, rt, w, h, out);
    vs->Release(); ps->Release(); decl->Release(); rt->Release();
    return ok;
}

static TestResult test_vpos_center(const TestContext &ctx) {
    Image golden(16, 16);
    for (uint32_t y = 0; y < 16; ++y) {
        for (uint32_t x = 0; x < 16; ++x) {
            uint8_t r = (uint8_t)lround((double)x / 16.0 * 255.0);
            uint8_t g = (uint8_t)lround((double)y / 16.0 * 255.0);
            golden.set(x, y, r, g, 0, 255);
        }
    }
    return run_dx9_test(ctx, "dx9_align.vpos_center", 16, 16, render_vpos_center, golden, 2);
}

/* ----------------------------------------------------------------------------
 * Test 6: dx9_align.partial_texblt_and_x8r8g8b8
 * Left  [8..23]x[8..23]: SysMem->Default UpdateTexture with partial dirty rect
 *   updating ONLY rightmost column x=15 to yellow (255,255,0) over blue (0,0,255).
 * Right [40..55]x[8..23]: X8R8G8B8 texture filled with 0x0000FF00 (X-byte=0, G=255)
 *   alpha-blended (SRCALPHA/INVSRCALPHA) over red -> MUST be pure green (alpha=1.0).
 * ---------------------------------------------------------------------------- */
static bool render_partial_texblt_and_x8r8g8b8(IDirect3DDevice9 *dev, uint32_t w, uint32_t h, Image &out) {
    IDirect3DSurface9 *rt = nullptr;
    IDirect3DTexture9 *sysTex = nullptr, *defTex = nullptr, *xrgbTex = nullptr;

    if (FAILED(dev->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr)))
        return false;
    if (FAILED(dev->CreateTexture(16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sysTex, nullptr)) ||
        FAILED(dev->CreateTexture(16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,   &defTex, nullptr)) ||
        FAILED(dev->CreateTexture(16, 16, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED,   &xrgbTex, nullptr))) {
        if (sysTex) sysTex->Release();
        if (defTex) defTex->Release();
        if (xrgbTex) xrgbTex->Release();
        rt->Release();
        return false;
    }

    // 1) Fill sysTex entirely blue and upload full texture to defTex
    D3DLOCKED_RECT lr = {};
    if (SUCCEEDED(sysTex->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < 16; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
            for (int x = 0; x < 16; ++x) row[x] = D3DCOLOR_ARGB(255, 0, 0, 255);
        }
        sysTex->UnlockRect(0);
    }
    dev->UpdateTexture(sysTex, defTex);

    // 2) Lock ONLY rightmost column x=15..16 as yellow and UpdateTexture (partial TexBlt!)
    RECT rightCol = { 15, 0, 16, 16 };
    if (SUCCEEDED(sysTex->LockRect(0, &lr, &rightCol, 0))) {
        for (int y = 0; y < 16; ++y) {
            uint32_t *px = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
            px[0] = D3DCOLOR_ARGB(255, 255, 255, 0);
        }
        sysTex->UnlockRect(0);
    }
    dev->UpdateTexture(sysTex, defTex);

    // 3) Fill X8R8G8B8 texture with X=0x00, R=0x00, G=0xFF, B=0x00
    if (SUCCEEDED(xrgbTex->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < 16; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
            for (int x = 0; x < 16; ++x) row[x] = 0x0000FF00u;
        }
        xrgbTex->UnlockRect(0);
    }

    dev->SetRenderTarget(0, rt);
    setup_base_state9(dev, w, h);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 255, 0, 0), 1.0f, 0);

    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);

    struct VtxPTUv { float x, y, z, rhw; float u, v; };
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);

    // Left: partial TexBlt result at [8..23] x [8..23]
    {
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        dev->SetTexture(0, defTex);
        VtxPTUv q[4] = {
            {  7.5f,  7.5f, 0.5f, 1.0f, 0.0f, 0.0f },
            { 23.5f,  7.5f, 0.5f, 1.0f, 1.0f, 0.0f },
            {  7.5f, 23.5f, 0.5f, 1.0f, 0.0f, 1.0f },
            { 23.5f, 23.5f, 0.5f, 1.0f, 1.0f, 1.0f },
        };
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(VtxPTUv));
    }

    // Right: X8R8G8B8 alpha-blended over red background at [40..55] x [8..23]
    {
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        dev->SetTexture(0, xrgbTex);
        VtxPTUv q[4] = {
            { 39.5f,  7.5f, 0.5f, 1.0f, 0.0f, 0.0f },
            { 55.5f,  7.5f, 0.5f, 1.0f, 1.0f, 0.0f },
            { 39.5f, 23.5f, 0.5f, 1.0f, 0.0f, 1.0f },
            { 55.5f, 23.5f, 0.5f, 1.0f, 1.0f, 1.0f },
        };
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(VtxPTUv));
    }

    dev->EndScene();
    bool ok = readback_rt9(dev, rt, w, h, out);
    sysTex->Release(); defTex->Release(); xrgbTex->Release(); rt->Release();
    return ok;
}

static TestResult test_partial_texblt_and_x8r8g8b8(const TestContext &ctx) {
    Image golden(64, 64);
    golden.fill(255, 0, 0, 255);
    golden.fill_rect( 8, 8, 23, 24,   0,   0, 255, 255); // cols 8..22 blue
    golden.fill_rect(23, 8, 24, 24, 255, 255,   0, 255); // col 23 yellow
    golden.fill_rect(40, 8, 56, 24,   0, 255,   0, 255); // X8R8G8B8 alpha=1 -> pure green
    return run_dx9_test(ctx, "dx9_align.partial_texblt_and_x8r8g8b8", 64, 64,
                        render_partial_texblt_and_x8r8g8b8, golden, 0);
}

} // namespace

void register_dx9_align_tests(Vec<TestCase> &out) {
    out.push_back({ "dx9_align.ff_vs_halfpixel",             "dx9", test_ff_vs_halfpixel });
    out.push_back({ "dx9_align.vs_alignment_parity",         "dx9", test_vs_alignment_parity });
    out.push_back({ "dx9_align.border_sampler_right_edge",   "dx9", test_border_sampler_right_edge });
    out.push_back({ "dx9_align.tss_tex_transform_and_const", "dx9", test_tss_tex_transform_and_const });
    out.push_back({ "dx9_align.vpos_center",                 "dx9", test_vpos_center });
    out.push_back({ "dx9_align.partial_texblt_and_x8r8g8b8", "dx9", test_partial_texblt_and_x8r8g8b8 });
}

} // namespace vag
