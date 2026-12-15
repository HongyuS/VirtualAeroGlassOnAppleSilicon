/*
 * suite_dx10_11.cpp - Live HAL vs Win7 inbox WARP pixel/buffer-differential tests:
 *   D3D10 / D3D10.1 (suite "dx10"):
 *     1. dx10.draw_blend_srv
 *     2. dx10_1.fl10_1_msaa
 *   D3D11 (suite "dx11"):
 *     3. dx11.basic_cbuf_tex_srgb_depth
 *     4. dx11.rgb32_texture2d
 *     5. dx11.stream_output_vs_and_gs
 *     6. dx11.compute_uav_atomic
 *     7. dx11.bc1_texture_upload
 *     8. dx11.deferred_context_cmdlist
 */
#include "vag_dxtest.h"
#include "shaders_dxtest.h"
#include <d3d10_1.h>
#include <d3d11.h>

namespace vag {
namespace {

using PFN_D3D10CreateDevice = HRESULT (WINAPI *)(
    IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT, UINT, ID3D10Device **);
using PFN_D3D10CreateDevice1 = HRESULT (WINAPI *)(
    IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT, D3D10_FEATURE_LEVEL1, UINT, ID3D10Device1 **);
using PFN_D3D11CreateDevice = HRESULT (WINAPI *)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

struct Vtx4 { float x, y, z; float u, v; float r, g, b, a; };

static const D3D10_INPUT_ELEMENT_DESC kIED10[3] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D10_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 12, D3D10_INPUT_PER_VERTEX_DATA, 0 },
    { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D10_INPUT_PER_VERTEX_DATA, 0 },
};

static const D3D11_INPUT_ELEMENT_DESC kIED11[3] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
};

/* ============================================================================
 * D3D10.0 & D3D10.1 Tests
 * ============================================================================ */

static bool readback_tex10(ID3D10Device *dev, ID3D10Texture2D *src, uint32_t w, uint32_t h, Image &out) {
    D3D10_TEXTURE2D_DESC td = {};
    src->GetDesc(&td);
    td.Usage = D3D10_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    td.SampleDesc.Count = 1;
    td.SampleDesc.Quality = 0;
    ID3D10Texture2D *stg = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &stg)) || !stg) return false;
    dev->CopyResource(stg, src);
    dev->Flush();
    D3D10_MAPPED_TEXTURE2D m = {};
    if (FAILED(stg->Map(0, D3D10_MAP_READ, 0, &m))) { stg->Release(); return false; }
    out = Image(w, h);
    for (uint32_t y = 0; y < h; ++y)
        memcpy(out.px(0, y), (const uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
    stg->Unmap(0);
    stg->Release();
    return true;
}

static bool render_dx10_blend_srv(PFN_D3D10CreateDevice create10, D3D10_DRIVER_TYPE dt, Image &out, Str &err) {
    ID3D10Device *dev = nullptr;
    HRESULT hr = create10(nullptr, dt, nullptr, 0, D3D10_SDK_VERSION, &dev);
    if (FAILED(hr) || !dev) { err = fmt_str("D3D10CreateDevice(dt=%d) hr=0x%08lx", (int)dt, (unsigned long)hr); return false; }

    ID3D10Texture2D *rt = nullptr, *tex = nullptr;
    ID3D10RenderTargetView *rtv = nullptr;
    ID3D10ShaderResourceView *srv = nullptr;
    ID3D10SamplerState *samp = nullptr;
    ID3D10BlendState *bs = nullptr;
    ID3D10VertexShader *vs = nullptr;
    ID3D10PixelShader *ps = nullptr;
    ID3D10InputLayout *il = nullptr;
    ID3D10Buffer *vb = nullptr;
    bool ok = false;

    do {
        D3D10_TEXTURE2D_DESC rtd = {};
        rtd.Width = 64; rtd.Height = 64; rtd.MipLevels = 1; rtd.ArraySize = 1;
        rtd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rtd.SampleDesc.Count = 1;
        rtd.Usage = D3D10_USAGE_DEFAULT; rtd.BindFlags = D3D10_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&rtd, nullptr, &rt)) ||
            FAILED(dev->CreateRenderTargetView(rt, nullptr, &rtv))) { err = "CreateRT failed"; break; }

        // 4x4 RGBA texture with alpha=128 over red/blue checkerboard
        uint8_t tdata[4 * 4 * 4];
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                uint8_t *p = &tdata[(y * 4 + x) * 4];
                bool chk = ((x ^ y) & 1) != 0;
                p[0] = chk ? 255 : 0; p[1] = 200; p[2] = chk ? 0 : 255; p[3] = 128;
            }
        }
        D3D10_TEXTURE2D_DESC txd = rtd;
        txd.Width = 4; txd.Height = 4; txd.Usage = D3D10_USAGE_IMMUTABLE; txd.BindFlags = D3D10_BIND_SHADER_RESOURCE;
        D3D10_SUBRESOURCE_DATA tsd = { tdata, 16, 0 };
        if (FAILED(dev->CreateTexture2D(&txd, &tsd, &tex)) ||
            FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv))) { err = "CreateSRV failed"; break; }

        D3D10_SAMPLER_DESC sd = {};
        sd.Filter = D3D10_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D10_FLOAT32_MAX;
        dev->CreateSamplerState(&sd, &samp);

        D3D10_BLEND_DESC bd = {};
        bd.BlendEnable[0] = TRUE;
        bd.SrcBlend = D3D10_BLEND_SRC_ALPHA;
        bd.DestBlend = D3D10_BLEND_INV_SRC_ALPHA;
        bd.BlendOp = D3D10_BLEND_OP_ADD;
        bd.SrcBlendAlpha = D3D10_BLEND_ONE;
        bd.DestBlendAlpha = D3D10_BLEND_ZERO;
        bd.BlendOpAlpha = D3D10_BLEND_OP_ADD;
        bd.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
        dev->CreateBlendState(&bd, &bs);

        if (FAILED(dev->CreateVertexShader(kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), &vs)) ||
            FAILED(dev->CreatePixelShader(kDXBC_PS4_Tex, sizeof(kDXBC_PS4_Tex), &ps)) ||
            FAILED(dev->CreateInputLayout(kIED10, 3, kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), &il))) {
            err = "CreateShader/IL failed"; break;
        }

        Vtx4 quad[4] = {
            { -0.75f,  0.75f, 0.5f, 0, 0, 1,1,1,1 },
            {  0.75f,  0.75f, 0.5f, 1, 0, 1,1,1,1 },
            { -0.75f, -0.75f, 0.5f, 0, 1, 1,1,1,1 },
            {  0.75f, -0.75f, 0.5f, 1, 1, 1,1,1,1 },
        };
        D3D10_BUFFER_DESC vbd = { sizeof(quad), D3D10_USAGE_IMMUTABLE, D3D10_BIND_VERTEX_BUFFER, 0, 0 };
        D3D10_SUBRESOURCE_DATA vsd = { quad, 0, 0 };
        dev->CreateBuffer(&vbd, &vsd, &vb);

        float clr[4] = { 0.25f, 0.1f, 0.5f, 1.0f };
        dev->ClearRenderTargetView(rtv, clr);
        D3D10_VIEWPORT vp = { 0, 0, 64, 64, 0.0f, 1.0f };
        dev->RSSetViewports(1, &vp);
        dev->OMSetRenderTargets(1, &rtv, nullptr);
        float bf[4] = { 1, 1, 1, 1 };
        dev->OMSetBlendState(bs, bf, 0xFFFFFFFFu);
        UINT stride = sizeof(Vtx4), off = 0;
        dev->IASetInputLayout(il);
        dev->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        dev->IASetVertexBuffers(0, 1, &vb, &stride, &off);
        dev->VSSetShader(vs);
        dev->PSSetShader(ps);
        dev->PSSetShaderResources(0, 1, &srv);
        dev->PSSetSamplers(0, 1, &samp);
        dev->Draw(4, 0);

        ok = readback_tex10(dev, rt, 64, 64, out);
        if (!ok) err = "readback failed";
    } while (false);

    if (vb) vb->Release();
    if (il) il->Release();
    if (ps) ps->Release();
    if (vs) vs->Release();
    if (bs) bs->Release();
    if (samp) samp->Release();
    if (srv) srv->Release();
    if (tex) tex->Release();
    if (rtv) rtv->Release();
    if (rt) rt->Release();
    dev->Release();
    return ok;
}

