// SPDX-License-Identifier: MIT
// Lightweight DirectDraw 7 + Direct3D 7 -> Direct3D 9 wrapper for XP Neptune.
// Reuses the local d3d9.dll (Neptune v2 streaming ring + Triton + DXMT/Metal).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d9.h>
#include <d3d9types.h>
#include <stddef.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>
#include "ddraw7_min.h"

static HMODULE g_hDDMod = NULL;
static HMODULE g_hD3D9Mod = NULL;
static FILE *g_traceDD = NULL;
static bool g_traceDDInit = false;

static void traceDD(const char *fmt, ...) {
    if (!g_traceDDInit) {
        g_traceDDInit = true;
        char path[MAX_PATH];
        if (GetEnvironmentVariableA("VAG_XPDDRAW_TRACE", path, sizeof(path)) > 0 ||
            GetEnvironmentVariableA("VAG_XPD3D9_TRACE", path, sizeof(path)) > 0) {
            g_traceDD = fopen(path, "a");
        }
    }
    if (!g_traceDD) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_traceDD, fmt, ap);
    va_end(ap);
    fflush(g_traceDD);
}

typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT);

static HMODULE load_local_d3d9() {
    if (g_hD3D9Mod) return g_hD3D9Mod;
    // Optional app-local wrappers are deployed with their matching sibling.
    static const WCHAR backend[] = L"d3d9.dll";
    WCHAR path[MAX_PATH];
    DWORD length = g_hDDMod ? GetModuleFileNameW(g_hDDMod, path, MAX_PATH) : 0;
    // Windows XP may not terminate a truncated module path.
    if (!length || length >= MAX_PATH) return NULL;
    WCHAR *slash = wcsrchr(path, L'\\');
    if (!slash) return NULL;
    size_t prefix = (size_t)(slash + 1 - path);
    if (prefix > MAX_PATH - sizeof(backend) / sizeof(backend[0])) return NULL;
    memcpy(path + prefix, backend, sizeof(backend));
    g_hD3D9Mod = LoadLibraryW(path);
    return g_hD3D9Mod;
}

/* ---- Helpers ---- */
static void fill_pf_rgb(DDPIXELFORMAT7 *pf, DWORD bits, DWORD r, DWORD g, DWORD b, DWORD a) {
    memset(pf, 0, sizeof(*pf));
    pf->dwSize = sizeof(*pf);
    pf->dwFlags = DDPF_RGB | (a ? DDPF_ALPHAPIXELS : 0u);
    pf->dwRGBBitCount = bits;
    pf->dwRBitMask = r; pf->dwGBitMask = g; pf->dwBBitMask = b; pf->dwRGBAlphaBitMask = a;
}

static void fill_pf_fourcc(DDPIXELFORMAT7 *pf, DWORD fourcc) {
    memset(pf, 0, sizeof(*pf));
    pf->dwSize = sizeof(*pf);
    pf->dwFlags = DDPF_FOURCC;
    pf->dwFourCC = fourcc;
}

static void fill_pf_z(DDPIXELFORMAT7 *pf, DWORD bits, DWORD stencilBits, DWORD zmask, DWORD smask) {
    memset(pf, 0, sizeof(*pf));
    pf->dwSize = sizeof(*pf);
    pf->dwFlags = DDPF_ZBUFFER | (smask ? DDPF_STENCILBUFFER : 0u);
    pf->dwZBufferBitDepth = bits;
    pf->dwStencilBitDepth = stencilBits;
    pf->dwZBitMask = zmask;
    pf->dwStencilBitMask = smask;
}

static D3DFORMAT pf_to_d3dfmt(const DDPIXELFORMAT7 &pf) {
    if (pf.dwFlags & DDPF_FOURCC) {
        return (D3DFORMAT)pf.dwFourCC;
    }
    if (pf.dwFlags & DDPF_ZBUFFER) {
        if (pf.dwZBufferBitDepth == 16) return D3DFMT_D16;
        if (pf.dwStencilBitMask) return D3DFMT_D24S8;
        return D3DFMT_D24X8;
    }
    if (pf.dwRGBBitCount == 16) {
        if (pf.dwRGBAlphaBitMask == 0x8000u) return D3DFMT_A1R5G5B5;
        if (pf.dwRGBAlphaBitMask == 0xF000u) return D3DFMT_A4R4G4B4;
        if (pf.dwGBitMask == 0x03E0u) return D3DFMT_X1R5G5B5;
        return D3DFMT_R5G6B5;
    }
    if (pf.dwRGBBitCount == 24) return D3DFMT_R8G8B8;
    return (pf.dwRGBAlphaBitMask != 0) ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8;
}

static UINT fmt_pitch(D3DFORMAT fmt, UINT w) {
    switch (fmt) {
    case D3DFMT_DXT1: return ((w + 3u) / 4u) * 8u;
    case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5:
        return ((w + 3u) / 4u) * 16u;
    case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5:
    case D3DFMT_A4R4G4B4: case D3DFMT_D16:
        return w * 2u;
    case D3DFMT_R8G8B8: return w * 3u;
    default: return w * 4u;
    }
}

static UINT fmt_bytes(D3DFORMAT fmt, UINT w, UINT h) {
    if (fmt == D3DFMT_DXT1 || fmt == D3DFMT_DXT2 || fmt == D3DFMT_DXT3 ||
        fmt == D3DFMT_DXT4 || fmt == D3DFMT_DXT5) {
        return fmt_pitch(fmt, w) * ((h + 3u) / 4u);
    }
    return fmt_pitch(fmt, w) * h;
}

static UINT fvf_stride(DWORD fvf) {
    UINT s = 0;
    DWORD pos = fvf & D3DFVF_POSITION_MASK;
    if (pos == D3DFVF_XYZ) s += 12;
    else if (pos == D3DFVF_XYZRHW) s += 16;
    else if (pos == D3DFVF_XYZB1) s += 16;
    else if (pos == D3DFVF_XYZB2) s += 20;
    else if (pos == D3DFVF_XYZB3) s += 24;
    else if (pos == D3DFVF_XYZB4) s += 28;
    else if (pos == D3DFVF_XYZB5) s += 32;
    if (fvf & D3DFVF_NORMAL) s += 12;
    if (fvf & D3DFVF_DIFFUSE) s += 4;
    if (fvf & D3DFVF_SPECULAR) s += 4;
    UINT nTex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (UINT i = 0; i < nTex; ++i) {
        DWORD tsz = (fvf >> (16 + i * 2)) & 3u;
        if (tsz == 0) s += 8;      /* 2 floats */
        else if (tsz == 1) s += 12; /* 3 floats */
        else if (tsz == 2) s += 16; /* 4 floats */
        else s += 4;                /* 1 float */
    }
    return s;
}

static UINT calc_prim_count(D3DPRIMITIVETYPE pt, UINT count) {
    switch (pt) {
    case D3DPT_POINTLIST:     return count;
    case D3DPT_LINELIST:      return count / 2u;
    case D3DPT_LINESTRIP:     return count > 1u ? count - 1u : 0u;
    case D3DPT_TRIANGLELIST:  return count / 3u;
    case D3DPT_TRIANGLESTRIP: return count > 2u ? count - 2u : 0u;
    case D3DPT_TRIANGLEFAN:   return count > 2u ? count - 2u : 0u;
    default:                  return 0u;
    }
}

static void fill_d3d7_caps(D3DDEVICEDESC7 *d, const GUID &guid) {
    memset(d, 0, sizeof(*d));
    d->dwDevCaps = 0x00000010u /* EXECUTESYSTEMMEMORY */ |
                   0x00000020u /* EXECUTEVIDEOMEMORY */ |
                   0x00000040u /* TLVERTEXSYSTEMMEMORY */ |
                   0x00000080u /* TLVERTEXVIDEOMEMORY */ |
                   0x00000200u /* TEXTURESYSTEMMEMORY */ |
                   0x00000400u /* TEXTUREVIDEOMEMORY */ |
                   0x00000800u /* DRAWPRIMTLVERTEX */ |
                   0x00002000u /* DRAWPRIMITIVES2 */ |
                   0x00008000u /* DRAWPRIMITIVES2EX */ |
                   0x00010000u /* HWTRANSFORMANDLIGHT */ |
                   0x00040000u /* CANBLTSYSTONONLOCAL */ |
                   0x00080000u /* HWRASTERIZATION */;
    d->dpcTriCaps.dwSize = sizeof(D3DPRIMCAPS7);
    d->dpcTriCaps.dwMiscCaps = 0x00000010u /* MASKZ */ | 0x00000020u /* CULLNONE */ | 0x00000040u /* CULLCW */ | 0x00000080u /* CULLCCW */;
    d->dpcTriCaps.dwRasterCaps = 0x00000001u /* DITHER */ | 0x00000010u /* ZTEST */ | 0x00000080u /* FOGVERTEX */ | 0x00000100u /* FOGTABLE */ | 0x00020000u /* ANISOTROPY */ | 0x00004000u /* MIPMAPLODBIAS */;
    d->dpcTriCaps.dwZCmpCaps = 0xFFu;
    d->dpcTriCaps.dwAlphaCmpCaps = 0xFFu;
    d->dpcTriCaps.dwSrcBlendCaps = 0x1FFFu;
    d->dpcTriCaps.dwDestBlendCaps = 0x1FFFu;
    d->dpcTriCaps.dwShadeCaps = 0x00000008u | 0x00000200u | 0x00002000u | 0x00020000u | 0x00080000u; /* GOURAUD */
    d->dpcTriCaps.dwTextureCaps = 0x00000001u /* PERSPECTIVE */ | 0x00000004u /* ALPHA */ | 0x00000020u /* TRANSPARENCY */ | 0x00000040u /* BORDER */ | 0x00000400u /* CUBEMAP */ | 0x00000800u /* MIPCUBEMAP */ | 0x00000080u /* NONPOW2CONDITIONAL */;
    d->dpcTriCaps.dwTextureFilterCaps = 0x07000707u; /* POINT/LINEAR/MIP/ANISO */
    d->dpcTriCaps.dwTextureBlendCaps = 0xFFu;
    d->dpcTriCaps.dwTextureAddressCaps = 0x1Fu;
    d->dpcLineCaps = d->dpcTriCaps;
    d->dwDeviceRenderBitDepth = 0x00000500u; /* DDBD_16 | DDBD_32 */
    d->dwDeviceZBufferBitDepth = 0x00000700u; /* DDBD_16 | DDBD_24 | DDBD_32 */
    d->dwMinTextureWidth = d->dwMinTextureHeight = 1;
    d->dwMaxTextureWidth = d->dwMaxTextureHeight = 4096;
    d->dwMaxTextureRepeat = 8192;
    d->dwMaxTextureAspectRatio = 4096;
    d->dwMaxAnisotropy = 16;
    d->dwStencilCaps = 0xFFu;
    d->dwFVFCaps = 8u;
    d->dwTextureOpCaps = 0x00FFFFFFu;
    d->wMaxTextureBlendStages = 8;
    d->wMaxSimultaneousTextures = 8;
    d->dwMaxActiveLights = 8;
    d->dvMaxVertexW = 1e10f;
    d->deviceGUID = guid;
    d->wMaxUserClipPlanes = 6;
    d->wMaxVertexBlendMatrices = 4;
    d->dwVertexProcessingCaps = 0x3Fu;
}

