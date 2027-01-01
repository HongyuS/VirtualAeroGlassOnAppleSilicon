// SPDX-License-Identifier: MIT
// Lightweight Direct3D 8/8.1 -> Direct3D 9 wrapper for XP Neptune.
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
#include "d3d8_min.h"

/* D3D8 extra structures & constants not in d3d8_min.h */
#pragma pack(push, 4)
typedef struct _D3DSURFACE_DESC8 {
    D3DFORMAT           Format;
    D3DRESOURCETYPE     Type;
    DWORD               Usage;
    D3DPOOL             Pool;
    UINT                Size;
    D3DMULTISAMPLE_TYPE MultiSampleType;
    UINT                Width;
    UINT                Height;
} D3DSURFACE_DESC8;

typedef struct _D3DVOLUME_DESC8 {
    D3DFORMAT       Format;
    D3DRESOURCETYPE Type;
    DWORD           Usage;
    D3DPOOL         Pool;
    UINT            Size;
    UINT            Width;
    UINT            Height;
    UINT            Depth;
} D3DVOLUME_DESC8;

typedef struct _D3DLOCKED_BOX8 {
    INT   RowPitch;
    INT   SlicePitch;
    void *pBits;
} D3DLOCKED_BOX8;

typedef struct _D3DBOX8 {
    UINT Left, Top, Right, Bottom, Front, Back;
} D3DBOX8;

typedef struct _D3DVERTEXBUFFER_DESC8 {
    D3DFORMAT       Format;
    D3DRESOURCETYPE Type;
    DWORD           Usage;
    D3DPOOL         Pool;
    UINT            Size;
    DWORD           FVF;
} D3DVERTEXBUFFER_DESC8;

typedef struct _D3DINDEXBUFFER_DESC8 {
    D3DFORMAT       Format;
    D3DRESOURCETYPE Type;
    DWORD           Usage;
    D3DPOOL         Pool;
    UINT            Size;
} D3DINDEXBUFFER_DESC8;

typedef struct _D3DDEVICE_CREATION_PARAMETERS8 {
    UINT       AdapterOrdinal;
    D3DDEVTYPE DeviceType;
    HWND       hFocusWindow;
    DWORD      BehaviorFlags;
} D3DDEVICE_CREATION_PARAMETERS8;
#pragma pack(pop)

/* D3D8 texture stage states that moved to D3DSAMPLERSTATETYPE in D3D9 */
#define D3DTSS8_ADDRESSU      13u
#define D3DTSS8_ADDRESSV      14u
#define D3DTSS8_BORDERCOLOR   15u
#define D3DTSS8_MAGFILTER     16u
#define D3DTSS8_MINFILTER     17u
#define D3DTSS8_MIPFILTER     18u
#define D3DTSS8_MIPMAPLODBIAS 19u
#define D3DTSS8_MAXMIPLEVEL   20u
#define D3DTSS8_MAXANISOTROPY 21u
#define D3DTSS8_ADDRESSW      25u

/* D3D8 vertex shader declaration token macros */
#define D3DVSD_TOKENTYPE_MASK  0xE0000000u
#define D3DVSD_TOKENTYPE_SHIFT 29u
#define D3DVSD_TOKEN_NOP       0u
#define D3DVSD_TOKEN_STREAM    1u
#define D3DVSD_TOKEN_STREAMDATA 2u
#define D3DVSD_TOKEN_TESSELLATOR 3u
#define D3DVSD_TOKEN_CONSTMEM  4u
#define D3DVSD_TOKEN_EXT       5u
#define D3DVSD_TOKEN_END       7u

#define D3DVSDT_FLOAT1   0x00u
#define D3DVSDT_FLOAT2   0x01u
#define D3DVSDT_FLOAT3   0x02u
#define D3DVSDT_FLOAT4   0x03u
#define D3DVSDT_D3DCOLOR 0x04u
#define D3DVSDT_UBYTE4   0x05u
#define D3DVSDT_SHORT2   0x06u
#define D3DVSDT_SHORT4   0x07u

/* D3D8 removed/remapped render states */
#define D3DRS8_LINEPATTERN    10u
#define D3DRS8_ZVISIBLE       30u
#define D3DRS8_EDGEANTIALIAS  40u
#define D3DRS8_ZBIAS          47u
#define D3DRS8_SOFTWAREVERTEXPROCESSING 153u
#define D3DRS8_PATCHSEGMENTS  164u

/* D3D8 caps masks not in d3d9.h */
#ifndef D3DCAPS2_CANRENDERWINDOWED
#define D3DCAPS2_CANRENDERWINDOWED 0x00080000u
#endif
#ifndef D3DCAPS2_FULLSCREENGAMMA
#define D3DCAPS2_FULLSCREENGAMMA   0x00020000u
#endif
#ifndef D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD
#define D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD 0x00000020u
#endif

/* Additional D3D8 COM interfaces */
struct IDirect3DVolume8 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice8 **ppDevice) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, const void *, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, void *, DWORD *) = 0;
    virtual HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetContainer(REFIID, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDesc(D3DVOLUME_DESC8 *pDesc) = 0;
    virtual HRESULT STDMETHODCALLTYPE LockBox(D3DLOCKED_BOX8 *pLockedBox, const D3DBOX8 *pBox, DWORD Flags) = 0;
    virtual HRESULT STDMETHODCALLTYPE UnlockBox(void) = 0;
};

struct IDirect3DVolumeTexture8 : public IDirect3DBaseTexture8 {
    virtual HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT Level, D3DVOLUME_DESC8 *pDesc) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT Level, IDirect3DVolume8 **ppVolumeLevel) = 0;
    virtual HRESULT STDMETHODCALLTYPE LockBox(UINT Level, D3DLOCKED_BOX8 *pLockedBox, const D3DBOX8 *pBox, DWORD Flags) = 0;
    virtual HRESULT STDMETHODCALLTYPE UnlockBox(UINT Level) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddDirtyBox(const D3DBOX8 *pDirtyBox) = 0;
};

struct IDirect3DCubeTexture8 : public IDirect3DBaseTexture8 {
    virtual HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT Level, void *pDesc) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES FaceType, UINT Level, IDirect3DSurface8 **ppCubeMapSurface) = 0;
    virtual HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES FaceType, UINT Level, D3DLOCKED_RECT *pLockedRect, const RECT *pRect, DWORD Flags) = 0;
    virtual HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES FaceType, UINT Level) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES FaceType, const RECT *pDirtyRect) = 0;
};

struct IDirect3DVertexBuffer8 : public IDirect3DResource8 {
    virtual HRESULT STDMETHODCALLTYPE Lock(UINT OffsetToLock, UINT SizeToLock, BYTE **ppbData, DWORD Flags) = 0;
    virtual HRESULT STDMETHODCALLTYPE Unlock(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC8 *pDesc) = 0;
};

struct IDirect3DIndexBuffer8 : public IDirect3DResource8 {
    virtual HRESULT STDMETHODCALLTYPE Lock(UINT OffsetToLock, UINT SizeToLock, BYTE **ppbData, DWORD Flags) = 0;
    virtual HRESULT STDMETHODCALLTYPE Unlock(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDesc(D3DINDEXBUFFER_DESC8 *pDesc) = 0;
};

struct IDirect3DSwapChain8 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Present(const RECT *pSourceRect, const RECT *pDestRect, HWND hDestWindowOverride, const RGNDATA *pDirtyRegion) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT BackBuffer, D3DBACKBUFFER_TYPE Type, IDirect3DSurface8 **ppBackBuffer) = 0;
};

/* ---- Trace helper ---- */
static HMODULE g_hD3D8Mod = NULL;
static HMODULE g_hD3D9Mod = NULL;
static FILE *g_trace8 = NULL;
static bool g_trace8Init = false;

static void trace8(const char *fmt, ...) {
    if (!g_trace8Init) {
        g_trace8Init = true;
        char path[MAX_PATH];
        if (GetEnvironmentVariableA("VAG_XPD3D8_TRACE", path, sizeof(path)) > 0 ||
            GetEnvironmentVariableA("VAG_XPD3D9_TRACE", path, sizeof(path)) > 0) {
            g_trace8 = fopen(path, "a");
        }
    }
    if (!g_trace8) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_trace8, fmt, ap);
    va_end(ap);
    fflush(g_trace8);
}

static void convert_caps9_to_8(const D3DCAPS9 &c9, D3DCAPS8 *out) {
    D3DCAPS9 c8 = c9;
    c8.Caps &= D3DCAPS_READ_SCANLINE;
    c8.Caps2 = D3DCAPS2_CANRENDERWINDOWED | D3DCAPS2_DYNAMICTEXTURES | D3DCAPS2_FULLSCREENGAMMA;
    c8.Caps3 = D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD;
    c8.DevCaps |= 0x00000010u /* EXECUTESYSTEMMEMORY */ |
                  0x00000020u /* EXECUTEVIDEOMEMORY */ |
                  0x00000040u /* TLVERTEXSYSTEMMEMORY */ |
                  0x00000080u /* TLVERTEXVIDEOMEMORY */ |
                  0x00000400u /* DRAWPRIMTLVERTEX */ |
                  0x00002000u /* DRAWPRIMITIVES2 */ |
                  0x00008000u /* DRAWPRIMITIVES2EX */ |
                  0x00040000u /* CANBLTSYSTONONLOCAL */;
    c8.PrimitiveMiscCaps &= (D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE |
                             D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW |
                             D3DPMISCCAPS_COLORWRITEENABLE |
                             D3DPMISCCAPS_CLIPPLANESCALEDPOINTS |
                             D3DPMISCCAPS_CLIPTLVERTS |
                             D3DPMISCCAPS_TSSARGTEMP | D3DPMISCCAPS_BLENDOP);
    c8.RasterCaps &= (D3DPRASTERCAPS_DITHER | D3DPRASTERCAPS_ZTEST |
                      D3DPRASTERCAPS_FOGVERTEX | D3DPRASTERCAPS_FOGTABLE |
                      D3DPRASTERCAPS_MIPMAPLODBIAS | D3DPRASTERCAPS_ANISOTROPY |
                      D3DPRASTERCAPS_WFOG | D3DPRASTERCAPS_ZFOG |
                      D3DPRASTERCAPS_COLORPERSPECTIVE);
    c8.SrcBlendCaps  &= ~D3DPBLENDCAPS_BLENDFACTOR;
    c8.DestBlendCaps &= ~D3DPBLENDCAPS_BLENDFACTOR;
    c8.TextureAddressCaps       &= ~D3DPTADDRESSCAPS_MIRRORONCE;
    c8.VolumeTextureAddressCaps &= ~D3DPTADDRESSCAPS_MIRRORONCE;
    c8.LineCaps    &= ~D3DLINECAPS_ANTIALIAS;
    c8.StencilCaps &= ~D3DSTENCILCAPS_TWOSIDED;
    c8.VertexShaderVersion   = D3DVS_VERSION(1, 1);
    c8.MaxVertexShaderConst  = 96;
    c8.PixelShaderVersion    = D3DPS_VERSION(1, 4);
    c8.PixelShader1xMaxValue = 8.0f;
    const size_t cbCaps8 = offsetof(D3DCAPS9, DevCaps2); /* 212 bytes */
    memcpy(out, &c8, cbCaps8);
}

static void convert_pp8_to_9(const D3DPRESENT_PARAMETERS8 *in, D3DPRESENT_PARAMETERS *out) {
    memset(out, 0, sizeof(*out));
    if (!in) return;
    out->BackBufferWidth            = in->BackBufferWidth;
    out->BackBufferHeight           = in->BackBufferHeight;
    out->BackBufferFormat           = in->BackBufferFormat;
    out->BackBufferCount            = in->BackBufferCount ? in->BackBufferCount : 1;
    out->MultiSampleType            = D3DMULTISAMPLE_NONE;
    out->MultiSampleQuality         = 0;
    out->SwapEffect                 = (in->SwapEffect == 4 /* COPY_VSYNC */) ? D3DSWAPEFFECT_COPY : in->SwapEffect;
    out->hDeviceWindow              = in->hDeviceWindow;
    out->Windowed                   = in->Windowed;
    out->EnableAutoDepthStencil     = in->EnableAutoDepthStencil;
    out->AutoDepthStencilFormat     = in->AutoDepthStencilFormat;
    out->Flags                      = in->Flags;
    out->FullScreen_RefreshRateInHz = in->FullScreen_RefreshRateInHz;
    out->PresentationInterval       = (in->SwapEffect == 4)
        ? D3DPRESENT_INTERVAL_ONE
        : (in->FullScreen_PresentationInterval ? in->FullScreen_PresentationInterval : D3DPRESENT_INTERVAL_DEFAULT);
}