static TestResult test_dx10_draw_blend_srv(const TestContext &ctx) {
    const char *name = "dx10.draw_blend_srv";
    DllGuard h10("d3d10.dll");
    if (!h10) return ctx.skip(name, "dx10", "WARP", "d3d10.dll missing");
    auto create10 = h10.sym<PFN_D3D10CreateDevice>("D3D10CreateDevice");
    if (!create10) return ctx.skip(name, "dx10", "WARP", "D3D10CreateDevice missing");

    Image hal, warp;
    Str err;
    if (!render_dx10_blend_srv(create10, D3D10_DRIVER_TYPE_HARDWARE, hal, err))
        return ctx.fail(name, "dx10", "WARP", "HAL: " + err);
    if (!render_dx10_blend_srv(create10, D3D10_DRIVER_TYPE_WARP, warp, err))
        return ctx.skip(name, "dx10", "WARP", "WARP unavailable: " + err);
    return ctx.check_pixels(name, "dx10", "WARP", hal, warp, ctx.cfg.tol);
}

static bool render_dx10_1_msaa(PFN_D3D10CreateDevice1 create10_1, D3D10_DRIVER_TYPE dt, Image &out, Str &err) {
    ID3D10Device1 *dev = nullptr;
    HRESULT hr = create10_1(nullptr, dt, nullptr, 0, D3D10_FEATURE_LEVEL_10_1, D3D10_1_SDK_VERSION, &dev);
    if (FAILED(hr) || !dev) { err = fmt_str("D3D10CreateDevice1(dt=%d) hr=0x%08lx", (int)dt, (unsigned long)hr); return false; }

    ID3D10Texture2D *msaa = nullptr, *res = nullptr;
    ID3D10RenderTargetView *rtv = nullptr;
    ID3D10VertexShader *vs = nullptr;
    ID3D10PixelShader *ps = nullptr;
    ID3D10InputLayout *il = nullptr;
    ID3D10Buffer *vb = nullptr;
    bool ok = false;

    do {
        UINT q = 0;
        UINT sc = 4;
        if (FAILED(dev->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4, &q)) || q == 0)
            sc = 1;

        D3D10_TEXTURE2D_DESC td = {};
        td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = sc;
        td.Usage = D3D10_USAGE_DEFAULT; td.BindFlags = D3D10_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &msaa)) ||
            FAILED(dev->CreateRenderTargetView(msaa, nullptr, &rtv))) { err = "CreateMSAA RT failed"; break; }

        td.SampleDesc.Count = 1; td.BindFlags = 0;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &res))) { err = "CreateResolve target failed"; break; }

        if (FAILED(dev->CreateVertexShader(kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), &vs)) ||
            FAILED(dev->CreatePixelShader(kDXBC_PS4_Color, sizeof(kDXBC_PS4_Color), &ps)) ||
            FAILED(dev->CreateInputLayout(kIED10, 3, kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), &il))) {
            err = "CreateShader/IL failed"; break;
        }

        Vtx4 tri[3] = {
            {  0.0f,  0.85f, 0.5f, 0, 0, 1.0f, 0.2f, 0.1f, 1.0f },
            {  0.85f,-0.80f, 0.5f, 0, 0, 0.1f, 1.0f, 0.2f, 1.0f },
            { -0.80f,-0.85f, 0.5f, 0, 0, 0.2f, 0.3f, 1.0f, 1.0f },
        };
        D3D10_BUFFER_DESC vbd = { sizeof(tri), D3D10_USAGE_IMMUTABLE, D3D10_BIND_VERTEX_BUFFER, 0, 0 };
        D3D10_SUBRESOURCE_DATA vsd = { tri, 0, 0 };
        dev->CreateBuffer(&vbd, &vsd, &vb);

        float clr[4] = { 0.05f, 0.05f, 0.05f, 1.0f };
        dev->ClearRenderTargetView(rtv, clr);
        D3D10_VIEWPORT vp = { 0, 0, 64, 64, 0.0f, 1.0f };
        dev->RSSetViewports(1, &vp);
        dev->OMSetRenderTargets(1, &rtv, nullptr);
        UINT stride = sizeof(Vtx4), off = 0;
        dev->IASetInputLayout(il);
        dev->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        dev->IASetVertexBuffers(0, 1, &vb, &stride, &off);
        dev->VSSetShader(vs);
        dev->PSSetShader(ps);
        dev->Draw(3, 0);

        if (sc > 1)
            dev->ResolveSubresource(res, 0, msaa, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        else
            dev->CopyResource(res, msaa);
        ok = readback_tex10(dev, res, 64, 64, out);
    } while (false);

    if (vb) vb->Release();
    if (il) il->Release();
    if (ps) ps->Release();
    if (vs) vs->Release();
    if (rtv) rtv->Release();
    if (res) res->Release();
    if (msaa) msaa->Release();
    dev->Release();
    return ok;
}

