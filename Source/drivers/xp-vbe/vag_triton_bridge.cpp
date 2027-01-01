/* SPDX-License-Identifier: MIT
 * Kernel-mode Triton bridge for vagdisp.dll (SM2.0 PS -> DXBC, canonical
 * passthrough VS + ISGN synthesis, and SWVP vertex conversion).
 *
 * All floating-point operations run inside EngSaveFloatingPointState /
 * EngRestoreFloatingPointState so x87 state is preserved in win32k.sys.
 */
#include "triton_kern_compat.h"
#include "tritonDDI9.h"
#include "tritonDDI9_sm4.h"
#include "vag_triton_bridge.h"

/* Minimal x86 CRT runtime helpers required under /nodefaultlib in win32k.sys */
extern "C" {

int _fltused = 0;

__declspec(naked) void __cdecl _allmul(void)
{
    __asm {
        mov eax, [esp+8]        ; HI(A)
        mov ecx, [esp+16]       ; HI(B)
        or  ecx, eax
        mov ecx, [esp+12]       ; LO(B)
        jnz short allmul_hard
        mov eax, [esp+4]        ; LO(A)
        mul ecx
        ret 16
    allmul_hard:
        push ebx
        mul ecx                 ; HI(A) * LO(B)
        mov ebx, eax
        mov eax, [esp+8]        ; LO(A)
        mul dword ptr [esp+20]  ; LO(A) * HI(B)
        add ebx, eax
        mov eax, [esp+8]        ; LO(A)
        mul ecx                 ; LO(A) * LO(B) -> EDX:EAX
        add edx, ebx
        pop ebx
        ret 16
    }
}

__declspec(naked) void __cdecl _chkstk(void)
{
    __asm {
        push ecx
        lea  ecx, [esp+8]
        sub  ecx, eax
        sbb  eax, eax
        not  eax
        and  ecx, eax
        mov  eax, esp
        and  eax, 0FFFFF000h
    chkstk_loop:
        cmp  ecx, eax
        jnb  short chkstk_done
        sub  eax, 1000h
        test [eax], eax
        jmp  short chkstk_loop
    chkstk_done:
        mov  eax, esp
        mov  esp, ecx
        mov  ecx, [eax]
        mov  eax, [eax+4]
        push eax
        ret
    }
}

} /* extern "C" */

static UINT g_vagWaFlags = 0;

extern "C" unsigned int npt_host_workaround_flags(void)
{
    return g_vagWaFlags;
}

extern "C" void npt_set_host_workaround_flags(unsigned int flags)
{
    g_vagWaFlags = flags;
}

extern "C" void xpd3d9_tr9_log(const char *fmt, ...)
{
    (void)fmt;
}

extern "C" void VagTr_Free(PVOID ptr)
{
    if (ptr) vag_triton_free(ptr);
}

static BOOL VagSaveFp(UCHAR **outBuf, ULONG *outBytes)
{
    ULONG need = EngSaveFloatingPointState(NULL, 0);
    UCHAR *buf;
    *outBuf = NULL;
    if (outBytes) *outBytes = 0;
    if (need == 0) need = 512UL;
    if (need > 4096UL) return FALSE;
    buf = (UCHAR *)EngAllocMem(FL_ZERO_MEMORY, need, 'pFgV');
    if (!buf) return FALSE;
    if (!EngSaveFloatingPointState(buf, need)) {
        EngFreeMem(buf);
        return FALSE;
    }
    *outBuf = buf;
    if (outBytes) *outBytes = need;
    return TRUE;
}

static void VagRestoreFp(UCHAR *buf)
{
    if (!buf) return;
    EngRestoreFloatingPointState(buf);
    EngFreeMem(buf);
}

extern "C" BOOL VagTr_CompilePs(const UINT *tokens, ULONG codeBytes,
                                UCHAR alphaFunc, ULONG rtMask, ULONG boundTexMask,
                                ULONG fp16RtMask, ULONG opaqueTexMask, ULONG texDimMask,
                                PVOID *outDxbc, ULONG *outBytes,
                                ULONG *outMaxConstF, USHORT *outPsInMask,
                                ULONG *outUsesTexMask)
{
    TRITON_SHADER9 sh;
    TR9_PS_KEY key;
    SIZE_T cbOut = 0;
    UINT maxConst = 0;
    void *dxbc = NULL;
    UCHAR *fp = NULL;

    if (!tokens || codeBytes < 8 || !outDxbc || !outBytes) return FALSE;
    *outDxbc = NULL;
    *outBytes = 0;
    if (outMaxConstF) *outMaxConstF = 0;
    if (outPsInMask) *outPsInMask = 0;
    if (outUsesTexMask) *outUsesTexMask = 0;

    if (!VagSaveFp(&fp, NULL)) return FALSE;

    vag_kmemset(&sh, 0, sizeof(sh));
    if (!tr9_shader_parse(&sh, tokens, (UINT)codeBytes) || !sh.isPS) {
        tr9_shader_free(&sh);
        VagRestoreFp(fp);
        return FALSE;
    }

    vag_kmemset(&key, 0, sizeof(key));
    key.alphaFunc = alphaFunc ? alphaFunc : 8; /* D3DCMP_ALWAYS */
    key.rtMask = (UINT16)(rtMask ? rtMask : 1);
    key.boundTexMask = (UINT16)boundTexMask;
    key.fp16RtMask = (UINT16)fp16RtMask;
    key.opaqueTexMask = (UINT16)opaqueTexMask;
    key.texDimMask = texDimMask;

    dxbc = tr9_compile_shader_dxbc_parsed(&sh, NULL, &key, &cbOut, &maxConst);
    if (outPsInMask) *outPsInMask = sh.psInLinkMask;
    if (outUsesTexMask) *outUsesTexMask = sh.usesTexMask;
    if (outMaxConstF) *outMaxConstF = maxConst;
    tr9_shader_free(&sh);
    VagRestoreFp(fp);

    if (!dxbc || !cbOut) {
        if (dxbc) vag_triton_free(dxbc);
        return FALSE;
    }
    *outDxbc = dxbc;
    *outBytes = (ULONG)cbOut;
    return TRUE;
}

extern "C" const char *VagTr_UsageName(UCHAR usage)
{
    switch (usage) {
    case D3DDECLUSAGE_POSITION:     return "POSITION";
    case D3DDECLUSAGE_BLENDWEIGHT:  return "BLENDWEIGHT";
    case D3DDECLUSAGE_BLENDINDICES: return "BLENDINDICES";
    case D3DDECLUSAGE_NORMAL:       return "NORMAL";
    case D3DDECLUSAGE_PSIZE:        return "PSIZE";
    case D3DDECLUSAGE_TEXCOORD:     return "TEXCOORD";
    case D3DDECLUSAGE_TANGENT:      return "TANGENT";
    case D3DDECLUSAGE_BINORMAL:     return "BINORMAL";
    case D3DDECLUSAGE_TESSFACTOR:   return "TESSFACTOR";
    case D3DDECLUSAGE_POSITIONT:    return "POSITIONT";
    case D3DDECLUSAGE_COLOR:        return "COLOR";
    case D3DDECLUSAGE_FOG:          return "FOG";
    case 12:                        return "DEPTH";
    case 13:                        return "SAMPLE";
    default:                        return "TEXCOORD";
    }
}

