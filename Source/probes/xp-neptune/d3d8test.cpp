// SPDX-License-Identifier: MIT
// XP SP3 Direct3D 8/8.1 regression suite exercising local d3d8.dll -> d3d9.dll:
//   Test 1: XYZRHW + 3D FF T&L draw + CopyRects readback
//   Test 2: D3DPOOL_MANAGED texture + TSS MODULATE
//   Test 3: StateBlock apply + TFACTOR + partial CopyRects
//   Test 4: D3D8 D3DVSD_* declaration + vs_1_1 (no dcl_*) + ps_1_1
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d3d8_min.h"

typedef IDirect3D8 *(WINAPI *PFN_Direct3DCreate8)(UINT);

#define D3DVSD_STREAM(s)     (0x20000000u | (DWORD)(s))
#define D3DVSD_REG(r, t)     (0x40000000u | ((DWORD)(t) << 16) | (DWORD)(r))
#define D3DVSD_END()         0xFFFFFFFFu
#define D3DVSDT_FLOAT3       0x02u
#define D3DVSDT_D3DCOLOR     0x04u

static bool read_pixel(IDirect3DDevice8 *dev, D3DFORMAT fmt, UINT w, UINT h, UINT x, UINT y, int *r, int *g, int *b) {
    IDirect3DSurface8 *bb = NULL, *sys = NULL;
    if (FAILED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return false;
    if (FAILED(dev->CreateImageSurface(w, h, fmt, &sys)) || !sys) { bb->Release(); return false; }
    HRESULT hr = dev->CopyRects(bb, NULL, 0, sys, NULL);
    bb->Release();
    if (FAILED(hr)) { sys->Release(); return false; }
    D3DLOCKED_RECT lr;
    if (FAILED(sys->LockRect(&lr, NULL, D3DLOCK_READONLY))) { sys->Release(); return false; }
    const BYTE *row = (const BYTE *)lr.pBits + (size_t)y * lr.Pitch;
    *b = row[x * 4 + 0]; *g = row[x * 4 + 1]; *r = row[x * 4 + 2];
    sys->UnlockRect(); sys->Release();
    return true;
}

static void setup_base(IDirect3DDevice8 *dev, UINT w, UINT h) {
    D3DVIEWPORT8 vp = { 0, 0, w, h, 0.0f, 1.0f };
    dev->SetViewport(&vp);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    D3DMATRIX id; memset(&id, 0, sizeof(id));
    id._11 = id._22 = id._33 = id._44 = 1.0f;
    dev->SetTransform(D3DTS_WORLD, &id);
    dev->SetTransform(D3DTS_VIEW, &id);
    dev->SetTransform(D3DTS_PROJECTION, &id);
    dev->SetTexture(0, NULL);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
}

int main() {
    HMODULE h8 = LoadLibraryA("C:\\xpnpt\\d3d8.dll");
    if (!h8) h8 = LoadLibraryA("d3d8.dll");
    if (!h8) { printf("FAIL: could not load d3d8.dll\n"); return 1; }
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(h8, path, MAX_PATH);
    printf("Loaded d3d8.dll: %s\n", path);
    PFN_Direct3DCreate8 create8 = (PFN_Direct3DCreate8)GetProcAddress(h8, "Direct3DCreate8");
    if (!create8) { printf("FAIL: missing Direct3DCreate8\n"); return 1; }
    IDirect3D8 *d3d = create8(D3D8_SDK_VERSION);
    if (!d3d) { printf("FAIL: Direct3DCreate8 returned NULL\n"); return 1; }

    D3DCAPS8 caps;
    memset(&caps, 0, sizeof(caps));
    if (FAILED(d3d->GetDeviceCaps(0, D3DDEVTYPE_HAL, &caps))) { printf("FAIL: GetDeviceCaps\n"); return 2; }
    printf("D3DCAPS8: VS=0x%08lx PS=0x%08lx MaxTex=%lu\n",
           (unsigned long)caps.VertexShaderVersion, (unsigned long)caps.PixelShaderVersion,
           (unsigned long)caps.MaxSimultaneousTextures);

    WNDCLASSA wc; memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "XpD3D8Test";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("XpD3D8Test", "d3d8test", WS_POPUP, 0, 0, 64, 64, NULL, NULL, wc.hInstance, NULL);
    D3DPRESENT_PARAMETERS8 pp; memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth = 64; pp.BackBufferHeight = 64; pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1; pp.SwapEffect = D3DSWAPEFFECT_COPY; pp.hDeviceWindow = hwnd; pp.Windowed = TRUE;

    IDirect3DDevice8 *dev = NULL;
    if (FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev)) || !dev) {
        printf("FAIL: CreateDevice\n"); return 3;
    }

    int passed = 0, r = 0, g = 0, b = 0;

    /* Test 1: XYZRHW + FF 3D T&L */
    setup_base(dev, 64, 64);
    dev->Clear(0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(32, 16, 48), 1.0f, 0);
    dev->BeginScene();
    struct V2D { float x, y, z, rhw; D3DCOLOR c; };
    V2D q2d[4] = {
        { 7.5f, 7.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        { 23.5f, 7.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        { 7.5f, 23.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        { 23.5f, 23.5f, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
    };
    dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q2d, sizeof(V2D));
    struct V3D { float x, y, z; D3DCOLOR c; };
    V3D q3d[4] = {
        { 0.25f, 0.5f, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
        { 0.75f, 0.5f, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
        { 0.25f, 0.0f, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
        { 0.75f, 0.0f, 0.5f, D3DCOLOR_XRGB(0, 255, 255) },
    };
    dev->SetVertexShader(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q3d, sizeof(V3D));
    dev->EndScene();
    bool ok1 = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 15, 15, &r, &g, &b) && (r < 20 && g > 220 && b < 20);
    int r2 = 0, g2 = 0, b2 = 0;
    ok1 = ok1 && read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 48, 24, &r2, &g2, &b2) && (r2 < 20 && g2 > 220 && b2 > 220);
    printf("Test1(DX8-XYZRHW+TL): 2d=(%d,%d,%d) 3d=(%d,%d,%d) %s\n", r, g, b, r2, g2, b2, ok1 ? "PASS" : "FAIL");
    passed += ok1 ? 1 : 0;

    /* Test 2: MANAGED texture + TSS MODULATE */
    bool ok2 = false;
    IDirect3DTexture8 *tex = NULL;
    if (SUCCEEDED(dev->CreateTexture(2, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex)) && tex) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(tex->LockRect(0, &lr, NULL, 0))) {
            for (int y = 0; y < 2; ++y) {
                DWORD *row = (DWORD *)((BYTE *)lr.pBits + y * lr.Pitch);
                row[0] = row[1] = D3DCOLOR_ARGB(255, 255, 128, 0);
            }
            tex->UnlockRect(0);
        }
        setup_base(dev, 64, 64);
        dev->SetTexture(0, tex);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)17 /* D3DTSS_MINFILTER */, D3DTEXF_POINT);
        dev->SetTextureStageState(0, (D3DTEXTURESTAGESTATETYPE)16 /* D3DTSS_MAGFILTER */, D3DTEXF_POINT);
        struct V2T { float x, y, z, rhw; D3DCOLOR c; float u, v; };
        V2T qt[4] = {
            { 0, 0, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 0, 0 },
            { 64, 0, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 1, 0 },
            { 0, 64, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 0, 1 },
            { 64, 64, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 1, 1 },
        };
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
        dev->BeginScene();
        dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qt, sizeof(V2T));
        dev->EndScene();
        ok2 = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 32, 32, &r, &g, &b) &&
              (r >= 115 && r <= 140 && g >= 115 && g <= 140 && b < 15);
        printf("Test2(DX8-TSS-Modulate): rgb=(%d,%d,%d) %s\n", r, g, b, ok2 ? "PASS" : "FAIL");
        dev->SetTexture(0, NULL);
        tex->Release();
    }
    passed += ok2 ? 1 : 0;

    /* Test 3: StateBlock + TFACTOR */
    bool ok3 = false;
    DWORD sb = 0;
    setup_base(dev, 64, 64);
    dev->BeginStateBlock();
    dev->SetRenderState(D3DRS_TEXTUREFACTOR, D3DCOLOR_XRGB(64, 192, 255));
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
    if (SUCCEEDED(dev->EndStateBlock(&sb)) && sb) {
        dev->SetRenderState(D3DRS_TEXTUREFACTOR, D3DCOLOR_XRGB(0, 0, 0));
        dev->ApplyStateBlock(sb);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
        dev->BeginScene();
        V2D qf[4] = {
            { 0, 0, 0.5f, 1.0f, 0 }, { 64, 0, 0.5f, 1.0f, 0 },
            { 0, 64, 0.5f, 1.0f, 0 }, { 64, 64, 0.5f, 1.0f, 0 },
        };
        dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qf, sizeof(V2D));
        dev->EndScene();
        ok3 = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 32, 32, &r, &g, &b) &&
              (r >= 55 && r <= 75 && g >= 180 && g <= 205 && b >= 245);
        dev->DeleteStateBlock(sb);
        printf("Test3(DX8-StateBlock+TFACTOR): rgb=(%d,%d,%d) %s\n", r, g, b, ok3 ? "PASS" : "FAIL");
    } else {
        printf("Test3(DX8-StateBlock+TFACTOR): EndStateBlock FAIL\n");
    }
    passed += ok3 ? 1 : 0;

    /* Test 4: D3D8 D3DVSD_* declaration + vs_1_1 (no dcl_*) + ps_1_1 */
    bool ok4 = false;
    {
        static const DWORD decl[] = {
            D3DVSD_STREAM(0),
            D3DVSD_REG(0, D3DVSDT_FLOAT3),
            D3DVSD_REG(5, D3DVSDT_D3DCOLOR),
            D3DVSD_END()
        };
        static const DWORD vs11[] = {
            0xFFFE0101u,                                        /* vs_1_1 */
            0x00000001u, 0xC00F0000u, 0x90E40000u,              /* mov oPos, v0 */
            0x00000001u, 0xD00F0000u, 0x90E40005u,              /* mov oD0, v5 */
            0x0000FFFFu
        };
        static const DWORD ps11[] = {
            0xFFFF0101u,                                        /* ps_1_1 */
            0x00000001u, 0x800F0000u, 0x90E40000u,              /* mov r0, v0 */
            0x0000FFFFu
        };
        DWORD hVS = 0, hPS = 0;
        if (SUCCEEDED(dev->CreateVertexShader(decl, vs11, &hVS, 0)) &&
            SUCCEEDED(dev->CreatePixelShader(ps11, &hPS))) {
            V3D qvs[4] = {
                { -1, 1, 0.5f, D3DCOLOR_XRGB(255, 0, 128) },
                {  1, 1, 0.5f, D3DCOLOR_XRGB(255, 0, 128) },
                { -1,-1, 0.5f, D3DCOLOR_XRGB(255, 0, 128) },
                {  1,-1, 0.5f, D3DCOLOR_XRGB(255, 0, 128) },
            };
            dev->SetVertexShader(hVS);
            dev->SetPixelShader(hPS);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
            dev->BeginScene();
            dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, qvs, sizeof(V3D));
            dev->EndScene();
            ok4 = read_pixel(dev, D3DFMT_X8R8G8B8, 64, 64, 32, 32, &r, &g, &b) &&
                  (r > 240 && g < 15 && b >= 115 && b <= 140);
            dev->SetPixelShader(0);
            dev->DeletePixelShader(hPS);
            dev->DeleteVertexShader(hVS);
            printf("Test4(DX8-VSD+VS1.1+PS1.1): rgb=(%d,%d,%d) %s\n", r, g, b, ok4 ? "PASS" : "FAIL");
        } else {
            printf("Test4(DX8-VSD+VS1.1+PS1.1): shader create FAIL\n");
        }
    }
    passed += ok4 ? 1 : 0;

    printf("SUMMARY8: %d/4 PASS\n", passed);
    dev->Release();
    d3d->Release();
    DestroyWindow(hwnd);
    FreeLibrary(h8);
    return (passed == 4) ? 0 : 1;
}