static TestResult test_dx10_1_msaa(const TestContext &ctx) {
    const char *name = "dx10_1.fl10_1_msaa";
    DllGuard h("d3d10_1.dll");
    if (!h) return ctx.skip(name, "dx10", "WARP", "d3d10_1.dll missing");
    auto create10_1 = h.sym<PFN_D3D10CreateDevice1>("D3D10CreateDevice1");
    if (!create10_1) return ctx.skip(name, "dx10", "WARP", "D3D10CreateDevice1 missing");

    Image hal, warp;
    Str err;
    if (!render_dx10_1_msaa(create10_1, D3D10_DRIVER_TYPE_HARDWARE, hal, err))
        return ctx.fail(name, "dx10", "WARP", "HAL: " + err);
    if (!render_dx10_1_msaa(create10_1, D3D10_DRIVER_TYPE_WARP, warp, err))
        return ctx.skip(name, "dx10", "WARP", "WARP unavailable: " + err);
    // Standard 4x MSAA sample positions (D3D10.1 standard pattern) should agree closely; use max(tol, 16).
    return ctx.check_pixels(name, "dx10", "WARP", hal, warp, ctx.cfg.tol < 16 ? 16 : ctx.cfg.tol);
}

/* ============================================================================
 * D3D11 Shared Helpers
 * ============================================================================ */

struct D3D11Dev {
    ID3D11Device        *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    D3D_FEATURE_LEVEL    fl  = D3D_FEATURE_LEVEL_11_0;