extern "C" ULONG VagTr_DeclTypeToDxgi(BYTE declType, UCHAR *outCompType)
{
    UCHAR ct = 0;
    ULONG fmt = 2UL; /* DXGI_FORMAT_R32G32B32A32_FLOAT */
    switch (declType) {
    case 0:  fmt = 41UL; ct = 0; break; /* FLOAT1 -> R32_FLOAT */
    case 1:  fmt = 16UL; ct = 0; break; /* FLOAT2 -> R32G32_FLOAT */
    case 2:  fmt = 6UL;  ct = 0; break; /* FLOAT3 -> R32G32B32_FLOAT */
    case 3:  fmt = 2UL;  ct = 0; break; /* FLOAT4 -> R32G32B32A32_FLOAT */
    case 4:  fmt = 87UL; ct = 0; break; /* D3DCOLOR -> B8G8R8A8_UNORM */
    case 5:  fmt = 30UL; ct = 1; break; /* UBYTE4 -> R8G8B8A8_UINT */
    case 6:  fmt = 37UL; ct = 2; break; /* SHORT2 -> R16G16_SINT */
    case 7:  fmt = 13UL; ct = 2; break; /* SHORT4 -> R16G16B16A16_SINT */
    case 8:  fmt = 28UL; ct = 0; break; /* UBYTE4N -> R8G8B8A8_UNORM */
    case 9:  fmt = 35UL; ct = 0; break; /* SHORT2N -> R16G16_SNORM */
    case 10: fmt = 11UL; ct = 0; break; /* SHORT4N -> R16G16B16A16_SNORM */
    case 11: fmt = 36UL; ct = 0; break; /* USHORT2N -> R16G16_UNORM */
    case 12: fmt = 12UL; ct = 0; break; /* USHORT4N -> R16G16B16A16_UNORM */
    case 13: fmt = 42UL; ct = 3; break; /* UDEC3 -> R32_UINT (packed 10-10-10) */
    case 14: fmt = 42UL; ct = 4; break; /* DEC3N -> R32_UINT (packed 10-10-10) */
    case 15: fmt = 34UL; ct = 0; break; /* FLOAT16_2 -> R16G16_FLOAT */
    case 16: fmt = 10UL; ct = 0; break; /* FLOAT16_4 -> R16G16B16A16_FLOAT */
    default: fmt = 2UL;  ct = 0; break;
    }
    if (outCompType) *outCompType = ct;
    return fmt;
}

extern "C" BOOL VagTr_ParseVsInputs(const UINT *tokens, ULONG codeBytes,
                                    ULONG *outInMask,
                                    UCHAR outInUsage[16],
                                    UCHAR outInUsageIdx[16])
{
    TRITON_SHADER9 sh;
    UCHAR *fp = NULL;
    BOOL ok;

    if (outInMask) *outInMask = 0;
    if (outInUsage) vag_kmemset(outInUsage, 0, 16);
    if (outInUsageIdx) vag_kmemset(outInUsageIdx, 0, 16);
    if (!tokens || codeBytes < 8) return FALSE;
    if (!VagSaveFp(&fp, NULL)) return FALSE;

    vag_kmemset(&sh, 0, sizeof(sh));
    ok = tr9_shader_parse(&sh, tokens, (UINT)codeBytes) && !sh.isPS;
    if (ok) {
        if (outInMask) *outInMask = sh.inMask;
        for (UINT r = 0; r < 16; ++r) {
            if (outInUsage) outInUsage[r] = sh.inUsage[r];
            if (outInUsageIdx) outInUsageIdx[r] = sh.inUsageIdx[r];
        }
    }
    tr9_shader_free(&sh);
    VagRestoreFp(fp);
    return ok ? TRUE : FALSE;
}

extern "C" BOOL VagTr_CompileVs(const UINT *tokens, ULONG codeBytes,
                                const UCHAR inputCompType[16],
                                USHORT psInMask, BOOL hasPosT,
                                ULONG clipPlaneMask,
                                PVOID *outVsDxbc, ULONG *outVsBytes,
                                PVOID *outIlSigDxbc, ULONG *outIlSigBytes,
                                ULONG *outMaxConstF,
                                ULONG *outInMask,
                                UCHAR outInUsage[16],
                                UCHAR outInUsageIdx[16],
                                ULONG *outUsesTexMask)
{
    TRITON_SHADER9 sh;
    TR9_VS_KEY key;
    SIZE_T cbVs = 0, cbSig = 0;
    UINT maxConst = 0;
    void *vsDxbc = NULL;
    void *sigDxbc = NULL;
    const char *names[16];
    UINT idxs[16];
    UINT regs[16];
    UINT nSig = 0;
    UCHAR *fp = NULL;

    if (!tokens || codeBytes < 8 || !outVsDxbc || !outVsBytes ||
        !outIlSigDxbc || !outIlSigBytes) {
        return FALSE;
    }
    *outVsDxbc = NULL;
    *outVsBytes = 0;
    *outIlSigDxbc = NULL;
    *outIlSigBytes = 0;
    if (outMaxConstF) *outMaxConstF = 0;
    if (outInMask) *outInMask = 0;
    if (outUsesTexMask) *outUsesTexMask = 0;

    if (!VagSaveFp(&fp, NULL)) return FALSE;

    vag_kmemset(&sh, 0, sizeof(sh));
    if (!tr9_shader_parse(&sh, tokens, (UINT)codeBytes) || sh.isPS) {
        tr9_shader_free(&sh);
        VagRestoreFp(fp);
        return FALSE;
    }

    vag_kmemset(&key, 0, sizeof(key));
    key.halfPixelOffset = TRUE;
    key.psInMask = psInMask ? psInMask : 0xFFFFu;
    key.hasPosT = hasPosT ? TRUE : FALSE;
    key.clipPlaneMask = clipPlaneMask & 0x3Fu;
    if (inputCompType) {
        for (UINT i = 0; i < 16; ++i) key.inputCompType[i] = inputCompType[i];
    }

    vsDxbc = tr9_compile_shader_dxbc_parsed(&sh, &key, NULL, &cbVs, &maxConst);
    if (vsDxbc && cbVs) {
        BOOL anyNonFloat = FALSE;
        unsigned char compReg[32];
        vag_kmemset(compReg, 0, sizeof(compReg));
        for (UINT r = 0; r < 16; ++r) {
            if (key.inputCompType[r] != 0) {
                anyNonFloat = TRUE;
                compReg[r] = (key.inputCompType[r] == 2) ? 2 : 1;
            }
        }
        if (anyNonFloat) {
            SIZE_T cbRecon = 0;
            void *pRecon = tritonReconcileVsInputSig(vsDxbc, cbVs, compReg, &cbRecon);
            if (pRecon && cbRecon) {
                vag_triton_free(vsDxbc);
                vsDxbc = pRecon;
                cbVs = cbRecon;
            }
        }
    }
    if (outMaxConstF) *outMaxConstF = maxConst;
    if (outInMask) *outInMask = sh.inMask;
    if (outUsesTexMask) *outUsesTexMask = sh.usesTexMask;
    for (UINT r = 0; r < 16; ++r) {
        if (outInUsage) outInUsage[r] = sh.inUsage[r];
        if (outInUsageIdx) outInUsageIdx[r] = sh.inUsageIdx[r];
        if (sh.inMask & (1u << r)) {
            names[nSig] = VagTr_UsageName(sh.inUsage[r]);
            idxs[nSig] = sh.inUsageIdx[r];
            regs[nSig] = r;
            ++nSig;
        }
    }
    if (nSig == 0) {
        names[0] = "POSITION";
        idxs[0] = 0;
        regs[0] = 0;
        nSig = 1;
    }
    sigDxbc = tritonBuildInputSigDxbc(names, idxs, regs, nSig, &cbSig);
    tr9_shader_free(&sh);
    VagRestoreFp(fp);

    if (!vsDxbc || !cbVs || !sigDxbc || !cbSig) {
        if (vsDxbc) vag_triton_free(vsDxbc);
        if (sigDxbc) vag_triton_free(sigDxbc);
        return FALSE;
    }
    *outVsDxbc = vsDxbc;
    *outVsBytes = (ULONG)cbVs;
    *outIlSigDxbc = sigDxbc;
    *outIlSigBytes = (ULONG)cbSig;
    return TRUE;
}


