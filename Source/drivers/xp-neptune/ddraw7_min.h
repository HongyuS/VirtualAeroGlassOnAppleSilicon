/* SPDX-License-Identifier: MIT
 * Minimal DirectDraw 7 + Direct3D 7 COM ABI header for WDK 7.1 (x86).
 * Coexists cleanly with <windows.h> and <d3d9.h> when included after them.
 */
#ifndef VAG_DDRAW7_MIN_H
#define VAG_DDRAW7_MIN_H

#include <windows.h>
#include <unknwn.h>

/* GUIDs */
static const GUID VAG_IID_IDirectDraw7 =
    { 0x15e65ec0, 0x3b9c, 0x11d2, { 0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b } };
static const GUID VAG_IID_IDirectDraw4 =
    { 0x9c59509a, 0x39bd, 0x11d1, { 0x8c, 0x4a, 0x00, 0xc0, 0x4f, 0xd9, 0x30, 0xc5 } };
static const GUID VAG_IID_IDirectDrawSurface7 =
    { 0x06675a80, 0x3b9b, 0x11d2, { 0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b } };
static const GUID VAG_IID_IDirectDrawSurface4 =
    { 0x0b2b8630, 0xad35, 0x11d0, { 0x8e, 0xa6, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b } };
static const GUID VAG_IID_IDirect3D7 =
    { 0xf5049e77, 0x4861, 0x11d2, { 0xa4, 0x07, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8 } };
static const GUID VAG_IID_IDirect3DDevice7 =
    { 0xf5049e79, 0x4861, 0x11d2, { 0xa4, 0x07, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8 } };
static const GUID VAG_IID_IDirect3DVertexBuffer7 =
    { 0xf5049e7d, 0x4861, 0x11d2, { 0xa4, 0x07, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8 } };
static const GUID VAG_IID_IDirect3DHALDevice =
    { 0x84e63de0, 0x46aa, 0x11cf, { 0x81, 0x6f, 0x00, 0x00, 0xc0, 0x20, 0x15, 0x6e } };
static const GUID VAG_IID_IDirect3DTnLHalDevice =
    { 0xf5049e78, 0x4861, 0x11d2, { 0xa4, 0x07, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8 } };
static const GUID VAG_IID_IDirectDrawClipper =
    { 0x6c14db85, 0xa733, 0x11ce, { 0xa5, 0x21, 0x00, 0x20, 0xaf, 0x0b, 0xe5, 0x60 } };
static const GUID VAG_IID_IDirectDrawPalette =
    { 0x6c14db84, 0xa733, 0x11ce, { 0xa5, 0x21, 0x00, 0x20, 0xaf, 0x0b, 0xe5, 0x60 } };

/* DirectDraw return codes */
#define DD_OK                 0L
#define DD_FALSE              1L
#define DDENUMRET_CANCEL      0
#define DDENUMRET_OK          1
#define DDERR_GENERIC         ((HRESULT)0x80004005L)
#define DDERR_INVALIDPARAMS   ((HRESULT)0x80070057L)
#define DDERR_OUTOFMEMORY     ((HRESULT)0x8007000EL)
#define DDERR_UNSUPPORTED     ((HRESULT)0x80004001L)
#define DDERR_NOTFOUND        ((HRESULT)0x887600FFL)
#define DDERR_NOEXCLUSIVEMODE ((HRESULT)0x887600E1L)
#define DDERR_NOCLIPPER       ((HRESULT)0x88760246L)
#define DDERR_NOPALETTEATTACHED ((HRESULT)0x88760249L)
#define DDERR_NOCOLORKEY      ((HRESULT)0x8876006EL)