    bool init(PFN_D3D11CreateDevice fn, D3D_DRIVER_TYPE dt, Str &err) {
        static const D3D_FEATURE_LEVEL kFls[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
        HRESULT hr = fn(nullptr, dt, nullptr, 0, kFls, 3, D3D11_SDK_VERSION, &dev, &fl, &ctx);
        if (FAILED(hr) || !dev || !ctx) {
            err = fmt_str("D3D11CreateDevice(dt=%d) hr=0x%08lx", (int)dt, (unsigned long)hr);
            return false;
        }
        return true;
    }

    ~D3D11Dev() {
        if (ctx) ctx->Release();
        if (dev) dev->Release();
    }
};

static bool readback_tex11(ID3D11Device *dev, ID3D11DeviceContext *ctx,
                           ID3D11Texture2D *src, uint32_t w, uint32_t h, Image &out) {
    D3D11_TEXTURE2D_DESC td = {};
    src->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    ID3D11Texture2D *stg = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &stg)) || !stg) return false;
    ctx->CopyResource(stg, src);
    ctx->Flush();
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) { stg->Release(); return false; }
    out = Image(w, h);
    for (uint32_t y = 0; y < h; ++y)
        memcpy(out.px(0, y), (const uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
    ctx->Unmap(stg, 0);
    stg->Release();
    return true;
}

using RenderFn11 = bool (*)(ID3D11Device *dev, ID3D11DeviceContext *ctx, Image &out, Str &err);

static TestResult run_d3d11_pixel_test(const TestContext &ctx, const char *name,
                                       RenderFn11 fn, uint32_t tol) {
    DllGuard h11("d3d11.dll");
    if (!h11) return ctx.skip(name, "dx11", "WARP", "d3d11.dll missing");
    auto create11 = h11.sym<PFN_D3D11CreateDevice>("D3D11CreateDevice");
    if (!create11) return ctx.skip(name, "dx11", "WARP", "D3D11CreateDevice missing");

    Str err;
    D3D11Dev halDev, warpDev;
    if (!halDev.init(create11, D3D_DRIVER_TYPE_HARDWARE, err))
        return ctx.fail(name, "dx11", "WARP", "HAL: " + err);
    if (!warpDev.init(create11, D3D_DRIVER_TYPE_WARP, err))
        return ctx.skip(name, "dx11", "WARP", "WARP unavailable: " + err);

    Image halImg, warpImg;
    if (!fn(halDev.dev, halDev.ctx, halImg, err))
        return ctx.fail(name, "dx11", "WARP", "HAL: " + err);
    if (!fn(warpDev.dev, warpDev.ctx, warpImg, err))
        return ctx.skip(name, "dx11", "WARP", "WARP: " + err);
    return ctx.check_pixels(name, "dx11", "WARP", halImg, warpImg, tol);
}

/* ----------------------------------------------------------------------------
 * Test 3: dx11.basic_cbuf_tex_srgb_depth
 * 64x64 RT split into 4 32x32 quadrants:
 *   TL [0..31,  0..31]: Vertex-colored triangle + Depth LESS occluder
 *   TR [32..63, 0..31]: Constant-buffer solid tint
 *   BL [0..31, 32..63]: Linear-sampled procedural RGBA texture
 *   BR [32..63,32..63]: R8G8B8A8_UNORM_SRGB render target linear->sRGB write
 * ---------------------------------------------------------------------------- */
static bool render_dx11_composite(ID3D11Device *dev, ID3D11DeviceContext *ctx, Image &out, Str &err) {
    ID3D11Texture2D *rt = nullptr, *ds = nullptr, *srgb = nullptr, *tex = nullptr;
    ID3D11RenderTargetView *rtv = nullptr, *srgbRtv = nullptr;
    ID3D11DepthStencilView *dsv = nullptr;
    ID3D11DepthStencilState *dss = nullptr;
    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11SamplerState *samp = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *psCol = nullptr, *psCB = nullptr, *psTex = nullptr;
    ID3D11InputLayout *il = nullptr;
    ID3D11Buffer *vb = nullptr, *cb = nullptr;
    bool ok = false;

    do {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &rt)) ||
            FAILED(dev->CreateRenderTargetView(rt, nullptr, &rtv))) { err = "CreateRT"; break; }

        td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &ds)) ||
            FAILED(dev->CreateDepthStencilView(ds, nullptr, &dsv))) { err = "CreateDS"; break; }

        D3D11_DEPTH_STENCIL_DESC dsd = {};
        dsd.DepthEnable = TRUE; dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dsd.DepthFunc = D3D11_COMPARISON_LESS;
        dev->CreateDepthStencilState(&dsd, &dss);

        td.Width = 32; td.Height = 32; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &srgb)) ||
            FAILED(dev->CreateRenderTargetView(srgb, nullptr, &srgbRtv))) { err = "CreateSRGB"; break; }

        uint8_t tdata[4 * 4 * 4];
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
                uint8_t *p = &tdata[(y * 4 + x) * 4];
                p[0] = (uint8_t)(x * 80); p[1] = (uint8_t)(y * 80); p[2] = 200; p[3] = 255;
            }
        D3D11_TEXTURE2D_DESC txd = {};
        txd.Width = 4; txd.Height = 4; txd.MipLevels = 1; txd.ArraySize = 1;
        txd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; txd.SampleDesc.Count = 1;
        txd.Usage = D3D11_USAGE_IMMUTABLE; txd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA tsd = { tdata, 16, 0 };
        if (FAILED(dev->CreateTexture2D(&txd, &tsd, &tex)) ||
            FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv))) { err = "CreateTex"; break; }

        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        dev->CreateSamplerState(&sd, &samp);

        if (FAILED(dev->CreateVertexShader(kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), nullptr, &vs)) ||
            FAILED(dev->CreatePixelShader(kDXBC_PS4_Color, sizeof(kDXBC_PS4_Color), nullptr, &psCol)) ||
            FAILED(dev->CreatePixelShader(kDXBC_PS4_CBuf, sizeof(kDXBC_PS4_CBuf), nullptr, &psCB)) ||
            FAILED(dev->CreatePixelShader(kDXBC_PS4_Tex, sizeof(kDXBC_PS4_Tex), nullptr, &psTex)) ||
            FAILED(dev->CreateInputLayout(kIED11, 3, kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), &il))) {
            err = "CreateShaders"; break;
        }

        // Vertices: [0..5]=2 quads for depth (near green z=0.3, far red z=0.7), [6..11]=full-vp quad
        Vtx4 verts[12] = {
            // Near smaller quad z=0.3 (green)
            { -0.4f,  0.4f, 0.3f, 0,0, 0,1,0,1 },
            {  0.4f,  0.4f, 0.3f, 1,0, 0,1,0,1 },
            { -0.4f, -0.4f, 0.3f, 0,1, 0,1,0,1 },
            {  0.4f, -0.4f, 0.3f, 1,1, 0,1,0,1 },
            // Far larger quad z=0.7 (red -> should be occluded by near quad)
            { -0.8f,  0.8f, 0.7f, 0,0, 1,0,0,1 },
            {  0.8f,  0.8f, 0.7f, 1,0, 1,0,0,1 },
            { -0.8f, -0.8f, 0.7f, 0,1, 1,0,0,1 },
            {  0.8f, -0.8f, 0.7f, 1,1, 1,0,0,1 },
            // Full-viewport quad with linear color 0.5 (for sRGB -> ~188) and UVs 0..1
            { -1.0f,  1.0f, 0.5f, 0,0, 0.5f,0.5f,0.5f,1 },
            {  1.0f,  1.0f, 0.5f, 1,0, 0.5f,0.5f,0.5f,1 },
            { -1.0f, -1.0f, 0.5f, 0,1, 0.5f,0.5f,0.5f,1 },
            {  1.0f, -1.0f, 0.5f, 1,1, 0.5f,0.5f,0.5f,1 },
        };
        D3D11_BUFFER_DESC vbd = { sizeof(verts), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA vsd = { verts, 0, 0 };
        dev->CreateBuffer(&vbd, &vsd, &vb);

        float cbColor[4] = { 0.8f, 0.4f, 0.2f, 1.0f };
        D3D11_BUFFER_DESC cbd = { 16, D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA csd = { cbColor, 0, 0 };
        dev->CreateBuffer(&cbd, &csd, &cb);

        float clr[4] = { 0.05f, 0.05f, 0.1f, 1.0f };
        ctx->ClearRenderTargetView(rtv, clr);
        ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        UINT stride = sizeof(Vtx4), off = 0;
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
        ctx->VSSetShader(vs, nullptr, 0);

        // Q1 (TL): Depth test
        D3D11_VIEWPORT vpTL = { 0, 0, 32, 32, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vpTL);
        ctx->OMSetRenderTargets(1, &rtv, dsv);
        ctx->OMSetDepthStencilState(dss, 0);
        ctx->PSSetShader(psCol, nullptr, 0);
        ctx->Draw(4, 0); // near z=0.3
        ctx->Draw(4, 4); // far z=0.7

        // Q2 (TR): Constant buffer
        D3D11_VIEWPORT vpTR = { 32, 0, 32, 32, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vpTR);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->PSSetShader(psCB, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &cb);
        ctx->Draw(4, 8);

        // Q3 (BL): Linear texture sample
        D3D11_VIEWPORT vpBL = { 0, 32, 32, 32, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vpBL);
        ctx->PSSetShader(psTex, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->PSSetSamplers(0, 1, &samp);
        ctx->Draw(4, 8);

        // Q4 (BR): sRGB write (linear 0.5 -> sRGB ~188) copied into BR of main RT
        D3D11_VIEWPORT vpSRGB = { 0, 0, 32, 32, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vpSRGB);
        ctx->OMSetRenderTargets(1, &srgbRtv, nullptr);
        ctx->PSSetShader(psCol, nullptr, 0);
        ctx->Draw(4, 8);

        // Read back both rt and srgb, composite srgb into BR [32..63]x[32..63]
        Image mainImg, srgbImg;
        if (!readback_tex11(dev, ctx, rt, 64, 64, mainImg) ||
            !readback_tex11(dev, ctx, srgb, 32, 32, srgbImg)) { err = "readback"; break; }
        for (uint32_t y = 0; y < 32; ++y)
            memcpy(mainImg.px(32, 32 + y), srgbImg.px(0, y), 32 * 4);
        out = mainImg;
        ok = true;
    } while (false);

    if (cb) cb->Release();
    if (vb) vb->Release();
    if (il) il->Release();
    if (psTex) psTex->Release();
    if (psCB) psCB->Release();
    if (psCol) psCol->Release();
    if (vs) vs->Release();
    if (samp) samp->Release();
    if (srv) srv->Release();
    if (tex) tex->Release();
    if (srgbRtv) srgbRtv->Release();
    if (srgb) srgb->Release();
    if (dss) dss->Release();
    if (dsv) dsv->Release();
    if (ds) ds->Release();
    if (rtv) rtv->Release();
    if (rt) rt->Release();
    return ok;
}

static TestResult test_dx11_composite(const TestContext &ctx) {
    return run_d3d11_pixel_test(ctx, "dx11.basic_cbuf_tex_srgb_depth", render_dx11_composite, ctx.cfg.tol);
}

/* ----------------------------------------------------------------------------
 * Test 4: dx11.rgb32_texture2d
 * 16x16 DXGI_FORMAT_R32G32B32_FLOAT Texture2D (12-byte tight pitch = 192 B)
 * ---------------------------------------------------------------------------- */
static bool render_dx11_rgb32(ID3D11Device *dev, ID3D11DeviceContext *ctx, Image &out, Str &err) {
    UINT sup = 0;
    if (FAILED(dev->CheckFormatSupport(DXGI_FORMAT_R32G32B32_FLOAT, &sup)) ||
        !(sup & D3D11_FORMAT_SUPPORT_TEXTURE2D)) {
        err = fmt_str("R32G32B32_FLOAT TEXTURE2D unsupported (sup=0x%x)", sup);
        return false;
    }

    ID3D11Texture2D *rt = nullptr, *tex = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11SamplerState *samp = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11InputLayout *il = nullptr;
    ID3D11Buffer *vb = nullptr;
    bool ok = false;

    do {
        D3D11_TEXTURE2D_DESC rtd = {};
        rtd.Width = 64; rtd.Height = 64; rtd.MipLevels = 1; rtd.ArraySize = 1;
        rtd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rtd.SampleDesc.Count = 1;
        rtd.Usage = D3D11_USAGE_DEFAULT; rtd.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&rtd, nullptr, &rt)) ||
            FAILED(dev->CreateRenderTargetView(rt, nullptr, &rtv))) { err = "CreateRT"; break; }

        float rgb[16 * 16 * 3];
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                float *p = &rgb[(y * 16 + x) * 3];
                p[0] = (float)x / 15.0f;
                p[1] = (float)y / 15.0f;
                p[2] = 0.5f;
            }
        D3D11_TEXTURE2D_DESC txd = {};
        txd.Width = 16; txd.Height = 16; txd.MipLevels = 1; txd.ArraySize = 1;
        txd.Format = DXGI_FORMAT_R32G32B32_FLOAT; txd.SampleDesc.Count = 1;
        txd.Usage = D3D11_USAGE_IMMUTABLE; txd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA tsd = { rgb, 16 * 12, 0 };
        HRESULT hr = dev->CreateTexture2D(&txd, &tsd, &tex);
        if (FAILED(hr) || FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv))) {
            err = fmt_str("Create RGB32 Texture2D/SRV hr=0x%08lx", (unsigned long)hr); break;
        }

        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateSamplerState(&sd, &samp)) ||
            FAILED(dev->CreateVertexShader(kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), nullptr, &vs)) ||
            FAILED(dev->CreatePixelShader(kDXBC_PS4_Tex, sizeof(kDXBC_PS4_Tex), nullptr, &ps)) ||
            FAILED(dev->CreateInputLayout(kIED11, 3, kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), &il))) {
            err = "CreateShaders/Sampler"; break;
        }

        Vtx4 q[4] = {
            { -1,  1, 0.5f, 0,0, 1,1,1,1 },
            {  1,  1, 0.5f, 1,0, 1,1,1,1 },
            { -1, -1, 0.5f, 0,1, 1,1,1,1 },
            {  1, -1, 0.5f, 1,1, 1,1,1,1 },
        };
        D3D11_BUFFER_DESC vbd = { sizeof(q), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA vsd = { q, 0, 0 };
        if (FAILED(dev->CreateBuffer(&vbd, &vsd, &vb))) { err = "CreateVB"; break; }

        D3D11_VIEWPORT vp = { 0, 0, 64, 64, 0, 1 };
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        UINT stride = sizeof(Vtx4), off = 0;
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->PSSetSamplers(0, 1, &samp);
        ctx->Draw(4, 0);

        ok = readback_tex11(dev, ctx, rt, 64, 64, out);
        if (!ok) err = "readback";
    } while (false);

    if (vb) vb->Release();
    if (il) il->Release();
    if (ps) ps->Release();
    if (vs) vs->Release();
    if (samp) samp->Release();
    if (srv) srv->Release();
    if (tex) tex->Release();
    if (rtv) rtv->Release();
    if (rt) rt->Release();
    return ok;
}