static UINT approx_surface_bytes(const D3DSURFACE_DESC &d) {
    UINT bpp = 4;
    switch (d.Format) {
    case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5:
    case D3DFMT_A4R4G4B4: case D3DFMT_A8L8: case D3DFMT_D16: case D3DFMT_V8U8:
        bpp = 2; break;
    case D3DFMT_R8G8B8: bpp = 3; break;
    case D3DFMT_A8: case D3DFMT_L8: bpp = 1; break;
    case D3DFMT_DXT1: return ((d.Width + 3u) / 4u) * ((d.Height + 3u) / 4u) * 8u;
    case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5:
        return ((d.Width + 3u) / 4u) * ((d.Height + 3u) / 4u) * 16u;
    default: bpp = 4; break;
    }
    return d.Width * d.Height * bpp;
}

static void convert_sdesc9_to_8(const D3DSURFACE_DESC &s9, D3DSURFACE_DESC8 *out) {
    out->Format          = s9.Format;
    out->Type            = s9.Type;
    out->Usage           = s9.Usage;
    out->Pool            = s9.Pool;
    out->Size            = approx_surface_bytes(s9);
    out->MultiSampleType = s9.MultiSampleType;
    out->Width           = s9.Width;
    out->Height          = s9.Height;
}

static BOOL map_tss_to_samp8(DWORD t, D3DSAMPLERSTATETYPE *out) {
    switch (t) {
    case D3DTSS8_ADDRESSU:      *out = D3DSAMP_ADDRESSU; return TRUE;
    case D3DTSS8_ADDRESSV:      *out = D3DSAMP_ADDRESSV; return TRUE;
    case D3DTSS8_BORDERCOLOR:   *out = D3DSAMP_BORDERCOLOR; return TRUE;
    case D3DTSS8_MAGFILTER:     *out = D3DSAMP_MAGFILTER; return TRUE;
    case D3DTSS8_MINFILTER:     *out = D3DSAMP_MINFILTER; return TRUE;
    case D3DTSS8_MIPFILTER:     *out = D3DSAMP_MIPFILTER; return TRUE;
    case D3DTSS8_MIPMAPLODBIAS: *out = D3DSAMP_MIPMAPLODBIAS; return TRUE;
    case D3DTSS8_MAXMIPLEVEL:   *out = D3DSAMP_MAXMIPLEVEL; return TRUE;
    case D3DTSS8_MAXANISOTROPY: *out = D3DSAMP_MAXANISOTROPY; return TRUE;
    case D3DTSS8_ADDRESSW:      *out = D3DSAMP_ADDRESSW; return TRUE;
    default: return FALSE;
    }
}

static void map_vsd_reg_to_usage(UINT reg, BYTE *usage, BYTE *idx) {
    switch (reg) {
    case 0:  *usage = D3DDECLUSAGE_POSITION;     *idx = 0; break;
    case 1:  *usage = D3DDECLUSAGE_BLENDWEIGHT;  *idx = 0; break;
    case 2:  *usage = D3DDECLUSAGE_BLENDINDICES; *idx = 0; break;
    case 3:  *usage = D3DDECLUSAGE_NORMAL;       *idx = 0; break;
    case 4:  *usage = D3DDECLUSAGE_PSIZE;        *idx = 0; break;
    case 5:  *usage = D3DDECLUSAGE_COLOR;        *idx = 0; break;
    case 6:  *usage = D3DDECLUSAGE_COLOR;        *idx = 1; break;
    default:
        if (reg >= 7 && reg <= 14) { *usage = D3DDECLUSAGE_TEXCOORD; *idx = (BYTE)(reg - 7); }
        else { *usage = D3DDECLUSAGE_TEXCOORD; *idx = (BYTE)(reg & 7); }
        break;
    }
}

static BYTE map_vsdt_to_decltype(UINT t) {
    switch (t) {
    case D3DVSDT_FLOAT1:   return D3DDECLTYPE_FLOAT1;
    case D3DVSDT_FLOAT2:   return D3DDECLTYPE_FLOAT2;
    case D3DVSDT_FLOAT3:   return D3DDECLTYPE_FLOAT3;
    case D3DVSDT_FLOAT4:   return D3DDECLTYPE_FLOAT4;
    case D3DVSDT_D3DCOLOR: return D3DDECLTYPE_D3DCOLOR;
    case D3DVSDT_UBYTE4:   return D3DDECLTYPE_UBYTE4;
    case D3DVSDT_SHORT2:   return D3DDECLTYPE_SHORT2;
    case D3DVSDT_SHORT4:   return D3DDECLTYPE_SHORT4;
    default:               return D3DDECLTYPE_FLOAT3;
    }
}

static UINT vsdt_size(UINT t) {
    switch (t) {
    case D3DVSDT_FLOAT1:   return 4;
    case D3DVSDT_FLOAT2:   return 8;
    case D3DVSDT_FLOAT3:   return 12;
    case D3DVSDT_FLOAT4:   return 16;
    case D3DVSDT_D3DCOLOR: return 4;
    case D3DVSDT_UBYTE4:   return 4;
    case D3DVSDT_SHORT2:   return 4;
    case D3DVSDT_SHORT4:   return 8;
    default:               return 12;
    }
}

/* Forward declarations */
class XpD3D8;
class XpD3D8Device;
class XpD3D8Surface;
class XpD3D8Texture;
class XpD3D8CubeTexture;
class XpD3D8Volume;
class XpD3D8VolumeTexture;
class XpD3D8VB;
class XpD3D8IB;
class XpD3D8SwapChain;

#define XP8_MAX_VS_HANDLES 1024
#define XP8_MAX_PS_HANDLES 1024
#define XP8_MAX_SB_HANDLES 512

struct Xp8VsEntry {
    bool used;
    IDirect3DVertexDeclaration9 *decl;
    IDirect3DVertexShader9 *vs;
    DWORD *declToks;
    UINT declCount;
    DWORD *funcToks;
    UINT funcCount;
};

struct Xp8PsEntry {
    bool used;
    IDirect3DPixelShader9 *ps;
    DWORD *funcToks;
    UINT funcCount;
};

struct Xp8SbOp {
    enum Kind { OP_RS, OP_TSS, OP_SAMP, OP_VS, OP_PS, OP_TEX, OP_TRANSFORM } kind;
    DWORD arg0, arg1, arg2;
    D3DMATRIX mat;
    IDirect3DBaseTexture8 *tex;
};

struct Xp8SbEntry {
    bool used;
    IDirect3DStateBlock9 *sb;
    bool isCustom;
    Xp8SbOp ops[128];
    UINT nOps;
};

class XpD3D8Surface : public IDirect3DSurface8 {
public:
    LONG refs;
    XpD3D8Device *dev;
    IDirect3DSurface9 *s9;

    XpD3D8Surface(XpD3D8Device *d, IDirect3DSurface9 *p) : refs(1), dev(d), s9(p) {
        if (s9) s9->AddRef();
    }
    ~XpD3D8Surface() { if (s9) s9->Release(); }

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetDevice)(IDirect3DDevice8 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID g, const void *p, DWORD sz, DWORD fl) { return s9->SetPrivateData(g, p, sz, fl); }
    STDMETHOD(GetPrivateData)(REFGUID g, void *p, DWORD *psz) { return s9->GetPrivateData(g, p, psz); }
    STDMETHOD(FreePrivateData)(REFGUID g) { return s9->FreePrivateData(g); }
    STDMETHOD(GetContainer)(REFIID riid, void **ppC) { return s9->GetContainer(riid, ppC); }
    STDMETHOD(GetDesc)(void *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        D3DSURFACE_DESC d9;
        HRESULT hr = s9->GetDesc(&d9);
        if (SUCCEEDED(hr)) convert_sdesc9_to_8(d9, (D3DSURFACE_DESC8 *)pDesc);
        return hr;
    }
    STDMETHOD(LockRect)(D3DLOCKED_RECT *pLR, const RECT *pR, DWORD fl) { return s9->LockRect(pLR, pR, fl); }
    STDMETHOD(UnlockRect)() { return s9->UnlockRect(); }
};

class XpD3D8Volume : public IDirect3DVolume8 {
public:
    LONG refs;
    XpD3D8Device *dev;
    IDirect3DVolume9 *v9;

    XpD3D8Volume(XpD3D8Device *d, IDirect3DVolume9 *p) : refs(1), dev(d), v9(p) {
        if (v9) v9->AddRef();
    }
    ~XpD3D8Volume() { if (v9) v9->Release(); }

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetDevice)(IDirect3DDevice8 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID g, const void *p, DWORD sz, DWORD fl) { return v9->SetPrivateData(g, p, sz, fl); }
    STDMETHOD(GetPrivateData)(REFGUID g, void *p, DWORD *psz) { return v9->GetPrivateData(g, p, psz); }
    STDMETHOD(FreePrivateData)(REFGUID g) { return v9->FreePrivateData(g); }
    STDMETHOD(GetContainer)(REFIID riid, void **ppC) { return v9->GetContainer(riid, ppC); }
    STDMETHOD(GetDesc)(D3DVOLUME_DESC8 *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        D3DVOLUME_DESC d9;
        HRESULT hr = v9->GetDesc(&d9);
        if (SUCCEEDED(hr)) {
            pDesc->Format = d9.Format; pDesc->Type = d9.Type; pDesc->Usage = d9.Usage;
            pDesc->Pool = d9.Pool; pDesc->Size = d9.Width * d9.Height * d9.Depth * 4u;
            pDesc->Width = d9.Width; pDesc->Height = d9.Height; pDesc->Depth = d9.Depth;
        }
        return hr;
    }
    STDMETHOD(LockBox)(D3DLOCKED_BOX8 *pLB, const D3DBOX8 *pB, DWORD fl) {
        return v9->LockBox((D3DLOCKED_BOX *)pLB, (const D3DBOX *)pB, fl);
    }
    STDMETHOD(UnlockBox)() { return v9->UnlockBox(); }
};

class XpD3D8Texture : public IDirect3DTexture8 {
public:
    LONG refs;
    XpD3D8Device *dev;
    IDirect3DTexture9 *t9;

    XpD3D8Texture(XpD3D8Device *d, IDirect3DTexture9 *p) : refs(1), dev(d), t9(p) {
        if (t9) t9->AddRef();
    }
    ~XpD3D8Texture() { if (t9) t9->Release(); }

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetDevice)(IDirect3DDevice8 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID g, const void *p, DWORD sz, DWORD fl) { return t9->SetPrivateData(g, p, sz, fl); }
    STDMETHOD(GetPrivateData)(REFGUID g, void *p, DWORD *psz) { return t9->GetPrivateData(g, p, psz); }
    STDMETHOD(FreePrivateData)(REFGUID g) { return t9->FreePrivateData(g); }
    STDMETHOD_(DWORD, SetPriority)(DWORD p) { return t9->SetPriority(p); }
    STDMETHOD_(DWORD, GetPriority)() { return t9->GetPriority(); }
    STDMETHOD_(void, PreLoad)() { t9->PreLoad(); }
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_TEXTURE; }
    STDMETHOD_(DWORD, SetLOD)(DWORD l) { return t9->SetLOD(l); }
    STDMETHOD_(DWORD, GetLOD)() { return t9->GetLOD(); }
    STDMETHOD_(DWORD, GetLevelCount)() { return t9->GetLevelCount(); }
    STDMETHOD(GetLevelDesc)(UINT lvl, void *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        D3DSURFACE_DESC d9;
        HRESULT hr = t9->GetLevelDesc(lvl, &d9);
        if (SUCCEEDED(hr)) convert_sdesc9_to_8(d9, (D3DSURFACE_DESC8 *)pDesc);
        return hr;
    }
    STDMETHOD(GetSurfaceLevel)(UINT lvl, IDirect3DSurface8 **ppS) {
        if (!ppS) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *s9 = NULL;
        HRESULT hr = t9->GetSurfaceLevel(lvl, &s9);
        if (SUCCEEDED(hr) && s9) { *ppS = new XpD3D8Surface(dev, s9); s9->Release(); }
        return hr;
    }
    STDMETHOD(LockRect)(UINT lvl, D3DLOCKED_RECT *pLR, const RECT *pR, DWORD fl) { return t9->LockRect(lvl, pLR, pR, fl); }
    STDMETHOD(UnlockRect)(UINT lvl) { return t9->UnlockRect(lvl); }
    STDMETHOD(AddDirtyRect)(const RECT *pR) { return t9->AddDirtyRect(pR); }
};