/* DDSD flags */
#define DDSD_CAPS             0x00000001u
#define DDSD_HEIGHT           0x00000002u
#define DDSD_WIDTH            0x00000004u
#define DDSD_PITCH            0x00000008u
#define DDSD_BACKBUFFERCOUNT  0x00000020u
#define DDSD_ZBUFFERBITDEPTH  0x00000040u
#define DDSD_ALPHABITDEPTH    0x00000080u
#define DDSD_LPSURFACE        0x00000800u
#define DDSD_PIXELFORMAT      0x00001000u
#define DDSD_CKDESTOVERLAY    0x00002000u
#define DDSD_CKDESTBLT        0x00004000u
#define DDSD_CKSRCOVERLAY     0x00008000u
#define DDSD_CKSRCBLT         0x00010000u
#define DDSD_MIPMAPCOUNT      0x00020000u
#define DDSD_REFRESHRATE      0x00040000u
#define DDSD_LINEARSIZE       0x00080000u
#define DDSD_ALL              0x007FF9EEu

/* DDSCAPS flags */
#define DDSCAPS_ALPHA         0x00000002u
#define DDSCAPS_BACKBUFFER    0x00000004u
#define DDSCAPS_COMPLEX       0x00000008u
#define DDSCAPS_FLIP          0x00000010u
#define DDSCAPS_FRONTBUFFER   0x00000020u
#define DDSCAPS_OFFSCREENPLAIN 0x00000040u
#define DDSCAPS_PALETTE       0x00000100u
#define DDSCAPS_PRIMARYSURFACE 0x00000200u
#define DDSCAPS_SYSTEMMEMORY  0x00000800u
#define DDSCAPS_TEXTURE       0x00001000u
#define DDSCAPS_3DDEVICE      0x00002000u
#define DDSCAPS_VIDEOMEMORY   0x00004000u
#define DDSCAPS_VISIBLE       0x00008000u
#define DDSCAPS_ZBUFFER       0x00020000u
#define DDSCAPS_MIPMAP        0x00400000u
#define DDSCAPS_LOCALVIDMEM   0x10000000u
#define DDSCAPS_NONLOCALVIDMEM 0x20000000u
#define DDSCAPS2_CUBEMAP      0x00000200u
#define DDSCAPS2_TEXTUREMANAGE 0x00000800u

/* DDPIXELFORMAT flags */
#define DDPF_ALPHAPIXELS      0x00000001u
#define DDPF_ALPHA            0x00000002u
#define DDPF_FOURCC           0x00000004u
#define DDPF_RGB              0x00000040u
#define DDPF_ZBUFFER          0x00000400u
#define DDPF_STENCILBUFFER    0x00004000u
#define DDPF_LUMINANCE        0x00020000u
#define DDPF_BUMPDUDV         0x00080000u

/* DDBLT / DDCKEY */
#define DDBLT_COLORFILL       0x00000400u
#define DDBLT_KEYSRC          0x00008000u
#define DDBLT_KEYSRCOVERRIDE  0x00010000u
#define DDBLT_WAIT            0x01000000u
#define DDCKEY_SRCBLT         0x00000008u
#define DDCKEY_DESTBLT        0x00000002u

/* DDSCL flags */
#define DDSCL_FULLSCREEN      0x00000001u
#define DDSCL_EXCLUSIVE       0x00000010u
#define DDSCL_NORMAL          0x00000008u
#define DDSCL_ALLOWMODEX      0x00000040u

/* DDPCAPS / DDCAPS */
#define DDCAPS_BLT            0x00000040u
#define DDCAPS_BLTCOLORFILL   0x04000000u
#define DDCAPS_3D             0x00000001u
#define DDCAPS_CANBLTSYSMEM   0x00040000u
#define DDCAPS2_CANMANAGETEXTURE 0x00000200u
#define DDCAPS2_WIDESURFACES  0x00000100u