static TestResult test_dx11_rgb32(const TestContext &ctx) {
    return run_d3d11_pixel_test(ctx, "dx11.rgb32_texture2d", render_dx11_rgb32, ctx.cfg.tol);
}

/* ----------------------------------------------------------------------------
 * Test 5: dx11.stream_output_vs_and_gs
 * Runs VS-only SO (3 points -> 24 floats) and real GS+SO (1 point -> 3 verts -> 24 floats)
 * on both HAL and WARP and asserts exact float match.
 * ---------------------------------------------------------------------------- */
static bool run_so_device(ID3D11Device *dev, ID3D11DeviceContext *ctx,
                          float vsOut[24], float gsOut[24], Str &err) {
    ID3D11VertexShader *vs = nullptr;
    ID3D11GeometryShader *gsVS = nullptr, *gsReal = nullptr;
    bool ok = false;
    do {
        if (FAILED(dev->CreateVertexShader(kDXBC_VS4_SO, sizeof(kDXBC_VS4_SO), nullptr, &vs))) {
            err = "CreateVS(SO) failed"; break;
        }
        D3D11_SO_DECLARATION_ENTRY decl[2] = {
            { 0, "SV_Position", 0, 0, 4, 0 },
            { 0, "TEXCOORD",    0, 0, 4, 0 },
        };
        UINT stride = 32;
        UINT rastStream = (dev->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0)
                          ? D3D11_SO_NO_RASTERIZED_STREAM : 0u;
        HRESULT hr1 = dev->CreateGeometryShaderWithStreamOutput(
            kDXBC_VS4_SO, sizeof(kDXBC_VS4_SO), decl, 2, &stride, 1, rastStream, nullptr, &gsVS);
        HRESULT hr2 = dev->CreateGeometryShaderWithStreamOutput(
            kDXBC_GS4_SO, sizeof(kDXBC_GS4_SO), decl, 2, &stride, 1, rastStream, nullptr, &gsReal);
        if (FAILED(hr1) || FAILED(hr2)) {
            err = fmt_str("CreateGSWithSO hrVS=0x%08lx hrGS=0x%08lx", (unsigned long)hr1, (unsigned long)hr2);
            break;
        }

        auto exec = [&](ID3D11GeometryShader *gs, UINT nDraw, float *dst) -> bool {
            float sentinel[24];
            for (int i = 0; i < 24; ++i) sentinel[i] = -777.0f;
            D3D11_BUFFER_DESC sbd = { sizeof(sentinel), D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT, 0, 0, 0 };
            D3D11_SUBRESOURCE_DATA init = { sentinel, 0, 0 };
            ID3D11Buffer *sb = nullptr, *stg = nullptr;
            if (FAILED(dev->CreateBuffer(&sbd, &init, &sb))) return false;
            D3D11_BUFFER_DESC stgd = { sizeof(sentinel), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
            if (FAILED(dev->CreateBuffer(&stgd, nullptr, &stg))) { sb->Release(); return false; }

            UINT off = 0;
            ID3D11Buffer *nullB = nullptr;
            D3D11_VIEWPORT vp1 = { 0, 0, 1, 1, 0, 1 };
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->RSSetViewports(1, &vp1);
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
            ctx->VSSetShader(vs, nullptr, 0);
            ctx->GSSetShader(gs, nullptr, 0);
            ctx->PSSetShader(nullptr, nullptr, 0);
            ctx->SOSetTargets(1, &sb, &off);
            ctx->Draw(nDraw, 0);
            ctx->SOSetTargets(1, &nullB, &off);
            ctx->GSSetShader(nullptr, nullptr, 0);
            ctx->CopyResource(stg, sb);
            ctx->Flush();

            D3D11_MAPPED_SUBRESOURCE m = {};
            bool rok = SUCCEEDED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m));
            if (rok) { memcpy(dst, m.pData, sizeof(sentinel)); ctx->Unmap(stg, 0); }
            sb->Release(); stg->Release();
            return rok;
        };

        if (!exec(gsVS, 3, vsOut))   { err = "VS-only SO exec failed"; break; }
        if (!exec(gsReal, 1, gsOut)) { err = "GS+SO exec failed"; break; }
        ok = true;
    } while (false);

    if (gsReal) gsReal->Release();
    if (gsVS) gsVS->Release();
    if (vs) vs->Release();
    return ok;
}