/* Forward declarations */
class XpDD7;
class XpDD7Surface;
class XpDD7Clipper;
class XpDD7Palette;
class XpD3D7;
class XpD3D7Device;
class XpD3D7VB;

class XpDD7Clipper : public IDirectDrawClipper {
public:
    LONG refs;
    HWND hwnd;
    XpDD7Clipper() : refs(1), hwnd(NULL) {}
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == VAG_IID_IDirectDrawClipper) { *ppv = this; AddRef(); return S_OK; }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetClipList)(LPRECT, LPRGNDATA, LPDWORD) { return DDERR_NOCLIPPER; }
    STDMETHOD(GetHWnd)(HWND *pH) { if (!pH) return DDERR_INVALIDPARAMS; *pH = hwnd; return DD_OK; }
    STDMETHOD(Initialize)(IDirectDraw7 *, DWORD) { return DD_OK; }
    STDMETHOD(IsClipListChanged)(BOOL *pB) { if (pB) *pB = FALSE; return DD_OK; }
    STDMETHOD(SetClipList)(LPRGNDATA, DWORD) { return DD_OK; }
    STDMETHOD(SetHWnd)(DWORD, HWND h) { hwnd = h; return DD_OK; }
};

class XpDD7Palette : public IDirectDrawPalette {
public:
    LONG refs;
    PALETTEENTRY entries[256];
    XpDD7Palette(LPPALETTEENTRY p) : refs(1) {
        memset(entries, 0, sizeof(entries));
        if (p) memcpy(entries, p, sizeof(entries));
    }
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == VAG_IID_IDirectDrawPalette) { *ppv = this; AddRef(); return S_OK; }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetCaps)(LPDWORD pC) { if (pC) *pC = 0x04; return DD_OK; }
    STDMETHOD(GetEntries)(DWORD, DWORD start, DWORD cnt, LPPALETTEENTRY p) {
        if (!p || start + cnt > 256) return DDERR_INVALIDPARAMS;
        memcpy(p, entries + start, cnt * sizeof(PALETTEENTRY)); return DD_OK;
    }
    STDMETHOD(Initialize)(IDirectDraw7 *, DWORD, LPPALETTEENTRY) { return DD_OK; }
    STDMETHOD(SetEntries)(DWORD, DWORD start, DWORD cnt, LPPALETTEENTRY p) {
        if (!p || start + cnt > 256) return DDERR_INVALIDPARAMS;
        memcpy(entries + start, p, cnt * sizeof(PALETTEENTRY)); return DD_OK;
    }
};

class XpDD7Surface : public IDirectDrawSurface7 {
public:
    LONG refs;
    XpDD7 *dd;
    DDSURFACEDESC2_7 desc;
    D3DFORMAT fmt;
    UINT width, height, pitch;
    BYTE *pixels;
    bool hasColorKey;
    DDCOLORKEY7 ckSrcBlt, ckDstBlt;
    XpDD7Surface *attachedBB;
    XpDD7Surface *attachedZ;
    XpDD7Surface *parentTex;
    XpDD7Clipper *clipper;
    XpDD7Palette *palette;
    IDirect3DTexture9 *tex9;
    bool texDirty;
    bool mipDirty;
    bool isPrimary, isBackbuffer, isTexture, isZBuffer;

    XpDD7Surface(XpDD7 *owner, const DDSURFACEDESC2_7 *d);
    ~XpDD7Surface();
    IDirect3DTexture9 *EnsureTex9(IDirect3DDevice9 *dev9);
    void SyncFromBackbuffer();

    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == VAG_IID_IDirectDrawSurface7 || riid == VAG_IID_IDirectDrawSurface4) { *ppv = this; AddRef(); return S_OK; }
        traceDD("Surface::QueryInterface UNSUP {%08lx-%04x-%04x-...}\n",
                (unsigned long)riid.Data1, (unsigned long)riid.Data2, (unsigned long)riid.Data3);
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(AddAttachedSurface)(IDirectDrawSurface7 *pS) {
        XpDD7Surface *s = (XpDD7Surface *)pS;
        if (!s) return DDERR_INVALIDPARAMS;
        if (s->isZBuffer) { if (attachedZ) attachedZ->Release(); attachedZ = s; s->AddRef(); }
        else { if (attachedBB) attachedBB->Release(); attachedBB = s; s->AddRef(); }
        traceDD("Surface::AddAttachedSurface isZ=%d -> OK\n", s->isZBuffer ? 1 : 0);
        return DD_OK;
    }
    STDMETHOD(AddOverlayDirtyRect)(LPRECT) { return DD_OK; }
    STDMETHOD(Blt)(LPRECT dstR, IDirectDrawSurface7 *srcS, LPRECT srcR, DWORD flags, DDBLTFX7 *fx);
    STDMETHOD(BltBatch)(void *, DWORD, DWORD) { return DDERR_UNSUPPORTED; }
    STDMETHOD(BltFast)(DWORD x, DWORD y, IDirectDrawSurface7 *srcS, LPRECT srcR, DWORD trans);
    STDMETHOD(DeleteAttachedSurface)(DWORD, IDirectDrawSurface7 *) { return DD_OK; }
    STDMETHOD(EnumAttachedSurfaces)(LPVOID ctx, LPDDENUMSURFACESCALLBACK7_7 cb) {
        traceDD("Surface::EnumAttachedSurfaces bb=%d z=%d\n", attachedBB ? 1 : 0, attachedZ ? 1 : 0);
        if (cb && attachedBB) {
            if (cb(attachedBB, &attachedBB->desc, ctx) == DDENUMRET_CANCEL) return DD_OK;
        }
        if (cb && attachedZ) cb(attachedZ, &attachedZ->desc, ctx);
        return DD_OK;
    }
    STDMETHOD(EnumOverlayZOrders)(DWORD, LPVOID, LPDDENUMSURFACESCALLBACK7_7) { return DD_OK; }
    STDMETHOD(Flip)(IDirectDrawSurface7 *, DWORD);
    STDMETHOD(GetAttachedSurface)(DDSCAPS2_7 *pCaps, IDirectDrawSurface7 **ppS) {
        if (!ppS) return DDERR_INVALIDPARAMS;
        *ppS = NULL;
        DWORD req = pCaps ? pCaps->dwCaps : 0;
        if ((req & DDSCAPS_ZBUFFER) && attachedZ) {
            *ppS = attachedZ; attachedZ->AddRef();
            traceDD("Surface::GetAttachedSurface req=0x%lx Z -> OK\n", (unsigned long)req);
            return DD_OK;
        }
        if (!(req & DDSCAPS_ZBUFFER) && attachedBB) {
            *ppS = attachedBB; attachedBB->AddRef();
            traceDD("Surface::GetAttachedSurface req=0x%lx BB -> OK\n", (unsigned long)req);
            return DD_OK;
        }
        traceDD("Surface::GetAttachedSurface req=0x%lx -> NOTFOUND\n", (unsigned long)req);
        return DDERR_NOTFOUND;
    }
    STDMETHOD(GetBltStatus)(DWORD) { return DD_OK; }
    STDMETHOD(GetCaps)(DDSCAPS2_7 *pC) { if (!pC) return DDERR_INVALIDPARAMS; *pC = desc.ddsCaps; return DD_OK; }
    STDMETHOD(GetClipper)(IDirectDrawClipper **ppC) {
        if (!ppC) return DDERR_INVALIDPARAMS;
        if (!clipper) return DDERR_NOCLIPPER;
        *ppC = clipper; clipper->AddRef(); return DD_OK;
    }
    STDMETHOD(GetColorKey)(DWORD fl, DDCOLORKEY7 *pCK) {
        if (!pCK) return DDERR_INVALIDPARAMS;
        if (fl & DDCKEY_SRCBLT) { if (!hasColorKey) return DDERR_NOCOLORKEY; *pCK = ckSrcBlt; return DD_OK; }
        *pCK = ckDstBlt; return DD_OK;
    }
    STDMETHOD(GetDC)(HDC *) { return DDERR_UNSUPPORTED; }
    STDMETHOD(GetFlipStatus)(DWORD) { return DD_OK; }
    STDMETHOD(GetOverlayPosition)(LPLONG, LPLONG) { return DDERR_UNSUPPORTED; }
    STDMETHOD(GetPalette)(IDirectDrawPalette **ppP) {
        if (!ppP) return DDERR_INVALIDPARAMS;
        if (!palette) return DDERR_NOPALETTEATTACHED;
        *ppP = palette; palette->AddRef(); return DD_OK;
    }
    STDMETHOD(GetPixelFormat)(DDPIXELFORMAT7 *pPF) {
        if (!pPF) return DDERR_INVALIDPARAMS;
        DWORD sz = pPF->dwSize;
        DWORD cp = (sz && sz < sizeof(desc.ddpfPixelFormat)) ? sz : (DWORD)sizeof(desc.ddpfPixelFormat);
        memcpy(pPF, &desc.ddpfPixelFormat, cp);
        pPF->dwSize = cp;
        traceDD("Surface::GetPixelFormat %ux%u fmt=%u bits=%lu\n", width, height, (unsigned)fmt, (unsigned long)desc.ddpfPixelFormat.dwRGBBitCount);
        return DD_OK;
    }
    STDMETHOD(GetSurfaceDesc)(DDSURFACEDESC2_7 *pD) {
        if (!pD) return DDERR_INVALIDPARAMS;
        DWORD sz = pD->dwSize;
        DWORD cp = (sz && sz < sizeof(desc)) ? sz : (DWORD)sizeof(desc);
        memcpy(pD, &desc, cp);
        pD->dwSize = cp;
        traceDD("Surface::GetSurfaceDesc %ux%u reqSz=%lu caps=0x%lx\n", width, height, (unsigned long)sz, (unsigned long)desc.ddsCaps.dwCaps);
        return DD_OK;
    }
    STDMETHOD(Initialize)(IDirectDraw7 *, DDSURFACEDESC2_7 *) { return DD_OK; }
    STDMETHOD(IsLost)() { return DD_OK; }
    STDMETHOD(Lock)(LPRECT pR, DDSURFACEDESC2_7 *pD, DWORD, HANDLE);
    STDMETHOD(ReleaseDC)(HDC) { return DD_OK; }
    STDMETHOD(Restore)() { return DD_OK; }
    STDMETHOD(SetClipper)(IDirectDrawClipper *pC) {
        if (clipper) clipper->Release();
        clipper = (XpDD7Clipper *)pC;
        if (clipper) clipper->AddRef();
        return DD_OK;
    }
    STDMETHOD(SetColorKey)(DWORD fl, DDCOLORKEY7 *pCK) {
        if (!pCK) { hasColorKey = false; return DD_OK; }
        if (fl & DDCKEY_SRCBLT) { ckSrcBlt = *pCK; hasColorKey = true; }
        else ckDstBlt = *pCK;
        return DD_OK;
    }
    STDMETHOD(SetOverlayPosition)(LONG, LONG) { return DD_OK; }
    STDMETHOD(SetPalette)(IDirectDrawPalette *pP) {
        if (palette) palette->Release();
        palette = (XpDD7Palette *)pP;
        if (palette) palette->AddRef();
        return DD_OK;
    }
    STDMETHOD(Unlock)(LPRECT);
    STDMETHOD(UpdateOverlay)(LPRECT, IDirectDrawSurface7 *, LPRECT, DWORD, void *) { return DD_OK; }
    STDMETHOD(UpdateOverlayDisplay)(DWORD) { return DD_OK; }
    STDMETHOD(UpdateOverlayZOrder)(DWORD, IDirectDrawSurface7 *) { return DD_OK; }
    STDMETHOD(GetDDInterface)(LPVOID *ppDD);
    STDMETHOD(PageLock)(DWORD) { return DD_OK; }
    STDMETHOD(PageUnlock)(DWORD) { return DD_OK; }
    STDMETHOD(SetSurfaceDesc)(DDSURFACEDESC2_7 *pD, DWORD) { if (pD) desc = *pD; return DD_OK; }
    STDMETHOD(SetPrivateData)(REFGUID, LPVOID, DWORD, DWORD) { return DD_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, LPVOID, LPDWORD) { return DDERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) { return DD_OK; }
    STDMETHOD(GetUniquenessValue)(LPDWORD pV) { if (pV) *pV = 1; return DD_OK; }
    STDMETHOD(ChangeUniquenessValue)() { return DD_OK; }
    STDMETHOD(SetPriority)(DWORD) { return DD_OK; }
    STDMETHOD(GetPriority)(LPDWORD pP) { if (pP) *pP = 0; return DD_OK; }
    STDMETHOD(SetLOD)(DWORD) { return DD_OK; }
    STDMETHOD(GetLOD)(LPDWORD pL) { if (pL) *pL = 0; return DD_OK; }
};