/* D3D7 render/stage state diffs */
#define D3DRENDERSTATE_COLORKEYENABLE 41u
#define D3DTSS7_ADDRESS       12u
#define D3DTSS7_ADDRESSU      13u
#define D3DTSS7_ADDRESSV      14u
#define D3DTSS7_BORDERCOLOR   15u
#define D3DTSS7_MAGFILTER     16u
#define D3DTSS7_MINFILTER     17u
#define D3DTSS7_MIPFILTER     18u
#define D3DTSS7_MIPMAPLODBIAS 19u
#define D3DTSS7_MAXMIPLEVEL   20u
#define D3DTSS7_MAXANISOTROPY 21u

#define D3DTRANSFORMSTATE_WORLD 1u
#define D3DTRANSFORMSTATE_VIEW  2u
#define D3DTRANSFORMSTATE_PROJECTION 3u

#pragma pack(push, 4)
typedef struct _DDCOLORKEY7 {
    DWORD dwColorSpaceLowValue;
    DWORD dwColorSpaceHighValue;
} DDCOLORKEY7;

typedef struct _DDPIXELFORMAT7 {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwFourCC;
    union { DWORD dwRGBBitCount; DWORD dwZBufferBitDepth; DWORD dwAlphaBitDepth; DWORD dwLuminanceBitCount; DWORD dwBumpBitCount; };
    union { DWORD dwRBitMask; DWORD dwStencilBitDepth; DWORD dwLuminanceBitMask; DWORD dwBumpDuBitMask; };
    union { DWORD dwGBitMask; DWORD dwZBitMask; DWORD dwBumpDvBitMask; };
    union { DWORD dwBBitMask; DWORD dwStencilBitMask; DWORD dwBumpLuminanceBitMask; };
    union { DWORD dwRGBAlphaBitMask; DWORD dwRGBZBitMask; };
} DDPIXELFORMAT7;

typedef struct _DDSCAPS2_7 {
    DWORD dwCaps;
    DWORD dwCaps2;
    DWORD dwCaps3;
    union { DWORD dwCaps4; DWORD dwVolumeDepth; };
} DDSCAPS2_7;

typedef struct _DDSURFACEDESC2_7 {
    DWORD          dwSize;
    DWORD          dwFlags;
    DWORD          dwHeight;
    DWORD          dwWidth;
    union { LONG lPitch; DWORD dwLinearSize; };
    union { DWORD dwBackBufferCount; DWORD dwDepth; };
    union { DWORD dwMipMapCount; DWORD dwRefreshRate; DWORD dwSrcVBHandle; };
    DWORD          dwAlphaBitDepth;
    DWORD          dwReserved;
    LPVOID         lpSurface;
    DDCOLORKEY7    ddckCKDestOverlay;
    DDCOLORKEY7    ddckCKDestBlt;
    DDCOLORKEY7    ddckCKSrcOverlay;
    DDCOLORKEY7    ddckCKSrcBlt;
    union { DDPIXELFORMAT7 ddpfPixelFormat; DWORD dwFVF; };
    DDSCAPS2_7     ddsCaps;
    DWORD          dwTextureStage;
} DDSURFACEDESC2_7;

typedef struct _DDBLTFX7 {
    DWORD dwSize;
    DWORD dwDDFX;
    DWORD dwROP;
    DWORD dwDDROP;
    DWORD dwRotationAngle;
    DWORD dwZBufferOpCode;
    DWORD dwZBufferLow;
    DWORD dwZBufferHigh;
    DWORD dwZBufferBaseDest;
    DWORD dwZDestConstBitDepth;
    DWORD dwZDestConst;
    DWORD dwZSrcConstBitDepth;
    DWORD dwZSrcConst;
    DWORD dwAlphaEdgeBlendBitDepth;
    DWORD dwAlphaEdgeBlend;
    DWORD dwReserved;
    DWORD dwAlphaDestConstBitDepth;
    DWORD dwAlphaDestConst;
    DWORD dwAlphaSrcConstBitDepth;
    DWORD dwAlphaSrcConst;
    union { DWORD dwFillColor; DWORD dwFillDepth; DWORD dwFillPixel; LPVOID lpDDSPattern; };
    DDCOLORKEY7 ddckDestColorkey;
    DDCOLORKEY7 ddckSrcColorkey;
} DDBLTFX7;