extern "C" BOOL VagTr_FillVsMiscCb2(ULONG vpW, ULONG vpH, const DWORD clipPlanes[6][4],
                                    DWORD outCb2[32])
{
    UCHAR *fp = NULL;
    float *f;
    if (!outCb2) return FALSE;
    vag_kmemset(outCb2, 0, 32 * 4);
    if (!VagSaveFp(&fp, NULL)) return FALSE;
    f = (float *)outCb2;
    f[0] = 1.0f / (vpW ? (float)vpW : 1.0f);
    f[1] = -1.0f / (vpH ? (float)vpH : 1.0f);
    VagRestoreFp(fp);
    if (clipPlanes) {
        vag_kmemcpy(&outCb2[4], clipPlanes, 6 * 16);
    }
    return TRUE;
}

/* Canonical semantic table for slots 0..10 */
static const char *kCanonNames[11] = {
    "POSITION",
    "COLOR", "COLOR",
    "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD",
    "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD"
};
static const UINT kCanonIdx[11] = {
    0,
    0, 1,
    0, 1, 2, 3,
    4, 5, 6, 7
};
static const UINT kCanonRegs[11] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10
};

extern "C" BOOL VagTr_BuildPassthroughVs(USHORT psInMask,
                                         PVOID *outVsDxbc, ULONG *outVsBytes,
                                         PVOID *outIlSigDxbc, ULONG *outIlSigBytes)
{
    SM4Buf code;
    SIZE_T cbVs = 0, cbSig = 0;
    void *vsDxbc = NULL;
    void *sigDxbc = NULL;
    UCHAR *fp = NULL;

    (void)psInMask;
    if (!outVsDxbc || !outVsBytes || !outIlSigDxbc || !outIlSigBytes) return FALSE;
    *outVsDxbc = NULL;
    *outVsBytes = 0;
    *outIlSigDxbc = NULL;
    *outIlSigBytes = 0;

    if (!VagSaveFp(&fp, NULL)) return FALSE;

    sm4_init(&code, 512);
    sm4_emit(&code, 0); /* version patched by sm4_finalize_dxbc */
    sm4_emit(&code, 0); /* length patched by sm4_finalize_dxbc */
    sm4_dcl_global_flags(&code);

    /* Declare all 11 canonical input/output slots so one VS + one IL serves
     * every SM2.0 PS linkage mask without per-shader VS recompilation. */
    for (UINT slot = 0; slot < 11; ++slot) {
        sm4_dcl_input_vs(&code, slot, 0xFu);
    }
    sm4_dcl_output_siv(&code, TR9_LINK_POS, 0xFu, D3D10_SB_NAME_POSITION);
    for (UINT slot = 1; slot < 11; ++slot) {
        sm4_dcl_output(&code, slot, 0xFu);
    }
    for (UINT slot = 0; slot < 11; ++slot) {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, slot, 0xFu);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, slot, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
    }
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_RET, 0);
        sm4_end_ins(&code, p);
    }

    vsDxbc = sm4_finalize_dxbc(&code, FALSE, &cbVs);
    sm4_free(&code);
    sigDxbc = tritonBuildInputSigDxbc(kCanonNames, kCanonIdx, kCanonRegs, 11, &cbSig);
    VagRestoreFp(fp);

    if (!vsDxbc || !cbVs || !sigDxbc || !cbSig) {
        if (vsDxbc) vag_triton_free(vsDxbc);
        if (sigDxbc) vag_triton_free(sigDxbc);
        return FALSE;
    }
    *outVsDxbc = vsDxbc;
    *outVsBytes = (ULONG)cbVs;
    *outIlSigDxbc = sigDxbc;
    *outIlSigBytes = (ULONG)cbSig;
    return TRUE;
}


static BOOL VagBuildFfCanonicalVs(USHORT slotMask, BOOL projected,
                                   PVOID *outVsDxbc, ULONG *outVsBytes,
                                   PVOID *outIlSigDxbc, ULONG *outIlSigBytes)
{
    SM4Buf code;
    SIZE_T cbVs = 0, cbSig = 0;
    void *vsDxbc = NULL;
    void *sigDxbc = NULL;
    const char *names[11];
    UINT idxs[11];
    UINT regs[11];
    UINT nSig = 0;
    UCHAR *fp = NULL;

    if (!outVsDxbc || !outVsBytes || !outIlSigDxbc || !outIlSigBytes) return FALSE;
    *outVsDxbc = NULL;
    *outVsBytes = 0;
    *outIlSigDxbc = NULL;
    *outIlSigBytes = 0;
    slotMask = (USHORT)((slotMask | 1u) & 0x07FFu);

    if (!VagSaveFp(&fp, NULL)) return FALSE;

    sm4_init(&code, 1024);
    sm4_emit(&code, 0); /* version patched by sm4_finalize_dxbc */
    sm4_emit(&code, 0); /* length patched by sm4_finalize_dxbc */
    sm4_dcl_global_flags(&code);
    if (!projected) sm4_dcl_cb(&code, 0, 4u, FALSE);
    sm4_dcl_temps(&code, 1u);

    for (UINT slot = 0; slot < 11u; ++slot) {
        if (slotMask & (1u << slot)) {
            sm4_dcl_input_vs(&code, slot, 0xFu);
            names[nSig] = kCanonNames[slot];
            idxs[nSig] = kCanonIdx[slot];
            regs[nSig] = kCanonRegs[slot];
            ++nSig;
        }
    }
    sm4_dcl_output_siv(&code, TR9_LINK_POS, 0xFu, D3D10_SB_NAME_POSITION);
    for (UINT slot = 1; slot < 11u; ++slot) {
        sm4_dcl_output(&code, slot, 0xFu);
    }

    /* r0 = float4(v0.xyz, 1.0f); o0 = r0 * WVP (cb0 stores transposed WVP) */
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x7u);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 0u, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
    }
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x8u);
        sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(&code, p);
    }
    if (projected) {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 0xFu);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
    } else {
    for (UINT comp = 0; comp < 4u; ++comp) {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP4, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 1u << comp);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_op_cb(&code, 0u, comp, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
    }
    }
    for (UINT slot = 1; slot < 11u; ++slot) {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, slot, 0xFu);
        if (slotMask & (1u << slot)) {
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, slot, SM4_SWIZ_XYZW);
        } else if (slot == 1u) {
            sm4_op_imm4f(&code, 1.0f, 1.0f, 1.0f, 1.0f);
        } else {
            sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 0.0f);
        }
        sm4_end_ins(&code, p);
    }
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_RET, 0);
        sm4_end_ins(&code, p);
    }

    vsDxbc = sm4_finalize_dxbc(&code, FALSE, &cbVs);
    sm4_free(&code);
    sigDxbc = tritonBuildInputSigDxbc(names, idxs, regs, nSig, &cbSig);
    VagRestoreFp(fp);

    if (!vsDxbc || !cbVs || !sigDxbc || !cbSig) {
        if (vsDxbc) vag_triton_free(vsDxbc);
        if (sigDxbc) vag_triton_free(sigDxbc);
        return FALSE;
    }
    *outVsDxbc = vsDxbc;
    *outVsBytes = (ULONG)cbVs;
    *outIlSigDxbc = sigDxbc;
    *outIlSigBytes = (ULONG)cbSig;
    return TRUE;
}