static TestResult test_dx11_stream_output(const TestContext &ctx) {
    const char *name = "dx11.stream_output_vs_and_gs";
    DllGuard h11("d3d11.dll");
    if (!h11) return ctx.skip(name, "dx11", "WARP", "d3d11.dll missing");
    auto create11 = h11.sym<PFN_D3D11CreateDevice>("D3D11CreateDevice");
    if (!create11) return ctx.skip(name, "dx11", "WARP", "D3D11CreateDevice missing");

    Str err;
    D3D11Dev halDev, warpDev;
    if (!halDev.init(create11, D3D_DRIVER_TYPE_HARDWARE, err))
        return ctx.fail(name, "dx11", "WARP", "HAL: " + err);

    float hVS[24] = {}, hGS[24] = {}, wVS[24] = {}, wGS[24] = {};
    if (!run_so_device(halDev.dev, halDev.ctx, hVS, hGS, err))
        return ctx.fail(name, "dx11", "WARP", "HAL: " + err);

    const char *oracle = "WARP";
    Str warpErr;
    bool haveWarp = warpDev.init(create11, D3D_DRIVER_TYPE_WARP, warpErr) &&
                    run_so_device(warpDev.dev, warpDev.ctx, wVS, wGS, warpErr);
    if (!haveWarp) {
        static const float kGoldVS[24] = {
            1.0f, 2.0f, 0.5f, 1.0f,  10.0f, 20.0f, 30.0f, 40.0f,
            2.0f, 3.0f, 0.5f, 1.0f,  11.0f, 21.0f, 31.0f, 41.0f,
            3.0f, 4.0f, 0.5f, 1.0f,  12.0f, 22.0f, 32.0f, 42.0f,
        };
        static const float kGoldGS[24] = {
            1.0f, 2.0f, 0.5f, 1.0f,   10.0f, 20.0f, 30.0f, 40.0f,
            2.0f, 2.0f, 0.5f, 1.0f,  110.0f, 20.0f, 30.0f, 40.0f,
            3.0f, 2.0f, 0.5f, 1.0f,  210.0f, 20.0f, 30.0f, 40.0f,
        };
        memcpy(wVS, kGoldVS, sizeof(wVS));
        memcpy(wGS, kGoldGS, sizeof(wGS));
        oracle = "GOLDEN";
    }

    for (int i = 0; i < 24; ++i) {
        if (fabsf(hVS[i] - wVS[i]) > 1e-4f)
            return ctx.fail(name, "dx11", oracle, fmt_str("VS-SO mismatch[%d]: hal=%.2f ref=%.2f", i, hVS[i], wVS[i]));
        if (fabsf(hGS[i] - wGS[i]) > 1e-4f)
            return ctx.fail(name, "dx11", oracle, fmt_str("GS-SO mismatch[%d]: hal=%.2f ref=%.2f", i, hGS[i], wGS[i]));
    }
    Str msg = haveWarp ? Str("VS-only SO (24f) + GS+SO (24f) exact match vs WARP")
                       : Str("VS-only SO (24f) + GS+SO (24f) exact match vs GOLDEN (WARP fallback: ") + warpErr + ")";
    TestResult r = ctx.pass(name, "dx11", oracle, msg);
    r.hal_crc = crc32_bytes(hGS, sizeof(hGS), crc32_bytes(hVS, sizeof(hVS)));
    r.ref_crc = crc32_bytes(wGS, sizeof(wGS), crc32_bytes(wVS, sizeof(wVS)));
    r.has_crc = true;
    return r;
}

/* ----------------------------------------------------------------------------
 * Test 6: dx11.compute_uav_atomic
 * cs_5_0 RWByteAddressBuffer atomic_iadd + store_raw on FL 11_0 HAL vs WARP
 * ---------------------------------------------------------------------------- */