class XpD3D8CubeTexture : public IDirect3DCubeTexture8 {
public:
    LONG refs;
    XpD3D8Device *dev;
    IDirect3DCubeTexture9 *c9;

    XpD3D8CubeTexture(XpD3D8Device *d, IDirect3DCubeTexture9 *p) : refs(1), dev(d), c9(p) {
        if (c9) c9->AddRef();
    }
    ~XpD3D8CubeTexture() { if (c9) c9->Release(); }

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetDevice)(IDirect3DDevice8 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID g, const void *p, DWORD sz, DWORD fl) { return c9->SetPrivateData(g, p, sz, fl); }
    STDMETHOD(GetPrivateData)(REFGUID g, void *p, DWORD *psz) { return c9->GetPrivateData(g, p, psz); }
    STDMETHOD(FreePrivateData)(REFGUID g) { return c9->FreePrivateData(g); }
    STDMETHOD_(DWORD, SetPriority)(DWORD p) { return c9->SetPriority(p); }
    STDMETHOD_(DWORD, GetPriority)() { return c9->GetPriority(); }
    STDMETHOD_(void, PreLoad)() { c9->PreLoad(); }
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_CUBETEXTURE; }
    STDMETHOD_(DWORD, SetLOD)(DWORD l) { return c9->SetLOD(l); }
    STDMETHOD_(DWORD, GetLOD)() { return c9->GetLOD(); }
    STDMETHOD_(DWORD, GetLevelCount)() { return c9->GetLevelCount(); }
    STDMETHOD(GetLevelDesc)(UINT lvl, void *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        D3DSURFACE_DESC d9;
        HRESULT hr = c9->GetLevelDesc(lvl, &d9);
        if (SUCCEEDED(hr)) convert_sdesc9_to_8(d9, (D3DSURFACE_DESC8 *)pDesc);
        return hr;
    }
    STDMETHOD(GetCubeMapSurface)(D3DCUBEMAP_FACES f, UINT lvl, IDirect3DSurface8 **ppS) {
        if (!ppS) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *s9 = NULL;
        HRESULT hr = c9->GetCubeMapSurface(f, lvl, &s9);
        if (SUCCEEDED(hr) && s9) { *ppS = new XpD3D8Surface(dev, s9); s9->Release(); }
        return hr;
    }
    STDMETHOD(LockRect)(D3DCUBEMAP_FACES f, UINT lvl, D3DLOCKED_RECT *pLR, const RECT *pR, DWORD fl) { return c9->LockRect(f, lvl, pLR, pR, fl); }
    STDMETHOD(UnlockRect)(D3DCUBEMAP_FACES f, UINT lvl) { return c9->UnlockRect(f, lvl); }
    STDMETHOD(AddDirtyRect)(D3DCUBEMAP_FACES f, const RECT *pR) { return c9->AddDirtyRect(f, pR); }
};

class XpD3D8VolumeTexture : public IDirect3DVolumeTexture8 {
public:
    LONG refs;
    XpD3D8Device *dev;
    IDirect3DVolumeTexture9 *v9;

    XpD3D8VolumeTexture(XpD3D8Device *d, IDirect3DVolumeTexture9 *p) : refs(1), dev(d), v9(p) {
        if (v9) v9->AddRef();
    }
    ~XpD3D8VolumeTexture() { if (v9) v9->Release(); }

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetDevice)(IDirect3DDevice8 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID g, const void *p, DWORD sz, DWORD fl) { return v9->SetPrivateData(g, p, sz, fl); }
    STDMETHOD(GetPrivateData)(REFGUID g, void *p, DWORD *psz) { return v9->GetPrivateData(g, p, psz); }
    STDMETHOD(FreePrivateData)(REFGUID g) { return v9->FreePrivateData(g); }
    STDMETHOD_(DWORD, SetPriority)(DWORD p) { return v9->SetPriority(p); }
    STDMETHOD_(DWORD, GetPriority)() { return v9->GetPriority(); }
    STDMETHOD_(void, PreLoad)() { v9->PreLoad(); }
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_VOLUMETEXTURE; }
    STDMETHOD_(DWORD, SetLOD)(DWORD l) { return v9->SetLOD(l); }
    STDMETHOD_(DWORD, GetLOD)() { return v9->GetLOD(); }
    STDMETHOD_(DWORD, GetLevelCount)() { return v9->GetLevelCount(); }
    STDMETHOD(GetLevelDesc)(UINT lvl, D3DVOLUME_DESC8 *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        D3DVOLUME_DESC d9;
        HRESULT hr = v9->GetLevelDesc(lvl, &d9);
        if (SUCCEEDED(hr)) {
            pDesc->Format = d9.Format; pDesc->Type = d9.Type; pDesc->Usage = d9.Usage;
            pDesc->Pool = d9.Pool; pDesc->Size = d9.Width * d9.Height * d9.Depth * 4u;
            pDesc->Width = d9.Width; pDesc->Height = d9.Height; pDesc->Depth = d9.Depth;
        }
        return hr;
    }
    STDMETHOD(GetVolumeLevel)(UINT lvl, IDirect3DVolume8 **ppV) {
        if (!ppV) return D3DERR_INVALIDCALL;
        IDirect3DVolume9 *vl = NULL;
        HRESULT hr = v9->GetVolumeLevel(lvl, &vl);
        if (SUCCEEDED(hr) && vl) { *ppV = new XpD3D8Volume(dev, vl); vl->Release(); }
        return hr;
    }
    STDMETHOD(LockBox)(UINT lvl, D3DLOCKED_BOX8 *pLB, const D3DBOX8 *pB, DWORD fl) {
        return v9->LockBox(lvl, (D3DLOCKED_BOX *)pLB, (const D3DBOX *)pB, fl);
    }
    STDMETHOD(UnlockBox)(UINT lvl) { return v9->UnlockBox(lvl); }
    STDMETHOD(AddDirtyBox)(const D3DBOX8 *pB) { return v9->AddDirtyBox((const D3DBOX *)pB); }
};

class XpD3D8VB : public IDirect3DVertexBuffer8 {
public:
    LONG refs;
    XpD3D8Device *dev;
    IDirect3DVertexBuffer9 *vb9;

    XpD3D8VB(XpD3D8Device *d, IDirect3DVertexBuffer9 *p) : refs(1), dev(d), vb9(p) {
        if (vb9) vb9->AddRef();
    }
    ~XpD3D8VB() { if (vb9) vb9->Release(); }

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetDevice)(IDirect3DDevice8 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID g, const void *p, DWORD sz, DWORD fl) { return vb9->SetPrivateData(g, p, sz, fl); }
    STDMETHOD(GetPrivateData)(REFGUID g, void *p, DWORD *psz) { return vb9->GetPrivateData(g, p, psz); }
    STDMETHOD(FreePrivateData)(REFGUID g) { return vb9->FreePrivateData(g); }
    STDMETHOD_(DWORD, SetPriority)(DWORD p) { return vb9->SetPriority(p); }
    STDMETHOD_(DWORD, GetPriority)() { return vb9->GetPriority(); }
    STDMETHOD_(void, PreLoad)() { vb9->PreLoad(); }
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_VERTEXBUFFER; }
    STDMETHOD(Lock)(UINT off, UINT sz, BYTE **ppb, DWORD fl) { return vb9->Lock(off, sz, (void **)ppb, fl); }
    STDMETHOD(Unlock)() { return vb9->Unlock(); }
    STDMETHOD(GetDesc)(D3DVERTEXBUFFER_DESC8 *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        D3DVERTEXBUFFER_DESC d9;
        HRESULT hr = vb9->GetDesc(&d9);
        if (SUCCEEDED(hr)) {
            pDesc->Format = d9.Format; pDesc->Type = d9.Type; pDesc->Usage = d9.Usage;
            pDesc->Pool = d9.Pool; pDesc->Size = d9.Size; pDesc->FVF = d9.FVF;
        }
        return hr;
    }
};

class XpD3D8IB : public IDirect3DIndexBuffer8 {
public:
    LONG refs;
    XpD3D8Device *dev;
    IDirect3DIndexBuffer9 *ib9;

    XpD3D8IB(XpD3D8Device *d, IDirect3DIndexBuffer9 *p) : refs(1), dev(d), ib9(p) {
        if (ib9) ib9->AddRef();
    }
    ~XpD3D8IB() { if (ib9) ib9->Release(); }

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(GetDevice)(IDirect3DDevice8 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID g, const void *p, DWORD sz, DWORD fl) { return ib9->SetPrivateData(g, p, sz, fl); }
    STDMETHOD(GetPrivateData)(REFGUID g, void *p, DWORD *psz) { return ib9->GetPrivateData(g, p, psz); }
    STDMETHOD(FreePrivateData)(REFGUID g) { return ib9->FreePrivateData(g); }
    STDMETHOD_(DWORD, SetPriority)(DWORD p) { return ib9->SetPriority(p); }
    STDMETHOD_(DWORD, GetPriority)() { return ib9->GetPriority(); }
    STDMETHOD_(void, PreLoad)() { ib9->PreLoad(); }
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_INDEXBUFFER; }
    STDMETHOD(Lock)(UINT off, UINT sz, BYTE **ppb, DWORD fl) { return ib9->Lock(off, sz, (void **)ppb, fl); }
    STDMETHOD(Unlock)() { return ib9->Unlock(); }
    STDMETHOD(GetDesc)(D3DINDEXBUFFER_DESC8 *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        D3DINDEXBUFFER_DESC d9;
        HRESULT hr = ib9->GetDesc(&d9);
        if (SUCCEEDED(hr)) {
            pDesc->Format = d9.Format; pDesc->Type = d9.Type; pDesc->Usage = d9.Usage;
            pDesc->Pool = d9.Pool; pDesc->Size = d9.Size;
        }
        return hr;
    }
};

class XpD3D8SwapChain : public IDirect3DSwapChain8 {
public:
    LONG refs;
    XpD3D8Device *dev;
    IDirect3DSwapChain9 *sc9;

    XpD3D8SwapChain(XpD3D8Device *d, IDirect3DSwapChain9 *p) : refs(1), dev(d), sc9(p) {
        if (sc9) sc9->AddRef();
    }
    ~XpD3D8SwapChain() { if (sc9) sc9->Release(); }

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(Present)(const RECT *s, const RECT *d, HWND h, const RGNDATA *r) { return sc9->Present(s, d, h, r, 0); }
    STDMETHOD(GetBackBuffer)(UINT i, D3DBACKBUFFER_TYPE t, IDirect3DSurface8 **ppBB) {
        if (!ppBB) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *bb9 = NULL;
        HRESULT hr = sc9->GetBackBuffer(i, t, &bb9);
        if (SUCCEEDED(hr) && bb9) { *ppBB = new XpD3D8Surface(dev, bb9); bb9->Release(); }
        return hr;
    }
};