class XpD3D7VB : public IDirect3DVertexBuffer7 {
public:
    LONG refs;
    D3DVERTEXBUFFERDESC7 desc;
    UINT stride;
    BYTE *data;
    IDirect3DVertexBuffer9 *vb9;
    bool dirty;
    XpD3D7VB(const D3DVERTEXBUFFERDESC7 *d) : refs(1), desc(*d), vb9(NULL), dirty(true) {
        stride = fvf_stride(d->dwFVF);
        if (!stride) stride = 16;
        data = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, stride * d->dwNumVertices);
    }
    ~XpD3D7VB() {
        if (vb9) vb9->Release();
        if (data) HeapFree(GetProcessHeap(), 0, data);
    }
    IDirect3DVertexBuffer9 *EnsureVB9(IDirect3DDevice9 *dev9) {
        if (!dev9 || !data) return NULL;
        UINT sz = stride * desc.dwNumVertices;
        if (!sz) return NULL;
        if (!vb9) {
            if (FAILED(dev9->CreateVertexBuffer(sz, 0, desc.dwFVF, D3DPOOL_MANAGED, &vb9, NULL)) || !vb9)
                return NULL;
            dirty = true;
        }
        if (dirty) {
            void *p = NULL;
            if (SUCCEEDED(vb9->Lock(0, sz, &p, 0)) && p) {
                memcpy(p, data, sz);
                vb9->Unlock();
                dirty = false;
            }
        }
        return vb9;
    }
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == VAG_IID_IDirect3DVertexBuffer7) { *ppv = this; AddRef(); return S_OK; }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(Lock)(DWORD, LPVOID *ppD, LPDWORD pSz) {
        if (!ppD) return DDERR_INVALIDPARAMS;
        *ppD = data;
        if (pSz) *pSz = stride * desc.dwNumVertices;
        dirty = true;
        return DD_OK;
    }
    STDMETHOD(Unlock)() { dirty = true; return DD_OK; }
    STDMETHOD(ProcessVertices)(DWORD, DWORD, DWORD, IDirect3DVertexBuffer7 *, DWORD, IDirect3DDevice7 *, DWORD) { return DD_OK; }
    STDMETHOD(GetVertexBufferDesc)(D3DVERTEXBUFFERDESC7 *pD) { if (!pD) return DDERR_INVALIDPARAMS; *pD = desc; return DD_OK; }
    STDMETHOD(Optimize)(IDirect3DDevice7 *, DWORD) { return DD_OK; }
    STDMETHOD(ProcessVerticesStrided)(DWORD, DWORD, DWORD, void *, DWORD, IDirect3DDevice7 *, DWORD) { return DD_OK; }
};

class XpD3D7Device : public IDirect3DDevice7 {
public:
    LONG refs;
    XpD3D7 *d3d7;
    IDirect3DDevice9 *dev9;
    XpDD7Surface *curRT;
    XpDD7Surface *curTex[8];
    GUID devGuid;
    DWORD lastFVF;
    bool shadersCleared;
    IDirect3DVertexBuffer9 *lastVB9;
    UINT lastVBStride;