static bool run_cs_uav(ID3D11Device *dev, ID3D11DeviceContext *ctx, uint32_t out[5], Str &err) {
    if (dev->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) {
        err = "Feature level < 11_0 (CS 5.0 unavailable)";
        return false;
    }
    ID3D11ComputeShader *cs = nullptr;
    ID3D11Buffer *ub = nullptr, *stg = nullptr;
    ID3D11UnorderedAccessView *uav = nullptr;
    bool ok = false;
    do {
        HRESULT hr = dev->CreateComputeShader(kDXBC_CS5_UavAtomic, sizeof(kDXBC_CS5_UavAtomic), nullptr, &cs);
        if (FAILED(hr)) { err = fmt_str("CreateComputeShader hr=0x%08lx", (unsigned long)hr); break; }

        uint32_t zeros[16] = {};
        D3D11_BUFFER_DESC ubd = { 64, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                                  D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0 };
        D3D11_SUBRESOURCE_DATA usd = { zeros, 0, 0 };
        if (FAILED(dev->CreateBuffer(&ubd, &usd, &ub))) { err = "CreateUAVBuf"; break; }

        D3D11_UNORDERED_ACCESS_VIEW_DESC uvd = {};
        uvd.Format = DXGI_FORMAT_R32_TYPELESS;
        uvd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        uvd.Buffer.NumElements = 16;
        uvd.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(dev->CreateUnorderedAccessView(ub, &uvd, &uav))) { err = "CreateUAV"; break; }

        D3D11_BUFFER_DESC sbd = { 64, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
        if (FAILED(dev->CreateBuffer(&sbd, nullptr, &stg))) { err = "CreateStaging"; break; }

        ctx->CSSetShader(cs, nullptr, 0);
        ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        ctx->Dispatch(1, 1, 1);
        ID3D11UnorderedAccessView *nullUav = nullptr;
        ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
        ctx->CopyResource(stg, ub);
        ctx->Flush();

        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) {
            memcpy(out, m.pData, 5 * sizeof(uint32_t));
            ctx->Unmap(stg, 0);
            ok = true;
        } else {
            err = "Map staging failed";
        }
    } while (false);

    if (stg) stg->Release();
    if (uav) uav->Release();
    if (ub) ub->Release();
    if (cs) cs->Release();
    return ok;
}

static TestResult test_dx11_compute_uav(const TestContext &ctx) {
    const char *name = "dx11.compute_uav_atomic";
    DllGuard h11("d3d11.dll");
    if (!h11) return ctx.skip(name, "dx11", "WARP", "d3d11.dll missing");
    auto create11 = h11.sym<PFN_D3D11CreateDevice>("D3D11CreateDevice");
    if (!create11) return ctx.skip(name, "dx11", "WARP", "D3D11CreateDevice missing");

    Str err;
    D3D11Dev halDev, warpDev;
    if (!halDev.init(create11, D3D_DRIVER_TYPE_HARDWARE, err))
        return ctx.fail(name, "dx11", "WARP", "HAL: " + err);
    uint32_t hOut[5] = {}, wOut[5] = { 4, 10, 11, 12, 13 };
    if (!run_cs_uav(halDev.dev, halDev.ctx, hOut, err))
        return ctx.fail(name, "dx11", "WARP", "HAL: " + err);

    // Stock Win7 SP1 WARP only supports FL 10_1 (no cs_5_0); use WARP if FL 11_0+, else GOLDEN
    Str oracle = "GOLDEN";
    if (warpDev.init(create11, D3D_DRIVER_TYPE_WARP, err) && warpDev.fl >= D3D_FEATURE_LEVEL_11_0) {
        uint32_t tmp[5] = {};
        if (run_cs_uav(warpDev.dev, warpDev.ctx, tmp, err)) {
            memcpy(wOut, tmp, sizeof(wOut));
            oracle = "WARP";
        }
    }

    for (int i = 0; i < 5; ++i) {
        if (hOut[i] != wOut[i]) {
            return ctx.fail(name, "dx11", oracle,
                            fmt_str("UAV[%d] mismatch: hal=%u expected=%u (all=[%u,%u,%u,%u,%u])",
                                    i, hOut[i], wOut[i], hOut[0], hOut[1], hOut[2], hOut[3], hOut[4]));
        }
    }
    TestResult r = ctx.pass(name, "dx11", oracle, fmt_str("UAV=[%u,%u,%u,%u,%u]", hOut[0], hOut[1], hOut[2], hOut[3], hOut[4]));
    r.hal_crc = crc32_bytes(hOut, sizeof(hOut));
    r.ref_crc = crc32_bytes(wOut, sizeof(wOut));
    r.has_crc = true;
    return r;
}

/* ----------------------------------------------------------------------------
 * Test 7: dx11.bc1_texture_upload
 * 16x16 BC1 texture (4x4 blocks: TL=red, TR=green, BL=blue, BR=yellow) sampled to 64x64 RT
 * ---------------------------------------------------------------------------- */
static bool render_dx11_bc1(ID3D11Device *dev, ID3D11DeviceContext *ctx, Image &out, Str &err) {
    ID3D11Texture2D *rt = nullptr, *tex = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11SamplerState *samp = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11InputLayout *il = nullptr;
    ID3D11Buffer *vb = nullptr;
    bool ok = false;

    do {
        D3D11_TEXTURE2D_DESC rtd = {};
        rtd.Width = 64; rtd.Height = 64; rtd.MipLevels = 1; rtd.ArraySize = 1;
        rtd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rtd.SampleDesc.Count = 1;
        rtd.Usage = D3D11_USAGE_DEFAULT; rtd.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&rtd, nullptr, &rt)) ||
            FAILED(dev->CreateRenderTargetView(rt, nullptr, &rtv))) { err = "CreateRT"; break; }

        struct BC1Block { uint16_t c0, c1; uint32_t idx; };
        BC1Block blocks[4 * 4];
        for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
                uint16_t c = (by < 2) ? ((bx < 2) ? 0xF800u : 0x07E0u)
                                      : ((bx < 2) ? 0x001Fu : 0xFFE0u);
                blocks[by * 4 + bx] = { c, 0x0000u, 0x00000000u };
            }
        }
        D3D11_TEXTURE2D_DESC txd = {};
        txd.Width = 16; txd.Height = 16; txd.MipLevels = 1; txd.ArraySize = 1;
        txd.Format = DXGI_FORMAT_BC1_UNORM; txd.SampleDesc.Count = 1;
        txd.Usage = D3D11_USAGE_IMMUTABLE; txd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA tsd = { blocks, 4 * 8, 0 };
        if (FAILED(dev->CreateTexture2D(&txd, &tsd, &tex)) ||
            FAILED(dev->CreateShaderResourceView(tex, nullptr, &srv))) { err = "CreateBC1"; break; }

        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev->CreateSamplerState(&sd, &samp)) ||
            FAILED(dev->CreateVertexShader(kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), nullptr, &vs)) ||
            FAILED(dev->CreatePixelShader(kDXBC_PS4_Tex, sizeof(kDXBC_PS4_Tex), nullptr, &ps)) ||
            FAILED(dev->CreateInputLayout(kIED11, 3, kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), &il))) {
            err = "CreateShaders/Sampler"; break;
        }

        Vtx4 q[4] = {
            { -1,  1, 0.5f, 0,0, 1,1,1,1 },
            {  1,  1, 0.5f, 1,0, 1,1,1,1 },
            { -1, -1, 0.5f, 0,1, 1,1,1,1 },
            {  1, -1, 0.5f, 1,1, 1,1,1,1 },
        };
        D3D11_BUFFER_DESC vbd = { sizeof(q), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA vsd = { q, 0, 0 };
        if (FAILED(dev->CreateBuffer(&vbd, &vsd, &vb))) { err = "CreateVB"; break; }

        D3D11_VIEWPORT vp = { 0, 0, 64, 64, 0, 1 };
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        UINT stride = sizeof(Vtx4), off = 0;
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->PSSetSamplers(0, 1, &samp);
        ctx->Draw(4, 0);

        ok = readback_tex11(dev, ctx, rt, 64, 64, out);
        if (!ok) err = "readback";
    } while (false);

    if (vb) vb->Release();
    if (il) il->Release();
    if (ps) ps->Release();
    if (vs) vs->Release();
    if (samp) samp->Release();
    if (srv) srv->Release();
    if (tex) tex->Release();
    if (rtv) rtv->Release();
    if (rt) rt->Release();
    return ok;
}