class XpD3D8Device : public IDirect3DDevice8 {
public:
    LONG refs;
    XpD3D8 *parent;
    IDirect3DDevice9 *dev9;
    DWORD curVSHandle, curPSHandle;
    INT curBaseVertexIndex;
    UINT streamStrides[16];
    XpD3D8VB *curVBs[16];
    XpD3D8IB *curIB;
    IDirect3DBaseTexture8 *curTex[8];
    DWORD zbias;
    Xp8VsEntry vsTab[XP8_MAX_VS_HANDLES];
    Xp8PsEntry psTab[XP8_MAX_PS_HANDLES];
    Xp8SbEntry sbTab[XP8_MAX_SB_HANDLES];
    bool recordingSb;
    Xp8SbOp recOps[128];
    UINT nRecOps;

    void RecordOp(Xp8SbOp::Kind k, DWORD a0, DWORD a1, DWORD a2, const D3DMATRIX *m = NULL, IDirect3DBaseTexture8 *t = NULL) {
        if (!recordingSb || nRecOps >= 128) return;
        Xp8SbOp &op = recOps[nRecOps++];
        op.kind = k; op.arg0 = a0; op.arg1 = a1; op.arg2 = a2;
        if (m) op.mat = *m;
        op.tex = t;
        if (t) t->AddRef();
    }

