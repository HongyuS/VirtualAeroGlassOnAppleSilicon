// SPDX-License-Identifier: MIT
// XP SP3 DirectDraw 7 + Direct3D 7 regression suite exercising local ddraw.dll -> d3d9.dll:
//   Test 1: DirectDrawCreateEx + EnumDisplayModes + Primary/BackBuffer Flip
//   Test 2: DD7 Blt(DDBLT_COLORFILL) + Lock verification
//   Test 3: D3D7 XYZRHW + 3D FF T&L draw + Lock readback
//   Test 4: D3D7 RGB565 texture + TSS MODULATE
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include "ddraw7_min.h"

typedef HRESULT (WINAPI *PFN_DirectDrawCreateEx)(GUID *, LPVOID *, REFIID, IUnknown *);

static UINT g_modeCount = 0;
static HRESULT WINAPI enum_modes_cb(DDSURFACEDESC2_7 *, LPVOID) {
    ++g_modeCount;
    return DDENUMRET_OK;
}

static bool read_pixel32(IDirectDrawSurface7 *s, UINT x, UINT y, int *r, int *g, int *b) {
    DDSURFACEDESC2_7 d; memset(&d, 0, sizeof(d)); d.dwSize = sizeof(d);
    if (FAILED(s->Lock(NULL, &d, 0, NULL))) return false;
    const BYTE *row = (const BYTE *)d.lpSurface + (size_t)y * d.lPitch;
    *b = row[x * 4 + 0]; *g = row[x * 4 + 1]; *r = row[x * 4 + 2];
    s->Unlock(NULL);
    return true;
}