static TestResult test_dx11_bc1(const TestContext &ctx) {
    return run_d3d11_pixel_test(ctx, "dx11.bc1_texture_upload", render_dx11_bc1, ctx.cfg.tol);
}

/* ----------------------------------------------------------------------------
 * Test 8: dx11.deferred_context_cmdlist
 * Records Clear + Draw on ID3D11DeviceContext (Deferred), replays on Immediate.
 * ---------------------------------------------------------------------------- */
static bool render_dx11_deferred(ID3D11Device *dev, ID3D11DeviceContext *ctx, Image &out, Str &err) {
    ID3D11DeviceContext *def = nullptr;
    ID3D11CommandList *cl = nullptr;
    ID3D11Texture2D *rt = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11InputLayout *il = nullptr;
    ID3D11Buffer *vb = nullptr;
    bool ok = false;

    do {
        HRESULT hr = dev->CreateDeferredContext(0, &def);
        if (FAILED(hr) || !def) { err = fmt_str("CreateDeferredContext hr=0x%08lx", (unsigned long)hr); break; }

        D3D11_TEXTURE2D_DESC rtd = {};
        rtd.Width = 64; rtd.Height = 64; rtd.MipLevels = 1; rtd.ArraySize = 1;
        rtd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rtd.SampleDesc.Count = 1;
        rtd.Usage = D3D11_USAGE_DEFAULT; rtd.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&rtd, nullptr, &rt)) ||
            FAILED(dev->CreateRenderTargetView(rt, nullptr, &rtv))) { err = "CreateRT"; break; }

        if (FAILED(dev->CreateVertexShader(kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), nullptr, &vs)) ||
            FAILED(dev->CreatePixelShader(kDXBC_PS4_Color, sizeof(kDXBC_PS4_Color), nullptr, &ps)) ||
            FAILED(dev->CreateInputLayout(kIED11, 3, kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol), &il))) {
            err = "CreateShaders"; break;
        }

        Vtx4 tri[3] = {
            {  0.0f,  0.75f, 0.5f, 0,0, 1.0f, 0.0f, 0.5f, 1.0f },
            {  0.75f,-0.75f, 0.5f, 0,0, 0.0f, 1.0f, 0.5f, 1.0f },
            { -0.75f,-0.75f, 0.5f, 0,0, 0.2f, 0.5f, 1.0f, 1.0f },
        };
        D3D11_BUFFER_DESC vbd = { sizeof(tri), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA vsd = { tri, 0, 0 };
        if (FAILED(dev->CreateBuffer(&vbd, &vsd, &vb))) { err = "CreateVB"; break; }

        float clr[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
        def->ClearRenderTargetView(rtv, clr);
        D3D11_VIEWPORT vp = { 0, 0, 64, 64, 0, 1 };
        def->RSSetViewports(1, &vp);
        def->OMSetRenderTargets(1, &rtv, nullptr);
        UINT stride = sizeof(Vtx4), off = 0;
        def->IASetInputLayout(il);
        def->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        def->IASetVertexBuffers(0, 1, &vb, &stride, &off);
        def->VSSetShader(vs, nullptr, 0);
        def->PSSetShader(ps, nullptr, 0);
        def->Draw(3, 0);

        hr = def->FinishCommandList(FALSE, &cl);
        if (FAILED(hr) || !cl) { err = fmt_str("FinishCommandList hr=0x%08lx", (unsigned long)hr); break; }
        ctx->ExecuteCommandList(cl, FALSE);

        ok = readback_tex11(dev, ctx, rt, 64, 64, out);
        if (!ok) err = "readback";
    } while (false);

    if (vb) vb->Release();
    if (il) il->Release();
    if (ps) ps->Release();
    if (vs) vs->Release();
    if (rtv) rtv->Release();
    if (rt) rt->Release();
    if (cl) cl->Release();
    if (def) def->Release();
    return ok;
}

static TestResult test_dx11_deferred(const TestContext &ctx) {
    return run_d3d11_pixel_test(ctx, "dx11.deferred_context_cmdlist", render_dx11_deferred, ctx.cfg.tol);
}

} // namespace

void register_dx10_11_tests(Vec<TestCase> &out) {
    out.push_back({ "dx10.draw_blend_srv",            "dx10", test_dx10_draw_blend_srv });
    out.push_back({ "dx10_1.fl10_1_msaa",             "dx10", test_dx10_1_msaa });
    out.push_back({ "dx11.basic_cbuf_tex_srgb_depth", "dx11", test_dx11_composite });
    out.push_back({ "dx11.rgb32_texture2d",           "dx11", test_dx11_rgb32 });
    out.push_back({ "dx11.stream_output_vs_and_gs",   "dx11", test_dx11_stream_output });
    out.push_back({ "dx11.compute_uav_atomic",        "dx11", test_dx11_compute_uav });
    out.push_back({ "dx11.bc1_texture_upload",        "dx11", test_dx11_bc1 });
    out.push_back({ "dx11.deferred_context_cmdlist",  "dx11", test_dx11_deferred });
}

} // namespace vag