    XpD3D8Device(XpD3D8 *p, IDirect3DDevice9 *d);
    ~XpD3D8Device();

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }

    STDMETHOD(TestCooperativeLevel)() { return dev9->TestCooperativeLevel(); }
    STDMETHOD_(UINT, GetAvailableTextureMem)() { return dev9->GetAvailableTextureMem(); }
    STDMETHOD(ResourceManagerDiscardBytes)(DWORD) { return D3D_OK; }
    STDMETHOD(GetDirect3D)(IDirect3D8 **ppD3D);
    STDMETHOD(GetDeviceCaps)(D3DCAPS8 *pCaps) {
        if (!pCaps) return D3DERR_INVALIDCALL;
        D3DCAPS9 c9;
        HRESULT hr = dev9->GetDeviceCaps(&c9);
        if (SUCCEEDED(hr)) convert_caps9_to_8(c9, pCaps);
        return hr;
    }
    STDMETHOD(GetDisplayMode)(D3DDISPLAYMODE *pM) { return dev9->GetDisplayMode(0, pM); }
    STDMETHOD(GetCreationParameters)(void *pP) {
        if (!pP) return D3DERR_INVALIDCALL;
        D3DDEVICE_CREATION_PARAMETERS cp9;
        HRESULT hr = dev9->GetCreationParameters(&cp9);
        if (SUCCEEDED(hr)) {
            D3DDEVICE_CREATION_PARAMETERS8 *o = (D3DDEVICE_CREATION_PARAMETERS8 *)pP;
            o->AdapterOrdinal = cp9.AdapterOrdinal; o->DeviceType = cp9.DeviceType;
            o->hFocusWindow = cp9.hFocusWindow; o->BehaviorFlags = cp9.BehaviorFlags;
        }
        return hr;
    }
    STDMETHOD(SetCursorProperties)(UINT x, UINT y, IDirect3DSurface8 *pS) {
        return dev9->SetCursorProperties(x, y, pS ? ((XpD3D8Surface *)pS)->s9 : NULL);
    }
    STDMETHOD_(void, SetCursorPosition)(UINT x, UINT y, DWORD fl) { dev9->SetCursorPosition((int)x, (int)y, fl); }
    STDMETHOD_(BOOL, ShowCursor)(BOOL b) { return dev9->ShowCursor(b); }
    STDMETHOD(CreateAdditionalSwapChain)(D3DPRESENT_PARAMETERS8 *pp8, IDirect3DSwapChain8 **ppSC) {
        if (!pp8 || !ppSC) return D3DERR_INVALIDCALL;
        D3DPRESENT_PARAMETERS pp9; convert_pp8_to_9(pp8, &pp9);
        IDirect3DSwapChain9 *sc9 = NULL;
        HRESULT hr = dev9->CreateAdditionalSwapChain(&pp9, &sc9);
        if (SUCCEEDED(hr) && sc9) { *ppSC = new XpD3D8SwapChain(this, sc9); sc9->Release(); }
        return hr;
    }
    STDMETHOD(Reset)(D3DPRESENT_PARAMETERS8 *pp8) {
        if (!pp8) return D3DERR_INVALIDCALL;
        D3DPRESENT_PARAMETERS pp9; convert_pp8_to_9(pp8, &pp9);
        return dev9->Reset(&pp9);
    }
    STDMETHOD(Present)(const RECT *s, const RECT *d, HWND h, const RGNDATA *r) { return dev9->Present(s, d, h, r); }
    STDMETHOD(GetBackBuffer)(UINT i, D3DBACKBUFFER_TYPE t, IDirect3DSurface8 **ppBB) {
        if (!ppBB) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *bb9 = NULL;
        HRESULT hr = dev9->GetBackBuffer(0, i, t, &bb9);
        if (SUCCEEDED(hr) && bb9) { *ppBB = new XpD3D8Surface(this, bb9); bb9->Release(); }
        return hr;
    }
    STDMETHOD(GetRasterStatus)(void *pRS) { return dev9->GetRasterStatus(0, (D3DRASTER_STATUS *)pRS); }
    STDMETHOD_(void, SetGammaRamp)(DWORD fl, const void *pR) { dev9->SetGammaRamp(0, fl, (const D3DGAMMARAMP *)pR); }
    STDMETHOD_(void, GetGammaRamp)(void *pR) { dev9->GetGammaRamp(0, (D3DGAMMARAMP *)pR); }

    STDMETHOD(CreateTexture)(UINT w, UINT h, UINT lvls, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DTexture8 **ppT) {
        if (!ppT) return D3DERR_INVALIDCALL;
        IDirect3DTexture9 *t9 = NULL;
        HRESULT hr = dev9->CreateTexture(w, h, lvls, u, f, p, &t9, NULL);
        if (SUCCEEDED(hr) && t9) { *ppT = new XpD3D8Texture(this, t9); t9->Release(); }
        return hr;
    }
    STDMETHOD(CreateVolumeTexture)(UINT w, UINT h, UINT d, UINT lvls, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DVolumeTexture8 **ppV) {
        if (!ppV) return D3DERR_INVALIDCALL;
        IDirect3DVolumeTexture9 *v9 = NULL;
        HRESULT hr = dev9->CreateVolumeTexture(w, h, d, lvls, u, f, p, &v9, NULL);
        if (SUCCEEDED(hr) && v9) { *ppV = new XpD3D8VolumeTexture(this, v9); v9->Release(); }
        return hr;
    }
    STDMETHOD(CreateCubeTexture)(UINT e, UINT lvls, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DCubeTexture8 **ppC) {
        if (!ppC) return D3DERR_INVALIDCALL;
        IDirect3DCubeTexture9 *c9 = NULL;
        HRESULT hr = dev9->CreateCubeTexture(e, lvls, u, f, p, &c9, NULL);
        if (SUCCEEDED(hr) && c9) { *ppC = new XpD3D8CubeTexture(this, c9); c9->Release(); }
        return hr;
    }
    STDMETHOD(CreateVertexBuffer)(UINT len, DWORD u, DWORD fvf, D3DPOOL p, IDirect3DVertexBuffer8 **ppVB) {
        if (!ppVB) return D3DERR_INVALIDCALL;
        IDirect3DVertexBuffer9 *vb9 = NULL;
        HRESULT hr = dev9->CreateVertexBuffer(len, u, fvf, p, &vb9, NULL);
        if (SUCCEEDED(hr) && vb9) { *ppVB = new XpD3D8VB(this, vb9); vb9->Release(); }
        return hr;
    }
    STDMETHOD(CreateIndexBuffer)(UINT len, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DIndexBuffer8 **ppIB) {
        if (!ppIB) return D3DERR_INVALIDCALL;
        IDirect3DIndexBuffer9 *ib9 = NULL;
        HRESULT hr = dev9->CreateIndexBuffer(len, u, f, p, &ib9, NULL);
        if (SUCCEEDED(hr) && ib9) { *ppIB = new XpD3D8IB(this, ib9); ib9->Release(); }
        return hr;
    }
    STDMETHOD(CreateRenderTarget)(UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE, BOOL lockable, IDirect3DSurface8 **ppS) {
        if (!ppS) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *s9 = NULL;
        HRESULT hr = dev9->CreateRenderTarget(w, h, f, D3DMULTISAMPLE_NONE, 0, lockable, &s9, NULL);
        if (SUCCEEDED(hr) && s9) { *ppS = new XpD3D8Surface(this, s9); s9->Release(); }
        return hr;
    }
    STDMETHOD(CreateDepthStencilSurface)(UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE, IDirect3DSurface8 **ppS) {
        if (!ppS) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *s9 = NULL;
        HRESULT hr = dev9->CreateDepthStencilSurface(w, h, f, D3DMULTISAMPLE_NONE, 0, TRUE, &s9, NULL);
        if (SUCCEEDED(hr) && s9) { *ppS = new XpD3D8Surface(this, s9); s9->Release(); }
        return hr;
    }
    STDMETHOD(CreateImageSurface)(UINT w, UINT h, D3DFORMAT f, IDirect3DSurface8 **ppS) {
        if (!ppS) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *s9 = NULL;
        HRESULT hr = dev9->CreateOffscreenPlainSurface(w, h, f, D3DPOOL_SYSTEMMEM, &s9, NULL);
        if (SUCCEEDED(hr) && s9) { *ppS = new XpD3D8Surface(this, s9); s9->Release(); }
        return hr;
    }
    STDMETHOD(CopyRects)(IDirect3DSurface8 *pSrc, const RECT *pSrcRects, UINT cRects, IDirect3DSurface8 *pDst, const POINT *pDstPts) {
        if (!pSrc || !pDst) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *s9 = ((XpD3D8Surface *)pSrc)->s9;
        IDirect3DSurface9 *d9 = ((XpD3D8Surface *)pDst)->s9;
        D3DSURFACE_DESC sd, dd;
        if (FAILED(s9->GetDesc(&sd)) || FAILED(d9->GetDesc(&dd))) return D3DERR_INVALIDCALL;
        UINT n = cRects ? cRects : 1u;
        for (UINT i = 0; i < n; ++i) {
            RECT sr;
            if (pSrcRects && cRects) sr = pSrcRects[i];
            else { sr.left = 0; sr.top = 0; sr.right = (LONG)sd.Width; sr.bottom = (LONG)sd.Height; }
            POINT dp;
            if (pDstPts && cRects) dp = pDstPts[i];
            else { dp.x = sr.left; dp.y = sr.top; }
            RECT dr = { dp.x, dp.y, dp.x + (sr.right - sr.left), dp.y + (sr.bottom - sr.top) };
            HRESULT hr = D3D_OK;
            if (sd.Pool == D3DPOOL_SYSTEMMEM && dd.Pool == D3DPOOL_DEFAULT) {
                hr = dev9->UpdateSurface(s9, &sr, d9, &dp);
            } else if (sd.Pool == D3DPOOL_DEFAULT && dd.Pool == D3DPOOL_SYSTEMMEM) {
                hr = E_FAIL;
                if (sr.left == 0 && sr.top == 0 && (UINT)sr.right == sd.Width && (UINT)sr.bottom == sd.Height &&
                    dp.x == 0 && dp.y == 0 && sd.Width == dd.Width && sd.Height == dd.Height) {
                    hr = dev9->GetRenderTargetData(s9, d9);
                }
                if (FAILED(hr)) {
                    /* Fallback for backbuffer/lockable RT when GetRenderTargetData returns E_NOTIMPL */
                    D3DLOCKED_RECT lrS, lrD;
                    if (SUCCEEDED(s9->LockRect(&lrS, NULL, D3DLOCK_READONLY))) {
                        if (SUCCEEDED(d9->LockRect(&lrD, &dr, 0))) {
                            UINT rw = (UINT)(sr.right - sr.left);
                            UINT rh = (UINT)(sr.bottom - sr.top);
                            UINT bpp = (dd.Format == D3DFMT_R5G6B5 || dd.Format == D3DFMT_X1R5G5B5 || dd.Format == D3DFMT_A1R5G5B5) ? 2u : 4u;
                            for (UINT y = 0; y < rh; ++y) {
                                const BYTE *srcRow = (const BYTE *)lrS.pBits + (size_t)(sr.top + y) * lrS.Pitch + (size_t)sr.left * bpp;
                                BYTE *dstRow = (BYTE *)lrD.pBits + (size_t)y * lrD.Pitch;
                                memcpy(dstRow, srcRow, rw * bpp);
                            }
                            d9->UnlockRect();
                            hr = D3D_OK;
                        }
                        s9->UnlockRect();
                    }
                }
            } else if (sd.Pool == D3DPOOL_SYSTEMMEM && dd.Pool == D3DPOOL_SYSTEMMEM) {
                D3DLOCKED_RECT lrS, lrD;
                if (SUCCEEDED(s9->LockRect(&lrS, &sr, D3DLOCK_READONLY))) {
                    if (SUCCEEDED(d9->LockRect(&lrD, &dr, 0))) {
                        UINT rw = (UINT)(sr.right - sr.left);
                        UINT rh = (UINT)(sr.bottom - sr.top);
                        UINT bpp = (dd.Format == D3DFMT_R5G6B5 || dd.Format == D3DFMT_X1R5G5B5 || dd.Format == D3DFMT_A1R5G5B5) ? 2u : 4u;
                        for (UINT y = 0; y < rh; ++y)
                            memcpy((BYTE *)lrD.pBits + y * lrD.Pitch, (const BYTE *)lrS.pBits + y * lrS.Pitch, rw * bpp);
                        d9->UnlockRect();
                    }
                    s9->UnlockRect();
                }
            } else {
                hr = dev9->StretchRect(s9, &sr, d9, &dr, D3DTEXF_NONE);
            }
            if (FAILED(hr)) return hr;
        }
        return D3D_OK;
    }
    STDMETHOD(UpdateTexture)(IDirect3DBaseTexture8 *pS, IDirect3DBaseTexture8 *pD) {
        if (!pS || !pD) return D3DERR_INVALIDCALL;
        IDirect3DBaseTexture9 *s9 = NULL, *d9 = NULL;
        D3DRESOURCETYPE t = pS->GetType();
        if (t == D3DRTYPE_TEXTURE) { s9 = ((XpD3D8Texture *)pS)->t9; d9 = ((XpD3D8Texture *)pD)->t9; }
        else if (t == D3DRTYPE_CUBETEXTURE) { s9 = ((XpD3D8CubeTexture *)pS)->c9; d9 = ((XpD3D8CubeTexture *)pD)->c9; }
        else if (t == D3DRTYPE_VOLUMETEXTURE) { s9 = ((XpD3D8VolumeTexture *)pS)->v9; d9 = ((XpD3D8VolumeTexture *)pD)->v9; }
        return (s9 && d9) ? dev9->UpdateTexture(s9, d9) : D3DERR_INVALIDCALL;
    }
    STDMETHOD(GetFrontBuffer)(IDirect3DSurface8 *pD) {
        return pD ? dev9->GetFrontBufferData(0, ((XpD3D8Surface *)pD)->s9) : D3DERR_INVALIDCALL;
    }
    STDMETHOD(SetRenderTarget)(IDirect3DSurface8 *pRT, IDirect3DSurface8 *pDS) {
        HRESULT hr = D3D_OK;
        if (pRT) hr = dev9->SetRenderTarget(0, ((XpD3D8Surface *)pRT)->s9);
        if (SUCCEEDED(hr)) hr = dev9->SetDepthStencilSurface(pDS ? ((XpD3D8Surface *)pDS)->s9 : NULL);
        return hr;
    }
    STDMETHOD(GetRenderTarget)(IDirect3DSurface8 **ppRT) {
        if (!ppRT) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *s9 = NULL;
        HRESULT hr = dev9->GetRenderTarget(0, &s9);
        if (SUCCEEDED(hr) && s9) { *ppRT = new XpD3D8Surface(this, s9); s9->Release(); }
        return hr;
    }
    STDMETHOD(GetDepthStencilSurface)(IDirect3DSurface8 **ppDS) {
        if (!ppDS) return D3DERR_INVALIDCALL;
        IDirect3DSurface9 *s9 = NULL;
        HRESULT hr = dev9->GetDepthStencilSurface(&s9);
        if (SUCCEEDED(hr) && s9) { *ppDS = new XpD3D8Surface(this, s9); s9->Release(); }
        return hr;
    }
    STDMETHOD(BeginScene)() { return dev9->BeginScene(); }
    STDMETHOD(EndScene)() { return dev9->EndScene(); }
    STDMETHOD(Clear)(DWORD c, const D3DRECT *r, DWORD fl, D3DCOLOR col, float z, DWORD st) {
        return dev9->Clear(c, r, fl, col, z, st);
    }
    STDMETHOD(SetTransform)(D3DTRANSFORMSTATETYPE st, const D3DMATRIX *m) {
        if (recordingSb && m) { RecordOp(Xp8SbOp::OP_TRANSFORM, (DWORD)st, 0, 0, m); return D3D_OK; }
        return dev9->SetTransform(st, m);
    }
    STDMETHOD(GetTransform)(D3DTRANSFORMSTATETYPE st, D3DMATRIX *m) { return dev9->GetTransform(st, m); }
    STDMETHOD(MultiplyTransform)(D3DTRANSFORMSTATETYPE st, const D3DMATRIX *m) { return dev9->MultiplyTransform(st, m); }
    STDMETHOD(SetViewport)(const D3DVIEWPORT8 *vp) { return dev9->SetViewport((const D3DVIEWPORT9 *)vp); }
    STDMETHOD(GetViewport)(D3DVIEWPORT8 *vp) { return dev9->GetViewport((D3DVIEWPORT9 *)vp); }
    STDMETHOD(SetMaterial)(const void *m) { return dev9->SetMaterial((const D3DMATERIAL9 *)m); }
    STDMETHOD(GetMaterial)(void *m) { return dev9->GetMaterial((D3DMATERIAL9 *)m); }
    STDMETHOD(SetLight)(DWORD i, const void *l) { return dev9->SetLight(i, (const D3DLIGHT9 *)l); }
    STDMETHOD(GetLight)(DWORD i, void *l) { return dev9->GetLight(i, (D3DLIGHT9 *)l); }
    STDMETHOD(LightEnable)(DWORD i, BOOL e) { return dev9->LightEnable(i, e); }
    STDMETHOD(GetLightEnable)(DWORD i, BOOL *e) { return dev9->GetLightEnable(i, e); }
    STDMETHOD(SetClipPlane)(DWORD i, const float *p) { return dev9->SetClipPlane(i, p); }
    STDMETHOD(GetClipPlane)(DWORD i, float *p) { return dev9->GetClipPlane(i, p); }
    STDMETHOD(SetRenderState)(D3DRENDERSTATETYPE s, DWORD v) {
        if (recordingSb) { RecordOp(Xp8SbOp::OP_RS, (DWORD)s, v, 0); return D3D_OK; }
        UINT u = (UINT)s;
        if (u == D3DRS8_LINEPATTERN || u == D3DRS8_ZVISIBLE ||
            u == D3DRS8_EDGEANTIALIAS || u == D3DRS8_PATCHSEGMENTS) return D3D_OK;
        if (u == D3DRS8_SOFTWAREVERTEXPROCESSING) return dev9->SetSoftwareVertexProcessing(v != 0);
        if (u == D3DRS8_ZBIAS) {
            zbias = v;
            float fb = -(float)(LONG)v * (1.0f / 65536.0f);
            DWORD fv = 0; memcpy(&fv, &fb, 4);
            return dev9->SetRenderState(D3DRS_DEPTHBIAS, fv);
        }
        return dev9->SetRenderState(s, v);
    }
    STDMETHOD(GetRenderState)(D3DRENDERSTATETYPE s, DWORD *pv) {
        if (!pv) return D3DERR_INVALIDCALL;
        UINT u = (UINT)s;
        if (u == D3DRS8_ZBIAS) { *pv = zbias; return D3D_OK; }
        if (u == D3DRS8_SOFTWAREVERTEXPROCESSING) { *pv = dev9->GetSoftwareVertexProcessing(); return D3D_OK; }
        if (u == D3DRS8_LINEPATTERN || u == D3DRS8_ZVISIBLE ||
            u == D3DRS8_EDGEANTIALIAS || u == D3DRS8_PATCHSEGMENTS) { *pv = 0; return D3D_OK; }
        return dev9->GetRenderState(s, pv);
    }
    STDMETHOD(BeginStateBlock)() {
        for (UINT i = 0; i < nRecOps; ++i) if (recOps[i].tex) recOps[i].tex->Release();
        nRecOps = 0;
        recordingSb = true;
        return D3D_OK;
    }
    STDMETHOD(EndStateBlock)(DWORD *pTok) {
        if (!pTok || !recordingSb) return D3DERR_INVALIDCALL;
        recordingSb = false;
        for (UINT i = 0; i < XP8_MAX_SB_HANDLES; ++i) {
            if (!sbTab[i].used) {
                sbTab[i].used = true;
                sbTab[i].sb = NULL;
                sbTab[i].isCustom = true;
                sbTab[i].nOps = nRecOps;
                if (nRecOps) memcpy(sbTab[i].ops, recOps, nRecOps * sizeof(Xp8SbOp));
                memset(recOps, 0, sizeof(recOps));
                nRecOps = 0;
                *pTok = i + 1u;
                return D3D_OK;
            }
        }
        for (UINT i = 0; i < nRecOps; ++i) if (recOps[i].tex) recOps[i].tex->Release();
        nRecOps = 0;
        return E_OUTOFMEMORY;
    }
    STDMETHOD(ApplyStateBlock)(DWORD tok) {
        if (tok == 0 || tok > XP8_MAX_SB_HANDLES || !sbTab[tok - 1].used) return D3DERR_INVALIDCALL;
        Xp8SbEntry &e = sbTab[tok - 1];
        if (!e.isCustom) return e.sb ? e.sb->Apply() : D3DERR_INVALIDCALL;
        bool wasRec = recordingSb;
        recordingSb = false;
        for (UINT i = 0; i < e.nOps; ++i) {
            Xp8SbOp &op = e.ops[i];
            switch (op.kind) {
            case Xp8SbOp::OP_RS:   SetRenderState((D3DRENDERSTATETYPE)op.arg0, op.arg1); break;
            case Xp8SbOp::OP_TSS:  SetTextureStageState(op.arg0, (D3DTEXTURESTAGESTATETYPE)op.arg1, op.arg2); break;
            case Xp8SbOp::OP_SAMP: dev9->SetSamplerState(op.arg0, (D3DSAMPLERSTATETYPE)op.arg1, op.arg2); break;
            case Xp8SbOp::OP_VS:   SetVertexShader(op.arg0); break;
            case Xp8SbOp::OP_PS:   SetPixelShader(op.arg0); break;
            case Xp8SbOp::OP_TEX:  SetTexture(op.arg0, op.tex); break;
            case Xp8SbOp::OP_TRANSFORM: SetTransform((D3DTRANSFORMSTATETYPE)op.arg0, &op.mat); break;
            }
        }
        recordingSb = wasRec;
        return D3D_OK;
    }
    STDMETHOD(CaptureStateBlock)(DWORD tok) {
        if (tok == 0 || tok > XP8_MAX_SB_HANDLES || !sbTab[tok - 1].used) return D3DERR_INVALIDCALL;
        Xp8SbEntry &e = sbTab[tok - 1];
        if (!e.isCustom) return e.sb ? e.sb->Capture() : D3DERR_INVALIDCALL;
        for (UINT i = 0; i < e.nOps; ++i) {
            Xp8SbOp &op = e.ops[i];
            switch (op.kind) {
            case Xp8SbOp::OP_RS:   GetRenderState((D3DRENDERSTATETYPE)op.arg0, &op.arg1); break;
            case Xp8SbOp::OP_TSS:  GetTextureStageState(op.arg0, (D3DTEXTURESTAGESTATETYPE)op.arg1, &op.arg2); break;
            case Xp8SbOp::OP_SAMP: dev9->GetSamplerState(op.arg0, (D3DSAMPLERSTATETYPE)op.arg1, &op.arg2); break;
            case Xp8SbOp::OP_VS:   op.arg0 = curVSHandle; break;
            case Xp8SbOp::OP_PS:   op.arg0 = curPSHandle; break;
            case Xp8SbOp::OP_TRANSFORM: GetTransform((D3DTRANSFORMSTATETYPE)op.arg0, &op.mat); break;
            default: break;
            }
        }
        return D3D_OK;
    }
    STDMETHOD(DeleteStateBlock)(DWORD tok) {
        if (tok == 0 || tok > XP8_MAX_SB_HANDLES || !sbTab[tok - 1].used) return D3DERR_INVALIDCALL;
        Xp8SbEntry &e = sbTab[tok - 1];
        if (e.sb) e.sb->Release();
        if (e.isCustom) {
            for (UINT i = 0; i < e.nOps; ++i) if (e.ops[i].tex) e.ops[i].tex->Release();
        }
        memset(&e, 0, sizeof(e));
        return D3D_OK;
    }
    STDMETHOD(CreateStateBlock)(D3DSTATEBLOCKTYPE t, DWORD *pTok) {
        if (!pTok) return D3DERR_INVALIDCALL;
        IDirect3DStateBlock9 *sb = NULL;
        HRESULT hr = dev9->CreateStateBlock(t, &sb);
        if (FAILED(hr) || !sb) return hr;
        for (UINT i = 0; i < XP8_MAX_SB_HANDLES; ++i) {
            if (!sbTab[i].used) {
                sbTab[i].used = true; sbTab[i].sb = sb;
                *pTok = i + 1u;
                return D3D_OK;
            }
        }
        sb->Release();
        return E_OUTOFMEMORY;
    }
    STDMETHOD(SetClipStatus)(const void *p) { return dev9->SetClipStatus((const D3DCLIPSTATUS9 *)p); }
    STDMETHOD(GetClipStatus)(void *p) { return dev9->GetClipStatus((D3DCLIPSTATUS9 *)p); }
    STDMETHOD(GetTexture)(DWORD st, IDirect3DBaseTexture8 **ppT) {
        if (!ppT || st >= 8) return D3DERR_INVALIDCALL;
        *ppT = curTex[st];
        if (*ppT) (*ppT)->AddRef();
        return D3D_OK;
    }
    STDMETHOD(SetTexture)(DWORD st, IDirect3DBaseTexture8 *pT) {
        if (st >= 8) return D3DERR_INVALIDCALL;
        if (recordingSb) { RecordOp(Xp8SbOp::OP_TEX, st, 0, 0, NULL, pT); return D3D_OK; }
        IDirect3DBaseTexture9 *t9 = NULL;
        if (pT) {
            D3DRESOURCETYPE tp = pT->GetType();
            if (tp == D3DRTYPE_TEXTURE) t9 = ((XpD3D8Texture *)pT)->t9;
            else if (tp == D3DRTYPE_CUBETEXTURE) t9 = ((XpD3D8CubeTexture *)pT)->c9;
            else if (tp == D3DRTYPE_VOLUMETEXTURE) t9 = ((XpD3D8VolumeTexture *)pT)->v9;
        }
        HRESULT hr = dev9->SetTexture(st, t9);
        if (SUCCEEDED(hr)) {
            if (pT) pT->AddRef();
            if (curTex[st]) curTex[st]->Release();
            curTex[st] = pT;
        }
        return hr;
    }
    STDMETHOD(GetTextureStageState)(DWORD st, D3DTEXTURESTAGESTATETYPE t, DWORD *pv) {
        D3DSAMPLERSTATETYPE ss;
        if (map_tss_to_samp8((DWORD)t, &ss)) return dev9->GetSamplerState(st, ss, pv);
        return dev9->GetTextureStageState(st, t, pv);
    }
    STDMETHOD(SetTextureStageState)(DWORD st, D3DTEXTURESTAGESTATETYPE t, DWORD v) {
        D3DSAMPLERSTATETYPE ss;
        if (map_tss_to_samp8((DWORD)t, &ss)) {
            if (recordingSb) { RecordOp(Xp8SbOp::OP_SAMP, st, (DWORD)ss, v); return D3D_OK; }
            return dev9->SetSamplerState(st, ss, v);
        }
        if (recordingSb) { RecordOp(Xp8SbOp::OP_TSS, st, (DWORD)t, v); return D3D_OK; }
        return dev9->SetTextureStageState(st, t, v);
    }
    STDMETHOD(ValidateDevice)(DWORD *pP) { return dev9->ValidateDevice(pP); }
    STDMETHOD(GetInfo)(DWORD, void *pS, DWORD sz) { if (pS && sz) memset(pS, 0, sz); return S_OK; }
    STDMETHOD(SetPaletteEntries)(UINT n, const PALETTEENTRY *p) { return dev9->SetPaletteEntries(n, p); }
    STDMETHOD(GetPaletteEntries)(UINT n, PALETTEENTRY *p) { return dev9->GetPaletteEntries(n, p); }
    STDMETHOD(SetCurrentTexturePalette)(UINT n) { return dev9->SetCurrentTexturePalette(n); }
    STDMETHOD(GetCurrentTexturePalette)(UINT *p) { return dev9->GetCurrentTexturePalette(p); }
    STDMETHOD(DrawPrimitive)(D3DPRIMITIVETYPE pt, UINT sv, UINT pc) { return dev9->DrawPrimitive(pt, sv, pc); }
    STDMETHOD(DrawIndexedPrimitive)(D3DPRIMITIVETYPE pt, UINT minI, UINT numV, UINT si, UINT pc) {
        return dev9->DrawIndexedPrimitive(pt, curBaseVertexIndex, minI, numV, si, pc);
    }
    STDMETHOD(DrawPrimitiveUP)(D3DPRIMITIVETYPE pt, UINT pc, const void *v, UINT stride) {
        return dev9->DrawPrimitiveUP(pt, pc, v, stride);
    }
    STDMETHOD(DrawIndexedPrimitiveUP)(D3DPRIMITIVETYPE pt, UINT minV, UINT numV, UINT pc,
                                      const void *idx, D3DFORMAT idxFmt, const void *v, UINT stride) {
        return dev9->DrawIndexedPrimitiveUP(pt, minV, numV, pc, idx, idxFmt, v, stride);
    }
    STDMETHOD(ProcessVertices)(UINT s, UINT d, UINT c, IDirect3DVertexBuffer8 *pVB, DWORD fl) {
        return pVB ? dev9->ProcessVertices(s, d, c, ((XpD3D8VB *)pVB)->vb9, NULL, fl) : D3DERR_INVALIDCALL;
    }
    STDMETHOD(CreateVertexShader)(const DWORD *pDecl, const DWORD *pFunc, DWORD *pHandle, DWORD) {
        if (!pDecl || !pHandle) return D3DERR_INVALIDCALL;
        D3DVERTEXELEMENT9 elems[32];
        UINT nElems = 0, curStream = 0, curOff = 0;
        BYTE declUsage[16] = { 0 }, declIdx[16] = { 0 };
        DWORD declMask = 0;
        UINT di = 0;
        while (di < 128) {
            DWORD tok = pDecl[di++];
            UINT type = (tok & D3DVSD_TOKENTYPE_MASK) >> D3DVSD_TOKENTYPE_SHIFT;
            if (type == D3DVSD_TOKEN_END) break;
            if (type == D3DVSD_TOKEN_STREAM) {
                curStream = tok & 0x0Fu;
                curOff = 0;
            } else if (type == D3DVSD_TOKEN_STREAMDATA) {
                if (tok & 0x10000000u) { /* SKIP */
                    UINT skipDwords = (tok >> 16) & 0x0Fu;
                    curOff += skipDwords * 4u;
                } else {
                    UINT reg = tok & 0x0Fu;
                    UINT dt  = (tok >> 16) & 0x0Fu;
                    BYTE usage = 0, uidx = 0;
                    map_vsd_reg_to_usage(reg, &usage, &uidx);
                    if (nElems < 31) {
                        elems[nElems].Stream = (WORD)curStream;
                        elems[nElems].Offset = (WORD)curOff;
                        elems[nElems].Type   = map_vsdt_to_decltype(dt);
                        elems[nElems].Method = D3DDECLMETHOD_DEFAULT;
                        elems[nElems].Usage  = usage;
                        elems[nElems].UsageIndex = uidx;
                        ++nElems;
                    }
                    if (reg < 16) { declMask |= (1u << reg); declUsage[reg] = usage; declIdx[reg] = uidx; }
                    curOff += vsdt_size(dt);
                }
            } else if (type == D3DVSD_TOKEN_CONSTMEM) {
                UINT count = ((tok >> 25) & 0x0Fu) + 1u;
                di += count * 4u;
            }
        }
        D3DVERTEXELEMENT9 endEl = D3DDECL_END();
        elems[nElems++] = endEl;

        IDirect3DVertexDeclaration9 *decl = NULL;
        HRESULT hr = dev9->CreateVertexDeclaration(elems, &decl);
        if (FAILED(hr) || !decl) return hr;

        IDirect3DVertexShader9 *vs = NULL;
        DWORD *funcCopy = NULL;
        UINT funcCount = 0;
        if (pFunc) {
            /* Measure D3D8 VS token stream */
            while (funcCount < 4096 && (pFunc[funcCount] & D3DSI_OPCODE_MASK) != D3DSIO_END) ++funcCount;
            ++funcCount;
            funcCopy = (DWORD *)HeapAlloc(GetProcessHeap(), 0, funcCount * sizeof(DWORD));
            if (funcCopy) memcpy(funcCopy, pFunc, funcCount * sizeof(DWORD));

            /* Prepend dcl_* tokens if the D3D8 VS bytecode lacks them (vs_1_0 / vs_1_1) */
            bool hasDcl = false;
            for (UINT k = 1; k < funcCount; ++k) {
                if ((pFunc[k] & D3DSI_OPCODE_MASK) == D3DSIO_DCL) { hasDcl = true; break; }
            }
            const DWORD *compilePtr = pFunc;
            DWORD *patched = NULL;
            if (!hasDcl && funcCount >= 2 && declMask) {
                UINT nDcl = 0;
                for (UINT r = 0; r < 16; ++r) if (declMask & (1u << r)) ++nDcl;
                patched = (DWORD *)HeapAlloc(GetProcessHeap(), 0, (funcCount + nDcl * 3u) * sizeof(DWORD));
                if (patched) {
                    UINT w = 0;
                    patched[w++] = pFunc[0];
                    for (UINT r = 0; r < 16; ++r) {
                        if (!(declMask & (1u << r))) continue;
                        patched[w++] = (DWORD)D3DSIO_DCL | (2u << D3DSI_INSTLENGTH_SHIFT);
                        patched[w++] = 0x80000000u | (declUsage[r] & D3DSP_DCL_USAGE_MASK) |
                                       (((DWORD)declIdx[r] << D3DSP_DCL_USAGEINDEX_SHIFT) & D3DSP_DCL_USAGEINDEX_MASK);
                        patched[w++] = 0x900F0000u | r; /* D3DSPR_INPUT vR */
                    }
                    for (UINT k = 1; k < funcCount; ++k) patched[w++] = pFunc[k];
                    compilePtr = patched;
                }
            }
            hr = dev9->CreateVertexShader(compilePtr, &vs);
            if (patched) HeapFree(GetProcessHeap(), 0, patched);
            if (FAILED(hr)) {
                trace8("CreateVertexShader FAIL hr=0x%08lx funcCount=%u\n", (unsigned long)hr, funcCount);
                if (funcCopy) HeapFree(GetProcessHeap(), 0, funcCopy);
                decl->Release();
                return hr;
            }
        }

        for (UINT i = 0; i < XP8_MAX_VS_HANDLES; ++i) {
            if (!vsTab[i].used) {
                vsTab[i].used = true;
                vsTab[i].decl = decl;
                vsTab[i].vs   = vs;
                vsTab[i].declCount = di;
                vsTab[i].declToks  = (DWORD *)HeapAlloc(GetProcessHeap(), 0, di * sizeof(DWORD));
                if (vsTab[i].declToks) memcpy(vsTab[i].declToks, pDecl, di * sizeof(DWORD));
                vsTab[i].funcToks  = funcCopy;
                vsTab[i].funcCount = funcCount;
                *pHandle = ((i + 1u) << 1) | 1u; /* odd handle -> never collides with any D3D8 FVF */
                return D3D_OK;
            }
        }
        if (funcCopy) HeapFree(GetProcessHeap(), 0, funcCopy);
        if (vs) vs->Release();
        decl->Release();
        return E_OUTOFMEMORY;
    }
    STDMETHOD(SetVertexShader)(DWORD h) {
        if (recordingSb) { RecordOp(Xp8SbOp::OP_VS, h, 0, 0); return D3D_OK; }
        curVSHandle = h;
        if (h == 0) {
            dev9->SetVertexShader(NULL);
            return dev9->SetFVF(0);
        }
        if ((h & 1u) == 0) { /* FVF */
            dev9->SetVertexShader(NULL);
            return dev9->SetFVF(h);
        }
        UINT idx = (h >> 1) - 1u;
        if (idx >= XP8_MAX_VS_HANDLES || !vsTab[idx].used) return D3DERR_INVALIDCALL;
        HRESULT hr = dev9->SetVertexDeclaration(vsTab[idx].decl);
        if (SUCCEEDED(hr)) hr = dev9->SetVertexShader(vsTab[idx].vs);
        return hr;
    }
    STDMETHOD(GetVertexShader)(DWORD *pH) { if (!pH) return D3DERR_INVALIDCALL; *pH = curVSHandle; return D3D_OK; }
    STDMETHOD(DeleteVertexShader)(DWORD h) {
        if ((h & 1u) == 0) return D3D_OK;
        UINT idx = (h >> 1) - 1u;
        if (idx >= XP8_MAX_VS_HANDLES || !vsTab[idx].used) return D3DERR_INVALIDCALL;
        if (vsTab[idx].vs) vsTab[idx].vs->Release();
        if (vsTab[idx].decl) vsTab[idx].decl->Release();
        if (vsTab[idx].declToks) HeapFree(GetProcessHeap(), 0, vsTab[idx].declToks);
        if (vsTab[idx].funcToks) HeapFree(GetProcessHeap(), 0, vsTab[idx].funcToks);
        memset(&vsTab[idx], 0, sizeof(vsTab[idx]));
        return D3D_OK;
    }
    STDMETHOD(SetVertexShaderConstant)(DWORD reg, const void *pD, DWORD cnt) {
        return dev9->SetVertexShaderConstantF(reg, (const float *)pD, cnt);
    }
    STDMETHOD(GetVertexShaderConstant)(DWORD reg, void *pD, DWORD cnt) {
        return dev9->GetVertexShaderConstantF(reg, (float *)pD, cnt);
    }
    STDMETHOD(GetVertexShaderDeclaration)(DWORD h, void *pD, DWORD *pSz) {
        if ((h & 1u) == 0 || !pSz) return D3DERR_INVALIDCALL;
        UINT idx = (h >> 1) - 1u;
        if (idx >= XP8_MAX_VS_HANDLES || !vsTab[idx].used) return D3DERR_INVALIDCALL;
        DWORD need = vsTab[idx].declCount * sizeof(DWORD);
        if (!pD || *pSz < need) { *pSz = need; return D3D_OK; }
        memcpy(pD, vsTab[idx].declToks, need); *pSz = need; return D3D_OK;
    }
    STDMETHOD(GetVertexShaderFunction)(DWORD h, void *pD, DWORD *pSz) {
        if ((h & 1u) == 0 || !pSz) return D3DERR_INVALIDCALL;
        UINT idx = (h >> 1) - 1u;
        if (idx >= XP8_MAX_VS_HANDLES || !vsTab[idx].used) return D3DERR_INVALIDCALL;
        DWORD need = vsTab[idx].funcCount * sizeof(DWORD);
        if (!pD || *pSz < need) { *pSz = need; return D3D_OK; }
        memcpy(pD, vsTab[idx].funcToks, need); *pSz = need; return D3D_OK;
    }
    STDMETHOD(SetStreamSource)(UINT st, IDirect3DVertexBuffer8 *pVB, UINT stride) {
        if (st >= 16) return D3DERR_INVALIDCALL;
        HRESULT hr = dev9->SetStreamSource(st, pVB ? ((XpD3D8VB *)pVB)->vb9 : NULL, 0, stride);
        if (SUCCEEDED(hr)) {
            if (pVB) pVB->AddRef();
            if (curVBs[st]) curVBs[st]->Release();
            curVBs[st] = (XpD3D8VB *)pVB;
            streamStrides[st] = stride;
        }
        return hr;
    }
    STDMETHOD(GetStreamSource)(UINT st, IDirect3DVertexBuffer8 **ppVB, UINT *pStride) {
        if (st >= 16 || !ppVB || !pStride) return D3DERR_INVALIDCALL;
        *ppVB = curVBs[st]; if (*ppVB) (*ppVB)->AddRef();
        *pStride = streamStrides[st]; return D3D_OK;
    }
    STDMETHOD(SetIndices)(IDirect3DIndexBuffer8 *pIB, UINT base) {
        HRESULT hr = dev9->SetIndices(pIB ? ((XpD3D8IB *)pIB)->ib9 : NULL);
        if (SUCCEEDED(hr)) {
            if (pIB) pIB->AddRef();
            if (curIB) curIB->Release();
            curIB = (XpD3D8IB *)pIB;
            curBaseVertexIndex = (INT)base;
        }
        return hr;
    }
    STDMETHOD(GetIndices)(IDirect3DIndexBuffer8 **ppIB, UINT *pBase) {
        if (!ppIB || !pBase) return D3DERR_INVALIDCALL;
        *ppIB = curIB; if (*ppIB) (*ppIB)->AddRef();
        *pBase = (UINT)curBaseVertexIndex; return D3D_OK;
    }
    STDMETHOD(CreatePixelShader)(const DWORD *pFunc, DWORD *pHandle) {
        if (!pFunc || !pHandle) return D3DERR_INVALIDCALL;
        IDirect3DPixelShader9 *ps = NULL;
        HRESULT hr = dev9->CreatePixelShader(pFunc, &ps);
        if (FAILED(hr) || !ps) {
            trace8("CreatePixelShader FAIL hr=0x%08lx\n", (unsigned long)hr);
            return hr;
        }
        UINT cnt = 0;
        while (cnt < 4096 && (pFunc[cnt] & D3DSI_OPCODE_MASK) != D3DSIO_END) ++cnt;
        ++cnt;
        for (UINT i = 0; i < XP8_MAX_PS_HANDLES; ++i) {
            if (!psTab[i].used) {
                psTab[i].used = true; psTab[i].ps = ps;
                psTab[i].funcCount = cnt;
                psTab[i].funcToks = (DWORD *)HeapAlloc(GetProcessHeap(), 0, cnt * sizeof(DWORD));
                if (psTab[i].funcToks) memcpy(psTab[i].funcToks, pFunc, cnt * sizeof(DWORD));
                *pHandle = i + 1u;
                return D3D_OK;
            }
        }
        ps->Release();
        return E_OUTOFMEMORY;
    }
    STDMETHOD(SetPixelShader)(DWORD h) {
        if (recordingSb) { RecordOp(Xp8SbOp::OP_PS, h, 0, 0); return D3D_OK; }
        curPSHandle = h;
        if (h == 0) return dev9->SetPixelShader(NULL);
        if (h > XP8_MAX_PS_HANDLES || !psTab[h - 1].used) return D3DERR_INVALIDCALL;
        return dev9->SetPixelShader(psTab[h - 1].ps);
    }
    STDMETHOD(GetPixelShader)(DWORD *pH) { if (!pH) return D3DERR_INVALIDCALL; *pH = curPSHandle; return D3D_OK; }
    STDMETHOD(DeletePixelShader)(DWORD h) {
        if (h == 0 || h > XP8_MAX_PS_HANDLES || !psTab[h - 1].used) return D3DERR_INVALIDCALL;
        if (psTab[h - 1].ps) psTab[h - 1].ps->Release();
        if (psTab[h - 1].funcToks) HeapFree(GetProcessHeap(), 0, psTab[h - 1].funcToks);
        memset(&psTab[h - 1], 0, sizeof(psTab[h - 1]));
        return D3D_OK;
    }
    STDMETHOD(SetPixelShaderConstant)(DWORD reg, const void *pD, DWORD cnt) {
        return dev9->SetPixelShaderConstantF(reg, (const float *)pD, cnt);
    }
    STDMETHOD(GetPixelShaderConstant)(DWORD reg, void *pD, DWORD cnt) {
        return dev9->GetPixelShaderConstantF(reg, (float *)pD, cnt);
    }
    STDMETHOD(GetPixelShaderFunction)(DWORD h, void *pD, DWORD *pSz) {
        if (h == 0 || h > XP8_MAX_PS_HANDLES || !psTab[h - 1].used || !pSz) return D3DERR_INVALIDCALL;
        DWORD need = psTab[h - 1].funcCount * sizeof(DWORD);
        if (!pD || *pSz < need) { *pSz = need; return D3D_OK; }
        memcpy(pD, psTab[h - 1].funcToks, need); *pSz = need; return D3D_OK;
    }
    STDMETHOD(DrawRectPatch)(UINT, const float *, const void *) { return D3DERR_INVALIDCALL; }
    STDMETHOD(DrawTriPatch)(UINT, const float *, const void *) { return D3DERR_INVALIDCALL; }
    STDMETHOD(DeletePatch)(UINT) { return D3D_OK; }
};