typedef struct _DDCAPS7 {
    DWORD dwSize;
    DWORD dwCaps;
    DWORD dwCaps2;
    DWORD dwCKeyCaps;
    DWORD dwFXCaps;
    DWORD dwFXAlphaCaps;
    DWORD dwPalCaps;
    DWORD dwSVCaps;
    DWORD dwAlphaBltConstBitDepths;
    DWORD dwAlphaBltPixelBitDepths;
    DWORD dwAlphaBltSurfaceBitDepths;
    DWORD dwAlphaOverlayConstBitDepths;
    DWORD dwAlphaOverlayPixelBitDepths;
    DWORD dwAlphaOverlaySurfaceBitDepths;
    DWORD dwZBufferBitDepths;
    DWORD dwVidMemTotal;
    DWORD dwVidMemFree;
    DWORD dwMaxVisibleOverlays;
    DWORD dwCurrVisibleOverlays;
    DWORD dwNumFourCCCodes;
    DWORD dwAlignBoundarySrc;
    DWORD dwAlignSizeSrc;
    DWORD dwAlignBoundaryDest;
    DWORD dwAlignSizeDest;
    DWORD dwAlignStrideAlign;
    DWORD dwRops[8];
    DWORD ddsOldCaps;
    DWORD dwMinOverlayStretch;
    DWORD dwMaxOverlayStretch;
    DWORD dwMinLiveVideoStretch;
    DWORD dwMaxLiveVideoStretch;
    DWORD dwMinHwCodecStretch;
    DWORD dwMaxHwCodecStretch;
    DWORD dwReserved1;
    DWORD dwReserved2;
    DWORD dwReserved3;
    DWORD dwSVBCaps;
    DWORD dwSVBCKeyCaps;
    DWORD dwSVBFXCaps;
    DWORD dwSVBRops[8];
    DWORD dwVSBCaps;
    DWORD dwVSBCKeyCaps;
    DWORD dwVSBFXCaps;
    DWORD dwVSBRops[8];
    DWORD dwSSBCaps;
    DWORD dwSSBCKeyCaps;
    DWORD dwSSBFXCaps;
    DWORD dwSSBRops[8];
    DWORD dwMaxVideoPorts;
    DWORD dwCurrVideoPorts;
    DWORD dwSVBCaps2;
    DWORD dwNLVBCaps;
    DWORD dwNLVBCaps2;
    DWORD dwNLVBCKeyCaps;
    DWORD dwNLVBFXCaps;
    DWORD dwNLVBRops[8];
    DDSCAPS2_7 ddsCaps;
} DDCAPS7;

typedef struct _DDDEVICEIDENTIFIER2_7 {
    char          szDriver[512];
    char          szDescription[512];
    LARGE_INTEGER liDriverVersion;
    DWORD         dwVendorId;
    DWORD         dwDeviceId;
    DWORD         dwSubSysId;
    DWORD         dwRevision;
    GUID          guidDeviceIdentifier;
    DWORD         dwWHQLLevel;
} DDDEVICEIDENTIFIER2_7;

typedef struct _D3DPRIMCAPS7 {
    DWORD dwSize;
    DWORD dwMiscCaps;
    DWORD dwRasterCaps;
    DWORD dwZCmpCaps;
    DWORD dwSrcBlendCaps;
    DWORD dwDestBlendCaps;
    DWORD dwAlphaCmpCaps;
    DWORD dwShadeCaps;
    DWORD dwTextureCaps;
    DWORD dwTextureFilterCaps;
    DWORD dwTextureBlendCaps;
    DWORD dwTextureAddressCaps;
    DWORD dwStippleWidth;
    DWORD dwStippleHeight;
} D3DPRIMCAPS7;