    XpD3D7Device(XpD3D7 *owner, IDirect3DDevice9 *d9, XpDD7Surface *rt, const GUID &guid);
    ~XpD3D7Device();
    void EnsureFixedFVF(DWORD fvf) {
        if (!shadersCleared) {
            dev9->SetVertexShader(NULL);
            dev9->SetPixelShader(NULL);
            shadersCleared = true;
        }
        if (lastFVF != fvf) {
            dev9->SetFVF(fvf);
            lastFVF = fvf;
        }
    }

    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == VAG_IID_IDirect3DDevice7) { *ppv = this; AddRef(); return S_OK; }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetCaps)(D3DDEVICEDESC7 *pD) { if (!pD) return DDERR_INVALIDPARAMS; fill_d3d7_caps(pD, devGuid); return DD_OK; }
    STDMETHOD(EnumTextureFormats)(LPD3DENUMPIXELFORMATSCALLBACK_7 cb, LPVOID ctx) {
        if (!cb) return DDERR_INVALIDPARAMS;
        DDPIXELFORMAT7 pf;
        fill_pf_rgb(&pf, 32, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0x00000000u); if (cb(&pf, ctx) == DDENUMRET_CANCEL) return DD_OK;
        fill_pf_rgb(&pf, 32, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0xFF000000u); if (cb(&pf, ctx) == DDENUMRET_CANCEL) return DD_OK;
        fill_pf_rgb(&pf, 16, 0x0000F800u, 0x000007E0u, 0x0000001Fu, 0x00000000u); if (cb(&pf, ctx) == DDENUMRET_CANCEL) return DD_OK;
        fill_pf_rgb(&pf, 16, 0x00007C00u, 0x000003E0u, 0x0000001Fu, 0x00008000u); if (cb(&pf, ctx) == DDENUMRET_CANCEL) return DD_OK;
        fill_pf_rgb(&pf, 16, 0x00000F00u, 0x000000F0u, 0x0000000Fu, 0x0000F000u); if (cb(&pf, ctx) == DDENUMRET_CANCEL) return DD_OK;
        fill_pf_fourcc(&pf, MAKEFOURCC('D','X','T','1')); if (cb(&pf, ctx) == DDENUMRET_CANCEL) return DD_OK;
        fill_pf_fourcc(&pf, MAKEFOURCC('D','X','T','3')); if (cb(&pf, ctx) == DDENUMRET_CANCEL) return DD_OK;
        fill_pf_fourcc(&pf, MAKEFOURCC('D','X','T','5')); cb(&pf, ctx);
        return DD_OK;
    }
    STDMETHOD(BeginScene)() { return dev9->BeginScene(); }
    STDMETHOD(EndScene)() { return dev9->EndScene(); }
    STDMETHOD(GetDirect3D)(IDirect3D7 **ppD3D);
    STDMETHOD(SetRenderTarget)(IDirectDrawSurface7 *pRT, DWORD) {
        if (!pRT) return DDERR_INVALIDPARAMS;
        if (curRT) curRT->Release();
        curRT = (XpDD7Surface *)pRT; curRT->AddRef();
        return DD_OK;
    }
    STDMETHOD(GetRenderTarget)(IDirectDrawSurface7 **ppRT) {
        if (!ppRT) return DDERR_INVALIDPARAMS;
        *ppRT = curRT; if (curRT) curRT->AddRef(); return DD_OK;
    }
    STDMETHOD(Clear)(DWORD cnt, D3DRECT *r, DWORD fl, D3DCOLOR col, float z, DWORD st) {
        return dev9->Clear(cnt, r, fl, col, z, st);
    }
    STDMETHOD(SetTransform)(DWORD st, D3DMATRIX *m) {
        D3DTRANSFORMSTATETYPE s9 = (st == D3DTRANSFORMSTATE_WORLD) ? D3DTS_WORLD : (D3DTRANSFORMSTATETYPE)st;
        return dev9->SetTransform(s9, m);
    }
    STDMETHOD(GetTransform)(DWORD st, D3DMATRIX *m) {
        D3DTRANSFORMSTATETYPE s9 = (st == D3DTRANSFORMSTATE_WORLD) ? D3DTS_WORLD : (D3DTRANSFORMSTATETYPE)st;
        return dev9->GetTransform(s9, m);
    }
    STDMETHOD(SetViewport)(D3DVIEWPORT7 *vp) { return dev9->SetViewport((const D3DVIEWPORT9 *)vp); }
    STDMETHOD(MultiplyTransform)(DWORD st, D3DMATRIX *m) {
        D3DTRANSFORMSTATETYPE s9 = (st == D3DTRANSFORMSTATE_WORLD) ? D3DTS_WORLD : (D3DTRANSFORMSTATETYPE)st;
        return dev9->MultiplyTransform(s9, m);
    }
    STDMETHOD(GetViewport)(D3DVIEWPORT7 *vp) { return dev9->GetViewport((D3DVIEWPORT9 *)vp); }
    STDMETHOD(SetMaterial)(void *m) { return dev9->SetMaterial((const D3DMATERIAL9 *)m); }
    STDMETHOD(GetMaterial)(void *m) { return dev9->GetMaterial((D3DMATERIAL9 *)m); }
    STDMETHOD(SetLight)(DWORD i, void *l) { return dev9->SetLight(i, (const D3DLIGHT9 *)l); }
    STDMETHOD(GetLight)(DWORD i, void *l) { return dev9->GetLight(i, (D3DLIGHT9 *)l); }
    STDMETHOD(SetRenderState)(DWORD s, DWORD v) {
        if (s == D3DRENDERSTATE_COLORKEYENABLE) return DD_OK;
        return dev9->SetRenderState((D3DRENDERSTATETYPE)s, v);
    }
    STDMETHOD(GetRenderState)(DWORD s, LPDWORD pv) {
        if (!pv) return DDERR_INVALIDPARAMS;
        if (s == D3DRENDERSTATE_COLORKEYENABLE) { *pv = 0; return DD_OK; }
        return dev9->GetRenderState((D3DRENDERSTATETYPE)s, pv);
    }
    STDMETHOD(BeginStateBlock)() { return DD_OK; }
    STDMETHOD(EndStateBlock)(LPDWORD pTok) { if (pTok) *pTok = 1; return DD_OK; }
    STDMETHOD(PreLoad)(IDirectDrawSurface7 *) { return DD_OK; }
    STDMETHOD(DrawPrimitive)(D3DPRIMITIVETYPE pt, DWORD fvf, LPVOID verts, DWORD cnt, DWORD) {
        if (!verts || !cnt) return DDERR_INVALIDPARAMS;
        UINT stride = fvf_stride(fvf);
        UINT prims = calc_prim_count(pt, cnt);
        if (!stride || !prims) return DD_OK;
        EnsureFixedFVF(fvf);
        lastVB9 = NULL;
        return dev9->DrawPrimitiveUP(pt, prims, verts, stride);
    }
    STDMETHOD(DrawIndexedPrimitive)(D3DPRIMITIVETYPE pt, DWORD fvf, LPVOID verts, DWORD numV, LPWORD idx, DWORD idxCnt, DWORD) {
        if (!verts || !idx || !numV || !idxCnt) return DDERR_INVALIDPARAMS;
        UINT stride = fvf_stride(fvf);
        UINT prims = calc_prim_count(pt, idxCnt);
        if (!stride || !prims) return DD_OK;
        EnsureFixedFVF(fvf);
        lastVB9 = NULL;
        return dev9->DrawIndexedPrimitiveUP(pt, 0, numV, prims, idx, D3DFMT_INDEX16, verts, stride);
    }
    STDMETHOD(SetClipStatus)(void *) { return DD_OK; }
    STDMETHOD(GetClipStatus)(void *) { return DD_OK; }
    STDMETHOD(DrawPrimitiveStrided)(D3DPRIMITIVETYPE, DWORD, void *, DWORD, DWORD) { return DD_OK; }
    STDMETHOD(DrawIndexedPrimitiveStrided)(D3DPRIMITIVETYPE, DWORD, void *, DWORD, LPWORD, DWORD, DWORD) { return DD_OK; }
    STDMETHOD(DrawPrimitiveVB)(D3DPRIMITIVETYPE pt, IDirect3DVertexBuffer7 *pVB, DWORD startV, DWORD numV, DWORD) {
        if (!pVB || !numV) return DDERR_INVALIDPARAMS;
        XpD3D7VB *vb = (XpD3D7VB *)pVB;
        UINT prims = calc_prim_count(pt, numV);
        if (!prims) return DD_OK;
        IDirect3DVertexBuffer9 *vb9 = vb->EnsureVB9(dev9);
        if (vb9) {
            EnsureFixedFVF(vb->desc.dwFVF);
            if (lastVB9 != vb9 || lastVBStride != vb->stride) {
                dev9->SetStreamSource(0, vb9, 0, vb->stride);
                lastVB9 = vb9; lastVBStride = vb->stride;
            }
            return dev9->DrawPrimitive(pt, startV, prims);
        }
        return DrawPrimitive(pt, vb->desc.dwFVF, vb->data + startV * vb->stride, numV, 0);
    }
    STDMETHOD(DrawIndexedPrimitiveVB)(D3DPRIMITIVETYPE pt, IDirect3DVertexBuffer7 *pVB, DWORD startV, DWORD numV, LPWORD idx, DWORD idxCnt, DWORD) {
        if (!pVB || !numV || !idx || !idxCnt) return DDERR_INVALIDPARAMS;
        XpD3D7VB *vb = (XpD3D7VB *)pVB;
        return DrawIndexedPrimitive(pt, vb->desc.dwFVF, vb->data + startV * vb->stride, numV, idx, idxCnt, 0);
    }
    STDMETHOD(ComputeSphereVisibility)(void *, float *, DWORD, DWORD, LPDWORD pRes) { if (pRes) *pRes = 0; return DD_OK; }
    STDMETHOD(GetTexture)(DWORD st, IDirectDrawSurface7 **ppS) {
        if (!ppS || st >= 8) return DDERR_INVALIDPARAMS;
        *ppS = curTex[st]; if (curTex[st]) curTex[st]->AddRef(); return DD_OK;
    }
    STDMETHOD(SetTexture)(DWORD st, IDirectDrawSurface7 *pS) {
        if (st >= 8) return DDERR_INVALIDPARAMS;
        XpDD7Surface *s = (XpDD7Surface *)pS;
        if (s == curTex[st] && (!s || (!s->texDirty && !s->mipDirty))) return DD_OK;
        IDirect3DTexture9 *t9 = s ? s->EnsureTex9(dev9) : NULL;
        if (s == curTex[st]) return DD_OK;
        HRESULT hr = dev9->SetTexture(st, t9);
        if (SUCCEEDED(hr)) {
            if (s) s->AddRef();
            if (curTex[st]) curTex[st]->Release();
            curTex[st] = s;
        }
        return hr;
    }
    STDMETHOD(GetTextureStageState)(DWORD st, DWORD t, LPDWORD pv) {
        if (!pv) return DDERR_INVALIDPARAMS;
        switch (t) {
        case D3DTSS7_ADDRESSU:      return dev9->GetSamplerState(st, D3DSAMP_ADDRESSU, pv);
        case D3DTSS7_ADDRESSV:      return dev9->GetSamplerState(st, D3DSAMP_ADDRESSV, pv);
        case D3DTSS7_BORDERCOLOR:   return dev9->GetSamplerState(st, D3DSAMP_BORDERCOLOR, pv);
        case D3DTSS7_MAGFILTER:     return dev9->GetSamplerState(st, D3DSAMP_MAGFILTER, pv);
        case D3DTSS7_MINFILTER:     return dev9->GetSamplerState(st, D3DSAMP_MINFILTER, pv);
        case D3DTSS7_MIPFILTER:     return dev9->GetSamplerState(st, D3DSAMP_MIPFILTER, pv);
        case D3DTSS7_MIPMAPLODBIAS: return dev9->GetSamplerState(st, D3DSAMP_MIPMAPLODBIAS, pv);
        case D3DTSS7_MAXMIPLEVEL:   return dev9->GetSamplerState(st, D3DSAMP_MAXMIPLEVEL, pv);
        case D3DTSS7_MAXANISOTROPY: return dev9->GetSamplerState(st, D3DSAMP_MAXANISOTROPY, pv);
        default: return dev9->GetTextureStageState(st, (D3DTEXTURESTAGESTATETYPE)t, pv);
        }
    }
    STDMETHOD(SetTextureStageState)(DWORD st, DWORD t, DWORD v) {
        switch (t) {
        case D3DTSS7_ADDRESS:
            dev9->SetSamplerState(st, D3DSAMP_ADDRESSU, v);
            return dev9->SetSamplerState(st, D3DSAMP_ADDRESSV, v);
        case D3DTSS7_ADDRESSU:      return dev9->SetSamplerState(st, D3DSAMP_ADDRESSU, v);
        case D3DTSS7_ADDRESSV:      return dev9->SetSamplerState(st, D3DSAMP_ADDRESSV, v);
        case D3DTSS7_BORDERCOLOR:   return dev9->SetSamplerState(st, D3DSAMP_BORDERCOLOR, v);
        case D3DTSS7_MAGFILTER:     return dev9->SetSamplerState(st, D3DSAMP_MAGFILTER, v);
        case D3DTSS7_MINFILTER:     return dev9->SetSamplerState(st, D3DSAMP_MINFILTER, v);
        case D3DTSS7_MIPFILTER:     return dev9->SetSamplerState(st, D3DSAMP_MIPFILTER, v);
        case D3DTSS7_MIPMAPLODBIAS: return dev9->SetSamplerState(st, D3DSAMP_MIPMAPLODBIAS, v);
        case D3DTSS7_MAXMIPLEVEL:   return dev9->SetSamplerState(st, D3DSAMP_MAXMIPLEVEL, v);
        case D3DTSS7_MAXANISOTROPY: return dev9->SetSamplerState(st, D3DSAMP_MAXANISOTROPY, v);
        default: return dev9->SetTextureStageState(st, (D3DTEXTURESTAGESTATETYPE)t, v);
        }
    }
    STDMETHOD(ValidateDevice)(LPDWORD pP) { if (pP) *pP = 1; return DD_OK; }
    STDMETHOD(ApplyStateBlock)(DWORD) { return DD_OK; }
    STDMETHOD(CaptureStateBlock)(DWORD) { return DD_OK; }
    STDMETHOD(DeleteStateBlock)(DWORD) { return DD_OK; }
    STDMETHOD(CreateStateBlock)(DWORD, LPDWORD pT) { if (pT) *pT = 1; return DD_OK; }
    STDMETHOD(Load)(IDirectDrawSurface7 *dst, LPPOINT pt, IDirectDrawSurface7 *src, LPRECT r, DWORD) {
        if (!dst || !src) return DDERR_INVALIDPARAMS;
        return dst->BltFast(pt ? (DWORD)pt->x : 0, pt ? (DWORD)pt->y : 0, src, r, 0);
    }
    STDMETHOD(LightEnable)(DWORD i, BOOL e) { return dev9->LightEnable(i, e); }
    STDMETHOD(GetLightEnable)(DWORD i, BOOL *e) { return dev9->GetLightEnable(i, e); }
    STDMETHOD(SetClipPlane)(DWORD i, float *p) { return dev9->SetClipPlane(i, p); }
    STDMETHOD(GetClipPlane)(DWORD i, float *p) { return dev9->GetClipPlane(i, p); }
    STDMETHOD(GetInfo)(DWORD, LPVOID pS, DWORD sz) { if (pS && sz) memset(pS, 0, sz); return DD_OK; }
};