class XpD3D8 : public IDirect3D8 {
public:
    LONG refs;
    IDirect3D9 *d3d9;
    D3DDISPLAYMODE modes[64];
    UINT nModes;

    XpD3D8(IDirect3D9 *p) : refs(1), d3d9(p), nModes(0) {
        if (d3d9) d3d9->AddRef();
        static const D3DFORMAT fmts[] = { D3DFMT_X8R8G8B8, D3DFMT_R5G6B5 };
        static const struct { UINT w, h; } kStdModes[] = {
            { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 }, { 1280, 800 }
        };
        for (UINT f = 0; f < 2; ++f) {
            UINT c = d3d9->GetAdapterModeCount(0, fmts[f]);
            for (UINT i = 0; i < c && nModes < 64; ++i)
                if (SUCCEEDED(d3d9->EnumAdapterModes(0, fmts[f], i, &modes[nModes]))) ++nModes;
            for (UINT s = 0; s < sizeof(kStdModes) / sizeof(kStdModes[0]) && nModes < 64; ++s) {
                bool exists = false;
                for (UINT j = 0; j < nModes; ++j) {
                    if (modes[j].Width == kStdModes[s].w && modes[j].Height == kStdModes[s].h &&
                        modes[j].Format == fmts[f]) { exists = true; break; }
                }
                if (!exists) {
                    modes[nModes].Width = kStdModes[s].w;
                    modes[nModes].Height = kStdModes[s].h;
                    modes[nModes].RefreshRate = 60;
                    modes[nModes].Format = fmts[f];
                    ++nModes;
                }
            }
        }
    }
    ~XpD3D8() { if (d3d9) d3d9->Release(); }

