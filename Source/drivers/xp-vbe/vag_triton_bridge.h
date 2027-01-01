/* SPDX-License-Identifier: MIT
 * C interface between vagdd.c (C89) and kernel-mode Triton shader bridge (C++).
 */
#ifndef VAG_TRITON_BRIDGE_H
#define VAG_TRITON_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _VAG_TR_ELEM {
    WORD stream;
    WORD offset;
    BYTE type;
    BYTE method;
    BYTE usage;
    BYTE usageIndex;
} VAG_TR_ELEM;

/* Canonical SWVP vertex: 11 x float4 (176 bytes):
 *   slot 0: POSITION (clip-space SV_Position)
 *   slot 1: COLOR0
 *   slot 2: COLOR1
 *   slot 3..10: TEXCOORD0..7
 */
#define VAG_CANON_VTX_FLOATS 44UL
#define VAG_CANON_VTX_BYTES  (VAG_CANON_VTX_FLOATS * 4UL)

void VagTr_Free(PVOID ptr);

BOOL VagTr_CompilePs(const UINT *tokens, ULONG codeBytes,
                     UCHAR alphaFunc, ULONG rtMask, ULONG boundTexMask,
                     ULONG fp16RtMask, ULONG opaqueTexMask, ULONG texDimMask,
                     PVOID *outDxbc, ULONG *outBytes,
                     ULONG *outMaxConstF, USHORT *outPsInMask,
                     ULONG *outUsesTexMask);

const char *VagTr_UsageName(UCHAR usage);
ULONG VagTr_DeclTypeToDxgi(BYTE declType, UCHAR *outCompType);

BOOL VagTr_ParseVsInputs(const UINT *tokens, ULONG codeBytes,
                         ULONG *outInMask,
                         UCHAR outInUsage[16],
                         UCHAR outInUsageIdx[16]);

BOOL VagTr_CompileVs(const UINT *tokens, ULONG codeBytes,
                     const UCHAR inputCompType[16],
                     USHORT psInMask, BOOL hasPosT,
                     ULONG clipPlaneMask,
                     PVOID *outVsDxbc, ULONG *outVsBytes,
                     PVOID *outIlSigDxbc, ULONG *outIlSigBytes,
                     ULONG *outMaxConstF,
                     ULONG *outInMask,
                     UCHAR outInUsage[16],
                     UCHAR outInUsageIdx[16],
                     ULONG *outUsesTexMask);

BOOL VagTr_FillVsMiscCb2(ULONG vpW, ULONG vpH, const DWORD clipPlanes[6][4],
                         DWORD outCb2[32]);

BOOL VagTr_BuildPassthroughVs(USHORT psInMask,
                              PVOID *outVsDxbc, ULONG *outVsBytes,
                              PVOID *outIlSigDxbc, ULONG *outIlSigBytes);

BOOL VagTr_BuildFfTlTssVs(PVOID *outVsDxbc, ULONG *outVsBytes,
                        PVOID *outIlSigDxbc, ULONG *outIlSigBytes);
BOOL VagTr_BuildFfWvpVs(USHORT slotMask,
                        PVOID *outVsDxbc, ULONG *outVsBytes,
                        PVOID *outIlSigDxbc, ULONG *outIlSigBytes);

/* Compact FF VS matching vagshaders.h kVagPsBlobs[0..2][0..7]:
 *   o0 = SV_Position (reg 0), o1 = TEXCOORD0 (reg 1), o2 = COLOR0 (reg 2)
 *   slotMask bit0=POSITION0, bit1=TEXCOORD0, bit2=COLOR0.
 */
BOOL VagTr_BuildFfCompactVs(USHORT slotMask,
                            PVOID *outVsDxbc, ULONG *outVsBytes,
                            PVOID *outIlSigDxbc, ULONG *outIlSigBytes);

/* D3D row-vector transforms, stored as IEEE-754 bits in the C driver. */
typedef struct {
    DWORD matrix[3][16]; /* world0, view, projection */
    DWORD combined[16];
    DWORD rasterWvp[16]; /* transposed WVP including raster pixel-center offset */
    ULONG rasterVpW, rasterVpH;
    BOOL rasterValid;
    BOOL dirty;
    BOOL identity;
} VAG_TR_TRANSFORMS;
typedef struct {
    DWORD diffuse[4];
    DWORD ambient[4];
    DWORD specular[4];
    DWORD emissive[4];
    DWORD power;
} VAG_TR_MATERIAL;
typedef struct {
    BOOL  valid;
    BOOL  enabled;
    DWORD type;          /* 1=POINT, 2=SPOT, 3=DIRECTIONAL */
    DWORD diffuse[4];
    DWORD ambient[4];
    DWORD position[3];
    DWORD direction[3];
} VAG_TR_LIGHT;
BOOL VagTr_SetTransform(VAG_TR_TRANSFORMS *state, ULONG slot,
                        const DWORD *matrix, BOOL multiply);
BOOL VagTr_ProjectXyz(VAG_TR_TRANSFORMS *state, UCHAR *data, ULONG stride, ULONG count, ULONG vpW, ULONG vpH);
BOOL VagTr_FillWvpCb0(VAG_TR_TRANSFORMS *state, DWORD outTransposed[16], ULONG vpW, ULONG vpH);
BOOL VagTr_FillFfLitCb1(VAG_TR_TRANSFORMS *state,
                        const VAG_TR_MATERIAL *mat,
                        const VAG_TR_LIGHT *lights, ULONG maxLights,
                        DWORD ambientArgb,
                        DWORD outCb1[18 * 4]);
BOOL VagTr_FillFfTexXfCb2(const DWORD texXforms[3][16], const BOOL valid[3],
                          DWORD outCb2[12 * 4]);
/* slotMask: bit0=POS, bit1=COL0, bit2=COL1, bit3=TEX0, bit4=TEX1, bit5=TEX2, bit6=NORMAL */
BOOL VagTr_BuildFfTssLitVs(USHORT slotMask,
                           ULONG tci0, ULONG tci1, ULONG tci2,
                           ULONG ttf0, ULONG ttf1, ULONG ttf2,
                           BOOL useLighting,
                           PVOID *outVsDxbc, ULONG *outVsBytes,
                           PVOID *outIlSigDxbc, ULONG *outIlSigBytes);

BOOL VagTr_ConvertSwvpVerts(const UCHAR *srcBase, ULONG srcStride,
                            ULONG vtxCount,
                            const VAG_TR_ELEM *elems, ULONG elemCount,
                            ULONG vpX, ULONG vpY, ULONG vpW, ULONG vpH,
                            VAG_TR_TRANSFORMS *state,
                            UCHAR *dstBase);

BOOL VagTr_FillStretchVerts(ULONG srcL, ULONG srcT, ULONG srcR, ULONG srcB,
                            ULONG srcW, ULONG srcH,
                            DWORD outVerts[6 * 9]);

#ifdef __cplusplus
}
#endif

#endif /* VAG_TRITON_BRIDGE_H */