class XpD3D7 : public IDirect3D7 {
public:
    XpDD7 *dd;
    explicit XpD3D7(XpDD7 *owner) : dd(owner) {}
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv);
    STDMETHOD_(ULONG, AddRef)();
    STDMETHOD_(ULONG, Release)();
    STDMETHOD(EnumDevices)(LPD3DENUMDEVICESCALLBACK7_7 cb, LPVOID ctx) {
        if (!cb) return DDERR_INVALIDPARAMS;
        D3DDEVICEDESC7 desc;
        fill_d3d7_caps(&desc, VAG_IID_IDirect3DTnLHalDevice);
        HRESULT r1 = cb((LPSTR)"Neptune D3D7 TnL HAL", (LPSTR)"Virtual Aero Glass XP Neptune (Metal)", &desc, ctx);
        traceDD("D3D7::EnumDevices TnL -> cb=%ld\n", (long)r1);
        if (r1 == DDENUMRET_CANCEL)
            return DD_OK;
        fill_d3d7_caps(&desc, VAG_IID_IDirect3DHALDevice);
        HRESULT r2 = cb((LPSTR)"Neptune D3D7 HAL", (LPSTR)"Virtual Aero Glass XP Neptune (Metal)", &desc, ctx);
        traceDD("D3D7::EnumDevices HAL -> cb=%ld\n", (long)r2);
        return DD_OK;
    }
    STDMETHOD(CreateDevice)(REFCLSID rclsid, IDirectDrawSurface7 *pRT, IDirect3DDevice7 **ppDev);
    STDMETHOD(CreateVertexBuffer)(D3DVERTEXBUFFERDESC7 *pD, IDirect3DVertexBuffer7 **ppVB, DWORD) {
        if (!pD || !ppVB) return DDERR_INVALIDPARAMS;
        *ppVB = new XpD3D7VB(pD);
        return DD_OK;
    }
    STDMETHOD(EnumZBufferFormats)(REFCLSID rclsid, LPD3DENUMPIXELFORMATSCALLBACK_7 cb, LPVOID ctx) {
        if (!cb) return DDERR_INVALIDPARAMS;
        traceDD("D3D7::EnumZBufferFormats guid=%08lx\n", (unsigned long)rclsid.Data1);
        DDPIXELFORMAT7 pf;
        fill_pf_z(&pf, 16, 0, 0x0000FFFFu, 0);
        HRESULT r1 = cb(&pf, ctx);
        traceDD("D3D7::EnumZBufferFormats D16 -> cb=%ld\n", (long)r1);
        if (r1 == DDENUMRET_CANCEL) return DD_OK;
        fill_pf_z(&pf, 24, 0, 0x00FFFFFFu, 0);
        HRESULT r2 = cb(&pf, ctx);
        traceDD("D3D7::EnumZBufferFormats D24 -> cb=%ld\n", (long)r2);
        if (r2 == DDENUMRET_CANCEL) return DD_OK;
        fill_pf_z(&pf, 32, 8, 0x00FFFFFFu, 0xFF000000u);
        HRESULT r3 = cb(&pf, ctx);
        traceDD("D3D7::EnumZBufferFormats D24S8 -> cb=%ld\n", (long)r3);
        return DD_OK;
    }
    STDMETHOD(EvictManagedTextures)() { return DD_OK; }
};

class XpDD7 : public IDirectDraw7 {
public:
    LONG refs;
    IDirect3D9 *d3d9;
    IDirect3DDevice9 *activeDev9;
    HWND hwnd;
    DWORD coopFlags;
    DWORD modeW, modeH, modeBpp, modeHz;
    XpD3D7 d3d7;