    STDMETHOD(QueryInterface)(REFIID, void **ppv) { if (!ppv) return E_POINTER; *ppv = this; AddRef(); return S_OK; }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return (ULONG)r; }
    STDMETHOD(RegisterSoftwareDevice)(void *) { return D3D_OK; }
    STDMETHOD_(UINT, GetAdapterCount)() { return d3d9->GetAdapterCount(); }
    STDMETHOD(GetAdapterIdentifier)(UINT a, DWORD fl, D3DADAPTER_IDENTIFIER8 *pId) {
        if (!pId) return D3DERR_INVALIDCALL;
        D3DADAPTER_IDENTIFIER9 id9;
        memset(&id9, 0, sizeof(id9));
        memset(pId, 0, sizeof(*pId));
        HRESULT hr = d3d9->GetAdapterIdentifier(a, fl & 2u /* WHQL */, &id9);
        if (SUCCEEDED(hr)) {
            memcpy(pId->Driver, id9.Driver, MAX_DEVICE_IDENTIFIER_STRING);
            memcpy(pId->Description, id9.Description, MAX_DEVICE_IDENTIFIER_STRING);
            pId->Driver[MAX_DEVICE_IDENTIFIER_STRING - 1] = '\0';
            pId->Description[MAX_DEVICE_IDENTIFIER_STRING - 1] = '\0';
            pId->DriverVersion = id9.DriverVersion;
            if (pId->DriverVersion.QuadPart == 0) {
                pId->DriverVersion.HighPart = 0x0006000E;
                pId->DriverVersion.LowPart  = 0x000A0001;
            }
            pId->VendorId = id9.VendorId; pId->DeviceId = id9.DeviceId;
            pId->SubSysId = id9.SubSysId; pId->Revision = id9.Revision;
            pId->DeviceIdentifier = id9.DeviceIdentifier;
            if (pId->DeviceIdentifier.Data1 == 0) {
                pId->DeviceIdentifier.Data1 = 0x56414738u; /* "VAG8" */
                pId->DeviceIdentifier.Data2 = 0x1AF4u;
                pId->DeviceIdentifier.Data3 = 0x1050u;
            }
            pId->WHQLLevel = id9.WHQLLevel;
        }
        trace8("GetAdapterIdentifier a=%u -> hr=0x%08lx drv='%s' desc='%s'\n",
               a, (unsigned long)hr, pId->Driver, pId->Description);
        return hr;
    }
    STDMETHOD_(UINT, GetAdapterModeCount)(UINT a) {
        trace8("GetAdapterModeCount a=%u -> %u\n", a, nModes);
        return nModes;
    }
    STDMETHOD(EnumAdapterModes)(UINT a, UINT m, D3DDISPLAYMODE *pM) {
        if (!pM || m >= nModes) return D3DERR_INVALIDCALL;
        *pM = modes[m];
        trace8("EnumAdapterModes a=%u m=%u -> %ux%u@%u fmt=%u\n",
               a, m, pM->Width, pM->Height, pM->RefreshRate, (unsigned)pM->Format);
        return D3D_OK;
    }
    STDMETHOD(GetAdapterDisplayMode)(UINT a, D3DDISPLAYMODE *pM) {
        HRESULT hr = d3d9->GetAdapterDisplayMode(a, pM);
        if (SUCCEEDED(hr) && pM)
            trace8("GetAdapterDisplayMode a=%u -> %ux%u@%u fmt=%u\n",
                   a, pM->Width, pM->Height, pM->RefreshRate, (unsigned)pM->Format);
        return hr;
    }
    STDMETHOD(CheckDeviceType)(UINT a, D3DDEVTYPE t, D3DFORMAT df, D3DFORMAT bf, BOOL w) {
        if (t != D3DDEVTYPE_HAL) return D3DERR_NOTAVAILABLE;
        HRESULT hr = d3d9->CheckDeviceType(a, t, df, bf, w);
        trace8("CheckDeviceType a=%u t=%u df=%u bf=%u w=%d -> 0x%08lx\n",
               a, (unsigned)t, (unsigned)df, (unsigned)bf, w, (unsigned long)hr);
        return hr;
    }
    STDMETHOD(CheckDeviceFormat)(UINT a, D3DDEVTYPE t, D3DFORMAT af, DWORD u, D3DRESOURCETYPE rt, D3DFORMAT cf) {
        if (t != D3DDEVTYPE_HAL) return D3DERR_NOTAVAILABLE;
        HRESULT hr = d3d9->CheckDeviceFormat(a, t, af, u, rt, cf);
        trace8("CheckDeviceFormat af=%u u=0x%lx rt=%u cf=%u -> 0x%08lx\n",
               (unsigned)af, (unsigned long)u, (unsigned)rt, (unsigned)cf, (unsigned long)hr);
        return hr;
    }
    STDMETHOD(CheckDeviceMultiSampleType)(UINT a, D3DDEVTYPE t, D3DFORMAT sf, BOOL w, D3DMULTISAMPLE_TYPE ms) {
        if (t != D3DDEVTYPE_HAL) return D3DERR_NOTAVAILABLE;
        return d3d9->CheckDeviceMultiSampleType(a, t, sf, w, ms, NULL);
    }
    STDMETHOD(CheckDepthStencilMatch)(UINT a, D3DDEVTYPE t, D3DFORMAT af, D3DFORMAT rtf, D3DFORMAT dsf) {
        if (t != D3DDEVTYPE_HAL) return D3DERR_NOTAVAILABLE;
        return d3d9->CheckDepthStencilMatch(a, t, af, rtf, dsf);
    }
    STDMETHOD(GetDeviceCaps)(UINT a, D3DDEVTYPE t, D3DCAPS8 *pCaps) {
        if (!pCaps) return D3DERR_INVALIDCALL;
        if (t != D3DDEVTYPE_HAL) {
            trace8("GetDeviceCaps a=%u t=%u -> D3DERR_NOTAVAILABLE\n", a, (unsigned)t);
            return D3DERR_NOTAVAILABLE;
        }
        D3DCAPS9 c9;
        HRESULT hr = d3d9->GetDeviceCaps(a, t, &c9);
        if (SUCCEEDED(hr)) convert_caps9_to_8(c9, pCaps);
        trace8("GetDeviceCaps a=%u t=%u -> hr=0x%08lx vs=0x%08lx ps=0x%08lx\n",
               a, (unsigned)t, (unsigned long)hr,
               (unsigned long)(SUCCEEDED(hr) ? pCaps->VertexShaderVersion : 0),
               (unsigned long)(SUCCEEDED(hr) ? pCaps->PixelShaderVersion : 0));
        return hr;
    }
    STDMETHOD_(HMONITOR, GetAdapterMonitor)(UINT a) { return d3d9->GetAdapterMonitor(a); }
    STDMETHOD(CreateDevice)(UINT a, D3DDEVTYPE t, HWND h, DWORD flags,
                            D3DPRESENT_PARAMETERS8 *pp8, IDirect3DDevice8 **ppDev) {
        if (!pp8 || !ppDev) return D3DERR_INVALIDCALL;
        D3DPRESENT_PARAMETERS pp9; convert_pp8_to_9(pp8, &pp9);
        IDirect3DDevice9 *dev9 = NULL;
        HRESULT hr = d3d9->CreateDevice(a, t, h, flags, &pp9, &dev9);
        trace8("CreateDevice8 %ux%u fmt=%u depth=%u win=%d -> hr=0x%08lx\n",
               pp8->BackBufferWidth, pp8->BackBufferHeight, (unsigned)pp8->BackBufferFormat,
               (unsigned)pp8->AutoDepthStencilFormat, pp8->Windowed, (unsigned long)hr);
        if (SUCCEEDED(hr) && dev9) {
            *ppDev = new XpD3D8Device(this, dev9);
            dev9->Release();
        }
        return hr;
    }
};