extern "C" BOOL VagTr_BuildFfWvpVs(USHORT slotMask,
                                   PVOID *outVsDxbc, ULONG *outVsBytes,
                                   PVOID *outIlSigDxbc, ULONG *outIlSigBytes)
{
    return VagBuildFfCanonicalVs(slotMask, FALSE, outVsDxbc, outVsBytes, outIlSigDxbc, outIlSigBytes);
}

extern "C" BOOL VagTr_BuildFfTlTssVs(PVOID *outVsDxbc, ULONG *outVsBytes,
                                    PVOID *outIlSigDxbc, ULONG *outIlSigBytes)
{
    return VagBuildFfCanonicalVs(0xBu, TRUE, outVsDxbc, outVsBytes, outIlSigDxbc, outIlSigBytes);
}

extern "C" BOOL VagTr_BuildFfCompactVs(USHORT slotMask,
                                       PVOID *outVsDxbc, ULONG *outVsBytes,
                                       PVOID *outIlSigDxbc, ULONG *outIlSigBytes)
{
    static const char *kNames[3] = { "POSITION", "TEXCOORD", "COLOR" };
    static const UINT kIdxs[3] = { 0, 0, 0 };
    static const UINT kRegs[3] = { 0, 1, 2 };
    SM4Buf code;
    SIZE_T cbVs = 0, cbSig = 0;
    void *vsDxbc = NULL;
    void *sigDxbc = NULL;
    const char *names[3];
    UINT idxs[3];
    UINT regs[3];
    UINT nSig = 0;
    UCHAR *fp = NULL;

    if (!outVsDxbc || !outVsBytes || !outIlSigDxbc || !outIlSigBytes) return FALSE;
    *outVsDxbc = NULL;
    *outVsBytes = 0;
    *outIlSigDxbc = NULL;
    *outIlSigBytes = 0;
    slotMask = (USHORT)((slotMask | 1u) & 0x07u);

    if (!VagSaveFp(&fp, NULL)) return FALSE;

    sm4_init(&code, 512);
    sm4_emit(&code, 0);
    sm4_emit(&code, 0);
    sm4_dcl_global_flags(&code);
    sm4_dcl_cb(&code, 0, 4u, FALSE);
    sm4_dcl_temps(&code, 1u);

    for (UINT slot = 0; slot < 3u; ++slot) {
        if (slotMask & (1u << slot)) {
            UINT mask = (slot == 0u) ? 0x7u : ((slot == 1u) ? 0x3u : 0xFu);
            sm4_dcl_input_vs(&code, slot, mask);
            names[nSig] = kNames[slot];
            idxs[nSig] = kIdxs[slot];
            regs[nSig] = kRegs[slot];
            ++nSig;
        }
    }
    sm4_dcl_output_siv(&code, 0u, 0xFu, D3D10_SB_NAME_POSITION);
    sm4_dcl_output(&code, 1u, 0x3u); /* TEXCOORD0 */
    sm4_dcl_output(&code, 2u, 0xFu); /* COLOR0 */

    /* r0 = float4(v0.xyz, 1.0f); o0 = r0 * WVP (cb0 stores transposed WVP) */
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x7u);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 0u, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
    }
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x8u);
        sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(&code, p);
    }
    for (UINT comp = 0; comp < 4u; ++comp) {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP4, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 0u, 1u << comp);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_op_cb(&code, 0u, comp, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
    }
    /* o1.xy = v1.xy (or 0,0) */
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 1u, 0x3u);
        if (slotMask & 2u) {
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 1u, SM4_SWIZ_XYZW);
        } else {
            sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 0.0f);
        }
        sm4_end_ins(&code, p);
    }
    /* o2.xyzw = v2.xyzw (or 1,1,1,1) */
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 2u, 0xFu);
        if (slotMask & 4u) {
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 2u, SM4_SWIZ_XYZW);
        } else {
            sm4_op_imm4f(&code, 1.0f, 1.0f, 1.0f, 1.0f);
        }
        sm4_end_ins(&code, p);
    }
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_RET, 0);
        sm4_end_ins(&code, p);
    }

    vsDxbc = sm4_finalize_dxbc(&code, FALSE, &cbVs);
    sm4_free(&code);
    sigDxbc = tritonBuildInputSigDxbc(names, idxs, regs, nSig, &cbSig);
    VagRestoreFp(fp);

    if (!vsDxbc || !cbVs || !sigDxbc || !cbSig) {
        if (vsDxbc) vag_triton_free(vsDxbc);
        if (sigDxbc) vag_triton_free(sigDxbc);
        return FALSE;
    }
    *outVsDxbc = vsDxbc;
    *outVsBytes = (ULONG)cbVs;
    *outIlSigDxbc = sigDxbc;
    *outIlSigBytes = (ULONG)cbSig;
    return TRUE;
}

static void ReadElemFloat4(const UCHAR *p, BYTE type, float out[4])
{
    out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
    switch (type) {
    case 0: /* D3DDECLTYPE_FLOAT1 */
        out[0] = *(const float *)p;
        break;
    case 1: /* D3DDECLTYPE_FLOAT2 */
        out[0] = ((const float *)p)[0];
        out[1] = ((const float *)p)[1];
        break;
    case 2: /* D3DDECLTYPE_FLOAT3 */
        out[0] = ((const float *)p)[0];
        out[1] = ((const float *)p)[1];
        out[2] = ((const float *)p)[2];
        break;
    case 3: /* D3DDECLTYPE_FLOAT4 */
        out[0] = ((const float *)p)[0];
        out[1] = ((const float *)p)[1];
        out[2] = ((const float *)p)[2];
        out[3] = ((const float *)p)[3];
        break;
    case 4: { /* D3DDECLTYPE_D3DCOLOR (BGRA byte order) */
        ULONG c = *(const ULONG *)p;
        out[0] = (float)((c >> 16) & 0xFFUL) / 255.0f;
        out[1] = (float)((c >>  8) & 0xFFUL) / 255.0f;
        out[2] = (float)( c        & 0xFFUL) / 255.0f;
        out[3] = (float)((c >> 24) & 0xFFUL) / 255.0f;
        break;
    }
    case 5: /* D3DDECLTYPE_UBYTE4 */
        out[0] = (float)p[0];
        out[1] = (float)p[1];
        out[2] = (float)p[2];
        out[3] = (float)p[3];
        break;
    case 8: /* D3DDECLTYPE_UBYTE4N */
        out[0] = (float)p[0] / 255.0f;
        out[1] = (float)p[1] / 255.0f;
        out[2] = (float)p[2] / 255.0f;
        out[3] = (float)p[3] / 255.0f;
        break;
    default:
        break;
    }
}