    XpDD7(IDirect3D9 *p9)
        : refs(1), d3d9(p9), activeDev9(NULL), hwnd(NULL), coopFlags(0),
          modeW(1280), modeH(800), modeBpp(32), modeHz(60), d3d7(this) {
        if (d3d9) {
            d3d9->AddRef();
            D3DDISPLAYMODE dm;
            if (SUCCEEDED(d3d9->GetAdapterDisplayMode(0, &dm))) {
                modeW = dm.Width; modeH = dm.Height; modeHz = dm.RefreshRate ? dm.RefreshRate : 60;
                modeBpp = (dm.Format == D3DFMT_R5G6B5) ? 16 : 32;
            }
        }
    }
    ~XpDD7() {
        activeDev9 = NULL;
        if (d3d9) d3d9->Release();
    }
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == VAG_IID_IDirectDraw7 || riid == VAG_IID_IDirectDraw4) { *ppv = this; AddRef(); return S_OK; }
        if (riid == VAG_IID_IDirect3D7) { *ppv = &d3d7; AddRef(); return S_OK; }
        traceDD("DD7::QueryInterface UNSUP {%08lx-%04x-%04x-...}\n",
                (unsigned long)riid.Data1, (unsigned)riid.Data2, (unsigned)riid.Data3);
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(Compact)() { return DD_OK; }
    STDMETHOD(CreateClipper)(DWORD, IDirectDrawClipper **ppC, IUnknown *) {
        if (!ppC) return DDERR_INVALIDPARAMS; *ppC = new XpDD7Clipper(); return DD_OK;
    }
    STDMETHOD(CreatePalette)(DWORD, LPPALETTEENTRY pE, IDirectDrawPalette **ppP, IUnknown *) {
        if (!ppP) return DDERR_INVALIDPARAMS; *ppP = new XpDD7Palette(pE); return DD_OK;
    }
    STDMETHOD(CreateSurface)(DDSURFACEDESC2_7 *pD, IDirectDrawSurface7 **ppS, IUnknown *) {
        if (!pD || !ppS) return DDERR_INVALIDPARAMS;
        XpDD7Surface *s = new XpDD7Surface(this, pD);
        DWORD caps = pD->ddsCaps.dwCaps;
        if ((caps & DDSCAPS_PRIMARYSURFACE) && (caps & DDSCAPS_FLIP) && (caps & DDSCAPS_COMPLEX)) {
            DWORD nb = (pD->dwFlags & DDSD_BACKBUFFERCOUNT) && pD->dwBackBufferCount ? pD->dwBackBufferCount : 1u;
            if (nb > 4u) nb = 4u;
            XpDD7Surface *prev = s;
            for (DWORD i = 0; i < nb; ++i) {
                DDSURFACEDESC2_7 bd = *pD;
                bd.dwFlags &= ~DDSD_BACKBUFFERCOUNT;
                bd.ddsCaps.dwCaps = DDSCAPS_BACKBUFFER | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
                XpDD7Surface *bb = new XpDD7Surface(this, &bd);
                prev->attachedBB = bb;
                prev = bb;
            }
        } else if ((caps & DDSCAPS_TEXTURE) && (caps & DDSCAPS_MIPMAP) && (caps & DDSCAPS_COMPLEX)) {
            DWORD maxLvls = 1u;
            UINT mw = s->width, mh = s->height;
            while (mw > 1u || mh > 1u) { mw = (mw > 1u) ? (mw >> 1) : 1u; mh = (mh > 1u) ? (mh >> 1) : 1u; ++maxLvls; }
            DWORD reqLvls = (pD->dwFlags & DDSD_MIPMAPCOUNT) && pD->dwMipMapCount ? pD->dwMipMapCount : maxLvls;
            if (reqLvls > maxLvls) reqLvls = maxLvls;
            s->desc.dwMipMapCount = reqLvls;
            s->desc.dwFlags |= DDSD_MIPMAPCOUNT;
            XpDD7Surface *prev = s;
            mw = s->width; mh = s->height;
            for (DWORD lvl = 1; lvl < reqLvls; ++lvl) {
                mw = (mw > 1u) ? (mw >> 1) : 1u;
                mh = (mh > 1u) ? (mh >> 1) : 1u;
                DDSURFACEDESC2_7 md = *pD;
                md.dwFlags |= DDSD_WIDTH | DDSD_HEIGHT | DDSD_MIPMAPCOUNT;
                md.dwWidth = mw; md.dwHeight = mh;
                md.dwMipMapCount = reqLvls - lvl;
                md.ddsCaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_MIPMAP | ((lvl + 1 < reqLvls) ? DDSCAPS_COMPLEX : 0u);
                XpDD7Surface *ms = new XpDD7Surface(this, &md);
                ms->parentTex = s;
                prev->attachedBB = ms;
                prev = ms;
            }
        }
        *ppS = s;
        traceDD("CreateSurface %ux%u caps=0x%lx fmt=%u bb=%lu -> OK\n", s->width, s->height,
                (unsigned long)caps, (unsigned)s->fmt,
                (unsigned long)((pD->dwFlags & DDSD_BACKBUFFERCOUNT) ? pD->dwBackBufferCount : 0));
        return DD_OK;
    }
    STDMETHOD(DuplicateSurface)(IDirectDrawSurface7 *s, IDirectDrawSurface7 **ppD) {
        if (!s || !ppD) return DDERR_INVALIDPARAMS; *ppD = s; s->AddRef(); return DD_OK;
    }
    STDMETHOD(EnumDisplayModes)(DWORD, DDSURFACEDESC2_7 *, LPVOID ctx, LPDDENUMMODESCALLBACK2_7 cb) {
        traceDD("DD7::EnumDisplayModes\n");
        if (!cb) return DDERR_INVALIDPARAMS;
        static const struct { DWORD w, h; } kModes[] = {
            { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 800 }
        };
        static const DWORD kBpp[] = { 32, 16 };
        for (UINT b = 0; b < 2; ++b) {
            for (UINT i = 0; i < 5; ++i) {
                DDSURFACEDESC2_7 d; memset(&d, 0, sizeof(d));
                d.dwSize = sizeof(d);
                d.dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
                d.dwWidth = kModes[i].w; d.dwHeight = kModes[i].h;
                d.lPitch = (LONG)(kModes[i].w * (kBpp[b] / 8));
                d.dwRefreshRate = 60;
                if (kBpp[b] == 32) fill_pf_rgb(&d.ddpfPixelFormat, 32, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0);
                else fill_pf_rgb(&d.ddpfPixelFormat, 16, 0x0000F800u, 0x000007E0u, 0x0000001Fu, 0);
                if (cb(&d, ctx) == DDENUMRET_CANCEL) return DD_OK;
            }
        }
        return DD_OK;
    }
    STDMETHOD(EnumSurfaces)(DWORD, DDSURFACEDESC2_7 *, LPVOID, LPDDENUMSURFACESCALLBACK7_7) { return DD_OK; }
    STDMETHOD(FlipToGDISurface)() { return DD_OK; }
    STDMETHOD(GetCaps)(DDCAPS7 *pHAL, DDCAPS7 *pHEL) {
        if (pHAL) {
            DWORD sz = pHAL->dwSize;
            DDCAPS7 tmp; memset(&tmp, 0, sizeof(tmp));
            tmp.dwSize = sz ? sz : sizeof(tmp);
            tmp.dwCaps = DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_3D | DDCAPS_CANBLTSYSMEM;
            tmp.dwCaps2 = DDCAPS2_CANMANAGETEXTURE | DDCAPS2_WIDESURFACES;
            tmp.dwZBufferBitDepths = 0x00000700u; /* DDBD_16 | DDBD_24 | DDBD_32 */
            tmp.dwVidMemTotal = 256u * 1024u * 1024u;
            tmp.dwVidMemFree = 256u * 1024u * 1024u;
            tmp.ddsCaps.dwCaps = DDSCAPS_ALPHA | DDSCAPS_BACKBUFFER | DDSCAPS_COMPLEX | DDSCAPS_FLIP |
                                 DDSCAPS_FRONTBUFFER | DDSCAPS_OFFSCREENPLAIN | DDSCAPS_PRIMARYSURFACE |
                                 DDSCAPS_SYSTEMMEMORY | DDSCAPS_TEXTURE | DDSCAPS_3DDEVICE |
                                 DDSCAPS_VIDEOMEMORY | DDSCAPS_ZBUFFER | DDSCAPS_MIPMAP | DDSCAPS_LOCALVIDMEM;
            tmp.ddsOldCaps = tmp.ddsCaps.dwCaps;
            DWORD cp = (sz && sz < sizeof(tmp)) ? sz : (DWORD)sizeof(tmp);
            memcpy(pHAL, &tmp, cp);
        }
        if (pHEL) {
            DWORD sz = pHEL->dwSize;
            if (sz) { memset(pHEL, 0, sz); pHEL->dwSize = sz; }
            else { memset(pHEL, 0, sizeof(*pHEL)); pHEL->dwSize = sizeof(*pHEL); }
        }
        traceDD("DD7::GetCaps halSz=%lu\n", (unsigned long)(pHAL ? pHAL->dwSize : 0));
        return DD_OK;
    }
    STDMETHOD(GetDisplayMode)(DDSURFACEDESC2_7 *pD) {
        if (!pD) return DDERR_INVALIDPARAMS;
        memset(pD, 0, sizeof(*pD));
        pD->dwSize = sizeof(*pD);
        pD->dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
        pD->dwWidth = modeW; pD->dwHeight = modeH; pD->lPitch = (LONG)(modeW * (modeBpp / 8)); pD->dwRefreshRate = modeHz;
        if (modeBpp == 16) fill_pf_rgb(&pD->ddpfPixelFormat, 16, 0x0000F800u, 0x000007E0u, 0x0000001Fu, 0);
        else fill_pf_rgb(&pD->ddpfPixelFormat, 32, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0);
        return DD_OK;
    }
    STDMETHOD(GetFourCCCodes)(LPDWORD pN, LPDWORD pCodes) {
        static const DWORD kCC[] = { MAKEFOURCC('D','X','T','1'), MAKEFOURCC('D','X','T','3'), MAKEFOURCC('D','X','T','5') };
        if (pN) {
            if (pCodes && *pN >= 3) memcpy(pCodes, kCC, sizeof(kCC));
            *pN = 3;
        }
        return DD_OK;
    }
    STDMETHOD(GetGDISurface)(IDirectDrawSurface7 **) { return DDERR_NOTFOUND; }
    STDMETHOD(GetMonitorFrequency)(LPDWORD pF) { if (pF) *pF = modeHz; return DD_OK; }
    STDMETHOD(GetScanLine)(LPDWORD pL) { if (pL) *pL = 0; return DD_OK; }
    STDMETHOD(GetVerticalBlankStatus)(LPBOOL pB) { if (pB) *pB = TRUE; return DD_OK; }
    STDMETHOD(Initialize)(GUID *) { return DD_OK; }
    STDMETHOD(RestoreDisplayMode)() { return DD_OK; }
    STDMETHOD(SetCooperativeLevel)(HWND h, DWORD fl) { hwnd = h; coopFlags = fl; return DD_OK; }
    STDMETHOD(SetDisplayMode)(DWORD w, DWORD h, DWORD bpp, DWORD hz, DWORD) {
        modeW = w; modeH = h; modeBpp = bpp ? bpp : 32; modeHz = hz ? hz : 60;
        traceDD("SetDisplayMode %ux%u %ubpp @%u\n", modeW, modeH, modeBpp, modeHz);
        return DD_OK;
    }
    STDMETHOD(WaitForVerticalBlank)(DWORD, HANDLE) { return DD_OK; }
    STDMETHOD(GetAvailableVidMem)(DDSCAPS2_7 *, LPDWORD pTot, LPDWORD pFree) {
        if (pTot) *pTot = 256u * 1024u * 1024u;
        if (pFree) *pFree = 256u * 1024u * 1024u;
        return DD_OK;
    }
    STDMETHOD(GetSurfaceFromDC)(HDC, IDirectDrawSurface7 **) { return DDERR_NOTFOUND; }
    STDMETHOD(RestoreAllSurfaces)() { return DD_OK; }
    STDMETHOD(TestCooperativeLevel)() { return DD_OK; }
    STDMETHOD(GetDeviceIdentifier)(DDDEVICEIDENTIFIER2_7 *pId, DWORD) {
        if (!pId) return DDERR_INVALIDPARAMS;
        memset(pId, 0, sizeof(*pId));
        lstrcpynA(pId->szDriver, "xpnpt.sys", sizeof(pId->szDriver));
        lstrcpynA(pId->szDescription, "Virtual Aero Glass XP Neptune (Metal)", sizeof(pId->szDescription));
        pId->liDriverVersion.HighPart = 0x0006000E;
        pId->liDriverVersion.LowPart  = 0x000A0001;
        pId->dwVendorId = 0x1AF4; pId->dwDeviceId = 0x1050;
        pId->guidDeviceIdentifier.Data1 = 0x56414737u; /* "VAG7" */
        return DD_OK;
    }
    STDMETHOD(StartModeTest)(LPSIZE, DWORD, DWORD) { return DD_OK; }
    STDMETHOD(EvaluateMode)(DWORD, DWORD *) { return DD_OK; }
};

