/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * WDDM-free standalone header shim for Triton D3D9 shader translation,
 * fixed-function VS/PS generation, and DXBC building on Windows XP x86.
 */
#ifndef TRITON_DDI9_H_INCLUDED
#define TRITON_DDI9_H_INCLUDED

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <d3d9.h>
#include <d3d9caps.h>
#include <d3d9types.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "triton_log.h"
#include "tritonDxbc.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef D3DDDI_LIGHT
#define D3DDDI_LIGHT D3DLIGHT9
#endif

#ifdef TR9_XP_STANDALONE
void xpd3d9_tr9_log(const char *fmt, ...);
#ifndef TR9_LOG
#define TR9_LOG xpd3d9_tr9_log
#endif
#endif

#ifndef TR9_LOG
#define TR9_LOG(...) ((void)0)
#endif

#define TR9_MAX_RTS            4
#define TR9_MAX_STREAMS        16
#define TR9_MAX_PS_TEXTURES    16
#define TR9_MAX_VS_TEXTURES    4
#define TR9_MAX_TSS_STAGES     8
#define TR9_MAX_LIGHTS         8
#define TR9_MAX_CLIP_PLANES    6
#define TR9_MAX_VS_CONST_F     256
#define TR9_MAX_PS_CONST_F     224
#define TR9_MAX_CONST_I        16
#define TR9_MAX_CONST_B        16
#define TR9_MAX_RS             256
#define TR9_MAX_TSS            36
#define TR9_MAX_TRANSFORMS     512
#define TR9_SHADER_VAR_CAP     64
#define TR9_FF_CACHE_CAP       64

/* D3D9 shader variant keys */
typedef struct TR9_VS_KEY {
    UINT   clipPlaneMask;
    BOOL   halfPixelOffset;
    BOOL   hasPosT;
    UINT16 psInMask;
    UCHAR  inputCompType[16]; /* 0=float, 1=uint(utof), 2=sint(itof), 3=udec3, 4=dec3n */
} TR9_VS_KEY;

typedef struct TR9_PS_KEY {
    UCHAR  alphaFunc;       /* D3DCMPFUNC (1..8; 8=ALWAYS -> no alpha test) */
    UCHAR  fogMode;         /* D3DFOGMODE (0..3) */
    UCHAR  shadeMode;       /* D3DSHADEMODE */
    UCHAR  pad0;
    UINT32 shadowMask;
    UINT32 texDimMask;
    UINT32 srgbReadMask;
    UINT16 rtMask;
    UINT16 boundTexMask;
    UINT16 opaqueTexMask;
    UINT16 fp16RtMask;
} TR9_PS_KEY;

typedef struct TRITON_SHADER9 {
    BOOL           isPS;
    UINT           verMajor;
    UINT           verMinor;
    UINT          *pTokens;
    UINT           cTokens;
    UINT64         hash;
    BOOL           readsVPos;
    BOOL           readsVFace;
    BOOL           usesConstRel;
    BOOL           usesConstIB;
    BOOL           usesPred;
    UINT16         psInLinkMask;
    UINT           inMask;
    UCHAR          inUsage[16];
    UCHAR          inUsageIdx[16];
    UINT           usesTexMask;
    UINT           texTypes[16]; /* 0=2d, 1=cube, 2=3d */
} TRITON_SHADER9;

typedef struct TR9_FF_VS_KEY {
    BOOL   hasPosT;
    BOOL   hasNormal;
    BOOL   hasDiffuse;
    BOOL   hasSpecular;
    BOOL   lighting;
    BOOL   colorVertex;
    BOOL   localViewer;
    BOOL   normalizeNormals;
    BOOL   specularEnable;
    UCHAR  diffuseSrc;
    UCHAR  specularSrc;
    UCHAR  ambientSrc;
    UCHAR  emissiveSrc;
    UCHAR  fogMode;
    BOOL   rangeFog;
    UCHAR  numTexCoords;
    UCHAR  numStages;
    UCHAR  texInComps[8];
    UCHAR  tci[8];
    UCHAR  texDim[8];
    UCHAR  texProj[8];
    UCHAR  lightMask;
    UCHAR  lightTypes[8];
    UCHAR  clipPlaneMask;
    UINT16 psInMask;
    UCHAR  texInCoordIdx[8];
    UCHAR  inputCompType[12];
} TR9_FF_VS_KEY;

typedef struct TR9_FF_PS_KEY {
    UCHAR  numStages;
    UCHAR  alphaFunc;
    UCHAR  fogMode;
    BOOL   specularEnable;
    UCHAR  colorOp[8];
    UCHAR  colorArg0[8];
    UCHAR  colorArg1[8];
    UCHAR  colorArg2[8];
    UCHAR  alphaOp[8];
    UCHAR  alphaArg0[8];
    UCHAR  alphaArg1[8];
    UCHAR  alphaArg2[8];
    UCHAR  resultArg[8];
    UCHAR  texDim[8];
    UCHAR  texProj[8];
    UCHAR  opaqueTexMask;
    BOOL   hasDiffuse;
    BOOL   hasSpecular;
} TR9_FF_PS_KEY;

typedef struct TR9_LIGHT_STATE {
    BOOL      enabled;
    BOOL      defined;
    D3DLIGHT9 data;
} TR9_LIGHT_STATE;

/* Pure FF state subset read by tr9_ff_fill_vs_constants (zero WDDM/D3D11) */
typedef struct TRITON_DEVICE9 {
    D3DMATRIX       transforms[TR9_MAX_TRANSFORMS];
    D3DVIEWPORT9    viewport;
    D3DMATERIAL9    material;
    UINT            rs[TR9_MAX_RS];
    FLOAT           clipPlanes[TR9_MAX_CLIP_PLANES][4];
    TR9_LIGHT_STATE lights[TR9_MAX_LIGHTS];
} TRITON_DEVICE9;

/* Pure helpers implemented in tritonDDI9_shader.c (standalone mode) */
UINT64 tr9_fnv1a(const void *data, size_t len);
void   tr9_color_to_float4(UINT argb, FLOAT out[4]);

/* Core shader parsing & SM4/DXBC compilation */
BOOL  tr9_shader_parse(TRITON_SHADER9 *sh, const UINT *pCode, UINT codeBytes);
void  tr9_shader_free(TRITON_SHADER9 *sh);
void *tr9_compile_shader_dxbc_parsed(const TRITON_SHADER9 *sh,
                                     const TR9_VS_KEY *vsKey,
                                     const TR9_PS_KEY *psKey,
                                     SIZE_T *pcbOut,
                                     UINT *pMaxConstFOut);
void *tr9_test_compile_shader_dxbc(const UINT *pD3D9Tokens,
                                   const TR9_VS_KEY *vsKey,
                                   const TR9_PS_KEY *psKey,
                                   SIZE_T *pcbOut);

/* Fixed-function SM4/DXBC generation & constant packing */
void  tr9_ff_fill_vs_constants(TRITON_DEVICE9 *dev, const TR9_FF_VS_KEY *key,
                               FLOAT *outVec4, UINT maxVec4);
void *tr9_test_compile_ff_dxbc(BOOL isPS,
                               const TR9_FF_VS_KEY *vsKey,
                               const TR9_FF_PS_KEY *psKey,
                               SIZE_T *pcbOut);

#ifdef __cplusplus
}
#endif

#endif /* TRITON_DDI9_H_INCLUDED */