static int lifetime_probe(const char *library) {
    static const IID unknown = { 0, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };
    // Use the caller-selected app-local DLL, never the XP system DirectDraw.
    if (!library[0] || library[1] != ':' || library[2] != '\\') {
        fprintf(stderr, "usage: ddrawtest --lifetime <absolute app-local ddraw.dll path>\n");
        return 2;
    }
    HMODULE module = LoadLibraryA(library);
    PFN_DirectDrawCreateEx createEx = module ?
        (PFN_DirectDrawCreateEx)GetProcAddress(module, "DirectDrawCreateEx") : NULL;
    if (!createEx) {
        fprintf(stderr, "FAIL: cannot load the selected app-local DirectDraw DLL\n");
        if (module) FreeLibrary(module);
        return 2;
    }

    for (unsigned i = 0; i < 32; ++i) {
        IDirectDraw7 *dd = NULL, *back = NULL;
        IDirect3D7 *d3d = NULL;
        IUnknown *fromDD = NULL, *fromD3D = NULL;
        if (FAILED(createEx(NULL, (LPVOID *)&dd, VAG_IID_IDirectDraw7, NULL)) || !dd ||
            FAILED(dd->QueryInterface(VAG_IID_IDirect3D7, (void **)&d3d)) || !d3d ||
            FAILED(dd->QueryInterface(unknown, (void **)&fromDD)) || !fromDD ||
            FAILED(d3d->QueryInterface(unknown, (void **)&fromD3D)) || !fromD3D ||
            fromDD != fromD3D) {
            fprintf(stderr, "FAIL iteration %u: inconsistent interface identity\n", i);
            // Do not release through a broken interface on a failed test.
            return 1;
        }
        if (fromD3D->Release() != 3 || fromDD->Release() != 2 ||
            d3d->AddRef() != 3 || d3d->Release() != 2 ||
            FAILED(d3d->QueryInterface(VAG_IID_IDirectDraw7, (void **)&back)) ||
            back != dd || back->Release() != 2) {
            fprintf(stderr, "FAIL iteration %u: inconsistent shared reference lifetime\n", i);
            return 1;
        }
        bool released = (i & 1) ? (d3d->Release() == 1 && dd->Release() == 0)
                                : (dd->Release() == 1 && d3d->Release() == 0);
        if (!released) {
            fprintf(stderr, "FAIL iteration %u: inconsistent final release\n", i);
            return 1;
        }
    }
    FreeLibrary(module);
    printf("D3D7 COM lifetime and IUnknown identity: 32/32 PASS\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--lifetime")) return lifetime_probe(argv[2]);
    HMODULE hDD = LoadLibraryA("C:\\xpnpt\\ddraw.dll");
    if (!hDD) hDD = LoadLibraryA("ddraw.dll");
    if (!hDD) { printf("FAIL: could not load ddraw.dll\n"); return 1; }
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(hDD, path, MAX_PATH);
    printf("Loaded ddraw.dll: %s\n", path);
    PFN_DirectDrawCreateEx createEx = (PFN_DirectDrawCreateEx)GetProcAddress(hDD, "DirectDrawCreateEx");
    if (!createEx) { printf("FAIL: missing DirectDrawCreateEx\n"); return 1; }

    WNDCLASSA wc; memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "XpDD7Test";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("XpDD7Test", "ddrawtest", WS_POPUP, 0, 0, 64, 64, NULL, NULL, wc.hInstance, NULL);

    IDirectDraw7 *dd = NULL;
    if (FAILED(createEx(NULL, (LPVOID *)&dd, VAG_IID_IDirectDraw7, NULL)) || !dd) {
        printf("FAIL: DirectDrawCreateEx\n"); return 2;
    }
    dd->SetCooperativeLevel(hwnd, DDSCL_NORMAL);
    dd->EnumDisplayModes(0, NULL, NULL, enum_modes_cb);

    DDSURFACEDESC2_7 pd; memset(&pd, 0, sizeof(pd));
    pd.dwSize = sizeof(pd);
    pd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_BACKBUFFERCOUNT;
    pd.dwWidth = 64; pd.dwHeight = 64; pd.dwBackBufferCount = 1;
    pd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_3DDEVICE;
    IDirectDrawSurface7 *prim = NULL, *bb = NULL;
    DDSCAPS2_7 bbc; memset(&bbc, 0, sizeof(bbc)); bbc.dwCaps = DDSCAPS_BACKBUFFER;
    int passed = 0, r = 0, g = 0, b = 0;

    bool ok1 = SUCCEEDED(dd->CreateSurface(&pd, &prim, NULL)) && prim &&
               SUCCEEDED(prim->GetAttachedSurface(&bbc, &bb)) && bb && (g_modeCount >= 6);
    printf("Test1(DD7-Create+Enum+Flip): modes=%u %s\n", g_modeCount, ok1 ? "PASS" : "FAIL");
    passed += ok1 ? 1 : 0;

    /* Test 2: DD7 Blt ColorFill */
    bool ok2 = false;
    if (bb) {
        DDBLTFX7 fx; memset(&fx, 0, sizeof(fx)); fx.dwSize = sizeof(fx); fx.dwFillColor = 0x0020A0E0u;
        ok2 = SUCCEEDED(bb->Blt(NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx)) &&
              read_pixel32(bb, 32, 32, &r, &g, &b) && (r == 0x20 && g == 0xA0 && b == 0xE0);
        printf("Test2(DD7-Blt-ColorFill): rgb=(%d,%d,%d) %s\n", r, g, b, ok2 ? "PASS" : "FAIL");
    }
    passed += ok2 ? 1 : 0;

    /* Test 3: D3D7 XYZRHW + 3D FF T&L */
    bool ok3 = false;
    IDirect3D7 *d3d7 = NULL;
    IDirect3DDevice7 *dev7 = NULL;
    if (bb && SUCCEEDED(dd->QueryInterface(VAG_IID_IDirect3D7, (void **)&d3d7)) && d3d7 &&
        SUCCEEDED(d3d7->CreateDevice(VAG_IID_IDirect3DTnLHalDevice, bb, &dev7)) && dev7) {
        D3DVIEWPORT7 vp = { 0, 0, 64, 64, 0.0f, 1.0f };
        dev7->SetViewport(&vp);
        dev7->SetRenderState(D3DRS_LIGHTING, FALSE);
        dev7->SetRenderState(D3DRS_ZENABLE, FALSE);
        dev7->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev7->SetTexture(0, NULL);
        dev7->Clear(0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(16, 16, 32), 1.0f, 0);
        dev7->BeginScene();
        struct V2D { float x, y, z, rhw; D3DCOLOR c; };
        V2D q2[4] = {
            { 8, 8, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
            { 24, 8, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
            { 8, 24, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
            { 24, 24, 0.5f, 1.0f, D3DCOLOR_XRGB(0, 255, 0) },
        };
        dev7->DrawPrimitive(D3DPT_TRIANGLESTRIP, D3DFVF_XYZRHW | D3DFVF_DIFFUSE, q2, 4, 0);
        dev7->EndScene();
        prim->Flip(NULL, 0);
        ok3 = read_pixel32(bb, 16, 16, &r, &g, &b) && (r < 20 && g > 220 && b < 20);
        printf("Test3(D3D7-XYZRHW): rgb=(%d,%d,%d) %s\n", r, g, b, ok3 ? "PASS" : "FAIL");
    } else {
        printf("Test3(D3D7-XYZRHW): CreateDevice FAIL\n");
    }
    passed += ok3 ? 1 : 0;

    /* Test 4: D3D7 RGB565 texture + TSS MODULATE */
    bool ok4 = false;
    if (dev7 && bb) {
        DDSURFACEDESC2_7 td; memset(&td, 0, sizeof(td));
        td.dwSize = sizeof(td);
        td.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
        td.dwWidth = 2; td.dwHeight = 2;
        td.ddsCaps.dwCaps = DDSCAPS_TEXTURE;
        td.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT7);
        td.ddpfPixelFormat.dwFlags = DDPF_RGB;
        td.ddpfPixelFormat.dwRGBBitCount = 16;
        td.ddpfPixelFormat.dwRBitMask = 0xF800u;
        td.ddpfPixelFormat.dwGBitMask = 0x07E0u;
        td.ddpfPixelFormat.dwBBitMask = 0x001Fu;
        IDirectDrawSurface7 *tex = NULL;
        if (SUCCEEDED(dd->CreateSurface(&td, &tex, NULL)) && tex) {
            DDSURFACEDESC2_7 ld; memset(&ld, 0, sizeof(ld)); ld.dwSize = sizeof(ld);
            if (SUCCEEDED(tex->Lock(NULL, &ld, 0, NULL))) {
                for (int y = 0; y < 2; ++y) {
                    WORD *row = (WORD *)((BYTE *)ld.lpSurface + y * ld.lPitch);
                    row[0] = row[1] = 0xF800u; /* pure red in RGB565 */
                }
                tex->Unlock(NULL);
            }
            dev7->SetTexture(0, tex);
            dev7->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
            dev7->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            dev7->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
            dev7->SetTextureStageState(0, D3DTSS7_MINFILTER, D3DTEXF_POINT);
            dev7->SetTextureStageState(0, D3DTSS7_MAGFILTER, D3DTEXF_POINT);
            struct V2T { float x, y, z, rhw; D3DCOLOR c; float u, v; };
            V2T qt[4] = {
                { 0, 0, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 0, 0 },
                { 64, 0, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 1, 0 },
                { 0, 64, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 0, 1 },
                { 64, 64, 0.5f, 1.0f, D3DCOLOR_XRGB(128, 255, 255), 1, 1 },
            };
            dev7->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
            dev7->BeginScene();
            dev7->DrawPrimitive(D3DPT_TRIANGLESTRIP, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1, qt, 4, 0);
            dev7->EndScene();
            prim->Flip(NULL, 0);
            ok4 = read_pixel32(bb, 32, 32, &r, &g, &b) && (r >= 115 && r <= 140 && g < 15 && b < 15);
            printf("Test4(D3D7-RGB565-Tex): rgb=(%d,%d,%d) %s\n", r, g, b, ok4 ? "PASS" : "FAIL");
            dev7->SetTexture(0, NULL);
            tex->Release();
        }
    }
    passed += ok4 ? 1 : 0;

    printf("SUMMARY7: %d/4 PASS\n", passed);
    if (dev7) dev7->Release();
    if (d3d7) d3d7->Release();
    if (bb) bb->Release();
    if (prim) prim->Release();
    dd->Release();
    DestroyWindow(hwnd);
    FreeLibrary(hDD);
    return (passed == 4) ? 0 : 1;
}