typedef struct _D3DDEVICEDESC7 {
    DWORD        dwDevCaps;
    D3DPRIMCAPS7 dpcLineCaps;
    D3DPRIMCAPS7 dpcTriCaps;
    DWORD        dwDeviceRenderBitDepth;
    DWORD        dwDeviceZBufferBitDepth;
    DWORD        dwMinTextureWidth, dwMinTextureHeight;
    DWORD        dwMaxTextureWidth, dwMaxTextureHeight;
    DWORD        dwMaxTextureRepeat;
    DWORD        dwMaxTextureAspectRatio;
    DWORD        dwMaxAnisotropy;
    float        dvGuardBandLeft;
    float        dvGuardBandTop;
    float        dvGuardBandRight;
    float        dvGuardBandBottom;
    float        dvExtentsAdjust;
    DWORD        dwStencilCaps;
    DWORD        dwFVFCaps;
    DWORD        dwTextureOpCaps;
    WORD         wMaxTextureBlendStages;
    WORD         wMaxSimultaneousTextures;
    DWORD        dwMaxActiveLights;
    float        dvMaxVertexW;
    GUID         deviceGUID;
    WORD         wMaxUserClipPlanes;
    WORD         wMaxVertexBlendMatrices;
    DWORD        dwVertexProcessingCaps;
    DWORD        dwReserved1;
    DWORD        dwReserved2;
    DWORD        dwReserved3;
    DWORD        dwReserved4;
} D3DDEVICEDESC7;

typedef struct _D3DVIEWPORT7 {
    DWORD dwX, dwY, dwWidth, dwHeight;
    float dvMinZ, dvMaxZ;
} D3DVIEWPORT7;

typedef struct _D3DVERTEXBUFFERDESC7 {
    DWORD dwSize;
    DWORD dwCaps;
    DWORD dwFVF;
    DWORD dwNumVertices;
} D3DVERTEXBUFFERDESC7;
#pragma pack(pop)

/* Callback types */
typedef HRESULT (WINAPI *LPDDENUMMODESCALLBACK2_7)(DDSURFACEDESC2_7 *, LPVOID);
typedef HRESULT (WINAPI *LPDDENUMSURFACESCALLBACK7_7)(struct IDirectDrawSurface7 *, DDSURFACEDESC2_7 *, LPVOID);
typedef HRESULT (WINAPI *LPD3DENUMDEVICESCALLBACK7_7)(LPSTR, LPSTR, D3DDEVICEDESC7 *, LPVOID);
typedef HRESULT (WINAPI *LPD3DENUMPIXELFORMATSCALLBACK_7)(DDPIXELFORMAT7 *, LPVOID);
typedef BOOL (WINAPI *LPDDENUMCALLBACKA_7)(GUID *, LPSTR, LPSTR, LPVOID);
typedef BOOL (WINAPI *LPDDENUMCALLBACKW_7)(GUID *, LPWSTR, LPWSTR, LPVOID);
typedef BOOL (WINAPI *LPDDENUMCALLBACKEXA_7)(GUID *, LPSTR, LPSTR, LPVOID, HMONITOR);
typedef BOOL (WINAPI *LPDDENUMCALLBACKEXW_7)(GUID *, LPWSTR, LPWSTR, LPVOID, HMONITOR);

/* Forward declarations */
struct IDirectDraw7;
struct IDirectDrawSurface7;
struct IDirectDrawClipper;
struct IDirectDrawPalette;
struct IDirect3D7;
struct IDirect3DDevice7;
struct IDirect3DVertexBuffer7;