/* ---- Out-of-line implementations ---- */
// XpD3D7 is an interface of XpDD7, not a separately allocated object.
// Use the parent's single reference count and canonical IUnknown identity.
HRESULT STDMETHODCALLTYPE XpD3D7::QueryInterface(REFIID riid, void **ppv) {
    return dd->QueryInterface(riid, ppv);
}
ULONG STDMETHODCALLTYPE XpD3D7::AddRef() { return dd->AddRef(); }
ULONG STDMETHODCALLTYPE XpD3D7::Release() { return dd->Release(); }


XpDD7Surface::XpDD7Surface(XpDD7 *owner, const DDSURFACEDESC2_7 *d)
    : refs(1), dd(owner), fmt(D3DFMT_X8R8G8B8), width(owner->modeW), height(owner->modeH),
      pitch(0), pixels(NULL), hasColorKey(false), attachedBB(NULL), attachedZ(NULL), parentTex(NULL),
      clipper(NULL), palette(NULL), tex9(NULL), texDirty(false), mipDirty(false),
      isPrimary(false), isBackbuffer(false), isTexture(false), isZBuffer(false) {
    memset(&desc, 0, sizeof(desc));
    memset(&ckSrcBlt, 0, sizeof(ckSrcBlt));
    memset(&ckDstBlt, 0, sizeof(ckDstBlt));
    if (d) {
        desc = *d;
        if ((d->dwFlags & DDSD_WIDTH) && d->dwWidth) width = d->dwWidth;
        if ((d->dwFlags & DDSD_HEIGHT) && d->dwHeight) height = d->dwHeight;
        isPrimary    = (d->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE) != 0;
        isBackbuffer = (d->ddsCaps.dwCaps & DDSCAPS_BACKBUFFER) != 0;
        isTexture    = (d->ddsCaps.dwCaps & DDSCAPS_TEXTURE) != 0;
        isZBuffer    = (d->ddsCaps.dwCaps & DDSCAPS_ZBUFFER) != 0;
        if (d->dwFlags & DDSD_PIXELFORMAT) fmt = pf_to_d3dfmt(d->ddpfPixelFormat);
        else if (isZBuffer) fmt = D3DFMT_D24S8;
        else fmt = (owner->modeBpp == 16) ? D3DFMT_R5G6B5 : D3DFMT_X8R8G8B8;
        if (d->dwFlags & DDSD_CKSRCBLT) { ckSrcBlt = d->ddckCKSrcBlt; hasColorKey = true; }
    }
    desc.dwSize = sizeof(desc);
    desc.dwFlags |= DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT;
    desc.dwWidth = width; desc.dwHeight = height;
    pitch = fmt_pitch(fmt, width);
    desc.lPitch = (LONG)pitch;
    if (!(d && (d->dwFlags & DDSD_PIXELFORMAT))) {
        if (fmt == D3DFMT_R5G6B5) fill_pf_rgb(&desc.ddpfPixelFormat, 16, 0xF800u, 0x07E0u, 0x001Fu, 0);
        else fill_pf_rgb(&desc.ddpfPixelFormat, 32, 0x00FF0000u, 0x0000FF00u, 0x000000FFu, fmt == D3DFMT_A8R8G8B8 ? 0xFF000000u : 0);
    }
    UINT sz = fmt_bytes(fmt, width, height);
    pixels = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz ? sz : 4);
}

XpDD7Surface::~XpDD7Surface() {
    if (tex9) tex9->Release();
    if (palette) palette->Release();
    if (clipper) clipper->Release();
    if (attachedZ) attachedZ->Release();
    if (attachedBB) attachedBB->Release();
    if (pixels) HeapFree(GetProcessHeap(), 0, pixels);
}

IDirect3DTexture9 *XpDD7Surface::EnsureTex9(IDirect3DDevice9 *dev9) {
    if (!dev9 || !pixels) return tex9;
    if (tex9 && !texDirty && !mipDirty) return tex9;
    UINT lvls = 1;
    for (XpDD7Surface *m = attachedBB; isTexture && m && lvls < 16; m = m->attachedBB) ++lvls;
    if (!tex9) {
        if (FAILED(dev9->CreateTexture(width, height, lvls, 0, fmt, D3DPOOL_MANAGED, &tex9, NULL)) || !tex9)
            return NULL;
        texDirty = true;
        mipDirty = (lvls > 1);
    }
    XpDD7Surface *cur = this;
    for (UINT lvl = 0; lvl < lvls && cur; ++lvl, cur = cur->attachedBB) {
        if ((lvl == 0 && texDirty) || cur->texDirty) {
            D3DLOCKED_RECT lr;
            if (SUCCEEDED(tex9->LockRect(lvl, &lr, NULL, 0))) {
                UINT rows = (cur->fmt == D3DFMT_DXT1 || cur->fmt == D3DFMT_DXT2 || cur->fmt == D3DFMT_DXT3 ||
                             cur->fmt == D3DFMT_DXT4 || cur->fmt == D3DFMT_DXT5) ? ((cur->height + 3u) / 4u) : cur->height;
                for (UINT y = 0; y < rows; ++y)
                    memcpy((BYTE *)lr.pBits + y * lr.Pitch, cur->pixels + y * cur->pitch, cur->pitch);
                tex9->UnlockRect(lvl);
                cur->texDirty = false;
            }
        }
    }
    texDirty = false;
    mipDirty = false;
    return tex9;
}

void XpDD7Surface::SyncFromBackbuffer() {
    if (!dd->activeDev9 || !pixels || (!isPrimary && !isBackbuffer)) return;
    IDirect3DSurface9 *bb = NULL;
    if (SUCCEEDED(dd->activeDev9->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(bb->LockRect(&lr, NULL, D3DLOCK_READONLY))) {
            if (fmt == D3DFMT_R5G6B5) {
                for (UINT y = 0; y < height; ++y) {
                    const DWORD *src = (const DWORD *)((const BYTE *)lr.pBits + y * lr.Pitch);
                    WORD *dst = (WORD *)(pixels + y * pitch);
                    for (UINT x = 0; x < width; ++x) {
                        DWORD c = src[x];
                        dst[x] = (WORD)((((c >> 19) & 0x1Fu) << 11) | (((c >> 10) & 0x3Fu) << 5) | ((c >> 3) & 0x1Fu));
                    }
                }
            } else {
                UINT rowBytes = width * 4u;
                for (UINT y = 0; y < height; ++y)
                    memcpy(pixels + y * pitch, (const BYTE *)lr.pBits + y * lr.Pitch, rowBytes);
            }
            bb->UnlockRect();
        }
        bb->Release();
    }
}

HRESULT STDMETHODCALLTYPE XpDD7Surface::Lock(LPRECT pR, DDSURFACEDESC2_7 *pD, DWORD, HANDLE) {
    if (!pD || !pixels) return DDERR_INVALIDPARAMS;
    if ((isPrimary || isBackbuffer) && dd->activeDev9) SyncFromBackbuffer();
    DWORD sz = pD->dwSize;
    DWORD cp = (sz && sz < sizeof(desc)) ? sz : (DWORD)sizeof(desc);
    DDSURFACEDESC2_7 tmp = desc;
    tmp.dwSize = cp;
    tmp.dwFlags |= DDSD_LPSURFACE | DDSD_PITCH;
    tmp.lPitch = (LONG)pitch;
    UINT bpp = (fmt == D3DFMT_R5G6B5 || fmt == D3DFMT_A1R5G5B5 || fmt == D3DFMT_A4R4G4B4) ? 2u : 4u;
    if (pR) tmp.lpSurface = pixels + (size_t)pR->top * pitch + (size_t)pR->left * bpp;
    else tmp.lpSurface = pixels;
    memcpy(pD, &tmp, cp);
    if (isPrimary || isBackbuffer) traceDD("Surface::Lock %ux%u fmt=%u\n", width, height, (unsigned)fmt);
    return DD_OK;
}

HRESULT STDMETHODCALLTYPE XpDD7Surface::Unlock(LPRECT) {
    if (isTexture) {
        texDirty = true;
        if (parentTex) parentTex->mipDirty = true;
        else mipDirty = true;
    }
    return DD_OK;
}