static const DWORD kIdentity[16] = {
    0x3f800000,0,0,0, 0,0x3f800000,0,0, 0,0,0x3f800000,0, 0,0,0,0x3f800000
};

/* Only call under VagSaveFp. Temporaries allow in-place multiplication. */
static void Multiply(const float *a, const float *b, float *out, UINT rows)
{
    float tmp[16];
    for (UINT i = 0; i < rows; ++i)
        for (UINT j = 0; j < 4; ++j)
            tmp[4*i+j] = a[4*i]*b[j] + a[4*i+1]*b[4+j] +
                         a[4*i+2]*b[8+j] + a[4*i+3]*b[12+j];
    vag_kmemcpy(out, tmp, rows * 16);
}

extern "C" BOOL VagTr_SetTransform(VAG_TR_TRANSFORMS *state, ULONG slot,
                                   const DWORD *matrix, BOOL multiply)
{
    if (slot >= 3) return FALSE;
    if (multiply) {
        UCHAR *fp;
        if (!matrix) return TRUE;
        if (!VagSaveFp(&fp, NULL)) return FALSE;
        float *cur = (float *)state->matrix[slot];
        Multiply((const float *)matrix, cur, cur, 4);
        VagRestoreFp(fp);
    } else {
        vag_kmemcpy(state->matrix[slot], matrix ? matrix : kIdentity, 64);
    }
    state->dirty = TRUE;
    state->rasterValid = FALSE;
    state->identity = TRUE;
    for (UINT i = 0; i < 3; ++i)
        for (UINT j = 0; j < 16; ++j)
            if (state->matrix[i][j] != kIdentity[j]) state->identity = FALSE;
    return TRUE;
}

static void TransformPosition(VAG_TR_TRANSFORMS *state, const float *v, float *out)
{
    float *m = (float *)state->combined;
    if (state->dirty) {
        Multiply((float *)state->matrix[0], (float *)state->matrix[1], m, 4);
        Multiply(m, (float *)state->matrix[2], m, 4);
        state->dirty = FALSE;
    }
    Multiply(v, m, out, 1);
}

extern "C" BOOL VagTr_FillWvpCb0(VAG_TR_TRANSFORMS *state, DWORD outTransposed[16], ULONG vpW, ULONG vpH)
{
    UCHAR *fp = NULL;
    if (!state || !outTransposed || !vpW || !vpH) return FALSE;
    if (state->rasterValid && state->rasterVpW == vpW && state->rasterVpH == vpH) {
        vag_kmemcpy(outTransposed, state->rasterWvp, 64);
        return TRUE;
    }
    if (!VagSaveFp(&fp, NULL)) return FALSE;
    if (state->dirty) {
        float *m = (float *)state->combined;
        Multiply((float *)state->matrix[0], (float *)state->matrix[1], m, 4);
        Multiply(m, (float *)state->matrix[2], m, 4);
        state->dirty = FALSE;
    }
    /* D3D8/9 rasterizes at integer pixel centers, D3D11 at half
     * integers. Apply clip.xy += clip.w * (+1/vpW, -1/vpH) by
     * adjusting only the uploaded matrix columns, not the stored WVP.
     * This also makes the cached CB depend on viewport size. */
    const float *m = (const float *)state->combined;
    float *o = (float *)outTransposed;
    for (UINT row = 0; row < 4u; ++row) {
        const float w = m[row * 4u + 3u];
        o[row] = m[row * 4u] + w / (float)vpW;
        o[4u + row] = m[row * 4u + 1u] - w / (float)vpH;
        o[8u + row] = m[row * 4u + 2u];
        o[12u + row] = w;
    }
    VagRestoreFp(fp);
    vag_kmemcpy(state->rasterWvp, outTransposed, 64);
    state->rasterVpW = vpW;
    state->rasterVpH = vpH;
    state->rasterValid = TRUE;
    return TRUE;
}

static void Transpose4(const float *m, float *o)
{
    for (UINT r = 0; r < 4; ++r)
        for (UINT c = 0; c < 4; ++c)
            o[r * 4 + c] = m[c * 4 + r];
}

static float VagSqrtApprox(float x)
{
    if (x <= 0.0f) return 0.0f;
    UINT i = sm4_f2u(x);
    i = 0x5f3759dfU - (i >> 1);
    float inv = *(const float *)&i;
    inv = inv * (1.5f - 0.5f * x * inv * inv);
    inv = inv * (1.5f - 0.5f * x * inv * inv);
    return x * inv;
}