XpD3D8Device::XpD3D8Device(XpD3D8 *p, IDirect3DDevice9 *d)
    : refs(1), parent(p), dev9(d), curVSHandle(0), curPSHandle(0),
      curBaseVertexIndex(0), curIB(NULL), zbias(0), recordingSb(false), nRecOps(0) {
    if (parent) parent->AddRef();
    if (dev9) dev9->AddRef();
    memset(streamStrides, 0, sizeof(streamStrides));
    memset(curVBs, 0, sizeof(curVBs));
    memset(curTex, 0, sizeof(curTex));
    memset(vsTab, 0, sizeof(vsTab));
    memset(psTab, 0, sizeof(psTab));
    memset(sbTab, 0, sizeof(sbTab));
    memset(recOps, 0, sizeof(recOps));
}

XpD3D8Device::~XpD3D8Device() {
    for (UINT i = 0; i < XP8_MAX_VS_HANDLES; ++i) if (vsTab[i].used) DeleteVertexShader(((i + 1u) << 1) | 1u);
    for (UINT i = 0; i < XP8_MAX_PS_HANDLES; ++i) if (psTab[i].used) DeletePixelShader(i + 1u);
    for (UINT i = 0; i < XP8_MAX_SB_HANDLES; ++i) if (sbTab[i].used) DeleteStateBlock(i + 1u);
    for (UINT i = 0; i < 16; ++i) if (curVBs[i]) curVBs[i]->Release();
    for (UINT i = 0; i < 8; ++i) if (curTex[i]) curTex[i]->Release();
    if (curIB) curIB->Release();
    if (dev9) dev9->Release();
    if (parent) parent->Release();
}

STDMETHODIMP XpD3D8Device::GetDirect3D(IDirect3D8 **ppD3D) {
    if (!ppD3D) return D3DERR_INVALIDCALL;
    *ppD3D = parent; if (parent) parent->AddRef(); return D3D_OK;
}
STDMETHODIMP XpD3D8Surface::GetDevice(IDirect3DDevice8 **ppD) { if (!ppD) return D3DERR_INVALIDCALL; *ppD = dev; dev->AddRef(); return D3D_OK; }
STDMETHODIMP XpD3D8Volume::GetDevice(IDirect3DDevice8 **ppD) { if (!ppD) return D3DERR_INVALIDCALL; *ppD = dev; dev->AddRef(); return D3D_OK; }
STDMETHODIMP XpD3D8Texture::GetDevice(IDirect3DDevice8 **ppD) { if (!ppD) return D3DERR_INVALIDCALL; *ppD = dev; dev->AddRef(); return D3D_OK; }
STDMETHODIMP XpD3D8CubeTexture::GetDevice(IDirect3DDevice8 **ppD) { if (!ppD) return D3DERR_INVALIDCALL; *ppD = dev; dev->AddRef(); return D3D_OK; }
STDMETHODIMP XpD3D8VolumeTexture::GetDevice(IDirect3DDevice8 **ppD) { if (!ppD) return D3DERR_INVALIDCALL; *ppD = dev; dev->AddRef(); return D3D_OK; }
STDMETHODIMP XpD3D8VB::GetDevice(IDirect3DDevice8 **ppD) { if (!ppD) return D3DERR_INVALIDCALL; *ppD = dev; dev->AddRef(); return D3D_OK; }
STDMETHODIMP XpD3D8IB::GetDevice(IDirect3DDevice8 **ppD) { if (!ppD) return D3DERR_INVALIDCALL; *ppD = dev; dev->AddRef(); return D3D_OK; }

typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT);

static HMODULE load_local_d3d9() {
    if (g_hD3D9Mod) return g_hD3D9Mod;
    // Optional app-local wrappers are deployed with their matching sibling.
    static const WCHAR backend[] = L"d3d9.dll";
    WCHAR path[MAX_PATH];
    DWORD length = g_hD3D8Mod ? GetModuleFileNameW(g_hD3D8Mod, path, MAX_PATH) : 0;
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

extern "C" IDirect3D8 *WINAPI Direct3DCreate8(UINT sdkVer) {
    char exe[MAX_PATH] = { 0 };
    GetModuleFileNameA(NULL, exe, MAX_PATH - 1);
    HMODULE h9 = load_local_d3d9();
    if (!h9) { trace8("Direct3DCreate8 FAIL: could not load d3d9.dll\n"); return NULL; }
    PFN_Direct3DCreate9 fn = (PFN_Direct3DCreate9)GetProcAddress(h9, "Direct3DCreate9");
    if (!fn) { trace8("Direct3DCreate8 FAIL: missing Direct3DCreate9\n"); return NULL; }
    IDirect3D9 *p9 = fn(D3D_SDK_VERSION);
    if (!p9) { trace8("Direct3DCreate8 FAIL: Direct3DCreate9 returned NULL\n"); return NULL; }
    trace8("Direct3DCreate8 sdk=%u exe=%s -> Neptune d3d9.dll\n", sdkVer, exe);
    XpD3D8 *p8 = new XpD3D8(p9);
    p9->Release();
    return p8;
}

BOOL APIENTRY DllMain(HMODULE hMod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hD3D8Mod = hMod;
        DisableThreadLibraryCalls(hMod);
    }
    return TRUE;
}
