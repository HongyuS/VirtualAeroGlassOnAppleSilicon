/* SPDX-License-Identifier: MIT */
/* Native XPDM DirectDraw HAL + AGP nonlocal heap + D3D DP2 HAL for vagdisp.dll.
 * Strict C89, zero CRT, win32k.sys kernel mode. */
#include <windows.h>
#include <winddi.h>
#include <ddrawi.h>
#include <initguid.h>
#include <ddrawint.h>
#include <d3dnthal.h>
#include <ntddvdeo.h>
#include "vagdisplaymode.h"
#include "vagkernelnpt.h"
#include "vagnptring.h"
#include "vagregistryhash.h"
#include "vag_triton_bridge.h"

#ifndef VAG_METAL_CLEAR
#define VAG_METAL_CLEAR 1
#endif
#ifndef VAG_METAL_DRAW
#define VAG_METAL_DRAW 1
#endif


typedef struct {
    HANDLE miniport; HDEV device; VIDEO_MODE_INFORMATION mode;
    HPALETTE palette; HSURF surface; VIDEO_MEMORY_INFORMATION memory;
    BOOL hardwarePointer;
    BOOL presentSync;
} VAG_PDEV_DD;

typedef struct {
    DWORD dwReserved;
    DWORD dwMagic;
    DWORD dwType;
    DWORD dwExpectedSize;
} VAG_GDI2;

/* d3dnthal.h supplies the NT callbacks; these are the XP GetDriverInfo2 wire values. */
#define VAG_GDI2_MAGIC 0xFFFFFFFFUL
#define VAG_DX9_DDI_VERSION 4
#define VAG_D3DCAPS8_SIZE 0xd4
#define VAG_D3DCAPS9_SIZE 0x130
#define VAG_D3DPRASTERCAPS_SCISSORTEST 0x01000000UL
#define VAG_D3DDEVCAPS2_STREAMOFFSET 0x00000001UL

/* D3D9 render state IDs mapped onto the Metal pipeline state cache. */
#define VAG_D3DRS_ZENABLE            7
#define VAG_D3DRS_FILLMODE           8
#define VAG_D3DRS_ZWRITEENABLE       14
#define VAG_D3DRS_ALPHATESTENABLE    15
#define VAG_D3DRS_SRCBLEND           19
#define VAG_D3DRS_DESTBLEND          20
#define VAG_D3DRS_CULLMODE           22
#define VAG_D3DRS_ZFUNC              23
#define VAG_D3DRS_ALPHAREF           24
#define VAG_D3DRS_ALPHAFUNC          25
#define VAG_D3DRS_ALPHABLENDENABLE   27
#define VAG_D3DRS_STENCILENABLE      52
#define VAG_D3DRS_STENCILFAIL        53
#define VAG_D3DRS_STENCILZFAIL       54
#define VAG_D3DRS_STENCILPASS        55
#define VAG_D3DRS_STENCILFUNC        56
#define VAG_D3DRS_STENCILREF         57
#define VAG_D3DRS_STENCILMASK        58
#define VAG_D3DRS_STENCILWRITEMASK   59
#define VAG_D3DRS_TEXTUREFACTOR      60
#define VAG_D3DRS_LIGHTING           137
#define VAG_D3DRS_AMBIENT            139
#define VAG_D3DRS_COLORVERTEX        141
#define VAG_D3DRS_CLIPPLANEENABLE    152
#define VAG_D3DRS_COLORWRITEENABLE   168
#define VAG_D3DRS_BLENDOP            171
#define VAG_D3DRS_SCISSORTESTENABLE  174
#define VAG_D3DRS_SLOPESCALEDEPTHBIAS 175
#define VAG_D3DRS_TWOSIDEDSTENCILMODE 185
#define VAG_D3DRS_CCW_STENCILFAIL    186
#define VAG_D3DRS_CCW_STENCILZFAIL   187
#define VAG_D3DRS_CCW_STENCILPASS    188
#define VAG_D3DRS_CCW_STENCILFUNC    189
#define VAG_D3DRS_BLENDFACTOR        193
#define VAG_D3DRS_DEPTHBIAS          195
#define VAG_D3DRS_SEPARATEALPHABLEND 206
#define VAG_D3DRS_SRCBLENDALPHA      207
#define VAG_D3DRS_DESTBLENDALPHA     208
#define VAG_D3DRS_BLENDOPALPHA       209

/* D3D9 texture stage state IDs (d3dhal.h D3DTSS_TEXTUREMAP = 0). */
/* ps_2_0 has 16 sampler slots, independent of the 8 fixed-function stages. */
#define VAG_PS_SAMPLERS 16UL
#define VAG_VS_SAMPLERS 4UL
#define VAG_D3DVERTEXTEXTURESAMPLER0 257UL
#define VAG_TSS_TEXTUREMAP           0
#define VAG_TSS_COLOROP              1
#define VAG_TSS_COLORARG1            2
#define VAG_TSS_COLORARG2            3
#define VAG_TSS_ALPHAOP              4
#define VAG_TSS_ALPHAARG1            5
#define VAG_TSS_ALPHAARG2            6
#define VAG_TSS_BUMPENVMAT00         7
#define VAG_TSS_BUMPENVMAT11         10
#define VAG_TSS_TEXCOORDINDEX        11
#define VAG_TSS_ADDRESSU             13
#define VAG_TSS_ADDRESSV             14
#define VAG_TSS_BORDERCOLOR          15
#define VAG_TSS_MAGFILTER            16
#define VAG_TSS_MINFILTER            17
#define VAG_TSS_MIPFILTER            18
#define VAG_TSS_MAXANISOTROPY        21
#define VAG_TSS_BUMPENVLSCALE        22
#define VAG_TSS_BUMPENVLOFFSET       23
#define VAG_TSS_TEXTURETRANSFORMFLAGS 24
#define VAG_TSS_CONSTANT             32
#define VAG_TSS_STATE_COUNT          33

#define VAG_D3DTOP_DISABLE           1
#define VAG_D3DTOP_SELECTARG1        2
#define VAG_D3DTOP_SELECTARG2        3
#define VAG_D3DTOP_MODULATE          4
#define VAG_D3DTOP_MODULATE2X        5
#define VAG_D3DTOP_MODULATE4X        6
#define VAG_D3DTOP_ADD               7
#define VAG_D3DTOP_ADDSIGNED         8
#define VAG_D3DTOP_ADDSIGNED2X       9
#define VAG_D3DTOP_SUBTRACT          10
#define VAG_D3DTOP_ADDSMOOTH         11
#define VAG_D3DTOP_BLENDDIFFUSEALPHA 12
#define VAG_D3DTOP_BLENDTEXTUREALPHA 13
#define VAG_D3DTOP_BLENDFACTORALPHA  14
#define VAG_D3DTOP_BLENDTEXTUREALPHAPM 15
#define VAG_D3DTOP_BLENDCURRENTALPHA 16
#define VAG_D3DTOP_PREMODULATE       17
#define VAG_D3DTOP_MODULATEALPHA_ADDCOLOR    18
#define VAG_D3DTOP_MODULATECOLOR_ADDALPHA    19
#define VAG_D3DTOP_MODULATEINVALPHA_ADDCOLOR 20
#define VAG_D3DTOP_MODULATEINVCOLOR_ADDALPHA 21
#define VAG_D3DTOP_DOTPRODUCT3       24
#define VAG_D3DTOP_MULTIPLYADD       25
#define VAG_D3DTOP_LERP              26
#define VAG_D3DTA_SELECTMASK         0x0FUL
#define VAG_D3DTA_DIFFUSE            0x00UL
#define VAG_D3DTA_CURRENT            0x01UL
#define VAG_D3DTA_TEXTURE            0x02UL
#define VAG_D3DTA_TFACTOR            0x03UL
#define VAG_D3DTA_SPECULAR           0x04UL
#define VAG_D3DTA_TEMP               0x05UL
#define VAG_D3DTA_CONSTANT           0x06UL
#define VAG_D3DTA_COMPLEMENT         0x10UL
#define VAG_D3DTA_ALPHAREPLICATE     0x20UL

#define VAG_MAX_SBLOCKS              32UL
#define VAG_MAX_SB_OPS               128UL
#define VAG_SB_OP_RS                 1UL
#define VAG_SB_OP_TSS                2UL
#define VAG_SB_OP_VS8                3UL
#define VAG_SB_OP_PS                 4UL
#define VAG_SB_OP_XFORM              5UL

typedef struct {
    UCHAR kind;
    UCHAR stage;
    USHORT state;
    DWORD value;
} VAG_SB_ITEM;

typedef struct {
    BOOL used;
    DWORD handle;
    ULONG count;
    VAG_SB_ITEM items[VAG_MAX_SB_OPS];
    BOOL hasXform[3];
    DWORD xform[3][16];
} VAG_STATEBLOCK;

#define VAG_MAX_FF_TSS_CACHE         16UL
typedef struct {
    BOOL used;
    ULONG k0, k1, k2, k3;
    ULONGLONG psId;
    ULONG lastUse;
} VAG_FF_TSS_ENTRY;
#define VAG_MAX_FF_LIT_CACHE         16UL
typedef struct {
    BOOL used;
    ULONG k0, k1, k2;
    ULONGLONG vsId;
    ULONGLONG ilId;
    ULONG lastUse;
} VAG_FF_LIT_ENTRY;

/* D3D9 FVF bits used to locate COLOR and TEXCOORD0 in TLVERTEX streams. */
#define VAG_FVF_POSITION_MASK        0x000EUL
#define VAG_FVF_XYZ                  0x0002UL
#define VAG_FVF_XYZRHW               0x0004UL
#define VAG_FVF_DIFFUSE              0x0040UL
#define VAG_FVF_SPECULAR             0x0080UL
#define VAG_FVF_TEXCOUNT_MASK        0x0F00UL
#define VAG_FVF_TEXCOUNT_SHIFT       8UL

#ifndef DDLOCK_READONLY
#define DDLOCK_READONLY 0x00000010UL
#endif

enum {
    VAG_GDI2_GETD3DCAPS8 = 0x01,
    VAG_GDI2_GETFORMATCOUNT = 0x02,
    VAG_GDI2_GETFORMAT = 0x03,
    VAG_GDI2_DXVERSION = 0x04,
    VAG_GDI2_GETD3DCAPS9 = 0x10,
    VAG_GDI2_GETEXTENDEDMODECOUNT = 0x11,
    VAG_GDI2_GETADAPTERGROUP = 0x13,
    VAG_GDI2_GETD3DQUERYCOUNT = 0x21,
    VAG_GDI2_GETD3DQUERY = 0x22,
    VAG_GDI2_GETDDIVERSION = 0x23
};

#define VAG_D3DQUERY_EVENT     8UL
#define VAG_D3DISSUE_END       1UL
#define VAG_MAX_EVENT_QUERIES  1024UL

typedef struct _VAG_EVENT_QUERY {
    struct _VAG_EVENT_QUERY *next;
    DWORD runtimeId;
    ULONGLONG hostId;
    BOOL pending;
} VAG_EVENT_QUERY;

#ifndef D3DHAL3_CB32_DRAWPRIMITIVES2
#define D3DHAL3_CB32_VALIDATETEXTURESTAGESTATE 0x00000004UL
#define D3DHAL3_CB32_DRAWPRIMITIVES2 0x00000008UL
#endif


/* Direct3D format IDs used by the GetDriverInfo2 format list. */
static const DWORD g_d3dFormats[] = {
    22,         /* X8R8G8B8 */
    21,         /* A8R8G8B8 */
    23,         /* R5G6B5 */
    75,         /* D24S8 */
    77,         /* D24X8 */
    80,         /* D16 */
    25,         /* A1R5G5B5 */
    26,         /* A4R4G4B4 */
    28,         /* A8 */
    34,         /* G16R16 */
    36,         /* A16B16G16R16 */
    50,         /* L8 */
    51,         /* A8L8 */
    60,         /* V8U8 */
    63,         /* Q8W8V8U8 */
    81,         /* L16 */
    111,        /* R16F */
    112,        /* G16R16F */
    113,        /* A16B16G16R16F */
    114,        /* R32F */
    115,        /* G32R32F */
    116,        /* A32B32G32R32F */
    0x31545844, /* DXT1 */
    0x33545844, /* DXT3 */
    0x35545844  /* DXT5 */
};

static PVOID g_parseUnknown = NULL;


/* ---- Surface handle table (keyed by lpDDLcl + dwSurfaceHandle) ---- */
#define VAG_MAX_SURFACES VAG_HASH_SLOTS
#define VAG_MAX_LIGHTS   64
#define VAG_MAX_D3D_CTX  16
#define VAG_MAX_SHADERS      256
#define VAG_INITIAL_VS_DECLS 128UL
#define VAG_MAX_VS_DECLS     2048UL /* 544 KiB/context, 8.5 MiB at 16 contexts */
#define VAG_MAX_DECL_ELEMS   32
#define VAG_PS_CONST_F       224
#define VAG_VS_CONST_F       256
#define VAG_SHADER_CONST_I   16
#define VAG_SHADER_CONST_B   16

static const ULONG g_floatCbRegisters[] = { 8, 16, 32, 64, 128 };
#define VAG_FLOAT_CB_FULL (sizeof(g_floatCbRegisters) / sizeof(g_floatCbRegisters[0]))

typedef struct {
    ULONGLONG ids[VAG_FLOAT_CB_FULL + 1];
    ULONG validMask;
} VAG_FLOAT_CBS;

typedef struct {
    WORD stream;
    WORD offset;
    BYTE type;
    BYTE method;
    BYTE usage;
    BYTE usageIndex;
} VAG_VTXELEM;

#define VAG_PS_VAR_CAP 256UL
#define VAG_VS_VAR_CAP 256UL
#define VAG_IL_VAR_CAP 512UL

typedef struct {
    BOOL      used;
    DWORD     handle;
    ULONG     gen;
    UCHAR     alphaFunc;
    UCHAR     fp16Rt;
    ULONG     boundTexMask;
    ULONG     opaqueTexMask;
    ULONG     texDimMask;
    ULONGLONG nptPsId;
    ULONG     usesTexMask;
    ULONG     maxConstF;
    USHORT    psInMask;
    ULONG     lastUse;
} VAG_PS_VAR;

typedef struct {
    BOOL      used;
    DWORD     handle;
    ULONG     gen;
    USHORT    wantMask;
    ULONG     clipPlaneMask;
    UCHAR     inputCompType[16];
    ULONGLONG nptVsId;
    PVOID     sigDxbc;
    ULONG     sigBytes;
    ULONG     maxConstF;
    ULONG     inMask;
    ULONG     usesTexMask;
    UCHAR     inUsage[16];
    UCHAR     inUsageIdx[16];
    ULONG     lastUse;
} VAG_VS_VAR;

typedef struct {
    BOOL      used;
    ULONGLONG vsId;
    DWORD     vsHandle;
    ULONG     vsGen;
    USHORT    wantMask;
    ULONG     clipPlaneMask;
    ULONG     usesTexMask;
    ULONG     maxConstF;
    DWORD     declHandle;
    ULONG     declGen;
    ULONGLONG nptIlId;
    ULONG     lastUse;
} VAG_IL_VAR;

typedef struct {
    BOOL  active;
    DWORD handle;
    ULONG gen;
    UINT  codeBytes;
    UINT *tokens;
    PVOID parsed;      /* optional parsed shader handle (Triton), owned */
    ULONGLONG nptPsId; /* cached Neptune D3D11 pixel shader object ID */
    ULONGLONG nptVsId; /* cached Neptune D3D11 vertex shader object ID */
    ULONGLONG nptIlId; /* cached Neptune D3D11 input layout for VS+decl */
    DWORD cachedDeclHandle;
    USHORT psInMask;
    USHORT compiledPsInMask;
    UCHAR  compiledAlphaFunc;
    ULONG compiledBoundTexMask;
    ULONG compiledOpaqueTexMask;
    ULONG compiledTexDimMask;
    ULONG usesTexMask;
    ULONG maxConstF;
} VAG_SHADER_BLOB;

typedef struct {
    BOOL  active;
    DWORD handle;
    ULONG gen;
    DWORD count;
    VAG_VTXELEM elems[VAG_MAX_DECL_ELEMS];
} VAG_VS_DECL_BLOB;

typedef struct {
    BOOL active;
    HANDLE ownerProcess;
    PDD_DIRECTDRAW_LOCAL ddlcl;
    DWORD handle;
    DD_SURFACE_LOCAL *lcl;
    DD_SURFACE_GLOBAL *gbl;
    ULONG width;
    ULONG height;
    ULONG depth;
    LONG pitch;
    ULONG bpp;
    DWORD ddsCaps;
    FLATPTR fpVidMem; /* raw DD value, including zero and allocation sentinels */
    PUCHAR scanout;
    VAG_PDEV_DD *pdev; /* identity only, never dereference a stored PDEV */
    ULONG encoding;
    DWORD caps2;
    DWORD faceHandle[5]; /* attached level-zero faces -X through -Z */
    ULONG faceGen[5];
    DWORD cubeRootHandle;
    ULONG cubeRootGen;
    UCHAR cubeFaceIdx;
    ULONG bc; /* DXGI BC1/2/3 or zero */
    ULONG dxgiFmt; /* resolved DXGI format or zero */
    SHORT bufCacheIdx; /* MRU hint into r->bufCache */
    SHORT texCacheIdx; /* MRU hint into r->texCache */
    BOOL  everUsedAsRt; /* TRUE once bound as a render target */
    ULONG bufBytes; /* byte size for DDSCAPS_EXECUTEBUFFER */
    BOOL  locked;   /* non-readonly Lock held (e.g. d3d9 DrawPrimitiveUP ring) */
    BOOL  everUnlocked; /* completed a non-readonly Lock->Unlock cycle */
    BOOL  frontAliasLocked;
    BOOL  frontAliasWrite;
    FLATPTR frontAliasBacking;
    RECT  frontAliasRect;
    ULONG neptuneResId;
    ULONG gen;          /* unique generation id for Metal texture cache */
    ULONG version;      /* bumped whenever CPU-visible content changes */
    PUCHAR mipData; /* packed copied lower levels, owned with this surface */
    ULONG mipCount, mipVersion, mipBytes;
} VAG_SURF_ENTRY;

typedef struct {
    DWORD declHandle;
    USHORT slotMask;
    ULONG extraKey;
    ULONGLONG vsId;
    ULONGLONG ilId;
} VAG_FF_VS_ENTRY;

typedef struct {
    USHORT slotMask;
    ULONG  uvOff;
    ULONG  colOff;
    ULONGLONG vsId;
    ULONGLONG ilId;
} VAG_FF_COMPACT_ENTRY;

#define VAG_MAX_FF_VS_CACHE 8UL

#define VAG_MAX_CUBE_RTS 8UL
typedef struct {
    BOOL      used;
    DWORD     rootHandle;
    ULONG     rootGen;
    ULONG     size;
    ULONG     dxgiFmt;
    ULONGLONG texId;
    ULONGLONG srvId;
    ULONGLONG rtvId[6];
} VAG_CUBE_RT;

typedef struct {
    BOOL active;
    HANDLE ownerProcess;
    ULONG_PTR token;
    PDD_DIRECTDRAW_LOCAL ddlcl;
    VAG_PDEV_DD *pdev;
    DWORD rtHandle;
    DWORD dsHandle;
    ULONG vpX, vpY, vpW, vpH;
    DWORD rs[256];
    DWORD tss[VAG_PS_SAMPLERS][VAG_TSS_STATE_COUNT];
    DWORD vsTss[VAG_VS_SAMPLERS][32];
    DWORD vbHandle;
    DWORD vbOffset;
    DWORD vbStride;
    DWORD vbHandles[16];
    DWORD vbOffsets[16];
    DWORD vbStrides[16];
    DWORD ibHandle;
    DWORD ibStride;     /* index size in bytes: 2 or 4 */
    DWORD fvf;
    VAG_TR_TRANSFORMS transforms;
    DWORD clipPlanes[6][4];
    BOOL vsMiscDirty;
    DWORD vsMiscLast[32];
    BOOL vsMiscValid;
    RECT scissor;
    BOOL scissorValid;
    ULONG neptuneCtxId;
    HANDLE miniport;
    VAG_NPT_RING nptRing;

    /* Programmable pipeline state (DX9 DDI) */
    VAG_SHADER_BLOB psShaders[VAG_MAX_SHADERS];
    VAG_SHADER_BLOB vsFuncs[VAG_MAX_SHADERS];
    VAG_SHADER_BLOB synPsBlobs[3]; /* synthetic ps_2_0 for VS + NULL PS */
    VAG_VS_DECL_BLOB *vsDecls; /* owner-scoped, lazy bounded storage */
    ULONG vsDeclCap;
    DWORD curPsHandle;
    DWORD curVsFuncHandle;
    DWORD curVsDeclHandle;
    BOOL hasVs8;
    DWORD vsConstF[VAG_VS_CONST_F][4];
    DWORD vsConstI[VAG_SHADER_CONST_I][4];
    DWORD vsConstB[VAG_SHADER_CONST_B];
    DWORD psConstF[VAG_PS_CONST_F][4];
    DWORD psConstI[VAG_SHADER_CONST_I][4];
    DWORD psConstB[VAG_SHADER_CONST_B];
    ULONGLONG sm2VsId;
    ULONGLONG sm2IlId;
    ULONGLONG sm2VbId;
    VAG_FLOAT_CBS sm2PsFloatCbs;
    VAG_FLOAT_CBS sm2VsFloatCbs;
    ULONGLONG sm2VsCb1Id;
    ULONGLONG sm2PsCb1Id;
    ULONGLONG sm2VsCb2Id;
    ULONGLONG sm2PsCb2Id;
    ULONGLONG sm2HwVbId;
    ULONGLONG legacyStreamIbId;
    ULONGLONG ffVsCbId;
    BOOL ffVsCbValid;
    DWORD ffVsLastWvp[16];
    VAG_FF_VS_ENTRY ffVsCache[VAG_MAX_FF_VS_CACHE];
    ULONG ffVsNext;
    VAG_FF_COMPACT_ENTRY ffCompactCache[VAG_MAX_FF_VS_CACHE];
    ULONG ffCompactNext;
    BOOL psConstIBDirty;
    BOOL psMiscDirty;
    BOOL vsConstIBDirty;
    ULONG sm2PendingDraws;
    /* Reusable per-context scratch buffers (avoid per-draw EngAllocMem). */
    UCHAR *ffVertsBuf;
    ULONG  ffVertsCap;
    UCHAR *legacyIdxScratch;
    ULONG legacyIdxCap;
    UCHAR *streamRawBuf;
    ULONG  streamRawCap;
    UCHAR *swvpConvBuf;
    ULONG  swvpConvCap;
    UCHAR *swvpRawBuf;
    ULONG  swvpRawCap;
    /* Dynamic multi-variant shader & input-layout caches */
    VAG_PS_VAR *psVars;
    VAG_VS_VAR *vsVars;
    VAG_IL_VAR *ilVars;
    ULONG nextShaderGen;
    ULONG nextDeclGen;
    ULONG varClock;
    ULONG lastPsVarIdx;
    ULONG lastIlVarIdx;
    ULONG lastPsBlobIdx;
    VAG_CUBE_RT cubeRts[VAG_MAX_CUBE_RTS];
    ULONG lastVsBlobIdx;
    ULONG lastDeclBlobIdx;
    ULONG rsGen;
    ULONG legacyBlendMode; /* pre-DX6 texture map blend, zero for explicit stage state */
    BOOL legacyTextureOverride;
    ULONG legacySamplerMask, legacyAddressU, legacyAddressV;
    /* Stateblocks (D3D8 STATESET) & dynamic FF-TSS PS cache */
    VAG_STATEBLOCK *sblocks;
    DWORD recordingSbHandle;
    VAG_FF_TSS_ENTRY ffTssCache[VAG_MAX_FF_TSS_CACHE];
    ULONG ffTssClock;
    ULONGLONG ffTssCbId;
    DWORD ffTssLastTf;
    DWORD ffTssLastConstants[3];
    BOOL ffTssCbValid;
    ULONGLONG ffTssAlphaCbId;
    DWORD ffTssLastAlphaRef;
    BOOL ffTssAlphaCbValid;
    /* FF lighting + texgen/texXform (rev 0x11436) */
    VAG_TR_MATERIAL material;
    BOOL hasMaterial;
    VAG_TR_LIGHT lights[VAG_MAX_LIGHTS];
    DWORD lightIds[VAG_MAX_LIGHTS];
    BOOL lightIdUsed[VAG_MAX_LIGHTS];
    BOOL hasAnyLight;
    DWORD texXforms[3][16];
    BOOL texXformValid[3];
    ULONGLONG ffLitCbId;
    BOOL ffLitCbValid;
    ULONGLONG ffTexXfCbId;
    BOOL ffTexXfCbValid;
    VAG_FF_LIT_ENTRY ffLitCache[VAG_MAX_FF_LIT_CACHE];
    ULONG ffLitClock;
    VAG_EVENT_QUERY *eventQueries;
    ULONG eventQueryCount;
    ULONG pendingEventQueries;
} VAG_D3D_CTX;

static BOOL VagNptCall(HANDLE miniport, VAG_NPT_REQ *req)
{
    DWORD returned = 0;
    if (!miniport || !req) return FALSE;
    return EngDeviceIoControl(miniport, VAG_NPT_VIDEO_IOCTL,
                              req, sizeof(*req),
                              req, sizeof(*req),
                              &returned) == 0;
}

static VAG_SURF_ENTRY g_surfaces[VAG_MAX_SURFACES];
/* Cumulative across processes, so a separate probe can inspect a crashed run. */
typedef struct {
    ULONG flip, primaryBlt, presentFail, readOk, readFail, grow, targetFail;
    ULONG sm2Ok, sm2Fallback, lastStep, unknown, lastOp, textureMiss, shaderFail;
} VAG_STATS;
static VAG_STATS g_stats;
/* Keep the original 14-word escape ABI. No kernel or process addresses. */
typedef struct {
    ULONG revision, zeroFlip, flipRead, flipIdle, flipAlias, noRt;
    ULONG badPtr, rawLow, handle, caps, w, h, pitch, mapping;
    ULONG attached, sysDrop, owned, ownedKiB, peakKiB, allocFail;
    ULONG tokens, ctxLive, destroyFail, shaderReleases, liveSurfaces;
} VAG_DETAIL;
static VAG_DETAIL g_detail = { 0x1145AUL };
ULONG g_snapEx[32] = {0};
ULONG g_ffSkip[8] = {0};
ULONG g_hudDiag[8] = {0};
ULONG g_bltDiag[16] = {0};
typedef struct _VAG_DP2_DIAG {
    ULONG opCount[256];
    ULONG unknownCount[256];
    ULONG skippedCount[256];
    ULONG firstBadOp;
    ULONG firstBadOffset;
    ULONG remainingBytes;
    ULONG lastFvf;
    ULONG vertexSize;
    ULONG vertexLength;
    ULONG vertexFlags;
    ULONG vs8Create;
    ULONG vs8Set;
    ULONG vs8Delete;
    ULONG fvfSet;
    ULONG sm1CompileOk;
    ULONG sm1CompileFail;
    ULONG sm1UnhandledOp;
    ULONG legacyDraw;
    ULONG legacyIndexed;
    ULONG legacyImm;
    ULONG lightData;
    ULONG lightEnable;
    ULONG lightDisable;
    ULONG colorKeySrc;
    ULONG colorKeyDst;
    ULONG colorKeyOverride;
    ULONG texMissingFmt;
    ULONG tciGenCount;
    ULONG litNoColorCount;
    ULONG tfBlackCount;
    ULONG stage2Used;
    ULONG multiTexDraw;
    ULONG hasSpecCount;
    ULONG tssTexXformCount;
    ULONG stage0OpMask;
    ULONG stage1OpMask;
    ULONG stage2OpMask;
    ULONG texMissingSurf;
    ULONG s1AddSig;
    ULONG s1AddNoTexCount;
    ULONG s2Sig;
    ULONG tciGenSig0;
    ULONG tciGenSig1;
    ULONG fvfPsDraw;
    ULONG ddBltCalls;
    ULONG ddBltReject;
    ULONG ddBltFlags;
    ULONG ddBltRop;
    ULONG ddBltSrcFp;
    ULONG ddBltDstFp;
    ULONG ddBltSrcPitch;
    ULONG ddBltDstPitch;
    ULONG ddBltSrcCaps;
    ULONG ddBltDstCaps;
    ULONG ddSetCkCalls;
    ULONG litDraws;
    ULONG litWithColor;
    ULONG litLightMask;
    ULONG litLightTypes;
    ULONG litAmbArgb;
    ULONG litMatDiff0;
    ULONG litMatAmb0;
    ULONG litMatEmi0;
    ULONG litLt0Diff0;
    ULONG litLt0DirX;
    ULONG litLt0PosX;
    ULONG ps1Draw;
    ULONG ps1Tok0;
    ULONG ps1Tok1;
    ULONG ps1Tok2;
    ULONG ps1Tok3;
    ULONG ps1TexMask;
    ULONG ps1Fmt0;
    ULONG ps1Fmt1;
    ULONG s0AddCount;
    ULONG s0AddSig;
    ULONG s0AddBlend;
    ULONG s0AddFmt;
    /* rev 0x1143A: targeted visual polish diagnostics */
    ULONG tci0Hit;
    ULONG tci0Ops;     /* op0 | a10<<8 | a20<<16 | op1<<24 */
    ULONG tci0TtfFmt;  /* ttf0 | (tex0Fmt<<16) | (hasNorm<<28) | (hasCol<<29) */
    ULONG tci0TexPx0;
    ULONG tci1Hit;
    ULONG tci1Ops;     /* op0 | op1<<8 | a11<<16 | a21<<24 */
    ULONG tci1TtfFmt;  /* ttf1 | (tex0Fmt<<16) | (tex1Fmt<<24) */
    ULONG tci1TexPx0;
    ULONG magHit;
    ULONG magKind;     /* 1=tex0, 2=vtx, 3=tf, 4=mat */
    ULONG magFmtEnc;   /* dxgi | enc<<16 | bpp<<24 */
    ULONG magPx0;
    ULONG magOps;      /* op0 | a10<<8 | a20<<16 | alphaBlend<<24 */
    ULONG magVtxC;
    ULONG magBlend;    /* src | dst<<8 | op<<16 | fogEn<<24 */
    ULONG magFlags;    /* rs[TEXTUREFACTOR] or last non-zero fvf */
} VAG_DP2_DIAG;
static VAG_DP2_DIAG g_dp2Diag;
ULONG VagGetDp2Diag(PVOID out, ULONG bytes, PVOID inBuf, ULONG inBytes);

typedef enum {
    VAG_READ_FLIP_DIRECT, VAG_READ_FLIP_BACKED, VAG_READ_CUBE, VAG_READ_TEX2D,
    VAG_READ_LOCK, VAG_READ_BLT, VAG_READ_EVICT, VAG_READ_DESTROY,
    VAG_READ_FALLBACK, VAG_COPY_FLIP, VAG_UPLOAD_PS_FLOAT, VAG_UPLOAD_VS_FLOAT,
    VAG_COPY_CUBE_GPU, VAG_TRANSFER_COUNT
} VAG_TRANSFER_KIND;

typedef struct {
    ULONGLONG count;
    ULONGLONG bytes;
    ULONGLONG ticks;
} VAG_TRANSFER_STATS;

static VAG_TRANSFER_STATS g_transfers[VAG_TRANSFER_COUNT];

static VOID VagRecordTransfer(VAG_TRANSFER_KIND kind, ULONGLONG bytes, LONGLONG start)
{
    VAG_TRANSFER_STATS *stats = &g_transfers[kind];
    if (g_timeTransfers) {
        LONGLONG end;
        EngQueryPerformanceCounter(&end);
        if (end > start) stats->ticks += (ULONGLONG)(end - start);
    }
    ++stats->count;
    stats->bytes += bytes;
}

static VOID ZeroBytes(PVOID buf, SIZE_T len);
static VOID CopyBytesDD(PVOID dst, const VOID *src, SIZE_T len);


#ifdef VAG_XP_LAB_ESCAPES
ULONG VagGetPerf(PVOID out, ULONG bytes, PVOID inBuf, ULONG inBytes)
{
    if (inBuf && inBytes >= 3UL &&
        ((const UCHAR *)inBuf)[0] == 'R' &&
        ((const UCHAR *)inBuf)[1] == 'S' &&
        ((const UCHAR *)inBuf)[2] == 'T') {
        ZeroBytes(&g_perf, sizeof(g_perf));
        ZeroBytes(&g_perf2, sizeof(g_perf2));
        ZeroBytes(g_snapEx, sizeof(g_snapEx));
        ZeroBytes(g_ffSkip, sizeof(g_ffSkip));
        ZeroBytes(g_hudDiag, sizeof(g_hudDiag));
        ZeroBytes(g_bltDiag, sizeof(g_bltDiag));
        ZeroBytes(&g_dp2Diag, sizeof(g_dp2Diag));
        ZeroBytes(g_transfers, sizeof(g_transfers));
        ZeroBytes(g_waits, sizeof(g_waits));
        ZeroBytes(&g_cacheStats, sizeof(g_cacheStats));
        g_timeTransfers = TRUE;
        return 1;
    }
    if (!out || bytes < sizeof(g_perf)) return 0;
    CopyBytesDD(out, &g_perf, sizeof(g_perf));
    return 1;
}

ULONG VagGetPerf2(PVOID out, ULONG bytes)
{
    if (!out || bytes < sizeof(g_perf2)) return 0;
    CopyBytesDD(out, &g_perf2, sizeof(g_perf2));
    return 1;
}

ULONG VagGetDp2Diag(PVOID out, ULONG bytes, PVOID inBuf, ULONG inBytes)
{
    if (inBuf && inBytes >= 3UL &&
        ((const UCHAR *)inBuf)[0] == 'R' &&
        ((const UCHAR *)inBuf)[1] == 'S' &&
        ((const UCHAR *)inBuf)[2] == 'T') {
        ZeroBytes(&g_dp2Diag, sizeof(g_dp2Diag));
        return 1;
    }
    if (!out || bytes < sizeof(g_dp2Diag)) return 0;
    CopyBytesDD(out, &g_dp2Diag, sizeof(g_dp2Diag));
    return 1;
}

ULONG VagGetTransferStats(PVOID out, ULONG bytes)
{
    LONGLONG frequency;
    if (!out || bytes < sizeof(frequency) + sizeof(g_transfers)) return 0;
    EngQueryPerformanceFrequency(&frequency);
    CopyBytesDD(out, &frequency, sizeof(frequency));
    CopyBytesDD((PUCHAR)out + sizeof(frequency), g_transfers, sizeof(g_transfers));
    return 1;
}

ULONG VagGetWaitStats(PVOID out, ULONG bytes)
{
    LONGLONG frequency;
    ULONG need = sizeof(frequency) + sizeof(g_optFlags) + sizeof(g_cacheStats) + sizeof(g_waits);
    PUCHAR dst;
    if (!out || bytes < need) return 0;
    EngQueryPerformanceFrequency(&frequency);
    dst = (PUCHAR)out;
    CopyBytesDD(dst, &frequency, sizeof(frequency));
    dst += sizeof(frequency);
    CopyBytesDD(dst, &g_optFlags, sizeof(g_optFlags));
    dst += sizeof(g_optFlags);
    CopyBytesDD(dst, &g_cacheStats, sizeof(g_cacheStats));
    dst += sizeof(g_cacheStats);
    CopyBytesDD(dst, g_waits, sizeof(g_waits));
    return 1;
}

ULONG VagSetOptFlags(PVOID out, ULONG outBytes, PVOID inBuf, ULONG inBytes)
{
    if (inBuf && inBytes >= sizeof(ULONG)) {
        g_optFlags = *(const ULONG *)inBuf;
    }
    if (out && outBytes >= sizeof(ULONG)) {
        *(ULONG *)out = g_optFlags;
    }
    return 1;
}

#endif /* VAG_XP_LAB_ESCAPES */

ULONG VagGetStats(PVOID out, ULONG bytes)
{
    if (!out || bytes < sizeof(g_stats)) return 0;
    CopyBytesDD(out, &g_stats, sizeof(g_stats));
    if (bytes >= sizeof(g_stats) + sizeof(g_detail))
        CopyBytesDD((PUCHAR)out + sizeof(g_stats), &g_detail, sizeof(g_detail));
    return 1;
}

static VAG_D3D_CTX g_contexts[VAG_MAX_D3D_CTX];
/* Short metadata lock, not held across GPU submission, process-memory
 * access, or runtime callbacks. Slot reservations survive initialization
 * and retirement; an unpublished slot is not reusable until cleanup ends. */
static HSEMAPHORE g_registryLock;
static BOOL g_surfaceReserved[VAG_MAX_SURFACES];
static BOOL g_contextReserved[VAG_MAX_D3D_CTX];
static ULONG g_nextContextGen = 1UL;
#define VAG_PRIVATE_MIP_MAX (16UL * 1024UL * 1024UL)
#define VAG_PRIVATE_MIP_BUDGET (32UL * 1024UL * 1024UL)
static ULONG g_privateMipBytes;
#define VAG_SURFACE_ALLOC_MAX (128UL * 1024UL * 1024UL)
#define VAG_SURFACE_ALLOC_BUDGET (512UL * 1024UL * 1024UL)
static ULONG g_surfaceAllocBytes;
static ULONG g_driverPoolTotal;

/* An owner-scope lease serializes registry users in the application's
 * process, including distinct DDLcl objects that may alias a virtual address.
 * It pins all live slots of that owner for this callback's duration. Other
 * owner stripes do not wait behind its host I/O. No registry lock while
 * waiting for a scope or issuing transport commands. */
#define VAG_OWNER_STRIPES VAG_HASH_STRIPES
static VAG_REGISTRY_HASH g_surfHash;
static HSEMAPHORE g_ownerScopes[VAG_OWNER_STRIPES];
static HANDLE g_scopeThread[VAG_OWNER_STRIPES]; /* metadata lock protected */
static HANDLE g_scopeOwner[VAG_OWNER_STRIPES]; /* exact owner while scope is held */
static ULONGLONG g_scopeEpoch[VAG_OWNER_STRIPES];
static ULONG g_scopeReentry, g_scopeParserChanged, g_scopeRundownReentry;
#ifdef VAG_XP_LAB_ESCAPES
/* Optional profiling enabled by the existing lab timing switch only.
 * Read before and after a quiescent workload, subtract to get a delta. */
typedef struct {
    ULONGLONG scopeEntries, scopeWaitTicks, lookups, fastLookups, lookupTicks;
    ULONGLONG userCopies, userCopyBytes, userCopyTicks;
} VAG_REGISTRY_PROFILE;
static VAG_REGISTRY_PROFILE g_registryProfile[VAG_OWNER_STRIPES];
static LONGLONG VagRegistryProfileStart(VOID)
{
    LONGLONG start=0;
    if (g_timeTransfers) EngQueryPerformanceCounter(&start);
    return start;
}
static ULONGLONG VagRegistryProfileElapsed(LONGLONG start)
{
    LONGLONG end;
    if (!start) return 0;
    EngQueryPerformanceCounter(&end);
    return end > start ? (ULONGLONG)(end-start) : 0ULL;
}
#endif


static ULONG VagOwnerStripe(HANDLE owner)
{
    return VagHashStripe((ULONG)(ULONG_PTR)owner);
}

static HSEMAPHORE VagEnterStripe(ULONG stripe, HANDLE owner)
{
    ULONG i;
    HANDLE thread = EngGetCurrentThreadId();
    HSEMAPHORE h = g_ownerScopes[stripe];
#ifdef VAG_XP_LAB_ESCAPES
    LONGLONG start;
#endif
    if (!h) return NULL;
    EngAcquireSemaphore(g_registryLock);
    for (i=0; i<VAG_OWNER_STRIPES; ++i) {
        if (g_scopeThread[i] == thread) {
            ++g_scopeReentry;
            EngReleaseSemaphore(g_registryLock);
            return NULL; /* no nested scopes, even for another process */
        }
    }
    EngReleaseSemaphore(g_registryLock);
#ifdef VAG_XP_LAB_ESCAPES
    start=VagRegistryProfileStart();
#endif
    EngAcquireSemaphore(h);
#ifdef VAG_XP_LAB_ESCAPES
    if (start) {
        ++g_registryProfile[stripe].scopeEntries;
        g_registryProfile[stripe].scopeWaitTicks += VagRegistryProfileElapsed(start);
    }
#endif
    EngAcquireSemaphore(g_registryLock);
    g_scopeThread[stripe] = thread;
    g_scopeOwner[stripe] = owner;
    ++g_scopeEpoch[stripe];
    EngReleaseSemaphore(g_registryLock);
    return h;
}

static HSEMAPHORE VagEnterOwner(HANDLE owner)
{
    return VagEnterStripe(VagOwnerStripe(owner),owner);
}

static VOID VagLeaveOwner(HSEMAPHORE h)
{
    ULONG i;
    HANDLE thread = EngGetCurrentThreadId();
    EngAcquireSemaphore(g_registryLock);
    for (i=0; i<VAG_OWNER_STRIPES; ++i) {
        if (g_ownerScopes[i] == h && g_scopeThread[i] == thread) {
            g_scopeThread[i] = NULL;
            g_scopeOwner[i] = NULL;
            EngReleaseSemaphore(g_registryLock);
            EngReleaseSemaphore(h);
            return;
        }
    }
    EngReleaseSemaphore(g_registryLock);
}

/* The DP2 unknown-op parser is the only callback into the runtime from
 * these paths; release the owner scope before invoking it. The runtime
 * owns and pins the command buffer for this DDI invocation. If a different
 * callback touched the owner stripe while it was unlocked, stop parsing on
 * return instead of using potentially retired slots or interleaved state. */
static HRESULT VagInvokeUnknownParser(HANDLE owner, PVOID cmd, LPVOID *next, BOOL *stable)
{
    typedef HRESULT (APIENTRY *PFN_VAG_PARSE_UNK)(LPVOID, LPVOID *);
    ULONG stripe = VagOwnerStripe(owner);
    HSEMAPHORE h = g_ownerScopes[stripe];
    ULONGLONG epoch = g_scopeEpoch[stripe];
    HRESULT result;
    *stable = FALSE;
    VagLeaveOwner(h);
    result = ((PFN_VAG_PARSE_UNK)g_parseUnknown)(cmd, next);
    h = VagEnterStripe(stripe,owner);
    if (!h) return result;
    if (g_scopeEpoch[stripe] == epoch + 1ULL) *stable = TRUE;
    else {
        EngAcquireSemaphore(g_registryLock);
        ++g_scopeParserChanged;
        EngReleaseSemaphore(g_registryLock);
    }
    return result;
}

#ifdef VAG_XP_LAB_ESCAPES
ULONG VagGetRegistryDiag(PVOID out, ULONG bytes)
{
    ULONG *v = (ULONG *)out;
    ULONG i,j;
    ULONGLONG total[8];
    if (!v || bytes < 3UL*sizeof(ULONG)) return 0;
    EngAcquireSemaphore(g_registryLock);
    v[0] = g_scopeReentry;
    v[1] = g_scopeParserChanged;
    v[2] = g_scopeRundownReentry;
    EngReleaseSemaphore(g_registryLock);
    if (bytes >= 3UL*sizeof(ULONG)+sizeof(total)) {
        /* Best effort snapshot of per-owner counters. Read only after
         * workload completion; no global scope waits for diagnostics. */
        ZeroBytes(total,sizeof(total));
        for (i=0;i<VAG_OWNER_STRIPES;++i) {
            const ULONGLONG *p=(const ULONGLONG *)&g_registryProfile[i];
            for (j=0;j<8;++j) total[j] += p[j];
        }
        CopyBytesDD((PUCHAR)out+3UL*sizeof(ULONG),total,sizeof(total));
    }
    return 1;
}
#endif

VOID VagShutdownRegistry(VOID)
{
    ULONG i;
    for (i=0; i<VAG_OWNER_STRIPES; ++i) {
        if (g_ownerScopes[i]) EngDeleteSemaphore(g_ownerScopes[i]);
        g_ownerScopes[i] = NULL;
    }
    if (g_registryLock) {
        EngDeleteSemaphore(g_registryLock);
        g_registryLock = NULL;
    }
}

BOOL VagInitRegistry(VOID)
{
    ULONG i;
    if (g_registryLock) return TRUE;
    g_registryLock = EngCreateSemaphore();
    if (!g_registryLock) return FALSE;
    VagHashInit(&g_surfHash);
    for (i=0; i<VAG_OWNER_STRIPES; ++i) {
        g_ownerScopes[i] = EngCreateSemaphore();
        if (!g_ownerScopes[i]) {
            VagShutdownRegistry();
            return FALSE;
        }
    }
    return TRUE;
}

/* Teardown callbacks can run on the system process (e.g. secure-desktop
 * mode change). Resolve the owner of the exact live runtime identity, not
 * of the thread doing cleanup. Runtime guarantees the indicated LOCAL
 * remains valid until the destroy callback returns. */
static HANDLE VagOwnerForLocal(PDD_DIRECTDRAW_LOCAL local)
{
    ULONG i;
    HANDLE owner = EngGetCurrentProcessId();
    if (!local) return owner;
    EngAcquireSemaphore(g_registryLock);
    for (i=0; i<VAG_MAX_D3D_CTX; ++i)
        if (g_contextReserved[i] && g_contexts[i].ddlcl == local) {
            owner = g_contexts[i].ownerProcess; goto done;
        }
    for (i=0; i<VAG_MAX_SURFACES; ++i)
        if (g_surfaceReserved[i] && g_surfaces[i].ddlcl == local) {
            owner = g_surfaces[i].ownerProcess; break;
        }
done:
    EngReleaseSemaphore(g_registryLock);
    return owner;
}

static HANDLE VagOwnerForSurface(PDD_SURFACE_LOCAL surf)
{
    ULONG i;
    HANDLE owner = EngGetCurrentProcessId();
    if (!surf || !surf->lpGbl) return owner;
    EngAcquireSemaphore(g_registryLock);
    for (i=0; i<VAG_MAX_SURFACES; ++i)
        if (g_surfaces[i].active && g_surfaces[i].lcl == surf &&
            g_surfaces[i].gbl == surf->lpGbl) {
            owner = g_surfaces[i].ownerProcess; break;
        }
    EngReleaseSemaphore(g_registryLock);
    return owner;
}

/* Each exported state-changing DD/D3D callback holds one owner scope.
 * Internal helpers never acquire a second scope. The short hash lock can
 * be nested under a scope, never in the reverse order. */
#define VAG_OWNER_CALL(fn, type, result) \
    static DWORD APIENTRY fn##Scoped(type d); \
    static DWORD APIENTRY fn(type d) { \
        HSEMAPHORE h; DWORD ret; \
        if (!d) return DDHAL_DRIVER_NOTHANDLED; \
        h = VagEnterOwner(EngGetCurrentProcessId()); \
        if (!h) { d->result = DDERR_WASSTILLDRAWING; return DDHAL_DRIVER_HANDLED; } \
        ret = fn##Scoped(d); VagLeaveOwner(h); return ret; \
    }
#define VAG_OWNER_DESTROY(fn, type, result, ownerExpr) \
    static DWORD APIENTRY fn##Scoped(type d, HANDLE owner); \
    static DWORD APIENTRY fn(type d) { \
        HANDLE owner; HSEMAPHORE h; DWORD ret; \
        if (!d) return DDHAL_DRIVER_NOTHANDLED; \
        owner = (ownerExpr); h = VagEnterOwner(owner); \
        if (!h) { d->result = DDERR_WASSTILLDRAWING; return DDHAL_DRIVER_HANDLED; } \
        ret = fn##Scoped(d,owner); VagLeaveOwner(h); return ret; \
    }
VAG_OWNER_CALL(VagDD_CreateSurface, PDD_CREATESURFACEDATA, ddRVal)
VAG_OWNER_DESTROY(VagDD_DestroySurface, PDD_DESTROYSURFACEDATA, ddRVal, VagOwnerForSurface(d->lpDDSurface))
VAG_OWNER_CALL(VagDD_Lock, PDD_LOCKDATA, ddRVal)
VAG_OWNER_CALL(VagDD_Unlock, PDD_UNLOCKDATA, ddRVal)
VAG_OWNER_CALL(VagDD_Blt, PDD_BLTDATA, ddRVal)
VAG_OWNER_CALL(VagDD_Flip, PDD_FLIPDATA, ddRVal)
VAG_OWNER_CALL(VagDD_CreateSurfaceEx, PDD_CREATESURFACEEXDATA, ddRVal)
VAG_OWNER_DESTROY(VagDD_DestroyDDLocal, PDD_DESTROYDDLOCALDATA, ddRVal, VagOwnerForLocal(d->pDDLcl))
VAG_OWNER_CALL(VagD3D_ContextCreate, LPD3DNTHAL_CONTEXTCREATEDATA, ddrval)
VAG_OWNER_CALL(VagD3D_ContextDestroy, LPD3DNTHAL_CONTEXTDESTROYDATA, ddrval)
VAG_OWNER_CALL(VagD3D_DrawPrimitives2, LPD3DNTHAL_DRAWPRIMITIVES2DATA, ddrval)
VAG_OWNER_DESTROY(VagDD_DestroyD3DBuffer, PDD_DESTROYSURFACEDATA, ddRVal, VagOwnerForSurface(d->lpDDSurface))
VAG_OWNER_CALL(VagDD_LockD3DBuffer, PDD_LOCKDATA, ddRVal)
VAG_OWNER_CALL(VagDD_UnlockD3DBuffer, PDD_UNLOCKDATA, ddRVal)
#undef VAG_OWNER_CALL
#undef VAG_OWNER_DESTROY

static PUCHAR VagScanout(PDD_DIRECTDRAW_GLOBAL dd, ULONG w, ULONG h,
                         ULONG bits, LONG *pitch);

static PUCHAR VagRtCpuPtr(const VAG_SURF_ENTRY *rt)
{
    if (!rt || rt->bc) return NULL;
    if (rt->fpVidMem >= 0x10000UL) return (PUCHAR)rt->fpVidMem;
    return rt->scanout;
}
static ULONG g_nextSurfGen = 1;
static ULONG g_dbgDrawCount = 0;
static ULONG g_dbgPsConstCount = 0;

static VOID SurfHashInsert(ULONG idx)
{
    VAG_SURF_ENTRY *s = &g_surfaces[idx];
    VagHashInsert(&g_surfHash, VagOwnerStripe(s->ownerProcess),
                  VagHashBucket((ULONG)(ULONG_PTR)s->ddlcl, s->handle), idx);
}

static BOOL SurfHashRemove(ULONG idx)
{
    VAG_SURF_ENTRY *s = &g_surfaces[idx];
    return VagHashRemove(&g_surfHash, VagOwnerStripe(s->ownerProcess),
                         VagHashBucket((ULONG)(ULONG_PTR)s->ddlcl, s->handle), idx) != 0;
}

/* The chain belongs exclusively to this owner stripe. A reader must have
 * either that owner scope, or g_registryLock. No other stripe can mutate
 * any linked node; all removals unlink before the slot can be reserved. */
static VAG_SURF_ENTRY *FindSurfaceHash(PDD_DIRECTDRAW_LOCAL ddlcl, DWORD handle, HANDLE owner, BOOL recordLocked)
{
    ULONG stripe = VagOwnerStripe(owner);
    SHORT cur = g_surfHash.heads[stripe][VagHashBucket((ULONG)(ULONG_PTR)ddlcl, handle)];
    ULONG hops = 0;
    while (cur >= 0 && (ULONG)cur < VAG_MAX_SURFACES && hops++ < VAG_MAX_SURFACES) {
        VAG_SURF_ENTRY *s = &g_surfaces[cur];
        if (s->active && s->ownerProcess == owner && s->ddlcl == ddlcl && s->handle == handle) {
            if (recordLocked) ++g_cacheStats.surfHashHit;
            return s;
        }
        cur = g_surfHash.next[cur];
    }
    return NULL;
}

/* Called with g_registryLock. Owner and local identity are both needed:
 * user virtual addresses/handles may be identical in unrelated processes. */
static VAG_SURF_ENTRY *FindSurfaceLocked(PDD_DIRECTDRAW_LOCAL ddlcl, DWORD handle, HANDLE owner)
{
    ULONG i;
    if (!handle) return NULL;
    if (g_optFlags & VAG_OPT_SURF_HASH)
        return FindSurfaceHash(ddlcl, handle, owner, TRUE);
    for (i = 0; i < VAG_MAX_SURFACES; ++i) {
        if (g_surfaces[i].active && g_surfaces[i].ownerProcess == owner &&
            g_surfaces[i].ddlcl == ddlcl &&
            g_surfaces[i].handle == handle) {
            return &g_surfaces[i];
        }
    }
    return NULL;
}

static VAG_SURF_ENTRY *FindSurface(PDD_DIRECTDRAW_LOCAL ddlcl, DWORD handle)
{
    VAG_SURF_ENTRY *s;
    HANDLE owner = EngGetCurrentProcessId();
    EngAcquireSemaphore(g_registryLock);
    s = FindSurfaceLocked(ddlcl, handle, owner);
    EngReleaseSemaphore(g_registryLock);
    return s;
}

/* Hot DP2 lookup: existing owner lease pins all matching entries. Do not
 * acquire the global metadata semaphore or re-query process identity on
 * every texture/stream lookup. Check actual semaphore ownership; if not
 * held or the lab fast-path flag is disabled, use original locked path.
 * No lookup escapes its callback; parser pause revalidates the context
 * cookie and epoch before it resumes parsing. */
static VAG_SURF_ENTRY *FindSurfaceOwnedScoped(HANDLE owner, PDD_DIRECTDRAW_LOCAL ddlcl, DWORD handle)
{
    ULONG stripe=VagOwnerStripe(owner);
    BOOL scoped, fast;
    VAG_SURF_ENTRY *s=NULL;
#ifdef VAG_XP_LAB_ESCAPES
    LONGLONG start=VagRegistryProfileStart();
#endif
    if (!handle) return NULL;
    scoped=EngIsSemaphoreOwnedByCurrentThread(g_ownerScopes[stripe]) &&
           g_scopeOwner[stripe] == owner;
#ifdef VAG_XP_LAB_ESCAPES
    fast=scoped && (g_optFlags & (VAG_OPT_SURF_HASH|VAG_OPT_OWNER_HASH)) ==
                   (VAG_OPT_SURF_HASH|VAG_OPT_OWNER_HASH);
#else
    /* Verified production default. The ownership checks are mandatory,
     * and the non-owner fallback still goes through the registry lock. */
    fast=scoped;
#endif
    if (fast) s=FindSurfaceHash(ddlcl, handle, owner, FALSE);
    else if (owner == EngGetCurrentProcessId()) s=FindSurface(ddlcl, handle);
#ifdef VAG_XP_LAB_ESCAPES
    if (scoped && start) {
        ++g_registryProfile[stripe].lookups;
        if (fast) ++g_registryProfile[stripe].fastLookups;
        g_registryProfile[stripe].lookupTicks += VagRegistryProfileElapsed(start);
    }
#endif
    return s;
}

/* A GLOBAL can intentionally be shared; never choose a different LOCAL
 * (or a different process's texture) merely because its GLOBAL matches. */
static VAG_SURF_ENTRY *FindSurfaceForCallback(PDD_SURFACE_LOCAL lcl)
{
    ULONG i;
    VAG_SURF_ENTRY *s = NULL;
    HANDLE owner = EngGetCurrentProcessId();
    if (!lcl || !lcl->lpGbl) return NULL;
    EngAcquireSemaphore(g_registryLock);
    for (i = 0; i < VAG_MAX_SURFACES; ++i) {
        if (g_surfaces[i].active && g_surfaces[i].ownerProcess == owner &&
            g_surfaces[i].lcl == lcl && g_surfaces[i].gbl == lcl->lpGbl) {
            s = &g_surfaces[i];
            break;
        }
    }
    EngReleaseSemaphore(g_registryLock);
    return s;
}

/* Reserve only; do not publish a partially initialized entry. Concurrent
 * callbacks for the same key may retry rather than create duplicate entries. */
static VAG_SURF_ENTRY *AllocSurface(PDD_DIRECTDRAW_LOCAL ddlcl, DWORD handle)
{
    ULONG i, freeIdx = VAG_MAX_SURFACES;
    HANDLE owner = EngGetCurrentProcessId();
    VAG_SURF_ENTRY *s = NULL;
    EngAcquireSemaphore(g_registryLock);
    if (FindSurfaceLocked(ddlcl, handle, owner)) goto done;
    for (i = 0; i < VAG_MAX_SURFACES; ++i) {
        if (g_surfaceReserved[i]) {
            if (g_surfaces[i].ddlcl == ddlcl && g_surfaces[i].handle == handle &&
                g_surfaces[i].ownerProcess == owner) goto done;
        } else if (freeIdx == VAG_MAX_SURFACES) freeIdx = i;
    }
    if (freeIdx == VAG_MAX_SURFACES || !g_nextSurfGen) goto done;
    s = &g_surfaces[freeIdx];
    g_surfaceReserved[freeIdx] = TRUE;
    s->ddlcl = ddlcl;
    s->handle = handle;
    s->ownerProcess = owner;
    s->gen = g_nextSurfGen++;
    s->version = 1;
    s->bufCacheIdx = s->texCacheIdx = -1;
done:
    EngReleaseSemaphore(g_registryLock);
    return s;
}

static VOID PublishSurface(VAG_SURF_ENTRY *s)
{
    EngAcquireSemaphore(g_registryLock);
    if (!s->active) {
        SurfHashInsert((ULONG)(s - g_surfaces));
        s->active = TRUE;
        ++g_detail.liveSurfaces;
    }
    EngReleaseSemaphore(g_registryLock);
}

static BOOL RetireSurface(VAG_SURF_ENTRY *s)
{
    BOOL live;
    EngAcquireSemaphore(g_registryLock);
    live = s->active;
    if (live) {
        BOOL unlinked = SurfHashRemove((ULONG)(s - g_surfaces));
        s->active = FALSE;
        --g_detail.liveSurfaces;
        /* A corrupt chain must not point to a recycled slot. Quarantine on
         * impossible unlink failure; do not free/reassign its slot. */
        if (!unlinked) live = FALSE;
    }
    EngReleaseSemaphore(g_registryLock);
    return live;
}

static VOID ReleaseSurfaceSlot(VAG_SURF_ENTRY *s)
{
    EngAcquireSemaphore(g_registryLock);
    ZeroBytes(s, sizeof(*s));
    g_surfaceReserved[s - g_surfaces] = FALSE;
    EngReleaseSemaphore(g_registryLock);
}

/* dwhContext is an opaque cookie in the XP DDI. Encode the slot and
 * generation, not a bare reusable index. Do not wrap the generation. */
static VAG_D3D_CTX *ReserveContext(PDD_DIRECTDRAW_LOCAL local, VAG_PDEV_DD *pdev)
{
    ULONG i;
    VAG_D3D_CTX *ctx = NULL;
    EngAcquireSemaphore(g_registryLock);
    if (g_nextContextGen <= 0x07FFFFFFUL) {
        for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
            if (!g_contextReserved[i]) {
                g_contextReserved[i] = TRUE;
                ctx = &g_contexts[i];
                ZeroBytes(ctx, sizeof(*ctx));
                ctx->ownerProcess = EngGetCurrentProcessId();
                ctx->ddlcl = local;
                ctx->pdev = pdev;
                ctx->token = (g_nextContextGen++ << 5) | (i + 1UL);
                break;
            }
        }
    }
    EngReleaseSemaphore(g_registryLock);
    return ctx;
}

static VAG_D3D_CTX *LookupContext(ULONG_PTR token)
{
    ULONG idx = (ULONG)(token & 31UL);
    VAG_D3D_CTX *ctx = NULL;
    HANDLE owner = EngGetCurrentProcessId();
    if (!idx || idx > VAG_MAX_D3D_CTX) return NULL;
    EngAcquireSemaphore(g_registryLock);
    if (g_contexts[idx-1].active && g_contexts[idx-1].token == token &&
        g_contexts[idx-1].ownerProcess == owner) ctx = &g_contexts[idx-1];
    EngReleaseSemaphore(g_registryLock);
    return ctx;
}

static VOID PublishContext(VAG_D3D_CTX *ctx)
{
    EngAcquireSemaphore(g_registryLock);
    ctx->active = TRUE;
    EngReleaseSemaphore(g_registryLock);
}

static BOOL RetireContext(VAG_D3D_CTX *ctx)
{
    BOOL live;
    EngAcquireSemaphore(g_registryLock);
    live = ctx->active;
    ctx->active = FALSE;
    EngReleaseSemaphore(g_registryLock);
    return live;
}

static VAG_D3D_CTX *RetireContextToken(ULONG_PTR token)
{
    ULONG idx = (ULONG)(token & 31UL);
    VAG_D3D_CTX *ctx = NULL;
    HANDLE owner = EngGetCurrentProcessId();
    if (!idx || idx > VAG_MAX_D3D_CTX) return NULL;
    EngAcquireSemaphore(g_registryLock);
    if (g_contexts[idx-1].active && g_contexts[idx-1].token == token &&
        g_contexts[idx-1].ownerProcess == owner) {
        ctx = &g_contexts[idx-1];
        ctx->active = FALSE;
    }
    EngReleaseSemaphore(g_registryLock);
    return ctx;
}

static VOID ReleaseContextSlot(VAG_D3D_CTX *ctx)
{
    EngAcquireSemaphore(g_registryLock);
    ZeroBytes(ctx, sizeof(*ctx));
    g_contextReserved[ctx-g_contexts] = FALSE;
    EngReleaseSemaphore(g_registryLock);
}

static VOID ZeroBytes(PVOID buf, SIZE_T len);
static BOOL VagMetalSyncToPtr(VAG_D3D_CTX *ctx, PUCHAR base, LONG pitch,
                             VAG_TRANSFER_KIND kind);

static ULONG VagComputeReadBlobSize(ULONG w, ULONG h, ULONG bppBytes);

static VOID VagSwapRtPool(VAG_NPT_RING *r, ULONG idx)
{
    VAG_NPT_RT_SLOT tmp;
    if (idx >= VAG_NPT_RT_POOL) return;
    tmp.rtHandle = r->rtHandle;
    tmp.rtGen = r->rtGen;
    tmp.rtW = r->rtW;
    tmp.rtH = r->rtH;
    tmp.rtBpp = r->rtBpp;
    tmp.rtDxgiFmt = r->rtDxgiFmt;
    tmp.rtTexId = r->rtTexId;
    tmp.rtvId = r->rtvId;
    tmp.rtSrvId = r->rtSrvId;
    tmp.stgTexId = r->stgTexId;
    tmp.rtValid = r->rtValid;
    tmp.rtDirty = r->rtDirty;
    tmp.rtFpVidMem = r->rtFpVidMem;
    tmp.rtLastUse = r->rtLastUse;
    tmp.rtIsCubeView = r->rtIsCubeView;
    tmp.rtCubeFace = r->rtCubeFace;

    r->rtHandle = r->rtPool[idx].rtHandle;
    r->rtGen = r->rtPool[idx].rtGen;
    r->rtW = r->rtPool[idx].rtW;
    r->rtH = r->rtPool[idx].rtH;
    r->rtBpp = r->rtPool[idx].rtBpp;
    r->rtDxgiFmt = r->rtPool[idx].rtDxgiFmt;
    r->rtTexId = r->rtPool[idx].rtTexId;
    r->rtvId = r->rtPool[idx].rtvId;
    r->rtSrvId = r->rtPool[idx].rtSrvId;
    r->stgTexId = r->rtPool[idx].stgTexId;
    r->rtValid = r->rtPool[idx].rtValid;
    r->rtDirty = r->rtPool[idx].rtDirty;
    r->rtFpVidMem = r->rtPool[idx].rtFpVidMem;
    r->rtLastUse = r->rtPool[idx].rtLastUse;
    r->rtIsCubeView = r->rtPool[idx].rtIsCubeView;
    r->rtCubeFace = r->rtPool[idx].rtCubeFace;

    r->rtPool[idx] = tmp;
}

static VAG_D3D_CTX *VagFindCtxForRt(PDD_SURFACE_LOCAL surf, ULONG fpVidMem)
{
    ULONG i, j;
    VAG_SURF_ENTRY *se = FindSurfaceForCallback(surf);
    if (!fpVidMem || !se) return NULL;
    for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
        VAG_D3D_CTX *c = &g_contexts[i];
        if (c->active && c->ownerProcess == se->ownerProcess &&
            c->ddlcl == se->ddlcl && c->pdev == se->pdev && c->nptRing.open) {
            if (c->nptRing.rtFpVidMem == fpVidMem &&
                c->nptRing.rtHandle == se->handle && c->nptRing.rtGen == se->gen) {
                return c;
            }
            for (j = 0; j < VAG_NPT_RT_POOL; ++j) {
                if (c->nptRing.rtPool[j].rtFpVidMem == fpVidMem &&
                    c->nptRing.rtPool[j].rtHandle == se->handle &&
                    c->nptRing.rtPool[j].rtGen == se->gen) {
                    VagSwapRtPool(&c->nptRing, j);
                    return c;
                }
            }
        }
    }
    return NULL;
}

static BOOL VagMetalSyncToPtrEx(VAG_D3D_CTX *ctx, PUCHAR base, LONG pitch,
                                VAG_TRANSFER_KIND kind, BOOL keepDirty)
{
    VAG_NPT_RING *r;
    ULONG needed;
    LONGLONG start = 0;
    if (!ctx) return TRUE;
    r = &ctx->nptRing;
    if (!r->open || !r->rtValid || !r->rtDirty) return TRUE;
    if (!base || !r->rtBpp || pitch < (LONG)(r->rtW * r->rtBpp)) return FALSE;
    needed = VagComputeReadBlobSize(r->rtW, r->rtH, r->rtBpp);
    if (!needed) return FALSE;
    if (needed > r->readSize) {
        ULONG id = 0;
        PUCHAR kva = NULL;
        if (!VagNptRingBlobCreate(r->miniport, r->ctxId, needed, &id, &kva))
            return FALSE;
        if (!VagNptRingBlobDestroy(r->miniport, r->readResId)) {
            (VOID)VagNptRingBlobDestroy(r->miniport, id);
            return FALSE;
        }
        r->readResId = id;
        r->readKva = kva;
        r->readSize = needed;
        ++g_stats.grow;
    }
    if (!r->stgTexId) {
        ULONG fmt = r->rtDxgiFmt ? r->rtDxgiFmt :
            (r->rtBpp == 2UL ? VAG_DXGI_FORMAT_B5G6R5_UNORM : VAG_DXGI_FORMAT_B8G8R8A8_UNORM);
        if (!VagNptCmdCreateTex2d(r, r->rtW, r->rtH, fmt,
                                  VAG_D3D11_USAGE_STAGING, 0UL,
                                  VAG_D3D11_CPU_ACCESS_READ, FALSE, &r->stgTexId)) {
            ++g_stats.readFail;
            return FALSE;
        }
    }
    if (g_timeTransfers) EngQueryPerformanceCounter(&start);
    r->inFlipRead = (kind == VAG_READ_FLIP_DIRECT || kind == VAG_READ_FLIP_BACKED);
    if (!VagNptCmdReadback(r, base, pitch)) {
        r->inFlipRead = FALSE;
        ++g_stats.readFail;
        ++g_perf.flipReadFail;
        VagPerfFirstFail(0x201UL, (r->rtW << 16) | (r->rtH & 0xFFFFUL),
                         r->status ? *r->status : 0UL);
        VagNptRingClose(r);
        return FALSE;
    }
    r->inFlipRead = FALSE;
    VagRecordTransfer(kind, (ULONGLONG)r->rtW * r->rtH * r->rtBpp, start);
    ++g_stats.readOk;
    if (!keepDirty) r->rtDirty = FALSE;
    return TRUE;
}

static BOOL VagMetalSyncToPtr(VAG_D3D_CTX *ctx, PUCHAR base, LONG pitch,
                              VAG_TRANSFER_KIND kind)
{
    return VagMetalSyncToPtrEx(ctx, base, pitch, kind, FALSE);
}

static VOID VagShaderBlobFree(VAG_D3D_CTX *ctx, VAG_SHADER_BLOB *b);
static VOID VagFreeAllVarCaches(VAG_D3D_CTX *ctx);
static VOID VagDiscardFlipSlots(VAG_NPT_RING *r);
static BOOL VagFinishFlipSlot(VAG_NPT_RING *r, VAG_FLIP_SLOT *fs,
                              PUCHAR liveFb, LONG livePitch,
                              ULONG liveW, ULONG liveH);

static VOID VagMetalShutdown(VAG_D3D_CTX *ctx)
{
    if (!ctx) return;
    while (ctx->eventQueries) {
        VAG_EVENT_QUERY *q = ctx->eventQueries;
        ctx->eventQueries = q->next;
        if (q->hostId && ctx->nptRing.open)
            VagNptCmdRelease(&ctx->nptRing, q->hostId);
        EngFreeMem(q);
    }
    ctx->eventQueryCount = 0;
    ctx->pendingEventQueries = 0;
    {
        ULONG si;
        for (si = 0; si < VAG_MAX_SHADERS; ++si) {
            VagShaderBlobFree(ctx, &ctx->psShaders[si]);
            VagShaderBlobFree(ctx, &ctx->vsFuncs[si]);
        }
        for (si = 0; si < 3UL; ++si) {
            if (ctx->synPsBlobs[si].nptPsId && ctx->nptRing.open) {
                VagNptCmdRelease(&ctx->nptRing, ctx->synPsBlobs[si].nptPsId);
            }
            ZeroBytes(&ctx->synPsBlobs[si], sizeof(ctx->synPsBlobs[si]));
        }
        VagFreeAllVarCaches(ctx);
        if (ctx->vsDecls) EngFreeMem(ctx->vsDecls);
        ctx->vsDecls = NULL;
        ctx->vsDeclCap = 0;
        ctx->lastDeclBlobIdx = 0;
    }
    if (ctx->sm2HwVbId && ctx->nptRing.open)  { VagNptCmdRelease(&ctx->nptRing, ctx->sm2HwVbId); }
    if (ctx->legacyStreamIbId && ctx->nptRing.open) { VagNptCmdRelease(&ctx->nptRing,ctx->legacyStreamIbId); }
    ctx->legacyStreamIbId=0;
    if (ctx->ffVsCbId && ctx->nptRing.open)   { VagNptCmdRelease(&ctx->nptRing, ctx->ffVsCbId); }
    {
        ULONG fi;
        for (fi = 0; fi < VAG_MAX_FF_VS_CACHE; ++fi) {
            if (ctx->ffVsCache[fi].ilId && ctx->nptRing.open)
                VagNptCmdRelease(&ctx->nptRing, ctx->ffVsCache[fi].ilId);
            if (ctx->ffVsCache[fi].vsId && ctx->nptRing.open)
                VagNptCmdRelease(&ctx->nptRing, ctx->ffVsCache[fi].vsId);
            ctx->ffVsCache[fi].declHandle = 0;
            ctx->ffVsCache[fi].slotMask = 0;
            ctx->ffVsCache[fi].vsId = 0;
            ctx->ffVsCache[fi].ilId = 0;
            if (ctx->ffCompactCache[fi].ilId && ctx->nptRing.open)
                VagNptCmdRelease(&ctx->nptRing, ctx->ffCompactCache[fi].ilId);
            if (ctx->ffCompactCache[fi].vsId && ctx->nptRing.open)
                VagNptCmdRelease(&ctx->nptRing, ctx->ffCompactCache[fi].vsId);
            ZeroBytes(&ctx->ffCompactCache[fi], sizeof(ctx->ffCompactCache[fi]));
        }
        for (fi = 0; fi < VAG_MAX_FF_TSS_CACHE; ++fi) {
            if (ctx->ffTssCache[fi].psId && ctx->nptRing.open)
                VagNptCmdRelease(&ctx->nptRing, ctx->ffTssCache[fi].psId);
            ZeroBytes(&ctx->ffTssCache[fi], sizeof(ctx->ffTssCache[fi]));
        }
        for (fi = 0; fi < VAG_MAX_FF_LIT_CACHE; ++fi) {
            if (ctx->ffLitCache[fi].ilId && ctx->nptRing.open)
                VagNptCmdRelease(&ctx->nptRing, ctx->ffLitCache[fi].ilId);
            if (ctx->ffLitCache[fi].vsId && ctx->nptRing.open)
                VagNptCmdRelease(&ctx->nptRing, ctx->ffLitCache[fi].vsId);
            ZeroBytes(&ctx->ffLitCache[fi], sizeof(ctx->ffLitCache[fi]));
        }
    }
    if (ctx->ffTssCbId && ctx->nptRing.open) { VagNptCmdRelease(&ctx->nptRing, ctx->ffTssCbId); }
    if (ctx->ffTssAlphaCbId && ctx->nptRing.open) { VagNptCmdRelease(&ctx->nptRing, ctx->ffTssAlphaCbId); }
    if (ctx->ffLitCbId && ctx->nptRing.open) { VagNptCmdRelease(&ctx->nptRing, ctx->ffLitCbId); }
    if (ctx->ffTexXfCbId && ctx->nptRing.open) { VagNptCmdRelease(&ctx->nptRing, ctx->ffTexXfCbId); }
    ctx->ffTssCbId = 0;
    ctx->ffTssCbValid = FALSE;
    ctx->ffTssAlphaCbId = 0;
    ctx->ffTssAlphaCbValid = FALSE;
    ctx->ffLitCbId = 0;
    ctx->ffLitCbValid = FALSE;
    ctx->ffTexXfCbId = 0;
    ctx->ffTexXfCbValid = FALSE;
    if (ctx->sblocks) { EngFreeMem(ctx->sblocks); ctx->sblocks = NULL; }
    ctx->recordingSbHandle = 0;
    ctx->ffVsCbId = 0;
    ctx->ffVsCbValid = FALSE;
    ctx->ffVsNext = 0;
    ctx->ffCompactNext = 0;
    if (ctx->sm2VbId && ctx->nptRing.open)    { VagNptCmdRelease(&ctx->nptRing, ctx->sm2VbId); }
    if (ctx->sm2VsCb2Id && ctx->nptRing.open) { VagNptCmdRelease(&ctx->nptRing, ctx->sm2VsCb2Id); }
    if (ctx->sm2PsCb2Id && ctx->nptRing.open) { VagNptCmdRelease(&ctx->nptRing, ctx->sm2PsCb2Id); }
    if (ctx->sm2VsCb1Id && ctx->nptRing.open) { VagNptCmdRelease(&ctx->nptRing, ctx->sm2VsCb1Id); }
    if (ctx->sm2PsCb1Id && ctx->nptRing.open) { VagNptCmdRelease(&ctx->nptRing, ctx->sm2PsCb1Id); }
    if (ctx->nptRing.open) {
        ULONG slot;
        for (slot = 0; slot <= VAG_FLOAT_CB_FULL; ++slot) {
            if (ctx->sm2VsFloatCbs.ids[slot])
                VagNptCmdRelease(&ctx->nptRing, ctx->sm2VsFloatCbs.ids[slot]);
            if (ctx->sm2PsFloatCbs.ids[slot])
                VagNptCmdRelease(&ctx->nptRing, ctx->sm2PsFloatCbs.ids[slot]);
        }
    }
    ZeroBytes(&ctx->sm2VsFloatCbs, sizeof(ctx->sm2VsFloatCbs));
    ZeroBytes(&ctx->sm2PsFloatCbs, sizeof(ctx->sm2PsFloatCbs));
    if (ctx->sm2IlId && ctx->nptRing.open)    { VagNptCmdRelease(&ctx->nptRing, ctx->sm2IlId); }
    if (ctx->sm2VsId && ctx->nptRing.open)    { VagNptCmdRelease(&ctx->nptRing, ctx->sm2VsId); }
    ctx->sm2HwVbId = 0;
    ctx->sm2VbId = 0;
    ctx->sm2VsCb2Id = 0;
    ctx->sm2PsCb2Id = 0;
    ctx->sm2VsCb1Id = 0;
    ctx->sm2PsCb1Id = 0;
    ctx->sm2IlId = 0;
    ctx->sm2VsId = 0;
    if (ctx->ffVertsBuf)   { EngFreeMem(ctx->ffVertsBuf);   ctx->ffVertsBuf = NULL;   ctx->ffVertsCap = 0; }
    if (ctx->legacyIdxScratch) { EngFreeMem(ctx->legacyIdxScratch); ctx->legacyIdxScratch=NULL; ctx->legacyIdxCap=0; }
    if (ctx->streamRawBuf) { EngFreeMem(ctx->streamRawBuf); ctx->streamRawBuf = NULL; ctx->streamRawCap = 0; }
    if (ctx->swvpConvBuf)  { EngFreeMem(ctx->swvpConvBuf);  ctx->swvpConvBuf = NULL;  ctx->swvpConvCap = 0; }
    if (ctx->swvpRawBuf)   { EngFreeMem(ctx->swvpRawBuf);   ctx->swvpRawBuf = NULL;   ctx->swvpRawCap = 0; }
    if (ctx->nptRing.open) {
        ULONG pi;
        VagDiscardFlipSlots(&ctx->nptRing);
        for (pi = 0; pi < VAG_MAX_CUBE_RTS; ++pi) {
            VAG_CUBE_RT *cr = &ctx->cubeRts[pi];
            if (cr->used) {
                ULONG fi;
                for (fi = 0; fi < 6UL; ++fi) {
                    if (cr->rtvId[fi]) VagNptCmdRelease(&ctx->nptRing, cr->rtvId[fi]);
                }
                if (cr->srvId) VagNptCmdRelease(&ctx->nptRing, cr->srvId);
                if (cr->texId) VagNptCmdRelease(&ctx->nptRing, cr->texId);
                ZeroBytes(cr, sizeof(*cr));
            }
        }
        /* Never read back into a cached scanout (fpVidMem == 0) or a foreign
         * process's user VA during context shutdown: on process exit or crash
         * after a fullscreen mode switch, the desktop BAR0 may already have
         * been restored to a different pitch or unmapped by DisableSurface.
         * Only flush process-owned offscreen render targets (fpVidMem >= 0x10000)
         * in the owning process context. */
        if (EngGetCurrentProcessId() == ctx->ownerProcess) {
            for (pi = 0; pi < VAG_NPT_RT_POOL; ++pi) {
                if (ctx->nptRing.rtPool[pi].rtValid && ctx->nptRing.rtPool[pi].rtDirty &&
                    ctx->nptRing.rtPool[pi].rtHandle && !ctx->nptRing.rtPool[pi].rtSrvId) {
                    VAG_SURF_ENTRY *rt2 = FindSurface(ctx->ddlcl, ctx->nptRing.rtPool[pi].rtHandle);
                    if (rt2 && rt2->ownerProcess == ctx->ownerProcess &&
                        rt2->gen == ctx->nptRing.rtPool[pi].rtGen &&
                        rt2->fpVidMem >= 0x10000UL && VagRtCpuPtr(rt2) &&
                        (ULONG_PTR)VagRtCpuPtr(rt2) == ctx->nptRing.rtPool[pi].rtFpVidMem) {
                        VagSwapRtPool(&ctx->nptRing, pi);
                        (VOID)VagMetalSyncToPtr(ctx, VagRtCpuPtr(rt2), rt2->pitch, VAG_READ_DESTROY);
                    }
                }
            }
            if (ctx->nptRing.rtValid && ctx->nptRing.rtDirty &&
                ctx->nptRing.rtHandle && !ctx->nptRing.rtSrvId) {
                VAG_SURF_ENTRY *rt = FindSurface(ctx->ddlcl, ctx->nptRing.rtHandle);
                if (rt && rt->ownerProcess == ctx->ownerProcess && rt->gen == ctx->nptRing.rtGen &&
                    rt->fpVidMem >= 0x10000UL && VagRtCpuPtr(rt) &&
                    (ULONG_PTR)VagRtCpuPtr(rt) == ctx->nptRing.rtFpVidMem) {
                    (VOID)VagMetalSyncToPtr(ctx, VagRtCpuPtr(rt), rt->pitch, VAG_READ_DESTROY);
                }
            }
        }
    }
    if (ctx->nptRing.open || ctx->nptRing.ringResId || ctx->nptRing.readResId) {
        VagNptRingClose(&ctx->nptRing);
    }
    if (ctx->neptuneCtxId && ctx->miniport) {
        VAG_NPT_REQ req;
        ZeroBytes(&req, sizeof(req));
        req.op = VAG_NPT_OP_CTX_DESTROY;
        req.ctxId = ctx->neptuneCtxId;
        if (VagNptCall(ctx->miniport, &req)) --g_detail.ctxLive;
        else ++g_detail.destroyFail;
    }
    ctx->neptuneCtxId = 0;
    ctx->miniport = NULL;
}

static VOID VagDropMipChain(VAG_SURF_ENTRY *se);

#pragma optimize("", off)
static VOID FreeSurfacesForLocal(PDD_DIRECTDRAW_LOCAL ddlcl, HANDLE owner)
{
    ULONG i;
    /* Shut down contexts first so dirty GPU targets can still be read back
     * through the surface table before its entries are cleared. */
    for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
        VAG_D3D_CTX *c = &g_contexts[i];
        if (c->active && c->ownerProcess == owner && c->ddlcl == ddlcl && RetireContext(c)) {
            VagMetalShutdown(c);
            ReleaseContextSlot(c);
        }
    }
    for (i = 0; i < VAG_MAX_SURFACES; ++i) {
        VAG_SURF_ENTRY *s = &g_surfaces[i];
        if (s->active && s->ownerProcess == owner && s->ddlcl == ddlcl && RetireSurface(s)) {
            VagDropMipChain(s);
            /* Context shutdown above releases GPU-owned resources. Drop
             * all associations, including attached cubemap faces and
             * the previous process's cached mip pointers. */
            ReleaseSurfaceSlot(s);
        }
    }
}
#pragma optimize("", on)

/* ---- DP2 command opcodes (d3dhal.h wire values) ---- */
#define VAG_DP2OP_POINTS                    1
#define VAG_DP2OP_INDEXEDLINELIST           2
#define VAG_DP2OP_INDEXEDTRIANGLELIST       3
#define VAG_DP2OP_RENDERSTATE               8
#define VAG_DP2OP_LINELIST                 15
#define VAG_DP2OP_LINESTRIP                16
#define VAG_DP2OP_INDEXEDLINESTRIP         17
#define VAG_DP2OP_TRIANGLELIST             18
#define VAG_DP2OP_TRIANGLESTRIP            19
#define VAG_DP2OP_INDEXEDTRIANGLESTRIP     20
#define VAG_DP2OP_TRIANGLEFAN              21
#define VAG_DP2OP_INDEXEDTRIANGLEFAN       22
#define VAG_DP2OP_TRIANGLEFAN_IMM          23
#define VAG_DP2OP_LINELIST_IMM             24
#define VAG_DP2OP_TEXTURESTAGESTATE        25
#define VAG_DP2OP_INDEXEDTRIANGLELIST2     26
#define VAG_DP2OP_INDEXEDLINELIST2         27
#define VAG_DP2OP_VIEWPORTINFO             28
#define VAG_DP2OP_WINFO                    29
#define VAG_DP2OP_SETPALETTE               30
#define VAG_DP2OP_UPDATEPALETTE            31
#define VAG_DP2OP_ZRANGE                   32
#define VAG_DP2OP_SETMATERIAL              33
#define VAG_DP2OP_SETLIGHT                 34
#define VAG_DP2OP_CREATELIGHT              35
#define VAG_DP2OP_SETTRANSFORM             36
#define VAG_DP2OP_EXT                      37
#define VAG_DP2OP_TEXBLT                   38
#define VAG_DP2OP_STATESET                 39
#define VAG_DP2OP_SETPRIORITY              40
#define VAG_DP2OP_SETRENDERTARGET          41
#define VAG_DP2OP_CLEAR                    42
#define VAG_DP2OP_SETTEXLOD                43
#define VAG_DP2OP_SETCLIPPLANE             44
#define VAG_DP2OP_CREATEVERTEXSHADER       45
#define VAG_DP2OP_DELETEVERTEXSHADER       46
#define VAG_DP2OP_SETVERTEXSHADER          47
#define VAG_DP2OP_SETVERTEXSHADERCONST     48
#define VAG_DP2OP_SETSTREAMSOURCE          49
#define VAG_DP2OP_SETSTREAMSOURCEUM        50
#define VAG_DP2OP_SETINDICES               51
#define VAG_DP2OP_DRAWPRIMITIVE            52
#define VAG_DP2OP_DRAWINDEXEDPRIMITIVE     53
#define VAG_DP2OP_CREATEPIXELSHADER        54
#define VAG_DP2OP_DELETEPIXELSHADER        55
#define VAG_DP2OP_SETPIXELSHADER           56
#define VAG_DP2OP_SETPIXELSHADERCONST      57
#define VAG_DP2OP_CLIPPEDTRIANGLEFAN       58
#define VAG_DP2OP_DRAWPRIMITIVE2           59
#define VAG_DP2OP_DRAWINDEXEDPRIMITIVE2    60
#define VAG_DP2OP_DRAWRECTPATCH            61
#define VAG_DP2OP_DRAWTRIPATCH             62
#define VAG_DP2OP_VOLUMEBLT                63
#define VAG_DP2OP_BUFFERBLT                64
#define VAG_DP2OP_MULTIPLYTRANSFORM        65
#define VAG_DP2OP_ADDDIRTYRECT             66
#define VAG_DP2OP_ADDDIRTYBOX              67
#define VAG_DP2OP_CREATEVERTEXSHADERDECL   71
#define VAG_DP2OP_DELETEVERTEXSHADERDECL   72
#define VAG_DP2OP_SETVERTEXSHADERDECL      73
#define VAG_DP2OP_CREATEVERTEXSHADERFUNC   74
#define VAG_DP2OP_DELETEVERTEXSHADERFUNC   75
#define VAG_DP2OP_SETVERTEXSHADERFUNC      76
#define VAG_DP2OP_SETVERTEXSHADERCONSTI    77
#define VAG_DP2OP_SETSCISSORRECT           79
#define VAG_DP2OP_SETSTREAMSOURCE2         80
#define VAG_DP2OP_BLT                      81
#define VAG_DP2OP_COLORFILL                82
#define VAG_DP2OP_SETVERTEXSHADERCONSTB    83
#define VAG_DP2OP_CREATEQUERY              84
#define VAG_DP2OP_SETRENDERTARGET2         85
#define VAG_DP2OP_SETDEPTHSTENCIL          86
#define VAG_DP2OP_RESPONSECONTINUE         87
#define VAG_DP2OP_RESPONSEQUERY            88
#define VAG_DP2OP_GENERATEMIPSUBLEVELS     89
#define VAG_DP2OP_DELETEQUERY              90
#define VAG_DP2OP_ISSUEQUERY               91
#define VAG_DP2OP_SETPIXELSHADERCONSTI     93
#define VAG_DP2OP_SETPIXELSHADERCONSTB     94
#define VAG_DP2OP_SETSTREAMSOURCEFREQ      95
#define VAG_DP2OP_SURFACEBLT               96
#define VAG_DP2OP_SETCONVOLUTIONKERNELMONO 97
#define VAG_DP2OP_COMPOSERECTS             98

typedef struct {
    BYTE bCommand;
    BYTE bReserved;
    WORD wStateCount;
} VAG_DP2CMD;

typedef struct {
    DWORD dwRenderState;
    DWORD dwState;
} VAG_DP2RENDERSTATE;

typedef struct {
    WORD wStage;
    WORD TSState;
    DWORD dwValue;
} VAG_DP2TSS;

typedef struct {
    DWORD dwX;
    DWORD dwY;
    DWORD dwWidth;
    DWORD dwHeight;
} VAG_DP2VIEWPORT;

typedef struct {
    DWORD dwFlags;
    DWORD dwColor;
    DWORD dvFillDepth;
    DWORD dwFillStencil;
    RECT Rects[1];
} VAG_DP2CLEAR;

static VOID ClearSurfaceColor(VAG_SURF_ENTRY *rt, DWORD color, const RECT *rects, ULONG count)
{
    ULONG r, y, x;
    UCHAR *base;
    RECT full;
    if (!rt || !VagRtCpuPtr(rt) || (rt->bpp != 32 && rt->bpp != 16) ||
        rt->pitch < (LONG)(rt->width * (rt->bpp / 8UL))) return;
    if (count == 0 || !rects) {
        full.left = 0;
        full.top = 0;
        full.right = (LONG)rt->width;
        full.bottom = (LONG)rt->height;
        rects = &full;
        count = 1;
    }
    base = VagRtCpuPtr(rt);
    for (r = 0; r < count; ++r) {
        LONG x0 = rects[r].left;
        LONG y0 = rects[r].top;
        LONG x1 = rects[r].right;
        LONG y1 = rects[r].bottom;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (LONG)rt->width) x1 = (LONG)rt->width;
        if (y1 > (LONG)rt->height) y1 = (LONG)rt->height;
        if (x1 <= x0 || y1 <= y0) continue;
        for (y = (ULONG)y0; y < (ULONG)y1; ++y) {
            UCHAR *row = base + y * rt->pitch;
            if (rt->bpp == 32) {
                ULONG *p32 = (ULONG *)row;
                for (x = (ULONG)x0; x < (ULONG)x1; ++x) p32[x] = color;
            } else {
                USHORT *p16 = (USHORT *)row;
                USHORT c16 = (USHORT)(((color >> 8) & 0xF800) |
                                      ((color >> 5) & 0x07E0) |
                                      ((color >> 3) & 0x001F));
                for (x = (ULONG)x0; x < (ULONG)x1; ++x) p16[x] = c16;
            }
        }
    }
}


typedef struct {
    ULONG posBytes;
    ULONG colorOff;
    ULONG specOff;
    ULONG normalOff;
    ULONG uvOff;
    ULONG uvOffs[8];
    ULONG uvSizes[8];
    ULONG texCount;
    BOOL hasColor;
    BOOL hasSpecular;
    BOOL hasNormal;
    BOOL hasUv;
    BOOL xyz;
} VAG_VTX_LAYOUT;

typedef struct {
    const UCHAR *vb;       /* base vertex stream */
    ULONG stride;
    ULONG primType;
    ULONG primCount;
    const UCHAR *ib;       /* NULL when non-indexed */
    ULONG ibStride;        /* 2 or 4 */
    LONG baseBytes;        /* byte offset added to indexed vertex address */
    ULONG legacyVerts;     /* valid legacy DP2 vertex span, zero for other paths */
    ULONG vbBytes;         /* full validated extent of the backing vertex span */
    ULONG vbStart;         /* byte offset of vb within that span */
    ULONG userVbBytes;     /* extent of immutable USERMEM tail, zero otherwise */
} VAG_DRAW_CALL;

static VOID VagGetVtxLayout(DWORD fvf, ULONG stride, VAG_VTX_LAYOUT *lay)
{
    ULONG off = 0, ti;
    ULONG posMask = fvf & VAG_FVF_POSITION_MASK;
    ULONG texCount = (fvf & VAG_FVF_TEXCOUNT_MASK) >> VAG_FVF_TEXCOUNT_SHIFT;
    ZeroBytes(lay, sizeof(*lay));
    if (posMask == VAG_FVF_XYZ) { off = 12UL; lay->xyz = TRUE; }
    else if (posMask == 0x0006UL) { off = 16UL; lay->xyz = TRUE; } /* XYZB1 */
    else if (posMask == 0x0008UL) { off = 20UL; lay->xyz = TRUE; } /* XYZB2 */
    else if (posMask == 0x000AUL) { off = 24UL; lay->xyz = TRUE; } /* XYZB3 */
    else if (posMask == 0x000CUL) { off = 28UL; lay->xyz = TRUE; } /* XYZB4 */
    else if (posMask == 0x000EUL) { off = 32UL; lay->xyz = TRUE; } /* XYZB5 */
    else off = 16UL; /* XYZRHW / TLVERTEX default */
    if (fvf & 0x0010UL) { /* D3DFVF_NORMAL */
        lay->hasNormal = TRUE;
        lay->normalOff = off;
        off += 12UL;
    }
    if (fvf & 0x0020UL) off += 4UL;  /* D3DFVF_PSIZE */
    lay->posBytes = off;
    if (fvf & VAG_FVF_DIFFUSE) {
        lay->hasColor = TRUE;
        lay->colorOff = off;
        off += 4UL;
    }
    if (fvf & VAG_FVF_SPECULAR) {
        lay->hasSpecular = TRUE;
        lay->specOff = off;
        off += 4UL;
    }
    if (texCount > 8UL) texCount = 8UL;
    lay->texCount = texCount;
    for (ti = 0; ti < texCount; ++ti) {
        ULONG szCode = (fvf >> (16UL + ti * 2UL)) & 3UL;
        ULONG bytes = (szCode == 0UL) ? 8UL : (szCode == 1UL ? 12UL : (szCode == 2UL ? 16UL : 4UL));
        lay->uvOffs[ti] = off;
        lay->uvSizes[ti] = bytes;
        off += bytes;
    }
    if (texCount && lay->uvSizes[0] >= 8UL) {
        lay->hasUv = TRUE;
        lay->uvOff = lay->uvOffs[0];
    }
    if (!fvf) {
        lay->posBytes = 16UL;
        lay->hasColor = TRUE;
        lay->colorOff = 16UL;
        if (stride >= 28UL) {
            lay->hasUv = TRUE;
            lay->uvOff = 20UL;
            lay->uvOffs[0] = 20UL;
            lay->uvSizes[0] = 8UL;
            lay->texCount = 1UL;
        } else if (stride >= 24UL) {
            lay->hasColor = FALSE;
            lay->hasUv = TRUE;
            lay->uvOff = 16UL;
            lay->uvOffs[0] = 16UL;
            lay->uvSizes[0] = 8UL;
            lay->texCount = 1UL;
        }
    }
    if (stride && lay->hasColor && lay->colorOff + 4UL > stride) lay->hasColor = FALSE;
    if (stride && lay->hasSpecular && lay->specOff + 4UL > stride) lay->hasSpecular = FALSE;
    if (stride && lay->hasNormal && lay->normalOff + 12UL > stride) lay->hasNormal = FALSE;
    if (stride) {
        for (ti = 0; ti < lay->texCount; ++ti) {
            if (lay->uvOffs[ti] + lay->uvSizes[ti] > stride) lay->uvSizes[ti] = 0UL;
        }
    }
    if (stride && lay->hasUv && lay->uvOff + 8UL > stride) lay->hasUv = FALSE;
}

static BOOL VagPrimIndices(ULONG primType, ULONG t, ULONG *i0, ULONG *i1, ULONG *i2)
{
    if (primType == 4UL) { /* D3DPT_TRIANGLELIST */
        *i0 = t * 3UL;
        *i1 = *i0 + 1UL;
        *i2 = *i0 + 2UL;
        return TRUE;
    }
    if (primType == 5UL) { /* D3DPT_TRIANGLESTRIP */
        if (t & 1UL) {
            *i0 = t + 1UL;
            *i1 = t;
            *i2 = t + 2UL;
        } else {
            *i0 = t;
            *i1 = t + 1UL;
            *i2 = t + 2UL;
        }
        return TRUE;
    }
    if (primType == 6UL) { /* D3DPT_TRIANGLEFAN */
        *i0 = 0UL;
        *i1 = t + 1UL;
        *i2 = t + 2UL;
        return TRUE;
    }
    return FALSE;
}

static ULONG VagReadIndex(const UCHAR *ib, ULONG ibStride, ULONG index)
{
    if (ibStride == 2UL) {
        return (ULONG)(*(const USHORT *)(ib + index * 2UL));
    }
    return *(const ULONG *)(ib + index * 4UL);
}

/* Compute the offset within the actual allocation, not the shifted stream
 * pointer. The signed base can legitimately cancel a positive stream offset. */
static BOOL VagVertexByteOffset(ULONG bytes, ULONG start, ULONG stride,
                                ULONG index, LONG baseBytes, ULONG *out)
{
    ULONGLONG indexed;
    LONGLONG off;
    if (!stride || start >= bytes) return FALSE;
    indexed = (ULONGLONG)index * stride;
    if (indexed > 0xFFFFFFFFUL) return FALSE;
    off = (LONGLONG)indexed + start + baseBytes;
    if (off < 0 || (ULONGLONG)off > bytes || stride > bytes - (ULONG)off)
        return FALSE;
    *out = (ULONG)off;
    return TRUE;
}

static const UCHAR *VagDrawVertex(const VAG_DRAW_CALL *dc, ULONG index)
{
    ULONG off;
    if (!VagVertexByteOffset(dc->vbBytes, dc->vbStart, dc->stride,
                             index, dc->baseBytes, &off))
        return NULL;
    return dc->vb - dc->vbStart + off;
}

static BOOL VagFetchTriVertices(const VAG_DRAW_CALL *dc, ULONG t,
                                const UCHAR **p0, const UCHAR **p1, const UCHAR **p2)
{
    ULONG i0, i1, i2;
    if (!VagPrimIndices(dc->primType, t, &i0, &i1, &i2)) return FALSE;
    if (dc->ib) {
        i0 = VagReadIndex(dc->ib, dc->ibStride, i0);
        i1 = VagReadIndex(dc->ib, dc->ibStride, i1);
        i2 = VagReadIndex(dc->ib, dc->ibStride, i2);
    }
    *p0 = VagDrawVertex(dc, i0);
    *p1 = VagDrawVertex(dc, i1);
    *p2 = VagDrawVertex(dc, i2);
    return *p0 && *p1 && *p2;
}

static BOOL VagAlphaPass(DWORD func, ULONG ref, ULONG alpha)
{
    switch (func) {
    case 1UL: return FALSE;          /* NEVER */
    case 2UL: return alpha < ref;    /* LESS */
    case 3UL: return alpha == ref;   /* EQUAL */
    case 4UL: return alpha <= ref;   /* LESSEQUAL */
    case 5UL: return alpha > ref;    /* GREATER */
    case 6UL: return alpha >= ref;   /* GREATEREQUAL */
    case 7UL: return alpha != ref;   /* NOTEQUAL */
    default:  return TRUE;           /* ALWAYS */
    }
}

static LONG FloatBitsToInt(DWORD bits)
{
    LONG sign = (bits & 0x80000000UL) ? -1 : 1;
    LONG exp = (LONG)((bits >> 23) & 0xFFUL) - 127;
    ULONG mant = (bits & 0x007FFFFFUL) | 0x00800000UL;
    LONG val;
    if (exp < 0) return 0;
    if (exp > 22) val = (LONG)(mant << (exp > 30 ? 30 - 23 : exp - 23));
    else val = (LONG)(mant >> (23 - exp));
    return sign * val;
}

static VOID RasterTriEx(VAG_SURF_ENTRY *rt, const VAG_VTX_LAYOUT *lay,
                        const UCHAR *p0, const UCHAR *p1, const UCHAR *p2,
                        DWORD atEnable, DWORD atFunc, DWORD atRef)
{
    LONG x0, y0, x1, y1, x2, y2;
    LONG minX, minY, maxX, maxY, x, y, area;
    ULONG color;
    UCHAR *base;
    if (!rt || !VagRtCpuPtr(rt) || (rt->bpp != 32 && rt->bpp != 16) ||
        rt->pitch < (LONG)(rt->width * (rt->bpp / 8UL))) return;
    color = lay->hasColor ? *(const ULONG *)(p0 + lay->colorOff) : 0xFFFFFFFFUL;
    if (atEnable && !VagAlphaPass(atFunc, atRef & 0xFFUL, (color >> 24) & 0xFFUL))
        return;
    x0 = FloatBitsToInt(*(const DWORD *)(p0 + 0));
    y0 = FloatBitsToInt(*(const DWORD *)(p0 + 4));
    x1 = FloatBitsToInt(*(const DWORD *)(p1 + 0));
    y1 = FloatBitsToInt(*(const DWORD *)(p1 + 4));
    x2 = FloatBitsToInt(*(const DWORD *)(p2 + 0));
    y2 = FloatBitsToInt(*(const DWORD *)(p2 + 4));
    area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (!area) return;
    minX = x0; if (x1 < minX) minX = x1; if (x2 < minX) minX = x2;
    minY = y0; if (y1 < minY) minY = y1; if (y2 < minY) minY = y2;
    maxX = x0; if (x1 > maxX) maxX = x1; if (x2 > maxX) maxX = x2;
    maxY = y0; if (y1 > maxY) maxY = y1; if (y2 > maxY) maxY = y2;
    if (minX < 0) minX = 0;
    if (minY < 0) minY = 0;
    if (maxX >= (LONG)rt->width) maxX = (LONG)rt->width - 1;
    if (maxY >= (LONG)rt->height) maxY = (LONG)rt->height - 1;
    base = VagRtCpuPtr(rt);
    for (y = minY; y <= maxY; ++y) {
        ULONG *row32 = (ULONG *)(base + y * rt->pitch);
        USHORT *row16 = (USHORT *)(base + y * rt->pitch);
        USHORT c16 = (USHORT)(((color >> 8) & 0xF800UL) |
                              ((color >> 5) & 0x07E0UL) |
                              ((color >> 3) & 0x001FUL));
        for (x = minX; x <= maxX; ++x) {
            LONG w0 = (x1 - x) * (y2 - y) - (x2 - x) * (y1 - y);
            LONG w1 = (x2 - x) * (y0 - y) - (x0 - x) * (y2 - y);
            LONG w2 = (x0 - x) * (y1 - y) - (x1 - x) * (y0 - y);
            BOOL in = (area > 0) ? (w0 >= 0 && w1 >= 0 && w2 >= 0)
                                 : (w0 <= 0 && w1 <= 0 && w2 <= 0);
            if (in) {
                if (rt->bpp == 32) row32[x] = color;
                else row16[x] = c16;
            }
        }
    }
}

static VOID VagRasterPrimitivesEx(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                                  const VAG_DRAW_CALL *dc, const VAG_VTX_LAYOUT *lay)
{
    ULONG t;
    DWORD *rs = ctx->rs;
    if (dc->stride < 2UL * sizeof(DWORD)) return;
    for (t = 0; t < dc->primCount; ++t) {
        const UCHAR *p0, *p1, *p2;
        if (!VagFetchTriVertices(dc, t, &p0, &p1, &p2)) return;
        RasterTriEx(rt, lay, p0, p1, p2,
                    rs[VAG_D3DRS_ALPHATESTENABLE],
                    rs[VAG_D3DRS_ALPHAFUNC],
                    rs[VAG_D3DRS_ALPHAREF]);
    }
}

static BOOL GuidEq(const GUID *a, const GUID *b)
{
    const ULONG *x = (const ULONG *)a;
    const ULONG *y = (const ULONG *)b;
    return x[0] == y[0] && x[1] == y[1] && x[2] == y[2] && x[3] == y[3];
}

static VOID ZeroBytes(PVOID buf, SIZE_T len)
{
    ULONG n = (ULONG)len;
    if (!n) return;
    __asm {
        mov edi, buf
        xor eax, eax
        mov ecx, n
        cld
        mov edx, ecx
        shr ecx, 2
        rep stosd
        mov ecx, edx
        and ecx, 3
        rep stosb
    }
}

static VOID CopyBytesDD(PVOID dst, const VOID *src, SIZE_T len)
{
    ULONG n = (ULONG)len;
    if (!n) return;
    __asm {
        mov edi, dst
        mov esi, src
        mov ecx, n
        cld
        mov eax, ecx
        shr ecx, 2
        rep movsd
        mov ecx, eax
        and ecx, 3
        rep movsb
    }
}

/* ---- Debug trace via QEMU isa-debugcon port 0xE9 (disabled by default) ---- */
#ifndef VAG_ENABLE_DBG_PORT
#define VAG_ENABLE_DBG_PORT 0
#endif

static VOID VagDbgStr(const char *s)
{
#if VAG_ENABLE_DBG_PORT
    while (*s) {
        UCHAR c = (UCHAR)*s++;
        __asm {
            mov al, c
            mov dx, 0xE9
            out dx, al
        }
    }
#else
    (void)s;
#endif
}

static VOID VagDbgHex(ULONG v)
{
#if VAG_ENABLE_DBG_PORT
    static const char hex[] = "0123456789abcdef";
    int i;
    for (i = 7; i >= 0; --i) {
        UCHAR c = (UCHAR)hex[(v >> (i * 4)) & 0xFUL];
        __asm {
            mov al, c
            mov dx, 0xE9
            out dx, al
        }
    }
#else
    (void)v;
#endif
}

/* ---- Programmable shader bookkeeping & multi-variant cache ---- */
static BOOL VagEnsureVarCaches(VAG_D3D_CTX *ctx)
{
    if (!ctx) return FALSE;
    if (!ctx->psVars) {
        ctx->psVars = (VAG_PS_VAR *)EngAllocMem(FL_ZERO_MEMORY,
                                                sizeof(VAG_PS_VAR) * VAG_PS_VAR_CAP,
                                                'pVgV');
        if (!ctx->psVars) return FALSE;
    }
    if (!ctx->vsVars) {
        ctx->vsVars = (VAG_VS_VAR *)EngAllocMem(FL_ZERO_MEMORY,
                                                sizeof(VAG_VS_VAR) * VAG_VS_VAR_CAP,
                                                'vVgV');
        if (!ctx->vsVars) return FALSE;
    }
    if (!ctx->ilVars) {
        ctx->ilVars = (VAG_IL_VAR *)EngAllocMem(FL_ZERO_MEMORY,
                                                sizeof(VAG_IL_VAR) * VAG_IL_VAR_CAP,
                                                'iVgV');
        if (!ctx->ilVars) return FALSE;
    }
    return TRUE;
}

static VOID VagReleaseIlsForVs(VAG_D3D_CTX *ctx, ULONGLONG vsId)
{
    ULONG i;
    VAG_NPT_RING *r = &ctx->nptRing;
    if (!ctx->ilVars || !vsId) return;
    for (i = 0; i < VAG_IL_VAR_CAP; ++i) {
        VAG_IL_VAR *iv = &ctx->ilVars[i];
        if (iv->used && iv->vsId == vsId) {
            if (r->open && iv->nptIlId) {
                VagNptCmdRelease(r, iv->nptIlId);
                ++g_detail.shaderReleases;
            }
            ZeroBytes(iv, sizeof(*iv));
        }
    }
}

static VOID VagShaderFreeVariants(VAG_D3D_CTX *ctx, DWORD handle, ULONG gen)
{
    ULONG i;
    VAG_NPT_RING *r = &ctx->nptRing;
    if (!ctx || !handle || !gen) return;
    if (ctx->psVars) {
        for (i = 0; i < VAG_PS_VAR_CAP; ++i) {
            VAG_PS_VAR *pv = &ctx->psVars[i];
            if (pv->used && pv->handle == handle && pv->gen == gen) {
                if (r->open && pv->nptPsId) {
                    VagNptCmdRelease(r, pv->nptPsId);
                    ++g_detail.shaderReleases;
                }
                ZeroBytes(pv, sizeof(*pv));
            }
        }
    }
    if (ctx->vsVars) {
        for (i = 0; i < VAG_VS_VAR_CAP; ++i) {
            VAG_VS_VAR *vv = &ctx->vsVars[i];
            if (vv->used && vv->handle == handle && vv->gen == gen) {
                VagReleaseIlsForVs(ctx, vv->nptVsId);
                if (r->open && vv->nptVsId) {
                    VagNptCmdRelease(r, vv->nptVsId);
                    ++g_detail.shaderReleases;
                }
                if (vv->sigDxbc) EngFreeMem(vv->sigDxbc);
                ZeroBytes(vv, sizeof(*vv));
            }
        }
    }
    if (ctx->ilVars) {
        for (i = 0; i < VAG_IL_VAR_CAP; ++i) {
            VAG_IL_VAR *iv = &ctx->ilVars[i];
            if (iv->used && iv->vsHandle == handle && iv->vsGen == gen) {
                if (r->open && iv->nptIlId) {
                    VagNptCmdRelease(r, iv->nptIlId);
                    ++g_detail.shaderReleases;
                }
                ZeroBytes(iv, sizeof(*iv));
            }
        }
    }
}

static VOID VagDeclInvalidateIl(VAG_D3D_CTX *ctx, DWORD declHandle)
{
    ULONG i;
    VAG_NPT_RING *r = &ctx->nptRing;
    if (!ctx || !ctx->ilVars || !declHandle) return;
    for (i = 0; i < VAG_IL_VAR_CAP; ++i) {
        VAG_IL_VAR *iv = &ctx->ilVars[i];
        if (iv->used && iv->declHandle == declHandle) {
            if (r->open && iv->nptIlId) {
                VagNptCmdRelease(r, iv->nptIlId);
                ++g_detail.shaderReleases;
            }
            ZeroBytes(iv, sizeof(*iv));
        }
    }
}

static VOID VagFreeAllVarCaches(VAG_D3D_CTX *ctx)
{
    ULONG i;
    VAG_NPT_RING *r = &ctx->nptRing;
    if (ctx->ilVars) {
        for (i = 0; i < VAG_IL_VAR_CAP; ++i) {
            if (ctx->ilVars[i].used && r->open && ctx->ilVars[i].nptIlId) {
                VagNptCmdRelease(r, ctx->ilVars[i].nptIlId);
                ++g_detail.shaderReleases;
            }
        }
        EngFreeMem(ctx->ilVars);
        ctx->ilVars = NULL;
    }
    if (ctx->vsVars) {
        for (i = 0; i < VAG_VS_VAR_CAP; ++i) {
            if (ctx->vsVars[i].used) {
                if (r->open && ctx->vsVars[i].nptVsId) {
                    VagNptCmdRelease(r, ctx->vsVars[i].nptVsId);
                    ++g_detail.shaderReleases;
                }
                if (ctx->vsVars[i].sigDxbc) EngFreeMem(ctx->vsVars[i].sigDxbc);
            }
        }
        EngFreeMem(ctx->vsVars);
        ctx->vsVars = NULL;
    }
    if (ctx->psVars) {
        for (i = 0; i < VAG_PS_VAR_CAP; ++i) {
            if (ctx->psVars[i].used && r->open && ctx->psVars[i].nptPsId) {
                VagNptCmdRelease(r, ctx->psVars[i].nptPsId);
                ++g_detail.shaderReleases;
            }
        }
        EngFreeMem(ctx->psVars);
        ctx->psVars = NULL;
    }
}

static VAG_PS_VAR *VagPsVarLookup(VAG_D3D_CTX *ctx, DWORD handle, ULONG gen,
                                  UCHAR alphaFunc, ULONG boundTexMask,
                                  UCHAR fp16Rt, ULONG opaqueTexMask, ULONG texDimMask)
{
    ULONG i;
    if (!ctx->psVars) return NULL;
    if (ctx->lastPsVarIdx < VAG_PS_VAR_CAP) {
        VAG_PS_VAR *pv = &ctx->psVars[ctx->lastPsVarIdx];
        if (pv->used && pv->handle == handle && pv->gen == gen &&
            pv->alphaFunc == alphaFunc && pv->boundTexMask == boundTexMask &&
            pv->fp16Rt == fp16Rt && pv->opaqueTexMask == opaqueTexMask &&
            pv->texDimMask == texDimMask) {
            pv->lastUse = ++ctx->varClock;
            return pv;
        }
    }
    for (i = 0; i < VAG_PS_VAR_CAP; ++i) {
        VAG_PS_VAR *pv = &ctx->psVars[i];
        if (pv->used && pv->handle == handle && pv->gen == gen &&
            pv->alphaFunc == alphaFunc && pv->boundTexMask == boundTexMask &&
            pv->fp16Rt == fp16Rt && pv->opaqueTexMask == opaqueTexMask &&
            pv->texDimMask == texDimMask) {
            ctx->lastPsVarIdx = i;
            pv->lastUse = ++ctx->varClock;
            return pv;
        }
    }
    return NULL;
}

static VAG_PS_VAR *VagPsVarAlloc(VAG_D3D_CTX *ctx)
{
    ULONG i, victim = 0, oldest = 0xFFFFFFFFUL;
    VAG_PS_VAR *pv;
    for (i = 0; i < VAG_PS_VAR_CAP; ++i) {
        if (!ctx->psVars[i].used) return &ctx->psVars[i];
        if (ctx->psVars[i].lastUse < oldest) {
            oldest = ctx->psVars[i].lastUse;
            victim = i;
        }
    }
    pv = &ctx->psVars[victim];
    if (ctx->nptRing.open && pv->nptPsId) {
        VagNptCmdRelease(&ctx->nptRing, pv->nptPsId);
        ++g_detail.shaderReleases;
    }
    ++g_cacheStats.psEvict;
    ZeroBytes(pv, sizeof(*pv));
    return pv;
}

static VAG_VS_VAR *VagVsVarLookup(VAG_D3D_CTX *ctx, DWORD handle, ULONG gen,
                                  USHORT wantMask, ULONG clipPlaneMask,
                                  const UCHAR inputCompType[16])
{
    ULONG i, k;
    if (!ctx->vsVars) return NULL;
    for (i = 0; i < VAG_VS_VAR_CAP; ++i) {
        VAG_VS_VAR *vv = &ctx->vsVars[i];
        if (vv->used && vv->handle == handle && vv->gen == gen &&
            vv->wantMask == wantMask && vv->clipPlaneMask == clipPlaneMask) {
            BOOL same = TRUE;
            for (k = 0; k < 16UL; ++k) {
                if (vv->inputCompType[k] != inputCompType[k]) { same = FALSE; break; }
            }
            if (same) {
                vv->lastUse = ++ctx->varClock;
                return vv;
            }
        }
    }
    return NULL;
}

static VAG_VS_VAR *VagVsVarAlloc(VAG_D3D_CTX *ctx)
{
    ULONG i, victim = 0, oldest = 0xFFFFFFFFUL;
    VAG_VS_VAR *vv;
    for (i = 0; i < VAG_VS_VAR_CAP; ++i) {
        if (!ctx->vsVars[i].used) return &ctx->vsVars[i];
        if (ctx->vsVars[i].lastUse < oldest) {
            oldest = ctx->vsVars[i].lastUse;
            victim = i;
        }
    }
    vv = &ctx->vsVars[victim];
    VagReleaseIlsForVs(ctx, vv->nptVsId);
    if (ctx->nptRing.open && vv->nptVsId) {
        VagNptCmdRelease(&ctx->nptRing, vv->nptVsId);
        ++g_detail.shaderReleases;
    }
    if (vv->sigDxbc) EngFreeMem(vv->sigDxbc);
    ++g_cacheStats.vsEvict;
    ZeroBytes(vv, sizeof(*vv));
    return vv;
}

static VAG_IL_VAR *VagIlVarLookup(VAG_D3D_CTX *ctx, ULONGLONG vsId,
                                  DWORD declHandle, ULONG declGen)
{
    ULONG i;
    if (!ctx->ilVars) return NULL;
    for (i = 0; i < VAG_IL_VAR_CAP; ++i) {
        VAG_IL_VAR *iv = &ctx->ilVars[i];
        if (iv->used && iv->vsId == vsId &&
            iv->declHandle == declHandle && iv->declGen == declGen) {
            iv->lastUse = ++ctx->varClock;
            return iv;
        }
    }
    return NULL;
}

static VAG_IL_VAR *VagIlVarAlloc(VAG_D3D_CTX *ctx)
{
    ULONG i, victim = 0, oldest = 0xFFFFFFFFUL;
    VAG_IL_VAR *iv;
    for (i = 0; i < VAG_IL_VAR_CAP; ++i) {
        if (!ctx->ilVars[i].used) return &ctx->ilVars[i];
        if (ctx->ilVars[i].lastUse < oldest) {
            oldest = ctx->ilVars[i].lastUse;
            victim = i;
        }
    }
    iv = &ctx->ilVars[victim];
    if (ctx->nptRing.open && iv->nptIlId) {
        VagNptCmdRelease(&ctx->nptRing, iv->nptIlId);
        ++g_detail.shaderReleases;
    }
    ++g_cacheStats.ilEvict;
    ZeroBytes(iv, sizeof(*iv));
    return iv;
}

static VOID VagShaderBlobFree(VAG_D3D_CTX *ctx, VAG_SHADER_BLOB *b)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    if (!b) return;
    if (b->handle && b->gen)
        VagShaderFreeVariants(ctx, b->handle, b->gen);
    if (r->open) {
        if (b->nptIlId) { VagNptCmdRelease(r, b->nptIlId); ++g_detail.shaderReleases; }
        if (b->nptVsId) { VagNptCmdRelease(r, b->nptVsId); ++g_detail.shaderReleases; }
        if (b->nptPsId) { VagNptCmdRelease(r, b->nptPsId); ++g_detail.shaderReleases; }
    }
    if (b->tokens) { EngFreeMem(b->tokens); --g_detail.tokens; }
    b->tokens = NULL;
    b->codeBytes = 0;
    b->handle = 0;
    b->gen = 0;
    b->parsed = NULL;
    b->nptPsId = 0;
    b->nptVsId = 0;
    b->nptIlId = 0;
    b->cachedDeclHandle = 0;
    b->psInMask = 0;
    b->compiledPsInMask = 0;
    b->usesTexMask = 0;
    b->active = FALSE;
}

static VAG_SHADER_BLOB *VagShaderFindMru(VAG_SHADER_BLOB *tab, ULONG n, DWORD handle,
                                         BOOL create, ULONG *mru)
{
    ULONG i;
    VAG_SHADER_BLOB *freeSlot = NULL;
    if (mru && *mru < n && tab[*mru].active && tab[*mru].handle == handle)
        return &tab[*mru];
    for (i = 0; i < n; ++i) {
        if (tab[i].active && tab[i].handle == handle) {
            if (mru) *mru = i;
            return &tab[i];
        }
        if (!tab[i].active && !freeSlot) freeSlot = &tab[i];
    }
    if (!create) return NULL;
    return freeSlot;
}

static VAG_SHADER_BLOB *VagShaderFind(VAG_SHADER_BLOB *tab, ULONG n, DWORD handle, BOOL create)
{
    return VagShaderFindMru(tab, n, handle, create, NULL);
}

static BOOL VagShaderCreateEx(VAG_D3D_CTX *ctx, VAG_SHADER_BLOB *tab, ULONG n, DWORD handle,
                              const UCHAR *code, DWORD codeBytes, const char *tag)
{
    VAG_SHADER_BLOB *b = VagShaderFind(tab, n, handle, TRUE);
    UINT *buf;
    VagDbgStr(tag); VagDbgStr(" create h="); VagDbgHex(handle);
    VagDbgStr(" bytes="); VagDbgHex(codeBytes);
    if (code && codeBytes >= 4) {
        VagDbgStr(" tok0="); VagDbgHex(*(const DWORD *)code);
    }
    VagDbgStr("\n");
    if (!b) { ++g_stats.shaderFail; return FALSE; }
    buf = (UINT *)EngAllocMem(0, codeBytes ? codeBytes : 4UL, 'shVg');
    if (!buf) { ++g_stats.shaderFail; return FALSE; }
    if (code && codeBytes) CopyBytesDD(buf, code, codeBytes);
    VagShaderBlobFree(ctx, b);
    b->tokens = buf;
    ++g_detail.tokens;
    b->codeBytes = codeBytes;
    b->handle = handle;
    b->gen = ++ctx->nextShaderGen;
    if (!b->gen) b->gen = ++ctx->nextShaderGen;
    b->active = TRUE;
    return TRUE;
}

static VOID VagShaderCreate(VAG_D3D_CTX *ctx, VAG_SHADER_BLOB *tab, ULONG n, DWORD handle,
                            const UCHAR *code, DWORD codeBytes, const char *tag)
{
    (VOID)VagShaderCreateEx(ctx, tab, n, handle, code, codeBytes, tag);
}

static VOID VagShaderDelete(VAG_D3D_CTX *ctx, VAG_SHADER_BLOB *tab, ULONG n, DWORD handle, const char *tag)
{
    VAG_SHADER_BLOB *b = VagShaderFind(tab, n, handle, FALSE);
    VagDbgStr(tag); VagDbgStr(" delete h="); VagDbgHex(handle); VagDbgStr("\n");
    if (b) VagShaderBlobFree(ctx, b);
}

static VOID VagFfVsInvalidateDecl(VAG_D3D_CTX *ctx, DWORD handle)
{
    ULONG fi;
    if (!ctx || !handle) return;
    for (fi = 0; fi < VAG_MAX_FF_VS_CACHE; ++fi) {
        if (ctx->ffVsCache[fi].declHandle == handle) {
            if (ctx->ffVsCache[fi].ilId && ctx->nptRing.open)
                VagNptCmdRelease(&ctx->nptRing, ctx->ffVsCache[fi].ilId);
            if (ctx->ffVsCache[fi].vsId && ctx->nptRing.open)
                VagNptCmdRelease(&ctx->nptRing, ctx->ffVsCache[fi].vsId);
            ZeroBytes(&ctx->ffVsCache[fi], sizeof(ctx->ffVsCache[fi]));
        }
    }
}

/* The DP2 handle is a runtime identity, not bounded by the driver's
 * initial cache size. Keep every live declaration until DELETE or
 * context teardown; never evict a live declaration to make room. The
 * owner scope serializes table growth and all reads within this context. */
static BOOL VagVsDeclCreateEx(VAG_D3D_CTX *ctx, DWORD handle, DWORD numEl, const VAG_VTXELEM *el)
{
    ULONG i;
    VAG_VS_DECL_BLOB *slot = NULL;
    if (!ctx || !handle || !el || !numEl || numEl > VAG_MAX_DECL_ELEMS ||
        ctx->nextDeclGen == 0xFFFFFFFFUL)
        return FALSE;
    for (i = 0; i < ctx->vsDeclCap; ++i) {
        if (ctx->vsDecls[i].active && ctx->vsDecls[i].handle == handle) {
            slot = &ctx->vsDecls[i]; break;
        }
        if (!ctx->vsDecls[i].active && !slot) slot = &ctx->vsDecls[i];
    }
    if (!slot) {
        ULONG oldCap = ctx->vsDeclCap;
        ULONG newCap = oldCap ? oldCap * 2UL : VAG_INITIAL_VS_DECLS;
        VAG_VS_DECL_BLOB *grown;
        if (oldCap >= VAG_MAX_VS_DECLS || newCap > VAG_MAX_VS_DECLS) return FALSE;
        grown = (VAG_VS_DECL_BLOB *)EngAllocMem(FL_ZERO_MEMORY,
            newCap * sizeof(*grown), 'dVgV');
        if (!grown) return FALSE;
        if (ctx->vsDecls) {
            CopyBytesDD(grown, ctx->vsDecls, oldCap * sizeof(*grown));
            EngFreeMem(ctx->vsDecls);
        }
        ctx->vsDecls = grown;
        ctx->vsDeclCap = newCap;
        slot = &grown[oldCap];
    }
    VagFfVsInvalidateDecl(ctx, handle);
    VagDeclInvalidateIl(ctx, handle);
    VagDbgStr("vsdecl create h="); VagDbgHex(handle);
    VagDbgStr(" n="); VagDbgHex(numEl); VagDbgStr("\n");
    ZeroBytes(slot, sizeof(*slot));
    slot->handle = handle;
    slot->gen = ++ctx->nextDeclGen;
    slot->count = numEl;
    for (i = 0; i < slot->count; ++i) {
        slot->elems[i] = el[i];
        VagDbgStr("  el usage="); VagDbgHex(el[i].usage);
        VagDbgStr(" idx="); VagDbgHex(el[i].usageIndex);
        VagDbgStr(" type="); VagDbgHex(el[i].type);
        VagDbgStr(" off="); VagDbgHex(el[i].offset);
        VagDbgStr(" stm="); VagDbgHex(el[i].stream);
        VagDbgStr("\n");
    }
    slot->active = TRUE;
    return TRUE;
}

static VOID VagVsdRegToUsage(ULONG reg, BYTE *outUsage, BYTE *outIdx)
{
    static const BYTE kUsage[16] = {
        0, 1, 7, 3, 4, 10, 10, 5, 5, 5, 5, 5, 5, 5, 5, 6
    };
    static const BYTE kIdx[16] = {
        0, 0, 0, 0, 0, 0, 1, 0, 1, 2, 3, 4, 5, 6, 7, 0
    };
    if (reg < 16UL) { *outUsage = kUsage[reg]; *outIdx = kIdx[reg]; }
    else { *outUsage = 5; *outIdx = 0; }
}

static BYTE VagVsdtToDeclType(ULONG dt, ULONG *outSize)
{
    switch (dt) {
    case 0UL: *outSize = 4UL; return 0;  /* FLOAT1 */
    case 1UL: *outSize = 8UL; return 1;  /* FLOAT2 */
    case 2UL: *outSize = 12UL; return 2; /* FLOAT3 */
    case 3UL: *outSize = 16UL; return 3; /* FLOAT4 */
    case 4UL: *outSize = 4UL; return 4;  /* D3DCOLOR */
    case 5UL: *outSize = 4UL; return 5;  /* UBYTE4 */
    case 6UL: *outSize = 4UL; return 6;  /* SHORT2 */
    case 7UL: *outSize = 8UL; return 7;  /* SHORT4 */
    default:  *outSize = 0UL; return 0xFF;
    }
}

static BOOL VagCreateVs8(VAG_D3D_CTX *ctx, DWORD handle,
                         const DWORD *declToks, ULONG declBytes,
                         const UCHAR *code, ULONG codeBytes)
{
    VAG_VTXELEM elems[VAG_MAX_DECL_ELEMS];
    BYTE declUsage[16], declIdx[16];
    ULONG declMask = 0, nElems = 0, curStream = 0, curOff = 0;
    ULONG declCount = declBytes / 4UL, di = 0;
    BOOL sawEnd = FALSE;
    const UCHAR *useCode = code;
    ULONG useCodeBytes = codeBytes;
    DWORD *patched = NULL;
    BOOL ok = FALSE;

    if (!ctx || !handle || !declToks || (declBytes & 3UL) != 0 || declCount == 0)
        return FALSE;
    ZeroBytes(elems, sizeof(elems));
    ZeroBytes(declUsage, sizeof(declUsage));
    ZeroBytes(declIdx, sizeof(declIdx));
    while (di < declCount) {
        DWORD tok = declToks[di++];
        ULONG type = (tok >> 29) & 0x7UL;
        if (type == 7UL) { /* D3DVSD_TOKEN_END */
            sawEnd = TRUE;
            break;
        } else if (type == 0UL) { /* NOP */
            continue;
        } else if (type == 1UL) { /* STREAM */
            if (tok & 0x10000000UL) return FALSE; /* tessellator stream */
            curStream = tok & 0x0FUL;
            curOff = 0;
        } else if (type == 2UL) { /* STREAMDATA */
            if (tok & 0x10000000UL) { /* SKIP */
                ULONG skipDwords = (tok >> 16) & 0x0FUL;
                curOff += skipDwords * 4UL;
            } else {
                ULONG reg = tok & 0x1FUL; /* WDK 5-bit register mask */
                ULONG dt = (tok >> 16) & 0x0FUL;
                ULONG sz = 0;
                BYTE declType = VagVsdtToDeclType(dt, &sz);
                BYTE usage = 0, uidx = 0;
                if (reg >= 16UL || declType == 0xFF || nElems >= VAG_MAX_DECL_ELEMS - 1UL)
                    return FALSE;
                VagVsdRegToUsage(reg, &usage, &uidx);
                elems[nElems].stream = (WORD)curStream;
                elems[nElems].offset = (WORD)curOff;
                elems[nElems].type = declType;
                elems[nElems].method = 0;
                elems[nElems].usage = usage;
                elems[nElems].usageIndex = uidx;
                ++nElems;
                declMask |= (1UL << reg);
                declUsage[reg] = usage;
                declIdx[reg] = uidx;
                curOff += sz;
            }
        } else if (type == 4UL) { /* CONSTMEM: WDK _Count (4 bits, no +1) */
            ULONG count = (tok >> 25) & 0x0FUL;
            ULONG addr = tok & 0x7FUL;
            ULONG needDwords = count * 4UL;
            if (needDwords > declCount - di || addr + count > VAG_VS_CONST_F)
                return FALSE;
            /* Load inline declaration constants directly into vsConstF. */
            if (count) {
                CopyBytesDD(ctx->vsConstF[addr], &declToks[di], needDwords * 4UL);
                ctx->sm2VsFloatCbs.validMask &= (1UL << VagFloatCbSlot(addr + 1UL)) - 1UL;
            }
            di += needDwords;
        } else {
            /* TESSELLATOR(3), EXT(5) or reserved: reject cleanly */
            return FALSE;
        }
    }
    if (!sawEnd) return FALSE;
    /* Append D3DDECL_END terminator */
    elems[nElems].stream = 0xFF;
    elems[nElems].offset = 0;
    elems[nElems].type = 17; /* D3DDECLTYPE_UNUSED */
    elems[nElems].method = 0;
    elems[nElems].usage = 0;
    elems[nElems].usageIndex = 0;
    ++nElems;

    if (code && codeBytes) {
        ULONG funcCount = codeBytes / 4UL, k, hasDcl = 0, hasEnd = 0, nDcl = 0;
        const DWORD *pFunc = (const DWORD *)code;
        if ((codeBytes & 3UL) != 0 || funcCount < 2UL) return FALSE;
        for (k = 1UL; k < funcCount; ++k) {
            DWORD op = pFunc[k] & 0xFFFFUL;
            if (op == 0x001FUL) hasDcl = 1UL; /* D3DSIO_DCL */
            if (op == 0xFFFFUL) { hasEnd = 1UL; break; } /* D3DSIO_END */
        }
        if (!hasEnd) return FALSE;
        if (!hasDcl && declMask) {
            ULONG reg;
            for (reg = 0; reg < 16UL; ++reg) if (declMask & (1UL << reg)) ++nDcl;
            useCodeBytes = (funcCount + nDcl * 3UL) * 4UL;
            patched = (DWORD *)EngAllocMem(0, useCodeBytes, 'v8Vg');
            if (!patched) return FALSE;
            {
                ULONG w = 0;
                patched[w++] = pFunc[0];
                for (reg = 0; reg < 16UL; ++reg) {
                    if (!(declMask & (1UL << reg))) continue;
                    patched[w++] = 0x0200001FUL; /* D3DSIO_DCL, length 2 */
                    patched[w++] = 0x80000000UL | (declUsage[reg] & 0x1FUL) |
                                   (((ULONG)declIdx[reg] & 0x0FUL) << 16);
                    patched[w++] = 0x900F0000UL | reg; /* D3DSPR_INPUT vR */
                }
                for (k = 1UL; k < funcCount; ++k) patched[w++] = pFunc[k];
            }
            useCode = (const UCHAR *)patched;
        }
        if (!VagShaderCreateEx(ctx, ctx->vsFuncs, VAG_MAX_SHADERS, handle,
                               useCode, useCodeBytes, "vs8")) {
            if (patched) EngFreeMem(patched);
            return FALSE;
        }
        if (patched) EngFreeMem(patched);
    }
    ok = VagVsDeclCreateEx(ctx, handle, nElems, elems);
    if (!ok) {
        if (code && codeBytes)
            VagShaderDelete(ctx, ctx->vsFuncs, VAG_MAX_SHADERS, handle, "vs8");
        return FALSE;
    }
    ++g_dp2Diag.vs8Create;
    return TRUE;
}

static VOID VagSetVs8(VAG_D3D_CTX *ctx, DWORD handle)
{
    if (!handle) {
        ctx->curVsDeclHandle = 0;
        ctx->curVsFuncHandle = 0;
        ctx->hasVs8 = FALSE;
        return;
    }
    if ((handle & 1UL) == 0UL) {
        /* Even handle = legacy FVF code */
        ctx->fvf = handle;
        ctx->curVsDeclHandle = 0;
        ctx->curVsFuncHandle = 0;
        ctx->hasVs8 = FALSE;
        ++g_dp2Diag.fvfSet;
    } else {
        /* Odd handle = combined D3D8 vertex shader object (decl + optional vs_1_1) */
        ctx->curVsDeclHandle = handle;
        ctx->curVsFuncHandle = VagShaderFind(ctx->vsFuncs, VAG_MAX_SHADERS, handle, FALSE) ? handle : 0;
        ctx->hasVs8 = TRUE;
        ++g_dp2Diag.vs8Set;
    }
}

static VOID VagVsDeclDelete(VAG_D3D_CTX *ctx, DWORD handle);

static VOID VagDeleteVs8(VAG_D3D_CTX *ctx, DWORD handle)
{
    if (ctx->curVsDeclHandle == handle) ctx->curVsDeclHandle = 0;
    if (ctx->curVsFuncHandle == handle) ctx->curVsFuncHandle = 0;
    if (ctx->hasVs8 && !ctx->curVsDeclHandle) ctx->hasVs8 = FALSE;
    VagShaderDelete(ctx, ctx->vsFuncs, VAG_MAX_SHADERS, handle, "vs8");
    VagVsDeclDelete(ctx, handle);
    ++g_dp2Diag.vs8Delete;
}

static VOID VagVsDeclDelete(VAG_D3D_CTX *ctx, DWORD handle)
{
    ULONG i;
    VagFfVsInvalidateDecl(ctx, handle);
    VagDeclInvalidateIl(ctx, handle);
    VagDbgStr("vsdecl delete h="); VagDbgHex(handle); VagDbgStr("\n");
    for (i = 0; i < ctx->vsDeclCap; ++i) {
        if (ctx->vsDecls[i].active && ctx->vsDecls[i].handle == handle) {
            ZeroBytes(&ctx->vsDecls[i], sizeof(ctx->vsDecls[i]));
        }
    }
}

/* ---- DirectDraw Core Callbacks ---- */

static DWORD APIENTRY VagDD_CanCreateSurface(PDD_CANCREATESURFACEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

#ifndef DDPF_BUMPDUDV
#define DDPF_BUMPDUDV 0x00080000UL
#endif

static VOID VagSurfaceFormatInfo(const DD_SURFACE_GLOBAL *g, ULONG fallbackBits,
                                 ULONG *outDxgi, ULONG *outBpp,
                                 ULONG *outBc, ULONG *outEnc)
{
    ULONG dxgi = 0, bpp = 0, bc = 0, enc = VAG_UPLOAD_RAW;
    const DDPIXELFORMAT *pf;
    if (!g) {
        if (outDxgi) *outDxgi = 0;
        if (outBpp) *outBpp = fallbackBits ? fallbackBits : 32UL;
        if (outBc) *outBc = 0;
        if (outEnc) *outEnc = VAG_UPLOAD_RAW;
        return;
    }
    pf = &g->ddpfSurface;
    if (pf->dwFlags & DDPF_FOURCC) {
        switch (pf->dwFourCC) {
        case 0x31545844UL: dxgi = 71UL; bc = 71UL; bpp = 4UL; enc = VAG_UPLOAD_BC; break;
        case 0x33545844UL: dxgi = 74UL; bc = 74UL; bpp = 8UL; enc = VAG_UPLOAD_BC; break;
        case 0x35545844UL: dxgi = 77UL; bc = 77UL; bpp = 8UL; enc = VAG_UPLOAD_BC; break;
        case 114UL: dxgi = VAG_DXGI_FORMAT_R32_FLOAT; bpp = 32UL; break;
        case 111UL: dxgi = VAG_DXGI_FORMAT_R16_FLOAT; bpp = 16UL; break;
        case 112UL: dxgi = VAG_DXGI_FORMAT_R16G16_FLOAT; bpp = 32UL; break;
        case 113UL: dxgi = VAG_DXGI_FORMAT_R16G16B16A16_FLOAT; bpp = 64UL; break;
        case 115UL: dxgi = VAG_DXGI_FORMAT_R32G32_FLOAT; bpp = 64UL; break;
        case 116UL: dxgi = VAG_DXGI_FORMAT_R32G32B32A32_FLOAT; bpp = 128UL; break;
        case 60UL:  dxgi = VAG_DXGI_FORMAT_R8G8_SNORM; bpp = 16UL; break; /* V8U8 */
        case 63UL:  dxgi = VAG_DXGI_FORMAT_R8G8B8A8_SNORM; bpp = 32UL; break; /* Q8W8V8U8 */
        case 34UL:  dxgi = VAG_DXGI_FORMAT_R16G16_UNORM; bpp = 32UL; break;
        case 36UL:  dxgi = VAG_DXGI_FORMAT_R16G16B16A16_UNORM; bpp = 64UL; break;
        case 75UL:  dxgi = VAG_DXGI_FORMAT_D24_UNORM_S8_UINT; bpp = 32UL; break;
        case 77UL:  dxgi = VAG_DXGI_FORMAT_D24_UNORM_S8_UINT; bpp = 32UL; break;
        case 80UL:  dxgi = VAG_DXGI_FORMAT_D16_UNORM; bpp = 16UL; break;
        case 81UL:  dxgi = 11UL; bpp = 16UL; enc = VAG_UPLOAD_L16; break; /* R16G16B16A16_UNORM */
        default: break;
        }
    } else if (pf->dwFlags & DDPF_ZBUFFER) {
        bpp = pf->dwRGBBitCount ? pf->dwRGBBitCount : 32UL;
        if (bpp == 16UL) dxgi = VAG_DXGI_FORMAT_D16_UNORM;
        else { dxgi = VAG_DXGI_FORMAT_D24_UNORM_S8_UINT; bpp = 32UL; }
    } else if (pf->dwFlags & DDPF_BUMPDUDV) {
        bpp = pf->dwRGBBitCount ? pf->dwRGBBitCount : 16UL;
        if (bpp == 16UL) dxgi = VAG_DXGI_FORMAT_R8G8_SNORM;
        else if (bpp == 32UL) dxgi = VAG_DXGI_FORMAT_R8G8B8A8_SNORM;
    } else if (pf->dwFlags & DDPF_LUMINANCE) {
        bpp = pf->dwRGBBitCount ? pf->dwRGBBitCount : 8UL;
        if (bpp == 8UL || (bpp == 16UL && pf->dwRGBAlphaBitMask == 0xFF00UL)) {
            dxgi = VAG_DXGI_FORMAT_B8G8R8A8_UNORM;
            enc = VAG_UPLOAD_LUMINANCE;
        } else if (bpp == 16UL) {
            dxgi = 11UL; /* R16G16B16A16_UNORM */
            enc = VAG_UPLOAD_L16;
        }
    } else if ((pf->dwFlags & DDPF_ALPHA) && !(pf->dwFlags & DDPF_RGB)) {
        bpp = 8UL;
        dxgi = 65UL; /* DXGI_FORMAT_A8_UNORM */
    } else {
        bpp = pf->dwRGBBitCount;
        if (!bpp) bpp = fallbackBits ? fallbackBits : 32UL;
        if (bpp == 32UL) {
            dxgi = VAG_DXGI_FORMAT_B8G8R8A8_UNORM;
            if ((pf->dwFlags & (DDPF_RGB | DDPF_ALPHAPIXELS)) == DDPF_RGB &&
                !pf->dwRGBAlphaBitMask) {
                enc = VAG_UPLOAD_XRGB;
            }
        } else if (bpp == 16UL) {
            if (pf->dwRGBAlphaBitMask == 0x8000UL) {
                dxgi = VAG_DXGI_FORMAT_B5G5R5A1_UNORM;
            } else if (pf->dwRGBAlphaBitMask == 0xF000UL) {
                dxgi = VAG_DXGI_FORMAT_B4G4R4A4_UNORM;
            } else if (pf->dwRBitMask == 0x7C00UL && !pf->dwRGBAlphaBitMask) {
                dxgi = VAG_DXGI_FORMAT_B5G5R5A1_UNORM;
                enc = VAG_UPLOAD_XRGB;
            } else {
                dxgi = VAG_DXGI_FORMAT_B5G6R5_UNORM;
            }
        }
    }
    if (!bpp) bpp = fallbackBits ? fallbackBits : 32UL;
    if (outDxgi) *outDxgi = dxgi;
    if (outBpp) *outBpp = bpp;
    if (outBc) *outBc = bc;
    if (outEnc) *outEnc = enc;
}

static ULONG VagBC(const DD_SURFACE_GLOBAL *g)
{
    ULONG bc = 0;
    VagSurfaceFormatInfo(g, 32UL, NULL, NULL, &bc, NULL);
    return bc;
}

static BOOL VagReserveOwnedBytes(ULONG n)
{
    BOOL ok;
    EngAcquireSemaphore(g_registryLock);
    ok = n && n <= VAG_SURFACE_ALLOC_MAX &&
        n <= VAG_SURFACE_ALLOC_BUDGET-g_surfaceAllocBytes;
    if (ok) g_surfaceAllocBytes += n;
    EngReleaseSemaphore(g_registryLock);
    return ok;
}

static VOID VagReleaseOwnedBytes(ULONG n)
{
    EngAcquireSemaphore(g_registryLock);
    if (n <= g_surfaceAllocBytes) g_surfaceAllocBytes -= n;
    EngReleaseSemaphore(g_registryLock);
}

static VOID VagNoteOwnedAlloc(ULONG bytes)
{
    ULONG kb = (bytes + 1023UL) >> 10;
    EngAcquireSemaphore(g_registryLock);
    ++g_detail.owned;
    g_detail.ownedKiB += kb;
    if (g_detail.ownedKiB > g_detail.peakKiB) g_detail.peakKiB = g_detail.ownedKiB;
    EngReleaseSemaphore(g_registryLock);
}

static VOID VagNoteOwnedFree(ULONG bytes)
{
    ULONG kb = (bytes + 1023UL) >> 10;
    EngAcquireSemaphore(g_registryLock);
    if (g_detail.owned) --g_detail.owned;
    g_detail.ownedKiB = kb < g_detail.ownedKiB ? g_detail.ownedKiB - kb : 0;
    EngReleaseSemaphore(g_registryLock);
}

static VOID VagFreeOwned(PDD_SURFACE_LOCAL lcl)
{
    DD_SURFACE_GLOBAL *g = lcl ? lcl->lpGbl : NULL;
    ULONG size;
    if (!g || !g->dwReserved1) return;
    size = g->dwUserMemSize;
    EngFreePrivateUserMem(lcl, (PVOID)g->dwReserved1);
    VagReleaseOwnedBytes(size);
    g->dwReserved1 = 0;
    g->fpVidMem = 0;
    g->dwUserMemSize = 0;
    VagNoteOwnedFree(size);
}

static DWORD APIENTRY VagDD_CreateSurfaceScoped(PDD_CREATESURFACEDATA d)
{
    ULONG i, made = 0;
    PDD_SURFACE_LOCAL *batch;
    if (!d || !d->lplpSList || !d->dwSCnt) return DDHAL_DRIVER_NOTHANDLED;
    if (d->dwSCnt > VAG_MAX_SURFACES) goto failed;
    batch = (PDD_SURFACE_LOCAL *)EngAllocMem(0, d->dwSCnt * sizeof(*batch), 'bDgV');
    if (!batch) goto failed;
    for (i = 0; i < d->dwSCnt; ++i) {
        DD_SURFACE_LOCAL *lcl = d->lplpSList[i];
        DD_SURFACE_GLOBAL *g = lcl ? lcl->lpGbl : NULL;
        ULONG bc, rows, pitch, slicePitch, depth, size, bits;
        BOOL isVol;
        PVOID mem;
        if (!g || g->fpVidMem || !g->wWidth || !g->wHeight ||
            (lcl->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE)) continue;
        isVol = lcl->lpSurfMore &&
                ((lcl->lpSurfMore->ddsCapsEx.dwCaps2 & DDSCAPS2_VOLUME) != 0);
        depth = isVol ? lcl->lpSurfMore->ddsCapsEx.dwCaps4 : 1UL;
        if (!depth) depth = 1UL;
        if (depth > 512UL) goto rollback;
        VagSurfaceFormatInfo(g, 32UL, NULL, &bits, &bc, NULL);
        rows = g->wHeight;
        if (bc) {
            if (g->wWidth > 8192UL || rows > 8192UL) goto rollback;
            /* DDSD_LINEARSIZE is a whole mip, never a row pitch. */
            pitch = ((g->wWidth + 3UL) / 4UL) * (bc == 71 ? 8UL : 16UL);
            rows = (rows + 3UL) / 4UL;
        } else {
            ULONG minPitch;
            if (bits > 128 || g->wWidth > 0x07ffffffUL) goto rollback;
            minPitch = g->wWidth * ((bits + 7UL) / 8UL);
            pitch = (g->lPitch > 0 && (ULONG)g->lPitch >= minPitch)
                ? (ULONG)g->lPitch : minPitch;
        }
        if (!rows || !pitch || pitch > 0x7fffffffUL / rows) goto rollback;
        slicePitch = pitch * rows;
        if (slicePitch > 0x7fffffffUL / depth) goto rollback;
        size = slicePitch * depth;
        if (!VagReserveOwnedBytes(size)) goto rollback;
        mem = EngAllocPrivateUserMem(lcl, size, 'DgaV');
        if (!mem) { VagReleaseOwnedBytes(size); goto rollback; }
        ZeroBytes(mem, size);
        g->lPitch = (LONG)pitch;
        if (isVol) g->dwBlockSizeY = slicePitch; /* union lSlicePitch */
        g->dwUserMemSize = size;
        g->fpVidMem = (FLATPTR)mem;
        g->dwReserved1 = (ULONG_PTR)mem;
        batch[made++] = lcl;
        VagNoteOwnedAlloc(size);
        if (!i && d->lpDDSurfaceDesc) {
            if (d->lpDDSurfaceDesc->dwFlags & DDSD_LINEARSIZE)
                d->lpDDSurfaceDesc->dwLinearSize = size;
            else d->lpDDSurfaceDesc->lPitch = (LONG)pitch;
        }
    }
    EngFreeMem(batch);
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
rollback:
    while (made) VagFreeOwned(batch[--made]);
    EngFreeMem(batch);
failed:
    ++g_detail.allocFail;
    d->ddRVal = DDERR_OUTOFVIDEOMEMORY;
    return DDHAL_DRIVER_HANDLED;
}

static BOOL VagReserveMipBytes(ULONG bytes)
{
    BOOL ok;
    EngAcquireSemaphore(g_registryLock);
    ok = bytes && bytes <= VAG_PRIVATE_MIP_MAX &&
        bytes <= VAG_PRIVATE_MIP_BUDGET - g_privateMipBytes;
    if (ok) g_privateMipBytes += bytes;
    EngReleaseSemaphore(g_registryLock);
    return ok;
}

static VOID VagReleaseMipBytes(ULONG bytes)
{
    EngAcquireSemaphore(g_registryLock);
    if (bytes <= g_privateMipBytes) g_privateMipBytes -= bytes;
    EngReleaseSemaphore(g_registryLock);
}

static VOID VagDropMipChain(VAG_SURF_ENTRY *se)
{
    ULONG bytes;
    if (!se || !se->mipData) return;
    bytes = se->mipBytes;
    EngFreeMem(se->mipData);
    VagReleaseMipBytes(bytes);
    se->mipData=NULL; se->mipCount=se->mipBytes=0;
    VagNoteOwnedFree(bytes);
}

/* A destroyed surface cannot remain an eligible readback destination. */
static VOID VagForgetSurface(VAG_SURF_ENTRY *se)
{
    ULONG i, k;
    if (!RetireSurface(se)) return;
    for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
        VAG_D3D_CTX *ctx = &g_contexts[i];
        VAG_NPT_RING *r = &ctx->nptRing;
        if (!ctx->active || ctx->ownerProcess != se->ownerProcess ||
            ctx->pdev != se->pdev || ctx->ddlcl != se->ddlcl) continue;
        if (r->rtHandle == se->handle && r->rtGen == se->gen) {
            r->rtDirty = r->rtValid = FALSE;
            r->rtHandle = r->rtFpVidMem = r->rtGen = 0;
        }
        for (k = 0; k < VAG_NPT_RT_POOL; ++k) {
            if (r->rtPool[k].rtHandle == se->handle && r->rtPool[k].rtGen == se->gen) {
                r->rtPool[k].rtDirty = r->rtPool[k].rtValid = FALSE;
                r->rtPool[k].rtHandle = r->rtPool[k].rtFpVidMem = r->rtPool[k].rtGen = 0;
            }
        }
        for (k = 0; k < VAG_MAX_CUBE_RTS; ++k) {
            VAG_CUBE_RT *cr = &ctx->cubeRts[k];
            if (cr->used && cr->rootHandle == se->handle && cr->rootGen == se->gen) {
                ULONG fi;
                if (r->rtIsCubeView && r->rtTexId == cr->texId) {
                    r->rtDirty = r->rtValid = FALSE;
                    r->rtTexId = r->rtvId = r->rtSrvId = 0;
                    r->rtIsCubeView = FALSE;
                    r->rtHandle = r->rtFpVidMem = r->rtGen = 0;
                }
                for (fi = 0; fi < VAG_NPT_RT_POOL; ++fi) {
                    if (r->rtPool[fi].rtIsCubeView && r->rtPool[fi].rtTexId == cr->texId) {
                        r->rtPool[fi].rtDirty = r->rtPool[fi].rtValid = FALSE;
                        r->rtPool[fi].rtTexId = r->rtPool[fi].rtvId = r->rtPool[fi].rtSrvId = 0;
                        r->rtPool[fi].rtIsCubeView = FALSE;
                        r->rtPool[fi].rtHandle = r->rtPool[fi].rtFpVidMem = r->rtPool[fi].rtGen = 0;
                    }
                }
                if (r->open) {
                    for (fi = 0; fi < 6UL; ++fi) {
                        if (cr->rtvId[fi]) VagNptCmdRelease(r, cr->rtvId[fi]);
                    }
                    if (cr->srvId) VagNptCmdRelease(r, cr->srvId);
                    if (cr->texId) VagNptCmdRelease(r, cr->texId);
                }
                ZeroBytes(cr, sizeof(*cr));
            }
        }
        for (k = 0; k < VAG_NPT_DS_CACHE; ++k) {
            if (r->dsCache[k].gen != se->gen) continue;
            if (r->dsCache[k].dsvId) VagNptCmdRelease(r, r->dsCache[k].dsvId);
            if (r->dsCache[k].texId) VagNptCmdRelease(r, r->dsCache[k].texId);
            ZeroBytes(&r->dsCache[k], sizeof(r->dsCache[k]));
        }
        for (k = 0; k < VAG_NPT_TEX_CACHE; ++k) {
            VAG_NPT_TEX_ENTRY *e = &r->texCache[k];
            if (e->gen != se->gen) continue;
            if (e->srvId) VagNptCmdRelease(r, e->srvId);
            if (e->texId) VagNptCmdRelease(r, e->texId);
            ZeroBytes(e, sizeof(*e));
        }
        for (k = 0; k < VAG_NPT_BUF_CACHE; ++k) {
            VAG_NPT_BUF_ENTRY *be = &r->bufCache[k];
            if (be->gen != se->gen) continue;
            if (be->bufId) VagNptCmdRelease(r, be->bufId);
            ZeroBytes(be, sizeof(*be));
        }
    }
    VagDropMipChain(se);
    ReleaseSurfaceSlot(se);
}

static DWORD APIENTRY VagDD_DestroySurfaceScoped(PDD_DESTROYSURFACEDATA d, HANDLE owner)
{
    ULONG i;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->lpDDSurface) {
        DD_SURFACE_GLOBAL *gbl = d->lpDDSurface->lpGbl;
        for (i = 0; i < VAG_MAX_SURFACES; ++i) {
            VAG_SURF_ENTRY *se = &g_surfaces[i];
            if (se->active && se->ownerProcess == owner &&
                se->lcl == d->lpDDSurface && se->gbl == gbl)
                VagForgetSurface(se);
        }
        VagFreeOwned(d->lpDDSurface);
    }
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* In a 3D fullscreen flip chain the runtime rotates GLOBAL backing
 * but the live PRIMARY role still refers to physical scanout. It can
 * carry BACKBUFFER at the same time (e.g. caps 0x621c). Do not infer
 * visible ownership from FRONTBUFFER/BACKBUFFER alone. Validate the
 * exact current-owner surface and complete current display geometry. */
static PUCHAR VagOwnedPrimaryScanout(PDD_DIRECTDRAW_GLOBAL dd, PDD_SURFACE_LOCAL surf,
                                     VAG_SURF_ENTRY *se, LONG *pitch)
{
    const DWORD caps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_COMPLEX | DDSCAPS_FLIP |
                       DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
    VAG_PDEV_DD *p = dd ? (VAG_PDEV_DD *)dd->dhpdev : NULL;
    PDD_SURFACE_GLOBAL g = surf ? surf->lpGbl : NULL;
    ULONG bpp;
    PUCHAR scan;
    if (!p || !g || !se || se->pdev != p ||
        (surf->ddsCaps.dwCaps & caps) != caps ||
        (surf->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) ||
        g->fpVidMem < 0x10000UL || g->dwReserved1 != g->fpVidMem ||
        !g->dwUserMemSize || g->lPitch <= 0 ||
        g->wHeight > g->dwUserMemSize / (ULONG)g->lPitch ||
        g->wWidth != p->mode.VisScreenWidth || g->wHeight != p->mode.VisScreenHeight ||
        !(g->ddpfSurface.dwFlags & DDPF_RGB) ||
        g->ddpfSurface.dwRBitMask != p->mode.RedMask ||
        g->ddpfSurface.dwGBitMask != p->mode.GreenMask ||
        g->ddpfSurface.dwBBitMask != p->mode.BlueMask) return NULL;
    bpp = g->ddpfSurface.dwRGBBitCount;
    scan = VagScanout(dd, g->wWidth, g->wHeight, bpp, pitch);
    if (!scan || *pitch != g->lPitch || se->width != g->wWidth ||
        se->height != g->wHeight || se->bpp != bpp ||
        (ULONG_PTR)g->fpVidMem > ~(ULONG_PTR)0 - (ULONG)g->lPitch * g->wHeight)
        return NULL;
    return scan;
}

/* Drain only the matching exclusive DD local's queued presentation.
 * Never use another owner's context or an old-mode destination. A
 * guest Lock is a synchronous visible-front operation, so finish the
 * newer pending frame before exposing the mapped scanout. */
static BOOL VagDrainPrimaryFlips(VAG_SURF_ENTRY *se, PUCHAR scan, LONG pitch)
{
    VAG_NPT_RING *ring = NULL;
    ULONG i, j;
    for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
        VAG_D3D_CTX *c = &g_contexts[i];
        if (!c->active || c->ownerProcess != se->ownerProcess ||
            c->ddlcl != se->ddlcl || c->pdev != se->pdev || !c->nptRing.open) continue;
        for (j = 0; j < VAG_FLIP_SLOTS; ++j) {
            VAG_FLIP_SLOT *fs = &c->nptRing.flipSlots[j];
            if (fs->inFlight && fs->dstFb == scan) {
                if (ring && ring != &c->nptRing) return FALSE;
                ring = &c->nptRing;
            }
        }
    }
    if (!ring) return TRUE;
    /* flipSlotNext points to the older/free slot; complete older then newer. */
    for (i = 0; i < VAG_FLIP_SLOTS; ++i) {
        ULONG idx = (ring->flipSlotNext + i) % VAG_FLIP_SLOTS;
        VAG_FLIP_SLOT *fs = &ring->flipSlots[idx];
        if (fs->inFlight && fs->dstFb == scan) {
            BOOL sameMode = fs->dstPitch == pitch && fs->w == se->width &&
                            fs->h == se->height && fs->bpp == se->bpp / 8UL;
            if (!VagFinishFlipSlot(ring, fs, sameMode ? scan : NULL,
                                   sameMode ? pitch : 0, se->width, se->height))
                return FALSE;
        }
    }
    return TRUE;
}

static VOID VagCopyPrimaryBacking(PDD_SURFACE_GLOBAL g, PUCHAR scan, LONG pitch,
                                  const RECT *area)
{
    ULONG bytes = (g->ddpfSurface.dwRGBBitCount / 8UL);
    ULONG x = (ULONG)area->left * bytes;
    ULONG rowBytes = (ULONG)(area->right - area->left) * bytes;
    LONG y;
    for (y = area->top; y < area->bottom; ++y)
        CopyBytesDD((PUCHAR)g->fpVidMem + y * g->lPitch + x,
                    scan + y * pitch + x, rowBytes);
}

static DWORD APIENTRY VagDD_LockScoped(PDD_LOCKDATA d)
{
    DD_SURFACE_GLOBAL *gbl;
    ULONG_PTR base;
    if (!d || !d->lpDDSurface || !d->lpDDSurface->lpGbl) return DDHAL_DRIVER_NOTHANDLED;
    gbl = d->lpDDSurface->lpGbl;
    if ((d->lpDDSurface->ddsCaps.dwCaps &
         (DDSCAPS_PRIMARYSURFACE | DDSCAPS_COMPLEX | DDSCAPS_FLIP |
          DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY)) ==
        (DDSCAPS_PRIMARYSURFACE | DDSCAPS_COMPLEX | DDSCAPS_FLIP |
         DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY) &&
        !(d->lpDDSurface->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) &&
        gbl->dwReserved1 && gbl->fpVidMem >= 0x10000UL) {
        VAG_SURF_ENTRY *se = FindSurfaceForCallback(d->lpDDSurface);
        LONG pitch = 0;
        PUCHAR scan = VagOwnedPrimaryScanout(d->lpDD, d->lpDDSurface, se, &pitch);
        if (scan) {
            RECT whole, area;
            VAG_D3D_CTX *ctx;
            ULONG span = (ULONG)pitch * gbl->wHeight;
            whole.left = whole.top = 0;
            whole.right = gbl->wWidth; whole.bottom = gbl->wHeight;
            area = whole;
            if (d->bHasRect) {
                area.left = d->rArea.left; area.top = d->rArea.top;
                area.right = d->rArea.right; area.bottom = d->rArea.bottom;
            }
            /* MapMemory supplied the runtime's process-owned mapping of
             * FrameBufferBase. Use exactly offset zero, never the private
             * backing VA as an offset and never return the kernel address. */
            base = (ULONG_PTR)d->fpProcess;
            if (base < 0x10000UL || base > ~(ULONG_PTR)0 - span ||
                area.left < 0 || area.top < 0 || area.right > whole.right ||
                area.bottom > whole.bottom || area.left >= area.right || area.top >= area.bottom) {
                d->lpSurfData = NULL;
                d->ddRVal = DDERR_SURFACELOST;
                return DDHAL_DRIVER_HANDLED;
            }
            if (se->frontAliasLocked) {
                d->lpSurfData = NULL;
                d->ddRVal = DDERR_SURFACEBUSY;
                return DDHAL_DRIVER_HANDLED;
            }
            if (!VagDrainPrimaryFlips(se, scan, pitch)) {
                d->lpSurfData = NULL;
                d->ddRVal = DDERR_SURFACELOST;
                return DDHAL_DRIVER_HANDLED;
            }
            /* The logical role may rotate back into an offscreen buffer.
             * Preserve the actual display into its own validated backing,
             * not a different surface's user memory. */
            VagCopyPrimaryBacking(gbl, scan, pitch, &whole);
            ctx = VagFindCtxForRt(d->lpDDSurface, (ULONG)gbl->fpVidMem);
            if (ctx) {
                ctx->nptRing.rtValid = FALSE;
                ctx->nptRing.rtDirty = FALSE;
            }
            if (!++se->version) se->version = 1;
            se->frontAliasLocked = TRUE;
            se->frontAliasWrite = !(d->dwFlags & DDLOCK_READONLY);
            se->frontAliasBacking = gbl->fpVidMem;
            se->frontAliasRect = area;
            if (se->frontAliasWrite) se->locked = TRUE;
            base += (ULONG_PTR)area.top * (ULONG)pitch +
                    (ULONG_PTR)area.left * (gbl->ddpfSurface.dwRGBBitCount / 8UL);
            d->lpSurfData = (LPVOID)base;
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        /* A rotated visible 3D primary with mismatched ownership or mode
         * is not an ordinary offscreen allocation. Fail rather than
         * silently return its stale backing. */
        d->lpSurfData = NULL;
        d->ddRVal = DDERR_SURFACELOST;
        return DDHAL_DRIVER_HANDLED;
    }
    if (gbl->dwReserved1 && gbl->fpVidMem >= 0x10000UL) {
        /* Offscreen surface allocated via EngAllocPrivateUserMem: fpVidMem is already a user VA. */
        base = (ULONG_PTR)gbl->fpVidMem;
        if (base >= 0x10000UL) {
            VAG_D3D_CTX *ctx = VagFindCtxForRt(d->lpDDSurface, (ULONG)gbl->fpVidMem);
            if (ctx) {
                if (ctx->nptRing.rtValid && ctx->nptRing.rtDirty &&
                    !VagMetalSyncToPtr(ctx, (PUCHAR)base, gbl->lPitch, VAG_READ_LOCK)) {
                    /* GPU contents could not be recovered; do not expose stale
                     * CPU bytes or mark a lock/write that did not succeed. */
                    d->lpSurfData = NULL;
                    d->ddRVal = DDERR_SURFACELOST;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!(d->dwFlags & DDLOCK_READONLY)) {
                    /* App may write fpVidMem; next GPU op must re-upload it. */
                    ctx->nptRing.rtValid = FALSE;
                    ctx->nptRing.rtDirty = FALSE;
                }
            }
            if (!(d->dwFlags & DDLOCK_READONLY)) {
                VAG_SURF_ENTRY *se = FindSurfaceForCallback(d->lpDDSurface);
                if (se) { se->version++; se->locked = TRUE; }
            }
        }
    } else if (!(d->lpDDSurface->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE) &&
               (ULONG_PTR)gbl->fpVidMem >= 0x10000UL) {
        base = (ULONG_PTR)gbl->fpVidMem;
        {
            VAG_D3D_CTX *ctx = VagFindCtxForRt(d->lpDDSurface, (ULONG)gbl->fpVidMem);
            if (ctx) {
                if (ctx->nptRing.rtValid && ctx->nptRing.rtDirty &&
                    !VagMetalSyncToPtr(ctx, (PUCHAR)base, gbl->lPitch, VAG_READ_LOCK)) {
                    /* GPU contents could not be recovered; do not expose stale
                     * CPU bytes or mark a lock/write that did not succeed. */
                    d->lpSurfData = NULL;
                    d->ddRVal = DDERR_SURFACELOST;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (!(d->dwFlags & DDLOCK_READONLY)) {
                    ctx->nptRing.rtValid = FALSE;
                    ctx->nptRing.rtDirty = FALSE;
                }
            }
            if (!(d->dwFlags & DDLOCK_READONLY)) {
                VAG_SURF_ENTRY *se = FindSurfaceForCallback(d->lpDDSurface);
                if (se) { se->version++; se->locked = TRUE; }
            }
        }
    } else {
        /* Primary / video-memory surface: fpVidMem is an offset relative to fpProcess. */
        if (!d->fpProcess) {
            d->lpSurfData = NULL;
            d->ddRVal = DDERR_SURFACELOST;
            return DDHAL_DRIVER_HANDLED;
        }
        base = (ULONG_PTR)d->fpProcess + (ULONG_PTR)gbl->fpVidMem;
    }
    if (d->bHasRect) {
        ULONG bytePitch;
        if (d->lpDDSurface->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER) {
            /* For VB/IB linear execute buffers, rArea.left is already a byte offset. */
            base += (ULONG_PTR)(LONG_PTR)d->rArea.left;
        } else if (VagBC(gbl)) {
            base += (ULONG_PTR)(d->rArea.top / 4) * gbl->lPitch +
                    (ULONG_PTR)(d->rArea.left / 4) * (VagBC(gbl) == 71 ? 8UL : 16UL);
        } else {
            ULONG bpp = 0, fbBits = 32UL;
            if (d->lpDD && d->lpDD->dhpdev) {
                fbBits = ((VAG_PDEV_DD *)d->lpDD->dhpdev)->mode.BitsPerPlane;
            }
            VagSurfaceFormatInfo(gbl, fbBits, NULL, &bpp, NULL, NULL);
            if (!bpp) bpp = 32;
            bytePitch = (bpp + 7UL) / 8UL;
            base += (ULONG_PTR)((LONG_PTR)d->rArea.top * (LONG_PTR)gbl->lPitch +
                                (LONG_PTR)d->rArea.left * (LONG_PTR)bytePitch);
        }
    }
    d->lpSurfData = (LPVOID)base;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_UnlockScoped(PDD_UNLOCKDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->lpDDSurface && d->lpDDSurface->lpGbl) {
        VAG_SURF_ENTRY *se = FindSurfaceForCallback(d->lpDDSurface);
        if (se && se->frontAliasLocked) {
            BOOL write = se->frontAliasWrite;
            FLATPTR backing = se->frontAliasBacking;
            RECT area = se->frontAliasRect;
            LONG pitch = 0;
            PUCHAR scan = VagOwnedPrimaryScanout(d->lpDD, d->lpDDSurface, se, &pitch);
            se->frontAliasLocked = FALSE;
            se->frontAliasWrite = FALSE;
            se->frontAliasBacking = 0;
            se->locked = FALSE;
            if (!scan || d->lpDDSurface->lpGbl->fpVidMem != backing ||
                area.left < 0 || area.top < 0 || area.right > (LONG)se->width ||
                area.bottom > (LONG)se->height || area.left >= area.right || area.top >= area.bottom) {
                d->ddRVal = DDERR_SURFACELOST;
                return DDHAL_DRIVER_HANDLED;
            }
            /* User writes already reached the physical mapping. Mirror
             * only the locked rectangle into the same owned backing so
             * subsequent flips/readback remain coherent. */
            if (write) {
                VagCopyPrimaryBacking(d->lpDDSurface->lpGbl, scan, pitch, &area);
                VagDropMipChain(se);
                if (!++se->version) se->version = 1;
                se->everUnlocked = TRUE;
            }
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        if (se && se->locked) {
            VagDropMipChain(se);
            se->version++;
            se->locked = FALSE;
            se->everUnlocked = TRUE;
        } else if (se) {
            ++g_hudDiag[5];
        }
    }
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* Primary fpVidMem is a VRAM offset (normally zero). Never use a
 * process mapping for scanout. The display miniport owns this mapping. */
static PUCHAR VagScanout(PDD_DIRECTDRAW_GLOBAL dd, ULONG w, ULONG h,
                         ULONG bits, LONG *pitch)
{
    VAG_PDEV_DD *p = dd ? (VAG_PDEV_DD *)dd->dhpdev : NULL;
    if (!p || !p->memory.FrameBufferBase || !w || !h || w > 8192UL || h > 8192UL ||
        (bits != 16 && bits != 32) || bits != p->mode.BitsPerPlane ||
        w > p->mode.VisScreenWidth || h > p->mode.VisScreenHeight ||
        p->mode.ScreenStride < (LONG)(w * (bits / 8)) ||
        h > p->memory.FrameBufferLength / (ULONG)p->mode.ScreenStride)
        return NULL;
    *pitch = p->mode.ScreenStride;
    return (PUCHAR)p->memory.FrameBufferBase;
}

/* Use the same resolved address used by VagMetalEnsureTarget. On a flip
 * the runtime may rotate handles. Only alias within the same DD local. */
static BOOL VagSyncSurface(PDD_SURFACE_LOCAL surf, PUCHAR base, LONG pitch, BOOL flip)
{
    DD_SURFACE_GLOBAL *g = surf->lpGbl;
    VAG_D3D_CTX *ctx = VagFindCtxForRt(surf, (ULONG)(ULONG_PTR)base);
    if (flip && (!ctx || !ctx->nptRing.rtDirty)) {
        VAG_SURF_ENTRY *se = FindSurfaceForCallback(surf);
        ULONG i;
        for (i = 0; se && i < VAG_MAX_D3D_CTX; ++i) {
            VAG_D3D_CTX *other = &g_contexts[i];
            VAG_NPT_RING *r = &other->nptRing;
            if (other->active && other->ownerProcess == se->ownerProcess &&
                other->pdev == se->pdev && other->ddlcl == se->ddlcl && r->open) {
                if (r->rtValid && r->rtDirty && r->rtFpVidMem == (ULONG_PTR)base) {
                    ctx = other;
                    ++g_detail.flipAlias;
                    break;
                }
                {
                    ULONG pi;
                    for (pi = 0; pi < VAG_NPT_RT_POOL; ++pi) {
                        if (r->rtPool[pi].rtValid && r->rtPool[pi].rtDirty &&
                            r->rtPool[pi].rtFpVidMem == (ULONG_PTR)base) {
                            VagSwapRtPool(r, pi);
                            ctx = other;
                            ++g_detail.flipAlias;
                            break;
                        }
                    }
                    if (ctx == other) break;
                }
            }
        }
    }
    if (!ctx || !ctx->nptRing.rtValid || !ctx->nptRing.rtDirty) {
        if (flip) ++g_detail.flipIdle;
        return TRUE;
    }
    if (ctx->nptRing.rtH > g->wHeight || ctx->nptRing.rtW > g->wWidth ||
        !VagMetalSyncToPtr(ctx, base, pitch, !flip ? VAG_READ_BLT :
                          g->fpVidMem ? VAG_READ_FLIP_BACKED : VAG_READ_FLIP_DIRECT)) return FALSE;
    if (flip) ++g_detail.flipRead;
    return TRUE;
}

/* A fullscreen FLIP chain can rotate the physical front into a LOCAL
 * whose live caps no longer include PRIMARYSURFACE.  Only the visible
 * front with exact offset zero and the live display's format/extent is
 * scanout.  Do not treat nonzero runtime sentinels or user VAs as VRAM
 * offsets; those retain their existing backing rules. */
static BOOL VagIsZeroVisibleFront(PDD_DIRECTDRAW_GLOBAL dd, PDD_SURFACE_LOCAL surf, ULONG bpp)
{
    VAG_PDEV_DD *p = dd ? (VAG_PDEV_DD *)dd->dhpdev : NULL;
    PDD_SURFACE_GLOBAL g = surf ? surf->lpGbl : NULL;
    const DWORD required = DDSCAPS_FRONTBUFFER | DDSCAPS_VISIBLE |
                           DDSCAPS_FLIP | DDSCAPS_VIDEOMEMORY;
    if (!p || !g || g->fpVidMem || g->dwReserved1 ||
        (surf->ddsCaps.dwCaps & required) != required ||
        (surf->ddsCaps.dwCaps & (DDSCAPS_SYSTEMMEMORY | DDSCAPS_BACKBUFFER)) ||
        (bpp != 16UL && bpp != 32UL) || bpp != p->mode.BitsPerPlane ||
        g->wWidth != p->mode.VisScreenWidth || g->wHeight != p->mode.VisScreenHeight ||
        !(g->ddpfSurface.dwFlags & DDPF_RGB) ||
        g->ddpfSurface.dwRBitMask != p->mode.RedMask ||
        g->ddpfSurface.dwGBitMask != p->mode.GreenMask ||
        g->ddpfSurface.dwBBitMask != p->mode.BlueMask)
        return FALSE;
    return TRUE;
}

extern BOOL VagPresentSync(DHPDEV handle,ULONG op);
static DWORD APIENTRY VagDD_BltScoped(PDD_BLTDATA d)
{
    PDD_SURFACE_GLOBAL dstGbl, srcGbl;
    LONG dstX, dstY, dstW, dstH, row, dstPitch;
    BOOL primary, rotatedFront = FALSE;
    ULONG bpp;
    UCHAR *dstBase;

    if (!d || !d->lpDDDestSurface || !d->lpDDDestSurface->lpGbl) return DDHAL_DRIVER_NOTHANDLED;
    dstGbl = d->lpDDDestSurface->lpGbl;
    ++g_dp2Diag.ddBltCalls;
    g_dp2Diag.ddBltFlags = d->dwFlags;
    g_dp2Diag.ddBltRop = (d->dwFlags & 0x00020000UL) ? d->bltFX.dwROP : 0UL;
    g_dp2Diag.ddBltDstFp = (ULONG)dstGbl->fpVidMem;
    g_dp2Diag.ddBltDstPitch = (ULONG)dstGbl->lPitch;
    g_dp2Diag.ddBltDstCaps = d->lpDDDestSurface->ddsCaps.dwCaps;
    if (d->lpDDSrcSurface && d->lpDDSrcSurface->lpGbl) {
        g_dp2Diag.ddBltSrcFp = (ULONG)d->lpDDSrcSurface->lpGbl->fpVidMem;
        g_dp2Diag.ddBltSrcPitch = (ULONG)d->lpDDSrcSurface->lpGbl->lPitch;
        g_dp2Diag.ddBltSrcCaps = d->lpDDSrcSurface->ddsCaps.dwCaps;
    } else {
        g_dp2Diag.ddBltSrcFp = 0UL;
        g_dp2Diag.ddBltSrcPitch = 0UL;
        g_dp2Diag.ddBltSrcCaps = 0UL;
    }
    bpp = dstGbl->ddpfSurface.dwRGBBitCount ? dstGbl->ddpfSurface.dwRGBBitCount : 32;
    if (VagBC(dstGbl)) {
        ULONG dstBc = VagBC(dstGbl);
        PDD_SURFACE_GLOBAL srcGbl2;
        ULONG srcBc, block, w, h, bytes, row2, dx, dy, sx, sy, bpSrc, bpDst;
        LONG sp, dp;
        if (!d->lpDDSrcSurface || !d->lpDDSrcSurface->lpGbl ||
            (d->dwFlags & (DDBLT_KEYSRC | DDBLT_KEYDEST | DDBLT_COLORFILL))) {
            d->ddRVal = DDERR_UNSUPPORTED;
            return DDHAL_DRIVER_HANDLED;
        }
        srcGbl2 = d->lpDDSrcSurface->lpGbl;
        srcBc = VagBC(srcGbl2);
        if (srcBc != dstBc || dstGbl->fpVidMem < 0x10000UL || srcGbl2->fpVidMem < 0x10000UL) {
            d->ddRVal = DDERR_UNSUPPORTED;
            return DDHAL_DRIVER_HANDLED;
        }
        block = (dstBc == 71) ? 8UL : 16UL;
        if (d->rDest.left < 0 || d->rDest.top < 0 || d->rSrc.left < 0 || d->rSrc.top < 0 ||
            d->rSrc.right <= d->rSrc.left || d->rSrc.bottom <= d->rSrc.top) {
            d->ddRVal = DDERR_INVALIDPARAMS;
            return DDHAL_DRIVER_HANDLED;
        }
        dx = (ULONG)d->rDest.left; dy = (ULONG)d->rDest.top;
        sx = (ULONG)d->rSrc.left; sy = (ULONG)d->rSrc.top;
        w = (ULONG)(d->rSrc.right - d->rSrc.left);
        h = (ULONG)(d->rSrc.bottom - d->rSrc.top);
        if (w != (ULONG)(d->rDest.right - d->rDest.left) ||
            h != (ULONG)(d->rDest.bottom - d->rDest.top) ||
            ((dx | dy | sx | sy) & 3UL) ||
            sx + w > srcGbl2->wWidth || sy + h > srcGbl2->wHeight ||
            dx + w > dstGbl->wWidth || dy + h > dstGbl->wHeight) {
            d->ddRVal = DDERR_INVALIDPARAMS;
            return DDHAL_DRIVER_HANDLED;
        }
        sp = srcGbl2->lPitch;
        dp = dstGbl->lPitch;
        bpSrc = ((srcGbl2->wWidth + 3UL) / 4UL) * block;
        bpDst = ((dstGbl->wWidth + 3UL) / 4UL) * block;
        if (!sp || (sp > 0 && (ULONG)sp == bpSrc * ((srcGbl2->wHeight + 3UL) / 4UL))) sp = (LONG)bpSrc;
        if (!dp || (dp > 0 && (ULONG)dp == bpDst * ((dstGbl->wHeight + 3UL) / 4UL))) dp = (LONG)bpDst;
        bytes = ((w + 3UL) / 4UL) * block;
        if (sp <= 0 || dp <= 0 ||
            bytes + (sx / 4UL) * block > (ULONG)sp ||
            bytes + (dx / 4UL) * block > (ULONG)dp) {
            d->ddRVal = DDERR_INVALIDPARAMS;
            return DDHAL_DRIVER_HANDLED;
        }
        for (row2 = 0; row2 < (h + 3UL) / 4UL; ++row2) {
            CopyBytesDD((PUCHAR)dstGbl->fpVidMem + (dy / 4UL + row2) * dp + (dx / 4UL) * block,
                        (PUCHAR)srcGbl2->fpVidMem + (sy / 4UL + row2) * sp + (sx / 4UL) * block,
                        bytes);
        }
        {
            VAG_SURF_ENTRY *dse = FindSurfaceForCallback(d->lpDDDestSurface);
            if (dse) dse->version++;
        }
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (bpp != 16 && bpp != 32 && bpp != 64 && bpp != 128 &&
        !(bpp == 8 && (dstGbl->ddpfSurface.dwFlags & DDPF_LUMINANCE) &&
          d->lpDDSrcSurface && !(d->dwFlags & DDBLT_COLORFILL))) {
        d->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    primary = (d->lpDDDestSurface->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE) != 0;
    if (!primary && VagIsZeroVisibleFront(d->lpDD, d->lpDDDestSurface, bpp)) {
        /* Use the live miniport mapping, never a cached surface pointer.
         * The runtime can rotate LOCAL/GLOBAL association, so an absent
         * exact registry entry is not evidence that scanout is unsafe.
         * If an exact current-owner association exists, honor its PDEV. */
        VAG_SURF_ENTRY *se = FindSurfaceForCallback(d->lpDDDestSurface);
        if (se && se->pdev != (VAG_PDEV_DD *)d->lpDD->dhpdev) return DDHAL_DRIVER_NOTHANDLED;
        primary = rotatedFront = TRUE;
    }
    dstPitch = dstGbl->lPitch;
    dstBase = primary ? VagScanout(d->lpDD, dstGbl->wWidth, dstGbl->wHeight, bpp, &dstPitch)
                      : (PUCHAR)dstGbl->fpVidMem;
    if (!dstBase || (!primary && dstGbl->fpVidMem < 0x10000UL) ||
        dstPitch < (LONG)(dstGbl->wWidth * (bpp / 8))) {
        g_dp2Diag.ddBltReject = 1UL;
        return DDHAL_DRIVER_NOTHANDLED;
    }
    dstX = d->rDest.left;
    dstY = d->rDest.top;
    dstW = d->rDest.right - d->rDest.left;
    dstH = d->rDest.bottom - d->rDest.top;
    if (dstW <= 0 || dstH <= 0 || dstX < 0 || dstY < 0 ||
        (ULONG)(dstX + dstW) > dstGbl->wWidth ||
        (ULONG)(dstY + dstH) > dstGbl->wHeight) {
        g_dp2Diag.ddBltReject = 2UL;
        return DDHAL_DRIVER_NOTHANDLED;
    }
    /* CPU-side Blt: flush any deferred GPU content on source and dest. */
    if (!primary || rotatedFront) {
        VAG_D3D_CTX *ctx = VagFindCtxForRt(d->lpDDDestSurface, (ULONG)(ULONG_PTR)dstBase);
        if (rotatedFront && ctx) {
            /* An older pending presentation must not overwrite the CPU
             * Blt later. Discard only this exact owner/LOCAL/PDEV context's
             * queued scanout slots, not a different process's frames. */
            VagDiscardFlipSlots(&ctx->nptRing);
        }
        if (ctx) {
            if (ctx->nptRing.rtValid && ctx->nptRing.rtDirty) {
                ULONGLONG b0 = g_transfers[VAG_READ_BLT].count;
                if (!VagSyncSurface(d->lpDDDestSurface, dstBase, dstPitch, FALSE)) goto failed;
                if (g_transfers[VAG_READ_BLT].count > b0) {
                    ++g_bltDiag[0];
                    g_bltDiag[14] = ((ULONG)dstW << 16) | ((ULONG)dstH & 0xFFFFUL);
                }
            }
            ctx->nptRing.rtValid = FALSE;
            ctx->nptRing.rtDirty = FALSE;
        }
    }
    if (d->lpDDSrcSurface && d->lpDDSrcSurface->lpGbl &&
        !(d->lpDDSrcSurface->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE) &&
        d->lpDDSrcSurface->lpGbl->fpVidMem >= 0x10000UL) {
        ULONGLONG b0 = g_transfers[VAG_READ_BLT].count;
        if (!VagSyncSurface(d->lpDDSrcSurface, (PUCHAR)d->lpDDSrcSurface->lpGbl->fpVidMem,
                            d->lpDDSrcSurface->lpGbl->lPitch, FALSE)) goto failed;
        if (g_transfers[VAG_READ_BLT].count > b0) {
            ++g_bltDiag[1];
            g_bltDiag[14] = ((ULONG)dstW << 16) | ((ULONG)dstH & 0xFFFFUL);
        }
    }
    {
        VAG_SURF_ENTRY *dse = FindSurfaceForCallback(d->lpDDDestSurface);
        if (dse) dse->version++;
    }
    if (d->dwFlags & DDBLT_COLORFILL) {
        DWORD fill = d->bltFX.dwFillColor;
        LONG x;
        for (row = 0; row < dstH; ++row) {
            UCHAR *p = dstBase + (dstY + row) * dstPitch + dstX * (LONG)(bpp / 8);
            if (bpp == 32) {
                ULONG *p32 = (ULONG *)p;
                for (x = 0; x < dstW; ++x) p32[x] = fill;
            } else if (bpp == 16) {
                USHORT *p16 = (USHORT *)p;
                for (x = 0; x < dstW; ++x) p16[x] = (USHORT)fill;
            } else if (bpp == 64) {
                ULONG *p32 = (ULONG *)p;
                for (x = 0; x < dstW; ++x) { p32[x * 2] = fill; p32[x * 2 + 1] = 0UL; }
            } else if (bpp == 128) {
                ULONG *p32 = (ULONG *)p;
                for (x = 0; x < dstW; ++x) {
                    p32[x * 4] = fill; p32[x * 4 + 1] = 0UL;
                    p32[x * 4 + 2] = 0UL; p32[x * 4 + 3] = 0UL;
                }
            }
        }
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if ((d->dwFlags & 0x00020000UL) && /* DDBLT_ROP */
        (((d->bltFX.dwROP >> 16) & 0xFFUL) == 0x00UL ||
         ((d->bltFX.dwROP >> 16) & 0xFFUL) == 0xFFUL) &&
        !d->lpDDSrcSurface) {
        /* BLACKNESS / WHITENESS */
        UCHAR fv = (((d->bltFX.dwROP >> 16) & 0xFFUL) == 0xFFUL) ? 0xFF : 0x00;
        ULONG rowBytes = (ULONG)dstW * (bpp / 8);
        for (row = 0; row < dstH; ++row) {
            volatile UCHAR *p = dstBase + (dstY + row) * dstPitch + dstX * (LONG)(bpp / 8);
            ULONG i;
            for (i = 0; i < rowBytes; ++i) p[i] = fv;
        }
        if (primary) ++g_stats.primaryBlt;
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (d->lpDDSrcSurface && d->lpDDSrcSurface->lpGbl && d->lpDDSrcSurface->lpGbl->fpVidMem) {
        LONG srcW = d->rSrc.right - d->rSrc.left;
        LONG srcH = d->rSrc.bottom - d->rSrc.top;
        DWORD bltFlags = d->dwFlags;
        DWORD ropRaw = ((bltFlags & 0x00020000UL) && d->bltFX.dwROP)
            ? d->bltFX.dwROP : 0x00CC0020UL; /* SRCCOPY (handles dwROP=0 or 0xCC0000) */
        DWORD ropHi = (ropRaw >> 16) & 0xFFUL;
        BOOL useKeySrc = (bltFlags & (DDBLT_KEYSRC | 0x00010000UL)) != 0;
        BOOL useKeyDst = (bltFlags & (DDBLT_KEYDEST | 0x00004000UL)) != 0;
        DWORD skLo = 0, skHi = 0, dkLo = 0, dkHi = 0;
        DWORD colorMask = (bpp == 32 && !(dstGbl->ddpfSurface.dwFlags & DDPF_ALPHAPIXELS))
            ? 0x00FFFFFFUL : 0xFFFFFFFFUL;
        srcGbl = d->lpDDSrcSurface->lpGbl;
        if ((d->lpDDSrcSurface->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE) ||
            VagBC(srcGbl) || srcGbl->fpVidMem < 0x10000UL ||
            srcW <= 0 || srcH <= 0 || d->rSrc.left < 0 || d->rSrc.top < 0 ||
            (rotatedFront &&
             (srcGbl->ddpfSurface.dwRBitMask != dstGbl->ddpfSurface.dwRBitMask ||
              srcGbl->ddpfSurface.dwGBitMask != dstGbl->ddpfSurface.dwGBitMask ||
              srcGbl->ddpfSurface.dwBBitMask != dstGbl->ddpfSurface.dwBBitMask)) ||
            d->rSrc.right > srcGbl->wWidth || d->rSrc.bottom > srcGbl->wHeight ||
            (srcGbl->ddpfSurface.dwRGBBitCount && srcGbl->ddpfSurface.dwRGBBitCount != bpp) ||
            srcGbl->lPitch < (LONG)(srcGbl->wWidth * (bpp / 8))) {
            g_dp2Diag.ddBltReject = 3UL;
            return DDHAL_DRIVER_NOTHANDLED;
        }
        if (ropHi != 0xCCUL && ropHi != 0x88UL &&
            ropHi != 0xEEUL && ropHi != 0x66UL) {
            g_dp2Diag.ddBltReject = 4UL;
            return DDHAL_DRIVER_NOTHANDLED;
        }
        if (useKeySrc) {
            if (bltFlags & 0x00010000UL) { /* DDBLT_KEYSRCOVERRIDE */
                skLo = d->bltFX.ddckSrcColorkey.dwColorSpaceLowValue & colorMask;
                skHi = d->bltFX.ddckSrcColorkey.dwColorSpaceHighValue & colorMask;
                ++g_dp2Diag.colorKeyOverride;
            } else {
                skLo = d->lpDDSrcSurface->ddckCKSrcBlt.dwColorSpaceLowValue & colorMask;
                skHi = d->lpDDSrcSurface->ddckCKSrcBlt.dwColorSpaceHighValue & colorMask;
                ++g_dp2Diag.colorKeySrc;
            }
        }
        if (useKeyDst) {
            if (bltFlags & 0x00004000UL) { /* DDBLT_KEYDESTOVERRIDE */
                dkLo = d->bltFX.ddckDestColorkey.dwColorSpaceLowValue & colorMask;
                dkHi = d->bltFX.ddckDestColorkey.dwColorSpaceHighValue & colorMask;
                ++g_dp2Diag.colorKeyOverride;
            } else {
                dkLo = d->lpDDDestSurface->ddckCKDestBlt.dwColorSpaceLowValue & colorMask;
                dkHi = d->lpDDDestSurface->ddckCKDestBlt.dwColorSpaceHighValue & colorMask;
                ++g_dp2Diag.colorKeyDst;
            }
        }
        if ((useKeySrc || useKeyDst) && bpp != 16 && bpp != 32) {
            g_dp2Diag.ddBltReject = 5UL;
            return DDHAL_DRIVER_NOTHANDLED;
        }
        {
            ULONG pxBytes = bpp / 8;
            BOOL fenced = primary && (d->dwFlags & 0x10000000UL) &&
                          VagPresentSync(d->lpDD->dhpdev,1UL);
            if (srcW == dstW && srcH == dstH && !useKeySrc && !useKeyDst && ropHi == 0xCCUL) {
                ULONG copyBytes = (ULONG)dstW * pxBytes;
                const UCHAR *srcBase = (const UCHAR *)srcGbl->fpVidMem;
                BOOL revY = (dstBase == srcBase && dstY > d->rSrc.top);
                BOOL revX = (dstBase == srcBase && dstY == d->rSrc.top && dstX > d->rSrc.left);
                for (row = 0; row < dstH; ++row) {
                    LONG rr = revY ? (dstH - 1 - row) : row;
                    volatile UCHAR *out = dstBase + (dstY + rr) * dstPitch + dstX * (LONG)pxBytes;
                    const UCHAR *in = srcBase + (d->rSrc.top + rr) * srcGbl->lPitch +
                                      d->rSrc.left * (LONG)pxBytes;
                    ULONG i;
                    if (revX) {
                        for (i = copyBytes; i > 0; --i) out[i - 1] = in[i - 1];
                    } else {
                        for (i = 0; i < copyBytes; ++i) out[i] = in[i];
                    }
                }
            } else if (srcW > 0 && srcH > 0) {
                ULONG yAcc = 0, sy = (ULONG)d->rSrc.top;
                for (row = 0; row < dstH; ++row) {
                    volatile UCHAR *outRow = dstBase + (dstY + row) * dstPitch;
                    const UCHAR *inRow = (const UCHAR *)srcGbl->fpVidMem + (LONG)sy * srcGbl->lPitch;
                    ULONG xAcc = 0, sx = (ULONG)d->rSrc.left;
                    LONG x;
                    for (x = 0; x < dstW; ++x) {
                        const UCHAR *in = inRow + (LONG)sx * (LONG)pxBytes;
                        volatile UCHAR *out = outRow + (dstX + x) * (LONG)pxBytes;
                        if (bpp == 32) {
                            ULONG sv = *(const ULONG *)in;
                            ULONG dv = *(const ULONG *)out;
                            ULONG skv = sv & colorMask;
                            ULONG dkv = dv & colorMask;
                            if (useKeySrc && skv >= skLo && skv <= skHi) goto next_px;
                            if (useKeyDst && (dkv < dkLo || dkv > dkHi)) goto next_px;
                            if (ropHi == 0x88UL) sv &= dv;
                            else if (ropHi == 0xEEUL) sv |= dv;
                            else if (ropHi == 0x66UL) sv ^= dv;
                            *(volatile ULONG *)out = sv;
                        } else if (bpp == 16) {
                            ULONG sv = *(const USHORT *)in;
                            ULONG dv = *(const USHORT *)out;
                            if (useKeySrc && sv >= skLo && sv <= skHi) goto next_px;
                            if (useKeyDst && (dv < dkLo || dv > dkHi)) goto next_px;
                            if (ropHi == 0x88UL) sv &= dv;
                            else if (ropHi == 0xEEUL) sv |= dv;
                            else if (ropHi == 0x66UL) sv ^= dv;
                            *(volatile USHORT *)out = (USHORT)sv;
                        } else {
                            ULONG i;
                            for (i = 0; i < pxBytes; ++i) {
                                UCHAR sv = in[i];
                                if (ropHi == 0x88UL) sv = (UCHAR)(sv & out[i]);
                                else if (ropHi == 0xEEUL) sv = (UCHAR)(sv | out[i]);
                                else if (ropHi == 0x66UL) sv = (UCHAR)(sv ^ out[i]);
                                out[i] = sv;
                            }
                        }
                    next_px:
                        xAcc += (ULONG)srcW;
                        while (xAcc >= (ULONG)dstW) { xAcc -= (ULONG)dstW; ++sx; }
                    }
                    yAcc += (ULONG)srcH;
                    while (yAcc >= (ULONG)dstH) { yAcc -= (ULONG)dstH; ++sy; }
                }
            }
            if(fenced)VagPresentSync(d->lpDD->dhpdev,2UL);
            if (primary) ++g_stats.primaryBlt;
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    return DDHAL_DRIVER_NOTHANDLED;
failed:
    ++g_stats.presentFail;
    d->ddRVal = DDERR_SURFACELOST;
    return DDHAL_DRIVER_HANDLED;
}

/* A mode switch can leave the original CreateSurfaceEx notification
 * without a mapping. Retry with the live Flip callback's display object.
 * Never reinterpret a nonzero runtime sentinel as a framebuffer offset. */
static BOOL VagRefreshFlip(PDD_DIRECTDRAW_GLOBAL dd, PDD_SURFACE_LOCAL surf)
{
    VAG_SURF_ENTRY *se;
    DD_SURFACE_GLOBAL *g;
    if (!surf || !surf->lpGbl) return TRUE;
    g = surf->lpGbl;
    se = FindSurfaceForCallback(surf);
    if (se && se->frontAliasLocked) return FALSE;
    if (!se || se->bc || (se->ddsCaps & DDSCAPS_SYSTEMMEMORY) ||
        se->width != g->wWidth || se->height != g->wHeight ||
        se->fpVidMem >= 0x10000UL || (se->fpVidMem && !g->fpVidMem)) return TRUE;
    if (g->fpVidMem >= 0x10000UL && !se->scanout && g->dwReserved1 == g->fpVidMem) {
        se->fpVidMem = g->fpVidMem;
        se->pitch = g->lPitch;
    } else if (!g->fpVidMem) {
        se->pdev = (VAG_PDEV_DD *)dd->dhpdev;
        se->scanout = VagScanout(dd, se->width, se->height, se->bpp, &se->pitch);
    }
    return TRUE;
}

static VOID VagCopyFlipRow(PUCHAR dst, const UCHAR *src, ULONG bytes)
{
    CopyBytesDD(dst, src, bytes);
}

/* Read a dirty GPU-rendered backed flip buffer directly into FrameBufferBase,
 * leaving rtDirty=TRUE so any future CPU Lock/Blt still syncs into fpVidMem. */
/* Finish an in-flight async flip staging slot into FrameBufferBase (if valid). */
static BOOL VagFinishFlipSlot(VAG_NPT_RING *r, VAG_FLIP_SLOT *fs,
                              PUCHAR liveFb, LONG livePitch,
                              ULONG liveW, ULONG liveH)
{
    PUCHAR outDst = NULL;
    LONG outPitch = 0;
    LONGLONG start = 0;
    BOOL ok;
    if (!fs || !fs->inFlight) return TRUE;
    if (liveFb && fs->dstFb == liveFb && fs->dstPitch == livePitch &&
        fs->w <= liveW && fs->h <= liveH && fs->bpp &&
        fs->dstPitch >= (LONG)(fs->w * fs->bpp)) {
        outDst = liveFb;
        outPitch = livePitch;
    }
    if (g_timeTransfers) EngQueryPerformanceCounter(&start);
    r->inFlipRead = TRUE;
    ok = VagNptCmdMapReadTex2dEx(r, fs->stgTexId, fs->readResId, fs->readKva,
                                 fs->readSize, fs->w, fs->h, fs->bpp,
                                 outDst, outPitch);
    r->inFlipRead = FALSE;
    fs->inFlight = FALSE;
    if (!ok) {
        ++g_stats.readFail;
        ++g_perf.flipReadFail;
        VagPerfFirstFail(0x201UL, (fs->w << 16) | (fs->h & 0xFFFFUL),
                         r->status ? *r->status : 0UL);
        VagNptRingClose(r);
        return FALSE;
    }
    r->pendingDraws = 0;
    r->pendingSwvpDraws = 0;
    r->pendingFfDraws = 0;
    r->pendingBytes = 0;
    VagRecordTransfer(VAG_READ_FLIP_DIRECT, (ULONGLONG)fs->w * fs->h * fs->bpp, start);
    ++g_stats.readOk;
    ++g_detail.flipRead;
    return TRUE;
}

static VOID VagDiscardFlipSlots(VAG_NPT_RING *r)
{
    ULONG i;
    if (!r || !r->open) return;
    for (i = 0; i < VAG_FLIP_SLOTS; ++i) {
        if (r->flipSlots[i].inFlight) {
            (VOID)VagFinishFlipSlot(r, &r->flipSlots[i], NULL, 0, 0, 0);
        }
    }
}

static int VagFlipAsyncDirect(PDD_SURFACE_LOCAL surf, PUCHAR fbDst, LONG fbPitch,
                              ULONG copyW, ULONG copyH, BOOL isZeroFlip)
{
    DD_SURFACE_GLOBAL *g = surf->lpGbl;
    ULONG keyPtr = isZeroFlip ? (ULONG)(ULONG_PTR)fbDst : (ULONG)(ULONG_PTR)g->fpVidMem;
    VAG_D3D_CTX *ctx = VagFindCtxForRt(surf, keyPtr);
    VAG_NPT_RING *r;
    ULONG curIdx, prevIdx, needed, fmt;
    VAG_FLIP_SLOT *cur, *prev;
    if (!ctx || !ctx->nptRing.rtDirty) {
        VAG_SURF_ENTRY *se = FindSurfaceForCallback(surf);
        ULONG i;
        for (i = 0; se && i < VAG_MAX_D3D_CTX; ++i) {
            VAG_D3D_CTX *other = &g_contexts[i];
            VAG_NPT_RING *orng = &other->nptRing;
            if (other->active && other->ownerProcess == se->ownerProcess &&
                other->pdev == se->pdev && other->ddlcl == se->ddlcl && orng->open) {
                if (orng->rtValid && orng->rtDirty && orng->rtFpVidMem == (ULONG_PTR)keyPtr) {
                    ctx = other;
                    ++g_detail.flipAlias;
                    break;
                }
                {
                    ULONG pi;
                    for (pi = 0; pi < VAG_NPT_RT_POOL; ++pi) {
                        const VAG_NPT_RT_SLOT *ps = &orng->rtPool[pi];
                        if (ps->rtValid && ps->rtDirty && ps->rtFpVidMem == (ULONG_PTR)keyPtr) {
                            VagSwapRtPool(orng, pi);
                            ctx = other;
                            ++g_detail.flipAlias;
                            break;
                        }
                    }
                    if (ctx == other) break;
                }
            }
        }
    }
    if (!ctx || !ctx->nptRing.open || !ctx->nptRing.rtValid || !ctx->nptRing.rtDirty)
        return 0;
    r = &ctx->nptRing;
    if (r->rtW > copyW || r->rtH > copyH || r->rtW > g->wWidth || r->rtH > g->wHeight ||
        !r->rtTexId || !r->rtBpp)
        return 0;
    needed = VagComputeReadBlobSize(r->rtW, r->rtH, r->rtBpp);
    if (!needed) return 0;

    curIdx = r->flipSlotNext & 1UL;
    prevIdx = curIdx ^ 1UL;
    cur = &r->flipSlots[curIdx];
    prev = &r->flipSlots[prevIdx];

    /* 1. Complete previous frame (already rendered while guest encoded this frame!). */
    if (prev->inFlight) {
        if (!VagFinishFlipSlot(r, prev, fbDst, fbPitch, copyW, copyH))
            return -1;
    }
    /* Ensure current slot is free and matches current RT dimensions/format. */
    if (cur->inFlight) {
        if (!VagFinishFlipSlot(r, cur, fbDst, fbPitch, copyW, copyH))
            return -1;
    }
    fmt = r->rtDxgiFmt ? r->rtDxgiFmt :
          (r->rtBpp == 2UL ? VAG_DXGI_FORMAT_B5G6R5_UNORM : VAG_DXGI_FORMAT_B8G8R8A8_UNORM);
    if (cur->stgTexId && (cur->w != r->rtW || cur->h != r->rtH ||
                          cur->bpp != r->rtBpp || cur->dxgiFmt != fmt)) {
        VagNptCmdRelease(r, cur->stgTexId);
        cur->stgTexId = 0;
    }
    if (!cur->stgTexId) {
        if (!VagNptCmdCreateTex2d(r, r->rtW, r->rtH, fmt,
                                  VAG_D3D11_USAGE_STAGING, 0UL,
                                  VAG_D3D11_CPU_ACCESS_READ, FALSE, &cur->stgTexId))
            return 0;
        cur->w = r->rtW;
        cur->h = r->rtH;
        cur->bpp = r->rtBpp;
        cur->dxgiFmt = fmt;
    }
    if (needed > cur->readSize) {
        ULONG id = 0;
        PUCHAR kva = NULL;
        if (!VagNptRingBlobCreate(r->miniport, r->ctxId, needed, &id, &kva))
            return 0;
        if (cur->readResId && !VagNptRingBlobDestroy(r->miniport, cur->readResId)) {
            (VOID)VagNptRingBlobDestroy(r->miniport, id);
            return 0;
        }
        cur->readResId = id;
        cur->readKva = kva;
        cur->readSize = needed;
        ++g_stats.grow;
    }

    /* 2. Enqueue GPU snapshot for THIS frame non-blockingly and publish immediately! */
    if (!VagNptCmdCopyResource(r, cur->stgTexId, r->rtTexId) ||
        !VagNptCmdFlush(r)) {
        VagNptRingClose(r);
        return -1;
    }
    cur->dstFb = fbDst;
    cur->dstPitch = fbPitch;
    cur->inFlight = TRUE;
    r->flipSlotNext = prevIdx;
    return 1;
}

static int VagFlipBackedDirect(PDD_SURFACE_LOCAL surf, PUCHAR fbDst, LONG fbPitch,
                               ULONG copyW, ULONG copyH)
{
    DD_SURFACE_GLOBAL *g = surf->lpGbl;
    VAG_D3D_CTX *ctx = VagFindCtxForRt(surf, (ULONG)(ULONG_PTR)g->fpVidMem);
    if (!ctx || !ctx->nptRing.rtDirty) {
        VAG_SURF_ENTRY *se = FindSurfaceForCallback(surf);
        ULONG i;
        for (i = 0; se && i < VAG_MAX_D3D_CTX; ++i) {
            VAG_D3D_CTX *other = &g_contexts[i];
            VAG_NPT_RING *r = &other->nptRing;
            if (other->active && other->ownerProcess == se->ownerProcess &&
                other->pdev == se->pdev && other->ddlcl == se->ddlcl && r->open) {
                if (r->rtValid && r->rtDirty && r->rtFpVidMem == (ULONG_PTR)g->fpVidMem) {
                    ctx = other;
                    ++g_detail.flipAlias;
                    break;
                }
                {
                    ULONG pi;
                    for (pi = 0; pi < VAG_NPT_RT_POOL; ++pi) {
                        const VAG_NPT_RT_SLOT *ps = &r->rtPool[pi];
                        if (ps->rtValid && ps->rtDirty && ps->rtFpVidMem == (ULONG_PTR)g->fpVidMem) {
                            VagSwapRtPool(r, pi);
                            ctx = other;
                            ++g_detail.flipAlias;
                            break;
                        }
                    }
                    if (ctx == other) break;
                }
            }
        }
    }
    if (!ctx || !ctx->nptRing.open || !ctx->nptRing.rtValid || !ctx->nptRing.rtDirty)
        return 0;
    if (ctx->nptRing.rtW > copyW || ctx->nptRing.rtH > copyH ||
        ctx->nptRing.rtW > g->wWidth || ctx->nptRing.rtH > g->wHeight)
        return 0;
    if (!VagMetalSyncToPtrEx(ctx, fbDst, fbPitch, VAG_READ_FLIP_DIRECT, TRUE))
        return -1;
    ++g_detail.flipRead;
    return 1;
}

/* DDraw 2D-only flip chains rotate the DD_SURFACE_GLOBAL association.
 * The old front offset zero must acquire independent old-front backing;
 * the new front becomes the actual scanout.  Do not alias both surfaces. */
static int VagFlip2DChain(PDD_FLIPDATA d, VAG_PDEV_DD *p, ULONG bits)
{
    DD_SURFACE_GLOBAL *front, *back;
    PUCHAR scan, src, rowTemp;
    ULONG bytes, y, size;
    LONG sp, bp;
    if (!d->lpSurfCurr || !d->lpSurfCurr->lpGbl ||
        !(d->lpSurfCurr->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE) ||
        !(d->lpSurfTarg->ddsCaps.dwCaps & DDSCAPS_FLIP) ||
        ((d->lpSurfCurr->ddsCaps.dwCaps | d->lpSurfTarg->ddsCaps.dwCaps) & DDSCAPS_3DDEVICE)) return 0;
    front = d->lpSurfCurr->lpGbl;
    back = d->lpSurfTarg->lpGbl;
    if (front == back || front->fpVidMem || front->dwReserved1 ||
        !back->fpVidMem || back->dwReserved1 != back->fpVidMem ||
        front->wWidth != back->wWidth || front->wHeight != back->wHeight ||
        back->wWidth != p->mode.VisScreenWidth || back->wHeight != p->mode.VisScreenHeight) return 0;
    scan = VagScanout(d->lpDD, back->wWidth, back->wHeight, bits, &sp);
    src = (PUCHAR)back->fpVidMem;
    bp = back->lPitch;
    bytes = back->wWidth * (bits / 8UL);
    size = back->dwUserMemSize;
    if (!scan || !bytes || bp < (LONG)bytes || back->wHeight > size / (ULONG)bp) return -1;
    rowTemp = (PUCHAR)EngAllocMem(0, bytes, 'fDgV');
    if (!rowTemp) return -1;
    for (y=0; y<back->wHeight; ++y) {
        CopyBytesDD(rowTemp, scan + y * sp, bytes);
        CopyBytesDD(scan + y * sp, src + y * bp, bytes);
        CopyBytesDD(src + y * bp, rowTemp, bytes);
    }
    EngFreeMem(rowTemp);
    /* Runtime rotates which global is front/back after this callback. */
    front->fpVidMem = back->fpVidMem;
    front->dwReserved1 = back->dwReserved1;
    front->dwUserMemSize = size;
    front->lPitch = bp;
    back->fpVidMem = 0;
    back->dwReserved1 = 0;
    back->dwUserMemSize = 0;
    back->lPitch = sp;
    return 1;
}

static DWORD APIENTRY VagDD_FlipScoped(PDD_FLIPDATA d)
{
    DD_SURFACE_GLOBAL *src;
    PUCHAR dst;
    LONG pitch;
    ULONG bits, row, copyW, copyH, bytes;
    VAG_PDEV_DD *p;
    LONGLONG copyStart = 0;
    static DWORD s_lastFlipRt = 0;
    if (!d || !d->lpSurfTarg || !d->lpSurfTarg->lpGbl)
        return DDHAL_DRIVER_NOTHANDLED;
    src = d->lpSurfTarg->lpGbl;
    {
        DWORD fkey = src->fpVidMem ? (DWORD)src->fpVidMem
            : (d->lpSurfTarg->lpSurfMore ? d->lpSurfTarg->lpSurfMore->dwSurfaceHandle : 0UL);
        if (fkey && fkey == s_lastFlipRt) ++g_perf.flipSameRt;
        else ++g_perf.flipDiffRt;
        s_lastFlipRt = fkey;
    }
    p = (d->lpDD && d->lpDD->dhpdev) ? (VAG_PDEV_DD *)d->lpDD->dhpdev : NULL;
    if (!p || !p->memory.FrameBufferBase) {
        ++g_stats.presentFail;
        d->ddRVal = DDERR_SURFACELOST;
        return DDHAL_DRIVER_HANDLED;
    }
    if (!VagRefreshFlip(d->lpDD, d->lpSurfTarg) ||
        !VagRefreshFlip(d->lpDD, d->lpSurfCurr)) {
        d->ddRVal = DDERR_SURFACEBUSY;
        return DDHAL_DRIVER_HANDLED;
    }
    bits = src->ddpfSurface.dwRGBBitCount;
    if (!bits) bits = p->mode.BitsPerPlane;
    if (bits != 16 && bits != 32) {
        ++g_stats.presentFail;
        d->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    {
        int f2 = VagFlip2DChain(d, p, bits);
        if (f2 < 0) goto lost;
        if (f2 > 0) {
            ++g_stats.flip;
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    if (!src->fpVidMem) {
        ++g_detail.zeroFlip;
        dst = VagScanout(d->lpDD, src->wWidth, src->wHeight, bits, &pitch);
        if (!dst) goto lost;
        if (g_optFlags & VAG_OPT_ASYNC_FLIP) {
            int af = VagFlipAsyncDirect(d->lpSurfTarg, dst, pitch,
                                        src->wWidth, src->wHeight, TRUE);
            if (af < 0) goto lost;
            if (af > 0) {
                ++g_stats.flip;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
        }
        if (!VagSyncSurface(d->lpSurfTarg, dst, pitch, TRUE)) goto lost;
        ++g_stats.flip;
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    dst = (PUCHAR)p->memory.FrameBufferBase;
    pitch = p->mode.ScreenStride;
    copyW = src->wWidth < p->mode.VisScreenWidth ? src->wWidth : p->mode.VisScreenWidth;
    copyH = src->wHeight < p->mode.VisScreenHeight ? src->wHeight : p->mode.VisScreenHeight;
    bytes = copyW * (bits / 8UL);
    if (!copyW || !copyH || src->fpVidMem < 0x10000UL ||
        src->lPitch < (LONG)bytes ||
        bits != p->mode.BitsPerPlane ||
        pitch < (LONG)bytes ||
        copyH > p->memory.FrameBufferLength / (ULONG)pitch) {
        ++g_stats.presentFail;
        d->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }
    if (src->dwReserved1 == src->fpVidMem && src->dwUserMemSize &&
        copyH > src->dwUserMemSize / (ULONG)src->lPitch) {
        ++g_stats.presentFail;
        d->ddRVal = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }
    if (g_optFlags & VAG_OPT_ASYNC_FLIP) {
        int af = VagFlipAsyncDirect(d->lpSurfTarg, dst, pitch, copyW, copyH, FALSE);
        if (af < 0) goto lost;
        if (af > 0) {
            ++g_stats.flip;
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    if (g_optFlags & VAG_OPT_DIRECT_FLIP) {
        int df = VagFlipBackedDirect(d->lpSurfTarg, dst, pitch, copyW, copyH);
        if (df < 0) goto lost;
        if (df > 0) {
            ++g_stats.flip;
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
    }
    if (!VagSyncSurface(d->lpSurfTarg, (PUCHAR)src->fpVidMem, src->lPitch, TRUE)) goto lost;
    if (g_timeTransfers) EngQueryPerformanceCounter(&copyStart);
    for (row = 0; row < copyH; ++row)
        VagCopyFlipRow(dst + row * pitch,
                       (const UCHAR *)src->fpVidMem + row * src->lPitch, bytes);
    VagRecordTransfer(VAG_COPY_FLIP, (ULONGLONG)bytes * copyH, copyStart);
    ++g_stats.flip;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
lost:
    ++g_stats.presentFail;
    d->ddRVal = DDERR_SURFACELOST;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetBltStatus(PDD_GETBLTSTATUSDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetFlipStatus(PDD_GETFLIPSTATUSDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_MapMemory(PDD_MAPMEMORYDATA d)
{
    VAG_PDEV_DD *pdev;
    VIDEO_MEMORY vmem;
    VIDEO_MEMORY_INFORMATION vmi;
    DWORD returned = 0;

    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    pdev = (d->lpDD && d->lpDD->dhpdev) ? (VAG_PDEV_DD *)d->lpDD->dhpdev : NULL;
    if (!pdev || !pdev->miniport || !pdev->memory.FrameBufferLength) {
        d->fpProcess = 0;
        d->ddRVal = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }

    ZeroBytes(&vmem, sizeof(vmem));

    if (d->bMap) {
        ZeroBytes(&vmi, sizeof(vmi));
        /* Per ntddvdeo.h, IOCTL_VIDEO_MAP_VIDEO_MEMORY takes the target
         * process handle in RequestedVirtualAddress. */
        vmem.RequestedVirtualAddress = d->hProcess;
        if (EngDeviceIoControl(pdev->miniport,
                               IOCTL_VIDEO_MAP_VIDEO_MEMORY,
                               &vmem, sizeof(vmem),
                               &vmi, sizeof(vmi),
                               &returned) != 0 || !vmi.FrameBufferBase) {
            d->fpProcess = 0;
            d->ddRVal = DDERR_GENERIC;
            return DDHAL_DRIVER_HANDLED;
        }
        d->fpProcess = (FLATPTR)vmi.FrameBufferBase;
        d->ddRVal = DD_OK;
    } else {
        if (d->fpProcess) {
            vmem.RequestedVirtualAddress = (PVOID)d->fpProcess;
            (VOID)EngDeviceIoControl(pdev->miniport,
                                     IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
                                     &vmem, sizeof(vmem),
                                     NULL, 0,
                                     &returned);
        }
        d->fpProcess = 0;
        d->ddRVal = DD_OK;
    }
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_WaitForVerticalBlank(PDD_WAITFORVERTICALBLANKDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->bIsInVB = TRUE;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetScanLine(PDD_GETSCANLINEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->dwScanLine = 0;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetAvailDriverMemory(PDD_GETAVAILDRIVERMEMORYDATA d)
{
    ULONG total, used;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->DDSCaps.dwCaps & (DDSCAPS_NONLOCALVIDMEM | DDSCAPS_OVERLAY | DDSCAPS_PRIMARYSURFACE)) {
        d->dwTotal = 0;
        d->dwFree = 0;
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    EngAcquireSemaphore(g_registryLock);
    total = g_driverPoolTotal;
    used = g_surfaceAllocBytes;
    EngReleaseSemaphore(g_registryLock);
    d->dwTotal = total;
    d->dwFree = used < total ? total - used : 0;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_SetExclusiveMode(PDD_SETEXCLUSIVEMODEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_FlipToGDISurface(PDD_FLIPTOGDISURFACEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

#define VAG_CHAIN_CAPS (DDSCAPS_PRIMARYSURFACE | DDSCAPS_FRONTBUFFER | DDSCAPS_BACKBUFFER | DDSCAPS_FLIP)

/* Resolve offset zero from this DD object's PDEV while the callback is live.
 * Do not retain or dereference DD runtime structs during later DP2 calls. */
static BOOL VagRegisterSurface(PDD_DIRECTDRAW_LOCAL local, PDD_SURFACE_LOCAL lcl)
{
    PDD_DIRECTDRAW_GLOBAL dd = local ? local->lpGbl : NULL;
    PDD_SURFACE_GLOBAL g = lcl ? lcl->lpGbl : NULL;
    DWORD handle = lcl && lcl->lpSurfMore ? lcl->lpSurfMore->dwSurfaceHandle : 0;
    VAG_SURF_ENTRY *se;
    ULONG fbBits, dxgiFmt, bpp, bc, enc, depth;
    DWORD caps2;
    if (!g || !handle) return TRUE;
    caps2 = lcl->lpSurfMore ? lcl->lpSurfMore->ddsCapsEx.dwCaps2 : 0;
    depth = (caps2 & DDSCAPS2_VOLUME)
        ? (lcl->lpSurfMore->ddsCapsEx.dwCaps4 ? lcl->lpSurfMore->ddsCapsEx.dwCaps4 : 1UL)
        : 1UL;
    se = FindSurface(local, handle);
    if (!g->fpVidMem && (lcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY)) {
        if (se) VagForgetSurface(se);
        VagFreeOwned(lcl);
        ++g_detail.sysDrop;
        return TRUE;
    }
    fbBits = (dd && dd->dhpdev && (lcl->ddsCaps.dwCaps & VAG_CHAIN_CAPS))
        ? ((VAG_PDEV_DD *)dd->dhpdev)->mode.BitsPerPlane : 32UL;
    VagSurfaceFormatInfo(g, fbBits, &dxgiFmt, &bpp, &bc, &enc);
    if (se && (se->gbl != g || se->fpVidMem != g->fpVidMem ||
               se->width != g->wWidth || se->height != g->wHeight ||
               se->depth != depth ||
               se->bc != bc || se->dxgiFmt != dxgiFmt)) {
        VagForgetSurface(se);
        se = NULL;
    }
    if (!se) se = AllocSurface(local, handle);
    if (!se) return FALSE;
    se->lcl = lcl;
    se->gbl = g;
    se->ddsCaps = lcl->ddsCaps.dwCaps;
    se->pdev = dd ? (VAG_PDEV_DD *)dd->dhpdev : NULL;
    se->width = g->wWidth;
    se->height = g->wHeight;
    se->depth = depth;
    se->pitch = g->lPitch;
    se->bc = bc;
    se->dxgiFmt = dxgiFmt;
    se->caps2 = caps2;
    se->encoding = enc;
    se->bpp = bpp;
    if (se->bc && se->width <= 8192UL) {
        ULONG blockPitch = ((se->width + 3UL) / 4UL) * (se->bc == 71 ? 8UL : 16UL);
        if (!se->pitch || (se->pitch > 0 &&
            (ULONG)se->pitch == blockPitch * ((se->height + 3UL) / 4UL)))
            se->pitch = (LONG)blockPitch;
    } else if (!se->bc && !se->pitch && se->width <= 8192UL && !(se->ddsCaps & DDSCAPS_EXECUTEBUFFER)) {
        se->pitch = (LONG)(se->width * ((se->bpp + 7UL) / 8UL));
    }
    se->fpVidMem = g->fpVidMem;
    se->bufBytes = (se->ddsCaps & DDSCAPS_EXECUTEBUFFER)
        ? (g->dwUserMemSize ? g->dwUserMemSize
                            : (g->lPitch > 0 ? (ULONG)g->lPitch : 0UL))
        : 0UL;
    se->scanout = NULL;
    if (!se->fpVidMem && (se->ddsCaps & VAG_CHAIN_CAPS))
        se->scanout = VagScanout(dd, se->width, se->height, se->bpp, &se->pitch);
    if (!++se->version) se->version = 1;
    PublishSurface(se);
    return TRUE;
}

/* XP reports the +X root and attaches five siblings, in no fixed order.
 * Keep handles and generation numbers, never an attachment-list pointer. */
static VAG_SURF_ENTRY *VagCubeFace(VAG_SURF_ENTRY *root, ULONG face)
{
    VAG_SURF_ENTRY *se;
    if (!face) return root;
    if (face >= 6 || !root->faceHandle[face-1]) return NULL;
    se = FindSurfaceOwnedScoped(root->ownerProcess,root->ddlcl, root->faceHandle[face-1]);
    return se && se->gen == root->faceGen[face-1] ? se : NULL;
}

static BOOL VagRegisterCubeFaces(PDD_DIRECTDRAW_LOCAL local, PDD_SURFACE_LOCAL first)
{
    PDD_ATTACHLIST link;
    ULONG n;
    VAG_SURF_ENTRY *root = FindSurface(local, first->lpSurfMore->dwSurfaceHandle);
    if (root) {
        ZeroBytes(root->faceHandle, sizeof(root->faceHandle));
        ZeroBytes(root->faceGen, sizeof(root->faceGen));
        root->cubeRootHandle = root->handle;
        root->cubeRootGen = root->gen;
        root->cubeFaceIdx = 0;
    }
    for (n = 0, link = first->lpAttachList; link && n < 16; ++n, link = link->lpLink) {
        PDD_SURFACE_LOCAL a = link->lpAttached;
        VAG_SURF_ENTRY *se;
        ULONG i;
        DWORD caps;
        if (!a || !a->lpGbl || !a->lpSurfMore || !a->lpSurfMore->dwSurfaceHandle ||
            a->lpGbl->wWidth != first->lpGbl->wWidth ||
            a->lpGbl->wHeight != first->lpGbl->wHeight) continue;
        caps = a->lpSurfMore->ddsCapsEx.dwCaps2;
        for (i = 0; i < 5; ++i)
            if ((caps & DDSCAPS2_CUBEMAP_ALLFACES) == (DDSCAPS2_CUBEMAP_NEGATIVEX << i)) break;
        if (i == 5) continue;
        if (!VagRegisterSurface(local, a)) return FALSE;
        se = FindSurface(local, a->lpSurfMore->dwSurfaceHandle);
        if (root && se) {
            root->faceHandle[i] = se->handle;
            root->faceGen[i] = se->gen;
            se->cubeRootHandle = root->handle;
            se->cubeRootGen = root->gen;
            se->cubeFaceIdx = (UCHAR)(i + 1UL);
        }
    }
    return TRUE;
}

static DWORD APIENTRY VagDD_CreateSurfaceExScoped(PDD_CREATESURFACEEXDATA d)
{
    PDD_SURFACE_LOCAL first, cur;
    ULONG depth;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    first = cur = d->lpDDSLcl;
    /* XP may notify only the root of an attached flipping chain. Walk the
     * forward links only, with explicit limits on malformed circular lists. */
    for (depth = 0; cur && depth < 16; ++depth) {
        PDD_ATTACHLIST link;
        ULONG n;
        if (!VagRegisterSurface(d->lpDDLcl, cur)) {
            d->ddRVal = DDERR_OUTOFMEMORY;
            return DDHAL_DRIVER_HANDLED;
        }
        if (cur->lpGbl && cur->lpSurfMore &&
            (cur->lpSurfMore->ddsCapsEx.dwCaps2 & DDSCAPS2_CUBEMAP_POSITIVEX) &&
            !VagRegisterCubeFaces(d->lpDDLcl, cur)) {
            d->ddRVal = DDERR_OUTOFMEMORY;
            return DDHAL_DRIVER_HANDLED;
        }
        if (depth) ++g_detail.attached;
        /* Always register attached Z-buffer surfaces (e.g. AutoDepthStencil
         * attached to Primary/BackBuffer), not just FLIP chain members. */
        link = cur->lpAttachList;
        cur = NULL;
        for (n = 0; link && n < 16; ++n, link = link->lpLink) {
            PDD_SURFACE_LOCAL next = link->lpAttached;
            if (!next || next == first) continue;
            if (next->ddsCaps.dwCaps & DDSCAPS_ZBUFFER) {
                (VOID)VagRegisterSurface(d->lpDDLcl, next);
            }
            if (!cur && (next->ddsCaps.dwCaps & DDSCAPS_FLIP) &&
                !(next->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY)) {
                cur = next;
            }
        }
        if (cur && (first->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY)) cur = NULL;
    }
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_DestroyDDLocalScoped(PDD_DESTROYDDLOCALDATA d, HANDLE owner)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    FreeSurfacesForLocal(d->pDDLcl, owner);
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* ---- Direct3D HAL / DP2 Callbacks ---- */

static DWORD APIENTRY VagD3D_ContextCreateScoped(LPD3DNTHAL_CONTEXTCREATEDATA d)
{
    VAG_D3D_CTX *ctx;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    if (d->lpDDLcl && d->lpDDLcl->lpGbl && d->lpDDLcl->lpGbl->dhpdev &&
        (ctx = ReserveContext(d->lpDDLcl, (VAG_PDEV_DD *)d->lpDDLcl->lpGbl->dhpdev)) != NULL) {
        VagTr_SetTransform(&ctx->transforms, 0, NULL, FALSE);
        VagTr_SetTransform(&ctx->transforms, 1, NULL, FALSE);
        VagTr_SetTransform(&ctx->transforms, 2, NULL, FALSE);
        ctx->rs[VAG_D3DRS_ZENABLE] = d->lpDDSZLcl ? 1 : 0;
        ctx->rs[VAG_D3DRS_LIGHTING] = 1;
        ctx->rs[VAG_D3DRS_COLORVERTEX] = 1;
        ctx->rs[VAG_D3DRS_FILLMODE] = 3;         /* SOLID */
        ctx->rs[VAG_D3DRS_ZWRITEENABLE] = 1;
        ctx->rs[VAG_D3DRS_SRCBLEND] = 2;         /* ONE */
        ctx->rs[VAG_D3DRS_DESTBLEND] = 1;        /* ZERO */
        ctx->rs[VAG_D3DRS_CULLMODE] = 3;         /* CCW */
        ctx->rs[VAG_D3DRS_ZFUNC] = 4;            /* LESSEQUAL */
        ctx->rs[VAG_D3DRS_STENCILENABLE] = 0;
        ctx->rs[VAG_D3DRS_STENCILFAIL] = 1;      /* KEEP */
        ctx->rs[VAG_D3DRS_STENCILZFAIL] = 1;     /* KEEP */
        ctx->rs[VAG_D3DRS_STENCILPASS] = 1;      /* KEEP */
        ctx->rs[VAG_D3DRS_STENCILFUNC] = 8;      /* ALWAYS */
        ctx->rs[VAG_D3DRS_STENCILREF] = 0;
        ctx->rs[VAG_D3DRS_STENCILMASK] = 0xFF;
        ctx->rs[VAG_D3DRS_STENCILWRITEMASK] = 0xFF;
        ctx->rs[VAG_D3DRS_TEXTUREFACTOR] = 0xFFFFFFFFUL;
        ctx->rs[VAG_D3DRS_COLORWRITEENABLE] = 0xF;
        ctx->rs[VAG_D3DRS_BLENDOP] = 1;          /* ADD */
        ctx->rs[VAG_D3DRS_TWOSIDEDSTENCILMODE] = 0;
        ctx->rs[VAG_D3DRS_CCW_STENCILFAIL] = 1;
        ctx->rs[VAG_D3DRS_CCW_STENCILZFAIL] = 1;
        ctx->rs[VAG_D3DRS_CCW_STENCILPASS] = 1;
        ctx->rs[VAG_D3DRS_CCW_STENCILFUNC] = 8;
        ctx->rs[VAG_D3DRS_BLENDFACTOR] = 0xFFFFFFFFUL;
        ctx->rs[VAG_D3DRS_SEPARATEALPHABLEND] = 0;
        ctx->rs[VAG_D3DRS_SRCBLENDALPHA] = 2;    /* ONE */
        ctx->rs[VAG_D3DRS_DESTBLENDALPHA] = 1;   /* ZERO */
        ctx->rs[VAG_D3DRS_BLENDOPALPHA] = 1;     /* ADD */
        ctx->scissorValid = FALSE;
        ctx->rsGen = 1UL;
        {
            HANDLE mp = (d->lpDDLcl && d->lpDDLcl->lpGbl && d->lpDDLcl->lpGbl->dhpdev)
                ? ((VAG_PDEV_DD *)d->lpDDLcl->lpGbl->dhpdev)->miniport
                : NULL;
            if (mp) {
                VAG_NPT_REQ req;
                ZeroBytes(&req, sizeof(req));
                req.op = VAG_NPT_OP_CTX_CREATE;
                req.name[0] = 'v'; req.name[1] = 'a'; req.name[2] = 'g';
                req.name[3] = 'd'; req.name[4] = 'd';
                ctx->miniport = mp;
                if (VagNptCall(mp, &req) && req.ctxId) {
                    ctx->neptuneCtxId = req.ctxId;
                    ++g_detail.ctxLive;
                }
            }
        }
        if (!ctx->neptuneCtxId) {
            ReleaseContextSlot(ctx);
            d->dwhContext = 0;
            d->ddrval = DDERR_OUTOFVIDEOMEMORY;
            return DDHAL_DRIVER_HANDLED;
        }
        if (d->lpDDSLcl && d->lpDDSLcl->lpSurfMore) {
            if (!VagRegisterSurface(ctx->ddlcl, d->lpDDSLcl)) {
                VagMetalShutdown(ctx);
                ReleaseContextSlot(ctx);
                d->ddrval = DDERR_OUTOFMEMORY;
                return DDHAL_DRIVER_HANDLED;
            }
            ctx->rtHandle = d->lpDDSLcl->lpSurfMore->dwSurfaceHandle;
        }
        if (d->lpDDSZLcl && d->lpDDSZLcl->lpSurfMore) {
            (VOID)VagRegisterSurface(ctx->ddlcl, d->lpDDSZLcl);
            ctx->dsHandle = d->lpDDSZLcl->lpSurfMore->dwSurfaceHandle;
        }
        PublishContext(ctx);
        d->dwhContext = ctx->token;
        d->ddrval = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    d->dwhContext = 0;
    d->ddrval = DDERR_OUTOFMEMORY;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagD3D_ContextDestroyScoped(LPD3DNTHAL_CONTEXTDESTROYDATA d)
{
    VAG_D3D_CTX *ctx;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    ctx = RetireContextToken(d->dwhContext);
    if (ctx) {
        VagMetalShutdown(ctx);
        ReleaseContextSlot(ctx);
        d->ddrval = DD_OK;
    } else {
        d->ddrval = DDERR_INVALIDPARAMS;
    }
    return DDHAL_DRIVER_HANDLED;
}

#if VAG_METAL_CLEAR
static ULONG VagComputeReadBlobSize(ULONG w, ULONG h, ULONG bppBytes)
{
    ULONG pitch;
    ULONG raw;
    if (!w || !h || (bppBytes != 2UL && bppBytes != 4UL && bppBytes != 8UL) ||
        w > 8192UL || h > 8192UL) return 0;
    pitch = (w * bppBytes + 255UL) & ~255UL;
    raw = pitch * h;
    if (raw < pitch || raw > VAG_NPT_MAX_BLOB_BYTES) return 0;
    return (raw + 4095UL) & ~4095UL;
}

static BOOL VagMetalEnsureDevice(VAG_D3D_CTX *ctx, ULONG w, ULONG h, ULONG bppBytes)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG fl = 0;
    ULONG readBytes;

    if (r->dead || !ctx->neptuneCtxId || !ctx->miniport) return FALSE;
    if (r->devReady) return TRUE;

    readBytes = VagComputeReadBlobSize(w, h, bppBytes);
    if (!readBytes) return FALSE;

    if (!r->open) {
        if (!VagNptRingOpen(r, ctx->miniport, ctx->neptuneCtxId, readBytes)) {
            return FALSE;
        }
    }
    if (!VagNptCmdCreateDevice(r, &fl)) {
        VagNptRingClose(r);
        return FALSE;
    }
    return TRUE;
}

static BOOL VagIsFp16Dxgi(ULONG fmt)
{
    return fmt == VAG_DXGI_FORMAT_R16_FLOAT ||
           fmt == VAG_DXGI_FORMAT_R16G16_FLOAT ||
           fmt == VAG_DXGI_FORMAT_R16G16B16A16_FLOAT;
}

static BOOL VagIsOpaqueSurf(const VAG_SURF_ENTRY *s)
{
    if (!s) return FALSE;
    if (s->encoding == VAG_UPLOAD_XRGB || s->encoding == VAG_UPLOAD_L16) return TRUE;
    if (s->encoding == VAG_UPLOAD_LUMINANCE && s->bpp == 8UL) return TRUE;
    return s->dxgiFmt == VAG_DXGI_FORMAT_B5G6R5_UNORM ||
           s->dxgiFmt == VAG_DXGI_FORMAT_R32_FLOAT ||
           s->dxgiFmt == VAG_DXGI_FORMAT_R32G32_FLOAT ||
           s->dxgiFmt == VAG_DXGI_FORMAT_R16_FLOAT ||
           s->dxgiFmt == VAG_DXGI_FORMAT_R16G16_FLOAT ||
           s->dxgiFmt == VAG_DXGI_FORMAT_R8G8_SNORM ||
           s->dxgiFmt == VAG_DXGI_FORMAT_R16_UNORM ||
           s->dxgiFmt == VAG_DXGI_FORMAT_R16G16_UNORM;
}

static BOOL VagMetalBindRt(VAG_NPT_RING *r, ULONGLONG dsvId)
{
    if (r->rtSrvId) {
        ULONG s;
        for (s = 0; s < 16UL; ++s) {
            if (r->boundSrvValid[s] && r->boundSrv[s] == r->rtSrvId) {
                (VOID)VagNptCmdPsSetSrv(r, s, 1UL, 0);
            }
        }
        for (s = 0; s < 4UL; ++s) {
            if (r->boundVsSrvValid[s] && r->boundVsSrv[s] == r->rtSrvId) {
                (VOID)VagNptCmdVsSetSrv(r, s, 1UL, 0);
            }
        }
    }
    return VagNptCmdOmSetRt(r, r->rtvId, dsvId);
}

static VAG_CUBE_RT *VagMetalFindCubeRt(VAG_D3D_CTX *ctx, DWORD rootHandle, ULONG rootGen,
                                        ULONG size, ULONG dxgiFmt)
{
    ULONG i;
    for (i = 0; i < VAG_MAX_CUBE_RTS; ++i) {
        VAG_CUBE_RT *cr = &ctx->cubeRts[i];
        if (cr->used && cr->rootHandle == rootHandle && cr->rootGen == rootGen &&
            cr->size == size && cr->dxgiFmt == dxgiFmt) {
            return cr;
        }
    }
    return NULL;
}

static VAG_CUBE_RT *VagMetalEnsureCubeRt(VAG_D3D_CTX *ctx, DWORD rootHandle, ULONG rootGen,
                                          ULONG size, ULONG dxgiFmt)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    VAG_CUBE_RT *cr = VagMetalFindCubeRt(ctx, rootHandle, rootGen, size, dxgiFmt);
    ULONG i;
    if (cr) return cr;
    for (i = 0; i < VAG_MAX_CUBE_RTS; ++i) {
        if (!ctx->cubeRts[i].used) { cr = &ctx->cubeRts[i]; break; }
    }
    if (!cr) return NULL;
    ZeroBytes(cr, sizeof(*cr));
    if (!VagNptCmdCreateTex2d(r, size, size, dxgiFmt,
                              VAG_D3D11_USAGE_DEFAULT,
                              VAG_D3D11_BIND_RENDER_TARGET | VAG_D3D11_BIND_SHADER_RESOURCE,
                              0UL, TRUE, &cr->texId)) {
        return NULL;
    }
    if (!VagNptCmdCreateSrv(r, cr->texId, &cr->srvId)) {
        VagNptCmdRelease(r, cr->texId);
        cr->texId = 0;
        return NULL;
    }
    cr->used = TRUE;
    cr->rootHandle = rootHandle;
    cr->rootGen = rootGen;
    cr->size = size;
    cr->dxgiFmt = dxgiFmt;
    ++g_perf.rtCreate;
    return cr;
}

static BOOL VagMetalEnsureTarget(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG needed, bppBytes, dxgiFmt, pi, bindFlags;
    BOOL isTex2dRt;
    PUCHAR rtPtr;
    if (!r->devReady || !rt || !rt->width || !rt->height) return FALSE;
    rtPtr = VagRtCpuPtr(rt);
    if (!rtPtr) return FALSE;
    if (rt->dxgiFmt && !rt->bc &&
        (rt->bpp == 16UL || rt->bpp == 32UL || rt->bpp == 64UL || rt->bpp == 128UL)) {
        bppBytes = rt->bpp / 8UL;
        dxgiFmt = rt->dxgiFmt;
    } else if (rt->bpp == 32UL) {
        bppBytes = 4UL;
        dxgiFmt = VAG_DXGI_FORMAT_B8G8R8A8_UNORM;
    } else if (rt->bpp == 16UL) {
        bppBytes = 2UL;
        dxgiFmt = VAG_DXGI_FORMAT_B5G6R5_UNORM;
    } else {
        return FALSE;
    }
    needed = VagComputeReadBlobSize(rt->width, rt->height, bppBytes);
    if (!needed) return FALSE;
    rt->everUsedAsRt = TRUE;

    if (r->rtHandle == rt->handle &&
        r->rtGen == rt->gen &&
        r->rtW == rt->width &&
        r->rtH == rt->height &&
        r->rtBpp == bppBytes &&
        r->rtDxgiFmt == dxgiFmt &&
        r->rtFpVidMem == (ULONG)(ULONG_PTR)rtPtr &&
        r->rtTexId && r->rtvId) {
        r->rtLastUse = ++r->rtUseSeq;
        ++g_perf.rtSameHit;
        return TRUE;
    }
    for (pi = 0; pi < VAG_NPT_RT_POOL; ++pi) {
        VAG_NPT_RT_SLOT *ps = &r->rtPool[pi];
        if (ps->rtHandle == rt->handle &&
            ps->rtGen == rt->gen &&
            ps->rtW == rt->width &&
            ps->rtH == rt->height &&
            ps->rtBpp == bppBytes &&
            ps->rtDxgiFmt == dxgiFmt &&
            ps->rtFpVidMem == (ULONG)(ULONG_PTR)rtPtr &&
            ps->rtTexId && ps->rtvId) {
            VagSwapRtPool(r, pi);
            r->rtLastUse = ++r->rtUseSeq;
            ++g_perf.rtSameHit;
            return TRUE;
        }
    }
    /* Preserve current active RT in the pool by swapping into an empty slot
     * (or the LRU slot so the least-recently-used RT gets evicted below). */
    if (r->rtTexId && r->rtvId) {
        ULONG victim = 0, bestUse = 0xFFFFFFFFUL;
        for (pi = 0; pi < VAG_NPT_RT_POOL; ++pi) {
            if (!r->rtPool[pi].rtTexId) {
                victim = pi;
                break;
            }
            if (r->rtPool[pi].rtLastUse < bestUse) {
                bestUse = r->rtPool[pi].rtLastUse;
                victim = pi;
            }
        }
        VagSwapRtPool(r, victim);
    }

    if (r->rtValid && r->rtDirty && r->rtHandle && r->rtFpVidMem && !r->rtIsCubeView) {
        VAG_SURF_ENTRY *oldRt = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, r->rtHandle);
        PUCHAR oldPtr = oldRt ? VagRtCpuPtr(oldRt) : NULL;
        if (oldRt && oldPtr && (ULONG)(ULONG_PTR)oldPtr == r->rtFpVidMem) {
            if (!VagMetalSyncToPtr(ctx, oldPtr, oldRt->pitch, VAG_READ_EVICT))
                return FALSE;
            ++oldRt->version;
        }
    }
    r->rtValid = FALSE;
    r->rtDirty = FALSE;
    if (!r->rtIsCubeView) {
        if (r->rtvId)    { VagNptCmdRelease(r, r->rtvId);    r->rtvId = 0; ++g_perf.rtRelease; }
        if (r->rtSrvId)  { VagNptCmdRelease(r, r->rtSrvId);  r->rtSrvId = 0; }
        if (r->rtTexId)  { VagNptCmdRelease(r, r->rtTexId);  r->rtTexId = 0; }
    } else {
        r->rtvId = 0;
        r->rtSrvId = 0;
        r->rtTexId = 0;
    }
    if (r->stgTexId) { VagNptCmdRelease(r, r->stgTexId); r->stgTexId = 0; }
    r->rtIsCubeView = FALSE;
    r->rtCubeFace = 0;
    r->rtHandle = 0;
    r->rtGen = 0;
    r->rtFpVidMem = 0;
    r->rtDxgiFmt = 0;

    if ((g_optFlags & VAG_OPT_CUBE_RT) && VagIsR32fCubeFace(rt) &&
        rt->cubeRootHandle && rt->width == rt->height && rt->cubeFaceIdx < 6) {
        VAG_SURF_ENTRY *root = FindSurfaceOwnedScoped(rt->ownerProcess,rt->ddlcl, rt->cubeRootHandle);
        if (root && root->gen == rt->cubeRootGen &&
            root->width == rt->width && root->height == rt->height) {
            VAG_CUBE_RT *cr = VagMetalEnsureCubeRt(ctx, root->handle, root->gen,
                                                   rt->width, dxgiFmt);
            if (cr) {
                ULONG face = (ULONG)rt->cubeFaceIdx;
                if (!cr->rtvId[face] &&
                    !VagNptCmdCreateRtvCubeFace(r, cr->texId, dxgiFmt, 0UL, face, &cr->rtvId[face])) {
                    return FALSE;
                }
                r->rtTexId = cr->texId;
                r->rtvId = cr->rtvId[face];
                r->rtSrvId = cr->srvId;
                r->rtIsCubeView = TRUE;
                r->rtCubeFace = (UCHAR)face;
                r->rtHandle = rt->handle;
                r->rtGen = rt->gen;
                r->rtW = rt->width;
                r->rtH = rt->height;
                r->rtBpp = bppBytes;
                r->rtDxgiFmt = dxgiFmt;
                r->rtFpVidMem = (ULONG)(ULONG_PTR)rtPtr;
                r->rtLastUse = ++r->rtUseSeq;
                return TRUE;
            }
        }
    }

    isTex2dRt = ((rt->ddsCaps & DDSCAPS_TEXTURE) != 0) &&
                ((rt->caps2 & DDSCAPS2_CUBEMAP) == 0);
    bindFlags = VAG_D3D11_BIND_RENDER_TARGET |
                (isTex2dRt ? VAG_D3D11_BIND_SHADER_RESOURCE : 0UL);
    if (!VagNptCmdCreateTex2d(r, rt->width, rt->height, dxgiFmt,
                              VAG_D3D11_USAGE_DEFAULT, bindFlags,
                              0UL, FALSE, &r->rtTexId)) {
        return FALSE;
    }
    if (!VagNptCmdCreateRtv(r, r->rtTexId, &r->rtvId)) {
        VagNptCmdRelease(r, r->rtTexId);
        r->rtTexId = 0;
        return FALSE;
    }
    if (isTex2dRt) {
        if (!VagNptCmdCreateSrv(r, r->rtTexId, &r->rtSrvId)) {
            r->rtSrvId = 0;
        }
    }
    ++g_perf.rtCreate;
    r->rtHandle = rt->handle;
    r->rtGen = rt->gen;
    r->rtW = rt->width;
    r->rtH = rt->height;
    r->rtBpp = bppBytes;
    r->rtDxgiFmt = dxgiFmt;
    r->rtFpVidMem = (ULONG)(ULONG_PTR)rtPtr;
    r->rtLastUse = ++r->rtUseSeq;
    return TRUE;
}

static ULONGLONG VagMetalEnsureDepthStencil(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                                            ULONG *outDxgiFmt)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    VAG_SURF_ENTRY *ds;
    ULONG dxgiFmt, i, slot;
    VAG_NPT_DS_ENTRY *e = NULL;
    if (outDxgiFmt) *outDxgiFmt = 0;
    if (!r->devReady || !ctx->dsHandle) {
        if (rt) ++g_hudDiag[1];
        return 0;
    }
    ds = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, ctx->dsHandle);
    if (!ds || !ds->width || !ds->height || ds->width > 8192UL || ds->height > 8192UL) {
        if (rt) ++g_hudDiag[2];
        return 0;
    }
    if (rt && (ds->width != rt->width || ds->height != rt->height)) {
        ++g_hudDiag[3];
        return 0;
    }
    dxgiFmt = (ds->dxgiFmt == VAG_DXGI_FORMAT_D16_UNORM)
        ? VAG_DXGI_FORMAT_D16_UNORM : VAG_DXGI_FORMAT_D24_UNORM_S8_UINT;
    for (i = 0; i < VAG_NPT_DS_CACHE; ++i) {
        if (r->dsCache[i].dsvId && r->dsCache[i].gen == ds->gen &&
            r->dsCache[i].w == ds->width && r->dsCache[i].h == ds->height &&
            r->dsCache[i].dxgiFmt == dxgiFmt) {
            if (outDxgiFmt) *outDxgiFmt = dxgiFmt;
            if (rt) {
                ++g_hudDiag[0];
                if (!ctx->rs[VAG_D3DRS_ZENABLE]) ++g_hudDiag[7];
            }
            return r->dsCache[i].dsvId;
        }
    }
    slot = r->dsNext & (VAG_NPT_DS_CACHE - 1UL);
    r->dsNext++;
    e = &r->dsCache[slot];
    if (e->dsvId) { VagNptCmdRelease(r, e->dsvId); e->dsvId = 0; }
    if (e->texId) { VagNptCmdRelease(r, e->texId); e->texId = 0; }
    ZeroBytes(e, sizeof(*e));
    if (!VagNptCmdCreateTex2d(r, ds->width, ds->height, dxgiFmt,
                              VAG_D3D11_USAGE_DEFAULT, VAG_D3D11_BIND_DEPTH_STENCIL,
                              0UL, FALSE, &e->texId)) {
        return 0;
    }
    if (!VagNptCmdCreateDsv(r, e->texId, &e->dsvId)) {
        VagNptCmdRelease(r, e->texId);
        e->texId = 0;
        return 0;
    }
    e->gen = ds->gen;
    e->handle = ds->handle;
    e->w = ds->width;
    e->h = ds->height;
    e->dxgiFmt = dxgiFmt;
    if (outDxgiFmt) *outDxgiFmt = dxgiFmt;
    return e->dsvId;
}

static BOOL VagMetalUploadTarget(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    PUCHAR rtPtr = VagRtCpuPtr(rt);
    if (!r->open || !r->rtTexId || !rt || !rtPtr || !r->rtBpp)
        return FALSE;
    if (!VagNptCmdUpdateTex2d(r, r->rtTexId, rt->width, rt->height, r->rtBpp,
                              rtPtr, rt->pitch,
                              r->rtIsCubeView ? (ULONG)r->rtCubeFace : 0UL,
                              VAG_UPLOAD_RAW)) {
        return FALSE;
    }
    r->rtValid = TRUE;
    r->rtDirty = FALSE;
    return TRUE;
}

/* ---- Zero-float TLVERTEX (XYZRHW+DIFFUSE) -> clip-space VTX4 ---- */
typedef struct {
    ULONG x, y, z;
    ULONG u, v;
    ULONG r, g, b, a;
} VAG_VTX4;

static LONG VagFloatBitsToFixedQ16(ULONG bits)
{
    ULONG sign, exp, mant;
    LONG shift;
    ULONG fixed;

    exp = (bits >> 23) & 0xFFUL;
    if (exp == 0) return 0; /* zero / denormal */
    sign = bits & 0x80000000UL;
    mant = (bits & 0x007FFFFFUL) | 0x00800000UL;
    shift = (LONG)exp - 134; /* value * 2^16 = mant * 2^(exp-134) */
    if (shift > 7) {
        return sign ? (LONG)0x80000000UL : 0x7FFFFFFFL;
    }
    if (shift >= 0) {
        fixed = mant << shift;
    } else {
        if (-shift >= 32) fixed = 0;
        else fixed = mant >> (-shift);
    }
    return sign ? -(LONG)fixed : (LONG)fixed;
}

static ULONG VagFixedQ16ToFloatBits(LONG v)
{
    ULONG sign = 0;
    ULONG mag;
    ULONG k, exp, mant;

    if (v == 0) return 0;
    if (v < 0) {
        sign = 0x80000000UL;
        mag = (ULONG)(-(v + 1)) + 1UL;
    } else {
        mag = (ULONG)v;
    }
    k = 0;
    while ((mag >> (k + 1)) != 0) ++k;
    exp = k + 127UL - 16UL;
    if (k <= 23UL) mant = (mag << (23UL - k)) & 0x007FFFFFUL;
    else mant = (mag >> (k - 23UL)) & 0x007FFFFFUL;
    return sign | (exp << 23) | mant;
}

static ULONG VagClipXFromFixed(LONG xFixed, ULONG width)
{
    LONG ratio;
    if (!width) return 0;
    ratio = xFixed / (LONG)width;
    if (ratio > 131072L) ratio = 131072L;
    if (ratio < -131072L) ratio = -131072L;
    return VagFixedQ16ToFloatBits((ratio << 1) - 65536L);
}

static ULONG VagClipYFromFixed(LONG yFixed, ULONG height)
{
    LONG ratio;
    if (!height) return 0;
    ratio = yFixed / (LONG)height;
    if (ratio > 131072L) ratio = 131072L;
    if (ratio < -131072L) ratio = -131072L;
    return VagFixedQ16ToFloatBits(65536L - (ratio << 1));
}

static VOID VagMetalConvertVertex(VAG_VTX4 *out, const VAG_VTX_LAYOUT *lay,
                                  const UCHAR *in, ULONG w, ULONG h)
{
    DWORD xb = *(const DWORD *)(in + 0);
    DWORD yb = *(const DWORD *)(in + 4);
    DWORD zb = *(const DWORD *)(in + 8);
    DWORD color = lay->hasColor ? *(const DWORD *)(in + lay->colorOff) : 0xFFFFFFFFUL;
    LONG xf = VagFloatBitsToFixedQ16(xb);
    LONG yf = VagFloatBitsToFixedQ16(yb);
    ULONG z = zb;
    /* With identity W/V/P the fixed-function XYZ position already
     * represents clip coordinates (w=1). POSITIONT is in pixels. */
    /* POSITIONT is already in D3D8/9 screen coordinates. Shift by
     * half a pixel to the host's D3D11 sample centers; leave clear /
     * StretchRect helper geometry untouched. Saturate before adding. */
    if (!lay->xyz) {
        xf = xf > 0x7FFF7FFFL ? 0x7FFFFFFFL : xf + 32768L;
        yf = yf > 0x7FFF7FFFL ? 0x7FFFFFFFL : yf + 32768L;
    }
    out->x = lay->xyz ? xb : VagClipXFromFixed(xf, w);
    out->y = lay->xyz ? yb : VagClipYFromFixed(yf, h);
    if (z & 0x80000000UL) z = 0UL;
    if (z > 0x3F800000UL) z = 0x3F800000UL;
    out->z = lay->xyz ? zb : z;
    if (lay->hasUv) {
        out->u = *(const DWORD *)(in + lay->uvOff);
        out->v = *(const DWORD *)(in + lay->uvOff + 4);
    } else {
        out->u = 0UL;
        out->v = 0UL;
    }
#ifdef VAG_METAL_SMOKING_GUN_TRI_COLOR
    {
        DWORD tc = VAG_METAL_SMOKING_GUN_TRI_COLOR;
        out->r = VagByteToFloatBits((tc >> 16) & 0xFFUL);
        out->g = VagByteToFloatBits((tc >> 8)  & 0xFFUL);
        out->b = VagByteToFloatBits( tc        & 0xFFUL);
        out->a = VagByteToFloatBits((tc >> 24) & 0xFFUL);
    }
#else
    out->r = VagByteToFloatBits((color >> 16) & 0xFFUL);
    out->g = VagByteToFloatBits((color >> 8)  & 0xFFUL);
    out->b = VagByteToFloatBits( color        & 0xFFUL);
    out->a = VagByteToFloatBits((color >> 24) & 0xFFUL);
#endif
}

static VOID VagFillSolidQuad(VAG_VTX4 *v, LONG x0, LONG y0, LONG x1, LONG y1,
                             ULONG r, ULONG g, ULONG b, ULONG a,
                             ULONG w, ULONG h)
{
    ULONG cx0, cx1, cy0, cy1;
    ULONG i;
    cx0 = VagClipXFromFixed(x0 * 65536L, w);
    cx1 = VagClipXFromFixed(x1 * 65536L, w);
    cy0 = VagClipYFromFixed(y0 * 65536L, h);
    cy1 = VagClipYFromFixed(y1 * 65536L, h);
    v[0].x = cx0; v[0].y = cy0;
    v[1].x = cx1; v[1].y = cy0;
    v[2].x = cx0; v[2].y = cy1;
    v[3].x = cx1; v[3].y = cy0;
    v[4].x = cx1; v[4].y = cy1;
    v[5].x = cx0; v[5].y = cy1;
    for (i = 0; i < 6UL; ++i) {
        v[i].z = 0x3F000000UL; /* 0.5f */
        v[i].u = 0UL;
        v[i].v = 0UL;
        v[i].r = r;
        v[i].g = g;
        v[i].b = b;
        v[i].a = a;
    }
}

static ULONG VagMapBlendFactor(ULONG f)
{
    if (f >= 1UL && f <= 11UL) return f;
    if (f == 14UL || f == 15UL) return f;
    if (f == 12UL) return 6UL; /* BOTHINVSRCALPHA -> INV_SRC_ALPHA */
    if (f == 13UL) return 5UL; /* BOTHSRCALPHA -> SRC_ALPHA */
    return 0UL;
}

static ULONG VagMapAlphaBlendFactor(ULONG f)
{
    ULONG c = VagMapBlendFactor(f);
    if (c == 3UL) return 5UL;  /* SRC_COLOR -> SRC_ALPHA */
    if (c == 4UL) return 6UL;  /* INV_SRC_COLOR -> INV_SRC_ALPHA */
    if (c == 9UL) return 7UL;  /* DEST_COLOR -> DEST_ALPHA */
    if (c == 10UL) return 8UL; /* INV_DEST_COLOR -> INV_DEST_ALPHA */
    return c;
}

static BOOL VagMetalGetBlendId(VAG_D3D_CTX *ctx, ULONG enable, ULONG src,
                               ULONG dst, ULONG op, ULONG srcA, ULONG dstA,
                               ULONG opA, ULONG mask, ULONGLONG *outId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG key0, key1, i, slot;
    ULONGLONG id = 0;
    key0 = (enable ? 1UL : 0UL) | ((src & 0xFUL) << 1) | ((dst & 0xFUL) << 5) |
           ((op & 0x7UL) << 9) | ((mask & 0xFUL) << 12);
    key1 = (srcA & 0xFUL) | ((dstA & 0xFUL) << 4) | ((opA & 0x7UL) << 8);
    for (i = 0; i < VAG_NPT_BLEND_CACHE; ++i) {
        if (r->blendId[i] && r->blendKey[i] == key0 && r->blendKey1[i] == key1) {
            *outId = r->blendId[i];
            return TRUE;
        }
    }
    if (!VagNptCmdCreateBlendState(r, enable, src, dst, op, srcA, dstA, opA, mask, &id))
        return FALSE;
    slot = r->blendNext & (VAG_NPT_BLEND_CACHE - 1UL);
    r->blendNext++;
    if (r->blendId[slot]) VagNptCmdRelease(r, r->blendId[slot]);
    r->blendId[slot] = id;
    r->blendKey[slot] = key0;
    r->blendKey1[slot] = key1;
    r->blendCount++;
    *outId = id;
    return TRUE;
}

/* D3D9's constant bias is an IEEE float in normalized depth units.
 * D3D11 UNORM rasterizer bias is integer units of 1/(2^n - 1).
 * Round to the nearest available signed unit and saturate only at INT
 * representation limits. Decode float bits to avoid touching kernel FP
 * state and avoid undefined NaN/overflow-to-integer conversions.
 *
 * DXMT can emulate logical D24 with a physical Depth32Float surface;
 * that backend uses primitive-exponent-dependent floating depth bias.
 * This is the correct logical D3D11 UNORM state, not a claim of exact
 * D24 raster quantization on that backend. No vertex-position offset. */
static BOOL VagDepthBiasUnits(DWORD bits, ULONG fmt, LONG *outBias)
{
    ULONG exp = (bits >> 23) & 255UL;
    ULONG neg = bits >> 31;
    ULONG mant, value, limit, lo, hi, right, roundBit;
    ULONGLONG product;
    *outBias = 0;
    if (exp == 255UL) return FALSE; /* nonfinite */
    if (!exp) return TRUE;         /* zero or subnormal rounds to zero */
    mant = (bits & 0x7fffffUL) | 0x800000UL;
    /* 24-bit significand times (2^n - 1); constant shifts compile
     * inline on the old x86 WDK without 64-bit shift runtime helpers. */
    if (fmt == VAG_DXGI_FORMAT_D16_UNORM) product = ((ULONGLONG)mant << 16) - mant;
    else if (fmt == VAG_DXGI_FORMAT_D24_UNORM_S8_UINT) product = ((ULONGLONG)mant << 24) - mant;
    else return FALSE; /* float depth needs primitive-dependent handling */
    limit = neg ? 0x80000000UL : 0x7fffffffUL;
    if (exp >= 150UL) value = limit; /* even the unshifted product exceeds INT */
    else {
        right = 150UL - exp;
        lo = (ULONG)product;
        hi = (ULONG)(product >> 32);
        if (right >= 64UL) value = 0;
        else if (right >= 32UL) {
            value = hi >> (right - 32UL);
            roundBit = right == 32UL ? lo >> 31 : (hi >> (right - 33UL)) & 1UL;
            if (value < limit) value += roundBit;
            if (value > limit) value = limit;
        } else if (hi >> right) value = limit;
        else {
            value = (hi << (32UL - right)) | (lo >> right);
            roundBit = (lo >> (right - 1UL)) & 1UL;
            if (value < limit) value += roundBit;
            if (value > limit) value = limit;
        }
    }
    *outBias = neg ? (LONG)(0UL - value) : (LONG)value;
    return TRUE;
}

static BOOL VagMetalGetRsId(VAG_D3D_CTX *ctx, ULONG fill, ULONG cull,
                            ULONG scissor, LONG bias, ULONG slope, ULONGLONG *outId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG key, i, slot;
    ULONGLONG id = 0;
    key = (fill & 3UL) | ((cull & 3UL) << 2) | ((scissor ? 1UL : 0UL) << 4);
    for (i = 0; i < 4UL; ++i) {
        if (r->rsStateId[i] && r->rsKey[i] == key &&
            r->rsBias[i] == bias && r->rsSlope[i] == slope) {
            *outId = r->rsStateId[i];
            return TRUE;
        }
    }
    if (!VagNptCmdCreateRasterizerState(r, fill, cull, scissor, bias, slope, &id)) return FALSE;
    slot = r->rsNext & 3UL;
    r->rsNext++;
    if (r->rsStateId[slot]) VagNptCmdRelease(r, r->rsStateId[slot]);
    r->rsStateId[slot] = id;
    r->rsKey[slot] = key;
    r->rsBias[slot] = bias;
    r->rsSlope[slot] = slope;
    r->rsCount++;
    *outId = id;
    return TRUE;
}

static BOOL VagMetalDrawStatesSupported(VAG_D3D_CTX *ctx)
{
    DWORD *rs = ctx->rs;
    if (rs[VAG_D3DRS_ALPHABLENDENABLE]) {
        if (!VagMapBlendFactor(rs[VAG_D3DRS_SRCBLEND])) return FALSE;
        if (!VagMapBlendFactor(rs[VAG_D3DRS_DESTBLEND])) return FALSE;
        if (rs[VAG_D3DRS_BLENDOP] < 1 || rs[VAG_D3DRS_BLENDOP] > 5) return FALSE;
    }
    return TRUE;
}

static ULONG VagClampCmp(ULONG v, ULONG def)
{
    return (v >= 1UL && v <= 8UL) ? v : def;
}

static ULONG VagClampStOp(ULONG v)
{
    return (v >= 1UL && v <= 8UL) ? v : 1UL;
}

static BOOL VagMetalApplyDepthStencil(VAG_D3D_CTX *ctx, BOOL hasDsv)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    DWORD *rs = ctx->rs;
    VAG_NPT_DS_DESC desc;
    ULONG key0, key1, i, slot, ref;
    ULONGLONG id = 0;
    ZeroBytes(&desc, sizeof(desc));
    if (hasDsv) {
        desc.depthEnable = rs[VAG_D3DRS_ZENABLE] ? 1UL : 0UL;
        desc.depthWriteMask = (desc.depthEnable && rs[VAG_D3DRS_ZWRITEENABLE]) ? 1UL : 0UL;
        desc.depthFunc = VagClampCmp(rs[VAG_D3DRS_ZFUNC], 4UL);
        desc.stencilEnable = rs[VAG_D3DRS_STENCILENABLE] ? 1UL : 0UL;
        desc.stencilReadMask = rs[VAG_D3DRS_STENCILMASK] & 0xFFUL;
        desc.stencilWriteMask = rs[VAG_D3DRS_STENCILWRITEMASK] & 0xFFUL;
        desc.frontFail = VagClampStOp(rs[VAG_D3DRS_STENCILFAIL]);
        desc.frontDepthFail = VagClampStOp(rs[VAG_D3DRS_STENCILZFAIL]);
        desc.frontPass = VagClampStOp(rs[VAG_D3DRS_STENCILPASS]);
        desc.frontFunc = VagClampCmp(rs[VAG_D3DRS_STENCILFUNC], 8UL);
        if (rs[VAG_D3DRS_TWOSIDEDSTENCILMODE]) {
            desc.backFail = VagClampStOp(rs[VAG_D3DRS_CCW_STENCILFAIL]);
            desc.backDepthFail = VagClampStOp(rs[VAG_D3DRS_CCW_STENCILZFAIL]);
            desc.backPass = VagClampStOp(rs[VAG_D3DRS_CCW_STENCILPASS]);
            desc.backFunc = VagClampCmp(rs[VAG_D3DRS_CCW_STENCILFUNC], 8UL);
        } else {
            desc.backFail = desc.frontFail;
            desc.backDepthFail = desc.frontDepthFail;
            desc.backPass = desc.frontPass;
            desc.backFunc = desc.frontFunc;
        }
        ref = rs[VAG_D3DRS_STENCILREF] & 0xFFUL;
    } else {
        desc.depthEnable = 0UL;
        desc.depthWriteMask = 0UL;
        desc.depthFunc = 8UL;
        desc.stencilEnable = 0UL;
        desc.stencilReadMask = 0xFFUL;
        desc.stencilWriteMask = 0xFFUL;
        desc.frontFail = 1UL; desc.frontDepthFail = 1UL; desc.frontPass = 1UL; desc.frontFunc = 8UL;
        desc.backFail = 1UL;  desc.backDepthFail = 1UL;  desc.backPass = 1UL;  desc.backFunc = 8UL;
        ref = 0UL;
    }
    key0 = (desc.depthEnable & 1UL) | ((desc.depthWriteMask & 1UL) << 1) |
           ((desc.depthFunc & 0xFUL) << 2) | ((desc.stencilEnable & 1UL) << 6) |
           ((desc.stencilReadMask & 0xFFUL) << 8) | ((desc.stencilWriteMask & 0xFFUL) << 16);
    key1 = (desc.frontFail & 0xFUL) | ((desc.frontDepthFail & 0xFUL) << 4) |
           ((desc.frontPass & 0xFUL) << 8) | ((desc.frontFunc & 0xFUL) << 12) |
           ((desc.backFail & 0xFUL) << 16) | ((desc.backDepthFail & 0xFUL) << 20) |
           ((desc.backPass & 0xFUL) << 24) | ((desc.backFunc & 0xFUL) << 28);
    for (i = 0; i < VAG_NPT_DS_STATE_CACHE; ++i) {
        if (r->dsStateId[i] && r->dsStateKey0[i] == key0 && r->dsStateKey1[i] == key1) {
            id = r->dsStateId[i];
            break;
        }
    }
    if (!id) {
        if (!VagNptCmdCreateDsState(r, &desc, &id)) return FALSE;
        slot = r->dsStateNext & (VAG_NPT_DS_STATE_CACHE - 1UL);
        r->dsStateNext++;
        if (r->dsStateId[slot]) VagNptCmdRelease(r, r->dsStateId[slot]);
        r->dsStateId[slot] = id;
        r->dsStateKey0[slot] = key0;
        r->dsStateKey1[slot] = key1;
    }
    return VagNptCmdOmSetDs(r, id, ref);
}

static BOOL VagMetalApplyDrawStates(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt, ULONG dsFmt)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    DWORD *rs = ctx->rs;
    BOOL hasDsv = dsFmt != 0UL;
    LONG bias = 0;
    ULONG slope = 0;
    ULONG fill, cull, scissorOn, mask, src, dst, op, srcA, dstA, opA, enable;
    ULONGLONG blendId = 0, rsId = 0;
    RECT sr;

    if (r->appliedRsValid && r->appliedRsGen == ctx->rsGen &&
        r->appliedDsvFmt == dsFmt &&
        (!r->appliedScissorOn ||
         (r->appliedRtW == rt->width && r->appliedRtH == rt->height))) {
        return TRUE;
    }

    fill = (rs[VAG_D3DRS_FILLMODE] == 2UL) ? 2UL : 3UL; /* WIREFRAME / SOLID */
    /* D3D11 cull enum matches D3D9 with FrontCounterClockwise=FALSE. */
    cull = rs[VAG_D3DRS_CULLMODE];
    if (cull < 1UL || cull > 3UL) cull = 1UL;
    scissorOn = rs[VAG_D3DRS_SCISSORTESTENABLE] ? 1UL : 0UL;
    mask = rs[VAG_D3DRS_COLORWRITEENABLE] & 0xFUL;
    enable = rs[VAG_D3DRS_ALPHABLENDENABLE] ? 1UL : 0UL;
    if (enable) {
        src = VagMapBlendFactor(rs[VAG_D3DRS_SRCBLEND]);
        dst = VagMapBlendFactor(rs[VAG_D3DRS_DESTBLEND]);
        op = rs[VAG_D3DRS_BLENDOP];
        if (!src || !dst || op < 1UL || op > 5UL) return FALSE;
        if (rs[VAG_D3DRS_SEPARATEALPHABLEND]) {
            srcA = VagMapAlphaBlendFactor(rs[VAG_D3DRS_SRCBLENDALPHA]);
            dstA = VagMapAlphaBlendFactor(rs[VAG_D3DRS_DESTBLENDALPHA]);
            opA = rs[VAG_D3DRS_BLENDOPALPHA];
            if (!srcA) srcA = 2UL;
            if (!dstA) dstA = 1UL;
            if (opA < 1UL || opA > 5UL) opA = 1UL;
        } else {
            srcA = VagMapAlphaBlendFactor(rs[VAG_D3DRS_SRCBLEND]);
            dstA = VagMapAlphaBlendFactor(rs[VAG_D3DRS_DESTBLEND]);
            opA = op;
        }
    } else {
        src = 5UL; dst = 6UL; op = 1UL;
        srcA = 5UL; dstA = 6UL; opA = 1UL;
    }

    /* Bias belongs to rasterization with a real z-buffer. Clear paths,
     * disabled depth, and unsupported W-buffer modes retain zero bias. */
    if (hasDsv && rs[VAG_D3DRS_ZENABLE] == 1UL) {
        DWORD rawBias = rs[VAG_D3DRS_DEPTHBIAS];
        DWORD rawSlope = rs[VAG_D3DRS_SLOPESCALEDEPTHBIAS];
        if ((rawBias & 0x7fffffffUL) && !VagDepthBiasUnits(rawBias, dsFmt, &bias))
            return FALSE;
        if ((rawSlope & 0x7f800000UL) == 0x7f800000UL) return FALSE;
        slope = (rawSlope & 0x7fffffffUL) ? rawSlope : 0UL;
    }
    if (!VagMetalGetBlendId(ctx, enable, src, dst, op, srcA, dstA, opA, mask, &blendId)) return FALSE;
    if (!VagMetalGetRsId(ctx, fill, cull, scissorOn, bias, slope, &rsId)) return FALSE;
    if (!VagNptCmdOmSetBlend(r, blendId, rs[VAG_D3DRS_BLENDFACTOR], 0xFFFFFFFFUL)) return FALSE;
    if (!VagMetalApplyDepthStencil(ctx, hasDsv)) return FALSE;
    if (!VagNptCmdRsSetState(r, rsId)) return FALSE;
    if (scissorOn) {
        if (ctx->scissorValid) sr = ctx->scissor;
        else {
            sr.left = 0;
            sr.top = 0;
            sr.right = (LONG)rt->width;
            sr.bottom = (LONG)rt->height;
        }
        if (sr.left < 0) sr.left = 0;
        if (sr.top < 0) sr.top = 0;
        if (sr.right > (LONG)rt->width) sr.right = (LONG)rt->width;
        if (sr.bottom > (LONG)rt->height) sr.bottom = (LONG)rt->height;
        if (!VagNptCmdRsSetScissor(r, sr.left, sr.top, sr.right, sr.bottom)) return FALSE;
    }
    r->appliedRsValid = TRUE;
    r->appliedRsGen = ctx->rsGen;
    r->appliedDsvFmt = dsFmt;
    r->appliedScissorOn = scissorOn;
    r->appliedRtW = rt->width;
    r->appliedRtH = rt->height;
    return TRUE;
}

static BOOL VagMetalApplyClearStates(VAG_D3D_CTX *ctx)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONGLONG blendId = 0, rsId = 0;
    r->appliedRsValid = FALSE;
    if (!VagMetalGetBlendId(ctx, 0UL, 5UL, 6UL, 1UL, 5UL, 6UL, 1UL, 0xFUL, &blendId)) return FALSE;
    if (!VagMetalGetRsId(ctx, 3UL, 1UL, 0UL, 0L, 0UL, &rsId)) return FALSE;
    if (!VagNptCmdOmSetBlend(r, blendId, 0xFFFFFFFFUL, 0xFFFFFFFFUL)) return FALSE;
    if (!VagMetalApplyDepthStencil(ctx, FALSE)) return FALSE;
    if (!VagNptCmdRsSetState(r, rsId)) return FALSE;
    return TRUE;
}

static BOOL VagMetalEnsurePipeline(VAG_D3D_CTX *ctx);

static VOID VagMetalClearDepthStencil(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                                      DWORD flags, DWORD depthBits, DWORD stencil)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG dsFmt = 0, d3d11Flags = 0;
    ULONGLONG dsvId;
    ULONG initW, initH, initBpp;
    if (!(flags & 6UL) || !ctx->dsHandle) return;
    initW = (rt && rt->width) ? rt->width : 64UL;
    initH = (rt && rt->height) ? rt->height : 64UL;
    initBpp = (rt && (rt->bpp == 16UL || rt->bpp == 32UL || rt->bpp == 64UL || rt->bpp == 128UL)) ? (rt->bpp / 8UL) : 4UL;
    if (!VagMetalEnsureDevice(ctx, initW, initH, initBpp)) return;
    dsvId = VagMetalEnsureDepthStencil(ctx, NULL, &dsFmt);
    if (!dsvId) return;
    if (flags & 2UL) d3d11Flags |= 1UL; /* D3D11_CLEAR_DEPTH */
    if ((flags & 4UL) && dsFmt != VAG_DXGI_FORMAT_D16_UNORM) d3d11Flags |= 2UL; /* D3D11_CLEAR_STENCIL */
    if (d3d11Flags) {
        ++g_hudDiag[4];
        (VOID)VagNptCmdClearDsv(r, dsvId, d3d11Flags, depthBits, stencil);
    }
}

static BOOL VagIsR32fCubeFace(const VAG_SURF_ENTRY *rt)
{
    return rt && rt->dxgiFmt == VAG_DXGI_FORMAT_R32_FLOAT &&
           (rt->caps2 & DDSCAPS2_CUBEMAP) != 0;
}

static VOID VagMetalMarkRtWritten(VAG_NPT_RING *r, VAG_SURF_ENTRY *rt)
{
    r->rtDirty = TRUE;
    /* A sampling texture may hold an earlier GPU copy of this face. */
    if (VagIsR32fCubeFace(rt)) ++rt->version;
}

static BOOL VagMetalClear(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                          DWORD color, const RECT *rects, ULONG count)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG rgba[4];
    DWORD useColor = color;
    BOOL full = FALSE;
    ULONG ri;

    if (!rt || (rt->bpp != 32 && rt->bpp != 16 && rt->bpp != 64 && rt->bpp != 128) || !VagRtCpuPtr(rt) ||
        !rt->width || !rt->height ||
        rt->pitch < (LONG)(rt->width * (rt->bpp / 8UL))) {
        return FALSE;
    }
    if (count == 0 || !rects) {
        full = TRUE;
    } else if (count == 1 && rects[0].left <= 0 && rects[0].top <= 0 &&
               rects[0].right >= (LONG)rt->width &&
               rects[0].bottom >= (LONG)rt->height) {
        full = TRUE;
    }

    if (!VagMetalEnsureDevice(ctx, rt->width, rt->height, rt->bpp / 8UL)) {
        ++r->metalFallback;
        return FALSE;
    }
    if (!VagMetalEnsureTarget(ctx, rt)) {
        ++g_stats.targetFail;
        ++r->metalFallback;
        return FALSE;
    }

#ifdef VAG_METAL_SMOKING_GUN_COLOR
    useColor = VAG_METAL_SMOKING_GUN_COLOR;
#endif
    rgba[0] = VagByteToFloatBits((useColor >> 16) & 0xFFUL); /* R */
    rgba[1] = VagByteToFloatBits((useColor >> 8)  & 0xFFUL); /* G */
    rgba[2] = VagByteToFloatBits( useColor        & 0xFFUL); /* B */
    rgba[3] = VagByteToFloatBits((useColor >> 24) & 0xFFUL); /* A */

    if (full) {
        if (!VagMetalBindRt(r, 0) ||
            !VagNptCmdClearRtv(r, r->rtvId, rgba)) {
            VagNptRingClose(r);
            ++r->metalFallback;
            return FALSE;
        }
        r->rtValid = TRUE;
        VagMetalMarkRtWritten(r, rt);
        ++r->metalClearOk;
        return TRUE;
    }

    /* Partial clear: keep target content, then draw solid quads over rects. */
    if (!r->rtValid) {
        if (!VagMetalUploadTarget(ctx, rt)) {
            VagNptRingClose(r);
            ++r->metalFallback;
            return FALSE;
        }
    }
    if (!VagMetalEnsurePipeline(ctx)) {
        ++r->metalFallback;
        return FALSE;
    }
    if (!VagMetalApplyClearStates(ctx) ||
        !VagMetalBindRt(r, 0) ||
        !VagNptCmdRsSetViewport(r, 0UL, 0UL, rt->width, rt->height) ||
        !VagNptCmdIaSetIl(r, r->ilId) ||
        !VagNptCmdIaSetVb(r, 0UL, r->vbId, (ULONG)sizeof(VAG_VTX4), 0UL) ||
        !VagNptCmdIaSetTopology(r, VAG_D3D11_PRIMITIVE_TRIANGLELIST) ||
        !VagNptCmdVsSetShader(r, r->vsId) ||
        !VagNptCmdPsSetShader(r, r->psId)) {
        VagNptRingClose(r);
        ++r->metalFallback;
        return FALSE;
    }
    for (ri = 0; ri < count; ++ri) {
        RECT rc = rects[ri];
        VAG_VTX4 verts[6];
        if (rc.left < 0) rc.left = 0;
        if (rc.top < 0) rc.top = 0;
        if (rc.right > (LONG)rt->width) rc.right = (LONG)rt->width;
        if (rc.bottom > (LONG)rt->height) rc.bottom = (LONG)rt->height;
        if (rc.right <= rc.left || rc.bottom <= rc.top) continue;
        VagFillSolidQuad(verts, rc.left, rc.top, rc.right, rc.bottom,
                         rgba[0], rgba[1], rgba[2], rgba[3],
                         rt->width, rt->height);
        if (!VagNptCmdUpdateBuffer(r, r->vbId, 0UL, (const VOID *)verts,
                                   (ULONG)sizeof(verts)) ||
            !VagNptCmdDraw(r, 6UL, 0UL)) {
            VagNptRingClose(r);
            ++r->metalFallback;
            return FALSE;
        }
    }
    VagMetalMarkRtWritten(r, rt);
    ++r->metalClearOk;
    return TRUE;
}

static BOOL VagMetalEnsurePipeline(VAG_D3D_CTX *ctx)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    if (!r->devReady) return FALSE;
    if (r->pipelineReady) return TRUE;
    if (!VagNptCmdCreatePipeline(r)) {
        VagNptRingClose(r);
        return FALSE;
    }
    return TRUE;
}

#define VAG_METAL_TRIS_PER_BATCH 512UL /* 512*3*36 = 55,296 <= 65,536 */

static ULONG VagMetalSelectTexMode(VAG_D3D_CTX *ctx, BOOL hasTex)
{
    DWORD *t = ctx->tss[0];
    ULONG colorOp, arg1, arg2;
    if (!hasTex) return 0UL;
    colorOp = t[VAG_TSS_COLOROP];
    arg1 = t[VAG_TSS_COLORARG1];
    arg2 = t[VAG_TSS_COLORARG2];
    if (colorOp == VAG_D3DTOP_SELECTARG1 && arg1 == VAG_D3DTA_TEXTURE) return 2UL;
    if (colorOp == VAG_D3DTOP_SELECTARG2 && arg2 == VAG_D3DTA_TEXTURE) return 2UL;
    if (colorOp == VAG_D3DTOP_SELECTARG1 && arg1 != VAG_D3DTA_TEXTURE) return 0UL;
    if (colorOp == VAG_D3DTOP_SELECTARG2 && arg2 != VAG_D3DTA_TEXTURE) return 0UL;
    return 1UL;
}

static ULONG VagMetalAlphaFuncIndex(VAG_D3D_CTX *ctx)
{
    DWORD *rs = ctx->rs;
    ULONG f;
    if (!rs[VAG_D3DRS_ALPHATESTENABLE]) return 0UL;
    f = rs[VAG_D3DRS_ALPHAFUNC];
    if (f >= 1UL && f <= 7UL) return f;
    return 0UL;
}

static BOOL VagMetalGetSamplerIdFromTss(VAG_D3D_CTX *ctx, DWORD *t, ULONGLONG *outId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG minF, magF, mipF, aniso, filter, addrU, addrV, border, hash, key, i, slot;
    ULONGLONG id = 0;
    minF = t[VAG_TSS_MINFILTER];
    magF = t[VAG_TSS_MAGFILTER];
    mipF = t[VAG_TSS_MIPFILTER];
    aniso = t[VAG_TSS_MAXANISOTROPY];
    if (aniso < 1UL) aniso = 1UL;
    if (aniso > 16UL) aniso = 16UL;
    if (minF == 3UL || magF == 3UL || mipF == 3UL) {
        filter = 0x55UL; /* ANISOTROPIC */
    } else {
        filter = (minF == 2UL ? 0x10UL : 0UL) |
                 (magF == 2UL ? 0x04UL : 0UL) |
                 (mipF == 2UL ? 0x01UL : 0UL);
    }
    addrU = t[VAG_TSS_ADDRESSU];
    if (addrU < 1UL || addrU > 5UL) addrU = 3UL;
    addrV = t[VAG_TSS_ADDRESSV];
    if (addrV < 1UL || addrV > 5UL) addrV = 3UL;
    border = t[VAG_TSS_BORDERCOLOR];
    hash = (border ^ (border >> 8) ^ (border >> 16) ^ (border >> 24)) & 0x1FFFUL;
    key = filter | (mipF == 0UL ? 0x80UL : 0UL) | (addrU << 8) | (addrV << 11) | (aniso << 14) | (hash << 19);
    for (i = 0; i < 16UL; ++i) {
        if (r->sampId[i] && r->sampKey[i] == key) {
            *outId = r->sampId[i];
            return TRUE;
        }
    }
    if (!VagNptCmdCreateSampler(r, filter, addrU, addrV, aniso, border, mipF == 0UL, &id)) {
        return FALSE;
    }
    slot = r->sampNext & 15UL;
    r->sampNext++;
    if (r->sampId[slot]) VagNptCmdRelease(r, r->sampId[slot]);
    r->sampId[slot] = id;
    r->sampKey[slot] = key;
    *outId = id;
    return TRUE;
}

static BOOL VagMetalGetSamplerId(VAG_D3D_CTX *ctx, ULONG stage, ULONGLONG *outId)
{
    return VagMetalGetSamplerIdFromTss(ctx, ctx->tss[stage], outId);
}

static BOOL VagMetalGetVsSamplerId(VAG_D3D_CTX *ctx, ULONG stage, ULONGLONG *outId)
{
    return VagMetalGetSamplerIdFromTss(ctx, ctx->vsTss[stage], outId);
}

static BOOL VagMetalEnsureTexture(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *tex,
                                  ULONGLONG *outSrvId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG bppBytes, dxgiFmt, i, slot, depth, mips;
    BOOL cube, isVol;
    VAG_NPT_TEX_ENTRY *e = NULL;
    if (!r->devReady || !tex || !tex->width || !tex->height ||
        tex->width > 8192UL || tex->height > 8192UL ||
        tex->fpVidMem < 0x10000UL) {
        return FALSE;
    }
    isVol = (tex->caps2 & DDSCAPS2_VOLUME) != 0;
    depth = isVol ? (tex->depth ? tex->depth : 1UL) : 1UL;
    if (isVol && depth > 512UL) return FALSE;
    cube = !isVol && (tex->caps2 & DDSCAPS2_CUBEMAP) != 0;
    if (cube && (tex->width != tex->height || !(tex->caps2 & DDSCAPS2_CUBEMAP_POSITIVEX)))
        return FALSE;
    /* Zero-copy 2D RTT: if this texture is live in the RT pool with an SRV,
     * bind its GPU SRV directly without any CPU readback or re-upload! */
    if (cube && (g_optFlags & VAG_OPT_CUBE_RT) &&
        tex->dxgiFmt == VAG_DXGI_FORMAT_R32_FLOAT) {
        VAG_CUBE_RT *cr = VagMetalFindCubeRt(ctx, tex->handle, tex->gen,
                                             tex->width, tex->dxgiFmt);
        if (cr && cr->srvId) {
            if (r->rtIsCubeView && r->rtTexId == cr->texId) {
                (VOID)VagNptCmdOmSetRt(r, 0, 0);
            }
            ++g_hudDiag[5];
            *outSrvId = cr->srvId;
            return TRUE;
        }
    }
    if (!isVol && !cube && tex->everUsedAsRt) {
        ULONG pi;
        if (r->rtTexId && r->rtSrvId && r->rtValid &&
            r->rtHandle == tex->handle && r->rtGen == tex->gen &&
            ctx->rtHandle != tex->handle) {
            ++g_hudDiag[5];
            *outSrvId = r->rtSrvId;
            return TRUE;
        }
        for (pi = 0; pi < VAG_NPT_RT_POOL; ++pi) {
            VAG_NPT_RT_SLOT *ps = &r->rtPool[pi];
            if (ps->rtTexId && ps->rtSrvId && ps->rtValid &&
                ps->rtHandle == tex->handle && ps->rtGen == tex->gen) {
                ps->rtLastUse = ++r->rtUseSeq;
                ++g_hudDiag[5];
                *outSrvId = ps->rtSrvId;
                return TRUE;
            }
        }
    }
    if (tex->bc) {
        bppBytes = tex->bc == 71 ? 8UL : 16UL;
        dxgiFmt = tex->bc;
    } else if (tex->encoding == VAG_UPLOAD_LUMINANCE) {
        bppBytes = tex->bpp / 8UL;
        dxgiFmt = VAG_DXGI_FORMAT_B8G8R8A8_UNORM;
    } else if (tex->encoding == VAG_UPLOAD_L16) {
        bppBytes = 2UL;
        dxgiFmt = 11UL; /* DXGI_FORMAT_R16G16B16A16_UNORM */
    } else if (tex->dxgiFmt &&
               (tex->bpp == 8UL || tex->bpp == 16UL || tex->bpp == 32UL ||
                tex->bpp == 64UL || tex->bpp == 128UL)) {
        bppBytes = tex->bpp / 8UL;
        dxgiFmt = tex->dxgiFmt;
    } else if (tex->bpp == 32UL) {
        bppBytes = 4UL;
        dxgiFmt = VAG_DXGI_FORMAT_B8G8R8A8_UNORM;
    } else if (tex->bpp == 16UL) {
        bppBytes = 2UL;
        dxgiFmt = VAG_DXGI_FORMAT_B5G6R5_UNORM;
    } else {
        return FALSE;
    }
    if (tex->pitch < (LONG)((tex->bc ? (tex->width + 3UL) / 4UL : tex->width) * bppBytes)) return FALSE;
    mips = (!cube && !isVol && tex->mipData) ? tex->mipCount : 1UL;
    if (tex->texCacheIdx >= 0 && (ULONG)tex->texCacheIdx < VAG_NPT_TEX_CACHE) {
        VAG_NPT_TEX_ENTRY *cand = &r->texCache[tex->texCacheIdx];
        if (cand->texId && cand->gen == tex->gen && cand->dxgiFmt == dxgiFmt &&
            cand->d == depth && cand->mipCount == mips) {
            e = cand;
        }
    }
    if (!e) {
        for (i = 0; i < VAG_NPT_TEX_CACHE; ++i) {
            if (r->texCache[i].texId && r->texCache[i].gen == tex->gen &&
                r->texCache[i].dxgiFmt == dxgiFmt && r->texCache[i].d == depth && r->texCache[i].mipCount == mips) {
                e = &r->texCache[i];
                tex->texCacheIdx = (SHORT)i;
                break;
            }
        }
    }
    if (!e) {
        slot = r->texNext & (VAG_NPT_TEX_CACHE - 1UL);
        r->texNext++;
        e = &r->texCache[slot];
        if (e->srvId) { VagNptCmdRelease(r, e->srvId); e->srvId = 0; }
        if (e->texId) { VagNptCmdRelease(r, e->texId); e->texId = 0; }
        ZeroBytes(e, sizeof(*e));
        if (isVol) {
            if (!VagNptCmdCreateTex3d(r, tex->width, tex->height, depth, 1UL, dxgiFmt,
                                      VAG_D3D11_USAGE_DEFAULT,
                                      VAG_D3D11_BIND_SHADER_RESOURCE, 0UL, 0UL, &e->texId)) {
                return FALSE;
            }
        } else if (!VagNptCmdCreateTex2dMips(r, tex->width, tex->height, mips, dxgiFmt,
                                         VAG_D3D11_USAGE_DEFAULT,
                                         VAG_D3D11_BIND_SHADER_RESOURCE, 0UL, cube, &e->texId)) {
            return FALSE;
        }
        if (!VagNptCmdCreateSrv(r, e->texId, &e->srvId)) {
            VagNptCmdRelease(r, e->texId);
            e->texId = 0;
            return FALSE;
        }
        e->gen = tex->gen;
        e->handle = tex->handle;
        e->w = tex->width;
        e->h = tex->height;
        e->d = depth;
        e->mipCount = mips;
        e->bppBytes = bppBytes;
        e->dxgiFmt = dxgiFmt;
        tex->texCacheIdx = (SHORT)slot;
    }
    if (isVol) {
        ULONG z, rowUnits = tex->bc ? ((tex->height + 3UL) / 4UL) : tex->height;
        ULONG slicePitch = (ULONG)tex->pitch * rowUnits;
        if (e->faceGen[0] != tex->gen || e->versions[0] != tex->version) {
            for (z = 0; z < depth; ++z) {
                if (!VagNptCmdUpdateTex3dSlice(r, e->texId, 0UL, tex->width, tex->height,
                                                z, bppBytes,
                                                (const UCHAR *)tex->fpVidMem + z * slicePitch,
                                                tex->pitch, tex->encoding))
                    return FALSE;
            }
            e->versions[0] = tex->version;
            e->faceGen[0] = tex->gen;
        }
        *outSrvId = e->srvId;
        return TRUE;
    }
    for (i = 0; i < (cube ? 6UL : 1UL); ++i) {
        VAG_SURF_ENTRY *face = VagCubeFace(tex, i);
        if (!face || face->fpVidMem < 0x10000UL || face->width != tex->width ||
            face->height != tex->height || face->bc != tex->bc || face->bpp != tex->bpp ||
            face->encoding != tex->encoding) return FALSE;
        {
            ULONG pi = VAG_NPT_RT_POOL;
            ULONG format = 0;
            ULONGLONG source = 0;
            if (r->rtValid && r->rtDirty && r->rtHandle == face->handle &&
                r->rtGen == face->gen && r->rtFpVidMem == (ULONG_PTR)face->fpVidMem) {
                source = r->rtTexId;
                format = r->rtDxgiFmt;
            } else {
                for (pi = 0; pi < VAG_NPT_RT_POOL; ++pi) {
                    const VAG_NPT_RT_SLOT *ps = &r->rtPool[pi];
                    if (ps->rtValid && ps->rtDirty && ps->rtHandle == face->handle &&
                        ps->rtGen == face->gen && ps->rtFpVidMem == (ULONG_PTR)face->fpVidMem) {
                        source = ps->rtTexId;
                        format = ps->rtDxgiFmt;
                        break;
                    }
                }
            }
            if (source) {
                if (cube && dxgiFmt == VAG_DXGI_FORMAT_R32_FLOAT &&
                    format == dxgiFmt && VagIsR32fCubeFace(face)) {
                    if (e->faceGen[i] == face->gen && e->versions[i] == face->version)
                        continue;
                    if (VagNptCmdCopyCubeFace(r, e->texId, i, source)) {
                        /* Keep the source dirty until a CPU consumer needs it. */
                        e->faceGen[i] = face->gen;
                        e->versions[i] = face->version;
                        ++g_transfers[VAG_COPY_CUBE_GPU].count;
                        g_transfers[VAG_COPY_CUBE_GPU].bytes +=
                            (ULONGLONG)face->width * face->height * 4UL;
                        continue;
                    }
                }
                if (pi < VAG_NPT_RT_POOL) VagSwapRtPool(r, pi);
                if (!VagMetalSyncToPtr(ctx, (PUCHAR)face->fpVidMem, face->pitch,
                                       cube ? VAG_READ_CUBE : VAG_READ_TEX2D)) {
                    if (pi < VAG_NPT_RT_POOL) VagSwapRtPool(r, pi);
                    return FALSE;
                }
                ++face->version;
                ++g_hudDiag[6];
                if (pi < VAG_NPT_RT_POOL) VagSwapRtPool(r, pi);
            }
        }
        /* Nonzero generation also forces the first upload for version zero. */
        if (e->faceGen[i] == face->gen && e->versions[i] == face->version) continue;
        if (!VagNptCmdUpdateTex2d(r, e->texId, tex->width, tex->height, bppBytes,
                                  (const UCHAR *)face->fpVidMem, face->pitch, i, face->encoding))
            return FALSE;
        e->versions[i] = face->version;
        e->faceGen[i] = face->gen;
    }
    if (mips > 1UL && e->mipVersion != tex->mipVersion) {
        ULONG w = tex->width, h = tex->height, off = 0;
        for (i = 1UL; i < mips; ++i) {
            ULONG pitch, rows;
            w = w > 1UL ? w >> 1 : 1UL;
            h = h > 1UL ? h >> 1 : 1UL;
            pitch = (tex->bc ? ((w+3UL)/4UL) : w) * bppBytes;
            rows = tex->bc ? ((h+3UL)/4UL) : h;
            if (!VagNptCmdUpdateTex2d(r,e->texId,w,h,bppBytes,tex->mipData+off,(LONG)pitch,i,tex->encoding)) return FALSE;
            off += pitch*rows;
        }
        e->mipVersion = tex->mipVersion;
    }
    *outSrvId = e->srvId;
    return TRUE;
}

static ULONG VagFastSampleHash(const VOID *ptr, ULONG bytes)
{
    const ULONG *p = (const ULONG *)ptr;
    ULONG n = bytes >> 2;
    ULONG h = 2166136261UL ^ bytes;
    ULONG i, step;
    if (!p || !n) return h;
    step = (n > 16UL) ? (n / 16UL) : 1UL;
    for (i = 0; i < n; i += step) {
        h = (h ^ p[i]) * 16777619UL;
    }
    h = (h ^ p[n - 1UL]) * 16777619UL;
    return h;
}

static BOOL VagMetalEnsureBufferRange(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *buf,
                                      ULONG bindFlags, ULONG sliceOff,
                                      ULONG sliceBytes, ULONGLONG *outBufId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG i, slot, allocBytes;
    VAG_NPT_BUF_ENTRY *e = NULL;
    if (!r->devReady || !buf || !buf->bufBytes ||
        buf->bufBytes > (8UL * 1024UL * 1024UL) ||
        buf->fpVidMem < 0x10000UL || !outBufId) {
        return FALSE;
    }
    if (buf->bufCacheIdx >= 0 && (ULONG)buf->bufCacheIdx < VAG_NPT_BUF_CACHE) {
        VAG_NPT_BUF_ENTRY *cand = &r->bufCache[buf->bufCacheIdx];
        if (cand->bufId && cand->gen == buf->gen &&
            cand->bindFlags == bindFlags && cand->size >= buf->bufBytes) {
            e = cand;
        }
    }
    if (!e) {
        for (i = 0; i < VAG_NPT_BUF_CACHE; ++i) {
            if (r->bufCache[i].bufId &&
                r->bufCache[i].gen == buf->gen &&
                r->bufCache[i].bindFlags == bindFlags &&
                r->bufCache[i].size >= buf->bufBytes) {
                e = &r->bufCache[i];
                buf->bufCacheIdx = (SHORT)i;
                break;
            }
        }
    }
    if (!e) {
        allocBytes = (buf->bufBytes + 15UL) & ~15UL;
        if (allocBytes < buf->bufBytes) return FALSE;
        slot = r->bufNext & (VAG_NPT_BUF_CACHE - 1UL);
        r->bufNext++;
        e = &r->bufCache[slot];
        if (e->bufId) {
            VagNptCmdRelease(r, e->bufId);
            e->bufId = 0;
            ++g_perf2.bufCacheEvict;
        }
        ZeroBytes(e, sizeof(*e));
        if (!VagNptCmdCreateBufferPublic(r, allocBytes, VAG_D3D11_USAGE_DEFAULT,
                                         bindFlags, 0UL, &e->bufId)) {
            return FALSE;
        }
        e->gen = buf->gen;
        e->version = 0xFFFFFFFFUL;
        e->size = allocBytes;
        e->bindFlags = bindFlags;
        buf->bufCacheIdx = (SHORT)slot;
    }
    {
        BOOL isDynamic = (buf->caps2 & 0x00000004UL) != 0; /* DDSCAPS2_HINTDYNAMIC */
        BOOL needFull = (e->version != buf->version);
        ULONG curHash = 0;
        if (isDynamic && !needFull) {
            if (buf->bufBytes <= 65536UL) {
                /* Small dynamic VB/IB (e.g. 3DMark06 HUD digits) can be rewritten
                 * in-place without invoking UnlockD3DBuffer (bufCb=0 on XP). */
                needFull = TRUE;
            } else if (sliceBytes && sliceBytes <= 65536UL &&
                       sliceOff < buf->bufBytes &&
                       sliceBytes <= buf->bufBytes - sliceOff) {
                /* Large dynamic ring VB (e.g. 768 KB in GT1): upload only the
                 * active draw slice so small HUD/particle writes never go stale. */
                ++g_perf2.bufCacheReupload;
                if (!VagNptCmdUpdateBuffer(r, e->bufId, sliceOff,
                                           (const UCHAR *)buf->fpVidMem + sliceOff,
                                           sliceBytes)) {
                    VagNptRingClose(r);
                    return FALSE;
                }
                g_perf2.cacheUploadBytes += (ULONGLONG)sliceBytes;
            } else {
                curHash = VagFastSampleHash((const VOID *)buf->fpVidMem, buf->bufBytes);
                if (curHash != e->sampleHash) needFull = TRUE;
            }
        }
        if (needFull) {
            if (e->version != 0xFFFFFFFFUL) ++g_perf2.bufCacheReupload;
            if (!VagNptCmdUpdateBuffer(r, e->bufId, 0UL,
                                       (const VOID *)buf->fpVidMem, buf->bufBytes)) {
                VagNptRingClose(r);
                return FALSE;
            }
            g_perf2.cacheUploadBytes += (ULONGLONG)buf->bufBytes;
            e->version = buf->version;
            if (isDynamic && buf->bufBytes > 65536UL) {
                e->sampleHash = curHash ? curHash
                    : VagFastSampleHash((const VOID *)buf->fpVidMem, buf->bufBytes);
            }
        }
    }
    *outBufId = e->bufId;
    return TRUE;
}

static BOOL VagMetalEnsureBuffer(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *buf,
                                 ULONG bindFlags, ULONGLONG *outBufId)
{
    return VagMetalEnsureBufferRange(ctx, buf, bindFlags, 0UL, 0UL, outBufId);
}

static BOOL VagMetalNeedsTssPs(VAG_D3D_CTX *ctx, BOOL hasTex0, BOOL hasTex1, BOOL hasTex2)
{
    DWORD op0 = ctx->tss[0][VAG_TSS_COLOROP];
    DWORD a10 = ctx->tss[0][VAG_TSS_COLORARG1];
    DWORD a20 = ctx->tss[0][VAG_TSS_COLORARG2];
    DWORD op1 = ctx->tss[1][VAG_TSS_COLOROP];
    DWORD a11 = ctx->tss[1][VAG_TSS_COLORARG1];
    DWORD a21 = ctx->tss[1][VAG_TSS_COLORARG2];
    DWORD op2 = ctx->tss[2][VAG_TSS_COLOROP];
    DWORD tci0 = ctx->tss[0][VAG_TSS_TEXCOORDINDEX];
    DWORD tci1 = ctx->tss[1][VAG_TSS_TEXCOORDINDEX];
    DWORD tci2 = ctx->tss[2][VAG_TSS_TEXCOORDINDEX];
    ULONG st;
    /* The compact PS cannot select per-stage constants. Route active
     * constant arguments through the generated TSS program. */
    for (st = 0; st < 3UL; ++st) {
        const DWORD *t = ctx->tss[st];
        if (t[VAG_TSS_COLOROP] < 2UL) break;
        if ((t[VAG_TSS_COLORARG1] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_CONSTANT ||
            (t[VAG_TSS_COLORARG2] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_CONSTANT ||
            (t[VAG_TSS_ALPHAARG1] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_CONSTANT ||
            (t[VAG_TSS_ALPHAARG2] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_CONSTANT)
            return TRUE;
    }
    /* Legacy MODULATE multiplies RGB but selects either texture or vertex
     * alpha; the compact RGBA multiply cannot represent that operation. */
    if (hasTex0 && ctx->legacyBlendMode == 2UL) return TRUE;
    if ((tci0 & 0xFFFF0000UL) || (tci1 & 0xFFFF0000UL) || (tci2 & 0xFFFF0000UL)) return TRUE;
    if (ctx->tss[0][VAG_TSS_TEXTURETRANSFORMFLAGS] ||
        ctx->tss[1][VAG_TSS_TEXTURETRANSFORMFLAGS] ||
        ctx->tss[2][VAG_TSS_TEXTURETRANSFORMFLAGS]) return TRUE;
    /* With SELECTARG1 for both RGB and alpha, ARG2 is unused. The
     * compact texture-only shader is exact for this one-stage case;
     * avoid a generated TSS variant (e.g. unused SPECULAR) that can
     * lose an otherwise valid textured alpha-blended quad. */
    if (hasTex0 && op0 == VAG_D3DTOP_SELECTARG1 &&
        a10 == VAG_D3DTA_TEXTURE &&
        ctx->tss[0][VAG_TSS_ALPHAOP] == VAG_D3DTOP_SELECTARG1 &&
        ctx->tss[0][VAG_TSS_ALPHAARG1] == VAG_D3DTA_TEXTURE &&
        op1 == VAG_D3DTOP_DISABLE && (tci0 & 7UL) == 0UL)
        return FALSE;
    if (op0 >= 2UL && op0 != VAG_D3DTOP_DISABLE) {
        if (hasTex0 && (tci0 & 7UL) != 0UL) return TRUE;
        if ((a10 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_TFACTOR ||
            (a20 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_TFACTOR ||
            (a10 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
            (a20 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
            (a10 & (VAG_D3DTA_COMPLEMENT | VAG_D3DTA_ALPHAREPLICATE)) ||
            (a20 & (VAG_D3DTA_COMPLEMENT | VAG_D3DTA_ALPHAREPLICATE))) {
            return TRUE;
        }
        if (op0 >= VAG_D3DTOP_MODULATE2X && op0 <= VAG_D3DTOP_LERP) {
            return TRUE;
        }
    }
    if (op1 >= 2UL && op1 <= VAG_D3DTOP_LERP &&
        (hasTex1 ||
         (a11 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_TFACTOR ||
         (a21 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_TFACTOR ||
         (a11 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
         (a21 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
         (a11 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_DIFFUSE ||
         (a21 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_DIFFUSE)) {
        return TRUE;
    }
    if (op2 >= 2UL && op2 <= VAG_D3DTOP_LERP && hasTex2) return TRUE;
    return FALSE;
}

static UINT VagTssSrcReg(ULONG arg, ULONG stage, BOOL hasTexStage, BOOL isAlpha,
                         UINT *tok, ULONG *nt, ULONG cap, UINT scratchReg)
{
    ULONG sel = arg & VAG_D3DTA_SELECTMASK;
    BOOL comp = (arg & VAG_D3DTA_COMPLEMENT) != 0;
    BOOL arep = isAlpha || ((arg & VAG_D3DTA_ALPHAREPLICATE) != 0);
    UINT swz = arep ? 0xFF0000UL : 0xE40000UL;
    UINT reg;
    if (sel == VAG_D3DTA_TEXTURE) {
        reg = hasTexStage ? (0x80000002U + (UINT)stage) : 0xA0000001U; /* r2/r3 or c1 */
        if (!hasTexStage) swz = 0xFF0000UL; /* c1.w = 1.0 */
    } else if (sel == VAG_D3DTA_TFACTOR) {
        reg = 0xA0000000U; /* c0 */
    } else if (sel == VAG_D3DTA_CONSTANT) {
        reg = 0xA0000002U + (UINT)stage; /* c2..c4 */
    } else if (sel == VAG_D3DTA_CURRENT) {
        reg = 0x80000000U; /* r0 */
    } else if (sel == VAG_D3DTA_SPECULAR) {
        reg = 0x90000001U; /* v1 */
    } else if (sel == VAG_D3DTA_TEMP) {
        reg = 0x80000001U; /* r1 */
    } else {
        reg = 0x90000000U; /* v0 (DIFFUSE / fallback) */
    }
    if (comp && *nt + 4UL <= cap) {
        /* scratch = 1.0 - reg */
        tok[(*nt)++] = 0x03000002U; /* D3DSIO_ADD */
        tok[(*nt)++] = 0x800F0000U | scratchReg;
        tok[(*nt)++] = 0xA0FF0001U; /* c1.wwww = 1.0 */
        tok[(*nt)++] = reg | swz | 0x01000000U; /* NEG */
        return 0x80000000U | scratchReg | (arep ? 0xFF0000U : 0xE40000U);
    }
    return reg | swz;
}

static void VagEmitTssOp(UINT *tok, ULONG *nt, ULONG cap,
                         ULONG op, UINT dstMask, UINT a1, UINT a2, UINT c0Reg)
{
    UINT dst = 0x80000000U | dstMask; /* r0.<mask> */
    UINT dstSat = dst | 0x00100000U;  /* r0_sat.<mask> */
    if (*nt + 16UL > cap) return;
    switch (op) {
    case VAG_D3DTOP_SELECTARG1:
        tok[(*nt)++] = 0x02000001U; tok[(*nt)++] = dst; tok[(*nt)++] = a1;
        break;
    case VAG_D3DTOP_SELECTARG2:
        tok[(*nt)++] = 0x02000001U; tok[(*nt)++] = dst; tok[(*nt)++] = a2;
        break;
    case VAG_D3DTOP_MODULATE:
        tok[(*nt)++] = 0x03000005U; tok[(*nt)++] = dst; tok[(*nt)++] = a1; tok[(*nt)++] = a2;
        break;
    case VAG_D3DTOP_MODULATE2X:
        tok[(*nt)++] = 0x03000005U; tok[(*nt)++] = dst; tok[(*nt)++] = a1; tok[(*nt)++] = a2;
        tok[(*nt)++] = 0x03000005U; tok[(*nt)++] = dstSat; tok[(*nt)++] = 0x80E40000U; tok[(*nt)++] = 0xA0000001U;
        break;
    case VAG_D3DTOP_MODULATE4X:
        tok[(*nt)++] = 0x03000005U; tok[(*nt)++] = dst; tok[(*nt)++] = a1; tok[(*nt)++] = a2;
        tok[(*nt)++] = 0x03000005U; tok[(*nt)++] = dstSat; tok[(*nt)++] = 0x80E40000U; tok[(*nt)++] = 0xA0550001U;
        break;
    case VAG_D3DTOP_ADD:
        tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = dstSat; tok[(*nt)++] = a1; tok[(*nt)++] = a2;
        break;
    case VAG_D3DTOP_ADDSIGNED:
        tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = dst; tok[(*nt)++] = a1; tok[(*nt)++] = a2;
        tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = dstSat; tok[(*nt)++] = 0x80E40000U; tok[(*nt)++] = 0xA1AA0001U; /* -0.5 */
        break;
    case VAG_D3DTOP_ADDSIGNED2X:
        tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = dst; tok[(*nt)++] = a1; tok[(*nt)++] = a2;
        tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = dst; tok[(*nt)++] = 0x80E40000U; tok[(*nt)++] = 0xA1AA0001U;
        tok[(*nt)++] = 0x03000005U; tok[(*nt)++] = dstSat; tok[(*nt)++] = 0x80E40000U; tok[(*nt)++] = 0xA0000001U;
        break;
    case VAG_D3DTOP_SUBTRACT:
        tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = dstSat; tok[(*nt)++] = a1; tok[(*nt)++] = a2 ^ 0x01000000U;
        break;
    case VAG_D3DTOP_ADDSMOOTH:
        /* r7 = a1 - a1*a2; r0 = r7 + a2 */
        tok[(*nt)++] = 0x04000004U; tok[(*nt)++] = 0x800F0007U; tok[(*nt)++] = a1 ^ 0x01000000U; tok[(*nt)++] = a2; tok[(*nt)++] = a1;
        tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = dstSat; tok[(*nt)++] = 0x80E40007U; tok[(*nt)++] = a2;
        break;
    case VAG_D3DTOP_MODULATEALPHA_ADDCOLOR:
        /* r0 = a1.rgb + a1.a * a2.rgb */
        tok[(*nt)++] = 0x04000004U; tok[(*nt)++] = dstSat; tok[(*nt)++] = (a1 & 0xFF00FFFFU) | 0x00FF0000U; tok[(*nt)++] = a2; tok[(*nt)++] = a1;
        break;
    case VAG_D3DTOP_MODULATECOLOR_ADDALPHA:
        /* r0 = a1.rgb * a2.rgb + a1.a */
        tok[(*nt)++] = 0x04000004U; tok[(*nt)++] = dstSat; tok[(*nt)++] = a1; tok[(*nt)++] = a2; tok[(*nt)++] = (a1 & 0xFF00FFFFU) | 0x00FF0000U;
        break;
    case VAG_D3DTOP_MODULATEINVALPHA_ADDCOLOR:
        /* r7 = 1 - a1.a; r0 = a1.rgb + r7 * a2.rgb */
        tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = 0x800F0007U; tok[(*nt)++] = 0xA0FF0001U; tok[(*nt)++] = ((a1 & 0xFF00FFFFU) | 0x00FF0000U) ^ 0x01000000U;
        tok[(*nt)++] = 0x04000004U; tok[(*nt)++] = dstSat; tok[(*nt)++] = 0x80FF0007U; tok[(*nt)++] = a2; tok[(*nt)++] = a1;
        break;
    case VAG_D3DTOP_MODULATEINVCOLOR_ADDALPHA:
        /* r7 = 1 - a1.rgb; r0 = r7 * a2.rgb + a1.a */
        tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = 0x800F0007U; tok[(*nt)++] = 0xA0FF0001U; tok[(*nt)++] = a1 ^ 0x01000000U;
        tok[(*nt)++] = 0x04000004U; tok[(*nt)++] = dstSat; tok[(*nt)++] = 0x80E40007U; tok[(*nt)++] = a2; tok[(*nt)++] = (a1 & 0xFF00FFFFU) | 0x00FF0000U;
        break;
    case VAG_D3DTOP_BLENDDIFFUSEALPHA:
    case VAG_D3DTOP_BLENDTEXTUREALPHA:
    case VAG_D3DTOP_BLENDFACTORALPHA:
    case VAG_D3DTOP_BLENDCURRENTALPHA:
        {
            UINT sReg = 0x90FF0000U; /* v0.w */
            if (op == VAG_D3DTOP_BLENDTEXTUREALPHA) sReg = c0Reg;
            else if (op == VAG_D3DTOP_BLENDFACTORALPHA) sReg = 0xA0FF0000U; /* c0.w */
            else if (op == VAG_D3DTOP_BLENDCURRENTALPHA) sReg = 0x80FF0000U; /* r0.w */
            /* r7 = a1 - a2; r0 = s * r7 + a2 */
            tok[(*nt)++] = 0x03000002U; tok[(*nt)++] = 0x800F0007U; tok[(*nt)++] = a1; tok[(*nt)++] = a2 ^ 0x01000000U;
            tok[(*nt)++] = 0x04000004U; tok[(*nt)++] = dstSat; tok[(*nt)++] = sReg; tok[(*nt)++] = 0x80E40007U; tok[(*nt)++] = a2;
        }
        break;
    default:
        tok[(*nt)++] = 0x03000005U; tok[(*nt)++] = dst; tok[(*nt)++] = a1; tok[(*nt)++] = a2;
        break;
    }
}

static BOOL VagMetalEnsureFfTssPs(VAG_D3D_CTX *ctx, BOOL hasTex0, BOOL hasTex1, BOOL hasTex2,
                                  ULONG func, ULONGLONG *outPsId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG op0 = ctx->tss[0][VAG_TSS_COLOROP];
    ULONG a10 = ctx->tss[0][VAG_TSS_COLORARG1];
    ULONG a20 = ctx->tss[0][VAG_TSS_COLORARG2];
    ULONG aop0 = ctx->tss[0][VAG_TSS_ALPHAOP];
    ULONG aa10 = ctx->tss[0][VAG_TSS_ALPHAARG1];
    ULONG aa20 = ctx->tss[0][VAG_TSS_ALPHAARG2];
    ULONG op1 = ctx->tss[1][VAG_TSS_COLOROP];
    ULONG a11 = ctx->tss[1][VAG_TSS_COLORARG1];
    ULONG a21 = ctx->tss[1][VAG_TSS_COLORARG2];
    ULONG aop1 = ctx->tss[1][VAG_TSS_ALPHAOP];
    ULONG aa11 = ctx->tss[1][VAG_TSS_ALPHAARG1];
    ULONG aa21 = ctx->tss[1][VAG_TSS_ALPHAARG2];
    ULONG op2 = ctx->tss[2][VAG_TSS_COLOROP];
    ULONG a12 = ctx->tss[2][VAG_TSS_COLORARG1];
    ULONG a22 = ctx->tss[2][VAG_TSS_COLORARG2];
    ULONG aop2 = ctx->tss[2][VAG_TSS_ALPHAOP];
    ULONG aa12 = ctx->tss[2][VAG_TSS_ALPHAARG1];
    ULONG aa22 = ctx->tss[2][VAG_TSS_ALPHAARG2];
    ULONG k0, k1, k2, k3, i, evict = 0, oldest = 0xFFFFFFFFUL;
    UINT tok[224];
    ULONG nt = 0;
    ULONG boundTex = (hasTex0 ? 1UL : 0UL) |
                     ((hasTex1 && op1 >= 2UL && op1 != VAG_D3DTOP_DISABLE) ? 2UL : 0UL) |
                     ((hasTex2 && op1 >= 2UL && op2 >= 2UL && op2 != VAG_D3DTOP_DISABLE) ? 4UL : 0UL);
    BOOL usesSpec = ((a10 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
                     (a20 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
                     (aa10 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
                     (aa20 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
                     (op1 >= 2UL && ((a11 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
                                     (a21 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
                                     (aa11 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
                                     (aa21 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR)) ||
                     (op2 >= 2UL && ((a12 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
                                     (a22 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR)));
    PVOID dxbc = NULL;
    ULONG bytes = 0, maxConst = 0, usesTex = 0;
    USHORT psInMask = 0;
    ULONGLONG psId = 0;

    if (!op0) op0 = VAG_D3DTOP_MODULATE;
    if (!aop0) aop0 = hasTex0 ? VAG_D3DTOP_SELECTARG1 : VAG_D3DTOP_SELECTARG2;
    k0 = (op0 & 0x1FUL) | ((a10 & 0x3FUL) << 5) | ((a20 & 0x3FUL) << 11) |
         ((aop0 & 0x1FUL) << 17) | ((aa10 & 0x3FUL) << 22) | (((aa20 & 0xFUL) << 28));
    k1 = (op1 & 0x1FUL) | ((a11 & 0x3FUL) << 5) | ((a21 & 0x3FUL) << 11) |
         ((aop1 & 0x1FUL) << 17) | ((aa11 & 0x3FUL) << 22) | (((aa21 & 0xFUL) << 28));
    k2 = (boundTex & 7UL) | ((func & 0xFUL) << 4) | (((aa20 >> 4) & 3UL) << 8) |
         (((aa21 >> 4) & 3UL) << 10) | (usesSpec ? 0x1000UL : 0UL) |
         (((aa22 >> 4) & 3UL) << 14);
    k3 = (op2 & 0x1FUL) | ((a12 & 0x3FUL) << 5) | ((a22 & 0x3FUL) << 11) |
         ((aop2 & 0x1FUL) << 17) | ((aa12 & 0x3FUL) << 22) | (((aa22 & 0xFUL) << 28));

    for (i = 0; i < VAG_MAX_FF_TSS_CACHE; ++i) {
        if (ctx->ffTssCache[i].used && ctx->ffTssCache[i].psId &&
            ctx->ffTssCache[i].k0 == k0 && ctx->ffTssCache[i].k1 == k1 &&
            ctx->ffTssCache[i].k2 == k2 && ctx->ffTssCache[i].k3 == k3) {
            ctx->ffTssCache[i].lastUse = ++ctx->ffTssClock;
            *outPsId = ctx->ffTssCache[i].psId;
            return TRUE;
        }
        if (!ctx->ffTssCache[i].used) { evict = i; oldest = 0UL; }
        else if (oldest != 0UL && ctx->ffTssCache[i].lastUse < oldest) {
            oldest = ctx->ffTssCache[i].lastUse;
            evict = i;
        }
    }

    tok[nt++] = 0xFFFF0200U; /* ps_2_0 */
    tok[nt++] = 0x0200001FU; tok[nt++] = 0x80000000U; tok[nt++] = 0x900F0000U; /* dcl v0 */
    if (usesSpec) {
        tok[nt++] = 0x0200001FU; tok[nt++] = 0x80000000U; tok[nt++] = 0x900F0001U; /* dcl v1 */
    }
    if (boundTex & 1UL) { tok[nt++] = 0x0200001FU; tok[nt++] = 0x80000000U; tok[nt++] = 0xB0030000U; }
    if (boundTex & 2UL) { tok[nt++] = 0x0200001FU; tok[nt++] = 0x80000000U; tok[nt++] = 0xB0030001U; }
    if (boundTex & 4UL) { tok[nt++] = 0x0200001FU; tok[nt++] = 0x80000000U; tok[nt++] = 0xB0030002U; }
    if (boundTex & 1UL) { tok[nt++] = 0x0200001FU; tok[nt++] = 0x90000000U; tok[nt++] = 0xA00F0800U; }
    if (boundTex & 2UL) { tok[nt++] = 0x0200001FU; tok[nt++] = 0x90000000U; tok[nt++] = 0xA00F0801U; }
    if (boundTex & 4UL) { tok[nt++] = 0x0200001FU; tok[nt++] = 0x90000000U; tok[nt++] = 0xA00F0802U; }
    if (boundTex & 1UL) { tok[nt++] = 0x03000042U; tok[nt++] = 0x800F0002U; tok[nt++] = 0xB0E40000U; tok[nt++] = 0xA0E40800U; }
    if (boundTex & 2UL) { tok[nt++] = 0x03000042U; tok[nt++] = 0x800F0003U; tok[nt++] = 0xB0E40001U; tok[nt++] = 0xA0E40801U; }
    if (boundTex & 4UL) { tok[nt++] = 0x03000042U; tok[nt++] = 0x800F0004U; tok[nt++] = 0xB0E40002U; tok[nt++] = 0xA0E40802U; }
    tok[nt++] = 0x02000001U; tok[nt++] = 0x800F0000U; tok[nt++] = 0x90E40000U; /* mov r0, v0 */
    if (op0 != VAG_D3DTOP_DISABLE) {
        UINT ca1 = VagTssSrcReg(a10, 0UL, hasTex0, FALSE, tok, &nt, 218UL, 5UL);
        UINT ca2 = VagTssSrcReg(a20, 0UL, hasTex0, FALSE, tok, &nt, 218UL, 6UL);
        VagEmitTssOp(tok, &nt, 218UL, op0, 0x00070000U, ca1, ca2, hasTex0 ? 0x80FF0002U : 0xA0FF0001U);
        if (aop0 != VAG_D3DTOP_DISABLE) {
            UINT al1 = VagTssSrcReg(aa10, 0UL, hasTex0, TRUE, tok, &nt, 218UL, 5UL);
            UINT al2 = VagTssSrcReg(aa20, 0UL, hasTex0, TRUE, tok, &nt, 218UL, 6UL);
            VagEmitTssOp(tok, &nt, 218UL, aop0, 0x00080000U, al1, al2, hasTex0 ? 0x80FF0002U : 0xA0FF0001U);
        }
        if (op1 >= 2UL && op1 <= VAG_D3DTOP_LERP) {
            UINT cb1 = VagTssSrcReg(a11, 1UL, hasTex1, FALSE, tok, &nt, 218UL, 5UL);
            UINT cb2 = VagTssSrcReg(a21, 1UL, hasTex1, FALSE, tok, &nt, 218UL, 6UL);
            VagEmitTssOp(tok, &nt, 218UL, op1, 0x00070000U, cb1, cb2, hasTex1 ? 0x80FF0003U : 0xA0FF0001U);
            if (aop1 >= 2UL && aop1 <= VAG_D3DTOP_LERP) {
                UINT ab1 = VagTssSrcReg(aa11, 1UL, hasTex1, TRUE, tok, &nt, 218UL, 5UL);
                UINT ab2 = VagTssSrcReg(aa21, 1UL, hasTex1, TRUE, tok, &nt, 218UL, 6UL);
                VagEmitTssOp(tok, &nt, 218UL, aop1, 0x00080000U, ab1, ab2, hasTex1 ? 0x80FF0003U : 0xA0FF0001U);
            }
            if (op2 >= 2UL && op2 <= VAG_D3DTOP_LERP &&
                ((boundTex & 4UL) ||
                 (a12 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_CONSTANT ||
                 (a22 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_CONSTANT ||
                 (aa12 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_CONSTANT ||
                 (aa22 & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_CONSTANT)) {
                UINT cc1 = VagTssSrcReg(a12, 2UL, hasTex2, FALSE, tok, &nt, 218UL, 5UL);
                UINT cc2 = VagTssSrcReg(a22, 2UL, hasTex2, FALSE, tok, &nt, 218UL, 6UL);
                VagEmitTssOp(tok, &nt, 218UL, op2, 0x00070000U, cc1, cc2, hasTex2 ? 0x80FF0004U : 0xA0FF0001U);
                if (aop2 >= 2UL && aop2 <= VAG_D3DTOP_LERP) {
                    UINT ac1 = VagTssSrcReg(aa12, 2UL, hasTex2, TRUE, tok, &nt, 218UL, 5UL);
                    UINT ac2 = VagTssSrcReg(aa22, 2UL, hasTex2, TRUE, tok, &nt, 218UL, 6UL);
                    VagEmitTssOp(tok, &nt, 218UL, aop2, 0x00080000U, ac1, ac2, hasTex2 ? 0x80FF0004U : 0xA0FF0001U);
                }
            }
        }
    }
    tok[nt++] = 0x02000001U; tok[nt++] = 0x800F0800U; tok[nt++] = 0x80E40000U; /* mov oC0, r0 */
    tok[nt++] = 0x0000FFFFU; /* end */

    if (!VagTr_CompilePs(tok, nt * 4UL, (UCHAR)(func ? func : 8UL), 1UL,
                         boundTex, 0UL, 0UL, 0UL, &dxbc, &bytes, &maxConst,
                         &psInMask, &usesTex)) {
        return FALSE;
    }
    if (!VagNptCmdCreatePs(r, (const UCHAR *)dxbc, bytes, &psId)) {
        VagTr_Free(dxbc);
        return FALSE;
    }
    VagTr_Free(dxbc);
    if (ctx->ffTssCache[evict].psId) VagNptCmdRelease(r, ctx->ffTssCache[evict].psId);
    ctx->ffTssCache[evict].used = TRUE;
    ctx->ffTssCache[evict].k0 = k0;
    ctx->ffTssCache[evict].k1 = k1;
    ctx->ffTssCache[evict].k2 = k2;
    ctx->ffTssCache[evict].k3 = k3;
    ctx->ffTssCache[evict].psId = psId;
    ctx->ffTssCache[evict].lastUse = ++ctx->ffTssClock;
    *outPsId = psId;
    return TRUE;
}

static BOOL VagMetalEnsurePs(VAG_D3D_CTX *ctx, ULONG mode, ULONG func,
                             ULONGLONG *outId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG idx;
    if (mode > 2UL || func > 7UL) return FALSE;
    if (mode == 0UL && func == 0UL) {
        if (!r->psId) return FALSE;
        *outId = r->psId;
        return TRUE;
    }
    idx = mode * 8UL + func;
    if (!r->psVarId[idx]) {
        if (!VagNptCmdCreatePsVariant(r, mode, func, &r->psVarId[idx])) {
            return FALSE;
        }
    }
    *outId = r->psVarId[idx];
    return TRUE;
}

static UCHAR *VagEnsureScratch(UCHAR **buf, ULONG *cap, ULONG need, ULONG tag)
{
    UCHAR *nb;
    ULONG alloc;
    if (*buf && *cap >= need) return *buf;
    alloc = (need + 4095UL) & ~4095UL;
    if (alloc < need) alloc = need;
    nb = (UCHAR *)EngAllocMem(0, alloc, tag);
    if (!nb) return NULL;
    if (*buf) EngFreeMem(*buf);
    *buf = nb;
    *cap = alloc;
    return nb;
}

/* The CPU TL converter supplies float3 position, float2 UV and float4 diffuse.
 * Generated TSS PSs consume canonical COLOR0/TEXCOORD0, not compact slots. */
static BOOL VagMetalEnsureTlTssVs(VAG_D3D_CTX *ctx, ULONGLONG *outVs, ULONGLONG *outIl)
{
    VAG_NPT_RING *r=&ctx->nptRing;
    ULONG i, evict;
    VAG_NPT_INPUT_ELEM elems[3];
    VAG_FF_VS_ENTRY *ent;
    PVOID vs=NULL, sig=NULL;
    ULONG vsBytes=0,sigBytes=0;
    const DWORD key=0xFD000000UL;
    for(i=0;i<VAG_MAX_FF_VS_CACHE;++i) {
        ent=&ctx->ffVsCache[i];
        if(ent->declHandle==key && ent->slotMask==0xBU && ent->extraKey==0UL && ent->vsId && ent->ilId) {
            *outVs=ent->vsId;*outIl=ent->ilId;return TRUE;
        }
    }
    if(!VagTr_BuildFfTlTssVs(&vs,&vsBytes,&sig,&sigBytes))return FALSE;
    evict=ctx->ffVsNext++ % VAG_MAX_FF_VS_CACHE;ent=&ctx->ffVsCache[evict];
    if(ent->ilId)VagNptCmdRelease(r,ent->ilId);
    if(ent->vsId)VagNptCmdRelease(r,ent->vsId);
    ZeroBytes(ent,sizeof(*ent));ZeroBytes(elems,sizeof(elems));
    elems[0].semanticName="POSITION";elems[0].format=VAG_DXGI_FORMAT_R32G32B32_FLOAT;
    elems[1].semanticName="COLOR";elems[1].format=2UL; /* R32G32B32A32_FLOAT */
    elems[1].alignedByteOffset=20UL;
    elems[2].semanticName="TEXCOORD";elems[2].format=VAG_DXGI_FORMAT_R32G32_FLOAT;
    elems[2].alignedByteOffset=12UL;
    if(!VagNptCmdCreateVs(r,(const UCHAR *)vs,vsBytes,&ent->vsId) ||
       !VagNptCmdCreateIl(r,elems,3UL,sig,sigBytes,&ent->ilId)) {
        if(ent->vsId)VagNptCmdRelease(r,ent->vsId);
        ZeroBytes(ent,sizeof(*ent));
        VagTr_Free(vs);VagTr_Free(sig);return FALSE;
    }
    VagTr_Free(vs);VagTr_Free(sig);ent->declHandle=key;ent->slotMask=0xBU;
    *outVs=ent->vsId;*outIl=ent->ilId;return TRUE;
}

static BOOL VagMetalEnsureFfCompactVs(VAG_D3D_CTX *ctx, const VAG_VTX_LAYOUT *lay,
                                      ULONG stride, ULONGLONG *outVsId, ULONGLONG *outIlId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    USHORT slotMask = 1u;
    ULONG uvOff = 0, colOff = 0, fi, evict, nIl = 0;
    VAG_NPT_INPUT_ELEM ilElems[3];
    PVOID vsDxbc = NULL, sigDxbc = NULL;
    ULONG vsBytes = 0, sigBytes = 0;
    VAG_FF_COMPACT_ENTRY *ent;

    if (!lay || !lay->xyz || lay->posBytes < 12UL || stride < 12UL || stride > 256UL) {
        return FALSE;
    }
    if (lay->hasUv && lay->uvOff + 8UL <= stride) {
        slotMask |= 2u;
        uvOff = lay->uvOff;
    }
    if (lay->hasColor && lay->colorOff + 4UL <= stride) {
        slotMask |= 4u;
        colOff = lay->colorOff;
    }
    if (!ctx->ffVsCbId) {
        if (!VagNptCmdCreateCbBuffer(r, 64UL, &ctx->ffVsCbId)) return FALSE;
        ctx->ffVsCbValid = FALSE;
    }
    if (!ctx->sm2HwVbId) {
        if (!VagNptCmdCreateBufferPublic(r, 64UL * 3UL * 256UL,
                                         VAG_D3D11_USAGE_DEFAULT,
                                         VAG_D3D11_BIND_VERTEX_BUFFER,
                                         0UL, &ctx->sm2HwVbId)) {
            return FALSE;
        }
    }
    for (fi = 0; fi < VAG_MAX_FF_VS_CACHE; ++fi) {
        if (ctx->ffCompactCache[fi].slotMask == slotMask &&
            ctx->ffCompactCache[fi].uvOff == uvOff &&
            ctx->ffCompactCache[fi].colOff == colOff &&
            ctx->ffCompactCache[fi].vsId && ctx->ffCompactCache[fi].ilId) {
            *outVsId = ctx->ffCompactCache[fi].vsId;
            *outIlId = ctx->ffCompactCache[fi].ilId;
            return TRUE;
        }
    }
    if (!VagTr_BuildFfCompactVs(slotMask, &vsDxbc, &vsBytes, &sigDxbc, &sigBytes)) {
        return FALSE;
    }
    evict = ctx->ffCompactNext % VAG_MAX_FF_VS_CACHE;
    ++ctx->ffCompactNext;
    ent = &ctx->ffCompactCache[evict];
    if (ent->ilId) { VagNptCmdRelease(r, ent->ilId); ent->ilId = 0; }
    if (ent->vsId) { VagNptCmdRelease(r, ent->vsId); ent->vsId = 0; }
    ZeroBytes(ent, sizeof(*ent));
    if (!VagNptCmdCreateVs(r, (const UCHAR *)vsDxbc, vsBytes, &ent->vsId)) {
        VagTr_Free(vsDxbc);
        VagTr_Free(sigDxbc);
        return FALSE;
    }
    ilElems[nIl].semanticName = "POSITION";
    ilElems[nIl].semanticIndex = 0UL;
    ilElems[nIl].format = VAG_DXGI_FORMAT_R32G32B32_FLOAT;
    ilElems[nIl].inputSlot = 0UL;
    ilElems[nIl].alignedByteOffset = 0UL;
    ilElems[nIl].inputSlotClass = 0UL;
    ilElems[nIl].instanceDataStepRate = 0UL;
    ++nIl;
    if (slotMask & 2u) {
        ilElems[nIl].semanticName = "TEXCOORD";
        ilElems[nIl].semanticIndex = 0UL;
        ilElems[nIl].format = VAG_DXGI_FORMAT_R32G32_FLOAT;
        ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = uvOff;
        ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL;
        ++nIl;
    }
    if (slotMask & 4u) {
        ilElems[nIl].semanticName = "COLOR";
        ilElems[nIl].semanticIndex = 0UL;
        ilElems[nIl].format = 87UL; /* DXGI_FORMAT_B8G8R8A8_UNORM (D3DCOLOR) */
        ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = colOff;
        ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL;
        ++nIl;
    }
    if (!VagNptCmdCreateIl(r, ilElems, nIl, sigDxbc, sigBytes, &ent->ilId)) {
        VagNptCmdRelease(r, ent->vsId);
        ent->vsId = 0;
        VagTr_Free(vsDxbc);
        VagTr_Free(sigDxbc);
        return FALSE;
    }
    VagTr_Free(vsDxbc);
    VagTr_Free(sigDxbc);
    ent->slotMask = slotMask;
    ent->uvOff = uvOff;
    ent->colOff = colOff;
    *outVsId = ent->vsId;
    *outIlId = ent->ilId;
    return TRUE;
}

static BOOL VagMetalSubmitGpuGeometry(VAG_D3D_CTX *ctx, const VAG_DRAW_CALL *dc,
                                      ULONG maxTrisBatch, BOOL *outRingDead,
                                      BOOL *outUsedCached);

static BOOL VagMetalEnsureFfTssVs(VAG_D3D_CTX *ctx, const VAG_VTX_LAYOUT *lay,
                                  ULONG stride, BOOL wantTex1,
                                  ULONGLONG *outVsId, ULONGLONG *outIlId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    USHORT slotMask = 1u;
    ULONG uv0Off = 0, uv1Off = 0, colOff = 0, specOff = 0, fi, evict, nIl = 0;
    ULONG tci0 = ctx->tss[0][VAG_TSS_TEXCOORDINDEX] & 7UL;
    ULONG tci1 = ctx->tss[1][VAG_TSS_TEXCOORDINDEX] & 7UL;
    DWORD keyHandle;
    ULONG extraKey;
    VAG_NPT_INPUT_ELEM ilElems[5];
    PVOID vsDxbc = NULL, sigDxbc = NULL;
    ULONG vsBytes = 0, sigBytes = 0;
    VAG_FF_VS_ENTRY *ent;

    if (!lay || !lay->xyz || lay->posBytes < 12UL || stride < 12UL || stride > 256UL) {
        return FALSE;
    }
    if (lay->hasColor && lay->colorOff + 4UL <= stride) {
        slotMask |= 2u; /* TR9_LINK_COLOR0 = 1 */
        colOff = lay->colorOff;
    }
    if (lay->hasSpecular && lay->specOff + 4UL <= stride) {
        slotMask |= 4u; /* TR9_LINK_COLOR1 = 2 */
        specOff = lay->specOff;
    }
    if (tci0 < lay->texCount && lay->uvSizes[tci0] >= 8UL && lay->uvOffs[tci0] + 8UL <= stride) {
        slotMask |= 8u; /* TR9_LINK_TEX0 = 3 */
        uv0Off = lay->uvOffs[tci0];
    } else if (lay->hasUv && lay->uvOff + 8UL <= stride) {
        slotMask |= 8u;
        uv0Off = lay->uvOff;
    }
    if (wantTex1) {
        if (tci1 < lay->texCount && lay->uvSizes[tci1] >= 8UL && lay->uvOffs[tci1] + 8UL <= stride) {
            slotMask |= 16u; /* TR9_LINK_TEX1 = 4 */
            uv1Off = lay->uvOffs[tci1];
        } else if (lay->hasUv && lay->uvOff + 8UL <= stride) {
            slotMask |= 16u;
            uv1Off = lay->uvOff;
        }
    }
    keyHandle = 0xFE000000UL | (uv0Off & 0xFFUL) | ((uv1Off & 0xFFUL) << 8) |
                ((colOff & 0xFFUL) << 16);
    extraKey = specOff;
    if (!ctx->ffVsCbId) {
        if (!VagNptCmdCreateCbBuffer(r, 64UL, &ctx->ffVsCbId)) return FALSE;
        ctx->ffVsCbValid = FALSE;
    }
    if (!ctx->sm2HwVbId) {
        if (!VagNptCmdCreateBufferPublic(r, 64UL * 3UL * 256UL,
                                         VAG_D3D11_USAGE_DEFAULT,
                                         VAG_D3D11_BIND_VERTEX_BUFFER,
                                         0UL, &ctx->sm2HwVbId)) {
            return FALSE;
        }
    }
    for (fi = 0; fi < VAG_MAX_FF_VS_CACHE; ++fi) {
        if (ctx->ffVsCache[fi].declHandle == keyHandle &&
            ctx->ffVsCache[fi].slotMask == slotMask &&
            ctx->ffVsCache[fi].extraKey == extraKey &&
            ctx->ffVsCache[fi].vsId && ctx->ffVsCache[fi].ilId) {
            *outVsId = ctx->ffVsCache[fi].vsId;
            *outIlId = ctx->ffVsCache[fi].ilId;
            return TRUE;
        }
    }
    if (!VagTr_BuildFfWvpVs(slotMask, &vsDxbc, &vsBytes, &sigDxbc, &sigBytes))
        return FALSE;
    evict = ctx->ffVsNext % VAG_MAX_FF_VS_CACHE;
    ++ctx->ffVsNext;
    ent = &ctx->ffVsCache[evict];
    if (ent->ilId) { VagNptCmdRelease(r, ent->ilId); ent->ilId = 0; }
    if (ent->vsId) { VagNptCmdRelease(r, ent->vsId); ent->vsId = 0; }
    ent->declHandle = 0;
    ent->slotMask = 0;
    ent->extraKey = 0;
    if (!VagNptCmdCreateVs(r, (const UCHAR *)vsDxbc, vsBytes, &ent->vsId)) {
        VagTr_Free(vsDxbc);
        VagTr_Free(sigDxbc);
        return FALSE;
    }
    ilElems[nIl].semanticName = "POSITION";
    ilElems[nIl].semanticIndex = 0UL;
    ilElems[nIl].format = VAG_DXGI_FORMAT_R32G32B32_FLOAT;
    ilElems[nIl].inputSlot = 0UL;
    ilElems[nIl].alignedByteOffset = 0UL;
    ilElems[nIl].inputSlotClass = 0UL;
    ilElems[nIl].instanceDataStepRate = 0UL;
    ++nIl;
    if (slotMask & 2u) {
        ilElems[nIl].semanticName = "COLOR";
        ilElems[nIl].semanticIndex = 0UL;
        ilElems[nIl].format = 87UL; /* B8G8R8A8_UNORM */
        ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = colOff;
        ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL;
        ++nIl;
    }
    if (slotMask & 4u) {
        ilElems[nIl].semanticName = "COLOR";
        ilElems[nIl].semanticIndex = 1UL;
        ilElems[nIl].format = 87UL; /* B8G8R8A8_UNORM */
        ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = specOff;
        ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL;
        ++nIl;
    }
    if (slotMask & 8u) {
        ilElems[nIl].semanticName = "TEXCOORD";
        ilElems[nIl].semanticIndex = 0UL;
        ilElems[nIl].format = VAG_DXGI_FORMAT_R32G32_FLOAT;
        ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = uv0Off;
        ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL;
        ++nIl;
    }
    if (slotMask & 16u) {
        ilElems[nIl].semanticName = "TEXCOORD";
        ilElems[nIl].semanticIndex = 1UL;
        ilElems[nIl].format = VAG_DXGI_FORMAT_R32G32_FLOAT;
        ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = uv1Off;
        ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL;
        ++nIl;
    }
    if (!VagNptCmdCreateIl(r, ilElems, nIl, sigDxbc, sigBytes, &ent->ilId)) {
        VagNptCmdRelease(r, ent->vsId);
        ent->vsId = 0;
        VagTr_Free(vsDxbc);
        VagTr_Free(sigDxbc);
        return FALSE;
    }
    VagTr_Free(vsDxbc);
    VagTr_Free(sigDxbc);
    ent->declHandle = keyHandle;
    ent->slotMask = slotMask;
    ent->extraKey = extraKey;
    *outVsId = ent->vsId;
    *outIlId = ent->ilId;
    return TRUE;
}

static BOOL VagMetalEnsureFfTssLitVs(VAG_D3D_CTX *ctx, const VAG_VTX_LAYOUT *lay,
                                     ULONG stride, BOOL wantTex1, BOOL wantTex2,
                                     BOOL useLit,
                                     ULONGLONG *outVsId, ULONGLONG *outIlId,
                                     BOOL *outNeedTexXf)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    USHORT slotMask = 1u;
    ULONG uvOff[3] = {0, 0, 0}, colOff = 0, specOff = 0, normOff = 0;
    ULONG tci[3], ttf[3], s, fi, evict = 0, oldest = 0xFFFFFFFFUL, nIl = 0;
    ULONG k0, k1, k2;
    VAG_NPT_INPUT_ELEM ilElems[7];
    PVOID vsDxbc = NULL, sigDxbc = NULL;
    ULONG vsBytes = 0, sigBytes = 0;
    VAG_FF_LIT_ENTRY *ent;
    BOOL needTexXf;

    if (!lay || !lay->xyz || lay->posBytes < 12UL || stride < 12UL || stride > 256UL)
        return FALSE;
    for (s = 0; s < 3UL; ++s) {
        tci[s] = ctx->tss[s][VAG_TSS_TEXCOORDINDEX];
        ttf[s] = ctx->tss[s][VAG_TSS_TEXTURETRANSFORMFLAGS];
    }
    needTexXf = (ttf[0] != 0 || ttf[1] != 0 || ttf[2] != 0);
    *outNeedTexXf = needTexXf;
    if (lay->hasColor && lay->colorOff + 4UL <= stride) {
        slotMask |= 2u; colOff = lay->colorOff;
    }
    if (lay->hasSpecular && lay->specOff + 4UL <= stride) {
        slotMask |= 4u; specOff = lay->specOff;
    }
    if (lay->hasNormal && lay->normalOff + 12UL <= stride) {
        slotMask |= 64u; normOff = lay->normalOff;
    }
    for (s = 0; s < 3UL; ++s) {
        BOOL want = (s == 0UL) || (s == 1UL && wantTex1) || (s == 2UL && wantTex2);
        ULONG gen = (tci[s] >> 16) & 3UL;
        ULONG idx = tci[s] & 7UL;
        if (!want || gen != 0UL) continue;
        if (idx < lay->texCount && lay->uvSizes[idx] >= 8UL && lay->uvOffs[idx] + 8UL <= stride) {
            slotMask |= (USHORT)(1u << (3u + s));
            uvOff[s] = lay->uvOffs[idx];
        } else if (lay->hasUv && lay->uvOff + 8UL <= stride) {
            slotMask |= (USHORT)(1u << (3u + s));
            uvOff[s] = lay->uvOff;
        }
    }
    if (!ctx->ffVsCbId) {
        if (!VagNptCmdCreateCbBuffer(r, 64UL, &ctx->ffVsCbId)) return FALSE;
        ctx->ffVsCbValid = FALSE;
    }
    if (!ctx->ffLitCbId) {
        if (!VagNptCmdCreateCbBuffer(r, 18UL * 16UL, &ctx->ffLitCbId)) return FALSE;
        ctx->ffLitCbValid = FALSE;
    }
    if (needTexXf && !ctx->ffTexXfCbId) {
        if (!VagNptCmdCreateCbBuffer(r, 12UL * 16UL, &ctx->ffTexXfCbId)) return FALSE;
        ctx->ffTexXfCbValid = FALSE;
    }
    if (!ctx->sm2HwVbId) {
        if (!VagNptCmdCreateBufferPublic(r, 64UL * 3UL * 256UL,
                                         VAG_D3D11_USAGE_DEFAULT,
                                         VAG_D3D11_BIND_VERTEX_BUFFER,
                                         0UL, &ctx->sm2HwVbId)) return FALSE;
    }
    k0 = (slotMask & 0x7FUL) | ((uvOff[0] & 0xFFUL) << 8) |
         ((uvOff[1] & 0xFFUL) << 16) | ((uvOff[2] & 0xFFUL) << 24);
    k1 = (colOff & 0xFFUL) | ((specOff & 0xFFUL) << 8) | ((normOff & 0xFFUL) << 16) |
         (useLit ? 0x01000000UL : 0UL);
    k2 = (((tci[0] >> 16) & 3UL)) | (((tci[1] >> 16) & 3UL) << 2) | (((tci[2] >> 16) & 3UL) << 4) |
         ((ttf[0] & 0x107UL) << 6) | ((ttf[1] & 0x107UL) << 15) | ((ttf[2] & 0x107UL) << 24);

    for (fi = 0; fi < VAG_MAX_FF_LIT_CACHE; ++fi) {
        if (ctx->ffLitCache[fi].used && ctx->ffLitCache[fi].vsId && ctx->ffLitCache[fi].ilId &&
            ctx->ffLitCache[fi].k0 == k0 && ctx->ffLitCache[fi].k1 == k1 && ctx->ffLitCache[fi].k2 == k2) {
            ctx->ffLitCache[fi].lastUse = ++ctx->ffLitClock;
            *outVsId = ctx->ffLitCache[fi].vsId;
            *outIlId = ctx->ffLitCache[fi].ilId;
            return TRUE;
        }
        if (!ctx->ffLitCache[fi].used) { evict = fi; oldest = 0UL; }
        else if (oldest != 0UL && ctx->ffLitCache[fi].lastUse < oldest) {
            oldest = ctx->ffLitCache[fi].lastUse;
            evict = fi;
        }
    }
    if (!VagTr_BuildFfTssLitVs(slotMask, tci[0], tci[1], tci[2], ttf[0], ttf[1], ttf[2],
                               useLit, &vsDxbc, &vsBytes, &sigDxbc, &sigBytes))
        return FALSE;
    ent = &ctx->ffLitCache[evict];
    if (ent->ilId) { VagNptCmdRelease(r, ent->ilId); ent->ilId = 0; }
    if (ent->vsId) { VagNptCmdRelease(r, ent->vsId); ent->vsId = 0; }
    ZeroBytes(ent, sizeof(*ent));
    if (!VagNptCmdCreateVs(r, (const UCHAR *)vsDxbc, vsBytes, &ent->vsId)) {
        VagTr_Free(vsDxbc); VagTr_Free(sigDxbc); return FALSE;
    }
    ilElems[nIl].semanticName = "POSITION"; ilElems[nIl].semanticIndex = 0UL;
    ilElems[nIl].format = VAG_DXGI_FORMAT_R32G32B32_FLOAT;
    ilElems[nIl].inputSlot = 0UL; ilElems[nIl].alignedByteOffset = 0UL;
    ilElems[nIl].inputSlotClass = 0UL; ilElems[nIl].instanceDataStepRate = 0UL; ++nIl;
    if (slotMask & 2u) {
        ilElems[nIl].semanticName = "COLOR"; ilElems[nIl].semanticIndex = 0UL;
        ilElems[nIl].format = 87UL; ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = colOff; ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL; ++nIl;
    }
    if (slotMask & 4u) {
        ilElems[nIl].semanticName = "COLOR"; ilElems[nIl].semanticIndex = 1UL;
        ilElems[nIl].format = 87UL; ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = specOff; ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL; ++nIl;
    }
    for (s = 0; s < 3UL; ++s) {
        if (slotMask & (1u << (3u + s))) {
            ilElems[nIl].semanticName = "TEXCOORD"; ilElems[nIl].semanticIndex = s;
            ilElems[nIl].format = VAG_DXGI_FORMAT_R32G32_FLOAT; ilElems[nIl].inputSlot = 0UL;
            ilElems[nIl].alignedByteOffset = uvOff[s]; ilElems[nIl].inputSlotClass = 0UL;
            ilElems[nIl].instanceDataStepRate = 0UL; ++nIl;
        }
    }
    if (slotMask & 64u) {
        ilElems[nIl].semanticName = "NORMAL"; ilElems[nIl].semanticIndex = 0UL;
        ilElems[nIl].format = VAG_DXGI_FORMAT_R32G32B32_FLOAT; ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = normOff; ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL; ++nIl;
    }
    if (!VagNptCmdCreateIl(r, ilElems, nIl, sigDxbc, sigBytes, &ent->ilId)) {
        VagNptCmdRelease(r, ent->vsId); ent->vsId = 0;
        VagTr_Free(vsDxbc); VagTr_Free(sigDxbc); return FALSE;
    }
    VagTr_Free(vsDxbc); VagTr_Free(sigDxbc);
    ent->used = TRUE; ent->k0 = k0; ent->k1 = k1; ent->k2 = k2;
    ent->lastUse = ++ctx->ffLitClock;
    *outVsId = ent->vsId;
    *outIlId = ent->ilId;
    return TRUE;
}

/* A pretransformed one-stage TEXTURE*TFACTOR RGB+alpha operation has
 * an exact compact equivalent: replace per-vertex diffuse with the
 * constant factor and multiply the sampled texture. This preserves
 * animated factor alpha without the incompatible general TSS linkage
 * in the legacy TL CPU-conversion path. */
static BOOL VagMetalTlTextureFactorCompact(VAG_D3D_CTX *ctx, const VAG_VTX_LAYOUT *lay,BOOL hasTex)
{
    DWORD *t=ctx->tss[0];
    return hasTex&&!lay->xyz&&lay->hasUv&&
        t[VAG_TSS_COLOROP]==VAG_D3DTOP_MODULATE&&t[VAG_TSS_COLORARG1]==VAG_D3DTA_TEXTURE&&t[VAG_TSS_COLORARG2]==VAG_D3DTA_TFACTOR&&
        t[VAG_TSS_ALPHAOP]==VAG_D3DTOP_MODULATE&&t[VAG_TSS_ALPHAARG1]==VAG_D3DTA_TEXTURE&&t[VAG_TSS_ALPHAARG2]==VAG_D3DTA_TFACTOR&&
        ctx->tss[1][VAG_TSS_COLOROP]==VAG_D3DTOP_DISABLE&&!t[VAG_TSS_TEXCOORDINDEX]&&!t[VAG_TSS_TEXTURETRANSFORMFLAGS];
}
static BOOL VagMetalDraw(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                         const VAG_DRAW_CALL *dc, const VAG_VTX_LAYOUT *lay)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG done = 0;
    ULONG texHandle, mode, func, ref;
    BOOL hasTex, useTex, useTssPs = FALSE, wantTex1 = FALSE, wantTex2 = FALSE, useLit = FALSE, useTfCompact=FALSE;
    VAG_SURF_ENTRY *texSurf = NULL;
    ULONGLONG srvId = 0, sampId = 0, srvId2 = 0, sampId2 = 0, psId = 0, dsvId = 0;

    if (!rt || !dc || !dc->vb || !dc->primCount || !dc->stride || !lay ||
        (rt->bpp != 32 && rt->bpp != 16 && rt->bpp != 64 && rt->bpp != 128) || !VagRtCpuPtr(rt) ||
        !rt->width || !rt->height ||
        rt->pitch < (LONG)(rt->width * (rt->bpp / 8UL))) {
        return FALSE;
    }
    if (dc->primType != 4UL && dc->primType != 5UL && dc->primType != 6UL) {
        return FALSE;
    }
    if (dc->ib && dc->ibStride != 2UL && dc->ibStride != 4UL) {
        return FALSE;
    }
    if (!VagMetalDrawStatesSupported(ctx)) {
        return FALSE;
    }

    if (!VagMetalEnsureDevice(ctx, rt->width, rt->height, rt->bpp / 8UL)) {
        ++r->metalTriFallback;
        return FALSE;
    }
    if (!VagMetalEnsureTarget(ctx, rt)) {
        ++g_stats.targetFail;
        ++r->metalTriFallback;
        return FALSE;
    }
    if (!r->rtValid) {
        if (!VagMetalUploadTarget(ctx, rt)) {
            VagNptRingClose(r);
            ++r->metalTriFallback;
            return FALSE;
        }
    }
    if (!VagMetalEnsurePipeline(ctx)) {
        ++r->metalTriFallback;
        return FALSE;
    }

    texHandle = ctx->tss[0][VAG_TSS_TEXTUREMAP];
    if (texHandle) {
        texSurf = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, texHandle);
        if (texSurf && texSurf->fpVidMem >= 0x10000UL &&
            texSurf->width && texSurf->height && texSurf->dxgiFmt) {
            hasTex = TRUE;
        } else {
            hasTex = FALSE;
            if (!texSurf) ++g_dp2Diag.texMissingSurf;
            else if (!texSurf->dxgiFmt) ++g_dp2Diag.texMissingFmt;
        }
    } else {
        hasTex = FALSE;
    }
    if (ctx->tss[0][VAG_TSS_COLOROP] < 32UL)
        g_dp2Diag.stage0OpMask |= (1UL << ctx->tss[0][VAG_TSS_COLOROP]);
    if (ctx->tss[1][VAG_TSS_COLOROP] < 32UL)
        g_dp2Diag.stage1OpMask |= (1UL << ctx->tss[1][VAG_TSS_COLOROP]);
    if (ctx->tss[2][VAG_TSS_COLOROP] < 32UL)
        g_dp2Diag.stage2OpMask |= (1UL << ctx->tss[2][VAG_TSS_COLOROP]);
    if (ctx->tss[2][VAG_TSS_COLOROP] >= 2UL && ctx->tss[2][VAG_TSS_COLOROP] != VAG_D3DTOP_DISABLE) {
        ++g_dp2Diag.stage2Used;
        g_dp2Diag.s2Sig = (ctx->tss[2][VAG_TSS_COLOROP] & 0xFFUL) |
                          ((ctx->tss[2][VAG_TSS_COLORARG1] & 0xFFUL) << 8) |
                          ((ctx->tss[2][VAG_TSS_COLORARG2] & 0xFFUL) << 16) |
                          (ctx->tss[2][VAG_TSS_TEXTUREMAP] ? 0x01000000UL : 0UL);
    }
    if ((ctx->tss[0][VAG_TSS_TEXCOORDINDEX] & 0xFFFF0000UL) ||
        (ctx->tss[1][VAG_TSS_TEXCOORDINDEX] & 0xFFFF0000UL)) {
        ++g_dp2Diag.tciGenCount;
        g_dp2Diag.tciGenSig0 = ctx->tss[0][VAG_TSS_TEXCOORDINDEX];
        g_dp2Diag.tciGenSig1 = ctx->tss[1][VAG_TSS_TEXCOORDINDEX];
    }
    if (ctx->tss[0][VAG_TSS_TEXTURETRANSFORMFLAGS] || ctx->tss[1][VAG_TSS_TEXTURETRANSFORMFLAGS])
        ++g_dp2Diag.tssTexXformCount;
    if (ctx->rs[137] && !lay->hasColor && lay->hasNormal)
        ++g_dp2Diag.litNoColorCount;
    if (ctx->rs[137] && lay->hasColor && lay->hasNormal)
        ++g_dp2Diag.litWithColor;
    if (ctx->tss[0][VAG_TSS_COLOROP] == VAG_D3DTOP_ADD) {
        ++g_dp2Diag.s0AddCount;
        g_dp2Diag.s0AddSig = (ctx->tss[0][VAG_TSS_COLORARG1] & 0xFFUL) |
                             ((ctx->tss[0][VAG_TSS_COLORARG2] & 0xFFUL) << 8) |
                             (hasTex ? 0x00010000UL : 0UL) |
                             ((ctx->rs[137] ? 1UL : 0UL) << 24) |
                             ((lay->hasColor ? 1UL : 0UL) << 25) |
                             ((lay->hasNormal ? 1UL : 0UL) << 26);
        g_dp2Diag.s0AddBlend = (ctx->rs[VAG_D3DRS_ALPHABLENDENABLE] ? 1UL : 0UL) |
                               ((ctx->rs[VAG_D3DRS_SRCBLEND] & 0xFFUL) << 8) |
                               ((ctx->rs[VAG_D3DRS_DESTBLEND] & 0xFFUL) << 16);
        g_dp2Diag.s0AddFmt = hasTex && texSurf ? texSurf->dxgiFmt : 0UL;
    }
    if ((ctx->tss[0][VAG_TSS_TEXCOORDINDEX] & 0xFFFF0000UL) == 0x00030000UL) {
        ++g_dp2Diag.tci0Hit;
        g_dp2Diag.tci0Ops = (ctx->tss[0][VAG_TSS_COLOROP] & 0xFFUL) |
                            ((ctx->tss[0][VAG_TSS_COLORARG1] & 0xFFUL) << 8) |
                            ((ctx->tss[0][VAG_TSS_COLORARG2] & 0xFFUL) << 16) |
                            ((ctx->tss[1][VAG_TSS_COLOROP] & 0xFFUL) << 24);
        g_dp2Diag.tci0TtfFmt = (ctx->tss[0][VAG_TSS_TEXTURETRANSFORMFLAGS] & 0xFFFFUL) |
                               (((hasTex && texSurf ? texSurf->dxgiFmt : 0UL) & 0xFFUL) << 16) |
                               (lay->hasNormal ? 0x10000000UL : 0UL) |
                               (lay->hasColor ? 0x20000000UL : 0UL);
        if (hasTex && texSurf && texSurf->fpVidMem >= 0x10000UL)
            g_dp2Diag.tci0TexPx0 = *(const DWORD *)texSurf->fpVidMem;
    }
    if ((ctx->tss[1][VAG_TSS_TEXCOORDINDEX] & 0xFFFF0000UL) == 0x00030000UL) {
        ++g_dp2Diag.tci1Hit;
        g_dp2Diag.tci1Ops = (ctx->tss[0][VAG_TSS_COLOROP] & 0xFFUL) |
                            ((ctx->tss[1][VAG_TSS_COLOROP] & 0xFFUL) << 8) |
                            ((ctx->tss[1][VAG_TSS_COLORARG1] & 0xFFUL) << 16) |
                            ((ctx->tss[1][VAG_TSS_COLORARG2] & 0xFFUL) << 24);
        g_dp2Diag.tci1TtfFmt = (ctx->tss[1][VAG_TSS_TEXTURETRANSFORMFLAGS] & 0xFFFFUL) |
                               (((hasTex && texSurf ? texSurf->dxgiFmt : 0UL) & 0xFFUL) << 16);
        if (hasTex && texSurf && texSurf->fpVidMem >= 0x10000UL)
            g_dp2Diag.tci1TexPx0 = *(const DWORD *)texSurf->fpVidMem;
    }
    if (g_dp2Diag.magHit < 3UL) {
        ULONG kind = 0UL, vtxC = 0UL, tpx = 0UL;
        if (lay->hasColor && lay->colorOff + 4UL <= dc->stride && dc->vb) {
            const UCHAR *vp = NULL, *vp1 = NULL, *vp2 = NULL;
            if (VagFetchTriVertices(dc, 0UL, &vp, &vp1, &vp2) && vp) {
                vtxC = *(const DWORD *)(vp + lay->colorOff);
                if (((vtxC >> 16) & 0xFFUL) > 80UL && ((vtxC >> 8) & 0xFFUL) < 16UL && (vtxC & 0xFFUL) > 80UL)
                    kind = 2UL;
            }
        }
        if (!kind && hasTex && texSurf && texSurf->fpVidMem >= 0x10000UL) {
            tpx = *(const DWORD *)texSurf->fpVidMem;
            if (texSurf->bpp == 32UL && ((tpx >> 16) & 0xFFUL) > 160UL &&
                ((tpx >> 8) & 0xFFUL) < 16UL && (tpx & 0xFFUL) > 160UL)
                kind = 1UL;
            else if (texSurf->bpp == 16UL && (tpx & 0xFFFFUL) == 0xF81FUL)
                kind = 1UL;
        }
        if (!kind && ((ctx->rs[VAG_D3DRS_TEXTUREFACTOR] >> 16) & 0xFFUL) > 160UL &&
            ((ctx->rs[VAG_D3DRS_TEXTUREFACTOR] >> 8) & 0xFFUL) < 16UL &&
            (ctx->rs[VAG_D3DRS_TEXTUREFACTOR] & 0xFFUL) > 160UL)
            kind = 3UL;
        if (kind) {
            ++g_dp2Diag.magHit;
            g_dp2Diag.magKind = kind;
            g_dp2Diag.magFmtEnc = hasTex && texSurf
                ? ((texSurf->dxgiFmt & 0xFFFFUL) | ((texSurf->encoding & 0xFFUL) << 16) | ((texSurf->bpp & 0xFFUL) << 24))
                : 0UL;
            g_dp2Diag.magPx0 = tpx;
            g_dp2Diag.magOps = (ctx->tss[0][VAG_TSS_COLOROP] & 0xFFUL) |
                               ((ctx->tss[0][VAG_TSS_COLORARG1] & 0xFFUL) << 8) |
                               ((ctx->tss[0][VAG_TSS_COLORARG2] & 0xFFUL) << 16) |
                               ((ctx->rs[VAG_D3DRS_ALPHABLENDENABLE] ? 1UL : 0UL) << 24);
            g_dp2Diag.magVtxC = vtxC;
            g_dp2Diag.magBlend = (ctx->rs[VAG_D3DRS_SRCBLEND] & 0xFFUL) |
                                 ((ctx->rs[VAG_D3DRS_DESTBLEND] & 0xFFUL) << 8) |
                                 ((ctx->rs[VAG_D3DRS_BLENDOP] & 0xFFUL) << 16) |
                                 ((ctx->rs[28] ? 1UL : 0UL) << 24); /* FOGENABLE */
            g_dp2Diag.magFlags = ctx->fvf;
        }
    }
    if (((ctx->tss[0][VAG_TSS_COLORARG1] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_TFACTOR ||
         (ctx->tss[0][VAG_TSS_COLORARG2] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_TFACTOR) &&
        (ctx->rs[VAG_D3DRS_TEXTUREFACTOR] & 0x00FFFFFFUL) == 0UL)
        ++g_dp2Diag.tfBlackCount;
    if ((ctx->tss[0][VAG_TSS_COLORARG1] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
        (ctx->tss[0][VAG_TSS_COLORARG2] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
        (ctx->tss[1][VAG_TSS_COLORARG1] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR ||
        (ctx->tss[1][VAG_TSS_COLORARG2] & VAG_D3DTA_SELECTMASK) == VAG_D3DTA_SPECULAR)
        ++g_dp2Diag.hasSpecCount;
    {
        DWORD texHandle1 = ctx->tss[1][VAG_TSS_TEXTUREMAP];
        VAG_SURF_ENTRY *texSurf1 = texHandle1 ? FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, texHandle1) : NULL;
        BOOL hasTex1 = (texSurf1 && texSurf1->fpVidMem >= 0x10000UL &&
                        texSurf1->width && texSurf1->height && texSurf1->dxgiFmt) ? TRUE : FALSE;
        DWORD texHandle2 = ctx->tss[2][VAG_TSS_TEXTUREMAP];
        VAG_SURF_ENTRY *texSurf2 = texHandle2 ? FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, texHandle2) : NULL;
        BOOL hasTex2 = (texSurf2 && texSurf2->fpVidMem >= 0x10000UL &&
                        texSurf2->width && texSurf2->height && texSurf2->dxgiFmt) ? TRUE : FALSE;
        ULONGLONG srvId1 = 0, sampId1 = 0;
        useLit = (ctx->rs[VAG_D3DRS_LIGHTING] != 0 && lay->hasNormal && !lay->hasColor &&
                  (ctx->hasMaterial || ctx->hasAnyLight)) ? TRUE : FALSE;
        if (useLit) {
            ULONG li, lmask = 0UL, ltypes = 0UL;
            ++g_dp2Diag.litDraws;
            g_dp2Diag.litAmbArgb = ctx->rs[VAG_D3DRS_AMBIENT];
            if (ctx->hasMaterial) {
                g_dp2Diag.litMatDiff0 = ctx->material.diffuse[0];
                g_dp2Diag.litMatAmb0 = ctx->material.ambient[0];
                g_dp2Diag.litMatEmi0 = ctx->material.emissive[0];
            }
            for (li = 0; li < VAG_MAX_LIGHTS; ++li) {
                if (ctx->lightIdUsed[li] && ctx->lights[li].valid && ctx->lights[li].enabled) {
                    DWORD id = ctx->lightIds[li];
                    lmask |= (1UL << (id < 31UL ? id : 31UL));
                    if (id < 8UL) ltypes |= ((ctx->lights[li].type & 0xFUL) << (id * 4UL));
                    if (!g_dp2Diag.litLt0Diff0) {
                        g_dp2Diag.litLt0Diff0 = ctx->lights[li].diffuse[0];
                        g_dp2Diag.litLt0DirX = ctx->lights[li].direction[0];
                        g_dp2Diag.litLt0PosX = ctx->lights[li].position[0];
                    }
                }
            }
            g_dp2Diag.litLightMask |= lmask;
            if (ltypes) g_dp2Diag.litLightTypes = ltypes;
        }
        useTssPs = (useLit || VagMetalNeedsTssPs(ctx, hasTex, hasTex1, hasTex2)) ? TRUE : FALSE;
        useTfCompact = !useLit && VagMetalTlTextureFactorCompact(ctx, lay, hasTex);
        if (useTfCompact) useTssPs = FALSE;
        func = VagMetalAlphaFuncIndex(ctx);
        if (useTssPs) {
            useTex = hasTex;
            mode = 0UL;
            if (hasTex && (!VagMetalEnsureTexture(ctx, texSurf, &srvId) ||
                           !VagMetalGetSamplerId(ctx, 0UL, &sampId))) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
            if (hasTex1 && ctx->tss[1][VAG_TSS_COLOROP] >= 2UL &&
                ctx->tss[1][VAG_TSS_COLOROP] != VAG_D3DTOP_DISABLE) {
                if (!VagMetalEnsureTexture(ctx, texSurf1, &srvId1) ||
                    !VagMetalGetSamplerId(ctx, 1UL, &sampId1)) {
                    hasTex1 = FALSE;
                } else {
                    wantTex1 = TRUE;
                    ++g_dp2Diag.multiTexDraw;
                }
            } else {
                hasTex1 = FALSE;
            }
            if (wantTex1 && hasTex2 && ctx->tss[2][VAG_TSS_COLOROP] >= 2UL &&
                ctx->tss[2][VAG_TSS_COLOROP] != VAG_D3DTOP_DISABLE) {
                if (!VagMetalEnsureTexture(ctx, texSurf2, &srvId2) ||
                    !VagMetalGetSamplerId(ctx, 2UL, &sampId2)) {
                    hasTex2 = FALSE;
                } else {
                    wantTex2 = TRUE;
                }
            } else {
                hasTex2 = FALSE;
            }
            if (!VagMetalEnsureFfTssPs(ctx, hasTex, hasTex1, hasTex2, func, &psId)) {
                useTssPs = FALSE;
                wantTex1 = FALSE;
                wantTex2 = FALSE;
            } else if (ctx->tss[1][VAG_TSS_COLOROP] == VAG_D3DTOP_ADD) {
                g_dp2Diag.s1AddSig = (ctx->tss[1][VAG_TSS_COLORARG1] & 0xFFUL) |
                                     ((ctx->tss[1][VAG_TSS_COLORARG2] & 0xFFUL) << 8) |
                                     (hasTex1 ? 0x00010000UL : 0UL) |
                                     ((ctx->tss[1][VAG_TSS_TEXCOORDINDEX] & 7UL) << 17) |
                                     ((ctx->rs[137] ? 1UL : 0UL) << 24) |
                                     ((lay->hasColor ? 1UL : 0UL) << 25) |
                                     ((hasTex ? 1UL : 0UL) << 26);
                if (!hasTex1) ++g_dp2Diag.s1AddNoTexCount;
            }
        }
        if (!useTssPs) {
            mode = VagMetalSelectTexMode(ctx, hasTex);
            useTex = (mode != 0UL) && hasTex;
            if (useTex) {
                if (!VagMetalEnsureTexture(ctx, texSurf, &srvId) ||
                    !VagMetalGetSamplerId(ctx, 0UL, &sampId)) {
                    VagNptRingClose(r);
                    ++r->metalTriFallback;
                    return FALSE;
                }
            }
            if (!VagMetalEnsurePs(ctx, mode, func, &psId)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
        }
        if (useTssPs) {
            DWORD tf = ctx->rs[VAG_D3DRS_TEXTUREFACTOR];
            if (!ctx->ffTssCbId) {
                if (!VagNptCmdCreateCbBuffer(r, 80UL, &ctx->ffTssCbId)) {
                    VagNptRingClose(r);
                    ++r->metalTriFallback;
                    return FALSE;
                }
                ctx->ffTssCbValid = FALSE;
            }
            if (!ctx->ffTssCbValid || ctx->ffTssLastTf != tf ||
                ctx->ffTssLastConstants[0] != ctx->tss[0][VAG_TSS_CONSTANT] ||
                ctx->ffTssLastConstants[1] != ctx->tss[1][VAG_TSS_CONSTANT] ||
                ctx->ffTssLastConstants[2] != ctx->tss[2][VAG_TSS_CONSTANT]) {
                ULONG tfCb[20], st;
                tfCb[0] = VagByteToFloatBits((tf >> 16) & 0xFFUL);
                tfCb[1] = VagByteToFloatBits((tf >>  8) & 0xFFUL);
                tfCb[2] = VagByteToFloatBits( tf        & 0xFFUL);
                tfCb[3] = VagByteToFloatBits((tf >> 24) & 0xFFUL);
                tfCb[4] = 0x40000000UL; /* 2.0f */
                tfCb[5] = 0x40800000UL; /* 4.0f */
                tfCb[6] = 0x3F000000UL; /* 0.5f */
                tfCb[7] = 0x3F800000UL; /* 1.0f */
                for (st = 0; st < 3UL; ++st) {
                    DWORD c = ctx->tss[st][VAG_TSS_CONSTANT];
                    tfCb[8 + st * 4] = VagByteToFloatBits((c >> 16) & 255UL);
                    tfCb[9 + st * 4] = VagByteToFloatBits((c >> 8) & 255UL);
                    tfCb[10 + st * 4] = VagByteToFloatBits(c & 255UL);
                    tfCb[11 + st * 4] = VagByteToFloatBits(c >> 24);
                }
                if (!VagNptCmdUpdateCb(r, ctx->ffTssCbId, tfCb, sizeof(tfCb))) {
                    VagNptRingClose(r);
                    ++r->metalTriFallback;
                    return FALSE;
                }
                ctx->ffTssLastTf = tf;
                for (st = 0; st < 3UL; ++st)
                    ctx->ffTssLastConstants[st] = ctx->tss[st][VAG_TSS_CONSTANT];
                ctx->ffTssCbValid = TRUE;
            }
            if (func != 0UL) {
                ref = ctx->rs[VAG_D3DRS_ALPHAREF] & 0xFFUL;
                if (!ctx->ffTssAlphaCbId) {
                    if (!VagNptCmdCreateCbBuffer(r, 32UL, &ctx->ffTssAlphaCbId)) {
                        VagNptRingClose(r);
                        ++r->metalTriFallback;
                        return FALSE;
                    }
                    ctx->ffTssAlphaCbValid = FALSE;
                }
                if (!ctx->ffTssAlphaCbValid || ctx->ffTssLastAlphaRef != ref) {
                    ULONG aCb[8];
                    ZeroBytes(aCb, sizeof(aCb));
                    aCb[0] = VagByteToFloatBits(ref);
                    if (!VagNptCmdUpdateCb(r, ctx->ffTssAlphaCbId, aCb, 32UL)) {
                        VagNptRingClose(r);
                        ++r->metalTriFallback;
                        return FALSE;
                    }
                    ctx->ffTssLastAlphaRef = ref;
                    ctx->ffTssAlphaCbValid = TRUE;
                }
            }
        } else if (func != 0UL) {
            ULONG cbData[4];
            ref = ctx->rs[VAG_D3DRS_ALPHAREF] & 0xFFUL;
            if (!r->psCbId) {
                if (!VagNptCmdCreateCbBuffer(r, 16UL, &r->psCbId)) {
                    VagNptRingClose(r);
                    ++r->metalTriFallback;
                    return FALSE;
                }
                r->psCbValid = FALSE;
            }
            if (!r->psCbValid || r->psCbRef != ref) {
                cbData[0] = VagByteToFloatBits(ref);
                cbData[1] = 0UL;
                cbData[2] = 0UL;
                cbData[3] = 0UL;
                if (!VagNptCmdUpdateCb(r, r->psCbId, cbData, 16UL)) {
                    VagNptRingClose(r);
                    ++r->metalTriFallback;
                    return FALSE;
                }
                r->psCbRef = ref;
                r->psCbValid = TRUE;
            }
        }

        {
            ULONG vpX = lay->xyz ? ctx->vpX : 0UL;
            ULONG vpY = lay->xyz ? ctx->vpY : 0UL;
            ULONG vpW = (lay->xyz && ctx->vpW) ? ctx->vpW : rt->width;
            ULONG vpH = (lay->xyz && ctx->vpH) ? ctx->vpH : rt->height;
            ULONG dsFmt = 0;
            dsvId = VagMetalEnsureDepthStencil(ctx, rt, &dsFmt);
            if (!VagMetalApplyDrawStates(ctx, rt, dsFmt) ||
                !VagMetalBindRt(r, dsvId) ||
                !VagNptCmdRsSetViewport(r, vpX, vpY, vpW, vpH) ||
                !VagNptCmdPsSetShader(r, psId)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
        }
        if (useTex) {
            if (!VagNptCmdPsSetSrv(r, 0UL, 1UL, srvId) ||
                !VagNptCmdPsSetSampler(r, 0UL, 1UL, sampId)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
            r->lastSrvId = srvId;
            r->lastSampId = sampId;
        } else if (r->lastSrvId) {
            if (!VagNptCmdPsSetSrv(r, 0UL, 1UL, 0)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
            r->lastSrvId = 0;
        }
        if (useTssPs) {
            if (hasTex1 && srvId1 && sampId1) {
                (VOID)VagNptCmdPsSetSrv(r, 1UL, 1UL, srvId1);
                (VOID)VagNptCmdPsSetSampler(r, 1UL, 1UL, sampId1);
            }
            if (wantTex2 && srvId2 && sampId2) {
                (VOID)VagNptCmdPsSetSrv(r, 2UL, 1UL, srvId2);
                (VOID)VagNptCmdPsSetSampler(r, 2UL, 1UL, sampId2);
            }
            if (!VagNptCmdPsSetCb(r, 0UL, ctx->ffTssCbId)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
            if (func != 0UL && !VagNptCmdPsSetCb(r, 2UL, ctx->ffTssAlphaCbId)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
        } else if (func != 0UL) {
            if (!VagNptCmdPsSetCb(r, 0UL, r->psCbId)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
        }
    }

    /* GPU fixed-function XYZ path: WVP in cb0 + cached VB/IB + DrawIndexed.
     * Matches the exact CPU fallback semantics (VagMetalConvertVertex +
     * VagTr_ProjectXyz + kVagPsBlobs), including curVsFuncHandle!=0 draws
     * with NULL PS (e.g. 3DMark06 VS Simple/Complex secondary pass). */
    if (!lay->xyz) {
        ++g_ffSkip[1];
        if (!g_ffSkip[5]) { g_ffSkip[5] = (dc->stride << 16) | (dc->primType << 8) | (lay->posBytes & 0xFFUL); g_ffSkip[6] = ctx->fvf; g_ffSkip[7] = ctx->curVsDeclHandle; }
    } else if (dc->primType != 4UL && dc->primType != 5UL) {
        ++g_ffSkip[2];
    } else if (dc->stride < 12UL || dc->stride > 256UL) {
        ++g_ffSkip[3];
    } else {
        ULONGLONG ffVsId = 0, ffIlId = 0;
        BOOL vsOk, useLitVs = FALSE, needTexXf = FALSE;
        if (ctx->curVsFuncHandle) ++g_ffSkip[0];
        useLitVs = (useTssPs && (useLit || wantTex2 ||
                    (ctx->tss[0][VAG_TSS_TEXCOORDINDEX] & 0xFFFF0000UL) ||
                    (ctx->tss[1][VAG_TSS_TEXCOORDINDEX] & 0xFFFF0000UL) ||
                    (ctx->tss[2][VAG_TSS_TEXCOORDINDEX] & 0xFFFF0000UL) ||
                    ctx->tss[0][VAG_TSS_TEXTURETRANSFORMFLAGS] ||
                    ctx->tss[1][VAG_TSS_TEXTURETRANSFORMFLAGS] ||
                    ctx->tss[2][VAG_TSS_TEXTURETRANSFORMFLAGS])) ? TRUE : FALSE;
        vsOk = useLitVs
            ? VagMetalEnsureFfTssLitVs(ctx, lay, dc->stride, wantTex1, wantTex2, useLit,
                                       &ffVsId, &ffIlId, &needTexXf)
            : (useTssPs
                ? VagMetalEnsureFfTssVs(ctx, lay, dc->stride, wantTex1, &ffVsId, &ffIlId)
                : VagMetalEnsureFfCompactVs(ctx, lay, dc->stride, &ffVsId, &ffIlId));
        if (vsOk) {
            DWORD wvpCb[16];
            BOOL needWvp = !ctx->ffVsCbValid;
            BOOL ringDead = FALSE;
            BOOL usedCached = FALSE;
            ULONG maxTrisBatch = (49152UL / (dc->stride * 3UL));
            if (!maxTrisBatch) maxTrisBatch = 1UL;
            if (maxTrisBatch > 512UL) maxTrisBatch = 512UL;
            if (VagTr_FillWvpCb0(&ctx->transforms, wvpCb,
                    ctx->vpW ? ctx->vpW : rt->width,
                    ctx->vpH ? ctx->vpH : rt->height)) {
                if (!needWvp) {
                    ULONG wi;
                    for (wi = 0; wi < 16UL; ++wi) {
                        if (wvpCb[wi] != ctx->ffVsLastWvp[wi]) { needWvp = TRUE; break; }
                    }
                }
                if (needWvp) {
                    if (!VagNptCmdUpdateCb(r, ctx->ffVsCbId, wvpCb, sizeof(wvpCb))) {
                        VagNptRingClose(r);
                        ++r->metalTriFallback;
                        return FALSE;
                    }
                    CopyBytesDD(ctx->ffVsLastWvp, wvpCb, sizeof(wvpCb));
                    ctx->ffVsCbValid = TRUE;
                }
                if (useLitVs) {
                    if (!ctx->ffLitCbValid) {
                        DWORD litCb[18 * 4];
                        if (VagTr_FillFfLitCb1(&ctx->transforms,
                                               ctx->hasMaterial ? &ctx->material : NULL,
                                               ctx->lights, VAG_MAX_LIGHTS,
                                               ctx->rs[VAG_D3DRS_AMBIENT], litCb) &&
                            VagNptCmdUpdateCb(r, ctx->ffLitCbId, litCb, sizeof(litCb))) {
                            ctx->ffLitCbValid = TRUE;
                        }
                    }
                    (VOID)VagNptCmdVsSetCb(r, 1UL, ctx->ffLitCbId);
                    if (needTexXf) {
                        if (!ctx->ffTexXfCbValid) {
                            DWORD xfCb[12 * 4];
                            if (VagTr_FillFfTexXfCb2(ctx->texXforms, ctx->texXformValid, xfCb) &&
                                VagNptCmdUpdateCb(r, ctx->ffTexXfCbId, xfCb, sizeof(xfCb))) {
                                ctx->ffTexXfCbValid = TRUE;
                            }
                        }
                        (VOID)VagNptCmdVsSetCb(r, 2UL, ctx->ffTexXfCbId);
                    }
                }
                if (!VagNptCmdIaSetIl(r, ffIlId) ||
                    !VagNptCmdVsSetShader(r, ffVsId) ||
                    !VagNptCmdVsSetCb(r, 0UL, ctx->ffVsCbId)) {
                    VagNptRingClose(r);
                    ++r->metalTriFallback;
                    return FALSE;
                }
                if (!VagMetalSubmitGpuGeometry(ctx, dc, maxTrisBatch, &ringDead, &usedCached)) {
                    if (ringDead) VagNptRingClose(r);
                    ++r->metalTriFallback;
                    return FALSE;
                }
                if (usedCached) ++g_perf2.ffGpuCached;
                else ++g_perf2.ffGpuStream;
                VagMetalMarkRtWritten(r, rt);
                ++r->metalTriOk;
                return TRUE;
            } else {
                ++g_ffSkip[4];
            }
        } else {
            ++g_ffSkip[4];
        }
    }

    {
    ULONGLONG tlVs=r->vsId,tlIl=r->ilId;
    if (useTssPs && (ctx->legacyBlendMode ||
        (!wantTex1 && !wantTex2 && !lay->hasSpecular &&
         (ctx->tss[0][VAG_TSS_TEXCOORDINDEX] & 7UL) == 0UL)) &&
        !VagMetalEnsureTlTssVs(ctx,&tlVs,&tlIl)) return FALSE;
    if (!VagNptCmdIaSetIl(r, tlIl) ||
        !VagNptCmdIaSetVb(r, 0UL, r->vbId, (ULONG)sizeof(VAG_VTX4), 0UL) ||
        !VagNptCmdIaSetTopology(r, VAG_D3D11_PRIMITIVE_TRIANGLELIST) ||
        !VagNptCmdVsSetShader(r, tlVs)) {
        VagNptRingClose(r);
        ++r->metalTriFallback;
        return FALSE;
    }
    }
    ++g_perf2.ffFallbackCpu;

    {
        ULONG needBytes = (dc->primCount < VAG_METAL_TRIS_PER_BATCH ? dc->primCount : VAG_METAL_TRIS_PER_BATCH)
                          * 3UL * (ULONG)sizeof(VAG_VTX4);
        VAG_VTX4 *verts;
        if (dc->stride < 3UL * sizeof(DWORD)) return FALSE;
        verts = (VAG_VTX4 *)VagEnsureScratch(&ctx->ffVertsBuf, &ctx->ffVertsCap, needBytes, 'fFmV');
        if (!verts) return FALSE;
        while (done < dc->primCount) {
            ULONG batch = dc->primCount - done;
            ULONG i, vcount, bytes;

            if (batch > VAG_METAL_TRIS_PER_BATCH) batch = VAG_METAL_TRIS_PER_BATCH;
            vcount = batch * 3UL;
            for (i = 0; i < batch; ++i) {
                const UCHAR *p0, *p1, *p2;
                if (!VagFetchTriVertices(dc, done + i, &p0, &p1, &p2)) {
                    VagNptRingClose(r);
                    ++r->metalTriFallback;
                    return FALSE;
                }
                VagMetalConvertVertex(&verts[i * 3UL + 0UL], lay, p0, rt->width, rt->height);
                VagMetalConvertVertex(&verts[i * 3UL + 1UL], lay, p1, rt->width, rt->height);
                VagMetalConvertVertex(&verts[i * 3UL + 2UL], lay, p2, rt->width, rt->height);
            }
            if (useTfCompact) {
                DWORD tf = ctx->rs[VAG_D3DRS_TEXTUREFACTOR];
                DWORD red = VagByteToFloatBits((tf >> 16) & 255UL);
                DWORD green = VagByteToFloatBits((tf >> 8) & 255UL);
                DWORD blue = VagByteToFloatBits(tf & 255UL);
                DWORD alpha = VagByteToFloatBits(tf >> 24);
                ULONG j;
                for (j = 0; j < vcount; ++j) {
                    verts[j].r = red; verts[j].g = green;
                    verts[j].b = blue; verts[j].a = alpha;
                }
            }
            if (lay->xyz && !VagTr_ProjectXyz(&ctx->transforms, (UCHAR *)verts,
                                               sizeof(VAG_VTX4), vcount,
                                               ctx->vpW ? ctx->vpW : rt->width,
                                               ctx->vpH ? ctx->vpH : rt->height)) {
                return FALSE;
            }
            bytes = vcount * (ULONG)sizeof(VAG_VTX4);
            if (!VagNptCmdUpdateBuffer(r, r->vbId, 0UL, (const VOID *)verts, bytes) ||
                !VagNptCmdDraw(r, vcount, 0UL)) {
                VagNptRingClose(r);
                ++r->metalTriFallback;
                return FALSE;
            }
            ++g_perf2.ffBatches;
            g_perf2.ffBytes += (ULONGLONG)bytes;
            ++r->pendingDraws;
            ++r->pendingFfDraws;
            {
                BOOL decoupleFf = (g_optFlags & VAG_OPT_DECOUPLE_FF) != 0;
                BOOL bigCap = (g_optFlags & VAG_OPT_BIG_SYNC_CAP) != 0;
                ULONG globLim = bigCap ? 8192UL : 2048UL;
                ULONG byteLim = bigCap ? (64UL * 1024UL * 1024UL) : (decoupleFf ? (16UL * 1024UL * 1024UL) : (8UL * 1024UL * 1024UL));
                BOOL hitOwn = decoupleFf ? (r->pendingFfDraws >= 256UL) : (r->pendingDraws >= 256UL);
                BOOL hitGlob = decoupleFf && (r->pendingDraws >= globLim);
                BOOL hitBytes = r->pendingBytes >= byteLim;
                if (hitOwn || hitGlob || hitBytes) {
                    if (hitOwn) ++g_cacheStats.ffSyncOwn;
                    if (hitGlob) ++g_cacheStats.ffSyncGlobal;
                    if (hitBytes) ++g_cacheStats.ffSyncBytes;
                    if (!VagNptCmdSyncGpu(r)) {
                        r->pendingDraws = 0;
                        r->pendingSwvpDraws = 0;
                        r->pendingFfDraws = 0;
                        r->pendingBytes = 0;
                        (VOID)VagNptCmdFlush(r);
                        (VOID)VagNptRingFlushWait(r, 500000UL);
                    } else {
                        ++g_perf2.syncFf;
                    }
                } else if (((decoupleFf ? r->pendingFfDraws : r->pendingDraws) & 63UL) == 0UL) {
                    (VOID)VagNptCmdFlush(r);
                }
            }
            done += batch;
        }
    }
    VagMetalMarkRtWritten(r, rt);
    ++r->metalTriOk;
    return TRUE;
}
#endif

/* A GPU copy into a sampling texture leaves the CPU backing stale. */
static BOOL VagSyncRtForCpu(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt, BOOL write,
                           VAG_TRANSFER_KIND kind)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    PUCHAR base = VagRtCpuPtr(rt);
    ULONG pi = VAG_NPT_RT_POOL;
    BOOL ok;
    if (!base || !r->open) return TRUE;
    if (!(r->rtValid && r->rtGen == rt->gen && r->rtHandle == rt->handle &&
          r->rtFpVidMem == (ULONG_PTR)base)) {
        for (pi = 0; pi < VAG_NPT_RT_POOL; ++pi) {
            const VAG_NPT_RT_SLOT *ps = &r->rtPool[pi];
            if (ps->rtValid && ps->rtGen == rt->gen && ps->rtHandle == rt->handle &&
                ps->rtFpVidMem == (ULONG_PTR)base)
                break;
        }
        if (pi == VAG_NPT_RT_POOL) return TRUE;
        VagSwapRtPool(r, pi);
    }
    ok = !r->rtDirty || VagMetalSyncToPtr(ctx, base, rt->pitch, kind);
    if (ok && write) r->rtValid = FALSE;
    if (r->open && pi < VAG_NPT_RT_POOL) VagSwapRtPool(r, pi);
    return ok;
}

static VOID VagPrepareCpuWrite(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt)
{
    (VOID)VagSyncRtForCpu(ctx, rt, TRUE, VAG_READ_FALLBACK);
}

static VOID VagD3D_HandleClear(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                               DWORD color, const RECT *rects, ULONG count)
{
    BOOL metalOk = FALSE;
#if VAG_METAL_CLEAR
    metalOk = VagMetalClear(ctx, rt, color, rects, count);
#endif
    if (!metalOk) {
        VagPrepareCpuWrite(ctx, rt);
        ClearSurfaceColor(rt, color, rects, count);
        if (VagIsR32fCubeFace(rt)) ++rt->version;
    }
}

#if VAG_METAL_CLEAR && VAG_METAL_DRAW
static VAG_VS_DECL_BLOB *VagVsDeclFindMru(VAG_VS_DECL_BLOB *tab, ULONG n, DWORD handle, ULONG *mru)
{
    ULONG i;
    if (!handle) return NULL;
    if (mru && *mru < n && tab[*mru].active && tab[*mru].handle == handle)
        return &tab[*mru];
    for (i = 0; i < n; ++i) {
        if (tab[i].active && tab[i].handle == handle) {
            if (mru) *mru = i;
            return &tab[i];
        }
    }
    return NULL;
}

static VAG_VS_DECL_BLOB *VagVsDeclFind(VAG_VS_DECL_BLOB *tab, ULONG n, DWORD handle)
{
    return VagVsDeclFindMru(tab, n, handle, NULL);
}

/* DX9 commonly leaves dwVertexType zero and binds a declaration even
 * for fixed-function draws. Stride alone cannot identify diffuse or UV. */
static VOID VagFixedDeclLayout(VAG_D3D_CTX *ctx, ULONG stride, VAG_VTX_LAYOUT *lay)
{
    VAG_VS_DECL_BLOB *decl = VagVsDeclFind(ctx->vsDecls, ctx->vsDeclCap,
                                          ctx->curVsDeclHandle);
    VAG_VTX_LAYOUT v;
    ULONG i;
    if (!decl) return;
    ZeroBytes(&v, sizeof(v));
    for (i = 0; i < decl->count; ++i) {
        const VAG_VTXELEM *e = &decl->elems[i];
        if (e->stream || e->method) continue;
        if (!e->offset && e->usage == 0 && !e->usageIndex && e->type == 2) { /* POSITION FLOAT3 */
            v.posBytes = 12;
            v.xyz = TRUE;
        } else if (!e->offset && e->usage == 9 && !e->usageIndex && e->type == 3) { /* POSITIONT */
            v.posBytes = 16;
        } else if (e->usage == 10 && !e->usageIndex && e->type == 4 && e->offset + 4UL <= stride) {
            v.hasColor = TRUE;
            v.colorOff = e->offset;
        } else if (e->usage == 10 && e->usageIndex == 1 && e->type == 4 && e->offset + 4UL <= stride) {
            v.hasSpecular = TRUE;
            v.specOff = e->offset;
        } else if (e->usage == 3 && !e->usageIndex && e->type == 2 && e->offset + 12UL <= stride) {
            v.hasNormal = TRUE;
            v.normalOff = e->offset;
        } else if (e->usage == 5 && e->type == 1 && e->offset + 8UL <= stride && e->usageIndex < 8) {
            v.uvOffs[e->usageIndex] = e->offset;
            v.uvSizes[e->usageIndex] = 8UL;
            if ((ULONG)e->usageIndex + 1UL > v.texCount) v.texCount = (ULONG)e->usageIndex + 1UL;
            if (!e->usageIndex) { v.hasUv = TRUE; v.uvOff = e->offset; }
        }
    }
    if (v.posBytes && v.posBytes <= stride) *lay = v;
}

ULONG g_sm2Diag[8] = {0};
ULONG g_batchDiag[8] = {0};
ULONG g_snap2[12] = {0};

static VOID VagRecordSnap2(VAG_D3D_CTX *ctx, const VAG_DRAW_CALL *dc,
                           ULONG vpX, ULONG vpY, ULONG modeFlag)
{
    const UCHAR *p0 = NULL, *p1 = NULL, *p2 = NULL;
    g_snap2[0] = (vpX & 0xFFFFUL) | ((vpY & 0xFFFFUL) << 16);
    g_snap2[1] = (ctx->rs[VAG_D3DRS_SCISSORTESTENABLE] ? 1UL : 0UL) |
                 (ctx->scissorValid ? 2UL : 0UL);
    g_snap2[2] = ((ULONG)ctx->scissor.left & 0xFFFFUL) |
                 (((ULONG)ctx->scissor.top & 0xFFFFUL) << 16);
    g_snap2[3] = ((ULONG)ctx->scissor.right & 0xFFFFUL) |
                 (((ULONG)ctx->scissor.bottom & 0xFFFFUL) << 16);
    if (dc && dc->stride >= 12UL && VagFetchTriVertices(dc, 0UL, &p0, &p1, &p2) && p0) {
        g_snap2[4] = *(const DWORD *)(p0 + 0);
        g_snap2[5] = *(const DWORD *)(p0 + 4);
        g_snap2[6] = *(const DWORD *)(p0 + 8);
    } else {
        g_snap2[4] = g_snap2[5] = g_snap2[6] = 0UL;
    }
    g_snap2[7] = modeFlag;
    g_snap2[8] = ctx->transforms.combined[0];
    g_snap2[9] = ctx->transforms.combined[5];
    g_snap2[10] = ctx->transforms.combined[12];
    g_snap2[11] = ctx->transforms.combined[13];
    CopyBytesDD(g_snapEx, ctx->transforms.combined, 64UL);
    g_perf.lightingRs = ctx->rs[137]; /* D3DRS_LIGHTING */
    g_perf.scEnRs = ctx->rs[VAG_D3DRS_SCISSORTESTENABLE];
}

static BOOL VagMetalEnsureFfWvpVs(VAG_D3D_CTX *ctx, const VAG_VS_DECL_BLOB *declBlob,
                                  ULONG stride, ULONGLONG *outVsId, ULONGLONG *outIlId)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    static const char *kNames[11] = {
        "POSITION",
        "COLOR", "COLOR",
        "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD",
        "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD"
    };
    static const ULONG kIdx[11] = { 0, 0, 1, 0, 1, 2, 3, 4, 5, 6, 7 };
    USHORT slotMask = 0;
    BOOL hasPos = FALSE, hasPosT = FALSE;
    ULONG slotOff[11], slotFmt[11];
    VAG_NPT_INPUT_ELEM ilElems[11];
    ULONG eIdx, sIdx, nIl = 0, fi, evict;
    PVOID vsDxbc = NULL, sigDxbc = NULL;
    ULONG vsBytes = 0, sigBytes = 0;
    VAG_FF_VS_ENTRY *ent = NULL;

    ZeroBytes(slotOff, sizeof(slotOff));
    ZeroBytes(slotFmt, sizeof(slotFmt));
    for (eIdx = 0; eIdx < declBlob->count && eIdx < VAG_MAX_DECL_ELEMS; ++eIdx) {
        const VAG_VTXELEM *el = &declBlob->elems[eIdx];
        ULONG slot = 0xFFFFFFFFUL, fmt, elemBytes;
        UCHAR ct = 0;
        if (el->usage == 9) { hasPosT = TRUE; return FALSE; }
        if (el->usage == 0 && el->usageIndex == 0) { slot = 0UL; hasPos = TRUE; }
        else if (el->usage == 10 && el->usageIndex < 2) slot = 1UL + el->usageIndex;
        else if (el->usage == 5 && el->usageIndex < 8) slot = 3UL + el->usageIndex;
        else continue;
        if (el->stream != 0 || el->method != 0) return FALSE;
        fmt = VagTr_DeclTypeToDxgi(el->type, &ct);
        if (ct != 0) return FALSE;
        elemBytes = (el->type <= 3) ? (4UL * (1UL + (ULONG)el->type)) : 4UL;
        if (el->offset + elemBytes > stride) return FALSE;
        slotMask |= (USHORT)(1u << slot);
        slotOff[slot] = el->offset;
        slotFmt[slot] = fmt;
    }
    if (!hasPos || hasPosT || !(slotMask & 1u)) return FALSE;

    if (!ctx->ffVsCbId) {
        if (!VagNptCmdCreateCbBuffer(r, 64UL, &ctx->ffVsCbId)) return FALSE;
        ctx->ffVsCbValid = FALSE;
    }
    for (fi = 0; fi < VAG_MAX_FF_VS_CACHE; ++fi) {
        if (ctx->ffVsCache[fi].declHandle == declBlob->handle &&
            ctx->ffVsCache[fi].slotMask == slotMask &&
            ctx->ffVsCache[fi].vsId && ctx->ffVsCache[fi].ilId) {
            *outVsId = ctx->ffVsCache[fi].vsId;
            *outIlId = ctx->ffVsCache[fi].ilId;
            return TRUE;
        }
    }
    if (!VagTr_BuildFfWvpVs(slotMask, &vsDxbc, &vsBytes, &sigDxbc, &sigBytes))
        return FALSE;
    evict = ctx->ffVsNext % VAG_MAX_FF_VS_CACHE;
    ++ctx->ffVsNext;
    ent = &ctx->ffVsCache[evict];
    if (ent->ilId) { VagNptCmdRelease(r, ent->ilId); ent->ilId = 0; }
    if (ent->vsId) { VagNptCmdRelease(r, ent->vsId); ent->vsId = 0; }
    ent->declHandle = 0;
    ent->slotMask = 0;
    if (!VagNptCmdCreateVs(r, (const UCHAR *)vsDxbc, vsBytes, &ent->vsId)) {
        VagTr_Free(vsDxbc);
        VagTr_Free(sigDxbc);
        return FALSE;
    }
    for (sIdx = 0; sIdx < 11UL; ++sIdx) {
        if (!(slotMask & (1u << sIdx))) continue;
        ilElems[nIl].semanticName = kNames[sIdx];
        ilElems[nIl].semanticIndex = kIdx[sIdx];
        ilElems[nIl].format = slotFmt[sIdx];
        ilElems[nIl].inputSlot = 0UL;
        ilElems[nIl].alignedByteOffset = slotOff[sIdx];
        ilElems[nIl].inputSlotClass = 0UL;
        ilElems[nIl].instanceDataStepRate = 0UL;
        ++nIl;
    }
    if (!VagNptCmdCreateIl(r, ilElems, nIl, sigDxbc, sigBytes, &ent->ilId)) {
        VagNptCmdRelease(r, ent->vsId);
        ent->vsId = 0;
        VagTr_Free(vsDxbc);
        VagTr_Free(sigDxbc);
        return FALSE;
    }
    VagTr_Free(vsDxbc);
    VagTr_Free(sigDxbc);
    ent->declHandle = declBlob->handle;
    ent->slotMask = slotMask;
    *outVsId = ent->vsId;
    *outIlId = ent->ilId;
    return TRUE;
}

/* Legacy DP2 stream optimization: preserve exact topology and index order,
 * upload only a validated contiguous source span + original 16-bit indices.
 * No cached app pointers; each draw still uploads its own bytes. */
static LONG VagLegacyGeometryBatch(VAG_D3D_CTX *ctx,const VAG_DRAW_CALL *dc,ULONG done,ULONG batch,ULONG *outBytes)
{
    VAG_NPT_RING *r=&ctx->nptRing;
    ULONG first,elems,base,minIdx,maxIdx,i,vbytes,ibytes=0,expanded=batch*3UL*dc->stride;
    const UCHAR *vb,*ib=NULL;
    BOOL indexed=dc->ib!=NULL;
    if(!dc->legacyVerts || !dc->stride || dc->stride>256UL || dc->baseBytes<0 ||
       ((ULONG)dc->baseBytes%dc->stride) || dc->primType!=4UL) return 0;
    base=(ULONG)dc->baseBytes/dc->stride;
    first=done*3UL;
    elems=batch*3UL;
    if(indexed){
        if(dc->ibStride!=2UL||elems>1536UL)return 0;
        ib=dc->ib+first*2UL;minIdx=0xffffUL;maxIdx=0;
        for(i=0;i<elems;++i){ULONG ix=VagReadIndex(ib,2UL,i);if(ix<minIdx)minIdx=ix;if(ix>maxIdx)maxIdx=ix;}
        ibytes=elems*2UL;
    }else {minIdx=first;maxIdx=first+elems-1UL;}
    if(base>=dc->legacyVerts || maxIdx>=dc->legacyVerts-base || minIdx>maxIdx ||
       (maxIdx-minIdx+1UL)>49152UL/dc->stride || maxIdx+base+1UL>0x7fffffffUL/dc->stride ||
       maxIdx+base >= (dc->vbBytes-dc->vbStart)/dc->stride)return 0;
    vbytes=(maxIdx-minIdx+1UL)*dc->stride;
    if(vbytes+ibytes>expanded || (indexed&&vbytes+ibytes==expanded))return 0;
    vb=dc->vb+(minIdx+base)*dc->stride;
    if(indexed&&!ctx->legacyStreamIbId){
        if(!VagNptCmdCreateBufferPublic(r,3072UL,VAG_D3D11_USAGE_DEFAULT,VAG_D3D11_BIND_INDEX_BUFFER,0UL,&ctx->legacyStreamIbId))return 0;
    }
    /* Caller has already bound TRIANGLELIST and the stream VB. */
    if(!VagNptCmdUpdateBuffer(r,ctx->sm2HwVbId,0UL,vb,vbytes))return -1;
    if(indexed){
        if(!VagNptCmdUpdateBuffer(r,ctx->legacyStreamIbId,0UL,ib,ibytes)||
           !VagNptCmdIaSetIb(r,ctx->legacyStreamIbId,VAG_DXGI_FORMAT_R16_UINT,0UL)||
           !VagNptCmdDrawIndexed(r,elems,0UL,-(LONG)minIdx))return -1;
    }else if(!VagNptCmdDraw(r,elems,0UL))return -1;
    *outBytes=vbytes+ibytes;
    return 1;
}

static BOOL VagMetalSubmitGpuGeometry(VAG_D3D_CTX *ctx, const VAG_DRAW_CALL *dc,
                                      ULONG maxTrisBatch, BOOL *outRingDead,
                                      BOOL *outUsedCached)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    BOOL usedCached = FALSE;
    ULONG done = 0;
    const ULONG maxVertsBatch = maxTrisBatch * 3UL;

    *outRingDead = FALSE;
    if (outUsedCached) *outUsedCached = FALSE;
    if (!dc->userVbBytes && (dc->primType == 4UL || dc->primType == 5UL)) {
        VAG_SURF_ENTRY *vbs = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, ctx->vbHandle);
        ULONG elemCnt = (dc->primType == 4UL)
            ? (dc->primCount * 3UL) : (dc->primCount + 2UL);
        BOOL elemOk = (dc->primType == 4UL)
            ? (dc->primCount <= 0x15555555UL)
            : (dc->primCount <= 0xFFFFFFFDUL);
        if (!vbs) {
            ++g_perf.rejNoVb;
        } else if (!vbs->bufBytes) {
            ++g_perf.rejNoBufBytes;
        } else if (vbs->locked) {
            ++g_perf.rejNoFp;
            ++g_perf2.rejLocked;
        } else if (!dc->ib && !vbs->everUnlocked) {
            /* Non-indexed DrawPrimitiveUP uses d3d9's internal ring VB without
             * per-draw Unlock notifications. Keep it on the streaming path. */
            ++g_perf.rejNoFp;
            ++g_perf2.rejNeverUnlocked;
        } else if (vbs->fpVidMem < 0x10000UL || dc->vb < (const UCHAR *)vbs->fpVidMem) {
            ++g_perf.rejNoFp;
            ++g_perf2.rejBadAddress;
        } else if (elemOk) {
            ULONG_PTR vbRel = (ULONG_PTR)(dc->vb - (const UCHAR *)vbs->fpVidMem);
            ULONGLONG vbId = 0;
            g_perf.vbBufBytesSample = vbs->bufBytes;
            if (!dc->ib) {
                if (vbRel >= vbs->bufBytes || !dc->stride ||
                    elemCnt > (vbs->bufBytes - (ULONG)vbRel) / dc->stride) {
                    ++g_perf.rejVbRange;
                } else if (!VagMetalEnsureBufferRange(ctx, vbs, VAG_D3D11_BIND_VERTEX_BUFFER,
                                                      (ULONG)vbRel, elemCnt * dc->stride, &vbId)) {
                    ++g_perf.rejEnsureVb;
                } else {
                    ULONG bindOff = (ULONG)vbRel;
                    ULONG startV = 0UL;
                    if ((bindOff % dc->stride) == 0UL) {
                        startV = bindOff / dc->stride;
                        bindOff = 0UL;
                    }
                    if (!VagNptCmdIaSetTopology(r, dc->primType) ||
                        !VagNptCmdIaSetVb(r, 0UL, vbId, dc->stride, bindOff) ||
                        !VagNptCmdDraw(r, elemCnt, startV)) {
                        g_sm2Diag[0] = 0x123;
                        VagPerfFirstFail(0x123UL, elemCnt, r->status ? *r->status : 0UL);
                        VagNptRingClose(r);
                        *outRingDead = TRUE;
                        return FALSE;
                    }
                    usedCached = TRUE;
                    ++g_perf.cachedDraw;
                }
            } else if ((dc->ibStride == 2UL || dc->ibStride == 4UL) &&
                       vbRel < vbs->bufBytes) {
                VAG_SURF_ENTRY *ibs = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, ctx->ibHandle);
                if (!ibs || ibs->locked || !ibs->bufBytes || ibs->fpVidMem < 0x10000UL ||
                    dc->ib < (const UCHAR *)ibs->fpVidMem) {
                    ++g_perf.rejNoIb;
                } else {
                    ULONG_PTR ibRel = (ULONG_PTR)(dc->ib - (const UCHAR *)ibs->fpVidMem);
                    ULONGLONG ibId = 0;
                    ULONG bindVbOff = (ULONG)vbRel;
                    LONG baseV = 0L;
                    BOOL baseOk = FALSE;
                    g_perf.ibBufBytesSample = ibs->bufBytes;
                    if ((dc->baseBytes % (LONG)dc->stride) == 0L) {
                        baseV = dc->baseBytes / (LONG)dc->stride;
                        baseOk = TRUE;
                    } else if ((LONG_PTR)vbRel + (LONG_PTR)dc->baseBytes >= 0 &&
                               (ULONG_PTR)((LONG_PTR)vbRel + (LONG_PTR)dc->baseBytes) < vbs->bufBytes) {
                        bindVbOff = (ULONG)((LONG_PTR)vbRel + (LONG_PTR)dc->baseBytes);
                        baseV = 0L;
                        baseOk = TRUE;
                    }
                    if (!baseOk) {
                        ++g_perf.rejBase;
                    } else if (ibRel >= ibs->bufBytes ||
                               elemCnt > (ibs->bufBytes - (ULONG)ibRel) / dc->ibStride) {
                        ++g_perf.rejIbRange;
                    } else {
                        ULONG vbSliceOff = 0, vbSliceLen = 0;
                        if ((vbs->caps2 & 0x00000004UL) && elemCnt <= 8192UL) {
                            ULONG ii, minIdx = 0xFFFFFFFFUL, maxIdx = 0UL;
                            for (ii = 0; ii < elemCnt; ++ii) {
                                ULONG idxVal = VagReadIndex(dc->ib, dc->ibStride, ii);
                                if (idxVal < minIdx) minIdx = idxVal;
                                if (idxVal > maxIdx) maxIdx = idxVal;
                            }
                            if (minIdx <= maxIdx && maxIdx < 0x00FFFFFFUL) {
                                LONG_PTR sOff = (LONG_PTR)bindVbOff +
                                    ((LONG_PTR)baseV + (LONG_PTR)minIdx) * (LONG_PTR)dc->stride;
                                ULONG spanVerts = maxIdx - minIdx + 1UL;
                                if (sOff >= 0 && (ULONG_PTR)sOff < vbs->bufBytes &&
                                    spanVerts <= (vbs->bufBytes - (ULONG)sOff) / dc->stride) {
                                    ULONG spanBytes = spanVerts * dc->stride;
                                    if (spanBytes <= 65536UL) {
                                        vbSliceOff = (ULONG)sOff;
                                        vbSliceLen = spanBytes;
                                    }
                                }
                            }
                        }
                        if (!VagMetalEnsureBufferRange(ctx, vbs, VAG_D3D11_BIND_VERTEX_BUFFER,
                                                       vbSliceOff, vbSliceLen, &vbId)) {
                            ++g_perf.rejEnsureVb;
                        } else if (!VagMetalEnsureBufferRange(ctx, ibs, VAG_D3D11_BIND_INDEX_BUFFER,
                                                              (ULONG)ibRel, elemCnt * dc->ibStride, &ibId)) {
                            ++g_perf.rejEnsureIb;
                        } else {
                            ULONG dxgiIdx = (dc->ibStride == 2UL)
                                ? VAG_DXGI_FORMAT_R16_UINT : VAG_DXGI_FORMAT_R32_UINT;
                            if (!VagNptCmdIaSetTopology(r, dc->primType) ||
                                !VagNptCmdIaSetVb(r, 0UL, vbId, dc->stride, bindVbOff) ||
                                !VagNptCmdIaSetIb(r, ibId, dxgiIdx, (ULONG)ibRel) ||
                                !VagNptCmdDrawIndexed(r, elemCnt, 0UL, baseV)) {
                                g_sm2Diag[0] = 0x124;
                                VagPerfFirstFail(0x124UL, elemCnt, r->status ? *r->status : 0UL);
                                VagNptRingClose(r);
                                *outRingDead = TRUE;
                                return FALSE;
                            }
                            usedCached = TRUE;
                            ++g_perf.cachedIndexed;
                        }
                    }
                }
            }
        }
    } else {
        ++g_perf.rejNotListStrip;
    }
    if (!usedCached && !r->open) {
        g_sm2Diag[0] = 0x128;
        VagPerfFirstFail(0x128UL, 0UL, 0UL);
        *outRingDead = TRUE;
        return FALSE;
    }
    if (!usedCached) {
        UCHAR *rawTri = VagEnsureScratch(&ctx->streamRawBuf, &ctx->streamRawCap,
                                         maxVertsBatch * dc->stride, 'hTmV');
        if (!rawTri) return FALSE;
        ++g_perf.streamDraw;
        if (!VagNptCmdIaSetTopology(r, VAG_D3D11_PRIMITIVE_TRIANGLELIST) ||
            !VagNptCmdIaSetVb(r, 0UL, ctx->sm2HwVbId, dc->stride, 0UL)) {
            g_sm2Diag[0] = 0x125;
            VagNptRingClose(r);
            *outRingDead = TRUE;
            return FALSE;
        }
        while (done < dc->primCount) {
            ULONG batchTris = dc->primCount - done;
            ULONG t, vCount, fastBytes=0;
            LONG fast=0;
            if (batchTris > maxTrisBatch) batchTris = maxTrisBatch;
            vCount = batchTris * 3UL;
            if(dc->legacyVerts && (g_optFlags & VAG_OPT_LEGACY_STREAM))
                fast=VagLegacyGeometryBatch(ctx,dc,done,batchTris,&fastBytes);
            if(fast<0){VagNptRingClose(r);*outRingDead=TRUE;return FALSE;}
            if(!fast)for (t = 0; t < batchTris; ++t) {
                const UCHAR *p0, *p1, *p2;
                if (!VagFetchTriVertices(dc, done + t, &p0, &p1, &p2)) {
                    vCount = t * 3UL;
                    break;
                }
                CopyBytesDD(rawTri + (t * 3UL + 0UL) * dc->stride, p0, dc->stride);
                CopyBytesDD(rawTri + (t * 3UL + 1UL) * dc->stride, p1, dc->stride);
                CopyBytesDD(rawTri + (t * 3UL + 2UL) * dc->stride, p2, dc->stride);
            }
            if (vCount) {
                ULONG upBytes = fast?fastBytes:vCount * dc->stride;
                ++g_perf.streamUpload;
                g_perf.streamUploadKiB += (upBytes + 1023UL) >> 10;
                if (!fast && (!VagNptCmdUpdateBuffer(r, ctx->sm2HwVbId, 0UL, rawTri, upBytes) ||
                    !VagNptCmdDraw(r, vCount, 0UL))) {
                    g_sm2Diag[0] = 0x126;
                    VagNptRingClose(r);
                    *outRingDead = TRUE;
                    return FALSE;
                }
                ++g_perf2.streamBatches;
                g_perf2.streamBytes += (ULONGLONG)upBytes;
                ++r->pendingDraws;
                {
                    ULONG sDrawLim = (g_optFlags & VAG_OPT_BIG_SYNC_CAP) ? 8192UL : 2048UL;
                    ULONG sByteLim = (g_optFlags & VAG_OPT_BIG_SYNC_CAP) ? (64UL * 1024UL * 1024UL) : (16UL * 1024UL * 1024UL);
                    if (r->pendingDraws >= sDrawLim || r->pendingBytes >= sByteLim) {
                        if (!VagNptCmdSyncGpu(r)) {
                            r->pendingDraws = 0;
                            r->pendingSwvpDraws = 0;
                            r->pendingFfDraws = 0;
                            r->pendingBytes = 0;
                            (VOID)VagNptCmdFlush(r);
                            (VOID)VagNptRingFlushWait(r, 500000UL);
                        } else {
                            ++g_perf2.syncStream;
                        }
                    } else if ((r->pendingDraws & 63UL) == 0UL) {
                        (VOID)VagNptCmdFlush(r);
                    }
                }
            }
            done += batchTris;
        }
    } else {
        ULONG drawLim = (g_optFlags & VAG_OPT_BIG_SYNC_CAP) ? 8192UL : 2048UL;
        ULONG byteLim = (g_optFlags & VAG_OPT_BIG_SYNC_CAP) ? (64UL * 1024UL * 1024UL) : (16UL * 1024UL * 1024UL);
        ++r->pendingDraws;
        if (r->pendingDraws >= drawLim || r->pendingBytes >= byteLim) {
            if (!VagNptCmdSyncGpu(r)) {
                r->pendingDraws = 0;
                r->pendingSwvpDraws = 0;
                r->pendingFfDraws = 0;
                r->pendingBytes = 0;
                (VOID)VagNptCmdFlush(r);
                (VOID)VagNptRingFlushWait(r, 500000UL);
            } else {
                ++g_perf2.syncCached;
            }
        } else if ((r->pendingDraws & 255UL) == 0UL) {
            (VOID)VagNptCmdFlush(r);
        } else if ((g_optFlags & VAG_OPT_PUBLISH_AGGR) && (r->pendingDraws & 63UL) == 0UL) {
            (VOID)VagNptRingPublish(r);
        }
    }
    if (outUsedCached) *outUsedCached = usedCached;
    return TRUE;
}

static BOOL VagMetalEnsureSm2Pipeline(VAG_D3D_CTX *ctx)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    static const char *kNames[11] = {
        "POSITION",
        "COLOR", "COLOR",
        "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD",
        "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD"
    };
    static const ULONG kIdx[11] = { 0, 0, 1, 0, 1, 2, 3, 4, 5, 6, 7 };
    VAG_NPT_INPUT_ELEM elems[11];
    PVOID vsDxbc = NULL, sigDxbc = NULL;
    ULONG vsBytes = 0, sigBytes = 0, i;

    if (!VagMetalEnsurePipeline(ctx)) { g_sm2Diag[6] = 1; return FALSE; }
    if (ctx->sm2VsId && ctx->sm2IlId && ctx->sm2VbId &&
        ctx->sm2VsCb1Id && ctx->sm2PsCb1Id &&
        ctx->sm2VsCb2Id && ctx->sm2PsCb2Id && ctx->sm2HwVbId) return TRUE;

    if (!ctx->sm2VbId) {
        if (!VagNptCmdCreateBufferPublic(r, 65536UL, VAG_D3D11_USAGE_DEFAULT,
                                         VAG_D3D11_BIND_VERTEX_BUFFER, 0UL,
                                         &ctx->sm2VbId)) {
            g_sm2Diag[6] = 2;
            return FALSE;
        }
    }
    if (!ctx->sm2VsCb1Id) {
        if (!VagNptCmdCreateCbBuffer(r, 20UL * 16UL, &ctx->sm2VsCb1Id)) {
            g_sm2Diag[6] = 9;
            return FALSE;
        }
        ctx->vsConstIBDirty = TRUE;
    }
    if (!ctx->sm2PsCb1Id) {
        if (!VagNptCmdCreateCbBuffer(r, 20UL * 16UL, &ctx->sm2PsCb1Id)) {
            g_sm2Diag[6] = 10;
            return FALSE;
        }
        ctx->psConstIBDirty = TRUE;
    }
    if (!ctx->sm2VsCb2Id) {
        if (!VagNptCmdCreateCbBuffer(r, 8UL * 16UL, &ctx->sm2VsCb2Id)) {
            g_sm2Diag[6] = 11;
            return FALSE;
        }
    }
    if (!ctx->sm2PsCb2Id) {
        if (!VagNptCmdCreateCbBuffer(r, 8UL * 16UL, &ctx->sm2PsCb2Id)) {
            g_sm2Diag[6] = 12;
            return FALSE;
        }
        ctx->psMiscDirty = TRUE;
    }
    if (!ctx->sm2HwVbId) {
        ULONG hwVbBytes = 64UL * 3UL * 256UL; /* 64 tris * MaxStreamStride */
        if (!VagNptCmdCreateBufferPublic(r, hwVbBytes,
                                         VAG_D3D11_USAGE_DEFAULT,
                                         VAG_D3D11_BIND_VERTEX_BUFFER,
                                         0UL,
                                         &ctx->sm2HwVbId)) {
            g_sm2Diag[6] = 5;
            return FALSE;
        }
    }
    if (!ctx->sm2VsId || !ctx->sm2IlId) {
        if (!VagTr_BuildPassthroughVs(0xFFFF, &vsDxbc, &vsBytes, &sigDxbc, &sigBytes)) {
            g_sm2Diag[6] = 6;
            return FALSE;
        }
        g_sm2Diag[7] = vsBytes;
        if (!ctx->sm2VsId) {
            if (!VagNptCmdCreateVs(r, (const UCHAR *)vsDxbc, vsBytes, &ctx->sm2VsId)) {
                g_sm2Diag[6] = 7;
                VagTr_Free(vsDxbc);
                VagTr_Free(sigDxbc);
                return FALSE;
            }
        }
        if (!ctx->sm2IlId) {
            for (i = 0; i < 11UL; ++i) {
                elems[i].semanticName = kNames[i];
                elems[i].semanticIndex = kIdx[i];
                elems[i].format = VAG_DXGI_FORMAT_R32G32B32A32_FLOAT;
                elems[i].inputSlot = 0UL;
                elems[i].alignedByteOffset = i * 16UL;
                elems[i].inputSlotClass = 0UL;
                elems[i].instanceDataStepRate = 0UL;
            }
            if (!VagNptCmdCreateIl(r, elems, 11UL, sigDxbc, sigBytes, &ctx->sm2IlId)) {
                g_sm2Diag[6] = 8;
                VagTr_Free(vsDxbc);
                VagTr_Free(sigDxbc);
                return FALSE;
            }
        }
        VagTr_Free(vsDxbc);
        VagTr_Free(sigDxbc);
    }
    return TRUE;
}

static VOID VagRecordBatchDiag(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                               const VAG_DRAW_CALL *dc,
                               const VAG_VS_DECL_BLOB *declBlob,
                               const VAG_SHADER_BLOB *psBlob,
                               BOOL enteredHwvp, BOOL vsBlobOk)
{
    ULONG si, sm = 0, dt = 0, du = 0;
    for (si = 0; si < declBlob->count && si < VAG_MAX_DECL_ELEMS; ++si) {
        if (declBlob->elems[si].stream < 16) sm |= (1UL << declBlob->elems[si].stream);
        if (si < 4UL) {
            dt |= ((ULONG)(declBlob->elems[si].type & 0xFF)) << (si * 8UL);
            du |= ((ULONG)(declBlob->elems[si].usage & 0xFF)) << (si * 8UL);
        }
    }
    g_batchDiag[0] = dc->primCount;
    g_batchDiag[1] = dc->stride;
    g_batchDiag[2] = declBlob->count | (sm << 16);
    g_batchDiag[3] = dt;
    g_batchDiag[4] = du;
    g_batchDiag[5] = (psBlob->usesTexMask & 0x0FFFUL) |
                     ((ctx->curVsFuncHandle ? 1UL : 0UL) << 12) |
                     ((enteredHwvp ? 1UL : 0UL) << 13) |
                     ((vsBlobOk ? 1UL : 0UL) << 14) |
                     ((dc->stride <= 256UL ? 1UL : 0UL) << 15) |
                     ((ctx->rs[VAG_D3DRS_ALPHABLENDENABLE] ? 1UL : 0UL) << 16) |
                     ((ctx->rs[VAG_D3DRS_CULLMODE] & 0xFUL) << 20) |
                     ((ctx->rs[7] ? 1UL : 0UL) << 24);
    g_batchDiag[6] = rt->width | (rt->height << 16);
    g_batchDiag[7] = (ctx->vpW & 0xFFFFUL) | ((ctx->vpH & 0xFFFFUL) << 16);
}

static ULONG VagFloatCbSlot(ULONG registers)
{
    ULONG slot = 0;
    while (slot < VAG_FLOAT_CB_FULL && g_floatCbRegisters[slot] < registers)
        ++slot;
    return slot;
}

static BOOL VagPrepareFloatCb(VAG_NPT_RING *r, VAG_FLOAT_CBS *cbs, const VOID *data,
                              ULONG used, ULONG capacity, VAG_TRANSFER_KIND kind,
                              ULONGLONG *outId)
{
    ULONG slot, bytes, bit;
    *outId = 0;
    if (!used) return TRUE;
    if (used > capacity) return FALSE;
    slot = VagFloatCbSlot(used);
    bytes = (slot == VAG_FLOAT_CB_FULL ? capacity : g_floatCbRegisters[slot]) * 16UL;
    bit = 1UL << slot;
    if (!cbs->ids[slot] && !VagNptCmdCreateCbBuffer(r, bytes, &cbs->ids[slot]))
        return FALSE;
    if (!(cbs->validMask & bit)) {
        if (!VagNptCmdUpdateCb(r, cbs->ids[slot], data, bytes)) return FALSE;
        ++g_transfers[kind].count;
        g_transfers[kind].bytes += bytes;
        cbs->validMask |= bit;
    }
    *outId = cbs->ids[slot];
    return TRUE;
}

static BOOL VagMetalDrawSm2Ps(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                              const VAG_DRAW_CALL *dc)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    VAG_SHADER_BLOB *psBlob = NULL;
    VAG_VS_DECL_BLOB *declBlob;
    VAG_TR_ELEM trElems[VAG_MAX_DECL_ELEMS];
    UCHAR *convBuf;
    UCHAR *rawTri;
    ULONG elemCount, i, vpX, vpY, vpW, vpH, done = 0;
    ULONG boundTexMask = 0, texDimMask = 0;
    ULONG alphaFunc = 8UL;
    ULONG fp16RtMask = VagIsFp16Dxgi(rt->dxgiFmt) ? 1UL : 0UL;
    ULONG opaqueTexMask = 0UL;
    ULONG clipPlaneMask = ctx->rs[VAG_D3DRS_CLIPPLANEENABLE] & 0x3FUL;
    ULONG curVsUsesTex = 0UL;
    ULONG swvpBatchTris;
    ULONGLONG psFloatCb, vsFloatCb;
    ULONGLONG curPsId = 0, curVsId = 0, curIlId = 0;
    ULONG curPsUsesTex = 0, curPsMaxConst = 0, curVsMaxConst = 0;
    USHORT curPsInMask = 0;
    BOOL useVarCache = (g_optFlags & VAG_OPT_SHADER_CACHE) != 0;
    const ULONG maxTrisBatch = 64UL;
    const ULONG maxVertsBatch = maxTrisBatch * 3UL;
    const ULONG maxSwvpTrisBatch = 120UL; /* 120*3*176 = 63,360 <= 65,536 */
    BOOL vsBlobOk = FALSE;
    VAG_VS_DECL_BLOB fvfDecl;

    g_sm2Diag[0] = 1;
    g_sm2Diag[1] = ctx->curPsHandle;
    g_sm2Diag[2] = ctx->curVsFuncHandle;
    g_sm2Diag[3] = ctx->curVsDeclHandle;
    g_sm2Diag[4] = dc ? dc->primCount : 0;
    g_sm2Diag[5] = dc ? dc->stride : 0;
    g_sm2Diag[6] = 0;
    g_sm2Diag[7] = 0;

    if (!rt) { g_sm2Diag[0] = 0x111; return FALSE; }
    if (!dc || !dc->vb || !dc->primCount || !dc->stride) { g_sm2Diag[0] = 0x112; return FALSE; }
    if (rt->bpp != 32 && rt->bpp != 16 && rt->bpp != 64 && rt->bpp != 128) { g_sm2Diag[0] = 0x113; return FALSE; }
    if (!VagRtCpuPtr(rt)) {
        ++g_detail.badPtr;
        g_detail.rawLow = rt->fpVidMem < 0x10000UL ? (ULONG)rt->fpVidMem : 0xffffUL;
        g_detail.handle = rt->handle;
        g_detail.caps = rt->ddsCaps;
        g_detail.w = rt->width;
        g_detail.h = rt->height;
        g_detail.pitch = (ULONG)rt->pitch;
        g_detail.mapping = rt->pdev ? 1UL : 0UL;
        g_sm2Diag[0] = 0x114;
        return FALSE;
    }
    if (!rt->width || !rt->height || rt->pitch < (LONG)(rt->width * (rt->bpp / 8UL))) {
        g_sm2Diag[0] = 0x115;
        return FALSE;
    }
    if (dc->primType != 4UL && dc->primType != 5UL && dc->primType != 6UL) {
        g_sm2Diag[0] = 0x102;
        return FALSE;
    }
    {
        static const UINT kSynPsColor[] = {
            0xFFFF0200U,
            0x0200001FU, 0x80000000U, 0x900F0000U,
            0x02000001U, 0x800F0800U, 0x90E40000U,
            0x0000FFFFU
        };
        static const UINT kSynPsMod[] = {
            0xFFFF0200U,
            0x0200001FU, 0x80000000U, 0x900F0000U,
            0x0200001FU, 0x80000000U, 0xB0030000U,
            0x0200001FU, 0x90000000U, 0xA00F0800U,
            0x03000042U, 0x800F0000U, 0xB0E40000U, 0xA0E40800U,
            0x03000005U, 0x800F0000U, 0x80E40000U, 0x90E40000U,
            0x02000001U, 0x800F0800U, 0x80E40000U,
            0x0000FFFFU
        };
        static const UINT kSynPsTex[] = {
            0xFFFF0200U,
            0x0200001FU, 0x80000000U, 0xB0030000U,
            0x0200001FU, 0x90000000U, 0xA00F0800U,
            0x03000042U, 0x800F0000U, 0xB0E40000U, 0xA0E40800U,
            0x02000001U, 0x800F0800U, 0x80E40000U,
            0x0000FFFFU
        };
        if (ctx->curPsHandle) {
            psBlob = VagShaderFindMru(ctx->psShaders, VAG_MAX_SHADERS, ctx->curPsHandle, FALSE,
                                      &ctx->lastPsBlobIdx);
        } else if (ctx->curVsFuncHandle) {
            DWORD th0 = ctx->tss[0][VAG_TSS_TEXTUREMAP];
            VAG_SURF_ENTRY *ts0 = th0 ? FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, th0) : NULL;
            BOOL hasTex0 = (ts0 && ts0->fpVidMem >= 0x10000UL && ts0->width && ts0->height && ts0->dxgiFmt) ? TRUE : FALSE;
            ULONG smode = VagMetalSelectTexMode(ctx, hasTex0);
            if (smode > 2UL) smode = 0UL;
            psBlob = &ctx->synPsBlobs[smode];
            if (!psBlob->tokens) {
                psBlob->active = TRUE;
                psBlob->handle = 0xFFFFFF00UL | smode;
                psBlob->gen = 1UL;
                if (smode == 0UL) {
                    psBlob->tokens = (UINT *)kSynPsColor;
                    psBlob->codeBytes = sizeof(kSynPsColor);
                } else if (smode == 1UL) {
                    psBlob->tokens = (UINT *)kSynPsMod;
                    psBlob->codeBytes = sizeof(kSynPsMod);
                } else {
                    psBlob->tokens = (UINT *)kSynPsTex;
                    psBlob->codeBytes = sizeof(kSynPsTex);
                }
            }
        }
    }
    if (!psBlob || !psBlob->tokens || !psBlob->codeBytes) {
        g_sm2Diag[0] = 0x103;
        return FALSE;
    }
    declBlob = VagVsDeclFindMru(ctx->vsDecls, ctx->vsDeclCap, ctx->curVsDeclHandle,
                                &ctx->lastDeclBlobIdx);
    /* DP2 SETVERTEXSHADERDECL uses bit 0 to distinguish a declaration
     * handle from a legacy FVF. XP may select an FVF without creating a
     * declaration blob or setting dwVertexType. Prefer an actual blob if
     * supplied; otherwise synthesize only from the exact bound FVF. */
    if (!declBlob && ctx->curPsHandle &&
        !(ctx->curVsDeclHandle & 1UL) &&
        (ctx->curVsDeclHandle || ctx->fvf)) {
        VAG_VTX_LAYOUT fvfLay;
        ULONG ne = 0, ti;
        DWORD fvf = ctx->curVsDeclHandle ? ctx->curVsDeclHandle : ctx->fvf;
        ZeroBytes(&fvfDecl, sizeof(fvfDecl));
        VagGetVtxLayout(fvf, dc->stride, &fvfLay);
        if (ctx->curVsDeclHandle &&
            ((fvf & VAG_FVF_POSITION_MASK) != VAG_FVF_XYZ &&
             (fvf & VAG_FVF_POSITION_MASK) != VAG_FVF_XYZRHW)) {
            g_sm2Diag[0] = 0x104;
            return FALSE;
        }
        if (fvfLay.posBytes > dc->stride) { g_sm2Diag[0] = 0x104; return FALSE; }
        for (ti = 0; ti < fvfLay.texCount; ++ti) {
            if (ctx->curVsDeclHandle && !fvfLay.uvSizes[ti]) {
                g_sm2Diag[0] = 0x104;
                return FALSE;
            }
        }
        fvfDecl.active = TRUE;
        fvfDecl.handle = 0xFC000000UL | (fvf & 0x00FFFFFFUL);
        if (fvfLay.xyz) {
            fvfDecl.elems[ne].type = 2; /* FLOAT3 */
            fvfDecl.elems[ne].usage = 0; /* POSITION */
            ++ne;
        } else {
            fvfDecl.elems[ne].type = 3; /* FLOAT4 */
            fvfDecl.elems[ne].usage = 9; /* POSITIONT */
            ++ne;
        }
        if (fvfLay.hasNormal && ne < VAG_MAX_DECL_ELEMS - 1UL) {
            fvfDecl.elems[ne].offset = (WORD)fvfLay.normalOff;
            fvfDecl.elems[ne].type = 2;
            fvfDecl.elems[ne].usage = 3; /* NORMAL */
            ++ne;
        }
        if (fvfLay.hasColor && ne < VAG_MAX_DECL_ELEMS - 1UL) {
            fvfDecl.elems[ne].offset = (WORD)fvfLay.colorOff;
            fvfDecl.elems[ne].type = 4; /* D3DCOLOR */
            fvfDecl.elems[ne].usage = 10; /* COLOR0 */
            ++ne;
        }
        if (fvfLay.hasSpecular && ne < VAG_MAX_DECL_ELEMS - 1UL) {
            fvfDecl.elems[ne].offset = (WORD)fvfLay.specOff;
            fvfDecl.elems[ne].type = 4;
            fvfDecl.elems[ne].usage = 10;
            fvfDecl.elems[ne].usageIndex = 1; /* COLOR1 */
            ++ne;
        }
        for (ti = 0; ti < fvfLay.texCount && ne < VAG_MAX_DECL_ELEMS - 1UL; ++ti) {
            ULONG sz = fvfLay.uvSizes[ti];
            if (!sz) continue;
            fvfDecl.elems[ne].offset = (WORD)fvfLay.uvOffs[ti];
            fvfDecl.elems[ne].type = (BYTE)(sz == 4UL ? 0 : (sz == 8UL ? 1 : (sz == 12UL ? 2 : 3)));
            fvfDecl.elems[ne].usage = 5; /* TEXCOORD */
            fvfDecl.elems[ne].usageIndex = (BYTE)ti;
            ++ne;
        }
        fvfDecl.count = ne;
        declBlob = &fvfDecl;
        ++g_dp2Diag.fvfPsDraw;
    }
    if (!declBlob || !declBlob->count) {
        g_sm2Diag[0] = 0x104;
        return FALSE;
    }

    if (!VagMetalEnsureDevice(ctx, rt->width, rt->height, rt->bpp / 8UL)) {
        g_sm2Diag[0] = 0x105;
        VagPerfFirstFail(0x105UL, r->dead ? 1UL : 0UL, r->status ? *r->status : 0UL);
        return FALSE;
    }
    if ((g_stats.sm2Ok & 0xFFFUL) == 0UL) {
        g_perf.psCodeBytes = psBlob->codeBytes;
        g_perf.psTok0 = psBlob->tokens[0];
        CopyBytesDD(&g_snapEx[16], psBlob->tokens,
                    psBlob->codeBytes < 64UL ? psBlob->codeBytes : 64UL);
    }
    if (!VagMetalEnsureTarget(ctx, rt)) { g_sm2Diag[0] = 0x106; ++g_stats.targetFail; return FALSE; }
    if (!r->rtValid) {
        if (!VagMetalUploadTarget(ctx, rt)) { g_sm2Diag[0] = 0x107; VagNptRingClose(r); return FALSE; }
    }
    if (!VagMetalEnsureSm2Pipeline(ctx)) { g_sm2Diag[0] = 0x108; return FALSE; }

    if (ctx->rs[VAG_D3DRS_ALPHATESTENABLE]) {
        ULONG f = ctx->rs[VAG_D3DRS_ALPHAFUNC];
        if (f >= 1UL && f <= 8UL) alphaFunc = f;
    }

    /* ps_1_x encodes no sampler declarations. Infer resource dimensions
     * from XPDM surfaces, exactly as the app-local Triton path does. */
    if (((psBlob->tokens[0] >> 8) & 0xffUL) == 1UL) {
        ++g_dp2Diag.ps1Draw;
        g_dp2Diag.ps1Tok0 = psBlob->tokens[0];
        g_dp2Diag.ps1Tok1 = psBlob->codeBytes >= 8UL ? psBlob->tokens[1] : 0UL;
        g_dp2Diag.ps1Tok2 = psBlob->codeBytes >= 12UL ? psBlob->tokens[2] : 0UL;
        g_dp2Diag.ps1Tok3 = psBlob->codeBytes >= 16UL ? psBlob->tokens[3] : 0UL;
        g_dp2Diag.ps1Fmt0 = 0UL;
        g_dp2Diag.ps1Fmt1 = 0UL;
        for (i = 0; i < VAG_PS_SAMPLERS; ++i) {
            DWORD th = ctx->tss[i][VAG_TSS_TEXTUREMAP];
            VAG_SURF_ENTRY *ts = th ? FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, th) : NULL;
            ULONG dim;
            if (!ts) continue;
            dim = (ts->caps2 & DDSCAPS2_VOLUME) ? 2UL :
                  ((ts->caps2 & DDSCAPS2_CUBEMAP) ? 1UL : 0UL);
            boundTexMask |= 1UL << i;
            texDimMask |= dim << (2UL * i);
            if (VagIsOpaqueSurf(ts)) opaqueTexMask |= 1UL << i;
            if (i == 0UL) g_dp2Diag.ps1Fmt0 = ts->dxgiFmt | (ts->caps2 ? 0x80000000UL : 0UL);
            else if (i == 1UL) g_dp2Diag.ps1Fmt1 = ts->dxgiFmt | (ts->caps2 ? 0x80000000UL : 0UL);
        }
        g_dp2Diag.ps1TexMask = boundTexMask;
    } else if (useVarCache) {
        ULONG tm = psBlob->usesTexMask ? psBlob->usesTexMask : 0xFFFFUL;
        for (i = 0; tm != 0UL; tm >>= 1, ++i) {
            if (tm & 1UL) {
                DWORD th = ctx->tss[i][VAG_TSS_TEXTUREMAP];
                VAG_SURF_ENTRY *ts = th ? FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, th) : NULL;
                if (ts && VagIsOpaqueSurf(ts)) opaqueTexMask |= 1UL << i;
            }
        }
    }

    if (useVarCache) {
        VAG_PS_VAR *pv;
        if (!VagEnsureVarCaches(ctx)) return FALSE;
        pv = VagPsVarLookup(ctx, psBlob->handle, psBlob->gen, (UCHAR)alphaFunc,
                            boundTexMask, (UCHAR)fp16RtMask, opaqueTexMask, texDimMask);
        if (pv) {
            ++g_cacheStats.psHit;
            curPsId = pv->nptPsId;
            curPsUsesTex = pv->usesTexMask;
            curPsMaxConst = pv->maxConstF;
            curPsInMask = pv->psInMask;
        } else {
            PVOID psDxbc = NULL;
            ULONG psBytes = 0, maxConstF = 0, usesTexMask = 0;
            USHORT psInMask = 0;
            LONGLONG t0 = 0;
            ++g_cacheStats.psMiss;
            if (g_timeTransfers) EngQueryPerformanceCounter(&t0);
            if (!VagTr_CompilePs(psBlob->tokens, psBlob->codeBytes,
                                 (UCHAR)alphaFunc, 1UL, boundTexMask,
                                 fp16RtMask, opaqueTexMask, texDimMask,
                                 &psDxbc, &psBytes, &maxConstF,
                                 &psInMask, &usesTexMask)) {
                VagNptRecordWait(VAG_WAIT_COMPILE_PS, t0);
                g_sm2Diag[0] = 0x109;
                VagDbgStr("sm2 compile fail h="); VagDbgHex(psBlob->handle); VagDbgStr("\n");
                return FALSE;
            }
            VagNptRecordWait(VAG_WAIT_COMPILE_PS, t0);
            g_sm2Diag[6] = psBytes;
            if (!VagNptCmdCreatePs(r, (const UCHAR *)psDxbc, psBytes, &curPsId)) {
                g_sm2Diag[0] = 0x10A;
                VagTr_Free(psDxbc);
                VagNptRingClose(r);
                return FALSE;
            }
            VagTr_Free(psDxbc);
            pv = VagPsVarAlloc(ctx);
            pv->used = TRUE;
            pv->handle = psBlob->handle;
            pv->gen = psBlob->gen;
            pv->alphaFunc = (UCHAR)alphaFunc;
            pv->fp16Rt = (UCHAR)fp16RtMask;
            pv->boundTexMask = boundTexMask;
            pv->opaqueTexMask = opaqueTexMask;
            pv->texDimMask = texDimMask;
            pv->nptPsId = curPsId;
            pv->usesTexMask = usesTexMask;
            pv->maxConstF = maxConstF;
            pv->psInMask = psInMask;
            pv->lastUse = ++ctx->varClock;
            curPsUsesTex = usesTexMask;
            curPsMaxConst = maxConstF;
            curPsInMask = psInMask;
        }
    } else {
        if (!psBlob->nptPsId || psBlob->compiledAlphaFunc != (UCHAR)alphaFunc ||
            psBlob->compiledBoundTexMask != boundTexMask ||
            psBlob->compiledOpaqueTexMask != opaqueTexMask ||
            psBlob->compiledTexDimMask != texDimMask) {
            PVOID psDxbc = NULL;
            ULONG psBytes = 0, maxConstF = 0, usesTexMask = 0;
            USHORT psInMask = 0;
            LONGLONG t0 = 0;
            if (psBlob->nptPsId) {
                VagNptCmdRelease(r, psBlob->nptPsId);
                ++g_detail.shaderReleases;
                psBlob->nptPsId = 0;
            }
            ++g_cacheStats.psMiss;
            if (g_timeTransfers) EngQueryPerformanceCounter(&t0);
            if (!VagTr_CompilePs(psBlob->tokens, psBlob->codeBytes,
                                 (UCHAR)alphaFunc, 1UL, boundTexMask,
                                 fp16RtMask, opaqueTexMask, texDimMask,
                                 &psDxbc, &psBytes, &maxConstF,
                                 &psInMask, &usesTexMask)) {
                VagNptRecordWait(VAG_WAIT_COMPILE_PS, t0);
                g_sm2Diag[0] = 0x109;
                VagDbgStr("sm2 compile fail h="); VagDbgHex(psBlob->handle); VagDbgStr("\n");
                return FALSE;
            }
            VagNptRecordWait(VAG_WAIT_COMPILE_PS, t0);
            g_sm2Diag[6] = psBytes;
            if (!VagNptCmdCreatePs(r, (const UCHAR *)psDxbc, psBytes, &psBlob->nptPsId)) {
                g_sm2Diag[0] = 0x10A;
                VagTr_Free(psDxbc);
                VagNptRingClose(r);
                return FALSE;
            }
            psBlob->usesTexMask = usesTexMask;
            psBlob->maxConstF = maxConstF;
            psBlob->psInMask = psInMask;
            psBlob->compiledAlphaFunc = (UCHAR)alphaFunc;
            psBlob->compiledBoundTexMask = boundTexMask;
            psBlob->compiledOpaqueTexMask = opaqueTexMask;
            psBlob->compiledTexDimMask = texDimMask;
            VagTr_Free(psDxbc);
            VagDbgStr("sm2 ps ok h="); VagDbgHex(psBlob->handle);
            VagDbgStr(" id="); VagDbgHex((ULONG)psBlob->nptPsId);
            VagDbgStr("\n");
        } else {
            ++g_cacheStats.psHit;
        }
        curPsId = psBlob->nptPsId;
        curPsUsesTex = psBlob->usesTexMask;
        curPsMaxConst = psBlob->maxConstF;
        curPsInMask = psBlob->psInMask;
    }

    if (!VagPrepareFloatCb(r, &ctx->sm2PsFloatCbs, ctx->psConstF,
                           curPsMaxConst, VAG_PS_CONST_F, VAG_UPLOAD_PS_FLOAT, &psFloatCb))
        return FALSE;
    if (ctx->psConstIBDirty) {
        DWORD ibPs[20 * 4];
        ULONG bi;
        CopyBytesDD(ibPs, ctx->psConstI, 16UL * 16UL);
        for (bi = 0; bi < 16UL; ++bi)
            ibPs[16UL * 4UL + bi] = ctx->psConstB[bi] ? 0xFFFFFFFFUL : 0UL;
        if (!VagNptCmdUpdateCb(r, ctx->sm2PsCb1Id, ibPs, sizeof(ibPs))) {
            return FALSE;
        }
        ctx->psConstIBDirty = FALSE;
    }
    if (ctx->psMiscDirty) {
        DWORD psMisc[8 * 4];
        ULONG stage;
        ZeroBytes(psMisc, sizeof(psMisc));
        psMisc[0] = VagByteToFloatBits(ctx->rs[VAG_D3DRS_ALPHAREF] & 0xFFUL);
        /* Keep the PS1 bump matrix and luminance state outside the shader
         * variant key so applications can animate it without recompiling. */
        for (stage = 0; stage < 4UL; ++stage) {
            CopyBytesDD(&psMisc[(2UL + stage) * 4UL],
                        &ctx->tss[stage][VAG_TSS_BUMPENVMAT00], 4UL * sizeof(DWORD));
            psMisc[24UL + stage * 2UL] = ctx->tss[stage][VAG_TSS_BUMPENVLSCALE];
            psMisc[25UL + stage * 2UL] = ctx->tss[stage][VAG_TSS_BUMPENVLOFFSET];
        }
        if (!VagNptCmdUpdateCb(r, ctx->sm2PsCb2Id, psMisc, sizeof(psMisc))) {
            return FALSE;
        }
        ctx->psMiscDirty = FALSE;
    }

    /* HWVP programmable VS + PS path when a vertex shader func is bound */
    if (ctx->curVsFuncHandle) {
        VAG_SHADER_BLOB *vsBlob = VagShaderFindMru(ctx->vsFuncs, VAG_MAX_SHADERS,
                                                   ctx->curVsFuncHandle, FALSE,
                                                   &ctx->lastVsBlobIdx);
        USHORT wantMask = curPsInMask ? curPsInMask : 0xFFFFu;
        vsBlobOk = (vsBlob && vsBlob->tokens && vsBlob->codeBytes) ? TRUE : FALSE;
        if (vsBlobOk && dc->stride <= 256UL) {
            if (useVarCache) {
                UCHAR inputCompType[16];
                ULONG inMask = 0, eIdx, rIdx;
                UCHAR inUsage[16], inUsageIdx[16];
                VAG_VS_VAR *vv;
                VAG_IL_VAR *iv;
                BOOL fastIlHit = FALSE;
                /* Fast path: check MRU IL slot first, then scan ilVars */
                if (ctx->lastIlVarIdx < VAG_IL_VAR_CAP) {
                    VAG_IL_VAR *cand = &ctx->ilVars[ctx->lastIlVarIdx];
                    if (cand->used && cand->vsHandle == vsBlob->handle &&
                        cand->vsGen == vsBlob->gen &&
                        cand->declHandle == declBlob->handle &&
                        cand->declGen == declBlob->gen &&
                        cand->wantMask == wantMask &&
                        cand->clipPlaneMask == clipPlaneMask) {
                        cand->lastUse = ++ctx->varClock;
                        curVsId = cand->vsId;
                        curIlId = cand->nptIlId;
                        curVsMaxConst = cand->maxConstF;
                        curVsUsesTex = cand->usesTexMask;
                        ++g_cacheStats.vsHit;
                        ++g_cacheStats.ilHit;
                        fastIlHit = TRUE;
                    }
                }
                if (!fastIlHit) {
                    for (i = 0; i < VAG_IL_VAR_CAP; ++i) {
                        VAG_IL_VAR *cand = &ctx->ilVars[i];
                        if (cand->used && cand->vsHandle == vsBlob->handle &&
                            cand->vsGen == vsBlob->gen &&
                            cand->declHandle == declBlob->handle &&
                            cand->declGen == declBlob->gen &&
                            cand->wantMask == wantMask &&
                            cand->clipPlaneMask == clipPlaneMask) {
                            ctx->lastIlVarIdx = i;
                            cand->lastUse = ++ctx->varClock;
                            curVsId = cand->vsId;
                            curIlId = cand->nptIlId;
                            curVsMaxConst = cand->maxConstF;
                            curVsUsesTex = cand->usesTexMask;
                            ++g_cacheStats.vsHit;
                            ++g_cacheStats.ilHit;
                            fastIlHit = TRUE;
                            break;
                        }
                    }
                }
                if (!fastIlHit) {
                    LONGLONG tIl = 0;
                    if (g_timeTransfers) EngQueryPerformanceCounter(&tIl);
                    ZeroBytes(inputCompType, sizeof(inputCompType));
                    ZeroBytes(inUsage, sizeof(inUsage));
                    ZeroBytes(inUsageIdx, sizeof(inUsageIdx));
                    if (VagTr_ParseVsInputs(vsBlob->tokens, vsBlob->codeBytes,
                                            &inMask, inUsage, inUsageIdx)) {
                        for (eIdx = 0; eIdx < declBlob->count && eIdx < VAG_MAX_DECL_ELEMS; ++eIdx) {
                            UCHAR ct = 0;
                            if (declBlob->elems[eIdx].stream >= 16) continue;
                            (VOID)VagTr_DeclTypeToDxgi(declBlob->elems[eIdx].type, &ct);
                            if (!ct) continue;
                            for (rIdx = 0; rIdx < 16UL; ++rIdx) {
                                if ((inMask & (1UL << rIdx)) &&
                                    inUsage[rIdx] == declBlob->elems[eIdx].usage &&
                                    inUsageIdx[rIdx] == declBlob->elems[eIdx].usageIndex) {
                                    inputCompType[rIdx] = ct;
                                    break;
                                }
                            }
                        }
                    }
                    VagNptRecordWait(VAG_WAIT_IL_PREP, tIl);
                    vv = VagVsVarLookup(ctx, vsBlob->handle, vsBlob->gen, wantMask,
                                        clipPlaneMask, inputCompType);
                    if (vv) {
                        ++g_cacheStats.vsHit;
                        ++g_cacheStats.vsReuseSig;
                        curVsId = vv->nptVsId;
                        curVsMaxConst = vv->maxConstF;
                        curVsUsesTex = vv->usesTexMask;
                        inMask = vv->inMask;
                        CopyBytesDD(inUsage, vv->inUsage, sizeof(inUsage));
                        CopyBytesDD(inUsageIdx, vv->inUsageIdx, sizeof(inUsageIdx));
                    } else {
                        PVOID vsDxbc = NULL, sigDxbc = NULL, sigCopy = NULL;
                        ULONG vsBytes = 0, sigBytes = 0, vsMaxConst = 0, vsUsesTex = 0;
                        LONGLONG t0 = 0;
                        ++g_cacheStats.vsMiss;
                        if (g_timeTransfers) EngQueryPerformanceCounter(&t0);
                        if (!VagTr_CompileVs(vsBlob->tokens, vsBlob->codeBytes,
                                             inputCompType, wantMask, FALSE,
                                             clipPlaneMask,
                                             &vsDxbc, &vsBytes, &sigDxbc, &sigBytes,
                                             &vsMaxConst, &inMask, inUsage, inUsageIdx,
                                             &vsUsesTex)) {
                            VagNptRecordWait(VAG_WAIT_COMPILE_VS, t0);
                            g_sm2Diag[0] = 0x10B;
                            VagDbgStr("sm2 vs compile fail h="); VagDbgHex(vsBlob->handle); VagDbgStr("\n");
                            return FALSE;
                        }
                        VagNptRecordWait(VAG_WAIT_COMPILE_VS, t0);
                        g_sm2Diag[7] = vsBytes;
                        if (!VagNptCmdCreateVs(r, (const UCHAR *)vsDxbc, vsBytes, &curVsId)) {
                            g_sm2Diag[0] = 0x10C;
                            VagTr_Free(vsDxbc);
                            VagTr_Free(sigDxbc);
                            VagNptRingClose(r);
                            return FALSE;
                        }
                        if (sigDxbc && sigBytes) {
                            sigCopy = EngAllocMem(0, sigBytes, 'sIgV');
                            if (sigCopy) CopyBytesDD(sigCopy, sigDxbc, sigBytes);
                        }
                        VagTr_Free(vsDxbc);
                        VagTr_Free(sigDxbc);
                        if (!sigCopy) {
                            VagNptCmdRelease(r, curVsId);
                            ++g_detail.shaderReleases;
                            return FALSE;
                        }
                        vv = VagVsVarAlloc(ctx);
                        vv->used = TRUE;
                        vv->handle = vsBlob->handle;
                        vv->gen = vsBlob->gen;
                        vv->wantMask = wantMask;
                        vv->clipPlaneMask = clipPlaneMask;
                        CopyBytesDD(vv->inputCompType, inputCompType, sizeof(inputCompType));
                        vv->nptVsId = curVsId;
                        vv->sigDxbc = sigCopy;
                        vv->sigBytes = sigBytes;
                        vv->maxConstF = vsMaxConst;
                        vv->inMask = inMask;
                        vv->usesTexMask = vsUsesTex;
                        CopyBytesDD(vv->inUsage, inUsage, sizeof(inUsage));
                        CopyBytesDD(vv->inUsageIdx, inUsageIdx, sizeof(inUsageIdx));
                        vv->lastUse = ++ctx->varClock;
                        curVsMaxConst = vsMaxConst;
                        curVsUsesTex = vsUsesTex;
                    }
                    iv = VagIlVarLookup(ctx, vv->nptVsId, declBlob->handle, declBlob->gen);
                    if (iv) {
                        ++g_cacheStats.ilHit;
                        curIlId = iv->nptIlId;
                    } else {
                        VAG_NPT_INPUT_ELEM ilElems[16];
                        ULONG nIl = 0;
                        ++g_cacheStats.ilMiss;
                        for (rIdx = 0; rIdx < 16UL; ++rIdx) {
                            ULONG matchOff = 0, matchStream = 0;
                            ULONG matchFmt = VAG_DXGI_FORMAT_R32G32B32A32_FLOAT;
                            if (!(inMask & (1UL << rIdx))) continue;
                            for (eIdx = 0; eIdx < declBlob->count && eIdx < VAG_MAX_DECL_ELEMS; ++eIdx) {
                                if (declBlob->elems[eIdx].stream < 16 &&
                                    declBlob->elems[eIdx].usage == inUsage[rIdx] &&
                                    declBlob->elems[eIdx].usageIndex == inUsageIdx[rIdx]) {
                                    matchStream = declBlob->elems[eIdx].stream;
                                    matchOff = declBlob->elems[eIdx].offset;
                                    matchFmt = VagTr_DeclTypeToDxgi(declBlob->elems[eIdx].type, NULL);
                                    break;
                                }
                            }
                            ilElems[nIl].semanticName = VagTr_UsageName(inUsage[rIdx]);
                            ilElems[nIl].semanticIndex = inUsageIdx[rIdx];
                            ilElems[nIl].format = matchFmt;
                            ilElems[nIl].inputSlot = matchStream;
                            ilElems[nIl].alignedByteOffset = matchOff;
                            ilElems[nIl].inputSlotClass = 0UL;
                            ilElems[nIl].instanceDataStepRate = 0UL;
                            ++nIl;
                        }
                        if (!nIl) {
                            ilElems[0].semanticName = "POSITION";
                            ilElems[0].semanticIndex = 0UL;
                            ilElems[0].format = VAG_DXGI_FORMAT_R32G32B32_FLOAT;
                            ilElems[0].inputSlot = 0UL;
                            ilElems[0].alignedByteOffset = 0UL;
                            ilElems[0].inputSlotClass = 0UL;
                            ilElems[0].instanceDataStepRate = 0UL;
                            nIl = 1UL;
                        }
                        if (!VagNptCmdCreateIl(r, ilElems, nIl, vv->sigDxbc, vv->sigBytes, &curIlId)) {
                            g_sm2Diag[0] = 0x10D;
                            VagNptRingClose(r);
                            return FALSE;
                        }
                        iv = VagIlVarAlloc(ctx);
                        iv->used = TRUE;
                        iv->vsId = vv->nptVsId;
                        iv->vsHandle = vsBlob->handle;
                        iv->vsGen = vsBlob->gen;
                        iv->wantMask = wantMask;
                        iv->clipPlaneMask = clipPlaneMask;
                        iv->usesTexMask = vv->usesTexMask;
                        iv->maxConstF = vv->maxConstF;
                        iv->declHandle = declBlob->handle;
                        iv->declGen = declBlob->gen;
                        iv->nptIlId = curIlId;
                        iv->lastUse = ++ctx->varClock;
                    }
                }
            } else {
                if (!vsBlob->nptVsId || !vsBlob->nptIlId ||
                    vsBlob->compiledPsInMask != wantMask ||
                    vsBlob->cachedDeclHandle != declBlob->handle) {
                    UCHAR inputCompType[16];
                    PVOID vsDxbc = NULL, sigDxbc = NULL;
                    ULONG vsBytes = 0, sigBytes = 0, vsMaxConst = 0, inMask = 0;
                    UCHAR inUsage[16], inUsageIdx[16];
                    VAG_NPT_INPUT_ELEM ilElems[16];
                    ULONG nIl = 0, eIdx, rIdx;
                    LONGLONG t0 = 0;

                    ZeroBytes(inputCompType, sizeof(inputCompType));
                    ZeroBytes(inUsage, sizeof(inUsage));
                    ZeroBytes(inUsageIdx, sizeof(inUsageIdx));
                    if (VagTr_ParseVsInputs(vsBlob->tokens, vsBlob->codeBytes,
                                            &inMask, inUsage, inUsageIdx)) {
                        for (eIdx = 0; eIdx < declBlob->count && eIdx < VAG_MAX_DECL_ELEMS; ++eIdx) {
                            UCHAR ct = 0;
                            if (declBlob->elems[eIdx].stream != 0) continue;
                            (VOID)VagTr_DeclTypeToDxgi(declBlob->elems[eIdx].type, &ct);
                            if (!ct) continue;
                            for (rIdx = 0; rIdx < 16UL; ++rIdx) {
                                if ((inMask & (1UL << rIdx)) &&
                                    inUsage[rIdx] == declBlob->elems[eIdx].usage &&
                                    inUsageIdx[rIdx] == declBlob->elems[eIdx].usageIndex) {
                                    inputCompType[rIdx] = ct;
                                    break;
                                }
                            }
                        }
                    }
                    if (vsBlob->nptIlId) { VagNptCmdRelease(r, vsBlob->nptIlId); ++g_detail.shaderReleases; vsBlob->nptIlId = 0; }
                    if (vsBlob->nptVsId) { VagNptCmdRelease(r, vsBlob->nptVsId); ++g_detail.shaderReleases; vsBlob->nptVsId = 0; }
                    ++g_cacheStats.vsMiss;
                    ++g_cacheStats.ilMiss;
                    if (g_timeTransfers) EngQueryPerformanceCounter(&t0);
                    if (!VagTr_CompileVs(vsBlob->tokens, vsBlob->codeBytes,
                                         inputCompType, wantMask, FALSE,
                                         clipPlaneMask,
                                         &vsDxbc, &vsBytes, &sigDxbc, &sigBytes,
                                         &vsMaxConst, &inMask, inUsage, inUsageIdx,
                                         &curVsUsesTex)) {
                        VagNptRecordWait(VAG_WAIT_COMPILE_VS, t0);
                        g_sm2Diag[0] = 0x10B;
                        VagDbgStr("sm2 vs compile fail h="); VagDbgHex(vsBlob->handle); VagDbgStr("\n");
                        return FALSE;
                    }
                    VagNptRecordWait(VAG_WAIT_COMPILE_VS, t0);
                    g_sm2Diag[7] = vsBytes;
                    if (!VagNptCmdCreateVs(r, (const UCHAR *)vsDxbc, vsBytes, &vsBlob->nptVsId)) {
                        g_sm2Diag[0] = 0x10C;
                        VagTr_Free(vsDxbc);
                        VagTr_Free(sigDxbc);
                        VagNptRingClose(r);
                        return FALSE;
                    }
                    for (rIdx = 0; rIdx < 16UL; ++rIdx) {
                        ULONG matchOff = 0, matchFmt = VAG_DXGI_FORMAT_R32G32B32A32_FLOAT;
                        if (!(inMask & (1UL << rIdx))) continue;
                        for (eIdx = 0; eIdx < declBlob->count && eIdx < VAG_MAX_DECL_ELEMS; ++eIdx) {
                            if (declBlob->elems[eIdx].stream == 0 &&
                                declBlob->elems[eIdx].usage == inUsage[rIdx] &&
                                declBlob->elems[eIdx].usageIndex == inUsageIdx[rIdx]) {
                                matchOff = declBlob->elems[eIdx].offset;
                                matchFmt = VagTr_DeclTypeToDxgi(declBlob->elems[eIdx].type, NULL);
                                break;
                            }
                        }
                        ilElems[nIl].semanticName = VagTr_UsageName(inUsage[rIdx]);
                        ilElems[nIl].semanticIndex = inUsageIdx[rIdx];
                        ilElems[nIl].format = matchFmt;
                        ilElems[nIl].inputSlot = 0UL;
                        ilElems[nIl].alignedByteOffset = matchOff;
                        ilElems[nIl].inputSlotClass = 0UL;
                        ilElems[nIl].instanceDataStepRate = 0UL;
                        ++nIl;
                    }
                    if (!nIl) {
                        ilElems[0].semanticName = "POSITION";
                        ilElems[0].semanticIndex = 0UL;
                        ilElems[0].format = VAG_DXGI_FORMAT_R32G32B32_FLOAT;
                        ilElems[0].inputSlot = 0UL;
                        ilElems[0].alignedByteOffset = 0UL;
                        ilElems[0].inputSlotClass = 0UL;
                        ilElems[0].instanceDataStepRate = 0UL;
                        nIl = 1UL;
                    }
                    if (!VagNptCmdCreateIl(r, ilElems, nIl, sigDxbc, sigBytes, &vsBlob->nptIlId)) {
                        g_sm2Diag[0] = 0x10D;
                        VagTr_Free(vsDxbc);
                        VagTr_Free(sigDxbc);
                        VagNptRingClose(r);
                        return FALSE;
                    }
                    VagTr_Free(vsDxbc);
                    VagTr_Free(sigDxbc);
                    vsBlob->maxConstF = vsMaxConst;
                    vsBlob->compiledPsInMask = wantMask;
                    vsBlob->cachedDeclHandle = declBlob->handle;
                } else {
                    ++g_cacheStats.vsHit;
                    ++g_cacheStats.ilHit;
                }
                curVsId = vsBlob->nptVsId;
                curIlId = vsBlob->nptIlId;
                curVsMaxConst = vsBlob->maxConstF;
            }
            if (!VagPrepareFloatCb(r, &ctx->sm2VsFloatCbs, ctx->vsConstF,
                                   curVsMaxConst, VAG_VS_CONST_F, VAG_UPLOAD_VS_FLOAT, &vsFloatCb))
                return FALSE;
            if (ctx->vsConstIBDirty) {
                DWORD ibVs[20 * 4];
                ULONG bi;
                CopyBytesDD(ibVs, ctx->vsConstI, 16UL * 16UL);
                for (bi = 0; bi < 16UL; ++bi)
                    ibVs[16UL * 4UL + bi] = ctx->vsConstB[bi] ? 0xFFFFFFFFUL : 0UL;
                if (!VagNptCmdUpdateCb(r, ctx->sm2VsCb1Id, ibVs, sizeof(ibVs))) {
                    return FALSE;
                }
                ctx->vsConstIBDirty = FALSE;
            }
            if (ctx->vsMiscDirty || !ctx->vsMiscValid || clipPlaneMask) {
                DWORD vsMisc[32];
                BOOL needMisc = !ctx->vsMiscValid;
                vpW = ctx->vpW ? ctx->vpW : rt->width;
                vpH = ctx->vpH ? ctx->vpH : rt->height;
                if (VagTr_FillVsMiscCb2(vpW, vpH, ctx->clipPlanes, vsMisc)) {
                    if (!needMisc) {
                        ULONG mi;
                        for (mi = 0; mi < 32UL; ++mi) {
                            if (vsMisc[mi] != ctx->vsMiscLast[mi]) { needMisc = TRUE; break; }
                        }
                    }
                    if (needMisc) {
                        if (!VagNptCmdUpdateCb(r, ctx->sm2VsCb2Id, vsMisc, sizeof(vsMisc)))
                            return FALSE;
                        CopyBytesDD(ctx->vsMiscLast, vsMisc, sizeof(vsMisc));
                        ctx->vsMiscValid = TRUE;
                    }
                    ctx->vsMiscDirty = FALSE;
                }
            }
            {
                ULONG dsFmt = 0;
                ULONGLONG dsvId = VagMetalEnsureDepthStencil(ctx, rt, &dsFmt);
                vpX = ctx->vpX; vpY = ctx->vpY;
                vpW = ctx->vpW ? ctx->vpW : rt->width;
                vpH = ctx->vpH ? ctx->vpH : rt->height;
                if (!VagMetalBindRt(r, dsvId) ||
                    !VagMetalApplyDrawStates(ctx, rt, dsFmt) ||
                    !VagNptCmdRsSetViewport(r, vpX, vpY, vpW, vpH) ||
                    !VagNptCmdIaSetIl(r, curIlId) ||
                    !VagNptCmdVsSetShader(r, curVsId) ||
                    !VagNptCmdVsSetCb(r, 0UL, vsFloatCb) ||
                    !VagNptCmdVsSetCb(r, 1UL, ctx->sm2VsCb1Id) ||
                    !VagNptCmdVsSetCb(r, 2UL, ctx->sm2VsCb2Id) ||
                    !VagNptCmdPsSetShader(r, curPsId) ||
                    !VagNptCmdPsSetCb(r, 0UL, psFloatCb) ||
                    !VagNptCmdPsSetCb(r, 1UL, ctx->sm2PsCb1Id) ||
                    !VagNptCmdPsSetCb(r, 2UL, ctx->sm2PsCb2Id)) {
                    g_sm2Diag[0] = 0x120;
                    VagNptRingClose(r);
                    return FALSE;
                }
            }
            {
                BOOL recDiag = ((g_stats.sm2Ok & 0xFFFUL) == 0UL);
                ULONG texMask = curPsUsesTex;
                if (recDiag) {
                    g_sm2Diag[1] = curPsUsesTex;
                    g_sm2Diag[2] = 0;
                    g_sm2Diag[3] = ctx->tss[0][VAG_TSS_TEXTUREMAP];
                    g_sm2Diag[4] = 0;
                    g_sm2Diag[5] = 0;
                    g_sm2Diag[6] = 0;
                    g_sm2Diag[7] = 0;
                }
                for (i = 0; texMask != 0UL; texMask >>= 1, ++i) {
                    if (texMask & 1UL) {
                        DWORD th = ctx->tss[i][VAG_TSS_TEXTUREMAP];
                        VAG_SURF_ENTRY *ts = th ? FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, th) : NULL;
                        ULONGLONG srvId = 0, sampId = 0;
                        if (recDiag) {
                            if (ts) g_sm2Diag[2] |= (1UL << i);
                            if (i == 0) {
                                g_sm2Diag[4] = ts ? ts->width : 0;
                                g_sm2Diag[5] = (ts && ts->fpVidMem >= 0x10000UL) ? *(const ULONG *)ts->fpVidMem : 0;
                                g_sm2Diag[6] = ts ? ((ts->bc << 16) | (ts->bpp & 0xFFFFUL)) : 0;
                                g_sm2Diag[7] = ts ? (ULONG)ts->pitch : 0;
                            }
                        }
                        if (ts && ts->fpVidMem >= 0x10000UL &&
                            VagMetalEnsureTexture(ctx, ts, &srvId) &&
                            VagMetalGetSamplerId(ctx, i, &sampId)) {
                            if (!VagNptCmdPsSetSrv(r, i, 1UL, srvId) ||
                                !VagNptCmdPsSetSampler(r, i, 1UL, sampId)) {
                                g_sm2Diag[0] = 0x121;
                                VagNptRingClose(r);
                                return FALSE;
                            }
                        } else {
                            ++g_stats.textureMiss;
                            if (!VagNptCmdPsSetSrv(r, i, 1UL, 0)) {
                                g_sm2Diag[0] = 0x122;
                                VagNptRingClose(r);
                                return FALSE;
                            }
                        }
                    }
                }
            }
            {
                ULONG vsTexMask = curVsUsesTex & 0x0FUL;
                for (i = 0; vsTexMask != 0UL; vsTexMask >>= 1, ++i) {
                    if (vsTexMask & 1UL) {
                        DWORD th = ctx->vsTss[i][VAG_TSS_TEXTUREMAP];
                        VAG_SURF_ENTRY *ts = th ? FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, th) : NULL;
                        ULONGLONG srvId = 0, sampId = 0;
                        if (ts && ts->fpVidMem >= 0x10000UL &&
                            VagMetalEnsureTexture(ctx, ts, &srvId) &&
                            VagMetalGetVsSamplerId(ctx, i, &sampId)) {
                            if (!VagNptCmdVsSetSrv(r, i, 1UL, srvId) ||
                                !VagNptCmdVsSetSampler(r, i, 1UL, sampId)) {
                                g_sm2Diag[0] = 0x12D;
                                VagNptRingClose(r);
                                return FALSE;
                            }
                        } else {
                            ++g_stats.textureMiss;
                            if (!VagNptCmdVsSetSrv(r, i, 1UL, 0)) {
                                g_sm2Diag[0] = 0x12E;
                                VagNptRingClose(r);
                                return FALSE;
                            }
                        }
                    }
                }
            }
            {
                /* Bind any extra vertex streams (1..15) referenced by declBlob. */
                ULONG eIdx, extraMask = 0UL;
                for (eIdx = 0; eIdx < declBlob->count && eIdx < VAG_MAX_DECL_ELEMS; ++eIdx) {
                    ULONG st = declBlob->elems[eIdx].stream;
                    if (st >= 1UL && st < 16UL) extraMask |= (1UL << st);
                }
                for (eIdx = 1UL; extraMask != 0UL; ++eIdx) {
                    ULONG bit = 1UL << eIdx;
                    if (extraMask & bit) {
                        extraMask &= ~bit;
                        if (ctx->vbHandles[eIdx] && ctx->vbStrides[eIdx]) {
                            VAG_SURF_ENTRY *svb = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, ctx->vbHandles[eIdx]);
                            ULONGLONG svbId = 0;
                            if (svb && !svb->locked && svb->bufBytes &&
                                VagMetalEnsureBufferRange(ctx, svb, VAG_D3D11_BIND_VERTEX_BUFFER,
                                                          0UL, 0UL, &svbId)) {
                                (VOID)VagNptCmdIaSetVb(r, eIdx, svbId,
                                                       ctx->vbStrides[eIdx],
                                                       ctx->vbOffsets[eIdx]);
                            }
                        }
                    }
                }
            }
            {
                BOOL ringDead = FALSE;
                if (!VagMetalSubmitGpuGeometry(ctx, dc, maxTrisBatch, &ringDead, NULL)) {
                    return FALSE;
                }
            }
            if ((g_stats.sm2Ok & 0xFFFUL) == 0UL) {
                VagRecordBatchDiag(ctx, rt, dc, declBlob, psBlob, TRUE, TRUE);
                VagRecordSnap2(ctx, dc, vpX, vpY, 2UL);
            }
            VagMetalMarkRtWritten(r, rt);
            ++r->metalTriOk;
            ctx->sm2PendingDraws = 0;
            g_sm2Diag[0] = 0x200;
            return TRUE;
        }
    }

    /* GPU FF-WVP path for hasVs=0 + PS2.0 (eliminates CPU SWVP bottleneck) */
    if (!ctx->curVsFuncHandle && dc->stride <= 256UL) {
        ULONGLONG ffVsId = 0, ffIlId = 0;
        if (VagMetalEnsureFfWvpVs(ctx, declBlob, dc->stride, &ffVsId, &ffIlId)) {
            DWORD wvpCb[16];
            BOOL needWvp = !ctx->ffVsCbValid;
            BOOL ringDead = FALSE;
            if (!VagTr_FillWvpCb0(&ctx->transforms, wvpCb,
                    ctx->vpW ? ctx->vpW : rt->width,
                    ctx->vpH ? ctx->vpH : rt->height)) return FALSE;
            if (!needWvp) {
                ULONG wi;
                for (wi = 0; wi < 16UL; ++wi) {
                    if (wvpCb[wi] != ctx->ffVsLastWvp[wi]) { needWvp = TRUE; break; }
                }
            }
            if (needWvp) {
                if (!VagNptCmdUpdateCb(r, ctx->ffVsCbId, wvpCb, sizeof(wvpCb))) return FALSE;
                CopyBytesDD(ctx->ffVsLastWvp, wvpCb, sizeof(wvpCb));
                ctx->ffVsCbValid = TRUE;
            }
            if (ctx->vsMiscDirty || !ctx->vsMiscValid || clipPlaneMask) {
                DWORD vsMisc[32];
                BOOL needMisc = !ctx->vsMiscValid;
                vpW = ctx->vpW ? ctx->vpW : rt->width;
                vpH = ctx->vpH ? ctx->vpH : rt->height;
                if (VagTr_FillVsMiscCb2(vpW, vpH, ctx->clipPlanes, vsMisc)) {
                    if (!needMisc) {
                        ULONG mi;
                        for (mi = 0; mi < 32UL; ++mi) {
                            if (vsMisc[mi] != ctx->vsMiscLast[mi]) { needMisc = TRUE; break; }
                        }
                    }
                    if (needMisc) {
                        if (!VagNptCmdUpdateCb(r, ctx->sm2VsCb2Id, vsMisc, sizeof(vsMisc)))
                            return FALSE;
                        CopyBytesDD(ctx->vsMiscLast, vsMisc, sizeof(vsMisc));
                        ctx->vsMiscValid = TRUE;
                    }
                    ctx->vsMiscDirty = FALSE;
                }
            }
            {
                ULONG dsFmt = 0;
                ULONGLONG dsvId = VagMetalEnsureDepthStencil(ctx, rt, &dsFmt);
                vpX = ctx->vpX; vpY = ctx->vpY;
                vpW = ctx->vpW ? ctx->vpW : rt->width;
                vpH = ctx->vpH ? ctx->vpH : rt->height;
                if (!VagMetalBindRt(r, dsvId) ||
                    !VagMetalApplyDrawStates(ctx, rt, dsFmt) ||
                    !VagNptCmdRsSetViewport(r, vpX, vpY, vpW, vpH) ||
                    !VagNptCmdIaSetIl(r, ffIlId) ||
                    !VagNptCmdVsSetShader(r, ffVsId) ||
                    !VagNptCmdVsSetCb(r, 0UL, ctx->ffVsCbId) ||
                    !VagNptCmdPsSetShader(r, curPsId) ||
                    !VagNptCmdPsSetCb(r, 0UL, psFloatCb) ||
                    !VagNptCmdPsSetCb(r, 1UL, ctx->sm2PsCb1Id) ||
                    !VagNptCmdPsSetCb(r, 2UL, ctx->sm2PsCb2Id)) {
                    g_sm2Diag[0] = 0x129;
                    VagNptRingClose(r);
                    return FALSE;
                }
            }
            {
                ULONG texMask = curPsUsesTex;
                for (i = 0; texMask != 0UL; texMask >>= 1, ++i) {
                    if (texMask & 1UL) {
                        DWORD th = ctx->tss[i][VAG_TSS_TEXTUREMAP];
                        VAG_SURF_ENTRY *ts = th ? FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, th) : NULL;
                        ULONGLONG srvId = 0, sampId = 0;
                        if (ts && ts->fpVidMem >= 0x10000UL &&
                            VagMetalEnsureTexture(ctx, ts, &srvId) &&
                            VagMetalGetSamplerId(ctx, i, &sampId)) {
                            if (!VagNptCmdPsSetSrv(r, i, 1UL, srvId) ||
                                !VagNptCmdPsSetSampler(r, i, 1UL, sampId)) {
                                g_sm2Diag[0] = 0x12A;
                                VagNptRingClose(r);
                                return FALSE;
                            }
                        } else {
                            ++g_stats.textureMiss;
                            if (!VagNptCmdPsSetSrv(r, i, 1UL, 0)) {
                                g_sm2Diag[0] = 0x12B;
                                VagNptRingClose(r);
                                return FALSE;
                            }
                        }
                    }
                }
            }
            if (!VagMetalSubmitGpuGeometry(ctx, dc, maxTrisBatch, &ringDead, NULL)) {
                return FALSE;
            }
            if ((g_stats.sm2Ok & 0xFFFUL) == 0UL) {
                VagRecordBatchDiag(ctx, rt, dc, declBlob, psBlob, TRUE, FALSE);
                VagRecordSnap2(ctx, dc, vpX, vpY, 1UL);
            }
            VagMetalMarkRtWritten(r, rt);
            ++r->metalTriOk;
            g_sm2Diag[0] = 0x200;
            return TRUE;
        }
    }

    if ((g_stats.sm2Ok & 0xFFFUL) == 0UL) {
        VagRecordBatchDiag(ctx, rt, dc, declBlob, psBlob, FALSE, vsBlobOk);
        VagRecordSnap2(ctx, dc, ctx->vpX, ctx->vpY, 0UL);
    }
    ++g_perf.swvpDraw;
    elemCount = declBlob->count;
    if (elemCount > VAG_MAX_DECL_ELEMS) elemCount = VAG_MAX_DECL_ELEMS;
    for (i = 0; i < elemCount; ++i) {
        trElems[i].stream = declBlob->elems[i].stream;
        trElems[i].offset = declBlob->elems[i].offset;
        trElems[i].type = declBlob->elems[i].type;
        trElems[i].method = declBlob->elems[i].method;
        trElems[i].usage = declBlob->elems[i].usage;
        trElems[i].usageIndex = declBlob->elems[i].usageIndex;
    }

    vpX = ctx->vpX; vpY = ctx->vpY;
    vpW = ctx->vpW ? ctx->vpW : rt->width;
    vpH = ctx->vpH ? ctx->vpH : rt->height;


    {
        ULONG dsFmt = 0;
        ULONGLONG dsvId = VagMetalEnsureDepthStencil(ctx, rt, &dsFmt);
        VagMetalBindRt(r, dsvId);
        if (!VagMetalApplyDrawStates(ctx, rt, dsFmt)) return FALSE;
    }
    VagNptCmdRsSetViewport(r, vpX, vpY, vpW, vpH);
    VagNptCmdIaSetIl(r, ctx->sm2IlId);
    VagNptCmdIaSetVb(r, 0UL, ctx->sm2VbId, VAG_CANON_VTX_BYTES, 0UL);
    VagNptCmdIaSetTopology(r, VAG_D3D11_PRIMITIVE_TRIANGLELIST);
    VagNptCmdVsSetShader(r, ctx->sm2VsId);
    VagNptCmdPsSetShader(r, curPsId);
    VagNptCmdPsSetCb(r, 0UL, psFloatCb);
    VagNptCmdPsSetCb(r, 1UL, ctx->sm2PsCb1Id);
    VagNptCmdPsSetCb(r, 2UL, ctx->sm2PsCb2Id);

    for (i = 0; i < VAG_PS_SAMPLERS; ++i) {
        if (curPsUsesTex & (1UL << i)) {
            DWORD th = ctx->tss[i][VAG_TSS_TEXTUREMAP];
            VAG_SURF_ENTRY *ts = th ? FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, th) : NULL;
            ULONGLONG srvId = 0, sampId = 0;
            if (ts && ts->fpVidMem >= 0x10000UL &&
                VagMetalEnsureTexture(ctx, ts, &srvId) &&
                VagMetalGetSamplerId(ctx, i, &sampId)) {
                if (!VagNptCmdPsSetSrv(r, i, 1UL, srvId) ||
                    !VagNptCmdPsSetSampler(r, i, 1UL, sampId)) return FALSE;
            } else {
                ++g_stats.textureMiss;
                if (!VagNptCmdPsSetSrv(r, i, 1UL, 0)) return FALSE;
            }
        }
    }

    swvpBatchTris = dc->primCount < maxSwvpTrisBatch ? dc->primCount : maxSwvpTrisBatch;
    if (!dc->stride || dc->stride > 256UL ||
        swvpBatchTris > 0xFFFFFFFFUL / 3UL / dc->stride ||
        swvpBatchTris > 0xFFFFFFFFUL / 3UL / VAG_CANON_VTX_BYTES)
        return FALSE;
    convBuf = VagEnsureScratch(&ctx->swvpConvBuf, &ctx->swvpConvCap,
                               swvpBatchTris * 3UL * VAG_CANON_VTX_BYTES, 'vSmV');
    if (!convBuf) return FALSE;
    rawTri = VagEnsureScratch(&ctx->swvpRawBuf, &ctx->swvpRawCap,
                              swvpBatchTris * 3UL * dc->stride, 'rTmV');
    if (!rawTri) return FALSE;
    while (done < dc->primCount) {
        ULONG batchTris = dc->primCount - done;
        ULONG t, vCount;
        if (batchTris > maxSwvpTrisBatch) batchTris = maxSwvpTrisBatch;
        vCount = batchTris * 3UL;
        for (t = 0; t < batchTris; ++t) {
            const UCHAR *p0, *p1, *p2;
            if (!VagFetchTriVertices(dc, done + t, &p0, &p1, &p2)) {
                vCount = t * 3UL;
                break;
            }
            CopyBytesDD(rawTri + (t * 3UL + 0UL) * dc->stride, p0, dc->stride);
            CopyBytesDD(rawTri + (t * 3UL + 1UL) * dc->stride, p1, dc->stride);
            CopyBytesDD(rawTri + (t * 3UL + 2UL) * dc->stride, p2, dc->stride);
        }
        if (vCount != batchTris * 3UL ||
            !VagTr_ConvertSwvpVerts(rawTri, dc->stride, vCount,
                                    trElems, elemCount,
                                    vpX, vpY, vpW, vpH,
                                    &ctx->transforms, convBuf)) {
            g_sm2Diag[0] = 0x116;
            return FALSE;
        }
        if (!VagNptCmdUpdateBuffer(r, ctx->sm2VbId, 0UL, convBuf,
                                   vCount * VAG_CANON_VTX_BYTES) ||
            !VagNptCmdDraw(r, vCount, 0UL)) {
            g_sm2Diag[0] = 0x127;
            VagNptRingClose(r);
            return FALSE;
        }
        ++g_perf2.swvpBatches;
        g_perf2.swvpBytes += (ULONGLONG)(vCount * VAG_CANON_VTX_BYTES);
        ++r->pendingDraws;
        ++r->pendingSwvpDraws;
        {
            ULONG swvpDrawLim = (g_optFlags & VAG_OPT_BIG_SYNC_CAP) ? 8192UL : 2048UL;
            ULONG swvpByteLim = (g_optFlags & VAG_OPT_BIG_SYNC_CAP) ? (64UL * 1024UL * 1024UL) : (8UL * 1024UL * 1024UL);
            if (r->pendingSwvpDraws >= 512UL || r->pendingDraws >= swvpDrawLim ||
                r->pendingBytes >= swvpByteLim) {
                if (!VagNptCmdSyncGpu(r)) {
                    r->pendingDraws = 0;
                    r->pendingSwvpDraws = 0;
                    r->pendingFfDraws = 0;
                    r->pendingBytes = 0;
                    (VOID)VagNptCmdFlush(r);
                    (VOID)VagNptRingFlushWait(r, 500000UL);
                } else {
                    ++g_perf2.syncSwvp;
                }
            } else if ((r->pendingSwvpDraws & 63UL) == 0UL) {
                (VOID)VagNptCmdFlush(r);
            }
        }
        done += batchTris;
    }
    VagMetalMarkRtWritten(r, rt);
    ++r->metalTriOk;
    VagDbgStr("sm2 draw ok tris="); VagDbgHex(dc->primCount); VagDbgStr("\n");
    return TRUE;
}
#endif

static VOID VagLegacyTextureBlend(VAG_D3D_CTX *ctx, ULONG mode);
static VOID VagLegacyTextureFilter(VAG_D3D_CTX *ctx,ULONG state,ULONG value);

static VOID VagD3D_HandleDraw(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *rt,
                              const VAG_DRAW_CALL *dc)
{
    VAG_VTX_LAYOUT lay;
    DWORD savedTss[VAG_TSS_STATE_COUNT],savedStage1=0;
    BOOL overlay=FALSE;
    BOOL metalOk = FALSE;
    if (!ctx || !dc || !dc->vb || !dc->primCount || !dc->stride ||
        dc->primCount > 0xFFFFFUL || dc->vbStart >= dc->vbBytes ||
        dc->stride > dc->vbBytes - dc->vbStart)
        return;
    if (dc->userVbBytes &&
        (dc->stride < 12UL || dc->stride > 256UL ||
         dc->legacyVerts > dc->userVbBytes / dc->stride))
        return;
    /* Preserve actual stage state when old render-state macros are intermixed
     * with modern explicit TSS. Runtime may suppress redundant SetTSS calls. */
    if(!ctx->curPsHandle && !ctx->curVsFuncHandle && (ctx->legacyTextureOverride || ctx->legacyBlendMode)) {
        ULONG mode=ctx->legacyBlendMode;
        CopyBytesDD(savedTss,ctx->tss[0],sizeof(savedTss));
        savedStage1=ctx->tss[1][VAG_TSS_COLOROP];overlay=TRUE;
        if(ctx->legacyTextureOverride)ctx->tss[0][VAG_TSS_TEXTUREMAP]=ctx->rs[1];
        if(ctx->tss[0][VAG_TSS_TEXTUREMAP] && mode) {
            VagLegacyTextureBlend(ctx,mode);
            if(ctx->legacySamplerMask&1UL)VagLegacyTextureFilter(ctx,17UL,ctx->rs[17]);
            if(ctx->legacySamplerMask&2UL)VagLegacyTextureFilter(ctx,18UL,ctx->rs[18]);
            if(ctx->legacySamplerMask&4UL)VagLegacyTextureFilter(ctx,44UL,ctx->legacyAddressU);
            if(ctx->legacySamplerMask&8UL)VagLegacyTextureFilter(ctx,45UL,ctx->legacyAddressV);
        }
    }
    VagGetVtxLayout(ctx->fvf, dc->stride, &lay);
#if VAG_METAL_CLEAR && VAG_METAL_DRAW
    if (ctx->curPsHandle || ctx->curVsFuncHandle) {
        metalOk = VagMetalDrawSm2Ps(ctx, rt, dc);
        if (metalOk) ++g_stats.sm2Ok;
        else if (!ctx->curPsHandle) {
            VagFixedDeclLayout(ctx, dc->stride, &lay);
            metalOk = VagMetalDraw(ctx, rt, dc, &lay);
            if (metalOk) ++g_perf.ffDraw;
        } else {
            ++g_stats.sm2Fallback;
            g_stats.lastStep = g_sm2Diag[0];
        }
    } else {
        VagFixedDeclLayout(ctx, dc->stride, &lay);
        metalOk = VagMetalDraw(ctx, rt, dc, &lay);
        if (metalOk) ++g_perf.ffDraw;
    }
#endif
    if (!metalOk) {
        VagPrepareCpuWrite(ctx, rt);
        VagRasterPrimitivesEx(ctx, rt, dc, &lay);
        if (VagIsR32fCubeFace(rt)) ++rt->version;
    }
    if(overlay){CopyBytesDD(ctx->tss[0],savedTss,sizeof(savedTss));ctx->tss[1][VAG_TSS_COLOROP]=savedStage1;}
}

static DWORD APIENTRY VagD3D_ValidateTextureStageState(LPD3DNTHAL_VALIDATETEXTURESTAGESTATEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->dwNumPasses = 1;
    d->ddrval = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

#ifdef D3DNTHALDP2_USERMEMVERTICES
#define VAG_DP2_USERMEMVERTICES D3DNTHALDP2_USERMEMVERTICES
#else
#define VAG_DP2_USERMEMVERTICES 0x00000001UL
#endif

typedef struct {
    const UCHAR *base;
    ULONG bytes;
    ULONG start;
    BOOL userMem;
} VAG_DP2_VB_RANGE;

static BOOL VagDp2VbRange(VAG_D3D_CTX *ctx, LPD3DNTHAL_DRAWPRIMITIVES2DATA d,
                           ULONG stride, const UCHAR *userVb, ULONG userBytes,
                           VAG_DP2_VB_RANGE *range)
{
    VAG_SURF_ENTRY *vbs;
    ULONG_PTR address;
    if (!stride) return FALSE;
    vbs = FindSurfaceOwnedScoped(ctx->ownerProcess, ctx->ddlcl, ctx->vbHandle);
    range->start = 0UL;
    range->userMem = FALSE;
    if (vbs && vbs->fpVidMem >= 0x10000UL) {
        range->base = (const UCHAR *)vbs->fpVidMem;
        range->bytes = vbs->bufBytes;
        range->start = ctx->vbOffset;
    } else if (d->dwFlags & VAG_DP2_USERMEMVERTICES) {
        range->base = userVb;
        range->bytes = userBytes;
        range->userMem = TRUE;
    } else {
        /* The legacy current VB can arrive directly in the callback rather
         * than in a SETSTREAMSOURCE binding. The DDI's valid vertex range
         * begins at dwVertexOffset and has dwVertexLength vertices. */
        const DD_SURFACE_LOCAL *local = d->lpDDVertex;
        const DD_SURFACE_GLOBAL *g;
        ULONG capacity = 0;
        if ((ULONG_PTR)local < 0x10000UL || !(g = local->lpGbl) ||
            g->fpVidMem < 0x10000UL ||
            d->dwVertexOffset > 0xFFFFFFFFUL - g->fpVidMem ||
            d->dwVertexLength > 0xFFFFFFFFUL / stride)
            return FALSE;
        range->base = (const UCHAR *)g->fpVidMem + d->dwVertexOffset;
        range->bytes = d->dwVertexLength * stride;
        if (local->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER)
            capacity = g->dwUserMemSize ? g->dwUserMemSize :
                       (g->lPitch > 0 ? (ULONG)g->lPitch : 0UL);
        if (capacity) {
            if (d->dwVertexOffset >= capacity) return FALSE;
            capacity -= d->dwVertexOffset;
            if (range->bytes > capacity) range->bytes = capacity;
        }
    }
    address = (ULONG_PTR)range->base;
    return address && range->start < range->bytes &&
           range->bytes <= 0xFFFFFFFFUL - address;
}

static VOID VagDp2SetDrawVertex(VAG_DRAW_CALL *dc, const VAG_DP2_VB_RANGE *range,
                                ULONGLONG off)
{
    dc->vb = NULL;
    dc->vbBytes = range->bytes;
    dc->vbStart = range->start;
    dc->userVbBytes = 0;
    if (off >= range->bytes - range->start) return;
    dc->vbStart += (ULONG)off;
    dc->vb = range->base + dc->vbStart;
    if (range->userMem) dc->userVbBytes = dc->vbBytes - dc->vbStart;
}

/* TEXBLT coordinates are pixels even when storage is 4x4 blocks. */
ULONG g_bcDiag[8] = {0};

static VOID VagCopyBC(VAG_SURF_ENTRY *dst, VAG_SURF_ENTRY *src, const DWORD *tb)
{
    ULONG dx = tb[2], dy = tb[3], x = tb[4], y = tb[5], w, h, bytes, row;
    ULONG block = src->bc == 71 ? 8UL : 16UL;
    ULONG srcW = src->width, srcH = src->height;
    /* XP d3d9.dll stores system-memory BC surfaces as (rowBytes, blockRows)
     * while DP2TEXBLT rects are in texels. Normalize to texel bounds. */
    if (src->pitch > 0 && srcW == (ULONG)src->pitch && srcH == (dst->height + 3UL) / 4UL) {
        srcW = (srcW / block) * 4UL;
        srcH = srcH * 4UL;
    } else if (srcH * 4UL == dst->height && tb[7] > srcH && tb[7] <= dst->height) {
        srcH = dst->height;
        if (srcW == (ULONG)src->pitch) srcW = (srcW / block) * 4UL;
    }
    g_bcDiag[0] = 1;
    g_bcDiag[1] = (dst->bc << 16) | (src->bc & 0xFFFFUL);
    g_bcDiag[2] = tb[6];
    g_bcDiag[3] = tb[7];
    g_bcDiag[4] = (ULONG)src->pitch;
    g_bcDiag[5] = (ULONG)dst->pitch;
    g_bcDiag[6] = (src->fpVidMem >= 0x10000UL) ? *(const ULONG *)src->fpVidMem : 0;
    g_bcDiag[7] = (dx << 16) | (dy & 0xFFFFUL);
    if (dst->bc != src->bc || !src->bc || ((dx | dy | x | y) & 3UL) ||
        tb[6] <= x || tb[7] <= y || tb[6] > srcW || tb[7] > srcH ||
        dx >= dst->width || dy >= dst->height || dst->pitch <= 0 || src->pitch <= 0) {
        ULONG why = 0;
        if (dst->bc != src->bc) why |= 1UL;
        if (!src->bc) why |= 2UL;
        if ((dx | dy | x | y) & 3UL) why |= 4UL;
        if (tb[6] <= x || tb[7] <= y) why |= 8UL;
        if (tb[6] > srcW) why |= 0x10UL;
        if (tb[7] > srcH) why |= 0x20UL;
        if (dx >= dst->width || dy >= dst->height) why |= 0x40UL;
        if (dst->pitch <= 0 || src->pitch <= 0) why |= 0x80UL;
        g_bcDiag[0] = 0xE100UL | why;
        g_bcDiag[2] = srcW;
        g_bcDiag[3] = srcH;
        g_bcDiag[6] = (x << 16) | (y & 0xFFFFUL);
        g_bcDiag[7] = (tb[6] << 16) | (tb[7] & 0xFFFFUL);
        return;
    }
    w = tb[6] - x;
    h = tb[7] - y;
    if (w > dst->width - dx || h > dst->height - dy) { g_bcDiag[0] = 0xE2; return; }
    bytes = ((w + 3UL) / 4UL) * block;
    if (bytes + (dx / 4UL) * block > (ULONG)dst->pitch ||
        bytes + (x / 4UL) * block > (ULONG)src->pitch) { g_bcDiag[0] = 0xE3; return; }
    for (row = 0; row < (h + 3UL) / 4UL; ++row)
        CopyBytesDD((PUCHAR)dst->fpVidMem + (dy / 4UL + row) * dst->pitch + dx / 4UL * block,
                    (PUCHAR)src->fpVidMem + (y / 4UL + row) * src->pitch + x / 4UL * block, bytes);
    ++dst->version;
    g_bcDiag[0] = 0x200;
}

/* Only full managed 2D uploads into lightweight video textures.  Copy
 * the validated system-memory chain during TEXBLT, never retain its pointers. */
static BOOL VagReadProcessBytes(HANDLE miniport, PUCHAR dst, const UCHAR *src, ULONG size)
{
    ULONG off = 0;
    ULONG_PTR address = (ULONG_PTR)src;
#ifdef VAG_XP_LAB_ESCAPES
    LONGLONG start=VagRegistryProfileStart();
#endif
    if (!miniport || !dst || !size || address < 0x10000UL || size > 0xffffffffUL - address)
        return FALSE;
    while (off < size) {
        VAG_USERMEM_COPY_REQ req;
        ULONG got = 0, n = size - off;
        if (n > VAG_USERMEM_COPY_MAX) n = VAG_USERMEM_COPY_MAX;
        req.address = (ULONG)address + off;
        req.bytes = n;
        if (EngDeviceIoControl(miniport, VAG_USERMEM_COPY_IOCTL,
                               &req, sizeof(req), dst + off, n, &got) || got != n)
            break;
        off += n;
    }
#ifdef VAG_XP_LAB_ESCAPES
    if (start) {
        ULONG stripe=VagOwnerStripe(EngGetCurrentProcessId());
        if (EngIsSemaphoreOwnedByCurrentThread(g_ownerScopes[stripe])) {
            ++g_registryProfile[stripe].userCopies;
            g_registryProfile[stripe].userCopyBytes += off;
            g_registryProfile[stripe].userCopyTicks += VagRegistryProfileElapsed(start);
        }
    }
#endif
    return off == size;
}

static BOOL VagCopyMipChain(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *dst, VAG_SURF_ENTRY *src, const DWORD *tb)
{
    PDD_SURFACE_LOCAL node, seen[14];
    const UCHAR *data[14];
    ULONG pitches[14], widths[14], rows[14];
    ULONG n,w,h,level,bytes,total=0,off=0,i;
    PUCHAR copy;
    if (!ctx || !ctx->miniport || !dst || !src || dst==src ||
        ctx->ownerProcess != EngGetCurrentProcessId() ||
        src->ownerProcess != ctx->ownerProcess || dst->ownerProcess != ctx->ownerProcess ||
        !(dst->caps2 & 0x00400000UL) || (dst->caps2 & (DDSCAPS2_CUBEMAP|DDSCAPS2_VOLUME)) ||
        !(src->ddsCaps & DDSCAPS_SYSTEMMEMORY) || !(src->ddsCaps & DDSCAPS_MIPMAP) ||
        (src->caps2 & (DDSCAPS2_CUBEMAP|DDSCAPS2_VOLUME)) ||
        !src->lcl || !src->lcl->lpSurfMore || !dst->width || !dst->height ||
        dst->width>8192UL || dst->height>8192UL || src->dxgiFmt!=dst->dxgiFmt ||
        src->encoding!=dst->encoding || src->bpp!=dst->bpp || src->bc!=dst->bc ||
        tb[2] || tb[3] || tb[4] || tb[5] || tb[6]!=dst->width || tb[7]!=dst->height) return FALSE;
    n=src->lcl->lpSurfMore->dwMipMapCount;
    if (n<2UL || n>14UL) return FALSE;
    w=dst->width; h=dst->height;
    bytes=dst->bc?(dst->bc==71UL?8UL:16UL):dst->bpp/8UL;
    if (!bytes || bytes>16UL) return FALSE;
    node=src->lcl; seen[0]=node;
    for(level=1;level<n;++level){
        PDD_ATTACHLIST a; PDD_SURFACE_LOCAL candidate=NULL;
        ULONG pitch, r, k, count=0;
        if(w==1UL && h==1UL)return FALSE;
        w=w>1UL?w>>1:1UL; h=h>1UL?h>>1:1UL;
        pitch=(dst->bc?(w+3UL)/4UL:w)*bytes; r=dst->bc?(h+3UL)/4UL:h;
        for(a=node->lpAttachList;a && count++<16UL;a=a->lpLink){
            PDD_SURFACE_LOCAL l=a->lpAttached; PDD_SURFACE_GLOBAL g; ULONG fmt,bpp,bc,enc;
            if(!l || !l->lpSurfMore || !(g=l->lpGbl) ||
               !(l->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) || !(l->ddsCaps.dwCaps & DDSCAPS_MIPMAP) ||
               !(l->lpSurfMore->ddsCapsEx.dwCaps2 & 0x00010000UL) ||
               g->fpVidMem<0x10000UL || g->lPitch<(LONG)pitch || (ULONG)g->lPitch>0x7fffffffUL/r)continue;
            for(k=0;k<level;++k)if(seen[k]==l)break;
            if(k<level)continue;
            VagSurfaceFormatInfo(g,32UL,&fmt,&bpp,&bc,&enc);
            if(fmt!=dst->dxgiFmt || bpp!=dst->bpp || bc!=dst->bc || enc!=dst->encoding)continue;
            if(!((g->wWidth==w && g->wHeight==h) ||
                 (dst->bc && g->wWidth==(ULONG)g->lPitch && g->wHeight==r)))continue;
            if(candidate)return FALSE;
            candidate=l;
        }
        if(!candidate)return FALSE;
        node=candidate;seen[level]=node;
        data[level]=(const UCHAR *)node->lpGbl->fpVidMem;
        pitches[level]=(ULONG)node->lpGbl->lPitch;
        widths[level]=pitch;rows[level]=r;
        if(pitch>0x4000000UL/r || total>0x4000000UL-pitch*r)return FALSE;
        total+=pitch*r;
    }
    if (!VagReserveMipBytes(total)) return FALSE;
    copy = (PUCHAR)EngAllocMem(0,total,'mgaV');
    if (!copy) { VagReleaseMipBytes(total); return FALSE; }
    for(level=1;level<n;++level) {
        ULONG_PTR address = (ULONG_PTR)data[level];
        if (pitches[level] == widths[level]) {
            ULONG size = widths[level] * rows[level];
            if (!VagReadProcessBytes(ctx->miniport, copy+off, data[level], size)) goto failed;
            off += size;
        } else {
            if ((rows[level]-1UL)*pitches[level] > 0xffffffffUL-address) goto failed;
            for(i=0;i<rows[level];++i) {
                if (!VagReadProcessBytes(ctx->miniport, copy+off,
                                         data[level]+i*pitches[level], widths[level])) goto failed;
                off += widths[level];
            }
        }
    }
    VagDropMipChain(dst);
    dst->mipData=copy;dst->mipCount=n;dst->mipBytes=total;
    VagNoteOwnedAlloc(total);
    if(!++dst->mipVersion)++dst->mipVersion;
    return TRUE;
failed:
    EngFreeMem(copy);
    VagReleaseMipBytes(total);
    return FALSE;
}

static VOID VagCopyTexRect(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *dst,
                           VAG_SURF_ENTRY *src, const DWORD *tb)
{
    if (dst && src && (dst->bc || src->bc)) {
        if (dst->fpVidMem >= 0x10000UL && src->fpVidMem >= 0x10000UL)
            VagCopyBC(dst, src, tb);
        return;
    }
    if (dst && src && dst->fpVidMem >= 0x10000UL &&
        src->fpVidMem >= 0x10000UL && dst->bpp == src->bpp &&
        (dst->bpp == 128 || dst->bpp == 64 || dst->bpp == 32 || dst->bpp == 16 || dst->bpp == 8) &&
        dst->pitch >= (LONG)(dst->width * (dst->bpp / 8)) &&
        src->pitch >= (LONG)(src->width * (src->bpp / 8))) {
        LONG dstX = (LONG)tb[2];
        LONG dstY = (LONG)tb[3];
        LONG srcL = (LONG)tb[4];
        LONG srcT = (LONG)tb[5];
        LONG srcR = (LONG)tb[6];
        LONG srcB = (LONG)tb[7];
        LONG w = srcR - srcL;
        LONG h = srcB - srcT;
        LONG row;
        ULONG bppBytes = dst->bpp / 8UL;
        UCHAR *dstBase = (UCHAR *)dst->fpVidMem;
        const UCHAR *srcBase = (const UCHAR *)src->fpVidMem;
        {
            ULONGLONG b0 = g_transfers[VAG_READ_BLT].count;
            if (!VagSyncRtForCpu(ctx, src, FALSE, VAG_READ_BLT) ||
                !VagSyncRtForCpu(ctx, dst, TRUE, VAG_READ_BLT))
                return;
            if (g_transfers[VAG_READ_BLT].count > b0) {
                g_bltDiag[2] += (ULONG)(g_transfers[VAG_READ_BLT].count - b0);
                g_bltDiag[13] = ((ULONG)w << 16) | ((ULONG)h & 0xFFFFUL);
            }
        }
        for (row = 0; row < h; ++row) {
            LONG dy = dstY + row;
            LONG sy = srcT + row;
            LONG sx0 = srcL;
            LONG dx0 = dstX;
            LONG copyPx = w;
            if (dy < 0 || dy >= (LONG)dst->height ||
                sy < 0 || sy >= (LONG)src->height) continue;
            if (sx0 < 0) { dx0 -= sx0; copyPx += sx0; sx0 = 0; }
            if (sx0 + copyPx > (LONG)src->width) copyPx = (LONG)src->width - sx0;
            if (dx0 < 0) { sx0 -= dx0; copyPx += dx0; dx0 = 0; }
            if (dx0 + copyPx > (LONG)dst->width) copyPx = (LONG)dst->width - dx0;
            if (copyPx <= 0) continue;
            CopyBytesDD(dstBase + dy * dst->pitch + dx0 * (LONG)bppBytes,
                        srcBase + sy * src->pitch + sx0 * (LONG)bppBytes,
                        (SIZE_T)copyPx * bppBytes);
        }
        dst->version++;
    }
}

/* D3DHAL_DP2BLT: support level-zero, equal-size copies. A rendered source
 * must be made CPU-visible before copying into a display or texture surface. */
static ULONGLONG VagFindGpuSurfTexId(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *se,
                                     ULONG *outDxgiFmt, BOOL *outIsRtDirty,
                                     ULONG *outPoolIdx)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG i;
    if (outDxgiFmt) *outDxgiFmt = 0;
    if (outIsRtDirty) *outIsRtDirty = FALSE;
    if (outPoolIdx) *outPoolIdx = 0xFFFFFFFFUL;
    if (!r->open || !se) return 0;
    if (r->rtTexId && r->rtValid && r->rtHandle == se->handle && r->rtGen == se->gen) {
        if (outDxgiFmt) *outDxgiFmt = r->rtDxgiFmt;
        if (outIsRtDirty) *outIsRtDirty = r->rtDirty;
        if (outPoolIdx) *outPoolIdx = VAG_NPT_RT_POOL;
        return r->rtTexId;
    }
    for (i = 0; i < VAG_NPT_RT_POOL; ++i) {
        const VAG_NPT_RT_SLOT *ps = &r->rtPool[i];
        if (ps->rtTexId && ps->rtValid && ps->rtHandle == se->handle && ps->rtGen == se->gen) {
            if (outDxgiFmt) *outDxgiFmt = ps->rtDxgiFmt;
            if (outIsRtDirty) *outIsRtDirty = ps->rtDirty;
            if (outPoolIdx) *outPoolIdx = i;
            return ps->rtTexId;
        }
    }
    if (se->texCacheIdx >= 0 && (ULONG)se->texCacheIdx < VAG_NPT_TEX_CACHE) {
        const VAG_NPT_TEX_ENTRY *te = &r->texCache[se->texCacheIdx];
        if (te->texId && te->handle == se->handle && te->gen == se->gen) {
            if (outDxgiFmt) *outDxgiFmt = te->dxgiFmt;
            return te->texId;
        }
    }
    return 0;
}

static ULONGLONG VagFindGpuSurfViews(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *se,
                                     ULONG *outDxgiFmt, ULONGLONG *outSrvId,
                                     ULONGLONG *outRtvId, ULONG *outPoolIdx)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONG i;
    if (outDxgiFmt) *outDxgiFmt = 0;
    if (outSrvId) *outSrvId = 0;
    if (outRtvId) *outRtvId = 0;
    if (outPoolIdx) *outPoolIdx = 0xFFFFFFFFUL;
    if (!r->open || !se) return 0;
    if (r->rtTexId && r->rtValid && r->rtHandle == se->handle && r->rtGen == se->gen) {
        if (outDxgiFmt) *outDxgiFmt = r->rtDxgiFmt;
        if (outSrvId) *outSrvId = r->rtSrvId;
        if (outRtvId) *outRtvId = r->rtvId;
        if (outPoolIdx) *outPoolIdx = VAG_NPT_RT_POOL;
        return r->rtTexId;
    }
    for (i = 0; i < VAG_NPT_RT_POOL; ++i) {
        const VAG_NPT_RT_SLOT *ps = &r->rtPool[i];
        if (ps->rtTexId && ps->rtValid && ps->rtHandle == se->handle && ps->rtGen == se->gen) {
            if (outDxgiFmt) *outDxgiFmt = ps->rtDxgiFmt;
            if (outSrvId) *outSrvId = ps->rtSrvId;
            if (outRtvId) *outRtvId = ps->rtvId;
            if (outPoolIdx) *outPoolIdx = i;
            return ps->rtTexId;
        }
    }
    if (se->texCacheIdx >= 0 && (ULONG)se->texCacheIdx < VAG_NPT_TEX_CACHE) {
        const VAG_NPT_TEX_ENTRY *te = &r->texCache[se->texCacheIdx];
        if (te->texId && te->handle == se->handle && te->gen == se->gen) {
            if (outDxgiFmt) *outDxgiFmt = te->dxgiFmt;
            if (outSrvId) *outSrvId = te->srvId;
            return te->texId;
        }
    }
    return 0;
}

static BOOL VagMetalStretchRect2d(VAG_D3D_CTX *ctx,
                                  ULONGLONG sSrv, ULONGLONG dRtv, ULONGLONG dSrv,
                                  ULONG srcL, ULONG srcT, ULONG srcR, ULONG srcB,
                                  ULONG srcW, ULONG srcH,
                                  ULONG dstX, ULONG dstY, ULONG dstW, ULONG dstH)
{
    VAG_NPT_RING *r = &ctx->nptRing;
    ULONGLONG psId = 0;
    ULONG s;
    if (!r->open || !r->devReady || !sSrv || !dRtv || !srcW || !srcH || !dstW || !dstH)
        return FALSE;
    if (!VagMetalEnsurePipeline(ctx)) return FALSE;
    if (!VagMetalEnsurePs(ctx, 2UL, 0UL, &psId)) return FALSE;
    if (!r->stretchVbId) {
        if (!VagNptCmdCreateBufferPublic(r, (ULONG)(6 * 9 * 4),
                                         VAG_D3D11_USAGE_DEFAULT,
                                         VAG_D3D11_BIND_VERTEX_BUFFER,
                                         0UL, &r->stretchVbId))
            return FALSE;
        r->stretchLastValid = FALSE;
    }
    if (!r->stretchSampId) {
        if (!VagNptCmdCreateSampler(r, 0x15UL, 3UL, 3UL, 1UL, 0UL, TRUE, &r->stretchSampId))
            return FALSE;
    }
    if (!r->stretchLastValid ||
        r->stretchLastRect[0] != srcL || r->stretchLastRect[1] != srcT ||
        r->stretchLastRect[2] != srcR || r->stretchLastRect[3] != srcB ||
        r->stretchLastRect[4] != srcW || r->stretchLastRect[5] != srcH) {
        DWORD verts[6 * 9];
        if (!VagTr_FillStretchVerts(srcL, srcT, srcR, srcB, srcW, srcH, verts))
            return FALSE;
        if (!VagNptCmdUpdateBuffer(r, r->stretchVbId, 0UL, verts, (ULONG)sizeof(verts)))
            return FALSE;
        r->stretchLastRect[0] = srcL;
        r->stretchLastRect[1] = srcT;
        r->stretchLastRect[2] = srcR;
        r->stretchLastRect[3] = srcB;
        r->stretchLastRect[4] = srcW;
        r->stretchLastRect[5] = srcH;
        r->stretchLastValid = TRUE;
    }
    if (dSrv) {
        for (s = 0; s < 16UL; ++s) {
            if (r->boundSrvValid[s] && r->boundSrv[s] == dSrv)
                (VOID)VagNptCmdPsSetSrv(r, s, 1UL, 0);
        }
        for (s = 0; s < 4UL; ++s) {
            if (r->boundVsSrvValid[s] && r->boundVsSrv[s] == dSrv)
                (VOID)VagNptCmdVsSetSrv(r, s, 1UL, 0);
        }
    }
    if (!VagMetalApplyClearStates(ctx) ||
        !VagNptCmdOmSetRt(r, dRtv, 0) ||
        !VagNptCmdRsSetViewport(r, dstX, dstY, dstW, dstH) ||
        !VagNptCmdIaSetIl(r, r->ilId) ||
        !VagNptCmdIaSetVb(r, 0UL, r->stretchVbId, (ULONG)(9 * 4), 0UL) ||
        !VagNptCmdIaSetTopology(r, VAG_D3D11_PRIMITIVE_TRIANGLELIST) ||
        !VagNptCmdVsSetShader(r, r->vsId) ||
        !VagNptCmdPsSetShader(r, psId) ||
        !VagNptCmdPsSetSampler(r, 0UL, 1UL, r->stretchSampId) ||
        !VagNptCmdPsSetSrv(r, 0UL, 1UL, sSrv) ||
        !VagNptCmdDraw(r, 6UL, 0UL)) {
        return FALSE;
    }
    (VOID)VagNptCmdPsSetSrv(r, 0UL, 1UL, 0);
    r->lastSrvId = 0;
    r->lastSampId = r->stretchSampId;
    return TRUE;
}

/* Preserve existing no-op behavior for unsupported/invalid blit variants.
 * A failed GPU readback, however, must not be reported as a completed copy. */
static HRESULT VagDp2Blt(VAG_D3D_CTX *ctx, const DWORD *b)
{
    VAG_SURF_ENTRY *src = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, b[0]);
    VAG_SURF_ENTRY *dst = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, b[6]);
    ULONG bytes, rows, i, srcW, srcH, dstW, dstH;
    PUCHAR from, to;
    if (!src || !dst || src == dst || b[5] || b[11] ||
        b[3] <= b[1] || b[4] <= b[2] || b[9] <= b[7] || b[10] <= b[8] ||
        b[3] > src->width || b[4] > src->height || b[9] > dst->width || b[10] > dst->height) return DD_OK;
    srcW = b[3] - b[1]; srcH = b[4] - b[2];
    dstW = b[9] - b[7]; dstH = b[10] - b[8];
    if (src->bc || dst->bc) {
        DWORD tb[8];
        if (srcW != dstW || srcH != dstH) return DD_OK;
        if (dst->fpVidMem < 0x10000UL || src->fpVidMem < 0x10000UL) return DD_OK;
        tb[2] = b[7]; tb[3] = b[8];
        for (i = 0; i < 4; ++i) tb[4+i] = b[1+i];
        VagCopyBC(dst, src, tb);
        return DD_OK;
    }
    /* Fast path: GPU-to-GPU StretchRect (equal-size CopyResource/CopyTex2dRegion,
     * or resized 2D blit via fullscreen quad using mode-2 texture-only PS). */
    {
        ULONG missReason = 0;
        ULONG sFmt = 0, dFmt = 0, dPool = 0xFFFFFFFFUL;
        ULONGLONG sTex = 0, dTex = 0, sSrv = 0, dSrv = 0, dRtv = 0;
        if (!ctx->nptRing.open || !ctx->nptRing.devReady ||
            !src->dxgiFmt || src->dxgiFmt != dst->dxgiFmt ||
            (src->bpp != 16 && src->bpp != 32 && src->bpp != 64 && src->bpp != 128) ||
            (src->caps2 & (DDSCAPS2_CUBEMAP | DDSCAPS2_VOLUME)) ||
            (dst->caps2 & (DDSCAPS2_CUBEMAP | DDSCAPS2_VOLUME))) {
            missReason = 4;
        } else {
            sTex = VagFindGpuSurfViews(ctx, src, &sFmt, &sSrv, NULL, NULL);
            dTex = VagFindGpuSurfViews(ctx, dst, &dFmt, &dSrv, &dRtv, &dPool);
            if (!sTex && src->fpVidMem >= 0x10000UL) {
                ULONGLONG ensureSrv = 0;
                if (VagMetalEnsureTexture(ctx, src, &ensureSrv))
                    sTex = VagFindGpuSurfViews(ctx, src, &sFmt, &sSrv, NULL, NULL);
            }
            if (!sTex) {
                missReason = 2;
            } else if (!dTex || dPool == 0xFFFFFFFFUL) {
                missReason = 3;
            } else if (sFmt != dFmt || sTex == dTex) {
                missReason = 4;
            } else if (srcW == dstW && srcH == dstH) {
                BOOL full = (b[1] == 0 && b[2] == 0 && b[3] == src->width && b[4] == src->height &&
                             b[7] == 0 && b[8] == 0 && b[9] == dst->width && b[10] == dst->height);
                BOOL ok;
                if (full && (!src->mipData || src->mipCount<=1UL)) {
                    ok = VagNptCmdCopyResource(&ctx->nptRing, dTex, sTex);
                } else {
                    RECT box;
                    box.left = (LONG)b[1]; box.top = (LONG)b[2];
                    box.right = (LONG)b[3]; box.bottom = (LONG)b[4];
                    ok = VagNptCmdCopyTex2dRegion(&ctx->nptRing, dTex, 0UL, b[7], b[8],
                                                  sTex, 0UL, &box);
                }
                if (ok) {
                    if (dPool == VAG_NPT_RT_POOL) {
                        ctx->nptRing.rtValid = TRUE;
                        ctx->nptRing.rtDirty = TRUE;
                    } else if (dPool < VAG_NPT_RT_POOL) {
                        ctx->nptRing.rtPool[dPool].rtValid = TRUE;
                        ctx->nptRing.rtPool[dPool].rtDirty = TRUE;
                    }
                    ++g_bltDiag[4];
                    ++dst->version;
                    return DD_OK;
                }
                missReason = 4;
            } else if (sSrv && dRtv &&
                       VagMetalStretchRect2d(ctx, sSrv, dRtv, dSrv,
                                             b[1], b[2], b[3], b[4],
                                             src->width, src->height,
                                             b[7], b[8], dstW, dstH)) {
                if (dPool == VAG_NPT_RT_POOL) {
                    ctx->nptRing.rtValid = TRUE;
                    ctx->nptRing.rtDirty = TRUE;
                } else if (dPool < VAG_NPT_RT_POOL) {
                    ctx->nptRing.rtPool[dPool].rtValid = TRUE;
                    ctx->nptRing.rtPool[dPool].rtDirty = TRUE;
                }
                ++g_bltDiag[4];
                ++dst->version;
                return DD_OK;
            } else {
                missReason = 1;
            }
        }
        ++g_bltDiag[15];
        if (missReason == 1) ++g_bltDiag[5];
        else if (missReason == 2) ++g_bltDiag[6];
        else if (missReason == 3) ++g_bltDiag[7];
        else if (missReason == 4) ++g_bltDiag[8];
        from = VagRtCpuPtr(src);
        to = VagRtCpuPtr(dst);
        if (!from || !to || from == to || src->bpp != dst->bpp ||
            (src->bpp != 8 && src->bpp != 16 && src->bpp != 32 && src->bpp != 64 && src->bpp != 128)) return DD_OK;
        bytes = src->bpp / 8UL;
        rows = b[4] - b[2];
        if (src->pitch < (LONG)(src->width * bytes) ||
            dst->pitch < (LONG)(dst->width * bytes)) return DD_OK;
        {
            ULONGLONG b0 = g_transfers[VAG_READ_BLT].count;
            if (!VagSyncRtForCpu(ctx, src, FALSE, VAG_READ_BLT) ||
                !VagSyncRtForCpu(ctx, dst, TRUE, VAG_READ_BLT))
                return (HRESULT)0x88760827UL; /* D3DERR_DRIVERINTERNALERROR */
            if (g_transfers[VAG_READ_BLT].count > b0) {
                g_bltDiag[3] += (ULONG)(g_transfers[VAG_READ_BLT].count - b0);
                g_bltDiag[9] = (srcW << 16) | (srcH & 0xFFFFUL);
                g_bltDiag[10] = (dstW << 16) | (dstH & 0xFFFFUL);
                g_bltDiag[11] = ((src->dxgiFmt & 0xFFFFUL) << 16) | (dst->dxgiFmt & 0xFFFFUL);
                g_bltDiag[12] = ((src->bpp & 0xFFUL) << 24) | ((dst->bpp & 0xFFUL) << 16) |
                                (missReason << 12) |
                                (sTex ? 1UL : 0UL) | (dTex ? 2UL : 0UL) |
                                (dPool == 0xFFFFFFFFUL ? 4UL : 0UL) |
                                ((srcW == dstW && srcH == dstH) ? 8UL : 0UL) |
                                ((src->caps2 & DDSCAPS2_CUBEMAP) ? 16UL : 0UL) |
                                ((src->caps2 & DDSCAPS2_VOLUME) ? 32UL : 0UL);
            }
        }
    }
    if (srcW == dstW && srcH == dstH) {
        for (i = 0; i < rows; ++i)
            CopyBytesDD(to + (b[8] + i) * dst->pitch + b[7] * bytes,
                        from + (b[2] + i) * src->pitch + b[1] * bytes, dstW * bytes);
    } else {
        ULONG yAcc = 0, sy = b[2];
        for (i = 0; i < dstH; ++i) {
            PUCHAR outRow = to + (b[8] + i) * dst->pitch + b[7] * bytes;
            const UCHAR *inRow = from + sy * src->pitch;
            ULONG xAcc = 0, sx = b[1], x;
            for (x = 0; x < dstW; ++x) {
                CopyBytesDD(outRow + x * bytes, inRow + sx * bytes, bytes);
                xAcc += srcW;
                while (xAcc >= dstW) { xAcc -= dstW; ++sx; }
            }
            yAcc += srcH;
            while (yAcc >= dstH) { yAcc -= dstH; ++sy; }
        }
    }
    ++dst->version;
    return DD_OK;
}

static VAG_SURF_ENTRY *VagCurrentTarget(VAG_D3D_CTX *ctx)
{
    VAG_SURF_ENTRY *rt = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, ctx->rtHandle);
    if (!rt) ++g_detail.noRt;
    return rt;
}

static VAG_STATEBLOCK *VagSbGet(VAG_D3D_CTX *ctx, DWORD handle, BOOL create)
{
    ULONG i, freeIdx = VAG_MAX_SBLOCKS;
    if (!ctx || !handle) return NULL;
    if (!ctx->sblocks) {
        if (!create) return NULL;
        ctx->sblocks = (VAG_STATEBLOCK *)EngAllocMem(FL_ZERO_MEMORY,
            sizeof(VAG_STATEBLOCK) * VAG_MAX_SBLOCKS, 'bSVg');
        if (!ctx->sblocks) return NULL;
    }
    for (i = 0; i < VAG_MAX_SBLOCKS; ++i) {
        if (ctx->sblocks[i].used && ctx->sblocks[i].handle == handle)
            return &ctx->sblocks[i];
        if (!ctx->sblocks[i].used && freeIdx == VAG_MAX_SBLOCKS)
            freeIdx = i;
    }
    if (!create || freeIdx == VAG_MAX_SBLOCKS) return NULL;
    ZeroBytes(&ctx->sblocks[freeIdx], sizeof(VAG_STATEBLOCK));
    ctx->sblocks[freeIdx].used = TRUE;
    ctx->sblocks[freeIdx].handle = handle;
    return &ctx->sblocks[freeIdx];
}

static VOID VagSbRecord(VAG_D3D_CTX *ctx, UCHAR kind, UCHAR stage, USHORT state, DWORD val)
{
    VAG_STATEBLOCK *sb;
    ULONG i;
    if (!ctx || !ctx->recordingSbHandle) return;
    sb = VagSbGet(ctx, ctx->recordingSbHandle, TRUE);
    if (!sb) return;
    for (i = 0; i < sb->count; ++i) {
        if (sb->items[i].kind == kind && sb->items[i].stage == stage && sb->items[i].state == state) {
            sb->items[i].value = val;
            return;
        }
    }
    if (sb->count < VAG_MAX_SB_OPS) {
        sb->items[sb->count].kind = kind;
        sb->items[sb->count].stage = stage;
        sb->items[sb->count].state = state;
        sb->items[sb->count].value = val;
        ++sb->count;
    }
}

static VOID VagSbRecordXform(VAG_D3D_CTX *ctx, ULONG slot, const DWORD *m)
{
    VAG_STATEBLOCK *sb;
    if (!ctx || !ctx->recordingSbHandle || slot >= 3UL || !m) return;
    sb = VagSbGet(ctx, ctx->recordingSbHandle, TRUE);
    if (!sb) return;
    sb->hasXform[slot] = TRUE;
    CopyBytesDD(sb->xform[slot], m, 64UL);
}

/* DX2-DX6 runtimes can still send these legacy RS tokens directly to DP2.
 * The states are translated at the callback boundary, not by a DLL shim. */
#define VAG_RS_LEGACY_TEXHANDLE   1UL
#define VAG_RS_LEGACY_TEXADDRESS  3UL
#define VAG_RS_LEGACY_MAG        17UL
#define VAG_RS_LEGACY_MIN        18UL
#define VAG_RS_LEGACY_BLEND      21UL
#define VAG_RS_LEGACY_ADDRESSU   44UL
#define VAG_RS_LEGACY_ADDRESSV   45UL

static VOID VagLegacyTextureBlend(VAG_D3D_CTX *ctx, ULONG mode)
{
    DWORD *t=ctx->tss[0];
    ULONG colorOp,alphaOp;
    VAG_SURF_ENTRY *tex;
    switch(mode) {
    case 1UL: case 7UL: /* DECAL/COPY */
        colorOp=alphaOp=VAG_D3DTOP_SELECTARG1;break;
    case 2UL: /* MODULATE: texture alpha when present, otherwise diffuse alpha. */
        tex=FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl,t[VAG_TSS_TEXTUREMAP]);
        colorOp=VAG_D3DTOP_MODULATE;
        alphaOp=(tex&&VagIsOpaqueSurf(tex))?VAG_D3DTOP_SELECTARG2:VAG_D3DTOP_SELECTARG1;
        break;
    case 3UL: /* DECALALPHA */
        colorOp=VAG_D3DTOP_BLENDTEXTUREALPHA;alphaOp=VAG_D3DTOP_SELECTARG2;break;
    case 4UL: /* MODULATEALPHA */
        colorOp=alphaOp=VAG_D3DTOP_MODULATE;break;
    case 8UL: /* ADD */
        colorOp=VAG_D3DTOP_ADD;alphaOp=VAG_D3DTOP_SELECTARG2;break;
    default:return; /* Legacy mask modes not implemented or advertised. */
    }
    t[VAG_TSS_COLOROP]=colorOp;
    t[VAG_TSS_COLORARG1]=VAG_D3DTA_TEXTURE;
    t[VAG_TSS_COLORARG2]=VAG_D3DTA_DIFFUSE;
    t[VAG_TSS_ALPHAOP]=alphaOp;
    t[VAG_TSS_ALPHAARG1]=VAG_D3DTA_TEXTURE;
    t[VAG_TSS_ALPHAARG2]=VAG_D3DTA_DIFFUSE;
    ctx->tss[1][VAG_TSS_COLOROP]=VAG_D3DTOP_DISABLE;
}

static VOID VagLegacyTextureFilter(VAG_D3D_CTX *ctx,ULONG state,ULONG value)
{
    DWORD *t=ctx->tss[0];
    if(state==VAG_RS_LEGACY_MAG) {
        if(value==1UL||value==2UL)t[VAG_TSS_MAGFILTER]=value;
    } else if(state==VAG_RS_LEGACY_MIN) {
        if(value>=1UL&&value<=6UL) {
            t[VAG_TSS_MINFILTER]=(value==2UL||value>=5UL)?2UL:1UL;
            /* DP2 sampler values are D3DTEXF_NONE/POINT/LINEAR (0/1/2). */
            t[VAG_TSS_MIPFILTER]=(value<=2UL)?0UL:((value==3UL||value==5UL)?1UL:2UL);
        }
    } else if(value>=1UL&&value<=4UL) {
        if(state==VAG_RS_LEGACY_TEXADDRESS||state==VAG_RS_LEGACY_ADDRESSU)t[VAG_TSS_ADDRESSU]=value;
        if(state==VAG_RS_LEGACY_TEXADDRESS||state==VAG_RS_LEGACY_ADDRESSV)t[VAG_TSS_ADDRESSV]=value;
    }
}

static VOID VagStoreRs(VAG_D3D_CTX *ctx,ULONG state,DWORD value)
{
    DWORD old=ctx->rs[state];
    if(old!=value) {
        ctx->rs[state]=value;
        if(!++ctx->rsGen)ctx->rsGen=1UL;
        if(state==VAG_D3DRS_ALPHAREF)ctx->psMiscDirty=TRUE;
        if(state==VAG_D3DRS_AMBIENT)ctx->ffLitCbValid=FALSE;
    }
    if(ctx->hasVs8)return;
    if(state==VAG_RS_LEGACY_MAG)ctx->legacySamplerMask|=1UL;
    else if(state==VAG_RS_LEGACY_MIN)ctx->legacySamplerMask|=2UL;
    else if(state==VAG_RS_LEGACY_TEXADDRESS||state==VAG_RS_LEGACY_ADDRESSU) {
        ctx->legacyAddressU=value;ctx->legacySamplerMask|=4UL;
        if(state==VAG_RS_LEGACY_TEXADDRESS){ctx->legacyAddressV=value;ctx->legacySamplerMask|=8UL;}
    } else if(state==VAG_RS_LEGACY_ADDRESSV){ctx->legacyAddressV=value;ctx->legacySamplerMask|=8UL;}
    if(state==VAG_RS_LEGACY_TEXHANDLE&&(value||old)) {
        ctx->legacyTextureOverride=TRUE;
        ctx->legacyBlendMode=value?(ctx->rs[VAG_RS_LEGACY_BLEND]?ctx->rs[VAG_RS_LEGACY_BLEND]:2UL):0UL;
    } else if(state==VAG_RS_LEGACY_BLEND && (ctx->legacyTextureOverride || ctx->tss[0][VAG_TSS_TEXTUREMAP])) {
        if(value==1UL||value==2UL||value==3UL||value==4UL||value==7UL||value==8UL)ctx->legacyBlendMode=value;
    }
}

static VOID VagStoreTss(VAG_D3D_CTX *ctx, ULONG stage, ULONG state, DWORD value)
{
    if(stage==0UL) {
        if(state==VAG_TSS_TEXTUREMAP)ctx->legacyTextureOverride=FALSE;
        if(state==VAG_TSS_MAGFILTER)ctx->legacySamplerMask&=~1UL;
        if(state==VAG_TSS_MINFILTER||state==VAG_TSS_MIPFILTER)ctx->legacySamplerMask&=~2UL;
        if(state==VAG_TSS_ADDRESSU)ctx->legacySamplerMask&=~4UL;
        if(state==VAG_TSS_ADDRESSV)ctx->legacySamplerMask&=~8UL;
    }
    if(stage==0UL&&state>=VAG_TSS_COLOROP&&state<=VAG_TSS_ALPHAARG2)
        ctx->legacyBlendMode=0; /* explicit stage state takes precedence */
    if (ctx->tss[stage][state] == value) return;
    ctx->tss[stage][state] = value;

    if (stage < 4UL && ((state >= VAG_TSS_BUMPENVMAT00 &&
                         state <= VAG_TSS_BUMPENVMAT11) ||
                        state == VAG_TSS_BUMPENVLSCALE ||
                        state == VAG_TSS_BUMPENVLOFFSET))
        ctx->psMiscDirty = TRUE;
}

static VOID VagSbExecute(VAG_D3D_CTX *ctx, DWORD handle)
{
    VAG_STATEBLOCK *sb = VagSbGet(ctx, handle, FALSE);
    ULONG i;
    if (!sb) return;
    for (i = 0; i < sb->count; ++i) {
        const VAG_SB_ITEM *it = &sb->items[i];
        if (it->kind == VAG_SB_OP_RS && it->state < 256U) {
            VagStoreRs(ctx,it->state,it->value);
        } else if (it->kind == VAG_SB_OP_TSS && it->stage < VAG_PS_SAMPLERS && it->state < VAG_TSS_STATE_COUNT) {
            VagStoreTss(ctx, it->stage, it->state, it->value);
        } else if (it->kind == VAG_SB_OP_VS8) {
            VagSetVs8(ctx, it->value);
        } else if (it->kind == VAG_SB_OP_PS) {
            ctx->curPsHandle = it->value;
        }
    }
    for (i = 0; i < 3UL; ++i) {
        if (sb->hasXform[i]) {
            (VOID)VagTr_SetTransform(&ctx->transforms, i, sb->xform[i], FALSE);
            ctx->ffVsCbValid = FALSE;
            if (i < 2UL) ctx->ffLitCbValid = FALSE;
        }
    }
}

static VOID VagSbCapture(VAG_D3D_CTX *ctx, DWORD handle)
{
    VAG_STATEBLOCK *sb = VagSbGet(ctx, handle, FALSE);
    ULONG i;
    if (!sb) return;
    for (i = 0; i < sb->count; ++i) {
        VAG_SB_ITEM *it = &sb->items[i];
        if (it->kind == VAG_SB_OP_RS && it->state < 256U) {
            it->value = ctx->rs[it->state];
        } else if (it->kind == VAG_SB_OP_TSS && it->stage < VAG_PS_SAMPLERS && it->state < VAG_TSS_STATE_COUNT) {
            it->value = ctx->tss[it->stage][it->state];
        } else if (it->kind == VAG_SB_OP_VS8) {
            it->value = ctx->hasVs8 ? ctx->curVsDeclHandle : ctx->fvf;
        } else if (it->kind == VAG_SB_OP_PS) {
            it->value = ctx->curPsHandle;
        }
    }
    for (i = 0; i < 3UL; ++i) {
        if (sb->hasXform[i])
            CopyBytesDD(sb->xform[i], ctx->transforms.matrix[i], 64UL);
    }
}

static VOID VagSbDelete(VAG_D3D_CTX *ctx, DWORD handle)
{
    VAG_STATEBLOCK *sb = VagSbGet(ctx, handle, FALSE);
    if (!sb) return;
    if (ctx->recordingSbHandle == handle) ctx->recordingSbHandle = 0;
    ZeroBytes(sb, sizeof(*sb));
}

static VAG_EVENT_QUERY **VagFindEventQuery(VAG_D3D_CTX *ctx, DWORD id)
{
    VAG_EVENT_QUERY **slot = &ctx->eventQueries;
    while (*slot && (*slot)->runtimeId != id) slot = &(*slot)->next;
    return slot;
}

static HRESULT VagCreateEventQuery(VAG_D3D_CTX *ctx, DWORD id, DWORD type)
{
    VAG_EVENT_QUERY *q;
    VAG_SURF_ENTRY *rt;
    if (type != VAG_D3DQUERY_EVENT) return 0x8876086AUL; /* D3DERR_NOTAVAILABLE */
    if (*VagFindEventQuery(ctx, id)) return DDERR_INVALIDPARAMS;
    if (ctx->eventQueryCount >= VAG_MAX_EVENT_QUERIES) return DDERR_OUTOFMEMORY;
    q = EngAllocMem(FL_ZERO_MEMORY, sizeof(*q), 'qeGV');
    if (!q) return DDERR_OUTOFMEMORY;
    rt = VagCurrentTarget(ctx);
    if (!VagMetalEnsureDevice(ctx, rt ? rt->width : 1UL, rt ? rt->height : 1UL,
                             rt ? rt->bpp / 8UL : 4UL) ||
        !VagNptCmdCreateEventQuery(&ctx->nptRing, &q->hostId)) {
        EngFreeMem(q);
        return 0x8876086AUL; /* D3DERR_NOTAVAILABLE */
    }
    q->runtimeId = id;
    q->next = ctx->eventQueries;
    ctx->eventQueries = q;
    ++ctx->eventQueryCount;
    return DD_OK;
}

static HRESULT VagIssueEventQuery(VAG_D3D_CTX *ctx, DWORD id, DWORD flags)
{
    VAG_EVENT_QUERY *q = *VagFindEventQuery(ctx, id);
    if (!flags) return DD_OK;
    if (!q || flags != VAG_D3DISSUE_END) return DDERR_INVALIDPARAMS;
    if (!VagNptCmdEndEventQuery(&ctx->nptRing, q->hostId)) return DDERR_GENERIC;
    if (!q->pending) {
        q->pending = TRUE;
        ++ctx->pendingEventQueries;
    }
    return DD_OK;
}

static VOID VagDeleteEventQuery(VAG_D3D_CTX *ctx, DWORD id)
{
    VAG_EVENT_QUERY **slot = VagFindEventQuery(ctx, id);
    VAG_EVENT_QUERY *q = *slot;
    if (!q) return;
    *slot = q->next;
    if (q->pending) --ctx->pendingEventQueries;
    --ctx->eventQueryCount;
    if (q->hostId && ctx->nptRing.open)
        VagNptCmdRelease(&ctx->nptRing, q->hostId);
    EngFreeMem(q);
}

/* Once DP2 input has been consumed, the runtime reuses the command surface
 * for query responses. Bound output by allocation, not the input used length. */
static ULONG VagWriteQueryResponses(VAG_D3D_CTX *ctx, UCHAR *base, ULONG size)
{
    VAG_EVENT_QUERY *q;
    ULONG used = 8UL, count = 0;
    if (!ctx->pendingEventQueries || size < 20UL) return 0;
    for (q = ctx->eventQueries; q && size - used >= 12UL; q = q->next) {
        BOOL complete;
        DWORD *response;
        if (!q->pending || !VagNptCmdPollEventQuery(&ctx->nptRing, q->hostId, &complete) ||
            !complete) continue;
        response = (DWORD *)(base + used);
        response[0] = q->runtimeId;
        response[1] = sizeof(BOOL); /* D3DHAL_DP2RESPONSEQUERY payload length */
        response[2] = TRUE;
        used += 12UL;
        ++count;
        q->pending = FALSE;
        --ctx->pendingEventQueries;
    }
    if (!count) return 0;
    base[0] = VAG_DP2OP_RESPONSEQUERY;
    base[1] = 0;
    *(USHORT *)(base + 2) = (USHORT)count;
    *(DWORD *)(base + 4) = used;
    return used;
}

/* All payload arithmetic is bounded by the remaining command bytes before
 * multiplying or advancing a cursor. A zero element width cannot describe
 * vertex data in an immediate-mode draw. */
static BOOL VagDp2PayloadSize(ULONG rem, ULONG header, ULONG count,
                              ULONG elemBytes, ULONG *out)
{
    if (header > rem || !elemBytes || count > (rem - header) / elemBytes)
        return FALSE;
    *out = header + count * elemBytes;
    return TRUE;
}

static DWORD VagD3D_DrawPrimitives2Impl(LPD3DNTHAL_DRAWPRIMITIVES2DATA d,
                                       const UCHAR *userVb, ULONG userBytes)
{
    VAG_D3D_CTX *ctx;
    UCHAR *cmdBase;
    ULONG pos, end, inStride, inVLen, inFlags;

    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    inStride = d->dwVertexSize;
    inVLen = d->dwVertexLength;
    inFlags = d->dwFlags;
    if (!(ctx = LookupContext(d->dwhContext))) {
        d->dwErrorOffset = 0;
        d->ddrval = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }
    if (d->dwVertexType && !(d->dwVertexType & 1UL) && !ctx->hasVs8)
        ctx->fvf = d->dwVertexType;
    g_dp2Diag.lastFvf = d->dwVertexType;
    g_dp2Diag.vertexSize = inStride;
    g_dp2Diag.vertexLength = inVLen;
    g_dp2Diag.vertexFlags = inFlags;
    if (!d->lpDDCommands || !d->lpDDCommands->lpGbl || d->lpDDCommands->lpGbl->fpVidMem < 0x10000UL) {
        d->dwErrorOffset = 0;
        d->ddrval = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (d->dwCommandLength > 0x7FFFFFFFUL ||
        d->dwCommandOffset > 0xFFFFFFFFUL - d->dwCommandLength ||
        d->dwCommandOffset + d->dwCommandLength >
            0xFFFFFFFFUL - d->lpDDCommands->lpGbl->fpVidMem) {
        d->dwErrorOffset = 0;
        d->ddrval = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }
    cmdBase = (UCHAR *)d->lpDDCommands->lpGbl->fpVidMem;
    pos = d->dwCommandOffset;
    end = pos + d->dwCommandLength;

    while (end - pos >= sizeof(VAG_DP2CMD)) {
        VAG_DP2CMD *cmd = (VAG_DP2CMD *)(cmdBase + pos);
        ULONG cnt = cmd->wStateCount;
        ULONG advance = 0;
        ULONG cmdOff = pos;
        ULONG rem;
        pos += sizeof(VAG_DP2CMD);
        rem = end - pos;
        ++g_dp2Diag.opCount[cmd->bCommand];

        switch (cmd->bCommand) {
        case VAG_DP2OP_RENDERSTATE:
            {
                ULONG i;
                VAG_DP2RENDERSTATE *rs = (VAG_DP2RENDERSTATE *)(cmdBase + pos);
                advance = cnt * sizeof(VAG_DP2RENDERSTATE);
                if (advance <= rem) {
                    for (i = 0; i < cnt; ++i) {
                        DWORD st = rs[i].dwRenderState;
                        if (st < 256) {
                            DWORD val = rs[i].dwState;
                            if (ctx->recordingSbHandle) {
                                VagSbRecord(ctx, VAG_SB_OP_RS, 0, (USHORT)st, val);
                            } else {
                                VagStoreRs(ctx,st,val);
                            }
                            /* The original Execute API also owns a runtime
                             * render-state mirror, as required by DP2 DDI. */
                            if ((inFlags & 2UL) && d->lpdwRStates)
                                d->lpdwRStates[st]=val;
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_TEXTURESTAGESTATE:
            {
                ULONG i;
                VAG_DP2TSS *ts = (VAG_DP2TSS *)(cmdBase + pos);
                advance = cnt * sizeof(VAG_DP2TSS);
                if (advance <= rem) {
                    for (i = 0; i < cnt; ++i) {
                        if (ts[i].wStage < VAG_PS_SAMPLERS && ts[i].TSState < VAG_TSS_STATE_COUNT) {
                            if (ctx->recordingSbHandle)
                                VagSbRecord(ctx, VAG_SB_OP_TSS, (UCHAR)ts[i].wStage, (USHORT)ts[i].TSState, ts[i].dwValue);
                            else
                                VagStoreTss(ctx, ts[i].wStage, ts[i].TSState, ts[i].dwValue);
                        } else if (ts[i].wStage >= VAG_D3DVERTEXTEXTURESAMPLER0 &&
                                   ts[i].wStage < VAG_D3DVERTEXTEXTURESAMPLER0 + VAG_VS_SAMPLERS &&
                                   ts[i].TSState < 32) {
                            if (!ctx->recordingSbHandle)
                                ctx->vsTss[ts[i].wStage - VAG_D3DVERTEXTEXTURESAMPLER0][ts[i].TSState] = ts[i].dwValue;
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_VIEWPORTINFO:
            {
                VAG_DP2VIEWPORT *vp = (VAG_DP2VIEWPORT *)(cmdBase + pos);
                advance = cnt * sizeof(VAG_DP2VIEWPORT);
                if (cnt && advance <= rem) {
                    if (ctx->vpW != vp->dwWidth || ctx->vpH != vp->dwHeight)
                        ctx->vsMiscDirty = TRUE;
                    ctx->vpX = vp->dwX;
                    ctx->vpY = vp->dwY;
                    ctx->vpW = vp->dwWidth;
                    ctx->vpH = vp->dwHeight;
                }
            }
            break;
        case VAG_DP2OP_WINFO:
            advance = cnt * 8;
            break;
        case VAG_DP2OP_ZRANGE:
            advance = cnt * 8;
            break;
        case VAG_DP2OP_SETRENDERTARGET:
            {
                DWORD *h = (DWORD *)(cmdBase + pos);
                advance = cnt * 8;
                if (cnt && advance <= rem) {
                    VAG_SURF_ENTRY *nrt;
                    ctx->rtHandle = h[0];
                    ctx->dsHandle = h[1];
                    nrt = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, ctx->rtHandle);
                    if (nrt && nrt->width && nrt->height) {
                        if (ctx->vpW != nrt->width || ctx->vpH != nrt->height)
                            ctx->vsMiscDirty = TRUE;
                        ctx->vpX = 0; ctx->vpY = 0;
                        ctx->vpW = nrt->width; ctx->vpH = nrt->height;
                    }
                }
            }
            break;
        case VAG_DP2OP_SETRENDERTARGET2:
            {
                DWORD *h = (DWORD *)(cmdBase + pos);
                ULONG i;
                advance = cnt * 8;
                if (cnt && advance <= rem) {
                    for (i = 0; i < cnt; ++i) {
                        if (h[i * 2] == 0) {
                            VAG_SURF_ENTRY *nrt;
                            ctx->rtHandle = h[i * 2 + 1];
                            nrt = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, ctx->rtHandle);
                            if (nrt && nrt->width && nrt->height) {
                                if (ctx->vpW != nrt->width || ctx->vpH != nrt->height)
                                    ctx->vsMiscDirty = TRUE;
                                ctx->vpX = 0; ctx->vpY = 0;
                                ctx->vpW = nrt->width; ctx->vpH = nrt->height;
                            }
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_SETDEPTHSTENCIL:
            {
                DWORD *h = (DWORD *)(cmdBase + pos);
                advance = cnt * 4;
                if (cnt && advance <= rem) {
                    ctx->dsHandle = h[0];
                }
            }
            break;
        case VAG_DP2OP_CLEAR:
            {
                VAG_DP2CLEAR *cl = (VAG_DP2CLEAR *)(cmdBase + pos);
                advance = 16 + cnt * sizeof(RECT);
                if (advance <= rem) {
                    VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                    if (cl->dwFlags & 1UL /* D3DCLEAR_TARGET */) {
                        VagD3D_HandleClear(ctx, rt, cl->dwColor, cl->Rects, cnt);
                    }
                    if (cl->dwFlags & 6UL /* D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL */) {
                        VagMetalClearDepthStencil(ctx, rt, cl->dwFlags,
                                                  cl->dvFillDepth, cl->dwFillStencil);
                    }
                }
            }
            break;
        case VAG_DP2OP_SETSTREAMSOURCE:
        case VAG_DP2OP_SETSTREAMSOURCE2:
        case VAG_DP2OP_SETSTREAMSOURCEUM:
            {
                ULONG i, words = cmd->bCommand == VAG_DP2OP_SETSTREAMSOURCE2 ? 4 :
                    (cmd->bCommand == VAG_DP2OP_SETSTREAMSOURCEUM ? 2 : 3);
                advance = cnt * words * 4;
                if (advance > end - pos) break;
                for (i = 0; i < cnt; ++i) {
                    DWORD *ss = (DWORD *)(cmdBase + pos) + i * words;
                    DWORD slot = ss[0];
                    if (slot < 16UL) {
                        ctx->vbHandles[slot] = words == 2 ? 0 : ss[1];
                        ctx->vbOffsets[slot] = words == 4 ? ss[2] : 0;
                        ctx->vbStrides[slot] = ss[words - 1];
                        if (slot == 0UL) {
                            ctx->vbHandle = ctx->vbHandles[0];
                            ctx->vbOffset = ctx->vbOffsets[0];
                            ctx->vbStride = ctx->vbStrides[0];
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_SETINDICES:
            {
                DWORD *ib = (DWORD *)(cmdBase + pos);
                advance = cnt * 8;
                if (cnt && advance <= rem) {
                    ctx->ibHandle = ib[0];
                    ctx->ibStride = ib[1];
                }
            }
            break;
        case VAG_DP2OP_CREATEVERTEXSHADERDECL:
            {
                ULONG k;
                for (k = 0; k < cnt; ++k) {
                    const DWORD *v;
                    DWORD h, numEl, bytes;
                    if (advance > rem || rem - advance < 8UL) {
                        d->dwErrorOffset = cmdOff;
                        d->ddrval = 0x88760BB8UL; /* COMMAND_UNPARSED */
                        return DDHAL_DRIVER_HANDLED;
                    }
                    v = (const DWORD *)(cmdBase + pos + advance);
                    h = v[0]; numEl = v[1];
                    if (!h || !numEl || numEl > VAG_MAX_DECL_ELEMS ||
                        numEl > (rem - advance - 8UL) / sizeof(VAG_VTXELEM)) {
                        d->dwErrorOffset = cmdOff;
                        d->ddrval = DDERR_INVALIDPARAMS;
                        return DDHAL_DRIVER_HANDLED;
                    }
                    bytes = numEl * sizeof(VAG_VTXELEM);
                    if (!VagVsDeclCreateEx(ctx, h, numEl, (const VAG_VTXELEM *)(v + 2))) {
                        ++g_stats.shaderFail;
                        d->dwErrorOffset = cmdOff;
                        d->ddrval = DDERR_OUTOFMEMORY;
                        return DDHAL_DRIVER_HANDLED;
                    }
                    advance += 8UL + bytes;
                }
            }
            break;
        case VAG_DP2OP_CREATEVERTEXSHADERFUNC:
        case VAG_DP2OP_CREATEPIXELSHADER:
            {
                const DWORD *shader;
                DWORD codeBytes;
                BOOL ps = cmd->bCommand == VAG_DP2OP_CREATEPIXELSHADER;
                if (rem < 8UL) goto malformed_dp2;
                shader = (const DWORD *)(cmdBase + pos);
                codeBytes = shader[1];
                if (!VagDp2PayloadSize(rem, 8UL, codeBytes, 1UL, &advance))
                    goto malformed_dp2;
                VagShaderCreate(ctx, ps ? ctx->psShaders : ctx->vsFuncs,
                                VAG_MAX_SHADERS, shader[0],
                                cmdBase + pos + 8UL, codeBytes, ps ? "ps" : "vs");
            }
            break;
        case VAG_DP2OP_SETVERTEXSHADERDECL:
        case VAG_DP2OP_SETVERTEXSHADERFUNC:
        case VAG_DP2OP_SETPIXELSHADER:
            {
                ULONG i;
                advance = cnt * 4;
                if (cnt && advance <= rem) {
                    DWORD *hs = (DWORD *)(cmdBase + pos);
                    for (i = 0; i < cnt; ++i) {
                        if (cmd->bCommand == VAG_DP2OP_SETPIXELSHADER) {
                            ctx->curPsHandle = hs[i];
                            VagDbgStr("setps h="); VagDbgHex(hs[i]); VagDbgStr("\n");
                        } else if (cmd->bCommand == VAG_DP2OP_SETVERTEXSHADERFUNC) {
                            ctx->curVsFuncHandle = hs[i];
                            VagDbgStr("setvsfunc h="); VagDbgHex(hs[i]); VagDbgStr("\n");
                        } else {
                            ctx->curVsDeclHandle = hs[i];
                            /* Keep FVF selection in sync, including 0 on
                             * explicit declaration selection or unbinding. */
                            ctx->fvf = (hs[i] & 1UL) ? 0UL : hs[i];
                            VagDbgStr("setvsdecl h="); VagDbgHex(hs[i]); VagDbgStr("\n");
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_DELETEVERTEXSHADERDECL:
        case VAG_DP2OP_DELETEVERTEXSHADERFUNC:
        case VAG_DP2OP_DELETEPIXELSHADER:
            {
                ULONG i;
                advance = cnt * 4;
                if (cnt && advance <= rem) {
                    DWORD *hs = (DWORD *)(cmdBase + pos);
                    for (i = 0; i < cnt; ++i) {
                        if (cmd->bCommand == VAG_DP2OP_DELETEPIXELSHADER) {
                            if (ctx->curPsHandle == hs[i]) ctx->curPsHandle = 0;
                            VagShaderDelete(ctx, ctx->psShaders, VAG_MAX_SHADERS, hs[i], "ps");
                        } else if (cmd->bCommand == VAG_DP2OP_DELETEVERTEXSHADERFUNC) {
                            if (ctx->curVsFuncHandle == hs[i]) ctx->curVsFuncHandle = 0;
                            VagShaderDelete(ctx, ctx->vsFuncs, VAG_MAX_SHADERS, hs[i], "vs");
                        } else {
                            if (ctx->curVsDeclHandle == hs[i]) ctx->curVsDeclHandle = 0;
                            VagVsDeclDelete(ctx, hs[i]);
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_CREATEVERTEXSHADER:
            if (rem < 12UL) {
                d->dwErrorOffset = cmdOff;
                d->ddrval = 0x88760BB8UL;
                return DDHAL_DRIVER_HANDLED;
            }
            {
                const DWORD *cv = (const DWORD *)(cmdBase + pos);
                DWORD h = cv[0], declSz = cv[1], codeSz = cv[2];
                if (declSz > rem - 12UL || codeSz > rem - 12UL - declSz) {
                    d->dwErrorOffset = cmdOff;
                    d->ddrval = 0x88760BB8UL;
                    return DDHAL_DRIVER_HANDLED;
                }
                advance = 12UL + declSz + codeSz;
                if (!VagCreateVs8(ctx, h, (const DWORD *)(cmdBase + pos + 12UL),
                                  declSz, cmdBase + pos + 12UL + declSz, codeSz)) {
                    ++g_stats.shaderFail;
                    d->dwErrorOffset = cmdOff;
                    d->ddrval = DDERR_GENERIC;
                    return DDHAL_DRIVER_HANDLED;
                }
            }
            break;
        case VAG_DP2OP_SETVERTEXSHADER:
            advance = cnt * 4UL;
            if (advance <= rem) {
                ULONG i;
                const DWORD *hs = (const DWORD *)(cmdBase + pos);
                for (i = 0; i < cnt; ++i) {
                    if (ctx->recordingSbHandle) VagSbRecord(ctx, VAG_SB_OP_VS8, 0, 0, hs[i]);
                    else VagSetVs8(ctx, hs[i]);
                }
            }
            break;
        case VAG_DP2OP_DELETEVERTEXSHADER:
            advance = cnt * 4UL;
            if (advance <= rem) {
                ULONG i;
                const DWORD *hs = (const DWORD *)(cmdBase + pos);
                for (i = 0; i < cnt; ++i) VagDeleteVs8(ctx, hs[i]);
            }
            break;
        case VAG_DP2OP_SETVERTEXSHADERCONST:
        case VAG_DP2OP_SETPIXELSHADERCONST:
        case VAG_DP2OP_SETVERTEXSHADERCONSTI:
        case VAG_DP2OP_SETPIXELSHADERCONSTI:
            {
                DWORD reg, regCount;
                if (rem < 8UL) goto malformed_dp2;
                reg = *(const DWORD *)(cmdBase + pos);
                regCount = *(const DWORD *)(cmdBase + pos + 4UL);
                if (!VagDp2PayloadSize(rem, 8UL, regCount, 16UL, &advance))
                    goto malformed_dp2;
                {
                    const DWORD *src = (const DWORD *)(cmdBase + pos + 8);
                    BOOL isInt = (cmd->bCommand == VAG_DP2OP_SETVERTEXSHADERCONSTI ||
                                  cmd->bCommand == VAG_DP2OP_SETPIXELSHADERCONSTI);
                    BOOL isPs = (cmd->bCommand == VAG_DP2OP_SETPIXELSHADERCONST ||
                                 cmd->bCommand == VAG_DP2OP_SETPIXELSHADERCONSTI);
                    DWORD i, firstChanged = VAG_VS_CONST_F;
                    DWORD limit = isInt ? VAG_SHADER_CONST_I :
                                         (isPs ? VAG_PS_CONST_F : VAG_VS_CONST_F);
                    DWORD writeCount = reg < limit ? limit - reg : 0UL;
                    if (writeCount > regCount) writeCount = regCount;
                    if (cmd->bCommand == VAG_DP2OP_SETPIXELSHADERCONST && reg < 8UL && regCount &&
                        g_dbgPsConstCount < 32UL) {
                        ++g_dbgPsConstCount;
                        VagDbgStr("psc reg="); VagDbgHex(reg);
                        VagDbgStr(" n="); VagDbgHex(regCount);
                        VagDbgStr(" v0="); VagDbgHex(src[0]);
                        VagDbgStr("\n");
                    }
                    for (i = 0; i < writeCount; ++i) {
                        DWORD r = reg + i;
                        if (isPs) {
                            if (isInt) {
                                if (r < VAG_SHADER_CONST_I) {
                                    ctx->psConstI[r][0] = src[i * 4 + 0];
                                    ctx->psConstI[r][1] = src[i * 4 + 1];
                                    ctx->psConstI[r][2] = src[i * 4 + 2];
                                    ctx->psConstI[r][3] = src[i * 4 + 3];
                                    ctx->psConstIBDirty = TRUE;
                                }
                            } else if (r < VAG_PS_CONST_F) {
                                DWORD v0 = src[i * 4 + 0], v1 = src[i * 4 + 1];
                                DWORD v2 = src[i * 4 + 2], v3 = src[i * 4 + 3];
                                if (ctx->psConstF[r][0] != v0 || ctx->psConstF[r][1] != v1 ||
                                    ctx->psConstF[r][2] != v2 || ctx->psConstF[r][3] != v3) {
                                    ctx->psConstF[r][0] = v0;
                                    ctx->psConstF[r][1] = v1;
                                    ctx->psConstF[r][2] = v2;
                                    ctx->psConstF[r][3] = v3;
                                    if (r < firstChanged) firstChanged = r;
                                }
                            }
                        } else {
                            if (isInt) {
                                if (r < VAG_SHADER_CONST_I) {
                                    ctx->vsConstI[r][0] = src[i * 4 + 0];
                                    ctx->vsConstI[r][1] = src[i * 4 + 1];
                                    ctx->vsConstI[r][2] = src[i * 4 + 2];
                                    ctx->vsConstI[r][3] = src[i * 4 + 3];
                                    ctx->vsConstIBDirty = TRUE;
                                }
                            } else if (r < VAG_VS_CONST_F) {
                                DWORD v0 = src[i * 4 + 0], v1 = src[i * 4 + 1];
                                DWORD v2 = src[i * 4 + 2], v3 = src[i * 4 + 3];
                                if (ctx->vsConstF[r][0] != v0 || ctx->vsConstF[r][1] != v1 ||
                                    ctx->vsConstF[r][2] != v2 || ctx->vsConstF[r][3] != v3) {
                                    ctx->vsConstF[r][0] = v0;
                                    ctx->vsConstF[r][1] = v1;
                                    ctx->vsConstF[r][2] = v2;
                                    ctx->vsConstF[r][3] = v3;
                                    if (r < firstChanged) firstChanged = r;
                                }
                            }
                        }
                    }
                    if (firstChanged < VAG_VS_CONST_F) {
                        VAG_FLOAT_CBS *cbs = isPs ? &ctx->sm2PsFloatCbs : &ctx->sm2VsFloatCbs;
                        /* Smaller prefixes do not contain the modified register. */
                        cbs->validMask &= (1UL << VagFloatCbSlot(firstChanged + 1UL)) - 1UL;
                    }
                }
            }
            break;
        case VAG_DP2OP_SETVERTEXSHADERCONSTB:
        case VAG_DP2OP_SETPIXELSHADERCONSTB:
            {
                DWORD reg, regCount;
                if (rem < 8UL) goto malformed_dp2;
                reg = *(const DWORD *)(cmdBase + pos);
                regCount = *(const DWORD *)(cmdBase + pos + 4UL);
                if (!VagDp2PayloadSize(rem, 8UL, regCount, 4UL, &advance))
                    goto malformed_dp2;
                {
                    const DWORD *src = (const DWORD *)(cmdBase + pos + 8);
                    DWORD i, writeCount = reg < VAG_SHADER_CONST_B ? VAG_SHADER_CONST_B - reg : 0UL;
                    if (writeCount > regCount) writeCount = regCount;
                    for (i = 0; i < writeCount; ++i) {
                        DWORD r = reg + i;
                        if (r < VAG_SHADER_CONST_B) {
                            if (cmd->bCommand == VAG_DP2OP_SETPIXELSHADERCONSTB) {
                                ctx->psConstB[r] = src[i];
                                ctx->psConstIBDirty = TRUE;
                            } else {
                                ctx->vsConstB[r] = src[i];
                                ctx->vsConstIBDirty = TRUE;
                            }
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_SETSCISSORRECT:
            advance = cnt * sizeof(RECT);
            if (cnt && sizeof(RECT) <= rem) {
                RECT *sr = (RECT *)(cmdBase + pos);
                if (!ctx->scissorValid ||
                    ctx->scissor.left != sr->left || ctx->scissor.top != sr->top ||
                    ctx->scissor.right != sr->right || ctx->scissor.bottom != sr->bottom) {
                    ctx->scissor = *sr;
                    ctx->scissorValid = TRUE;
                    if (!++ctx->rsGen) ctx->rsGen = 1UL;
                }
            }
            break;
        case VAG_DP2OP_DRAWPRIMITIVE:
            {
                ULONG i;
                for (i = 0; i < cnt && i < rem / 12UL; ++i) {
                    DWORD *dp = (DWORD *)(cmdBase + pos + i * 12);
                    DWORD primType = dp[0];
                    DWORD vStart = dp[1];
                    DWORD primCount = dp[2];
                    if ((primType == 4 || primType == 5 || primType == 6) &&
                        ctx->vbStride) {
                        VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                        VAG_DP2_VB_RANGE vb;
                        if (rt &&
                            VagDp2VbRange(ctx, d, ctx->vbStride, userVb, userBytes, &vb)) {
                            VAG_DRAW_CALL dc;
                            VagDp2SetDrawVertex(&dc, &vb, (ULONGLONG)vStart * ctx->vbStride);
                            dc.stride = ctx->vbStride;
                            dc.primType = primType;
                            dc.primCount = primCount;
                            dc.ib = NULL;
                            dc.ibStride = 0UL;
                            dc.baseBytes = 0; dc.legacyVerts=0;
                            VagD3D_HandleDraw(ctx, rt, &dc);
                        }
                    }
                }
                advance = cnt * 12;
            }
            break;
        case VAG_DP2OP_DRAWPRIMITIVE2:
            {
                ULONG i;
                for (i = 0; i < cnt && i < rem / 12UL; ++i) {
                    DWORD *dp = (DWORD *)(cmdBase + pos + i * 12);
                    DWORD primType = dp[0];
                    DWORD firstVtxOff = dp[1];
                    DWORD primCount = dp[2];
                    if (g_dbgDrawCount < 24UL) {
                        ++g_dbgDrawCount;
                        VagDbgStr("draw2 fvf="); VagDbgHex(d->dwVertexType);
                        VagDbgStr(" stride="); VagDbgHex(ctx->vbStride);
                        VagDbgStr(" prim="); VagDbgHex(primType);
                        VagDbgStr(" cnt="); VagDbgHex(primCount);
                        VagDbgStr(" off="); VagDbgHex(firstVtxOff);
                        VagDbgStr(" vboff="); VagDbgHex(ctx->vbOffset);
                        VagDbgStr(" ps="); VagDbgHex(ctx->curPsHandle);
                        VagDbgStr("\n");
                        {
                            VAG_DP2_VB_RANGE vb;
                            if (VagDp2VbRange(ctx, d, ctx->vbStride, userVb, userBytes, &vb) &&
                                vb.bytes - vb.start >= 5UL * sizeof(DWORD)) {
                                const DWORD *vd = (const DWORD *)(vb.base + vb.start);
                                VagDbgStr("  v0="); VagDbgHex(vd[0]); VagDbgHex(vd[1]);
                                VagDbgHex(vd[2]); VagDbgHex(vd[3]); VagDbgHex(vd[4]);
                                VagDbgStr("\n");
                            }
                        }
                    }
                    if ((primType == 4 || primType == 5 || primType == 6) &&
                        ctx->vbStride) {
                        VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                        VAG_DP2_VB_RANGE vb;
                        if (rt &&
                            VagDp2VbRange(ctx, d, ctx->vbStride, userVb, userBytes, &vb)) {
                            VAG_DRAW_CALL dc;
                            VagDp2SetDrawVertex(&dc, &vb, firstVtxOff);
                            dc.stride = ctx->vbStride;
                            dc.primType = primType;
                            dc.primCount = primCount;
                            dc.ib = NULL;
                            dc.ibStride = 0UL;
                            dc.baseBytes = 0; dc.legacyVerts=0;
                            VagD3D_HandleDraw(ctx, rt, &dc);
                        }
                    }
                }
                advance = cnt * 12;
            }
            break;
        case VAG_DP2OP_CLIPPEDTRIANGLEFAN:
            {
                ULONG i;
                for (i = 0; i < cnt && i < rem / 12UL; ++i) {
                    DWORD *dp = (DWORD *)(cmdBase + pos + i * 12);
                    DWORD firstVtxOff = dp[0];
                    DWORD primCount = dp[2];
                    if (primCount && ctx->vbStride) {
                        VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                        VAG_DP2_VB_RANGE vb;
                        if (rt &&
                            VagDp2VbRange(ctx, d, ctx->vbStride, userVb, userBytes, &vb)) {
                            VAG_DRAW_CALL dc;
                            VagDp2SetDrawVertex(&dc, &vb, firstVtxOff);
                            dc.stride = ctx->vbStride;
                            dc.primType = 6UL; /* D3DPT_TRIANGLEFAN */
                            dc.primCount = primCount;
                            dc.ib = NULL;
                            dc.ibStride = 0UL;
                            dc.baseBytes = 0; dc.legacyVerts=0;
                            VagD3D_HandleDraw(ctx, rt, &dc);
                        }
                    }
                }
                advance = cnt * 12;
            }
            break;
        case VAG_DP2OP_DRAWINDEXEDPRIMITIVE:
        case VAG_DP2OP_DRAWINDEXEDPRIMITIVE2:
            {
                ULONG i;
                for (i = 0; i < cnt && i < rem / 24UL; ++i) {
                    DWORD *dp = (DWORD *)(cmdBase + pos + i * 24);
                    DWORD primType = dp[0];
                    LONG base = (LONG)dp[1];
                    DWORD startIndex = dp[4];
                    DWORD primCount = dp[5];
                    if ((primType == 4 || primType == 5 || primType == 6) &&
                        primCount && ctx->vbStride &&
                        (ctx->ibStride == 2 || ctx->ibStride == 4)) {
                        VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                        VAG_SURF_ENTRY *ibs = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, ctx->ibHandle);
                        VAG_DP2_VB_RANGE vb;
                        if (rt && ibs && ibs->fpVidMem >= 0x10000UL &&
                            VagDp2VbRange(ctx, d, ctx->vbStride, userVb, userBytes, &vb)) {
                            VAG_DRAW_CALL dc;
                            LONG baseBytes;
                            ULONG startBytes, indexCount;
                            if (primCount > 0xFFFFFUL)
                                continue;
                            indexCount = primType == 4UL ? primCount * 3UL : primCount + 2UL;
                            if (cmd->bCommand == VAG_DP2OP_DRAWINDEXEDPRIMITIVE) {
                                LONGLONG baseWide = (LONGLONG)base * ctx->vbStride;
                                if (baseWide < (-2147483647L - 1L) || baseWide > 2147483647L ||
                                    startIndex > 0xFFFFFFFFUL / ctx->ibStride)
                                    continue;
                                baseBytes = (LONG)baseWide;
                                startBytes = startIndex * ctx->ibStride;
                            } else {
                                baseBytes = base;
                                startBytes = startIndex;
                            }
                            if (ibs->bufBytes > 0xFFFFFFFFUL - ibs->fpVidMem ||
                                startBytes >= ibs->bufBytes ||
                                indexCount > (ibs->bufBytes - startBytes) / ctx->ibStride)
                                continue;
                            VagDp2SetDrawVertex(&dc, &vb, 0UL);
                            dc.stride = ctx->vbStride;
                            dc.primType = primType;
                            dc.primCount = primCount;
                            dc.ib = (const UCHAR *)ibs->fpVidMem + startBytes;
                            dc.ibStride = ctx->ibStride;
                            dc.baseBytes = baseBytes; dc.legacyVerts=0;
                            VagD3D_HandleDraw(ctx, rt, &dc);
                        }
                    }
                }
                advance = cnt * 24;
            }
            break;
        case VAG_DP2OP_SETMATERIAL:
            advance = cnt * 68UL;
            if (cnt && advance <= rem) {
                CopyBytesDD(&ctx->material, cmdBase + pos + (cnt - 1UL) * 68UL, sizeof(ctx->material));
                ctx->hasMaterial = TRUE;
                ctx->ffLitCbValid = FALSE;
            }
            break;
        case VAG_DP2OP_SETLIGHT:
            {
                ULONG i, cur = 0;
                for (i = 0; i < cnt; ++i) {
                    const DWORD *sl;
                    ULONG itemBytes = 8UL, li;
                    if (rem - cur < 8UL) {
                        d->dwErrorOffset = cmdOff;
                        d->ddrval = 0x88760BB8UL; /* D3DERR_COMMAND_UNPARSED */
                        return DDHAL_DRIVER_HANDLED;
                    }
                    sl = (const DWORD *)(cmdBase + pos + cur);
                    li = sl[0];
                    if (sl[1] == 2UL) { /* D3DLIGHT_DATA + D3DLIGHT7 (104 bytes) */
                        ULONG ks, evict = 0UL;
                        BOOL found = FALSE;
                        itemBytes = 112UL;
                        if (rem - cur < itemBytes) {
                            d->dwErrorOffset = cmdOff;
                            d->ddrval = 0x88760BB8UL;
                            return DDHAL_DRIVER_HANDLED;
                        }
                        for (ks = 0; ks < VAG_MAX_LIGHTS; ++ks) {
                            if (ctx->lightIdUsed[ks] && ctx->lightIds[ks] == li) {
                                evict = ks; found = TRUE; break;
                            }
                            if (!ctx->lightIdUsed[ks] && !found) { evict = ks; found = TRUE; }
                        }
                        if (!found) {
                            for (ks = 0; ks < VAG_MAX_LIGHTS; ++ks) {
                                if (!ctx->lights[ks].enabled) { evict = ks; found = TRUE; break; }
                            }
                        }
                        if (found) {
                            const DWORD *ld = sl + 2;
                            if (!ctx->lightIdUsed[evict] || ctx->lightIds[evict] != li) {
                                ZeroBytes(&ctx->lights[evict], sizeof(ctx->lights[evict]));
                                ctx->lightIdUsed[evict] = TRUE;
                                ctx->lightIds[evict] = li;
                            }
                            ctx->lights[evict].valid = TRUE;
                            ctx->lights[evict].type = ld[0];
                            CopyBytesDD(ctx->lights[evict].diffuse, &ld[1], 16UL);
                            CopyBytesDD(ctx->lights[evict].ambient, &ld[9], 16UL);
                            CopyBytesDD(ctx->lights[evict].position, &ld[13], 12UL);
                            CopyBytesDD(ctx->lights[evict].direction, &ld[16], 12UL);
                            ctx->ffLitCbValid = FALSE;
                        }
                        ++g_dp2Diag.lightData;
                    } else if (sl[1] == 0UL) {
                        ULONG ks;
                        for (ks = 0; ks < VAG_MAX_LIGHTS; ++ks) {
                            if (ctx->lightIdUsed[ks] && ctx->lightIds[ks] == li) {
                                ctx->lights[ks].enabled = TRUE;
                                ctx->hasAnyLight = TRUE;
                                ctx->ffLitCbValid = FALSE;
                                break;
                            }
                        }
                        ++g_dp2Diag.lightEnable;
                    } else if (sl[1] == 1UL) {
                        ULONG ks;
                        for (ks = 0; ks < VAG_MAX_LIGHTS; ++ks) {
                            if (ctx->lightIdUsed[ks] && ctx->lightIds[ks] == li) {
                                ctx->lights[ks].enabled = FALSE;
                                ctx->ffLitCbValid = FALSE;
                                break;
                            }
                        }
                        ++g_dp2Diag.lightDisable;
                    }
                    cur += itemBytes;
                }
                advance = cur;
            }
            break;
        case VAG_DP2OP_CREATELIGHT:
            ++g_dp2Diag.skippedCount[cmd->bCommand];
            advance = cnt * 4;
            break;
        case VAG_DP2OP_SETTRANSFORM:
        case VAG_DP2OP_MULTIPLYTRANSFORM:
            advance = cnt * 68;
            if (advance <= end - pos) {
                ULONG i;
                for (i = 0; i < cnt; ++i) {
                    const DWORD *t = (const DWORD *)(cmdBase + pos + 68 * i);
                    DWORD kind = t[0] & 0x7FFFFFFFUL;
                    ULONG slot;
                    if (kind == 256 || kind == 1) slot = 0; /* WORLD0 / legacy WORLD */
                    else if (kind == 2 || kind == 3) slot = kind - 1; /* VIEW / PROJECTION */
                    else if (kind >= 16 && kind <= 18) { /* D3DTS_TEXTURE0..2 */
                        ULONG ts = kind - 16UL;
                        if (t[0] & 0x80000000UL) {
                            ctx->texXformValid[ts] = FALSE;
                        } else {
                            CopyBytesDD(ctx->texXforms[ts], t + 1, 64UL);
                            ctx->texXformValid[ts] = TRUE;
                        }
                        ctx->ffTexXfCbValid = FALSE;
                        continue;
                    }
                    else continue;
                    if (ctx->recordingSbHandle) {
                        VagSbRecordXform(ctx, slot, t + 1);
                        continue;
                    }
                    if (!VagTr_SetTransform(&ctx->transforms, slot,
                            (t[0] & 0x80000000UL) ? NULL : t + 1,
                            cmd->bCommand == VAG_DP2OP_MULTIPLYTRANSFORM)) {
                        d->dwErrorOffset = pos - sizeof(VAG_DP2CMD);
                        d->ddrval = DDERR_OUTOFMEMORY;
                        return DDHAL_DRIVER_HANDLED;
                    }
                    if (slot == 0UL || slot == 1UL) ctx->ffLitCbValid = FALSE;
                }
            }
            break;
        case VAG_DP2OP_SETCLIPPLANE:
            advance = cnt * 20;
            if (advance <= end - pos) {
                ULONG i;
                for (i = 0; i < cnt; ++i) {
                    const DWORD *cp = (const DWORD *)(cmdBase + pos + i * 20);
                    if (cp[0] < 6UL) {
                        CopyBytesDD(ctx->clipPlanes[cp[0]], cp + 1, 16UL);
                        ctx->vsMiscDirty = TRUE;
                    }
                }
            }
            break;
        case VAG_DP2OP_STATESET:
            {
                ULONG i;
                advance = cnt * 12UL;
                if (advance <= rem) {
                    for (i = 0; i < cnt; ++i) {
                        const DWORD *ss = (const DWORD *)(cmdBase + pos + i * 12UL);
                        DWORD op = ss[0];
                        DWORD h = ss[1];
                        if (op == 0UL) { /* D3DHAL_STATESETBEGIN */
                            ctx->recordingSbHandle = h;
                            (VOID)VagSbGet(ctx, h, TRUE);
                        } else if (op == 1UL) { /* D3DHAL_STATESETEND */
                            ctx->recordingSbHandle = 0;
                        } else if (op == 2UL) { /* D3DHAL_STATESETDELETE */
                            VagSbDelete(ctx, h);
                        } else if (op == 3UL) { /* D3DHAL_STATESETEXECUTE */
                            VagSbExecute(ctx, h);
                        } else if (op == 4UL) { /* D3DHAL_STATESETCAPTURE */
                            VagSbCapture(ctx, h);
                        } else if (op == 5UL) { /* D3DHAL_STATESETCREATE */
                            (VOID)VagSbGet(ctx, h, TRUE);
                        }
                    }
                }
            }
            break;
        case VAG_DP2OP_SETPRIORITY:
        case VAG_DP2OP_SETTEXLOD:
            advance = cnt * 8;
            break;
        case VAG_DP2OP_TEXBLT:
            {
                ULONG i;
                for (i = 0; i < cnt && i < rem / 36UL; ++i) {
                    DWORD *tb = (DWORD *)(cmdBase + pos + i * 36);
                    VAG_SURF_ENTRY *dst = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, tb[0]);
                    VAG_SURF_ENTRY *src = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, tb[1]);
                    if (dst && src && (dst->caps2 & src->caps2 & DDSCAPS2_CUBEMAP_POSITIVEX)) {
                        ULONG f;
                        DWORD mask = tb[8] & DDSCAPS2_CUBEMAP_ALLFACES;
                        for (f = 0; f < 6; ++f)
                            if (!mask || (mask & (DDSCAPS2_CUBEMAP_POSITIVEX << f)))
                                VagCopyTexRect(ctx, VagCubeFace(dst, f), VagCubeFace(src, f), tb);
                    } else {
                        ULONG before = dst ? dst->version : 0;
                        VagCopyTexRect(ctx, dst, src, tb);
                        if(dst && dst->version!=before && !VagCopyMipChain(ctx,dst,src,tb))
                            VagDropMipChain(dst);
                    }
                }
                advance = cnt * 36;
            }
            break;
        case VAG_DP2OP_BLT:
        case VAG_DP2OP_SURFACEBLT:
            {
                ULONG i;
                advance = cnt * 52UL;
                if (advance > rem) break;
                for (i = 0; i < cnt; ++i) {
                    const DWORD *b = (const DWORD *)(cmdBase + pos + i * 52UL);
                    VAG_SURF_ENTRY *dst;
                    ULONG before;
                    HRESULT hr;
                    /* DX9 UpdateSurface (SURFACEBLT) has the same wire layout
                     * as BLT, but only performs equal-size copies. The common
                     * path handles level zero and dirties the destination. */
                    if (cmd->bCommand == VAG_DP2OP_SURFACEBLT &&
                        (b[3] - b[1] != b[9] - b[7] || b[4] - b[2] != b[10] - b[8]))
                        continue;
                    dst = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, b[6]);
                    before = dst ? dst->version : 0;
                    hr = VagDp2Blt(ctx, b);
                    if (hr != DD_OK) {
                        d->dwErrorOffset = cmdOff;
                        d->ddrval = hr;
                        return DDHAL_DRIVER_HANDLED;
                    }
                    if (dst && dst->version != before) VagDropMipChain(dst);
                }
            }
            break;
        case VAG_DP2OP_COLORFILL:
            {
                ULONG i;
                advance = cnt * 24;
                if (advance > end - pos) break;
                for (i = 0; i < cnt; ++i) {
                    DWORD *cf = (DWORD *)(cmdBase + pos + i * 24);
                    VAG_SURF_ENTRY *dst = FindSurfaceOwnedScoped(ctx->ownerProcess,ctx->ddlcl, cf[0]);
                    if (dst && VagRtCpuPtr(dst) && dst->pitch >= (LONG)(dst->width * (dst->bpp / 8UL))) {
                        VagD3D_HandleClear(ctx, dst, cf[5], (const RECT *)&cf[1], 1);
                        ++dst->version;
                    }
                }
            }
            break;
        case VAG_DP2OP_ADDDIRTYRECT:
            advance = cnt * 20;
            break;
        case VAG_DP2OP_ADDDIRTYBOX:
            advance = cnt * 28;
            break;
        case VAG_DP2OP_CREATEQUERY:
        case VAG_DP2OP_ISSUEQUERY:
            {
                ULONG i;
                const DWORD *args = (const DWORD *)(cmdBase + pos);
                advance = cnt * 8UL;
                if (advance > rem) break;
                for (i = 0; i < cnt; ++i, args += 2) {
                    HRESULT hr = cmd->bCommand == VAG_DP2OP_CREATEQUERY
                        ? VagCreateEventQuery(ctx, args[0], args[1])
                        : VagIssueEventQuery(ctx, args[0], args[1]);
                    if (hr != DD_OK) {
                        d->dwErrorOffset = cmdOff;
                        d->ddrval = hr;
                        return DDHAL_DRIVER_HANDLED;
                    }
                }
            }
            break;
        case VAG_DP2OP_GENERATEMIPSUBLEVELS:
        case VAG_DP2OP_SETSTREAMSOURCEFREQ:
            advance = cnt * 8;
            break;
        case VAG_DP2OP_DELETEQUERY:
            {
                ULONG i;
                const DWORD *args = (const DWORD *)(cmdBase + pos);
                advance = cnt * 4UL;
                if (advance > rem) break;
                for (i = 0; i < cnt; ++i) VagDeleteEventQuery(ctx, args[i]);
            }
            break;
        case VAG_DP2OP_BUFFERBLT:
            advance = cnt * 24;
            break;
        case VAG_DP2OP_VOLUMEBLT:
            advance = cnt * 48;
            break;
        /* Legacy D3D7 DP2 drawing opcodes */
        case VAG_DP2OP_POINTS:
            advance = cnt * 4UL;
            ++g_dp2Diag.legacyDraw;
            break;
        case VAG_DP2OP_INDEXEDLINELIST:
            advance = cnt * 4UL;
            ++g_dp2Diag.legacyIndexed;
            break;
        case VAG_DP2OP_LINELIST:
        case VAG_DP2OP_LINESTRIP:
            advance = 2UL;
            ++g_dp2Diag.legacyDraw;
            break;
        case VAG_DP2OP_INDEXEDLINESTRIP:
            advance = 2UL + (cnt + 1UL) * 2UL;
            ++g_dp2Diag.legacyIndexed;
            break;
        case VAG_DP2OP_INDEXEDLINELIST2:
            advance = 2UL + cnt * 4UL;
            ++g_dp2Diag.legacyIndexed;
            break;
        case VAG_DP2OP_LINELIST_IMM:
            {
                ULONG pad = (4UL - ((pos - d->dwCommandOffset) & 3UL)) & 3UL;
                ULONG stride = inStride ? inStride : ctx->vbStride;
                if (!VagDp2PayloadSize(rem, pad, cnt + 1UL, stride, &advance))
                    goto malformed_dp2;
                ++g_dp2Diag.legacyImm;
            }
            break;
        case VAG_DP2OP_TRIANGLELIST:
        case VAG_DP2OP_TRIANGLESTRIP:
        case VAG_DP2OP_TRIANGLEFAN:
            advance = 2UL;
            ++g_dp2Diag.legacyDraw;
            if (advance <= rem && cnt) {
                USHORT vStart = *(const USHORT *)(cmdBase + pos);
                ULONG stride = inStride ? inStride : ctx->vbStride;
                VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                VAG_DP2_VB_RANGE vb;
                if (rt &&
                    VagDp2VbRange(ctx, d, stride, userVb, userBytes, &vb)) {
                    VAG_DRAW_CALL dc;
                    VagDp2SetDrawVertex(&dc, &vb, (ULONGLONG)vStart * stride);
                    dc.stride = stride;
                    dc.primType = (cmd->bCommand == VAG_DP2OP_TRIANGLELIST) ? 4UL
                                : (cmd->bCommand == VAG_DP2OP_TRIANGLESTRIP ? 5UL : 6UL);
                    dc.primCount = cnt;
                    dc.ib = NULL;
                    dc.ibStride = 0UL;
                    dc.baseBytes = 0;
                    dc.legacyVerts = (!ctx->hasVs8 && !ctx->vbHandle && inStride==stride && inVLen>vStart) ? inVLen-vStart : 0;
                    VagD3D_HandleDraw(ctx, rt, &dc);
                }
            }
            break;
        case VAG_DP2OP_INDEXEDTRIANGLELIST:
            advance = cnt * 8UL;
            ++g_dp2Diag.legacyIndexed;
            if (advance <= rem && cnt) {
                ULONG stride = inStride ? inStride : ctx->vbStride;
                VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                VAG_DP2_VB_RANGE vb;
                if (rt &&
                    VagDp2VbRange(ctx, d, stride, userVb, userBytes, &vb)) {
                    BOOL retain = !ctx->hasVs8 && (g_optFlags & VAG_OPT_LEGACY_STREAM);
                    USHORT *idxBuf = retain ? (USHORT *)VagEnsureScratch(&ctx->legacyIdxScratch,&ctx->legacyIdxCap,cnt*6UL,'i7gV') : (USHORT *)EngAllocMem(0,cnt*6UL,'i7gV');
                    if (idxBuf) {
                        ULONG i;
                        VAG_DRAW_CALL dc;
                        for (i = 0; i < cnt; ++i) {
                            const USHORT *t = (const USHORT *)(cmdBase + pos + i * 8UL);
                            idxBuf[i * 3 + 0] = t[0];
                            idxBuf[i * 3 + 1] = t[1];
                            idxBuf[i * 3 + 2] = t[2];
                        }
                        VagDp2SetDrawVertex(&dc, &vb, 0UL);
                        dc.stride = stride;
                        dc.primType = 4UL;
                        dc.primCount = cnt;
                        dc.ib = (const UCHAR *)idxBuf;
                        dc.ibStride = 2UL;
                        dc.baseBytes = 0;
                        dc.legacyVerts = (!ctx->hasVs8 && !ctx->vbHandle && inStride==stride) ? inVLen : 0;
                        VagD3D_HandleDraw(ctx, rt, &dc);
                        if(!retain) EngFreeMem(idxBuf);
                    }
                }
            }
            break;
        case VAG_DP2OP_INDEXEDTRIANGLESTRIP:
        case VAG_DP2OP_INDEXEDTRIANGLEFAN:
            advance = 2UL + (cnt + 2UL) * 2UL;
            ++g_dp2Diag.legacyIndexed;
            if (advance <= rem && cnt) {
                USHORT vStart = *(const USHORT *)(cmdBase + pos);
                ULONG stride = inStride ? inStride : ctx->vbStride;
                VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                VAG_DP2_VB_RANGE vb;
                if (rt && stride && vStart <= 0x7FFFFFFFUL / stride &&
                    VagDp2VbRange(ctx, d, stride, userVb, userBytes, &vb)) {
                    VAG_DRAW_CALL dc;
                    VagDp2SetDrawVertex(&dc, &vb, 0UL);
                    dc.stride = stride;
                    dc.primType = (cmd->bCommand == VAG_DP2OP_INDEXEDTRIANGLESTRIP) ? 5UL : 6UL;
                    dc.primCount = cnt;
                    dc.ib = cmdBase + pos + 2UL;
                    dc.ibStride = 2UL;
                    dc.baseBytes = (LONG)((ULONG)vStart * stride);
                    dc.legacyVerts = (!ctx->hasVs8 && !ctx->vbHandle && inStride==stride) ? inVLen : 0;
                    VagD3D_HandleDraw(ctx, rt, &dc);
                }
            }
            break;
        case VAG_DP2OP_INDEXEDTRIANGLELIST2:
            advance = 2UL + cnt * 6UL;
            ++g_dp2Diag.legacyIndexed;
            if (advance <= rem && cnt) {
                USHORT vStart = *(const USHORT *)(cmdBase + pos);
                ULONG stride = inStride ? inStride : ctx->vbStride;
                VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                VAG_DP2_VB_RANGE vb;
                if (rt && stride && vStart <= 0x7FFFFFFFUL / stride &&
                    VagDp2VbRange(ctx, d, stride, userVb, userBytes, &vb)) {
                    VAG_DRAW_CALL dc;
                    VagDp2SetDrawVertex(&dc, &vb, 0UL);
                    dc.stride = stride;
                    dc.primType = 4UL;
                    dc.primCount = cnt;
                    dc.ib = cmdBase + pos + 2UL;
                    dc.ibStride = 2UL;
                    dc.baseBytes = (LONG)((ULONG)vStart * stride);
                    dc.legacyVerts = (!ctx->hasVs8 && !ctx->vbHandle && inStride==stride) ? inVLen : 0;
                    VagD3D_HandleDraw(ctx, rt, &dc);
                }
            }
            break;
        case VAG_DP2OP_TRIANGLEFAN_IMM:
            {
                ULONG stride = inStride ? inStride : ctx->vbStride;
                ULONG relAfterFlags = (pos - d->dwCommandOffset) + 4UL;
                ULONG pad = (4UL - (relAfterFlags & 3UL)) & 3UL;
                ULONG header = 4UL + pad;
                if (!VagDp2PayloadSize(rem, header, cnt + 2UL, stride, &advance))
                    goto malformed_dp2;
                ++g_dp2Diag.legacyImm;
                if (cnt) {
                    VAG_SURF_ENTRY *rt = VagCurrentTarget(ctx);
                    if (rt) {
                        VAG_DRAW_CALL dc;
                        dc.vb = cmdBase + pos + header;
                        dc.vbBytes = advance - header;
                        dc.vbStart = 0UL;
                        dc.userVbBytes = 0UL;
                        dc.stride = stride;
                        dc.primType = 6UL;
                        dc.primCount = cnt;
                        dc.ib = NULL;
                        dc.ibStride = 0UL;
                        dc.baseBytes = 0; dc.legacyVerts=0;
                        VagD3D_HandleDraw(ctx, rt, &dc);
                    }
                }
            }
            break;
        default:
            ++g_stats.unknown;
            g_stats.lastOp = cmd->bCommand;
            ++g_dp2Diag.unknownCount[cmd->bCommand];
            if (!g_dp2Diag.firstBadOp) {
                g_dp2Diag.firstBadOp = cmd->bCommand;
                g_dp2Diag.firstBadOffset = cmdOff;
                g_dp2Diag.remainingBytes = rem;
            }
            if (g_parseUnknown) {
                LPVOID nextCmd = NULL;
                BOOL stable = FALSE;
                HRESULT pr = VagInvokeUnknownParser(ctx->ownerProcess, (LPVOID)cmd, &nextCmd, &stable);
                if (!stable || LookupContext(d->dwhContext) != ctx) {
                    d->dwErrorOffset = cmdOff;
                    d->ddrval = DDERR_WASSTILLDRAWING;
                    return DDHAL_DRIVER_HANDLED;
                }
                if (pr == 0 && (ULONG_PTR)nextCmd > (ULONG_PTR)cmd &&
                    (ULONG_PTR)nextCmd <= (ULONG_PTR)(cmdBase + end)) {
                    pos = (ULONG)((const UCHAR *)nextCmd - cmdBase);
                    continue;
                }
            }
            d->dwErrorOffset = cmdOff;
            d->ddrval = 0x88760BB8UL; /* D3DERR_COMMAND_UNPARSED */
            return DDHAL_DRIVER_HANDLED;
        }
        if (advance <= rem) {
            pos += advance;
            continue;
        }
malformed_dp2:
        if (!g_dp2Diag.firstBadOp) {
            g_dp2Diag.firstBadOp = cmd->bCommand;
            g_dp2Diag.firstBadOffset = cmdOff;
            g_dp2Diag.remainingBytes = rem;
        }
        d->dwErrorOffset = cmdOff;
        d->ddrval = 0x88760BB8UL; /* D3DERR_COMMAND_UNPARSED */
        return DDHAL_DRIVER_HANDLED;
    }
    d->dwErrorOffset = 0;
    if (ctx->pendingEventQueries) {
        ULONG capacity = d->lpDDCommands->lpGbl->dwLinearSize;
        if (d->dwCommandOffset < capacity)
            d->dwErrorOffset = VagWriteQueryResponses(ctx,
                cmdBase + d->dwCommandOffset, capacity - d->dwCommandOffset);
    }
    d->ddrval = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* Win32k passes process memory in the USERMEM union, not a kernel
 * DD_SURFACE_LOCAL. Snapshot through the authenticated miniport under SEH,
 * then parse only the private immutable copy. Keep the display DLL linked
 * solely to Win32k; XP cannot load it with ntoskrnl imports. Bound allocation
 * and every derived draw
 * span; in-flight hardware uploads do not retain the process pointer. */
static DWORD APIENTRY VagD3D_DrawPrimitives2Scoped(LPD3DNTHAL_DRAWPRIMITIVES2DATA d)
{
    ULONG_PTR address;
    ULONG size, stride;
    UCHAR *copy;
    HANDLE miniport;
    VAG_D3D_CTX *ctx;
    DWORD ret;
    const ULONG maxUpBytes = 32UL * 1024UL * 1024UL;

    if (!d || !(d->dwFlags & VAG_DP2_USERMEMVERTICES) || !d->dwVertexLength)
        return VagD3D_DrawPrimitives2Impl(d, NULL, 0);

    address = (ULONG_PTR)d->lpDDVertex;
    stride = d->dwVertexSize;
    if (!address || !stride || stride > 256UL ||
        d->dwVertexLength > maxUpBytes / stride ||
        d->dwVertexOffset > 0xFFFFFFFFUL - address)
        goto invalid;
    address += d->dwVertexOffset;
    size = d->dwVertexLength * stride;
    if (size > 0xFFFFFFFFUL - address) goto invalid;

    copy = (UCHAR *)EngAllocMem(0, size, 'puVV');
    if (!copy) {
        d->dwErrorOffset = 0;
        d->ddrval = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }
    /* Use the current context's transport, not a global adapter fallback.
     * No process pointer is dereferenced by this display DLL. */
    if (!(ctx = LookupContext(d->dwhContext))) {
        EngFreeMem(copy);
        goto invalid;
    }
    miniport = ctx->miniport;
    if (!miniport) {
        EngFreeMem(copy);
        goto invalid;
    }
    if (!VagReadProcessBytes(miniport, copy, (const UCHAR *)address, size)) {
        EngFreeMem(copy);
        goto invalid;
    }
    ret = VagD3D_DrawPrimitives2Impl(d, copy, size);
    EngFreeMem(copy);
    return ret;

invalid:
    d->dwErrorOffset = 0;
    d->ddrval = DDERR_INVALIDPARAMS;
    return DDHAL_DRIVER_HANDLED;
}

static D3DNTHAL_CALLBACKS g_d3dCallbacks = {
    sizeof(D3DNTHAL_CALLBACKS),
    VagD3D_ContextCreate,
    VagD3D_ContextDestroy
};

static D3DNTHAL_GLOBALDRIVERDATA g_d3dGlobal;
static DWORD APIENTRY VagDD_CanCreateD3DBuffer(PDD_CANCREATESURFACEDATA d)
{
    DWORD caps;
    if (!d || !d->lpDDSurfaceDesc) return DDHAL_DRIVER_NOTHANDLED;
    caps = d->lpDDSurfaceDesc->ddsCaps.dwCaps;
    d->ddRVal = (caps & DDSCAPS_EXECUTEBUFFER)
        ? DD_OK : DDERR_UNSUPPORTED;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_CreateD3DBuffer(PDD_CREATESURFACEDATA d)
{
    DD_SURFACE_LOCAL *surface;
    DD_SURFACE_GLOBAL *buffer;
    DDSURFACEDESC *desc;
    DWORD size;
    if (!d || !d->lpDDSurfaceDesc || d->dwSCnt != 1 ||
        !d->lplpSList || !d->lplpSList[0] || !d->lplpSList[0]->lpGbl) {
        return DDHAL_DRIVER_NOTHANDLED;
    }
    surface = d->lplpSList[0];
    desc = d->lpDDSurfaceDesc;
    size = (desc->dwFlags & DDSD_LINEARSIZE) ? desc->dwLinearSize : desc->dwWidth;
    if (!(surface->ddsCaps.dwCaps & DDSCAPS_EXECUTEBUFFER) ||
        size == 0 || size > 0x7fffffffUL) {
        d->ddRVal = DDERR_UNSUPPORTED;
        return DDHAL_DRIVER_HANDLED;
    }
    buffer = surface->lpGbl;
    buffer->fpVidMem = DDHAL_PLEASEALLOC_USERMEM;
    buffer->dwUserMemSize = size;
    buffer->dwBlockSizeY = 1;
    buffer->lPitch = (LONG)size;
    desc->lPitch = (LONG)size;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_DestroyD3DBufferScoped(PDD_DESTROYSURFACEDATA d, HANDLE owner)
{
    ULONG i;
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    ++g_perf2.d3dBufDestroy;
    if (d->lpDDSurface) {
        DD_SURFACE_GLOBAL *gbl = d->lpDDSurface->lpGbl;
        for (i = 0; i < VAG_MAX_SURFACES; ++i) {
            VAG_SURF_ENTRY *se = &g_surfaces[i];
            if (se->active && se->ownerProcess == owner &&
                se->lcl == d->lpDDSurface && se->gbl == gbl)
                VagForgetSurface(se);
        }
    }
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_LockD3DBufferScoped(PDD_LOCKDATA d)
{
    DD_SURFACE_GLOBAL *gbl;
    ULONG_PTR base;
    if (!d || !d->lpDDSurface || !d->lpDDSurface->lpGbl) return DDHAL_DRIVER_NOTHANDLED;
    gbl = d->lpDDSurface->lpGbl;
    if (gbl->fpVidMem < 0x10000UL) return DDHAL_DRIVER_NOTHANDLED;
    ++g_perf2.d3dBufLock;
    base = (ULONG_PTR)gbl->fpVidMem;
    if (d->bHasRect) base += (ULONG_PTR)(LONG_PTR)d->rArea.left;
    if (!(d->dwFlags & DDLOCK_READONLY)) {
        VAG_SURF_ENTRY *se = FindSurfaceForCallback(d->lpDDSurface);
        if (se) {
            se->version++;
            se->locked = TRUE;
        }
    }
    d->lpSurfData = (LPVOID)base;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_UnlockD3DBufferScoped(PDD_UNLOCKDATA d)
{
    if (!d || !d->lpDDSurface || !d->lpDDSurface->lpGbl) return DDHAL_DRIVER_NOTHANDLED;
    ++g_perf2.d3dBufUnlock;
    {
        VAG_SURF_ENTRY *se = FindSurfaceForCallback(d->lpDDSurface);
        if (se && se->locked) {
            se->version++;
            se->locked = FALSE;
            se->everUnlocked = TRUE;
        } else if (se) {
            ++g_hudDiag[5];
        }
    }
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* XP exposes the buffer table to the runtime when its callbacks are registered.
 * DirectDraw owns the user-memory allocations requested by CreateD3DBuffer. */
static DD_D3DBUFCALLBACKS g_d3dBufferCallbacks = {
    sizeof(DD_D3DBUFCALLBACKS),
    DDHAL_D3DBUFCB32_CANCREATED3DBUF |
    DDHAL_D3DBUFCB32_CREATED3DBUF |
    DDHAL_D3DBUFCB32_DESTROYD3DBUF |
    DDHAL_D3DBUFCB32_LOCKD3DBUF |
    DDHAL_D3DBUFCB32_UNLOCKD3DBUF,
    VagDD_CanCreateD3DBuffer,
    VagDD_CreateD3DBuffer,
    VagDD_DestroyD3DBuffer,
    VagDD_LockD3DBuffer,
    VagDD_UnlockD3DBuffer
};

static DDSURFACEDESC g_texFormats[5];

static VOID InitTexFormats(VOID)
{
    ULONG i;
    ZeroBytes(g_texFormats, sizeof(g_texFormats));
    for (i = 0; i < 5UL; ++i) {
        g_texFormats[i].dwSize = sizeof(DDSURFACEDESC);
        g_texFormats[i].dwFlags = DDSD_PIXELFORMAT | DDSD_CAPS;
        g_texFormats[i].ddsCaps.dwCaps = DDSCAPS_TEXTURE;
        g_texFormats[i].ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    }
    /* 0: A8R8G8B8 */
    g_texFormats[0].ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_ALPHAPIXELS;
    g_texFormats[0].ddpfPixelFormat.dwRGBBitCount = 32;
    g_texFormats[0].ddpfPixelFormat.dwRBitMask = 0x00FF0000;
    g_texFormats[0].ddpfPixelFormat.dwGBitMask = 0x0000FF00;
    g_texFormats[0].ddpfPixelFormat.dwBBitMask = 0x000000FF;
    g_texFormats[0].ddpfPixelFormat.dwRGBAlphaBitMask = 0xFF000000;
    /* 1: X8R8G8B8 */
    g_texFormats[1].ddpfPixelFormat.dwFlags = DDPF_RGB;
    g_texFormats[1].ddpfPixelFormat.dwRGBBitCount = 32;
    g_texFormats[1].ddpfPixelFormat.dwRBitMask = 0x00FF0000;
    g_texFormats[1].ddpfPixelFormat.dwGBitMask = 0x0000FF00;
    g_texFormats[1].ddpfPixelFormat.dwBBitMask = 0x000000FF;
    /* 2: R5G6B5 */
    g_texFormats[2].ddpfPixelFormat.dwFlags = DDPF_RGB;
    g_texFormats[2].ddpfPixelFormat.dwRGBBitCount = 16;
    g_texFormats[2].ddpfPixelFormat.dwRBitMask = 0xF800;
    g_texFormats[2].ddpfPixelFormat.dwGBitMask = 0x07E0;
    g_texFormats[2].ddpfPixelFormat.dwBBitMask = 0x001F;
    /* 3: A1R5G5B5 */
    g_texFormats[3].ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_ALPHAPIXELS;
    g_texFormats[3].ddpfPixelFormat.dwRGBBitCount = 16;
    g_texFormats[3].ddpfPixelFormat.dwRBitMask = 0x7C00;
    g_texFormats[3].ddpfPixelFormat.dwGBitMask = 0x03E0;
    g_texFormats[3].ddpfPixelFormat.dwBBitMask = 0x001F;
    g_texFormats[3].ddpfPixelFormat.dwRGBAlphaBitMask = 0x8000;
    /* 4: A4R4G4B4 */
    g_texFormats[4].ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_ALPHAPIXELS;
    g_texFormats[4].ddpfPixelFormat.dwRGBBitCount = 16;
    g_texFormats[4].ddpfPixelFormat.dwRBitMask = 0x0F00;
    g_texFormats[4].ddpfPixelFormat.dwGBitMask = 0x00F0;
    g_texFormats[4].ddpfPixelFormat.dwBBitMask = 0x000F;
    g_texFormats[4].ddpfPixelFormat.dwRGBAlphaBitMask = 0xF000;
}

static VOID InitD3DGlobalData(VOID)
{
    InitTexFormats();
    ZeroBytes(&g_d3dGlobal, sizeof(g_d3dGlobal));
    g_d3dGlobal.dwSize = sizeof(g_d3dGlobal);
    g_d3dGlobal.hwCaps.dwSize = sizeof(D3DNTHALDEVICEDESC_V1);
    g_d3dGlobal.hwCaps.dwFlags = D3DDD_COLORMODEL | D3DDD_DEVCAPS |
                                 D3DDD_TRANSFORMCAPS | D3DDD_LIGHTINGCAPS |
                                 D3DDD_BCLIPPING | D3DDD_LINECAPS |
                                 D3DDD_TRICAPS | D3DDD_DEVICERENDERBITDEPTH |
                                 D3DDD_DEVICEZBUFFERBITDEPTH | D3DDD_MAXVERTEXCOUNT;
    g_d3dGlobal.hwCaps.dcmColorModel = D3DCOLOR_RGB;
    g_d3dGlobal.hwCaps.dwDevCaps = D3DDEVCAPS_EXECUTESYSTEMMEMORY |
                                   D3DDEVCAPS_FLOATTLVERTEX |
                                   D3DDEVCAPS_TLVERTEXSYSTEMMEMORY |
                                   D3DDEVCAPS_TEXTURESYSTEMMEMORY |
                                   D3DDEVCAPS_TEXTUREVIDEOMEMORY |
                                   D3DDEVCAPS_DRAWPRIMTLVERTEX |
                                   D3DDEVCAPS_CANRENDERAFTERFLIP |
                                   D3DDEVCAPS_DRAWPRIMITIVES2 |
                                   D3DDEVCAPS_DRAWPRIMITIVES2EX |
                                   D3DDEVCAPS_HWTRANSFORMANDLIGHT |
                                   D3DDEVCAPS_HWRASTERIZATION;
    g_d3dGlobal.hwCaps.dwDeviceRenderBitDepth = DDBD_16 | DDBD_32;
    g_d3dGlobal.hwCaps.dwDeviceZBufferBitDepth = DDBD_16 | DDBD_24 | DDBD_32;
    /* D3DIM reserves an additional 32 TL vertices in its 16-bit execute VB. */
    g_d3dGlobal.hwCaps.dwMaxVertexCount = 65503;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwSize = sizeof(D3DPRIMCAPS);
    g_d3dGlobal.hwCaps.dpcTriCaps.dwMiscCaps = D3DPMISCCAPS_CULLNONE |
                                               D3DPMISCCAPS_CULLCW |
                                               D3DPMISCCAPS_CULLCCW;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwRasterCaps = D3DPRASTERCAPS_DITHER |
                                                 D3DPRASTERCAPS_ZTEST |
                                                 D3DPRASTERCAPS_FOGVERTEX |
                                                 D3DPRASTERCAPS_FOGTABLE;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwZCmpCaps = D3DPCMPCAPS_ALWAYS |
                                               D3DPCMPCAPS_LESS |
                                               D3DPCMPCAPS_LESSEQUAL |
                                               D3DPCMPCAPS_EQUAL |
                                               D3DPCMPCAPS_GREATER |
                                               D3DPCMPCAPS_GREATEREQUAL |
                                               D3DPCMPCAPS_NOTEQUAL;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwSrcBlendCaps = 0x00001FFFUL;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwDestBlendCaps = 0x00001FFFUL;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwAlphaCmpCaps = 0x000000FFUL;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwShadeCaps = 0x00084208UL;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwTextureCaps = D3DPTEXTURECAPS_PERSPECTIVE |
                                                  D3DPTEXTURECAPS_ALPHA |
                                                  D3DPTEXTURECAPS_TRANSPARENCY |
                                                  0x00000400UL | /* PROJECTED */
                                                  0x00000800UL | /* CUBEMAP */
                                                  0x00004000UL | /* MIPMAP */
                                                  0x00010000UL;  /* MIPCUBEMAP */
    g_d3dGlobal.hwCaps.dpcTriCaps.dwTextureFilterCaps = D3DPTFILTERCAPS_NEAREST |
                                                        D3DPTFILTERCAPS_LINEAR |
                                                        D3DPTFILTERCAPS_MIPNEAREST |
                                                        D3DPTFILTERCAPS_MIPLINEAR;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwTextureBlendCaps = D3DPTBLENDCAPS_COPY | D3DPTBLENDCAPS_MODULATE | D3DPTBLENDCAPS_DECAL |
                                                     D3DPTBLENDCAPS_MODULATEALPHA | D3DPTBLENDCAPS_DECALALPHA | D3DPTBLENDCAPS_ADD;
    g_d3dGlobal.hwCaps.dpcTriCaps.dwTextureAddressCaps = D3DPTADDRESSCAPS_WRAP |
                                                         D3DPTADDRESSCAPS_MIRROR |
                                                         D3DPTADDRESSCAPS_CLAMP;
    g_d3dGlobal.hwCaps.dpcLineCaps = g_d3dGlobal.hwCaps.dpcTriCaps;
    g_d3dGlobal.dwNumTextureFormats = sizeof(g_texFormats) / sizeof(g_texFormats[0]);
    g_d3dGlobal.lpTextureFormats = g_texFormats;
}

static DWORD APIENTRY VagDD_GetDriverState(PDD_GETDRIVERSTATEDATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->ddRVal = DDERR_CURRENTLYNOTAVAIL;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD APIENTRY VagDD_GetDriverInfo(PDD_GETDRIVERINFODATA d)
{
    if (!d) return DDHAL_DRIVER_NOTHANDLED;
    d->dwActualSize = 0;
    d->ddRVal = DDERR_CURRENTLYNOTAVAIL;

    /* No nonlocal heap: do not claim phantom nonlocal BLT capabilities. */
    if (GuidEq(&d->guidInfo, &GUID_NonLocalVidMemCaps))
        return DDHAL_DRIVER_NOTHANDLED;
    if (GuidEq(&d->guidInfo, &GUID_D3DCallbacks3)) {
        D3DNTHAL_CALLBACKS3 *cb3 = (D3DNTHAL_CALLBACKS3 *)d->lpvData;
        if (cb3 && d->dwExpectedSize >= sizeof(*cb3)) {
            ZeroBytes(cb3, sizeof(*cb3));
            cb3->dwSize = sizeof(*cb3);
            cb3->dwFlags = D3DHAL3_CB32_VALIDATETEXTURESTAGESTATE |
                           D3DHAL3_CB32_DRAWPRIMITIVES2;
            cb3->ValidateTextureStageState = VagD3D_ValidateTextureStageState;
            cb3->DrawPrimitives2 = VagD3D_DrawPrimitives2;
            d->dwActualSize = sizeof(*cb3);
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_D3DExtendedCaps)) {
        D3DNTHAL_D3DEXTENDEDCAPS *ec = (D3DNTHAL_D3DEXTENDEDCAPS *)d->lpvData;
        if (ec && d->dwExpectedSize >= sizeof(*ec)) {
            ZeroBytes(ec, sizeof(*ec));
            ec->dwSize = sizeof(*ec);
            ec->dwMaxTextureWidth = 4096;
            ec->dwMaxTextureHeight = 4096;
            ec->dwMaxTextureRepeat = 8192;
            ec->dwMaxTextureAspectRatio = 4096;
            ec->dwMaxAnisotropy = 16;
            ec->dwFVFCaps = 8UL; /* supported vertex texture coordinate sets */
            ec->wMaxTextureBlendStages = 8;
            ec->wMaxSimultaneousTextures = 8;
            ec->dwMaxActiveLights = 8;
            d->dwActualSize = sizeof(*ec);
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_D3DParseUnknownCommandCallback)) {
        g_parseUnknown = d->lpvData;
        d->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_ZPixelFormats)) {
        if (d->lpvData && d->dwExpectedSize >= sizeof(DWORD) + 2 * sizeof(DDPIXELFORMAT)) {
            DWORD *cnt = (DWORD *)d->lpvData;
            DDPIXELFORMAT *pf = (DDPIXELFORMAT *)((UCHAR *)d->lpvData + sizeof(DWORD));
            /* XP consumes a DWORD count followed by DDPIXELFORMAT entries. */
            *cnt = 2;
            ZeroBytes(pf, 2 * sizeof(DDPIXELFORMAT));
            pf[0].dwSize = sizeof(DDPIXELFORMAT);
            pf[0].dwFlags = DDPF_ZBUFFER;
            pf[0].dwZBufferBitDepth = 16;
            pf[0].dwZBitMask = 0x0000FFFF;
            pf[1].dwSize = sizeof(DDPIXELFORMAT);
            pf[1].dwFlags = DDPF_ZBUFFER | DDPF_STENCILBUFFER;
            pf[1].dwZBufferBitDepth = 32;
            pf[1].dwStencilBitDepth = 8;
            pf[1].dwZBitMask = 0x00FFFFFF;
            pf[1].dwStencilBitMask = 0xFF000000;
            d->dwActualSize = sizeof(DWORD) + 2 * sizeof(DDPIXELFORMAT);
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_DDStereoMode) && d->lpvData &&
        d->dwExpectedSize >= sizeof(VAG_GDI2)) {
        VAG_GDI2 *g2 = (VAG_GDI2 *)d->lpvData;
        if (g2->dwMagic == VAG_GDI2_MAGIC) {
            DWORD sz = g2->dwExpectedSize;
            DWORD *out = (DWORD *)d->lpvData;
            /* DD_GETDRIVERINFO2DATA is a special protocol: the outer
             * DD_GETDRIVERINFODATA.dwExpectedSize is not used for
             * GetDriverInfo2. The inner size bounds each fixed response
             * below. Ordinary GetDriverInfo requests keep the outer bound. */
            if (g2->dwType == VAG_GDI2_DXVERSION && sz >= 0x18) {
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETDDIVERSION && sz >= 0x18) {
                /* Keep the input DX version in out[4]. */
                out[5] = VAG_DX9_DDI_VERSION;
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if ((g2->dwType == VAG_GDI2_GETD3DCAPS9 && sz >= VAG_D3DCAPS9_SIZE) ||
                (g2->dwType == VAG_GDI2_GETD3DCAPS8 && sz >= VAG_D3DCAPS8_SIZE)) {
                BOOL caps9 = (g2->dwType == VAG_GDI2_GETD3DCAPS9);
                DWORD capsSize = caps9 ? VAG_D3DCAPS9_SIZE : VAG_D3DCAPS8_SIZE;

                /* D3DCAPS8 is the common prefix of D3DCAPS9. */
                ZeroBytes(d->lpvData, capsSize);
                out[0]  = 1;          /* DeviceType = D3DDEVTYPE_HAL */
                out[1]  = 0;          /* AdapterOrdinal */
                out[2]  = 0x00020000; /* Caps: READ_SCANLINE */
                /* XP d3d9.dll reconstructs PresentationIntervals from these
                 * legacy DDCAPS2 bits in the raw GDI2 Caps2 word. It ignores
                 * out[5] for the immediate flag and masks the legacy bit out
                 * of public D3DCAPS9.Caps2. No extra interval modes promised. */
                out[3]  = 0x20000000UL | DDCAPS2_FLIPNOVSYNC; /* DYNAMICTEXTURES + immediate */
                out[5]  = 0x80000001; /* PresentationIntervals: IMMEDIATE | ONE */
                out[6]  = 0x00000001; /* CursorCaps: COLOR */
                out[7]  = g_d3dGlobal.hwCaps.dwDevCaps;
                out[8]  = 0x00002FF2; /* PrimitiveMiscCaps (+bit13 required for SM2.0) */
                out[9]  = 0x001771BF; /* RasterCaps */
                out[10] = 0x000000FF; /* ZCmpCaps */
                out[11] = 0x00001FFF; /* SrcBlendCaps */
                out[12] = 0x00001FFF; /* DestBlendCaps */
                out[13] = 0x000000FF; /* AlphaCmpCaps */
                out[14] = 0x00084208; /* ShadeCaps */
                out[15] = g_d3dGlobal.hwCaps.dpcTriCaps.dwTextureCaps;
                out[16] = 0x07030700; /* TextureFilterCaps */
                out[17] = 0x07030700; /* CubeTextureFilterCaps */
                out[19] = 0x0000003F; /* TextureAddressCaps */
                out[21] = 0x0000001F; /* LineCaps */
                out[22] = 4096;       /* MaxTextureWidth */
                out[23] = 4096;       /* MaxTextureHeight */
                out[25] = 8192;       /* MaxTextureRepeat */
                out[26] = 4096;       /* MaxTextureAspectRatio */
                out[27] = 16;         /* MaxAnisotropy */
                out[28] = 0x4F7FFFFF; /* MaxVertexW */
                out[34] = 0x000000FF; /* StencilCaps */
                out[35] = 0x00100008; /* FVFCaps */
                out[36] = 0x00FFFFFF; /* TextureOpCaps */
                out[37] = 8;          /* MaxTextureBlendStages */
                out[38] = 8;          /* MaxSimultaneousTextures */
                out[39] = 0x0000003B; /* VertexProcessingCaps */
                out[40] = 8;          /* MaxActiveLights */
                out[41] = 6;          /* MaxUserClipPlanes */
                out[42] = 4;          /* MaxVertexBlendMatrices */
                out[43] = 8;          /* MaxVertexBlendMatrixIndex */
                out[44] = 0x42800000; /* MaxPointSize (64.0f) */
                out[45] = 0x000FFFFF; /* MaxPrimitiveCount */
                out[46] = 0x000FFFFF; /* MaxVertexIndex */
                out[47] = 16;         /* MaxStreams */
                out[48] = 256;        /* MaxStreamStride */
                out[49] = caps9 ? 0xFFFE0300 : 0xFFFE0200; /* vs_3_0 / vs_2_0 */
                out[50] = 256;        /* MaxVertexShaderConst */
                out[51] = caps9 ? 0xFFFF0300 : 0xFFFF0200; /* ps_3_0 / ps_2_0 */
                out[52] = 0x41000000; /* PixelShader1xMaxValue (8.0f) */
                if (caps9) {
                    /* Required by XP SP3 d3d9.dll SM3.0 capability validation. */
                    out[8]  |= 0x00020000UL | 0x00010000UL; /* SEPARATEALPHABLEND | FOGANDSPECULARALPHA */
                    out[9]  |= VAG_D3DPRASTERCAPS_SCISSORTEST | 0x07422000UL; /* +DEPTHBIAS|SLOPESCALEDEPTHBIAS|COLORPERSPECTIVE */
                    out[11] |= 0x00003FFFUL; /* +BLENDFACTOR */
                    out[12] |= 0x00003FFFUL; /* +BLENDFACTOR */
                    out[15] |= 0x0000A040UL; /* +VOLUMEMAP|MIPVOLUMEMAP|TEXREPEATNOTSCALEDBYSIZE */
                    out[18] = 0x07030700UL;  /* VolumeTextureFilterCaps */
                    out[20] = 0x0000003FUL;  /* VolumeTextureAddressCaps */
                    out[24] = 256UL;         /* MaxVolumeExtent */
                    out[29] = 0xC7000000UL;  /* GuardBandLeft (-32768.0f, required >= 8192 for VS3.0) */
                    out[30] = 0xC7000000UL;  /* GuardBandTop (-32768.0f) */
                    out[31] = 0x47000000UL;  /* GuardBandRight (32768.0f) */
                    out[32] = 0x47000000UL;  /* GuardBandBottom (32768.0f) */
                    out[34] |= 0x000001FFUL; /* +TWOSIDED */
                    out[53] = VAG_D3DDEVCAPS2_STREAMOFFSET |
                              0x00000010UL | /* CAN_STRETCHRECT_FROM_TEXTURES */
                              0x00000040UL;  /* VERTEXELEMENTSCANSHARESTREAMOFFSET */
                    out[58] = 1;             /* NumberOfAdaptersInGroup */
                    out[59] = 0x000003FF;    /* DeclTypes */
                    out[60] = 1;             /* NumSimultaneousRTs */
                    out[61] = 0x03000300UL;  /* StretchRectFilterCaps: POINT | LINEAR */
                    out[62] = 0x00000001;    /* VS20Caps.Caps: PREDICATION */
                    out[63] = 24;            /* VS20Caps.DynamicFlowControlDepth */
                    out[64] = 32;            /* VS20Caps.NumTemps */
                    out[65] = 4;             /* VS20Caps.StaticFlowControlDepth */
                    out[66] = 0x0000001F;    /* PS20Caps.Caps */
                    out[67] = 24;            /* PS20Caps.DynamicFlowControlDepth */
                    out[68] = 32;            /* PS20Caps.NumTemps */
                    out[69] = 4;             /* PS20Caps.StaticFlowControlDepth */
                    out[70] = 512;           /* PS20Caps.NumInstructionSlots */
                    out[71] = 0x01010100UL;  /* VertexTextureFilterCaps */
                    out[72] = 65535UL;       /* MaxVShaderInstructionsExecuted */
                    out[73] = 65535UL;       /* MaxPShaderInstructionsExecuted */
                    out[74] = 512UL;         /* MaxVertexShader30InstructionSlots */
                    out[75] = 512UL;         /* MaxPixelShader30InstructionSlots */
                }
                d->dwActualSize = capsSize;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETFORMATCOUNT && sz >= 0x18) {
                out[4] = sizeof(g_d3dFormats) / sizeof(g_d3dFormats[0]);
                out[5] = 0;
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETFORMAT && sz >= 0x14 + sizeof(DDPIXELFORMAT)) {
                DWORD idx = out[4];
                DDPIXELFORMAT *pf = (DDPIXELFORMAT *)(out + 5);
                if (idx >= sizeof(g_d3dFormats) / sizeof(g_d3dFormats[0])) {
                    d->ddRVal = DDERR_INVALIDPARAMS;
                    return DDHAL_DRIVER_HANDLED;
                }
                ZeroBytes(pf, sizeof(*pf));
                pf->dwSize = sizeof(*pf);
                pf->dwFlags = DDPF_D3DFORMAT;
                pf->dwFourCC = g_d3dFormats[idx];
                if (pf->dwFourCC == 75 || pf->dwFourCC == 77 || pf->dwFourCC == 80) {
                    /* ZSTENCIL + ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH (0x80) */
                    pf->dwOperations = D3DFORMAT_OP_ZSTENCIL | 0x00000080UL;
                } else if (pf->dwFourCC == 22 || pf->dwFourCC == 21 || pf->dwFourCC == 23) {
                    pf->dwOperations = D3DFORMAT_OP_TEXTURE |
                                       D3DFORMAT_OP_VOLUMETEXTURE |
                                       D3DFORMAT_OP_CUBETEXTURE |
                                       D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                       D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET |
                                       0x00000100UL | /* SAME_FORMAT_UP_TO_ALPHA_RT */
                                       0x00004000UL;  /* OFFSCREENPLAIN */
                    if (pf->dwFourCC != 21) {
                        pf->dwOperations |= D3DFORMAT_OP_DISPLAYMODE |
                                            D3DFORMAT_OP_3DACCELERATION;
                    }
                } else if (pf->dwFourCC == 114) {
                    /* R32F: RT + Cube + Volume + VertexTexture, NOFILTER */
                    pf->dwOperations = D3DFORMAT_OP_TEXTURE |
                                       D3DFORMAT_OP_VOLUMETEXTURE |
                                       D3DFORMAT_OP_CUBETEXTURE |
                                       D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                       D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET |
                                       0x00004000UL | /* OFFSCREENPLAIN */
                                       0x00040000UL | /* NOFILTER */
                                       0x00800000UL;  /* VERTEXTEXTURE */
                } else if (pf->dwFourCC == 116) {
                    /* A32B32G32R32F: RT + Volume + VertexTexture (Shader Particles) */
                    pf->dwOperations = D3DFORMAT_OP_TEXTURE |
                                       D3DFORMAT_OP_VOLUMETEXTURE |
                                       D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                       D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET |
                                       0x00004000UL | /* OFFSCREENPLAIN */
                                       0x00800000UL;  /* VERTEXTEXTURE */
                } else if (pf->dwFourCC == 115) {
                    pf->dwOperations = D3DFORMAT_OP_TEXTURE |
                                       D3DFORMAT_OP_VOLUMETEXTURE |
                                       D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                       D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET |
                                       0x00004000UL;  /* OFFSCREENPLAIN */
                } else if (pf->dwFourCC == 111 || pf->dwFourCC == 112 ||
                           pf->dwFourCC == 113 || pf->dwFourCC == 34 ||
                           pf->dwFourCC == 36) {
                    pf->dwOperations = D3DFORMAT_OP_TEXTURE |
                                       D3DFORMAT_OP_VOLUMETEXTURE |
                                       D3DFORMAT_OP_CUBETEXTURE |
                                       D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                       D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET |
                                       0x00004000UL;  /* OFFSCREENPLAIN */
                } else {
                    pf->dwOperations = D3DFORMAT_OP_TEXTURE |
                                       D3DFORMAT_OP_VOLUMETEXTURE |
                                       D3DFORMAT_OP_CUBETEXTURE;
                }
                d->dwActualSize = 0x14 + sizeof(*pf);
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETEXTENDEDMODECOUNT && sz >= 0x18) {
                out[4] = 0;
                d->dwActualSize = 0x18;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETD3DQUERYCOUNT && sz >= 0x14) {
                out[4] = 1; /* EVENT only */
                d->dwActualSize = 0x14;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETD3DQUERY && sz >= 0x14 && out[4] == 0) {
                out[4] = VAG_D3DQUERY_EVENT;
                d->dwActualSize = 0x14;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
            if (g2->dwType == VAG_GDI2_GETADAPTERGROUP && sz >= 0x1c) {
                out[4] = 1; /* ulUniqueAdapterGroupId */
                out[5] = 0; /* Reserved */
                out[6] = 0; /* Reserved */
                d->dwActualSize = 0x1c;
                d->ddRVal = DD_OK;
                return DDHAL_DRIVER_HANDLED;
            }
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_UpdateNonLocalHeap))
        return DDHAL_DRIVER_NOTHANDLED;
    /* Report the driver-managed offscreen surface pool (EngAllocPrivateUserMem
     * backed by host Neptune VRAM, capped at VAG_SURFACE_ALLOC_BUDGET minus the
     * DirectDraw-managed BAR0 heap so dxg.sys never double-counts BAR0). */
    if (GuidEq(&d->guidInfo, &GUID_MiscellaneousCallbacks)) {
        PDD_MISCELLANEOUSCALLBACKS mc = (PDD_MISCELLANEOUSCALLBACKS)d->lpvData;
        if (mc && d->dwExpectedSize >= sizeof(*mc)) {
            ZeroBytes(mc, sizeof(*mc));
            mc->dwSize = sizeof(*mc);
            mc->dwFlags = DDHAL_MISCCB32_GETAVAILDRIVERMEMORY;
            mc->GetAvailDriverMemory = VagDD_GetAvailDriverMemory;
            d->dwActualSize = sizeof(*mc);
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    if (GuidEq(&d->guidInfo, &GUID_Miscellaneous2Callbacks)) {
        DD_MISCELLANEOUS2CALLBACKS *mc2 = (DD_MISCELLANEOUS2CALLBACKS *)d->lpvData;
        if (mc2 && d->dwExpectedSize >= sizeof(*mc2)) {
            ZeroBytes(mc2, sizeof(*mc2));
            mc2->dwSize = sizeof(*mc2);
            mc2->dwFlags = DDHAL_MISC2CB32_CREATESURFACEEX |
                           DDHAL_MISC2CB32_GETDRIVERSTATE |
                           DDHAL_MISC2CB32_DESTROYDDLOCAL;
            mc2->CreateSurfaceEx = VagDD_CreateSurfaceEx;
            mc2->GetDriverState = VagDD_GetDriverState;
            mc2->DestroyDDLocal = VagDD_DestroyDDLocal;
            d->dwActualSize = sizeof(*mc2);
            d->ddRVal = DD_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        return DDHAL_DRIVER_NOTHANDLED;
    }
    return DDHAL_DRIVER_NOTHANDLED;
}

BOOL APIENTRY VagGetDirectDrawInfo(DHPDEV dhpdev, DD_HALINFO *pHalInfo,
                                   DWORD *pdwNumHeaps, VIDEOMEMORY *pvmList,
                                   DWORD *pdwNumFourCCCodes, DWORD *pdwFourCC)
{
    VAG_PDEV_DD *pdev = (VAG_PDEV_DD *)dhpdev;
    ULONG primaryBytes, fbLen, heapBytes, numHeaps = 0;

    UNREFERENCED_PARAMETER(pdwFourCC);
    if (!pdev || !pHalInfo || !pdwNumHeaps || !pdwNumFourCCCodes) return FALSE;
    if (!pdev->memory.FrameBufferBase) return FALSE;

    InitD3DGlobalData();
    ZeroBytes(pHalInfo, sizeof(*pHalInfo));
    pHalInfo->dwSize = sizeof(*pHalInfo);
    pHalInfo->dwFlags = DDHALINFO_ISPRIMARYDISPLAY |
                        DDHALINFO_GETDRIVERINFOSET |
                        DDHALINFO_GETDRIVERINFO2;

    primaryBytes = (ULONG)pdev->mode.ScreenStride * pdev->mode.VisScreenHeight;
    fbLen = pdev->memory.FrameBufferLength;
    heapBytes = primaryBytes < fbLen ? fbLen - primaryBytes : 0;

    pHalInfo->vmiData.fpPrimary = 0;
    pHalInfo->vmiData.pvPrimary = pdev->memory.FrameBufferBase;
    pHalInfo->vmiData.dwDisplayWidth = pdev->mode.VisScreenWidth;
    pHalInfo->vmiData.dwDisplayHeight = pdev->mode.VisScreenHeight;
    pHalInfo->vmiData.lDisplayPitch = pdev->mode.ScreenStride;
    pHalInfo->vmiData.dwOffscreenAlign = 16;
    pHalInfo->vmiData.dwOverlayAlign = 16;
    pHalInfo->vmiData.dwTextureAlign = 16;
    pHalInfo->vmiData.dwZBufferAlign = 16;
    pHalInfo->vmiData.dwAlphaAlign = 16;
    pHalInfo->vmiData.ddpfDisplay.dwSize = sizeof(DDPIXELFORMAT);
    pHalInfo->vmiData.ddpfDisplay.dwFlags = DDPF_RGB;
    pHalInfo->vmiData.ddpfDisplay.dwRGBBitCount = pdev->mode.BitsPerPlane;
    pHalInfo->vmiData.ddpfDisplay.dwRBitMask = pdev->mode.RedMask;
    pHalInfo->vmiData.ddpfDisplay.dwGBitMask = pdev->mode.GreenMask;
    pHalInfo->vmiData.ddpfDisplay.dwBBitMask = pdev->mode.BlueMask;

    pHalInfo->ddCaps.dwSize = sizeof(DDCORECAPS);
    pHalInfo->ddCaps.dwCaps = DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH |
                              DDCAPS_CANBLTSYSMEM | DDCAPS_COLORKEY | DDCAPS_READSCANLINE |
                              DDCAPS_3D;
    /* Immediate (no vblank wait) presents are implemented by our CPU/Metal
     * flip/copy paths. XP's D3D runtime filters INTERVAL_IMMEDIATE without
     * this DirectDraw core capability, even if GDI2 reports the interval. */
    pHalInfo->ddCaps.dwCaps2 = DDCAPS2_CANRENDERWINDOWED | DDCAPS2_FLIPNOVSYNC;
    pHalInfo->ddCaps.dwCKeyCaps = DDCKEYCAPS_SRCBLT | DDCKEYCAPS_DESTBLT;
    pHalInfo->ddCaps.dwRops[0] = 0x00000001UL; /* BLACKNESS (0x00) */
    pHalInfo->ddCaps.dwRops[3] = 0x00000040UL; /* SRCINVERT (0x66) */
    pHalInfo->ddCaps.dwRops[4] = 0x00000100UL; /* SRCAND    (0x88) */
    pHalInfo->ddCaps.dwRops[6] = 0x00001000UL; /* SRCCOPY   (0xCC) */
    pHalInfo->ddCaps.dwRops[7] = 0x80004000UL; /* SRCPAINT (0xEE) | WHITENESS (0xFF) */
    pHalInfo->ddCaps.dwSVBCaps = DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH | DDCAPS_COLORKEY;
    pHalInfo->ddCaps.dwSVBCKeyCaps = DDCKEYCAPS_SRCBLT | DDCKEYCAPS_DESTBLT;
    pHalInfo->ddCaps.dwSVBFXCaps = DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHY |
                                   0x00000400UL | 0x00001000UL;
    CopyBytesDD(pHalInfo->ddCaps.dwSVBRops, pHalInfo->ddCaps.dwRops, sizeof(pHalInfo->ddCaps.dwRops));
    pHalInfo->ddCaps.dwFXCaps = DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHY |
                                0x00000400UL | 0x00001000UL; /* BLTSHRINKX | BLTSHRINKY */
    pHalInfo->ddCaps.ddsCaps.dwCaps = DDSCAPS_BACKBUFFER | DDSCAPS_FLIP |
                                      DDSCAPS_COMPLEX | DDSCAPS_MIPMAP |
                                      DDSCAPS_OFFSCREENPLAIN | DDSCAPS_PRIMARYSURFACE |
                                      DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY |
                                      DDSCAPS_LOCALVIDMEM |
                                      DDSCAPS_3DDEVICE | DDSCAPS_ZBUFFER;
    {
        ULONG aperture = 0, returned = 0, poolCap = 0, used, drvFree;
        if (pdev->miniport &&
            EngDeviceIoControl(pdev->miniport, VAG_QUERY_APERTURE_IOCTL,
                               NULL, 0, &aperture, sizeof(aperture),
                               &returned) == 0 &&
            returned == sizeof(aperture) && aperture) {
            poolCap = aperture > VAG_SURFACE_ALLOC_BUDGET
                ? VAG_SURFACE_ALLOC_BUDGET : aperture;
        }
        EngAcquireSemaphore(g_registryLock);
        g_driverPoolTotal = poolCap > heapBytes ? poolCap - heapBytes : 0;
        used = g_surfaceAllocBytes;
        drvFree = used < g_driverPoolTotal ? g_driverPoolTotal - used : 0;
        pHalInfo->ddCaps.dwVidMemTotal = heapBytes + g_driverPoolTotal;
        pHalInfo->ddCaps.dwVidMemFree = heapBytes + drvFree;
        EngReleaseSemaphore(g_registryLock);
    }
    pHalInfo->lpD3DGlobalDriverData = &g_d3dGlobal;
    pHalInfo->lpD3DHALCallbacks = &g_d3dCallbacks;
    pHalInfo->lpD3DBufCallbacks = &g_d3dBufferCallbacks;
    pHalInfo->GetDriverInfo = VagDD_GetDriverInfo;

    /* Match reported heap count exactly to populated VIDEOMEMORY entries (rev 0x1142D). */
    numHeaps = heapBytes > 4096UL ? 1 : 0;

    *pdwNumFourCCCodes = 0;
    *pdwNumHeaps = numHeaps;

    if (pvmList) {
        ULONG idx = 0;
        if (numHeaps) {
            pvmList[idx].dwFlags = VIDMEM_ISLINEAR;
            pvmList[idx].fpStart = (FLATPTR)primaryBytes;
            pvmList[idx].fpEnd = (FLATPTR)(fbLen - 1);
            pvmList[idx].ddsCaps.dwCaps = 0;
            pvmList[idx].ddsCapsAlt.dwCaps = 0;
            idx++;
        }

    }
    return TRUE;
}

static DWORD APIENTRY VagDD_SetColorKey(PDD_SETCOLORKEYDATA d)
{
    if (!d || !d->lpDDSurface) return DDHAL_DRIVER_NOTHANDLED;
    ++g_dp2Diag.ddSetCkCalls;
    if (d->dwFlags & 0x00000008UL) /* DDCKEY_SRCBLT */
        d->lpDDSurface->ddckCKSrcBlt = d->ckNew;
    if (d->dwFlags & 0x00000002UL) /* DDCKEY_DESTBLT */
        d->lpDDSurface->ddckCKDestBlt = d->ckNew;
    d->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

BOOL APIENTRY VagEnableDirectDraw(DHPDEV dhpdev,
                                  DD_CALLBACKS *pCallBacks,
                                  DD_SURFACECALLBACKS *pSurfaceCallBacks,
                                  DD_PALETTECALLBACKS *pPaletteCallBacks)
{
    (VOID)dhpdev;
    if (pCallBacks) {
        pCallBacks->dwSize = sizeof(*pCallBacks);
        pCallBacks->dwFlags = DDHAL_CB32_CANCREATESURFACE |
                              DDHAL_CB32_CREATESURFACE |
                              DDHAL_CB32_MAPMEMORY |
                              DDHAL_CB32_WAITFORVERTICALBLANK |
                              DDHAL_CB32_GETSCANLINE;
        pCallBacks->CanCreateSurface = VagDD_CanCreateSurface;
        pCallBacks->CreateSurface = VagDD_CreateSurface;
        pCallBacks->MapMemory = VagDD_MapMemory;
        pCallBacks->WaitForVerticalBlank = VagDD_WaitForVerticalBlank;
        pCallBacks->GetScanLine = VagDD_GetScanLine;
    }
    if (pSurfaceCallBacks) {
        pSurfaceCallBacks->dwSize = sizeof(*pSurfaceCallBacks);
        pSurfaceCallBacks->dwFlags = DDHAL_SURFCB32_DESTROYSURFACE |
                                     DDHAL_SURFCB32_LOCK |
                                     DDHAL_SURFCB32_UNLOCK |
                                     DDHAL_SURFCB32_BLT |
                                     DDHAL_SURFCB32_FLIP |
                                     DDHAL_SURFCB32_GETBLTSTATUS |
                                     DDHAL_SURFCB32_GETFLIPSTATUS |
                                     DDHAL_SURFCB32_SETCOLORKEY;
        pSurfaceCallBacks->DestroySurface = VagDD_DestroySurface;
        pSurfaceCallBacks->Lock = VagDD_Lock;
        pSurfaceCallBacks->Unlock = VagDD_Unlock;
        pSurfaceCallBacks->Blt = VagDD_Blt;
        pSurfaceCallBacks->Flip = VagDD_Flip;
        pSurfaceCallBacks->GetBltStatus = VagDD_GetBltStatus;
        pSurfaceCallBacks->GetFlipStatus = VagDD_GetFlipStatus;
        pSurfaceCallBacks->SetColorKey = VagDD_SetColorKey;
    }
    if (pPaletteCallBacks) {
        pPaletteCallBacks->dwSize = sizeof(*pPaletteCallBacks);
        pPaletteCallBacks->dwFlags = 0;
    }
    return TRUE;
}

VOID APIENTRY VagDD_InvalidatePdevScanouts(DHPDEV dhpdev)
{
    VAG_PDEV_DD *pdev = (VAG_PDEV_DD *)dhpdev;
    ULONG_PTR fbVa;
    ULONG i, k, stripe;
    if (!pdev || !g_registryLock) return;
    fbVa = (ULONG_PTR)pdev->memory.FrameBufferBase;
    {
        HANDLE thread = EngGetCurrentThreadId();
        EngAcquireSemaphore(g_registryLock);
        for (i = 0; i < VAG_OWNER_STRIPES; ++i) {
            if (g_scopeThread[i] == thread) {
                ++g_scopeRundownReentry;
                EngReleaseSemaphore(g_registryLock);
                return;
            }
        }
        EngReleaseSemaphore(g_registryLock);
    }
    for (stripe = 0; stripe < VAG_OWNER_STRIPES; ++stripe) {
        HSEMAPHORE h = VagEnterStripe(stripe, NULL);
        if (!h) return;
        for (i = 0; i < VAG_MAX_SURFACES; ++i) {
            VAG_SURF_ENTRY *se = &g_surfaces[i];
            if (se->active && VagOwnerStripe(se->ownerProcess) == stripe &&
                se->pdev == pdev) {
                se->scanout = NULL;
            }
        }
        for (i = 0; i < VAG_MAX_D3D_CTX; ++i) {
            VAG_D3D_CTX *ctx = &g_contexts[i];
            VAG_NPT_RING *r = &ctx->nptRing;
            if (!ctx->active || VagOwnerStripe(ctx->ownerProcess) != stripe ||
                ctx->pdev != pdev) continue;
            if (r->open) VagDiscardFlipSlots(r);
            if (fbVa) {
                if (r->rtValid && r->rtFpVidMem == fbVa) {
                    r->rtValid = FALSE;
                    r->rtDirty = FALSE;
                    r->rtFpVidMem = 0;
                }
                for (k = 0; k < VAG_NPT_RT_POOL; ++k) {
                    if (r->rtPool[k].rtValid && r->rtPool[k].rtFpVidMem == fbVa) {
                        r->rtPool[k].rtValid = FALSE;
                        r->rtPool[k].rtDirty = FALSE;
                        r->rtPool[k].rtFpVidMem = 0;
                    }
                }
            }
        }
        VagLeaveOwner(h);
    }
}

VOID APIENTRY VagDisableDirectDraw(DHPDEV dhpdev)
{
    ULONG i, stripe;
    /* Documented to run when the last DD client finishes. Still acquire
     * each scope separately so outstanding callbacks have completed before
     * releasing their PDEV-dependent resources. Never dereference a foreign
     * user pointer during system-context rundown. */
    {
        HANDLE thread = EngGetCurrentThreadId();
        EngAcquireSemaphore(g_registryLock);
        for (i=0; i<VAG_OWNER_STRIPES; ++i) {
            if (g_scopeThread[i] == thread) {
                /* Documented last-client rundown must not reenter a live
                 * DD callback. Never nest waits onto another stripe. */
                ++g_scopeRundownReentry;
                EngReleaseSemaphore(g_registryLock);
                return;
            }
        }
        EngReleaseSemaphore(g_registryLock);
    }
    for (stripe=0; stripe<VAG_OWNER_STRIPES; ++stripe) {
        HSEMAPHORE h = VagEnterStripe(stripe,NULL);
        if (!h) return;
        for (i=0; i<VAG_MAX_SURFACES; ++i) {
            VAG_SURF_ENTRY *se = &g_surfaces[i];
            if (se->active && VagOwnerStripe(se->ownerProcess) == stripe &&
                se->pdev == (VAG_PDEV_DD *)dhpdev) {
                se->scanout = NULL;
            }
        }
        for (i=0; i<VAG_MAX_D3D_CTX; ++i) {
            VAG_D3D_CTX *ctx = &g_contexts[i];
            if (ctx->active && VagOwnerStripe(ctx->ownerProcess) == stripe &&
                ctx->pdev == (VAG_PDEV_DD *)dhpdev && RetireContext(ctx)) {
                VagMetalShutdown(ctx);
                ReleaseContextSlot(ctx);
            }
        }
        for (i=0; i<VAG_MAX_SURFACES; ++i) {
            VAG_SURF_ENTRY *se = &g_surfaces[i];
            if (se->active && VagOwnerStripe(se->ownerProcess) == stripe &&
                se->pdev == (VAG_PDEV_DD *)dhpdev) {
                se->scanout = NULL;
                se->pdev = NULL;
            }
        }
        VagLeaveOwner(h);
    }
}