extern "C" BOOL VagTr_FillFfLitCb1(VAG_TR_TRANSFORMS *state,
                                   const VAG_TR_MATERIAL *mat,
                                   const VAG_TR_LIGHT *lights, ULONG maxLights,
                                   DWORD ambientArgb,
                                   DWORD outCb1[18 * 4])
{
    UCHAR *fp = NULL;
    float wv[16];
    float *o = (float *)outCb1;
    if (!state || !outCb1) return FALSE;
    if (!VagSaveFp(&fp, NULL)) return FALSE;
    vag_kmemset(outCb1, 0, 18 * 4 * sizeof(DWORD));
    Transpose4((const float *)state->matrix[0], &o[0]);
    Multiply((const float *)state->matrix[0], (const float *)state->matrix[1], wv, 4);
    Transpose4(wv, &o[16]);

    float ambR = (float)((ambientArgb >> 16) & 0xFFUL) / 255.0f;
    float ambG = (float)((ambientArgb >>  8) & 0xFFUL) / 255.0f;
    float ambB = (float)( ambientArgb        & 0xFFUL) / 255.0f;

    float mDiff[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    float mAmb[4]  = { 1.0f, 1.0f, 1.0f, 1.0f };
    float mEmi[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
    if (mat) {
        const float *md = (const float *)mat->diffuse;
        const float *ma = (const float *)mat->ambient;
        const float *me = (const float *)mat->emissive;
        for (UINT k = 0; k < 4; ++k) { mDiff[k] = md[k]; mAmb[k] = ma[k]; mEmi[k] = me[k]; }
    }
    float baseR = mEmi[0] + mAmb[0] * ambR;
    float baseG = mEmi[1] + mAmb[1] * ambG;
    float baseB = mEmi[2] + mAmb[2] * ambB;

    ULONG slot = 0;
    if (lights) {
        for (ULONG li = 0; li < maxLights && slot < 4UL; ++li) {
            const VAG_TR_LIGHT *lt = &lights[li];
            if (!lt->valid || !lt->enabled) continue;
            if (lt->type != 1UL && lt->type != 2UL && lt->type != 3UL) continue;
            const float *ld = (const float *)lt->diffuse;
            const float *la = (const float *)lt->ambient;
            baseR += mAmb[0] * la[0];
            baseG += mAmb[1] * la[1];
            baseB += mAmb[2] * la[2];
            float *cCol = &o[36 + slot * 8];
            float *cVec = &o[40 + slot * 8];
            cCol[0] = mDiff[0] * ld[0];
            cCol[1] = mDiff[1] * ld[1];
            cCol[2] = mDiff[2] * ld[2];
            if (lt->type == 3UL) {
                const float *dv = (const float *)lt->direction;
                float lx = -dv[0], ly = -dv[1], lz = -dv[2];
                float len = VagSqrtApprox(lx * lx + ly * ly + lz * lz);
                if (len > 1e-6f) { lx /= len; ly /= len; lz /= len; }
                cCol[3] = 1.0f;
                cVec[0] = lx; cVec[1] = ly; cVec[2] = lz; cVec[3] = 1.0f;
            } else {
                const float *pv = (const float *)lt->position;
                cCol[3] = 2.0f;
                cVec[0] = pv[0]; cVec[1] = pv[1]; cVec[2] = pv[2]; cVec[3] = 2.0f;
            }
            ++slot;
        }
    }
    o[32] = baseR; o[33] = baseG; o[34] = baseB; o[35] = mDiff[3];
    o[68] = mDiff[0]; o[69] = mDiff[1]; o[70] = mDiff[2]; o[71] = mDiff[3];
    VagRestoreFp(fp);
    return TRUE;
}

extern "C" BOOL VagTr_FillFfTexXfCb2(const DWORD texXforms[3][16], const BOOL valid[3],
                                     DWORD outCb2[12 * 4])
{
    UCHAR *fp = NULL;
    float *o = (float *)outCb2;
    if (!outCb2) return FALSE;
    if (!VagSaveFp(&fp, NULL)) return FALSE;
    for (UINT s = 0; s < 3; ++s) {
        const float *m = (texXforms && valid && valid[s])
            ? (const float *)texXforms[s]
            : (const float *)kIdentity;
        Transpose4(m, &o[s * 16]);
    }
    VagRestoreFp(fp);
    return TRUE;
}

static void EmitNormalize3(SM4Buf *code, UINT dstTemp, UINT srcTemp, UINT tmpScalar)
{
    UINT p = sm4_begin_ins(code, D3D10_SB_OPCODE_DP3, 0);
    sm4_op_dst(code, D3D10_SB_OPERAND_TYPE_TEMP, tmpScalar, 0x1u);
    sm4_op_src(code, D3D10_SB_OPERAND_TYPE_TEMP, srcTemp, SM4_SWIZ_XYZW);
    sm4_op_src(code, D3D10_SB_OPERAND_TYPE_TEMP, srcTemp, SM4_SWIZ_XYZW);
    sm4_end_ins(code, p);
    p = sm4_begin_ins(code, D3D10_SB_OPCODE_MAX, 0);
    sm4_op_dst(code, D3D10_SB_OPERAND_TYPE_TEMP, tmpScalar, 0x1u);
    sm4_op_src(code, D3D10_SB_OPERAND_TYPE_TEMP, tmpScalar, SM4_SWIZ_XXXX);
    sm4_op_imm4f(code, 1e-12f, 1e-12f, 1e-12f, 1e-12f);
    sm4_end_ins(code, p);
    p = sm4_begin_ins(code, D3D10_SB_OPCODE_RSQ, 0);
    sm4_op_dst(code, D3D10_SB_OPERAND_TYPE_TEMP, tmpScalar, 0x1u);
    sm4_op_src(code, D3D10_SB_OPERAND_TYPE_TEMP, tmpScalar, SM4_SWIZ_XXXX);
    sm4_end_ins(code, p);
    p = sm4_begin_ins(code, D3D10_SB_OPCODE_MUL, 0);
    sm4_op_dst(code, D3D10_SB_OPERAND_TYPE_TEMP, dstTemp, 0x7u);
    sm4_op_src(code, D3D10_SB_OPERAND_TYPE_TEMP, srcTemp, SM4_SWIZ_XYZW);
    sm4_op_src(code, D3D10_SB_OPERAND_TYPE_TEMP, tmpScalar, SM4_SWIZ_XXXX);
    sm4_end_ins(code, p);
}

static const char *kLitNames[7] = {
    "POSITION", "COLOR", "COLOR", "TEXCOORD", "TEXCOORD", "TEXCOORD", "NORMAL"
};
static const UINT kLitIdx[7] = { 0, 0, 1, 0, 1, 2, 0 };
static const UINT kLitRegs[7] = { 0, 1, 2, 3, 4, 5, 6 };

extern "C" BOOL VagTr_BuildFfTssLitVs(USHORT slotMask,
                                      ULONG tci0, ULONG tci1, ULONG tci2,
                                      ULONG ttf0, ULONG ttf1, ULONG ttf2,
                                      BOOL useLighting,
                                      PVOID *outVsDxbc, ULONG *outVsBytes,
                                      PVOID *outIlSigDxbc, ULONG *outIlSigBytes)
{
    SM4Buf code;
    SIZE_T cbVs = 0, cbSig = 0;
    void *vsDxbc = NULL, *sigDxbc = NULL;
    const char *names[7];
    UINT idxs[7], regs[7], nSig = 0;
    UCHAR *fp = NULL;
    ULONG tcis[3] = { tci0, tci1, tci2 };
    ULONG ttfs[3] = { ttf0, ttf1, ttf2 };
    BOOL hasNorm = (slotMask & (1u << 6)) != 0;
    BOOL needCamP = FALSE, needCamN = FALSE, needCamR = FALSE;
    BOOL needTexXf = (ttf0 != 0 || ttf1 != 0 || ttf2 != 0);
    for (UINT s = 0; s < 3; ++s) {
        ULONG gen = (tcis[s] >> 16) & 0x3UL;
        if (gen == 1UL) needCamN = TRUE;
        else if (gen == 2UL) needCamP = TRUE;
        else if (gen == 3UL) { needCamP = TRUE; needCamN = TRUE; needCamR = TRUE; }
    }
    if (!outVsDxbc || !outVsBytes || !outIlSigDxbc || !outIlSigBytes) return FALSE;
    *outVsDxbc = NULL; *outVsBytes = 0; *outIlSigDxbc = NULL; *outIlSigBytes = 0;
    slotMask = (USHORT)((slotMask | 1u) & 0x7Fu);

    if (!VagSaveFp(&fp, NULL)) return FALSE;
    sm4_init(&code, 2048);
    sm4_emit(&code, 0);
    sm4_emit(&code, 0);
    sm4_dcl_global_flags(&code);
    sm4_dcl_cb(&code, 0, 4u, FALSE);
    sm4_dcl_cb(&code, 1, 18u, FALSE);
    if (needTexXf) sm4_dcl_cb(&code, 2, 12u, FALSE);
    sm4_dcl_temps(&code, 7u);

    for (UINT slot = 0; slot < 7u; ++slot) {
        if (slotMask & (1u << slot)) {
            sm4_dcl_input_vs(&code, slot, 0xFu);
            names[nSig] = kLitNames[slot];
            idxs[nSig] = kLitIdx[slot];
            regs[nSig] = kLitRegs[slot];
            ++nSig;
        }
    }
    sm4_dcl_output_siv(&code, TR9_LINK_POS, 0xFu, D3D10_SB_NAME_POSITION);
    for (UINT slot = 1; slot < 6u; ++slot) sm4_dcl_output(&code, slot, 0xFu);

    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x7u);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 0u, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
        p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x8u);
        sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(&code, p);
    }
    for (UINT c = 0; c < 4u; ++c) {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP4, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 1u << c);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_op_cb(&code, 0u, c, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
    }
    if (useLighting && hasNorm) {
        for (UINT c = 0; c < 3u; ++c) {
            UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP4, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 1u, 1u << c);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
            sm4_op_cb(&code, 1u, c, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        }
        for (UINT c = 0; c < 3u; ++c) {
            UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP3, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 2u, 1u << c);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 6u, SM4_SWIZ_XYZW);
            sm4_op_cb(&code, 1u, c, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        }
        EmitNormalize3(&code, 2u, 2u, 6u);
        {
            UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0xFu);
            sm4_op_cb(&code, 1u, 8u, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        }
        for (UINT li = 0; li < 4u; ++li) {
            UINT colIdx = 9u + li * 2u;
            UINT vecIdx = 10u + li * 2u;
            UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_ADD, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 3u, 0x7u);
            sm4_op_cb(&code, 1u, vecIdx, SM4_SWIZ_XYZW);
            sm4_op_src_mod(&code, D3D10_SB_OPERAND_TYPE_TEMP, 1u, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
            sm4_end_ins(&code, p);
            EmitNormalize3(&code, 3u, 3u, 6u);
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_EQ, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 0x2u);
            sm4_op_cb_select1(&code, 1u, colIdx, 3u);
            sm4_op_imm4f(&code, 1.0f, 1.0f, 1.0f, 1.0f);
            sm4_end_ins(&code, p);
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOVC, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 4u, 0x7u);
            sm4_op_src_select1(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 1u, D3D10_SB_OPERAND_MODIFIER_NONE);
            sm4_op_cb(&code, 1u, vecIdx, SM4_SWIZ_XYZW);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 3u, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP3, D3D10_SB_INSTRUCTION_SATURATE_MASK);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 0x1u);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 2u, SM4_SWIZ_XYZW);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 4u, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_LT, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 0x4u);
            sm4_op_imm4f(&code, 0.5f, 0.5f, 0.5f, 0.5f);
            sm4_op_cb_select1(&code, 1u, colIdx, 3u);
            sm4_end_ins(&code, p);
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_AND, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 0x1u);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, SM4_SWIZ_XXXX);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, SM4_SWIZ_ZZZZ);
            sm4_end_ins(&code, p);
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MAD, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0x7u);
            sm4_op_cb(&code, 1u, colIdx, SM4_SWIZ_XYZW);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, SM4_SWIZ_XXXX);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        }
        {
            UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, D3D10_SB_INSTRUCTION_SATURATE_MASK);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 1u, 0xFu);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        }
    } else {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 1u, 0xFu);
        if (slotMask & 2u) sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 1u, SM4_SWIZ_XYZW);
        else sm4_op_imm4f(&code, 1.0f, 1.0f, 1.0f, 1.0f);
        sm4_end_ins(&code, p);
    }
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 2u, 0xFu);
        if (slotMask & 4u) sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 2u, SM4_SWIZ_XYZW);
        else sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 0.0f);
        sm4_end_ins(&code, p);
    }
    if (needCamP) {
        for (UINT c = 0; c < 3u; ++c) {
            UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP4, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 3u, 1u << c);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
            sm4_op_cb(&code, 1u, 4u + c, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        }
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 3u, 0x8u);
        sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(&code, p);
    }
    if (needCamN && hasNorm) {
        for (UINT c = 0; c < 3u; ++c) {
            UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP3, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 4u, 1u << c);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 6u, SM4_SWIZ_XYZW);
            sm4_op_cb(&code, 1u, 4u + c, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        }
        EmitNormalize3(&code, 4u, 4u, 6u);
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 4u, 0x8u);
        sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(&code, p);
    } else if (needCamN) {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 4u, 0xFu);
        sm4_op_imm4f(&code, 0.0f, 0.0f, 1.0f, 1.0f);
        sm4_end_ins(&code, p);
    }
    if (needCamR) {
        EmitNormalize3(&code, 1u, 3u, 6u);
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP3, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 0x1u);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 4u, SM4_SWIZ_XYZW);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 1u, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
        p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MUL, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 0x1u);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, SM4_SWIZ_XXXX);
        sm4_op_imm4f(&code, -2.0f, -2.0f, -2.0f, -2.0f);
        sm4_end_ins(&code, p);
        p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MAD, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 2u, 0x7u);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 6u, SM4_SWIZ_XXXX);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 4u, SM4_SWIZ_XYZW);
        sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 1u, SM4_SWIZ_XYZW);
        sm4_end_ins(&code, p);
        p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 2u, 0x8u);
        sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(&code, p);
    }
    for (UINT s = 0; s < 3u; ++s) {
        ULONG gen = (tcis[s] >> 16) & 0x3UL;
        ULONG ttf = ttfs[s];
        UINT p;
        if (gen == 1UL) {
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0xFu);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 4u, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        } else if (gen == 2UL) {
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0xFu);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 3u, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        } else if (gen == 3UL) {
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0xFu);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 2u, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        } else if (slotMask & (1u << (3u + s))) {
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0x3u);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_INPUT, 3u + s, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0xCu);
            sm4_op_imm4f(&code, 0.0f, 0.0f, 1.0f, 0.0f);
            sm4_end_ins(&code, p);
        } else {
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0xFu);
            sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 1.0f);
            sm4_end_ins(&code, p);
        }
        if (ttf != 0) {
            for (UINT c = 0; c < 4u; ++c) {
                p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DP4, 0);
                sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_TEMP, 1u, 1u << c);
                sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, SM4_SWIZ_XYZW);
                sm4_op_cb(&code, 2u, s * 4u + c, SM4_SWIZ_XYZW);
                sm4_end_ins(&code, p);
            }
            if ((ttf & 256UL) && ((ttf & 0xFFUL) == 3UL || (ttf & 0xFFUL) == 4UL)) {
                UINT divComp = ((ttf & 0xFFUL) == 3UL) ? 2u : 3u;
                p = sm4_begin_ins(&code, D3D10_SB_OPCODE_DIV, 0);
                sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 3u + s, 0x3u);
                sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 1u, SM4_SWIZ_XYZW);
                sm4_op_src_select1(&code, D3D10_SB_OPERAND_TYPE_TEMP, 1u, divComp, D3D10_SB_OPERAND_MODIFIER_NONE);
                sm4_end_ins(&code, p);
                p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
                sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 3u + s, 0xCu);
                sm4_op_imm4f(&code, 0.0f, 0.0f, 0.0f, 1.0f);
                sm4_end_ins(&code, p);
            } else {
                p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
                sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 3u + s, 0xFu);
                sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 1u, SM4_SWIZ_XYZW);
                sm4_end_ins(&code, p);
            }
        } else {
            p = sm4_begin_ins(&code, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&code, D3D10_SB_OPERAND_TYPE_OUTPUT, 3u + s, 0xFu);
            sm4_op_src(&code, D3D10_SB_OPERAND_TYPE_TEMP, 5u, SM4_SWIZ_XYZW);
            sm4_end_ins(&code, p);
        }
    }
    {
        UINT p = sm4_begin_ins(&code, D3D10_SB_OPCODE_RET, 0);
        sm4_end_ins(&code, p);
    }

    vsDxbc = sm4_finalize_dxbc(&code, FALSE, &cbVs);
    sm4_free(&code);
    sigDxbc = tritonBuildInputSigDxbc(names, idxs, regs, nSig, &cbSig);
    VagRestoreFp(fp);
    if (!vsDxbc || !cbVs || !sigDxbc || !cbSig) {
        if (vsDxbc) vag_triton_free(vsDxbc);
        if (sigDxbc) vag_triton_free(sigDxbc);
        return FALSE;
    }
    *outVsDxbc = vsDxbc;
    *outVsBytes = (ULONG)cbVs;
    *outIlSigDxbc = sigDxbc;
    *outIlSigBytes = (ULONG)cbSig;
    return TRUE;
}