HRESULT STDMETHODCALLTYPE XpDD7Surface::Blt(LPRECT dstR, IDirectDrawSurface7 *srcS, LPRECT srcR, DWORD flags, DDBLTFX7 *fx) {
    if (!pixels) return DD_OK;
    RECT dr;
    if (dstR) dr = *dstR;
    else { dr.left = 0; dr.top = 0; dr.right = (LONG)width; dr.bottom = (LONG)height; }
    if (dr.left < 0) dr.left = 0; if (dr.top < 0) dr.top = 0;
    if ((UINT)dr.right > width) dr.right = (LONG)width;
    if ((UINT)dr.bottom > height) dr.bottom = (LONG)height;
    UINT bpp = (fmt == D3DFMT_R5G6B5 || fmt == D3DFMT_A1R5G5B5 || fmt == D3DFMT_A4R4G4B4) ? 2u : 4u;
    if (flags & DDBLT_COLORFILL) {
        DWORD col = fx ? fx->dwFillColor : 0;
        for (LONG y = dr.top; y < dr.bottom; ++y) {
            BYTE *row = pixels + y * pitch;
            if (bpp == 2) {
                WORD *p = (WORD *)row;
                for (LONG x = dr.left; x < dr.right; ++x) p[x] = (WORD)col;
            } else {
                DWORD *p = (DWORD *)row;
                for (LONG x = dr.left; x < dr.right; ++x) p[x] = col;
            }
        }
        if (isTexture) texDirty = true;
        return DD_OK;
    }
    if (srcS) {
        XpDD7Surface *s = (XpDD7Surface *)srcS;
        if (!s->pixels) return DD_OK;
        RECT sr;
    if (srcR) sr = *srcR;
    else { sr.left = 0; sr.top = 0; sr.right = (LONG)s->width; sr.bottom = (LONG)s->height; }
        UINT rw = (UINT)(dr.right - dr.left);
        UINT rh = (UINT)(dr.bottom - dr.top);
        UINT srw = (UINT)(sr.right - sr.left);
        UINT srh = (UINT)(sr.bottom - sr.top);
        if (rw > srw) rw = srw;
        if (rh > srh) rh = srh;
        for (UINT y = 0; y < rh; ++y) {
            memcpy(pixels + (dr.top + y) * pitch + dr.left * bpp,
                   s->pixels + (sr.top + y) * s->pitch + sr.left * bpp,
                   rw * bpp);
        }
        if (isTexture) texDirty = true;
    }
    return DD_OK;
}

HRESULT STDMETHODCALLTYPE XpDD7Surface::BltFast(DWORD x, DWORD y, IDirectDrawSurface7 *srcS, LPRECT srcR, DWORD trans) {
    if (!srcS) return DDERR_INVALIDPARAMS;
    XpDD7Surface *s = (XpDD7Surface *)srcS;
    RECT sr;
    if (srcR) sr = *srcR;
    else { sr.left = 0; sr.top = 0; sr.right = (LONG)s->width; sr.bottom = (LONG)s->height; }
    RECT dr = { (LONG)x, (LONG)y, (LONG)(x + (sr.right - sr.left)), (LONG)(y + (sr.bottom - sr.top)) };
    return Blt(&dr, srcS, &sr, trans ? DDBLT_KEYSRC : 0, NULL);
}

HRESULT STDMETHODCALLTYPE XpDD7Surface::Flip(IDirectDrawSurface7 *, DWORD) {
    if (dd->activeDev9) return dd->activeDev9->Present(NULL, NULL, dd->hwnd, NULL);
    return DD_OK;
}

HRESULT STDMETHODCALLTYPE XpDD7Surface::GetDDInterface(LPVOID *ppDD) {
    if (!ppDD) return DDERR_INVALIDPARAMS;
    traceDD("Surface::GetDDInterface\n");
    *ppDD = dd; dd->AddRef(); return DD_OK;
}

XpD3D7Device::XpD3D7Device(XpD3D7 *owner, IDirect3DDevice9 *d9, XpDD7Surface *rt, const GUID &guid)
    : refs(1), d3d7(owner), dev9(d9), curRT(rt), devGuid(guid),
      lastFVF(0), shadersCleared(false), lastVB9(NULL), lastVBStride(0) {
    if (d3d7) d3d7->AddRef();
    if (dev9) dev9->AddRef();
    if (curRT) curRT->AddRef();
    if (d3d7 && d3d7->dd) d3d7->dd->activeDev9 = dev9;
    memset(curTex, 0, sizeof(curTex));
}

XpD3D7Device::~XpD3D7Device() {
    for (UINT i = 0; i < 8; ++i) if (curTex[i]) curTex[i]->Release();
    if (curRT) curRT->Release();
    if (d3d7 && d3d7->dd && d3d7->dd->activeDev9 == dev9) d3d7->dd->activeDev9 = NULL;
    if (dev9) dev9->Release();
    if (d3d7) d3d7->Release();
}

HRESULT STDMETHODCALLTYPE XpD3D7Device::GetDirect3D(IDirect3D7 **ppD3D) {
    if (!ppD3D) return DDERR_INVALIDPARAMS;
    *ppD3D = d3d7; if (d3d7) d3d7->AddRef(); return DD_OK;
}

HRESULT STDMETHODCALLTYPE XpD3D7::CreateDevice(REFCLSID rclsid, IDirectDrawSurface7 *pRT, IDirect3DDevice7 **ppDev) {
    if (!pRT || !ppDev) return DDERR_INVALIDPARAMS;
    XpDD7Surface *rt = (XpDD7Surface *)pRT;
    D3DPRESENT_PARAMETERS pp9;
    memset(&pp9, 0, sizeof(pp9));
    pp9.BackBufferWidth = rt->width;
    pp9.BackBufferHeight = rt->height;
    pp9.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp9.BackBufferCount = 1;
    pp9.SwapEffect = D3DSWAPEFFECT_COPY;
    pp9.hDeviceWindow = dd->hwnd;
    pp9.Windowed = (dd->coopFlags & DDSCL_FULLSCREEN) ? FALSE : TRUE;
    pp9.EnableAutoDepthStencil = (rt->attachedZ != NULL);
    pp9.AutoDepthStencilFormat = D3DFMT_D24S8;
    IDirect3DDevice9 *dev9 = NULL;
    HRESULT hr = dd->d3d9->CreateDevice(0, D3DDEVTYPE_HAL, dd->hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp9, &dev9);
    traceDD("D3D7 CreateDevice %ux%u fmt=%u win=%d z=%d -> hr=0x%08lx\n",
            pp9.BackBufferWidth, pp9.BackBufferHeight, (unsigned)pp9.BackBufferFormat,
            pp9.Windowed, pp9.EnableAutoDepthStencil ? 1 : 0, (unsigned long)hr);
    if (FAILED(hr) || !dev9) return hr;
    *ppDev = new XpD3D7Device(this, dev9, rt, rclsid);
    dev9->Release();
    return DD_OK;
}

/* ---- Exported entry points ---- */
extern "C" HRESULT WINAPI DirectDrawCreateEx(GUID *, LPVOID *lplpDD, REFIID iid, IUnknown *) {
    if (!lplpDD) return DDERR_INVALIDPARAMS;
    if (iid != VAG_IID_IDirectDraw7 && iid != VAG_IID_IDirectDraw4) {
        traceDD("DirectDrawCreateEx UNSUP iid={%08lx-%04x-%04x-...}\n",
                (unsigned long)iid.Data1, (unsigned long)iid.Data2, (unsigned long)iid.Data3);
        return E_NOINTERFACE;
    }
    HMODULE h9 = load_local_d3d9();
    if (!h9) { traceDD("DirectDrawCreateEx FAIL: could not load d3d9.dll\n"); return DDERR_GENERIC; }
    PFN_Direct3DCreate9 fn = (PFN_Direct3DCreate9)GetProcAddress(h9, "Direct3DCreate9");
    if (!fn) return DDERR_GENERIC;
    IDirect3D9 *p9 = fn(D3D_SDK_VERSION);
    if (!p9) return DDERR_GENERIC;
    char exe[MAX_PATH] = { 0 };
    GetModuleFileNameA(NULL, exe, MAX_PATH - 1);
    traceDD("DirectDrawCreateEx exe=%s -> Neptune d3d9.dll\n", exe);
    *lplpDD = new XpDD7(p9);
    p9->Release();
    return DD_OK;
}

extern "C" HRESULT WINAPI DirectDrawCreate(GUID *lpGUID, IDirectDraw7 **lplpDD, IUnknown *pUnk) {
    return DirectDrawCreateEx(lpGUID, (LPVOID *)lplpDD, VAG_IID_IDirectDraw7, pUnk);
}

extern "C" HRESULT WINAPI DirectDrawEnumerateA(LPDDENUMCALLBACKA_7 cb, LPVOID ctx) {
    if (cb) cb(NULL, (LPSTR)"display", (LPSTR)"Virtual Aero Glass XP Neptune (Metal)", ctx);
    return DD_OK;
}
extern "C" HRESULT WINAPI DirectDrawEnumerateW(LPDDENUMCALLBACKW_7 cb, LPVOID ctx) {
    if (cb) cb(NULL, (LPWSTR)L"display", (LPWSTR)L"Virtual Aero Glass XP Neptune (Metal)", ctx);
    return DD_OK;
}
extern "C" HRESULT WINAPI DirectDrawEnumerateExA(LPDDENUMCALLBACKEXA_7 cb, LPVOID ctx, DWORD) {
    if (cb) cb(NULL, (LPSTR)"display", (LPSTR)"Virtual Aero Glass XP Neptune (Metal)", ctx, NULL);
    return DD_OK;
}
extern "C" HRESULT WINAPI DirectDrawEnumerateExW(LPDDENUMCALLBACKEXW_7 cb, LPVOID ctx, DWORD) {
    if (cb) cb(NULL, (LPWSTR)L"display", (LPWSTR)L"Virtual Aero Glass XP Neptune (Metal)", ctx, NULL);
    return DD_OK;
}
extern "C" HRESULT WINAPI DirectDrawCreateClipper(DWORD, IDirectDrawClipper **ppC, IUnknown *) {
    if (!ppC) return DDERR_INVALIDPARAMS; *ppC = new XpDD7Clipper(); return DD_OK;
}

BOOL APIENTRY DllMain(HMODULE hMod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hDDMod = hMod;
        DisableThreadLibraryCalls(hMod);
    }
    return TRUE;
}