struct IDirectDrawClipper : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetClipList(LPRECT, LPRGNDATA, LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetHWnd(HWND *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw7 *, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsClipListChanged(BOOL *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetClipList(LPRGNDATA, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetHWnd(DWORD, HWND) = 0;
};

struct IDirectDrawPalette : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetCaps(LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetEntries(DWORD, DWORD, DWORD, LPPALETTEENTRY) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw7 *, DWORD, LPPALETTEENTRY) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEntries(DWORD, DWORD, DWORD, LPPALETTEENTRY) = 0;
};

struct IDirectDrawSurface7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE AddAttachedSurface(IDirectDrawSurface7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddOverlayDirtyRect(LPRECT) = 0;
    virtual HRESULT STDMETHODCALLTYPE Blt(LPRECT, IDirectDrawSurface7 *, LPRECT, DWORD, DDBLTFX7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE BltBatch(void *, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE BltFast(DWORD, DWORD, IDirectDrawSurface7 *, LPRECT, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE DeleteAttachedSurface(DWORD, IDirectDrawSurface7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnumAttachedSurfaces(LPVOID, LPDDENUMSURFACESCALLBACK7_7) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnumOverlayZOrders(DWORD, LPVOID, LPDDENUMSURFACESCALLBACK7_7) = 0;
    virtual HRESULT STDMETHODCALLTYPE Flip(IDirectDrawSurface7 *, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAttachedSurface(DDSCAPS2_7 *, IDirectDrawSurface7 **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBltStatus(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCaps(DDSCAPS2_7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClipper(IDirectDrawClipper **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetColorKey(DWORD, DDCOLORKEY7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDC(HDC *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetFlipStatus(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetOverlayPosition(LPLONG, LPLONG) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPalette(IDirectDrawPalette **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPixelFormat(DDPIXELFORMAT7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetSurfaceDesc(DDSURFACEDESC2_7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw7 *, DDSURFACEDESC2_7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsLost(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE Lock(LPRECT, DDSURFACEDESC2_7 *, DWORD, HANDLE) = 0;
    virtual HRESULT STDMETHODCALLTYPE ReleaseDC(HDC) = 0;
    virtual HRESULT STDMETHODCALLTYPE Restore(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetClipper(IDirectDrawClipper *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetColorKey(DWORD, DDCOLORKEY7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetOverlayPosition(LONG, LONG) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPalette(IDirectDrawPalette *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Unlock(LPRECT) = 0;
    virtual HRESULT STDMETHODCALLTYPE UpdateOverlay(LPRECT, IDirectDrawSurface7 *, LPRECT, DWORD, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE UpdateOverlayDisplay(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE UpdateOverlayZOrder(DWORD, IDirectDrawSurface7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDDInterface(LPVOID *) = 0;
    virtual HRESULT STDMETHODCALLTYPE PageLock(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE PageUnlock(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetSurfaceDesc(DDSURFACEDESC2_7 *, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, LPVOID, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, LPVOID, LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetUniquenessValue(LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE ChangeUniquenessValue(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPriority(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPriority(LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetLOD(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetLOD(LPDWORD) = 0;
};

struct IDirectDraw7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Compact(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateClipper(DWORD, IDirectDrawClipper **, IUnknown *) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreatePalette(DWORD, LPPALETTEENTRY, IDirectDrawPalette **, IUnknown *) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateSurface(DDSURFACEDESC2_7 *, IDirectDrawSurface7 **, IUnknown *) = 0;
    virtual HRESULT STDMETHODCALLTYPE DuplicateSurface(IDirectDrawSurface7 *, IDirectDrawSurface7 **) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD, DDSURFACEDESC2_7 *, LPVOID, LPDDENUMMODESCALLBACK2_7) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD, DDSURFACEDESC2_7 *, LPVOID, LPDDENUMSURFACESCALLBACK7_7) = 0;
    virtual HRESULT STDMETHODCALLTYPE FlipToGDISurface(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCaps(DDCAPS7 *, DDCAPS7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDisplayMode(DDSURFACEDESC2_7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD, LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGDISurface(IDirectDrawSurface7 **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(LPBOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(GUID *) = 0;
    virtual HRESULT STDMETHODCALLTYPE RestoreDisplayMode(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD, DWORD, DWORD, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD, HANDLE) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAvailableVidMem(DDSCAPS2_7 *, LPDWORD, LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetSurfaceFromDC(HDC, IDirectDrawSurface7 **) = 0;
    virtual HRESULT STDMETHODCALLTYPE RestoreAllSurfaces(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE TestCooperativeLevel(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceIdentifier(DDDEVICEIDENTIFIER2_7 *, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE StartModeTest(LPSIZE, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE EvaluateMode(DWORD, DWORD *) = 0;
};

struct IDirect3DVertexBuffer7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Lock(DWORD, LPVOID *, LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE Unlock(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE ProcessVertices(DWORD, DWORD, DWORD, IDirect3DVertexBuffer7 *, DWORD, IDirect3DDevice7 *, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetVertexBufferDesc(D3DVERTEXBUFFERDESC7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Optimize(IDirect3DDevice7 *, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE ProcessVerticesStrided(DWORD, DWORD, DWORD, void *, DWORD, IDirect3DDevice7 *, DWORD) = 0;
};

struct IDirect3D7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE EnumDevices(LPD3DENUMDEVICESCALLBACK7_7, LPVOID) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateDevice(REFCLSID, IDirectDrawSurface7 *, IDirect3DDevice7 **) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateVertexBuffer(D3DVERTEXBUFFERDESC7 *, IDirect3DVertexBuffer7 **, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnumZBufferFormats(REFCLSID, LPD3DENUMPIXELFORMATSCALLBACK_7, LPVOID) = 0;
    virtual HRESULT STDMETHODCALLTYPE EvictManagedTextures(void) = 0;
};

struct IDirect3DDevice7 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetCaps(D3DDEVICEDESC7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE EnumTextureFormats(LPD3DENUMPIXELFORMATSCALLBACK_7, LPVOID) = 0;
    virtual HRESULT STDMETHODCALLTYPE BeginScene(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE EndScene(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D7 **) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetRenderTarget(IDirectDrawSurface7 *, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRenderTarget(IDirectDrawSurface7 **) = 0;
    virtual HRESULT STDMETHODCALLTYPE Clear(DWORD, D3DRECT *, DWORD, D3DCOLOR, float, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetTransform(DWORD, D3DMATRIX *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTransform(DWORD, D3DMATRIX *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetViewport(D3DVIEWPORT7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE MultiplyTransform(DWORD, D3DMATRIX *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetMaterial(void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMaterial(void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetLight(DWORD, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetLight(DWORD, void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetRenderState(DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRenderState(DWORD, LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE BeginStateBlock(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE EndStateBlock(LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE PreLoad(IDirectDrawSurface7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE, DWORD, LPVOID, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE, DWORD, LPVOID, DWORD, LPWORD, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetClipStatus(void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClipStatus(void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE DrawPrimitiveStrided(D3DPRIMITIVETYPE, DWORD, void *, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveStrided(D3DPRIMITIVETYPE, DWORD, void *, DWORD, LPWORD, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE DrawPrimitiveVB(D3DPRIMITIVETYPE, IDirect3DVertexBuffer7 *, DWORD, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveVB(D3DPRIMITIVETYPE, IDirect3DVertexBuffer7 *, DWORD, DWORD, LPWORD, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE ComputeSphereVisibility(void *, float *, DWORD, DWORD, LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTexture(DWORD, IDirectDrawSurface7 **) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetTexture(DWORD, IDirectDrawSurface7 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD, DWORD, LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD, DWORD, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE ValidateDevice(LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE ApplyStateBlock(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE CaptureStateBlock(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE DeleteStateBlock(DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateStateBlock(DWORD, LPDWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE Load(IDirectDrawSurface7 *, LPPOINT, IDirectDrawSurface7 *, LPRECT, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE LightEnable(DWORD, BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD, BOOL *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD, float *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD, float *) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetInfo(DWORD, LPVOID, DWORD) = 0;
};

#endif /* VAG_DDRAW7_MIN_H */