/* The compact fixed-function VS takes NDC xyz and supplies w=1. */
extern "C" BOOL VagTr_ProjectXyz(VAG_TR_TRANSFORMS *state, UCHAR *data, ULONG stride, ULONG count, ULONG vpW, ULONG vpH)
{
    UCHAR *fp;
    if (!vpW || !vpH || !VagSaveFp(&fp, NULL)) return FALSE;
    const float dx = 1.0f / (float)vpW, dy = -1.0f / (float)vpH;
    for (ULONG i = 0; i < count; ++i) {
        float *p = (float *)(data + i * stride);
        if (!state->identity) {
            float v[4] = { p[0], p[1], p[2], 1.0f };
            TransformPosition(state, v, v);
            float inv = v[3] != 0.0f ? 1.0f / v[3] : 1.0f;
            for (UINT j = 0; j < 3; ++j) p[j] = v[j] * inv;
        }
        p[0] += dx;
        p[1] += dy;
    }
    VagRestoreFp(fp);
    return TRUE;
}

extern "C" BOOL VagTr_ConvertSwvpVerts(const UCHAR *srcBase, ULONG srcStride,
                                       ULONG vtxCount,
                                       const VAG_TR_ELEM *elems, ULONG elemCount,
                                       ULONG vpX, ULONG vpY, ULONG vpW, ULONG vpH,
                                       VAG_TR_TRANSFORMS *state,
                                       UCHAR *dstBase)
{
    UCHAR *fp = NULL;
    float invW, invH, vpx, vpy;

    if (!srcBase || !srcStride || !vtxCount || !elems || !elemCount || !dstBase)
        return FALSE;
    for (ULONG i = 0; i < elemCount; ++i) {
        const VAG_TR_ELEM *el = &elems[i];
        if (el->stream != 0 || el->usage == 0xFF) continue;
        ULONG bytes = el->type <= 3 ? 4 * (1 + el->type) : 4;
        if (el->offset + bytes > srcStride) return FALSE;
    }
    if (!vpW) vpW = 1;
    if (!vpH) vpH = 1;

    if (!VagSaveFp(&fp, NULL)) return FALSE;

    invW = 2.0f / (float)vpW;
    invH = 2.0f / (float)vpH;
    vpx = (float)vpX;
    vpy = (float)vpY;

    for (ULONG v = 0; v < vtxCount; ++v) {
        const UCHAR *sp = srcBase + v * srcStride;
        float *dp = (float *)(dstBase + v * VAG_CANON_VTX_BYTES);
        vag_kmemset(dp, 0, VAG_CANON_VTX_BYTES);
        /* Safe defaults: pos=(0,0,0,1), color0=(1,1,1,1) */
        dp[3] = 1.0f;
        dp[4] = 1.0f; dp[5] = 1.0f; dp[6] = 1.0f; dp[7] = 1.0f;

        for (ULONG e = 0; e < elemCount; ++e) {
            const VAG_TR_ELEM *el = &elems[e];
            if (el->stream != 0 || el->usage == 0xFF) continue;
            float val[4];
            ReadElemFloat4(sp + el->offset, el->type, val);

            if (el->usage == D3DDECLUSAGE_POSITIONT) {
                /* Screen-space (x, y, z, rhw) -> NDC clip space */
                float rhw = val[3];
                float w = (rhw != 0.0f) ? (1.0f / rhw) : 1.0f;
                float nx = (val[0] - vpx + 0.5f) * invW - 1.0f;
                float ny = 1.0f - (val[1] - vpy + 0.5f) * invH;
                dp[0] = nx * w;
                dp[1] = ny * w;
                dp[2] = val[2] * w;
                dp[3] = w;
            } else if (el->usage == D3DDECLUSAGE_POSITION && el->usageIndex == 0) {
                TransformPosition(state, val, dp);
                /* This CPU fallback uses a canonical pass-through VS (no
                 * programmable half-pixel epilogue). Correct clip xy here
                 * rather than moving the viewport or changing device state. */
                dp[0] += dp[3] * (invW * 0.5f);
                dp[1] -= dp[3] * (invH * 0.5f);
            } else if (el->usage == D3DDECLUSAGE_COLOR && el->usageIndex < 2) {
                ULONG slot = 1u + el->usageIndex;
                dp[slot * 4 + 0] = val[0];
                dp[slot * 4 + 1] = val[1];
                dp[slot * 4 + 2] = val[2];
                dp[slot * 4 + 3] = val[3];
            } else if (el->usage == D3DDECLUSAGE_TEXCOORD && el->usageIndex < 8) {
                ULONG slot = 3u + el->usageIndex;
                dp[slot * 4 + 0] = val[0];
                dp[slot * 4 + 1] = val[1];
                dp[slot * 4 + 2] = val[2];
                dp[slot * 4 + 3] = val[3];
            }
        }
    }

    VagRestoreFp(fp);
    return TRUE;
}

extern "C" BOOL VagTr_FillStretchVerts(ULONG srcL, ULONG srcT, ULONG srcR, ULONG srcB,
                                       ULONG srcW, ULONG srcH,
                                       DWORD outVerts[6 * 9])
{
    UCHAR *fp = NULL;
    if (!outVerts || !srcW || !srcH) return FALSE;
    if (!VagSaveFp(&fp, NULL)) return FALSE;
    float invW = 1.0f / (float)srcW;
    float invH = 1.0f / (float)srcH;
    float u0 = (float)srcL * invW;
    float v0 = (float)srcT * invH;
    float u1 = (float)srcR * invW;
    float v1 = (float)srcB * invH;
    const float verts[6 * 9] = {
        -1.0f,  1.0f, 0.0f,  u0, v0,  1.0f, 1.0f, 1.0f, 1.0f,
         1.0f,  1.0f, 0.0f,  u1, v0,  1.0f, 1.0f, 1.0f, 1.0f,
        -1.0f, -1.0f, 0.0f,  u0, v1,  1.0f, 1.0f, 1.0f, 1.0f,
         1.0f,  1.0f, 0.0f,  u1, v0,  1.0f, 1.0f, 1.0f, 1.0f,
         1.0f, -1.0f, 0.0f,  u1, v1,  1.0f, 1.0f, 1.0f, 1.0f,
        -1.0f, -1.0f, 0.0f,  u0, v1,  1.0f, 1.0f, 1.0f, 1.0f
    };
    memcpy(outVerts, verts, sizeof(verts));
    VagRestoreFp(fp);
    return TRUE;
}
