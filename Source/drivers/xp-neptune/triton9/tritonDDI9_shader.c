/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Direct D3D9 SM1.x / 2.0 / 2.x / 3.0 -> SM4.0 (SHDR) DXBC bytecode translator.
 */

#include "tritonDDI9.h"
#include "tritonDDI9_sm4.h"

#ifndef D3DSHADER_INSTRUCTION_PREDICATED
#define D3DSHADER_INSTRUCTION_PREDICATED 0x10000000u
#endif

#define TR9_MAX_DEFS 64

typedef struct TR9_DEF_F {
    UINT  reg;
    FLOAT val[4];
} TR9_DEF_F;

typedef struct TR9_DEF_I {
    UINT reg;
    INT  val[4];
} TR9_DEF_I;

typedef struct TR9_DEF_B {
    UINT reg;
    BOOL val;
} TR9_DEF_B;

typedef struct TR9_DCL_IO {
    BOOL  isOut;
    UINT  reg;
    UINT  mask;
    UINT  usage;
    UINT  usageIdx;
    UINT  linkSlot;
} TR9_DCL_IO;

typedef struct TR9_D9_SRC {
    UINT  regType;
    UINT  reg;
    UINT  swiz[4];
    UINT  mod;
    BOOL  hasRel;
    UINT  relRegType;
    UINT  relReg;
    UINT  relComp;
} TR9_D9_SRC;

typedef struct TR9_D9_DST {
    UINT  regType;
    UINT  reg;
    UINT  mask;
    UINT  mod;
    INT   shift;
    BOOL  hasRel;
    UINT  relRegType;
    UINT  relReg;
    UINT  relComp;
} TR9_D9_DST;

typedef struct TR9_SH_CTX {
    const TRITON_SHADER9 *sh;
    const TR9_VS_KEY     *vsKey;
    const TR9_PS_KEY     *psKey;
    BOOL                  isPS;
    SM4Buf                code;

    /* Parsed declarations & inline defs */
    TR9_DEF_F             defsF[TR9_MAX_DEFS];
    UINT                  nDefsF;
    TR9_DEF_I             defsI[TR9_MAX_DEFS];
    UINT                  nDefsI;
    TR9_DEF_B             defsB[TR9_MAX_DEFS];
    UINT                  nDefsB;

    TR9_DCL_IO            dclIn[32];
    UINT                  nDclIn;
    TR9_DCL_IO            dclOut[32];
    UINT                  nDclOut;

    UINT                  maxTempUsed;
    UINT                  maxConstFUsed;
    BOOL                  usesConstCB;
#ifdef VAG_KERNEL_TRITON
    BOOL                  usesBumpTss;
#endif
    BOOL                  usesConstRel;
    BOOL                  usesIntBoolCB;
    BOOL                  usesVPos;
    BOOL                  usesVFace;
    BOOL                  usesDepthOut;
    UINT                  samplerMask;
    UINT                  texTypes[16]; /* 0=2d,1=cube,2=3d */

    /* Temp register allocation:
     * 0..31: D3D9 r0..r31
     * 32..47: VS unpacked inputs / PS 1.x t0..t7
     * 48..51: color outputs oC0..oC3 (PS) or scratch
     * 52: rPos (VS o0)
     * 53: rA0 (VS address reg)
     * 54: rAL (loop counter)
     * 55: rP0 (predicate)
     * 56..63: compiler scratch temps (rS0..rS7) */
    UINT                  nextScratch;
    UINT                  rPos;
    UINT                  rA0;
    UINT                  rAL;
    UINT                  rP0;
    UINT                  rColorOut[4];
    UINT                  rTex1x[8];
    UINT                  rTexM3x3;
    UINT                  texmRow;
    UINT                  texmRowReg[2];
    UINT                  rInputUnpack[16];
    UINT                  inputUnpackMask;
    UINT                  rFogOut;
    BOOL                  wroteFogOut;
    UINT                  rAttrOut[2];
    BOOL                  wroteAttrOut[2];
    UINT                  colorOutMask;
    UINT                  outWrittenMask;
    UINT                  inRegToLink[32];
    UINT                  outRegToLink[32];
    UINT                  inUsedMask[32];
    UINT                  outUsedMask[32];
    BOOL                  inNeedLink[32];
    BOOL                  outNeedLink[32];
} TR9_SH_CTX;

#define TR9_SCRATCH_BASE 56u

static UINT d9_swiz_to_sm4(const UINT s[4])
{
    return SM4_SWIZ(s[0], s[1], s[2], s[3]);
}

static UINT d9_reg_type(UINT tok)
{
    return ((tok & D3DSP_REGTYPE_MASK) >> D3DSP_REGTYPE_SHIFT) |
           ((tok & D3DSP_REGTYPE_MASK2) >> D3DSP_REGTYPE_SHIFT2);
}

static UINT d9_reg_num(UINT tok)
{
    UINT num = tok & D3DSP_REGNUM_MASK;
    UINT rt = d9_reg_type(tok);
    if (rt == D3DSPR_CONST2) num += 2048u;
    else if (rt == D3DSPR_CONST3) num += 4096u;
    else if (rt == D3DSPR_CONST4) num += 6144u;
    return num;
}

static UINT d9_norm_reg_type(UINT rt)
{
    if (rt == D3DSPR_CONST2 || rt == D3DSPR_CONST3 || rt == D3DSPR_CONST4)
        return D3DSPR_CONST;
    return rt;
}

static BOOL d9_decode_dst(const UINT *tokens, UINT *idx, UINT end, UINT verMajor, TR9_D9_DST *d)
{
    if (*idx >= end) return FALSE;
    UINT tok = tokens[(*idx)++];
    memset(d, 0, sizeof(*d));
    d->regType = d9_norm_reg_type(d9_reg_type(tok));
    d->reg     = d9_reg_num(tok);
    d->mask    = (tok >> 16) & 0xFu;
    if (d->mask == 0) d->mask = 0xFu;
    d->mod     = (tok & D3DSP_DSTMOD_MASK);
    UINT sh    = (tok >> D3DSP_DSTSHIFT_SHIFT) & 0xFu;
    d->shift   = (sh >= 8) ? (INT)(sh - 16) : (INT)sh;
    d->hasRel  = ((tok & D3DSHADER_ADDRESSMODE_MASK) == D3DSHADER_ADDRMODE_RELATIVE);
    if (d->hasRel && verMajor >= 2) {
        if (*idx >= end) return FALSE;
        UINT rtok = tokens[(*idx)++];
        d->relRegType = d9_norm_reg_type(d9_reg_type(rtok));
        d->relReg     = d9_reg_num(rtok);
        d->relComp    = (rtok >> 16) & 0x3u;
    } else if (d->hasRel) {
        d->relRegType = D3DSPR_ADDR;
        d->relReg     = 0;
        d->relComp    = 0;
    }
    return TRUE;
}

static BOOL d9_decode_src(const UINT *tokens, UINT *idx, UINT end, UINT verMajor, TR9_D9_SRC *s)
{
    if (*idx >= end) return FALSE;
    UINT tok = tokens[(*idx)++];
    memset(s, 0, sizeof(*s));
    s->regType = d9_norm_reg_type(d9_reg_type(tok));
    s->reg     = d9_reg_num(tok);
    UINT sw    = (tok >> D3DSP_SWIZZLE_SHIFT) & 0xFFu;
    s->swiz[0] = sw & 3u;
    s->swiz[1] = (sw >> 2) & 3u;
    s->swiz[2] = (sw >> 4) & 3u;
    s->swiz[3] = (sw >> 6) & 3u;
    s->mod     = tok & D3DSP_SRCMOD_MASK;
    s->hasRel  = ((tok & D3DSHADER_ADDRESSMODE_MASK) == D3DSHADER_ADDRMODE_RELATIVE);
    if (s->hasRel && verMajor >= 2) {
        if (*idx >= end) return FALSE;
        UINT rtok = tokens[(*idx)++];
        s->relRegType = d9_norm_reg_type(d9_reg_type(rtok));
        s->relReg     = d9_reg_num(rtok);
        s->relComp    = (rtok >> 16) & 0x3u;
    } else if (s->hasRel) {
        s->relRegType = D3DSPR_ADDR;
        s->relReg     = 0;
        s->relComp    = 0;
    }
    return TRUE;
}

static BOOL d9_decode_dst_pred(const UINT *tokens, UINT *idx, UINT end, UINT verMajor, UINT opTok,
                               TR9_D9_DST *d, TR9_D9_SRC *pred, BOOL *hasPred)
{
    if (!d9_decode_dst(tokens, idx, end, verMajor, d)) return FALSE;
    if (opTok & D3DSHADER_INSTRUCTION_PREDICATED) {
        if (!d9_decode_src(tokens, idx, end, verMajor, pred)) return FALSE;
        *hasPred = TRUE;
    } else {
        memset(pred, 0, sizeof(*pred));
        *hasPred = FALSE;
    }
    return TRUE;
}

static UINT d9_inst_len(UINT opTok, UINT verMajor, UINT verMinor, UINT opcode)
{
    if (opcode == D3DSIO_COMMENT)
        return 1u + ((opTok & D3DSI_COMMENTSIZE_MASK) >> D3DSI_COMMENTSIZE_SHIFT);
    if (verMajor >= 2)
        return 1u + ((opTok & D3DSI_INSTLENGTH_MASK) >> D3DSI_INSTLENGTH_SHIFT);
    switch (opcode) {
    case D3DSIO_NOP:
    case D3DSIO_PHASE:
    case D3DSIO_END:
    case D3DSIO_RET:
    case D3DSIO_ENDIF:
    case D3DSIO_ELSE:
    case D3DSIO_ENDLOOP:
    case D3DSIO_ENDREP:
        return 1u;
    case D3DSIO_DEF:
        return 6u;
    case D3DSIO_DEFI:
        return 6u;
    case D3DSIO_DEFB:
        return 3u;
    case D3DSIO_DCL:
        return 3u;
    case D3DSIO_TEX:
    case D3DSIO_TEXCOORD:
        return (verMajor == 1 && verMinor >= 4) ? 3u : 2u;
    case D3DSIO_TEXKILL:
    case D3DSIO_TEXDEPTH:
        return 2u;
    case D3DSIO_MOV:
    case D3DSIO_MOVA:
    case D3DSIO_RCP:
    case D3DSIO_RSQ:
    case D3DSIO_EXP:
    case D3DSIO_EXPP:
    case D3DSIO_LOG:
    case D3DSIO_LOGP:
    case D3DSIO_FRC:
    case D3DSIO_ABS:
    case D3DSIO_NRM:
    case D3DSIO_LIT:
    case D3DSIO_TEXBEM:
    case D3DSIO_TEXBEML:
    case D3DSIO_TEXREG2AR:
    case D3DSIO_TEXREG2GB:
    case D3DSIO_TEXREG2RGB:
    case D3DSIO_TEXM3x2PAD:
    case D3DSIO_TEXM3x2TEX:
    case D3DSIO_TEXM3x3PAD:
    case D3DSIO_TEXM3x3TEX:
    case D3DSIO_TEXDP3:
    case D3DSIO_TEXDP3TEX:
    case D3DSIO_TEXM3x2DEPTH:
    case D3DSIO_TEXM3x3:
    case D3DSIO_TEXM3x3VSPEC:
        return 3u;
    case D3DSIO_TEXM3x3SPEC:
        return 4u;
    case D3DSIO_MAD:
    case D3DSIO_LRP:
    case D3DSIO_CMP:
    case D3DSIO_CND:
    case D3DSIO_DP2ADD:
        return 5u;
    case D3DSIO_SINCOS:
        return 5u;
    default:
        return 4u;
    }
}

static BOOL d9_ps1x_dst_reads_texcoord(UINT op)
{
    switch (op) {
    case D3DSIO_TEX:
    case D3DSIO_TEXCOORD:
    case D3DSIO_TEXBEM:
    case D3DSIO_TEXBEML:
    case D3DSIO_TEXM3x2PAD:
    case D3DSIO_TEXM3x2TEX:
    case D3DSIO_TEXM3x3PAD:
    case D3DSIO_TEXM3x3TEX:
    case D3DSIO_TEXM3x3SPEC:
    case D3DSIO_TEXM3x3VSPEC:
    case D3DSIO_TEXDP3:
    case D3DSIO_TEXDP3TEX:
        return TRUE;
    default:
        return FALSE;
    }
}

BOOL tr9_shader_parse(TRITON_SHADER9 *sh, const UINT *pCode, UINT codeBytes)
{
    if (!sh || !pCode) return FALSE;
#ifdef VAG_KERNEL_TRITON
    /* Win32k supplies an explicit byte extent. Do not scan an unbounded
     * pointer in the kernel (the user-mode Direct3D API also takes a
     * sentinel-terminated form, which is kept separate). */
    if (!codeBytes || (codeBytes % sizeof(UINT)) != 0) return FALSE;
#endif
    UINT maxDwords = (codeBytes > 0) ? (codeBytes / (UINT)sizeof(UINT)) : 65536u;
    if (maxDwords > 65536u) maxDwords = 65536u;
    if (maxDwords == 0) return FALSE;

    UINT ver = pCode[0];
    if ((ver >> 16) != 0xFFFFu && (ver >> 16) != 0xFFFEu) return FALSE;
    sh->isPS     = ((ver >> 16) == 0xFFFFu);
    sh->verMajor = (ver >> 8) & 0xFFu;
    sh->verMinor = ver & 0xFFu;

    UINT psRegLink[32];
    for (UINT i = 0; i < 32; ++i) psRegLink[i] = i;
    if (sh->isPS && sh->verMajor < 3) {
        psRegLink[0] = TR9_LINK_COLOR0;
        psRegLink[1] = TR9_LINK_COLOR1;
    }

    UINT idx = 1;
    BOOL hasEnd = FALSE;
    while (idx < maxDwords) {
        UINT opTok = pCode[idx];
        UINT opcode = opTok & D3DSI_OPCODE_MASK;
        if (opcode == D3DSIO_END) {
            idx++;
            hasEnd = TRUE;
            break;
        }
        UINT len = d9_inst_len(opTok, sh->verMajor, sh->verMinor, opcode);
        if (len == 0) len = 1;
        if (len > maxDwords - idx) return FALSE;
        if ((opcode == D3DSIO_DCL && len < 3) ||
            ((opcode == D3DSIO_DEF || opcode == D3DSIO_DEFI) && len < 6) ||
            (opcode == D3DSIO_DEFB && len < 3))
            return FALSE;
        if (opTok & D3DSHADER_INSTRUCTION_PREDICATED)
            sh->usesPred = TRUE;
        if (opcode == D3DSIO_DCL && len >= 3) {
            UINT usageTok = pCode[idx + 1];
            UINT dclTok   = pCode[idx + 2];
            UINT rt       = d9_reg_type(dclTok);
            UINT rn       = d9_reg_num(dclTok);
            if (rt == D3DSPR_SAMPLER && rn < 16) {
                sh->usesTexMask |= (1u << rn);
                UINT tt = (usageTok & D3DSP_TEXTURETYPE_MASK) >> D3DSP_TEXTURETYPE_SHIFT;
                if (tt == 3) sh->texTypes[rn] = 1;      /* CUBE */
                else if (tt == 4) sh->texTypes[rn] = 2; /* VOLUME/3D */
                else sh->texTypes[rn] = 0;              /* 2D */
            }
            if (!sh->isPS && rt == D3DSPR_INPUT && rn < 16) {
                sh->inMask |= (1u << rn);
                sh->inUsage[rn] = (UCHAR)(usageTok & D3DSP_DCL_USAGE_MASK);
                sh->inUsageIdx[rn] = (UCHAR)((usageTok & D3DSP_DCL_USAGEINDEX_MASK) >> D3DSP_DCL_USAGEINDEX_SHIFT);
            }
            if (sh->isPS && rt == D3DSPR_INPUT && rn < 32) {
                UINT usage    = usageTok & D3DSP_DCL_USAGE_MASK;
                UINT usageIdx = (usageTok & D3DSP_DCL_USAGEINDEX_MASK) >> D3DSP_DCL_USAGEINDEX_SHIFT;
                UINT slot = (sh->verMajor >= 3)
                                ? tr9_canonical_linkage_slot(usage, usageIdx)
                                : (rn == 0 ? TR9_LINK_COLOR0 : TR9_LINK_COLOR1);
                psRegLink[rn] = slot;
                if (slot >= 1 && slot < 14)
                    sh->psInLinkMask |= (UINT16)(1u << slot);
            }
            if (sh->isPS && rt == D3DSPR_TEXTURE && rn < 8) {
                sh->psInLinkMask |= (UINT16)(1u << (TR9_LINK_TEX0 + rn));
            }
            if (sh->isPS && rt == D3DSPR_MISCTYPE) {
                if (rn == 0) sh->readsVPos = TRUE;
                if (rn == 1) sh->readsVFace = TRUE;
            }
        } else if (opcode != D3DSIO_COMMENT && opcode != D3DSIO_DEF &&
                   opcode != D3DSIO_DEFI && opcode != D3DSIO_DEFB && opcode != D3DSIO_PHASE) {
            UINT p = idx + 1;
            UINT end = idx + len;
            BOOL first = TRUE;
            BOOL hasDst = (opcode != D3DSIO_NOP && opcode != D3DSIO_IF && opcode != D3DSIO_IFC &&
                           opcode != D3DSIO_ELSE && opcode != D3DSIO_ENDIF && opcode != D3DSIO_LOOP &&
                           opcode != D3DSIO_ENDLOOP && opcode != D3DSIO_REP && opcode != D3DSIO_ENDREP &&
                           opcode != D3DSIO_BREAK && opcode != D3DSIO_BREAKC && opcode != D3DSIO_BREAKP &&
                           opcode != D3DSIO_CALL && opcode != D3DSIO_CALLNZ && opcode != D3DSIO_LABEL &&
                           opcode != D3DSIO_RET && opcode != D3DSIO_TEXKILL && opcode != D3DSIO_PHASE);
            while (p < end) {
                if (first && hasDst) {
                    TR9_D9_DST d;
                    if (!d9_decode_dst(pCode, &p, end, sh->verMajor, &d)) return FALSE;
                    first = FALSE;
                    if ((opTok & D3DSHADER_INSTRUCTION_PREDICATED) && p < end) {
                        TR9_D9_SRC pred;
                        if (!d9_decode_src(pCode, &p, end, sh->verMajor, &pred)) return FALSE;
                    }
                } else {
                    TR9_D9_SRC s;
                    if (!d9_decode_src(pCode, &p, end, sh->verMajor, &s)) return FALSE;
                    first = FALSE;
                    if (s.regType == D3DSPR_CONST && s.hasRel)
                        sh->usesConstRel = TRUE;
                    if (s.regType == D3DSPR_CONSTINT || s.regType == D3DSPR_CONSTBOOL)
                        sh->usesConstIB = TRUE;
                    if (sh->isPS && s.regType == D3DSPR_SAMPLER && s.reg < 16)
                        sh->usesTexMask |= (1u << s.reg);
                    if (sh->isPS && s.regType == D3DSPR_INPUT && s.reg < 32) {
                        UINT slot = psRegLink[s.reg];
                        if (slot >= 1 && slot < 14)
                            sh->psInLinkMask |= (UINT16)(1u << slot);
                    } else if (sh->isPS && s.regType == D3DSPR_TEXTURE && s.reg < 8) {
                        sh->psInLinkMask |= (UINT16)(1u << (TR9_LINK_TEX0 + s.reg));
                    }
                }
            }
        }
        if (sh->isPS && sh->verMajor < 2 &&
            (opcode == D3DSIO_TEX || opcode == D3DSIO_TEXBEM ||
             opcode == D3DSIO_TEXBEML || opcode == D3DSIO_TEXREG2AR ||
             opcode == D3DSIO_TEXREG2GB || opcode == D3DSIO_TEXREG2RGB ||
             opcode == D3DSIO_TEXM3x2TEX || opcode == D3DSIO_TEXM3x3TEX ||
             opcode == D3DSIO_TEXM3x3SPEC || opcode == D3DSIO_TEXM3x3VSPEC ||
             opcode == D3DSIO_TEXDP3TEX) && len >= 2) {
            UINT dTok = pCode[idx + 1];
            UINT rn = d9_reg_num(dTok);
            if (rn < 16) sh->usesTexMask |= (1u << rn);
        }
        if (sh->isPS && sh->verMajor < 2 && sh->verMinor < 4 &&
            d9_ps1x_dst_reads_texcoord(opcode) && len >= 2) {
            UINT dTok = pCode[idx + 1];
            if (d9_reg_type(dTok) == D3DSPR_TEXTURE) {
                UINT rn = d9_reg_num(dTok);
                if (rn < 8) sh->psInLinkMask |= (UINT16)(1u << (TR9_LINK_TEX0 + rn));
            }
        }
        if (sh->isPS && (opcode == D3DSIO_TEXLDL || opcode == D3DSIO_TEXLDD) && len >= 4) {
            UINT sTok = pCode[idx + 3];
            if (d9_reg_type(sTok) == D3DSPR_SAMPLER) {
                UINT rn = d9_reg_num(sTok);
                if (rn < 16) sh->usesTexMask |= (1u << rn);
            }
        }
        idx += len;
    }

    if (!hasEnd) return FALSE;
    UINT copyCount = idx;
    UINT allocCount = copyCount;
    sh->cTokens = allocCount;
    sh->pTokens = (UINT *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)allocCount * sizeof(UINT));
    if (!sh->pTokens) return FALSE;
    memcpy(sh->pTokens, pCode, (SIZE_T)copyCount * sizeof(UINT));
    sh->hash = tr9_fnv1a(sh->pTokens, (SIZE_T)allocCount * sizeof(UINT));
    return TRUE;
}

#ifdef TR9_XP_STANDALONE
UINT64 tr9_fnv1a(const void *data, size_t len)
{
    const BYTE *p = (const BYTE *)data;
    UINT64 h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

void tr9_color_to_float4(UINT argb, FLOAT out[4])
{
    out[0] = (FLOAT)((argb >> 16) & 0xFFu) / 255.0f;
    out[1] = (FLOAT)((argb >>  8) & 0xFFu) / 255.0f;
    out[2] = (FLOAT)( argb        & 0xFFu) / 255.0f;
    out[3] = (FLOAT)((argb >> 24) & 0xFFu) / 255.0f;
}
#endif

void tr9_shader_free(TRITON_SHADER9 *sh)
{
    if (!sh) return;
#ifndef TR9_XP_STANDALONE
    for (UINT i = 0; i < sh->nVsVars; ++i) {
        if (sh->vsVars[i].pVS) ID3D11VertexShader_Release(sh->vsVars[i].pVS);
        if (sh->vsVars[i].pDxbc) HeapFree(GetProcessHeap(), 0, sh->vsVars[i].pDxbc);
    }
    for (UINT i = 0; i < sh->nPsVars; ++i) {
        if (sh->psVars[i].pPS) ID3D11PixelShader_Release(sh->psVars[i].pPS);
    }
#endif
    if (sh->pTokens) HeapFree(GetProcessHeap(), 0, sh->pTokens);
    memset(sh, 0, sizeof(*sh));
}

/* ---------- Translator Helpers ---------- */

static const TR9_DEF_F *find_def_f(const TR9_SH_CTX *c, UINT reg)
{
    for (UINT i = 0; i < c->nDefsF; ++i)
        if (c->defsF[i].reg == reg) return &c->defsF[i];
    return NULL;
}

static const TR9_DEF_I *find_def_i(const TR9_SH_CTX *c, UINT reg)
{
    for (UINT i = 0; i < c->nDefsI; ++i)
        if (c->defsI[i].reg == reg) return &c->defsI[i];
    return NULL;
}

static const TR9_DEF_B *find_def_b(const TR9_SH_CTX *c, UINT reg)
{
    for (UINT i = 0; i < c->nDefsB; ++i)
        if (c->defsB[i].reg == reg) return &c->defsB[i];
    return NULL;
}

static void emit_2op(SM4Buf *b, UINT op, UINT flags,
                     UINT dType, UINT dReg, UINT dMask,
                     UINT sType, UINT sReg, UINT sSwiz)
{
    UINT p = sm4_begin_ins(b, op, flags);
    sm4_op_dst(b, dType, dReg, dMask);
    sm4_op_src(b, sType, sReg, sSwiz);
    sm4_end_ins(b, p);
}

static void emit_3op(SM4Buf *b, UINT op, UINT flags,
                     UINT dType, UINT dReg, UINT dMask,
                     UINT s0Type, UINT s0Reg, UINT s0Swiz,
                     UINT s1Type, UINT s1Reg, UINT s1Swiz)
{
    UINT p = sm4_begin_ins(b, op, flags);
    sm4_op_dst(b, dType, dReg, dMask);
    sm4_op_src(b, s0Type, s0Reg, s0Swiz);
    sm4_op_src(b, s1Type, s1Reg, s1Swiz);
    sm4_end_ins(b, p);
}

static void emit_mov_imm4(SM4Buf *b, UINT rDst, UINT mask, FLOAT x, FLOAT y, FLOAT z, FLOAT w)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
    sm4_op_imm4f(b, x, y, z, w);
    sm4_end_ins(b, p);
}

/* Emit source operand with D3D9 source modifier handling; may emit scratch instructions */
static void emit_src_with_mod(TR9_SH_CTX *c, const TR9_D9_SRC *s,
                              UINT *outType, UINT *outReg, UINT *outSwiz, UINT *outMod)
{
    SM4Buf *b = &c->code;
    UINT swiz = d9_swiz_to_sm4(s->swiz);
    UINT sm4Mod = D3D10_SB_OPERAND_MODIFIER_NONE;
    BOOL needExtra = FALSE;

    switch (s->mod) {
    case D3DSPSM_NONE:    sm4Mod = D3D10_SB_OPERAND_MODIFIER_NONE; break;
    case D3DSPSM_NEG:     sm4Mod = D3D10_SB_OPERAND_MODIFIER_NEG; break;
    case D3DSPSM_ABS:     sm4Mod = D3D10_SB_OPERAND_MODIFIER_ABS; break;
    case D3DSPSM_ABSNEG:  sm4Mod = D3D10_SB_OPERAND_MODIFIER_ABSNEG; break;
    default:              needExtra = TRUE; break;
    }

    UINT baseType = D3D10_SB_OPERAND_TYPE_TEMP;
    UINT baseReg  = 0;
    BOOL handledDef = FALSE;

    /* Check inline DEF constant (keep needExtra active on it) */
    if (s->regType == D3DSPR_CONST && !s->hasRel) {
        const TR9_DEF_F *df = find_def_f(c, s->reg);
        if (df) {
            UINT rt = c->nextScratch++;
            emit_mov_imm4(b, rt, 0xFu, df->val[0], df->val[1], df->val[2], df->val[3]);
            baseType = D3D10_SB_OPERAND_TYPE_TEMP;
            baseReg  = rt;
            handledDef = TRUE;
        }
    }

    if (handledDef) {
        /* already materialized in baseType/baseReg */
    } else if (s->regType == D3DSPR_TEMP) {
        baseType = D3D10_SB_OPERAND_TYPE_TEMP;
        baseReg  = (s->reg < 32) ? s->reg : 31u;
    } else if (s->regType == D3DSPR_INPUT) {
        if (!c->isPS && s->reg < 16 && (c->inputUnpackMask & (1u << s->reg))) {
            baseType = D3D10_SB_OPERAND_TYPE_TEMP;
            baseReg  = c->rInputUnpack[s->reg];
        } else if (c->isPS && s->reg < 32) {
            baseType = D3D10_SB_OPERAND_TYPE_INPUT;
            baseReg  = c->inRegToLink[s->reg];
        } else {
            baseType = D3D10_SB_OPERAND_TYPE_INPUT;
            baseReg  = s->reg;
        }
    } else if (c->isPS && s->regType == D3DSPR_TEXTURE) {
        if (c->isPS && c->sh->verMajor < 2 && s->reg < 8) {
            baseType = D3D10_SB_OPERAND_TYPE_TEMP;
            baseReg  = c->rTex1x[s->reg];
        } else {
            baseType = D3D10_SB_OPERAND_TYPE_INPUT;
            baseReg  = TR9_LINK_TEX0 + (s->reg & 7u);
        }
    } else if (s->regType == D3DSPR_CONST) {
        UINT rt = c->nextScratch++;
        if (s->hasRel) {
            UINT relR = (s->relRegType == D3DSPR_LOOP) ? c->rAL : c->rA0;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_cb_rel_mod(b, 0, s->reg, relR, s->relComp, swiz, sm4Mod);
            sm4_end_ins(b, p);
        } else {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_cb_mod(b, 0, s->reg < 256 ? s->reg : 255u, swiz, sm4Mod);
            sm4_end_ins(b, p);
        }
        baseType = D3D10_SB_OPERAND_TYPE_TEMP;
        baseReg  = rt;
        swiz     = SM4_SWIZ_XYZW;
        sm4Mod   = D3D10_SB_OPERAND_MODIFIER_NONE;
    } else if (s->regType == D3DSPR_CONSTINT) {
        UINT rt = c->nextScratch++;
        const TR9_DEF_I *di = find_def_i(c, s->reg);
        if (di) {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_imm4(b, (UINT)di->val[0], (UINT)di->val[1], (UINT)di->val[2], (UINT)di->val[3]);
            sm4_end_ins(b, p);
        } else {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_cb(b, 1, s->reg < 16 ? s->reg : 0u, swiz);
            sm4_end_ins(b, p);
            swiz = SM4_SWIZ_XYZW;
        }
        baseType = D3D10_SB_OPERAND_TYPE_TEMP;
        baseReg  = rt;
    } else if (s->regType == D3DSPR_CONSTBOOL) {
        UINT rt = c->nextScratch++;
        const TR9_DEF_B *db = find_def_b(c, s->reg);
        if (db) {
            UINT v = db->val ? 0xFFFFFFFFu : 0u;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_imm4(b, v, v, v, v);
            sm4_end_ins(b, p);
        } else {
            UINT idx = s->reg & 15u;
            UINT vec = 16u + (idx >> 2);
            UINT comp = idx & 3u;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_cb(b, 1, vec, SM4_SWIZ(comp, comp, comp, comp));
            sm4_end_ins(b, p);
        }
        baseType = D3D10_SB_OPERAND_TYPE_TEMP;
        baseReg  = rt;
        swiz     = SM4_SWIZ_XYZW;
    } else if (!c->isPS && s->regType == D3DSPR_ADDR) {
        baseType = D3D10_SB_OPERAND_TYPE_TEMP;
        baseReg  = c->rA0;
    } else if (s->regType == D3DSPR_LOOP) {
        baseType = D3D10_SB_OPERAND_TYPE_TEMP;
        baseReg  = c->rAL;
    } else if (s->regType == D3DSPR_PREDICATE) {
        baseType = D3D10_SB_OPERAND_TYPE_TEMP;
        baseReg  = c->rP0;
    } else if (s->regType == D3DSPR_MISCTYPE && c->isPS) {
        UINT rt = c->nextScratch++;
        if (s->reg == 0) {
            /* vPos: SV_Position.xy - (0.5, 0.5) */
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_POS, SM4_SWIZ_XYZW);
            sm4_op_imm4f(b, -0.5f, -0.5f, 0.0f, 0.0f);
            sm4_end_ins(b, p);
        } else {
            /* vFace: SV_IsFrontFace ? 1.0 : -1.0 */
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOVC, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_PS_VFACE_REG, SM4_SWIZ_XXXX);
            sm4_op_imm4f(b, 1.0f, 1.0f, 1.0f, 1.0f);
            sm4_op_imm4f(b, -1.0f, -1.0f, -1.0f, -1.0f);
            sm4_end_ins(b, p);
        }
        baseType = D3D10_SB_OPERAND_TYPE_TEMP;
        baseReg  = rt;
    }

    if (needExtra) {
        UINT rt = c->nextScratch++;
        UINT p;
        switch (s->mod) {
        case D3DSPSM_BIAS:
        case D3DSPSM_BIASNEG:
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, baseType, baseReg, swiz);
            sm4_op_imm4f(b, -0.5f, -0.5f, -0.5f, -0.5f);
            sm4_end_ins(b, p);
            sm4Mod = (s->mod == D3DSPSM_BIASNEG) ? D3D10_SB_OPERAND_MODIFIER_NEG : D3D10_SB_OPERAND_MODIFIER_NONE;
            break;
        case D3DSPSM_SIGN:
        case D3DSPSM_SIGNNEG:
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, baseType, baseReg, swiz);
            sm4_op_imm4f(b, 2.0f, 2.0f, 2.0f, 2.0f);
            sm4_op_imm4f(b, -1.0f, -1.0f, -1.0f, -1.0f);
            sm4_end_ins(b, p);
            sm4Mod = (s->mod == D3DSPSM_SIGNNEG) ? D3D10_SB_OPERAND_MODIFIER_NEG : D3D10_SB_OPERAND_MODIFIER_NONE;
            break;
        case D3DSPSM_COMP:
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, baseType, baseReg, swiz, D3D10_SB_OPERAND_MODIFIER_NEG);
            sm4_op_imm4f(b, 1.0f, 1.0f, 1.0f, 1.0f);
            sm4_end_ins(b, p);
            sm4Mod = D3D10_SB_OPERAND_MODIFIER_NONE;
            break;
        case D3DSPSM_X2:
        case D3DSPSM_X2NEG:
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, baseType, baseReg, swiz);
            sm4_op_imm4f(b, 2.0f, 2.0f, 2.0f, 2.0f);
            sm4_end_ins(b, p);
            sm4Mod = (s->mod == D3DSPSM_X2NEG) ? D3D10_SB_OPERAND_MODIFIER_NEG : D3D10_SB_OPERAND_MODIFIER_NONE;
            break;
        case D3DSPSM_DZ:
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_DIV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, baseType, baseReg, swiz);
            sm4_op_src(b, baseType, baseReg, SM4_SWIZ(s->swiz[2], s->swiz[2], s->swiz[2], s->swiz[2]));
            sm4_end_ins(b, p);
            sm4Mod = D3D10_SB_OPERAND_MODIFIER_NONE;
            break;
        case D3DSPSM_DW:
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_DIV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, baseType, baseReg, swiz);
            sm4_op_src(b, baseType, baseReg, SM4_SWIZ(s->swiz[3], s->swiz[3], s->swiz[3], s->swiz[3]));
            sm4_end_ins(b, p);
            sm4Mod = D3D10_SB_OPERAND_MODIFIER_NONE;
            break;
        case D3DSPSM_NOT:
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_NOT, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, baseType, baseReg, swiz);
            sm4_end_ins(b, p);
            sm4Mod = D3D10_SB_OPERAND_MODIFIER_NONE;
            break;
        default:
            rt = baseReg;
            break;
        }
        baseType = D3D10_SB_OPERAND_TYPE_TEMP;
        baseReg  = rt;
        swiz     = SM4_SWIZ_XYZW;
    }

    *outType = baseType;
    *outReg  = baseReg;
    *outSwiz = swiz;
    *outMod  = sm4Mod;
}

static void resolve_dst(TR9_SH_CTX *c, const TR9_D9_DST *d,
                        UINT *outType, UINT *outReg, UINT *outMask, UINT *outFlags)
{
    UINT flags = (d->mod & D3DSPDM_SATURATE) ? D3D10_SB_INSTRUCTION_SATURATE_MASK : 0u;
    if (c->isPS && c->sh->verMajor < 2 && d->shift != 0 && d->regType != D3DSPR_DEPTHOUT)
        flags = 0u; /* apply_dst_shift saturates after scaling by 2^shift */
    *outFlags = flags;
    *outMask  = d->mask;

    if (d->regType == D3DSPR_TEMP) {
        *outType = D3D10_SB_OPERAND_TYPE_TEMP;
        *outReg  = (d->reg < 32) ? d->reg : 31u;
    } else if (!c->isPS && d->regType == D3DSPR_ADDR) {
        *outType = D3D10_SB_OPERAND_TYPE_TEMP;
        *outReg  = c->rA0;
    } else if (d->regType == D3DSPR_PREDICATE) {
        *outType = D3D10_SB_OPERAND_TYPE_TEMP;
        *outReg  = c->rP0;
    } else if (d->regType == D3DSPR_TEXTURE && c->isPS && c->sh->verMajor < 2) {
        *outType = D3D10_SB_OPERAND_TYPE_TEMP;
        *outReg  = c->rTex1x[d->reg & 7u];
    } else if (d->regType == D3DSPR_COLOROUT && c->isPS) {
        UINT idx = d->reg & 3u;
        c->colorOutMask |= (1u << idx);
        *outType = D3D10_SB_OPERAND_TYPE_TEMP;
        *outReg  = c->rColorOut[idx];
    } else if (d->regType == D3DSPR_DEPTHOUT && c->isPS) {
        *outType = D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH;
        *outReg  = 0;
        *outMask = 0x1u;
    } else if (!c->isPS && d->regType == D3DSPR_RASTOUT) {
        if (d->reg == 0) {
            *outType = D3D10_SB_OPERAND_TYPE_TEMP;
            *outReg  = c->rPos;
        } else if (d->reg == 1) {
            c->wroteFogOut = TRUE;
            *outType = D3D10_SB_OPERAND_TYPE_TEMP;
            *outReg  = c->rFogOut;
            *outMask = 0x1u;
        } else {
            *outType = D3D10_SB_OPERAND_TYPE_OUTPUT;
            *outReg  = TR9_LINK_FOG_PSIZE;
            *outMask = 0x2u;
        }
    } else if (!c->isPS && d->regType == D3DSPR_ATTROUT) {
        UINT idx  = (d->reg == 0) ? 0u : 1u;
        UINT slot = (idx == 0) ? TR9_LINK_COLOR0 : TR9_LINK_COLOR1;
        c->outWrittenMask |= (1u << slot);
        c->wroteAttrOut[idx] = TRUE;
        *outType = D3D10_SB_OPERAND_TYPE_TEMP;
        *outReg  = c->rAttrOut[idx];
    } else if (!c->isPS && (d->regType == D3DSPR_TEXCRDOUT || d->regType == D3DSPR_OUTPUT)) {
        UINT slot = (c->sh->verMajor >= 3 && d->reg < 32)
                        ? c->outRegToLink[d->reg]
                        : (TR9_LINK_TEX0 + (d->reg & 7u));
        if (slot == TR9_LINK_POS) {
            *outType = D3D10_SB_OPERAND_TYPE_TEMP;
            *outReg  = c->rPos;
        } else {
            c->outWrittenMask |= (1u << slot);
            *outType = D3D10_SB_OPERAND_TYPE_OUTPUT;
            *outReg  = slot;
        }
    } else {
        *outType = D3D10_SB_OPERAND_TYPE_TEMP;
        *outReg  = 31u;
    }
}

static void emit_dst_operand(SM4Buf *b, UINT dType, UINT dReg, UINT dMask)
{
    if (dType == D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH)
        sm4_op_depth(b);
    else
        sm4_op_dst(b, dType, dReg, dMask);
}

static void apply_dst_shift(TR9_SH_CTX *c, const TR9_D9_DST *d, UINT dType, UINT dReg, UINT dMask)
{
    if (d->shift == 0 || dType != D3D10_SB_OPERAND_TYPE_TEMP) return;
    FLOAT scale = 1.0f;
    UINT satFlag = (d->mod & D3DSPDM_SATURATE) ? D3D10_SB_INSTRUCTION_SATURATE_MASK : 0u;
    if (d->shift > 0) scale = (FLOAT)(1 << d->shift);
    else scale = 1.0f / (FLOAT)(1 << (-d->shift));
    UINT p = sm4_begin_ins(&c->code, D3D10_SB_OPCODE_MUL, satFlag);
    sm4_op_dst(&c->code, D3D10_SB_OPERAND_TYPE_TEMP, dReg, dMask);
    sm4_op_src(&c->code, D3D10_SB_OPERAND_TYPE_TEMP, dReg, SM4_SWIZ_XYZW);
    sm4_op_imm4f(&c->code, scale, scale, scale, scale);
    sm4_end_ins(&c->code, p);
}

static void emit_cmp_to_temp_mask(TR9_SH_CTX *c, UINT cmpCode, UINT rOut, UINT mask,
                                  UINT s0T, UINT s0R, UINT s0S, UINT s0M,
                                  UINT s1T, UINT s1R, UINT s1S, UINT s1M)
{
    /* D3DSPC: 1=GT, 2=EQ, 3=GE, 4=LT, 5=NE, 6=LE */
    UINT sm4Op = D3D10_SB_OPCODE_EQ;
    BOOL swap = FALSE;
    switch (cmpCode) {
    case 1: sm4Op = D3D10_SB_OPCODE_LT; swap = TRUE; break; /* a > b <=> b < a */
    case 2: sm4Op = D3D10_SB_OPCODE_EQ; break;
    case 3: sm4Op = D3D10_SB_OPCODE_GE; break;
    case 4: sm4Op = D3D10_SB_OPCODE_LT; break;
    case 5: sm4Op = D3D10_SB_OPCODE_NE; break;
    case 6: sm4Op = D3D10_SB_OPCODE_GE; swap = TRUE; break; /* a <= b <=> b >= a */
    default: sm4Op = D3D10_SB_OPCODE_NE; break;
    }
    UINT p = sm4_begin_ins(&c->code, sm4Op, 0);
    sm4_op_dst(&c->code, D3D10_SB_OPERAND_TYPE_TEMP, rOut, mask);
    if (!swap) {
        sm4_op_src_mod(&c->code, s0T, s0R, s0S, s0M);
        sm4_op_src_mod(&c->code, s1T, s1R, s1S, s1M);
    } else {
        sm4_op_src_mod(&c->code, s1T, s1R, s1S, s1M);
        sm4_op_src_mod(&c->code, s0T, s0R, s0S, s0M);
    }
    sm4_end_ins(&c->code, p);
}

static void emit_cmp_to_temp(TR9_SH_CTX *c, UINT cmpCode, UINT rOut,
                             UINT s0T, UINT s0R, UINT s0S, UINT s0M,
                             UINT s1T, UINT s1R, UINT s1S, UINT s1M)
{
    emit_cmp_to_temp_mask(c, cmpCode, rOut, 0x1u,
                          s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M);
}

/* ---------- First Pass: Scan Declarations, Defs, Register Usage ---------- */

static UINT d9_matrix_rows(UINT op)
{
    switch (op) {
    case D3DSIO_M4x4:
    case D3DSIO_M3x4: return 4;
    case D3DSIO_M4x3:
    case D3DSIO_M3x3: return 3;
    case D3DSIO_M3x2: return 2;
    default: return 0;
    }
}

static BOOL tr9_prescan_shader(TR9_SH_CTX *c)
{
    const UINT *tok = c->sh->pTokens;
    UINT idx = 1;
    UINT verMajor = c->sh->verMajor;

    for (UINT i = 0; i < 32; ++i) {
        c->inRegToLink[i]  = i;
        c->outRegToLink[i] = i;
    }
    if (!c->isPS && verMajor < 3) {
        c->outRegToLink[0] = TR9_LINK_POS;
    }
    if (c->isPS && verMajor < 3) {
        c->inRegToLink[0] = TR9_LINK_COLOR0;
        c->inRegToLink[1] = TR9_LINK_COLOR1;
    }

    while (idx < c->sh->cTokens) {
        UINT opTok = tok[idx];
        UINT op = opTok & D3DSI_OPCODE_MASK;
        if (op == D3DSIO_END) break;
        UINT len = d9_inst_len(opTok, verMajor, c->sh->verMinor, op);
        if (len == 0) len = 1;
        if (len > c->sh->cTokens - idx) return FALSE;

        if (op == D3DSIO_DEF && len >= 6 && c->nDefsF < TR9_MAX_DEFS) {
            TR9_D9_DST d;
            UINT tmp = idx + 1;
            if (!d9_decode_dst(tok, &tmp, idx + len, verMajor, &d) || d.hasRel) return FALSE;
            TR9_DEF_F *df = &c->defsF[c->nDefsF++];
            df->reg = d.reg;
            memcpy(df->val, &tok[idx + 2], 16);
        } else if (op == D3DSIO_DEFI && len >= 6 && c->nDefsI < TR9_MAX_DEFS) {
            TR9_D9_DST d;
            UINT tmp = idx + 1;
            if (!d9_decode_dst(tok, &tmp, idx + len, verMajor, &d) || d.hasRel) return FALSE;
            TR9_DEF_I *di = &c->defsI[c->nDefsI++];
            di->reg = d.reg;
            memcpy(di->val, &tok[idx + 2], 16);
        } else if (op == D3DSIO_DEFB && len >= 3 && c->nDefsB < TR9_MAX_DEFS) {
            TR9_D9_DST d;
            UINT tmp = idx + 1;
            if (!d9_decode_dst(tok, &tmp, idx + len, verMajor, &d) || d.hasRel) return FALSE;
            TR9_DEF_B *db = &c->defsB[c->nDefsB++];
            db->reg = d.reg;
            db->val = tok[idx + 2] ? TRUE : FALSE;
        } else if (op == D3DSIO_DCL && len >= 3) {
            UINT usageTok = tok[idx + 1];
            UINT dclTok   = tok[idx + 2];
            UINT rt       = d9_reg_type(dclTok);
            UINT rn       = d9_reg_num(dclTok);
            UINT mask     = (dclTok >> 16) & 0xFu;
            if (!mask) mask = 0xFu;
            UINT usage    = usageTok & D3DSP_DCL_USAGE_MASK;
            UINT usageIdx = (usageTok & D3DSP_DCL_USAGEINDEX_MASK) >> D3DSP_DCL_USAGEINDEX_SHIFT;

            if (rt == D3DSPR_SAMPLER && rn < 16) {
                c->samplerMask |= (1u << rn);
                UINT tt = (usageTok & D3DSP_TEXTURETYPE_MASK) >> D3DSP_TEXTURETYPE_SHIFT;
                c->texTypes[rn] = (tt == 3) ? 1u : (tt == 4 ? 2u : 0u);
            } else if (rt == D3DSPR_MISCTYPE && c->isPS) {
                if (rn == 0) c->usesVPos = TRUE;
                if (rn == 1) c->usesVFace = TRUE;
            } else if (rt == D3DSPR_INPUT && rn < 32) {
                if (!c->isPS) {
                    if (rn < 16) {
                        c->inNeedLink[rn] = TRUE;
                        c->inUsedMask[rn] |= mask;
                    }
                } else {
                    UINT slot = (verMajor >= 3)
                                    ? tr9_canonical_linkage_slot(usage, usageIdx)
                                    : (rn == 0 ? TR9_LINK_COLOR0 : TR9_LINK_COLOR1);
                    if (verMajor >= 3) {
                        for (UINT prev = 0; prev < rn; ++prev) {
                            if (c->inNeedLink[slot] && c->inRegToLink[prev] == slot) {
                                static UINT s_psColLog = 0;
                                if (s_psColLog < 8) {
                                    s_psColLog++;
                                    TR9_LOG("PS3_LINK_COLLISION v%u & v%u -> slot %u (u=%u ui=%u)",
                                            prev, rn, slot, usage, usageIdx);
                                }
                                break;
                            }
                        }
                    }
                    c->inRegToLink[rn] = slot;
                    c->inNeedLink[slot] = TRUE;
                    c->inUsedMask[slot] |= mask;
                }
            } else if (rt == D3DSPR_TEXTURE && c->isPS && rn < 8) {
                UINT slot = TR9_LINK_TEX0 + rn;
                c->inNeedLink[slot] = TRUE;
                c->inUsedMask[slot] |= mask;
            } else if (!c->isPS && (rt == D3DSPR_OUTPUT || rt == D3DSPR_TEXCRDOUT) && rn < 32) {
                UINT slot = (verMajor >= 3)
                                ? tr9_canonical_linkage_slot(usage, usageIdx)
                                : (TR9_LINK_TEX0 + (rn & 7u));
                c->outRegToLink[rn] = slot;
                if (slot != TR9_LINK_POS) {
                    c->outNeedLink[slot] = TRUE;
                    c->outUsedMask[slot] |= mask;
                }
            }
        } else if (op != D3DSIO_COMMENT) {
            /* Scan operands for constant buffer / depth / sampler usage */
            UINT p = idx + 1;
            UINT end = idx + len;
            if (end > c->sh->cTokens) end = c->sh->cTokens;
            BOOL first = TRUE;
            UINT sourceIndex = 0;
            /* Check if opcode writes dst */
            BOOL hasDst = (op != D3DSIO_NOP && op != D3DSIO_IF && op != D3DSIO_IFC &&
                           op != D3DSIO_ELSE && op != D3DSIO_ENDIF && op != D3DSIO_LOOP &&
                           op != D3DSIO_ENDLOOP && op != D3DSIO_REP && op != D3DSIO_ENDREP &&
                           op != D3DSIO_BREAK && op != D3DSIO_BREAKC && op != D3DSIO_BREAKP &&
                           op != D3DSIO_CALL && op != D3DSIO_CALLNZ && op != D3DSIO_LABEL &&
                           op != D3DSIO_RET && op != D3DSIO_TEXKILL && op != D3DSIO_PHASE);
#ifdef VAG_KERNEL_TRITON
            if (c->isPS && verMajor == 1 && c->sh->verMinor < 4 &&
                (op == D3DSIO_TEXBEM || op == D3DSIO_TEXBEML))
                c->usesBumpTss = TRUE;
#endif
            if (c->isPS && verMajor < 2 &&
                (op == D3DSIO_TEX || op == D3DSIO_TEXBEM || op == D3DSIO_TEXBEML ||
                 op == D3DSIO_TEXREG2AR || op == D3DSIO_TEXREG2GB ||
                 op == D3DSIO_TEXREG2RGB || op == D3DSIO_TEXM3x2TEX ||
                 op == D3DSIO_TEXM3x3TEX || op == D3DSIO_TEXM3x3SPEC ||
                 op == D3DSIO_TEXM3x3VSPEC || op == D3DSIO_TEXDP3TEX)) {
                if (p < end) {
                    UINT rn = d9_reg_num(tok[p]);
                    if (rn < 16) c->samplerMask |= (1u << rn);
                }
            }
            if (c->isPS && verMajor < 2 && c->sh->verMinor < 4 &&
                d9_ps1x_dst_reads_texcoord(op) && p < end) {
                if (d9_reg_type(tok[p]) == D3DSPR_TEXTURE) {
                    UINT rn = d9_reg_num(tok[p]);
                    if (rn < 8) {
                        UINT slot = TR9_LINK_TEX0 + rn;
                        c->inNeedLink[slot] = TRUE;
                        c->inUsedMask[slot] |= 0xFu;
                    }
                }
            }
            while (p < end) {
                if (first && hasDst) {
                    TR9_D9_DST d;
                    if (!d9_decode_dst(tok, &p, end, verMajor, &d)) return FALSE;
                    first = FALSE;
                    if ((opTok & D3DSHADER_INSTRUCTION_PREDICATED) && p < end) {
                        TR9_D9_SRC pred;
                        if (!d9_decode_src(tok, &p, end, verMajor, &pred)) return FALSE;
                    }
                    if (d.regType == D3DSPR_DEPTHOUT && c->isPS) c->usesDepthOut = TRUE;
                    if (d.regType == D3DSPR_COLOROUT && c->isPS && d.reg < 4)
                        c->colorOutMask |= (1u << d.reg);
                    if (d.regType == D3DSPR_INPUT && !c->isPS && d.reg < 16) c->inNeedLink[d.reg] = TRUE;
                    if (d.regType == D3DSPR_RASTOUT && !c->isPS) {
                        if (d.reg == 1) c->wroteFogOut = TRUE;
                        else if (d.reg == 2) {
                            c->outNeedLink[TR9_LINK_FOG_PSIZE] = TRUE;
                            c->outUsedMask[TR9_LINK_FOG_PSIZE] |= 0x2u;
                        }
                    }
                    if (d.regType == D3DSPR_ATTROUT && !c->isPS) {
                        UINT slot = (d.reg == 0) ? TR9_LINK_COLOR0 : TR9_LINK_COLOR1;
                        c->outNeedLink[slot] = TRUE;
                        c->outUsedMask[slot] |= 0xFu;
                    }
                    if (!c->isPS && (d.regType == D3DSPR_TEXCRDOUT || d.regType == D3DSPR_OUTPUT) && d.reg < 32) {
                        UINT slot = (verMajor >= 3) ? c->outRegToLink[d.reg] : (TR9_LINK_TEX0 + (d.reg & 7u));
                        if (slot != TR9_LINK_POS && slot < 14) {
                            c->outNeedLink[slot] = TRUE;
                            c->outUsedMask[slot] |= 0xFu;
                        }
                    }
                } else {
                    TR9_D9_SRC s;
                    UINT rows = sourceIndex++ == 1 ? d9_matrix_rows(op) : 0;
                    if (!d9_decode_src(tok, &p, end, verMajor, &s)) return FALSE;
                    first = FALSE;
                    if (s.regType == D3DSPR_CONST) {
                        if (s.hasRel) {
                            c->usesConstCB = TRUE;
                            c->usesConstRel = TRUE;
                            c->maxConstFUsed = c->isPS ? TR9_MAX_PS_CONST_F : TR9_MAX_VS_CONST_F;
                        } else {
                            if (!rows) rows = 1;
                            for (UINT row = 0; row < rows; ++row) {
                                UINT reg = s.reg + row;
                                if (!find_def_f(c, reg)) {
                                    c->usesConstCB = TRUE;
                                    if (reg + 1 > c->maxConstFUsed)
                                        c->maxConstFUsed = reg + 1;
                                }
                            }
                        }
                    } else if (s.regType == D3DSPR_CONSTINT || s.regType == D3DSPR_CONSTBOOL) {
                        c->usesIntBoolCB = TRUE;
                    } else if (s.regType == D3DSPR_SAMPLER && s.reg < 16) {
                        c->samplerMask |= (1u << s.reg);
                    } else if (s.regType == D3DSPR_INPUT) {
                        if (!c->isPS && s.reg < 16) {
                            c->inNeedLink[s.reg] = TRUE;
                            c->inUsedMask[s.reg] |= 0xFu;
                        } else if (c->isPS && s.reg < 32) {
                            UINT slot = c->inRegToLink[s.reg];
                            c->inNeedLink[slot] = TRUE;
                            c->inUsedMask[slot] |= 0xFu;
                        }
                    } else if (s.regType == D3DSPR_TEXTURE && c->isPS && s.reg < 8) {
                        UINT slot = TR9_LINK_TEX0 + s.reg;
                        c->inNeedLink[slot] = TRUE;
                        c->inUsedMask[slot] |= 0xFu;
                    } else if (s.regType == D3DSPR_MISCTYPE && c->isPS) {
                        if (s.reg == 0) c->usesVPos = TRUE;
                        if (s.reg == 1) c->usesVFace = TRUE;
                    }
                }
            }
        }
        idx += len;
    }

    if (c->isPS && c->sh->verMajor < 2) {
        c->colorOutMask |= 1u; /* PS 1.x implicitly outputs r0 */
    }
    if (c->isPS && c->psKey && c->psKey->fogMode != 0) {
        c->inNeedLink[TR9_LINK_FOG_PSIZE] = TRUE;
        c->inUsedMask[TR9_LINK_FOG_PSIZE] |= 0x1u;
    }
    if (c->isPS && c->psKey && verMajor < 2) {
        for (UINT s = 0; s < 16; ++s) {
            if ((c->samplerMask & (1u << s)) && (c->psKey->boundTexMask & (1u << s))) {
                c->texTypes[s] = (c->psKey->texDimMask >> (s * 2)) & 3u;
            }
        }
    }
    if (!c->isPS && c->vsKey) {
        for (UINT r = 0; r < 16; ++r) {
            if (c->inNeedLink[r] && c->vsKey->inputCompType[r] != 0)
                c->inputUnpackMask |= (1u << r);
        }
    }
    if (c->maxConstFUsed > (c->isPS ? TR9_MAX_PS_CONST_F : TR9_MAX_VS_CONST_F))
        c->maxConstFUsed = c->isPS ? TR9_MAX_PS_CONST_F : TR9_MAX_VS_CONST_F;
    return TRUE;
}

/* ---------- Instruction Body Translator ---------- */

typedef struct TR9_PRED_STATE {
    BOOL active;
    BOOL isTemp;
    BOOL isNot;
    UINT origType;
    UINT origReg;
    UINT origMask;
    UINT tmpReg;
    UINT swiz;
    UINT comp0;
} TR9_PRED_STATE;

static void pred_begin(TR9_SH_CTX *c, BOOL hasPred, const TR9_D9_SRC *pred,
                       UINT *dT, UINT *dR, UINT dM, TR9_PRED_STATE *ps)
{
    memset(ps, 0, sizeof(*ps));
    if (!hasPred || *dT == D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH)
        return;
    ps->active   = TRUE;
    ps->origType = *dT;
    ps->origReg  = *dR;
    ps->origMask = dM;
    ps->isNot    = (pred->mod == D3DSPSM_NOT);
    ps->swiz     = d9_swiz_to_sm4(pred->swiz);
    ps->comp0    = pred->swiz[0];
    if (*dT == D3D10_SB_OPERAND_TYPE_TEMP) {
        ps->isTemp = TRUE;
        ps->tmpReg = c->nextScratch++;
        *dR        = ps->tmpReg;
    } else {
        ps->isTemp = FALSE;
        UINT p = sm4_begin_ins(&c->code, D3D10_SB_OPCODE_IF,
                               ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(
                                   ps->isNot ? D3D10_SB_INSTRUCTION_TEST_ZERO
                                             : D3D10_SB_INSTRUCTION_TEST_NONZERO));
        sm4_op_src_select1(&c->code, D3D10_SB_OPERAND_TYPE_TEMP, c->rP0, ps->comp0,
                           D3D10_SB_OPERAND_MODIFIER_NONE);
        sm4_end_ins(&c->code, p);
    }
}

static void pred_end(TR9_SH_CTX *c, const TR9_PRED_STATE *ps)
{
    if (!ps->active) return;
    if (ps->isTemp) {
        UINT p = sm4_begin_ins(&c->code, D3D10_SB_OPCODE_MOVC, 0);
        sm4_op_dst(&c->code, ps->origType, ps->origReg, ps->origMask);
        sm4_op_src(&c->code, D3D10_SB_OPERAND_TYPE_TEMP, c->rP0, ps->swiz);
        sm4_op_src(&c->code, D3D10_SB_OPERAND_TYPE_TEMP, ps->isNot ? ps->origReg : ps->tmpReg, SM4_SWIZ_XYZW);
        sm4_op_src(&c->code, D3D10_SB_OPERAND_TYPE_TEMP, ps->isNot ? ps->tmpReg : ps->origReg, SM4_SWIZ_XYZW);
        sm4_end_ins(&c->code, p);
    } else {
        UINT p = sm4_begin_ins(&c->code, D3D10_SB_OPCODE_ENDIF, 0);
        sm4_end_ins(&c->code, p);
    }
}

static void emit_alu_3(TR9_SH_CTX *c, UINT sm4Op, const TR9_D9_DST *d,
                       BOOL hasPred, const TR9_D9_SRC *pred,
                       const TR9_D9_SRC *s0, const TR9_D9_SRC *s1)
{
    UINT dT, dR, dM, dFl;
    resolve_dst(c, d, &dT, &dR, &dM, &dFl);
    TR9_PRED_STATE ps;
    pred_begin(c, hasPred, pred, &dT, &dR, dM, &ps);
    UINT s0T, s0R, s0S, s0Mod, s1T, s1R, s1S, s1Mod;
    emit_src_with_mod(c, s0, &s0T, &s0R, &s0S, &s0Mod);
    emit_src_with_mod(c, s1, &s1T, &s1R, &s1S, &s1Mod);
    UINT p = sm4_begin_ins(&c->code, sm4Op, dFl);
    emit_dst_operand(&c->code, dT, dR, dM);
    sm4_op_src_mod(&c->code, s0T, s0R, s0S, s0Mod);
    sm4_op_src_mod(&c->code, s1T, s1R, s1S, s1Mod);
    sm4_end_ins(&c->code, p);
    apply_dst_shift(c, d, dT, dR, dM);
    pred_end(c, &ps);
}

static void emit_alu_2(TR9_SH_CTX *c, UINT sm4Op, const TR9_D9_DST *d,
                       BOOL hasPred, const TR9_D9_SRC *pred,
                       const TR9_D9_SRC *s0)
{
    UINT dT, dR, dM, dFl;
    resolve_dst(c, d, &dT, &dR, &dM, &dFl);
    TR9_PRED_STATE ps;
    pred_begin(c, hasPred, pred, &dT, &dR, dM, &ps);
    UINT s0T, s0R, s0S, s0Mod;
    emit_src_with_mod(c, s0, &s0T, &s0R, &s0S, &s0Mod);
    UINT p = sm4_begin_ins(&c->code, sm4Op, dFl);
    emit_dst_operand(&c->code, dT, dR, dM);
    sm4_op_src_mod(&c->code, s0T, s0R, s0S, s0Mod);
    sm4_end_ins(&c->code, p);
    apply_dst_shift(c, d, dT, dR, dM);
    pred_end(c, &ps);
}

static void emit_sample(TR9_SH_CTX *c, UINT opcode, const TR9_D9_DST *d,
                        BOOL hasPred, const TR9_D9_SRC *pred,
                        const TR9_D9_SRC *coord, UINT sampler,
                        const TR9_D9_SRC *ddx, const TR9_D9_SRC *ddy)
{
    SM4Buf *b = &c->code;
    UINT dT, dR, dM, dFl;
    resolve_dst(c, d, &dT, &dR, &dM, &dFl);
    TR9_PRED_STATE ps;
    pred_begin(c, hasPred, pred, &dT, &dR, dM, &ps);
    UINT cT, cR, cS, cMod;
    emit_src_with_mod(c, coord, &cT, &cR, &cS, &cMod);

    BOOL isShadow = (c->isPS && c->psKey && (c->psKey->shadowMask & (1u << sampler)));

    UINT wComp = (cS == SM4_SWIZ_XYZW) ? 3u : coord->swiz[3];

    /* For projective texldp or shadow PCF, materialize coord into temp */
    if (opcode == 0x1001u || isShadow) {
        UINT rt = c->nextScratch++;
        if (opcode == 0x1001u) {
            /* Projective divide: xyz / w */
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DIV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, cT, cR, cS, cMod);
            sm4_op_src_mod(b, cT, cR, SM4_SWIZ(wComp, wComp, wComp, wComp), cMod);
            sm4_end_ins(b, p);
        } else {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, cT, cR, cS, cMod);
            sm4_end_ins(b, p);
        }
        cT = D3D10_SB_OPERAND_TYPE_TEMP;
        cR = rt;
        cS = SM4_SWIZ_XYZW;
        wComp = 3u;
        cMod = D3D10_SB_OPERAND_MODIFIER_NONE;
    }

    if (isShadow) {
        UINT rRes = c->nextScratch++;
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_SAMPLE_C_LZ, dFl);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rRes, 0x1u);
        sm4_op_src(b, cT, cR, SM4_SWIZ_XYZW);
        sm4_op_resource(b, sampler);
        sm4_op_sampler(b, sampler);
        sm4_op_src_select1(b, cT, cR, 2u, D3D10_SB_OPERAND_MODIFIER_NONE);
        sm4_end_ins(b, p);

        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
        emit_dst_operand(b, dT, dR, dM);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rRes, SM4_SWIZ_XXXX);
        sm4_end_ins(b, p);
    } else if (opcode == D3DSIO_TEXLDL) {
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_SAMPLE_L, dFl);
        emit_dst_operand(b, dT, dR, dM);
        sm4_op_src_mod(b, cT, cR, cS, cMod);
        sm4_op_resource(b, sampler);
        sm4_op_sampler(b, sampler);
        sm4_op_src_select1(b, cT, cR, wComp, cMod);
        sm4_end_ins(b, p);
    } else if (opcode == 0x1002u) {
        /* texldb: bias in .w */
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_SAMPLE_B, dFl);
        emit_dst_operand(b, dT, dR, dM);
        sm4_op_src_mod(b, cT, cR, cS, cMod);
        sm4_op_resource(b, sampler);
        sm4_op_sampler(b, sampler);
        sm4_op_src_select1(b, cT, cR, wComp, cMod);
        sm4_end_ins(b, p);
    } else if (opcode == D3DSIO_TEXLDD && ddx && ddy) {
        UINT dxT, dxR, dxS, dxMod, dyT, dyR, dyS, dyMod;
        emit_src_with_mod(c, ddx, &dxT, &dxR, &dxS, &dxMod);
        emit_src_with_mod(c, ddy, &dyT, &dyR, &dyS, &dyMod);
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_SAMPLE_D, dFl);
        emit_dst_operand(b, dT, dR, dM);
        sm4_op_src_mod(b, cT, cR, cS, cMod);
        sm4_op_resource(b, sampler);
        sm4_op_sampler(b, sampler);
        sm4_op_src_mod(b, dxT, dxR, dxS, dxMod);
        sm4_op_src_mod(b, dyT, dyR, dyS, dyMod);
        sm4_end_ins(b, p);
    } else {
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_SAMPLE, dFl);
        emit_dst_operand(b, dT, dR, dM);
        sm4_op_src_mod(b, cT, cR, cS, cMod);
        sm4_op_resource(b, sampler);
        sm4_op_sampler(b, sampler);
        sm4_end_ins(b, p);
    }
    if (!isShadow && c->isPS && c->psKey &&
        (c->psKey->opaqueTexMask & (1u << sampler)) && (dM & 0x8u)) {
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
        emit_dst_operand(b, dT, dR, 0x8u);
        sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(b, p);
    }
    apply_dst_shift(c, d, dT, dR, dM);
    pred_end(c, &ps);
}

static void emit_sample_temp(TR9_SH_CTX *c, const TR9_D9_DST *d,
                             BOOL hasPred, const TR9_D9_SRC *pred,
                             UINT coordTemp, UINT sampler)
{
    SM4Buf *b = &c->code;
    UINT dT, dR, dM, dFl;
    TR9_PRED_STATE ps;
    BOOL isShadow = (c->isPS && c->psKey && (c->psKey->shadowMask & (1u << sampler)));
    resolve_dst(c, d, &dT, &dR, &dM, &dFl);
    pred_begin(c, hasPred, pred, &dT, &dR, dM, &ps);
    if (isShadow) {
        UINT rRes = c->nextScratch++;
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_SAMPLE_C_LZ, dFl);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rRes, 0x1u);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, coordTemp, SM4_SWIZ_XYZW);
        sm4_op_resource(b, sampler);
        sm4_op_sampler(b, sampler);
        sm4_op_src_select1(b, D3D10_SB_OPERAND_TYPE_TEMP, coordTemp, 2u, D3D10_SB_OPERAND_MODIFIER_NONE);
        sm4_end_ins(b, p);
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
        emit_dst_operand(b, dT, dR, dM);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rRes, SM4_SWIZ_XXXX);
        sm4_end_ins(b, p);
    } else {
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_SAMPLE, dFl);
        emit_dst_operand(b, dT, dR, dM);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, coordTemp, SM4_SWIZ_XYZW);
        sm4_op_resource(b, sampler);
        sm4_op_sampler(b, sampler);
        sm4_end_ins(b, p);
    }
    if (!isShadow && c->isPS && c->psKey &&
        (c->psKey->opaqueTexMask & (1u << sampler)) && (dM & 0x8u)) {
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
        emit_dst_operand(b, dT, dR, 0x8u);
        sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(b, p);
    }
    apply_dst_shift(c, d, dT, dR, dM);
    pred_end(c, &ps);
}

#ifdef VAG_KERNEL_TRITON
/* Native XPDM PS1.1–1.3 bump environment lookup.
 * cb2[2..5] = float4(mat00, mat01, mat10, mat11) per stage.
 * cb2[6..7] = packed (scale, offset) pairs for stages 0..3.
 */
static void emit_ps1_bump_sample(TR9_SH_CTX *c, const TR9_D9_DST *d,
                                 const TR9_D9_SRC *src, BOOL luminance)
{
    SM4Buf *b = &c->code;
    UINT sT, sR, sS, sMod, dT, dR, dM, dFl;
    UINT stage = d->reg;
    UINT uv = c->nextScratch++;
    UINT matrix = 2u + stage;
    UINT p;

    emit_src_with_mod(c, src, &sT, &sR, &sS, &sMod);
    /* Materialize source modifiers/swizzle once. A bump texture already
     * supplies signed R/G; never rebias SNORM samples. */
    UINT delta = c->nextScratch++;
    p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, delta, 0xFu);
    sm4_op_src_mod(b, sT, sR, sS, sMod);
    sm4_end_ins(b, p);
    p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, uv, 0x3u);
    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, delta, SM4_SWIZ_XXXX);
    sm4_op_cb(b, 2, matrix, SM4_SWIZ(0, 1, 0, 1));
    sm4_end_ins(b, p);
    p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, uv, 0x3u);
    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, delta, SM4_SWIZ_YYYY);
    sm4_op_cb(b, 2, matrix, SM4_SWIZ(2, 3, 2, 3));
    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, uv, SM4_SWIZ_XYZW);
    sm4_end_ins(b, p);
    p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, uv, 0x3u);
    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, uv, SM4_SWIZ_XYZW);
    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + stage, SM4_SWIZ_XYZW);
    sm4_end_ins(b, p);
    /* A 2D sample only consumes xy; initialize unused components as well. */
    emit_mov_imm4(b, uv, 0xCu, 0.0f, 0.0f, 0.0f, 1.0f);
    resolve_dst(c, d, &dT, &dR, &dM, &dFl);
    UINT result = luminance ? c->nextScratch++ : dR;
    p = sm4_begin_ins(b, D3D10_SB_OPCODE_SAMPLE, luminance ? 0u : dFl);
    if (luminance)
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, result, dM);
    else
        emit_dst_operand(b, dT, result, dM);
    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, uv, SM4_SWIZ_XYZW);
    sm4_op_resource(b, stage);
    sm4_op_sampler(b, stage);
    sm4_end_ins(b, p);
    if (c->psKey && (c->psKey->opaqueTexMask & (1u << stage)) && (dM & 0x8u)) {
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
        emit_dst_operand(b, luminance ? D3D10_SB_OPERAND_TYPE_TEMP : dT, result, 0x8u);
        sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(b, p);
    }
    if (luminance) {
        UINT idx = 6u + (stage >> 1);
        UINT scale = (stage & 1u) * 2u;
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, 0);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, delta, 0x1u);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, delta, SM4_SWIZ_ZZZZ);
        sm4_op_cb(b, 2, idx, SM4_SWIZ(scale, scale, scale, scale));
        ++scale;
        sm4_op_cb(b, 2, idx, SM4_SWIZ(scale, scale, scale, scale));
        sm4_end_ins(b, p);
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, dFl);
        emit_dst_operand(b, dT, dR, dM);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, result, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, delta, SM4_SWIZ_XXXX);
        sm4_end_ins(b, p);
    }
    apply_dst_shift(c, d, dT, dR, dM);
}
#endif

static BOOL tr9_emit_body(TR9_SH_CTX *c)
{
    const UINT *tok = c->sh->pTokens;
    UINT verMajor = c->sh->verMajor;
    SM4Buf *b = &c->code;
    UINT idx = 1;
    BOOL retEmitted = FALSE;
    /* WDK 7.1 /O1 reserves separate stack slots for address-taken
     * locals in switch arms. Reuse one operand/predicate set across
     * instructions instead of consuming several KiB of win32k stack. */
    TR9_D9_DST d;
    TR9_D9_SRC s0, s1, s2, pred, coord, samp, ddx, ddy, src, dummy;
    BOOL hasPred;
    TR9_PRED_STATE ps;

    /* VS input unpacking for UBYTE4 / SHORT2 / SHORT4 / UDEC3 / DEC3N */
    if (!c->isPS && c->inputUnpackMask) {
        for (UINT r = 0; r < 16; ++r) {
            if (!(c->inputUnpackMask & (1u << r))) continue;
            UCHAR ct = c->vsKey->inputCompType[r];
            UINT rDst = c->rInputUnpack[r];
            if (ct == 1) {
                emit_2op(b, D3D10_SB_OPCODE_UTOF, 0,
                         D3D10_SB_OPERAND_TYPE_TEMP, rDst, 0xFu,
                         D3D10_SB_OPERAND_TYPE_INPUT, r, SM4_SWIZ_XYZW);
            } else if (ct == 2) {
                emit_2op(b, D3D10_SB_OPCODE_ITOF, 0,
                         D3D10_SB_OPERAND_TYPE_TEMP, rDst, 0xFu,
                         D3D10_SB_OPERAND_TYPE_INPUT, r, SM4_SWIZ_XYZW);
            } else {
                /* UDEC3 (3) or DEC3N (4): packed 10-10-10 in vR.x (R32_UINT) */
                UINT rt = TR9_SCRATCH_BASE;
                if (ct == 3) {
                    /* ubfx-like via ushr + and -> utof */
                    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_USHR, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, r, SM4_SWIZ_XXXX);
                    sm4_op_imm4(b, 0u, 10u, 20u, 0u);
                    sm4_end_ins(b, p);
                    p = sm4_begin_ins(b, D3D10_SB_OPCODE_AND, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                    sm4_op_imm4(b, 0x3FFu, 0x3FFu, 0x3FFu, 0u);
                    sm4_end_ins(b, p);
                    emit_2op(b, D3D10_SB_OPCODE_UTOF, 0,
                             D3D10_SB_OPERAND_TYPE_TEMP, rDst, 0x7u,
                             D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                } else {
                    /* DEC3N: signed 10-bit <<22 >>22 / 511.0 */
                    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ISHL, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, r, SM4_SWIZ_XXXX);
                    sm4_op_imm4(b, 22u, 12u, 2u, 0u);
                    sm4_end_ins(b, p);
                    p = sm4_begin_ins(b, D3D10_SB_OPCODE_ISHR, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                    sm4_op_imm4(b, 22u, 22u, 22u, 0u);
                    sm4_end_ins(b, p);
                    emit_2op(b, D3D10_SB_OPCODE_ITOF, 0,
                             D3D10_SB_OPERAND_TYPE_TEMP, rDst, 0x7u,
                             D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                    p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, 0x7u);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, SM4_SWIZ_XYZW);
                    sm4_op_imm4f(b, 1.0f / 511.0f, 1.0f / 511.0f, 1.0f / 511.0f, 1.0f);
                    sm4_end_ins(b, p);
                }
                emit_mov_imm4(b, rDst, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
            }
        }
    }

    /* PS 1.x: initialize t0..t7 temps from interpolated TEXCOORD0..7 */
    if (c->isPS && verMajor < 2) {
        for (UINT t = 0; t < 8; ++t) {
            if (c->inNeedLink[TR9_LINK_TEX0 + t]) {
                emit_2op(b, D3D10_SB_OPCODE_MOV, 0,
                         D3D10_SB_OPERAND_TYPE_TEMP, c->rTex1x[t], 0xFu,
                         D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + t, SM4_SWIZ_XYZW);
            }
        }
    }

    while (idx < c->sh->cTokens) {
        UINT opTok = tok[idx];
        UINT op    = opTok & D3DSI_OPCODE_MASK;
        if (op == D3DSIO_END) break;
        UINT len = d9_inst_len(opTok, verMajor, c->sh->verMinor, op);
        if (len == 0) len = 1;
        if (len > c->sh->cTokens - idx) return FALSE;
        if (op == D3DSIO_COMMENT || op == D3DSIO_DCL || op == D3DSIO_DEF ||
            op == D3DSIO_DEFI || op == D3DSIO_DEFB || op == D3DSIO_PHASE ||
            op == D3DSIO_NOP) {
            idx += len;
            continue;
        }

        c->nextScratch = TR9_SCRATCH_BASE;
        UINT pIdx = idx + 1;

        switch (op) {
        case D3DSIO_MOV: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!c->isPS && d.regType == D3DSPR_ADDR) {
                UINT rt = c->nextScratch++;
                UINT dT, dR, dM, dFl;
                resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

                pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
                UINT s0T, s0R, s0S, s0Mod;
                emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ROUND_NE, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, dM);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
                sm4_end_ins(b, p);
                emit_2op(b, D3D10_SB_OPCODE_FTOI, 0,
                         dT, dR, dM,
                         D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                pred_end(c, &ps);
            } else {
                emit_alu_2(c, D3D10_SB_OPCODE_MOV, &d, hasPred, &pred, &s0);
            }
            break;
        }
        case D3DSIO_MOVA: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT rt = c->nextScratch++;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0Mod;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ROUND_NE, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, dM);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
            sm4_end_ins(b, p);
            emit_2op(b, D3D10_SB_OPCODE_FTOI, 0,
                     dT, dR, dM,
                     D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_ADD: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            emit_alu_3(c, D3D10_SB_OPCODE_ADD, &d, hasPred, &pred, &s0, &s1);
            break;
        }
        case D3DSIO_SUB: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            /* sub = add s0, -s1 */
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0Mod, s1T, s1R, s1S, s1Mod;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1Mod);
            /* flip sign of s1Mod */
            if (s1Mod == D3D10_SB_OPERAND_MODIFIER_NONE) s1Mod = D3D10_SB_OPERAND_MODIFIER_NEG;
            else if (s1Mod == D3D10_SB_OPERAND_MODIFIER_NEG) s1Mod = D3D10_SB_OPERAND_MODIFIER_NONE;
            else if (s1Mod == D3D10_SB_OPERAND_MODIFIER_ABS) s1Mod = D3D10_SB_OPERAND_MODIFIER_ABSNEG;
            else if (s1Mod == D3D10_SB_OPERAND_MODIFIER_ABSNEG) s1Mod = D3D10_SB_OPERAND_MODIFIER_ABS;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1Mod);
            sm4_end_ins(b, p);
            apply_dst_shift(c, &d, dT, dR, dM);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_MUL: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            emit_alu_3(c, D3D10_SB_OPCODE_MUL, &d, hasPred, &pred, &s0, &s1);
            break;
        }
        case D3DSIO_MIN: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            emit_alu_3(c, D3D10_SB_OPCODE_MIN, &d, hasPred, &pred, &s0, &s1);
            break;
        }
        case D3DSIO_MAX: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            emit_alu_3(c, D3D10_SB_OPCODE_MAX, &d, hasPred, &pred, &s0, &s1);
            break;
        }
        case D3DSIO_SLT: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT rt = c->nextScratch++;
            UINT s0T, s0R, s0S, s0Mod, s1T, s1R, s1S, s1Mod;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1Mod);
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_LT, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1Mod);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_AND, 0);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_op_imm4f(b, 1.0f, 1.0f, 1.0f, 1.0f);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_SGE: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT rt = c->nextScratch++;
            UINT s0T, s0R, s0S, s0Mod, s1T, s1R, s1S, s1Mod;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1Mod);
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_GE, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1Mod);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_AND, 0);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_op_imm4f(b, 1.0f, 1.0f, 1.0f, 1.0f);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_DP3: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            emit_alu_3(c, D3D10_SB_OPCODE_DP3, &d, hasPred, &pred, &s0, &s1);
            break;
        }
        case D3DSIO_DP4: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            emit_alu_3(c, D3D10_SB_OPCODE_DP4, &d, hasPred, &pred, &s0, &s1);
            break;
        }
        case D3DSIO_DP2ADD: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s2)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M, s2T, s2R, s2S, s2M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            emit_src_with_mod(c, &s2, &s2T, &s2R, &s2S, &s2M);
            UINT rt = c->nextScratch++;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP2, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1M);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XXXX);
            sm4_op_src_mod(b, s2T, s2R, s2S, s2M);
            sm4_end_ins(b, p);
            apply_dst_shift(c, &d, dT, dR, dM);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_MAD: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s2)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M, s2T, s2R, s2S, s2M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            emit_src_with_mod(c, &s2, &s2T, &s2R, &s2S, &s2M);
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1M);
            sm4_op_src_mod(b, s2T, s2R, s2S, s2M);
            sm4_end_ins(b, p);
            apply_dst_shift(c, &d, dT, dR, dM);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_LRP: {
            /* lrp d, s0, s1, s2 -> d = s2 + s0*(s1 - s2) */

            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s2)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M, s2T, s2R, s2S, s2M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            emit_src_with_mod(c, &s2, &s2T, &s2R, &s2S, &s2M);
            UINT rt = c->nextScratch++;
            UINT s2Neg = D3D10_SB_OPERAND_MODIFIER_NEG;
            if (s2M == D3D10_SB_OPERAND_MODIFIER_NEG) s2Neg = D3D10_SB_OPERAND_MODIFIER_NONE;
            else if (s2M == D3D10_SB_OPERAND_MODIFIER_ABS) s2Neg = D3D10_SB_OPERAND_MODIFIER_ABSNEG;
            else if (s2M == D3D10_SB_OPERAND_MODIFIER_ABSNEG) s2Neg = D3D10_SB_OPERAND_MODIFIER_ABS;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1M);
            sm4_op_src_mod(b, s2T, s2R, s2S, s2Neg);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_op_src_mod(b, s2T, s2R, s2S, s2M);
            sm4_end_ins(b, p);
            apply_dst_shift(c, &d, dT, dR, dM);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_CMP: {
            /* cmp d, s0, s1, s2 -> d = (s0 >= 0) ? s1 : s2 */

            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s2)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M, s2T, s2R, s2S, s2M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            emit_src_with_mod(c, &s2, &s2T, &s2R, &s2S, &s2M);
            UINT rt = c->nextScratch++;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_GE, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOVC, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1M);
            sm4_op_src_mod(b, s2T, s2R, s2S, s2M);
            sm4_end_ins(b, p);
            apply_dst_shift(c, &d, dT, dR, dM);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_CND: {
            /* cnd d, s0, s1, s2 -> d = (s0 > 0.5) ? s1 : s2 */

            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s2)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M, s2T, s2R, s2S, s2M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            emit_src_with_mod(c, &s2, &s2T, &s2R, &s2S, &s2M);
            UINT rt = c->nextScratch++;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_LT, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_imm4f(b, 0.5f, 0.5f, 0.5f, 0.5f);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOVC, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1M);
            sm4_op_src_mod(b, s2T, s2R, s2S, s2M);
            sm4_end_ins(b, p);
            apply_dst_shift(c, &d, dT, dR, dM);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_RCP: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0Mod;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            UINT rz = c->nextScratch++;
            UINT rt = c->nextScratch++;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_EQ, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rz, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOVC, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rz, SM4_SWIZ_XYZW);
            sm4_op_imm4f(b, 1e-30f, 1e-30f, 1e-30f, 1e-30f);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_DIV, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_imm4f(b, 1.0f, 1.0f, 1.0f, 1.0f);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_RSQ: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0Mod;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            /* D3D9 RSQ always takes |s0|; clamp away from 0 to avoid +Inf/NaN */
            UINT rt = c->nextScratch++;
            UINT absMod = D3D10_SB_OPERAND_MODIFIER_ABS;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAX, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, absMod);
            sm4_op_imm4f(b, 1e-30f, 1e-30f, 1e-30f, 1e-30f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_RSQ, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_EXP:
        case D3DSIO_EXPP: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (op == D3DSIO_EXPP && !c->isPS && verMajor < 2) {
                /* vs_1_1 expp dst, src:
                 *   dst.x = 2^floor(v)
                 *   dst.y = v - floor(v) (frac)
                 *   dst.z = 2^v
                 *   dst.w = 1.0 */
                UINT dT, dR, dM, dFl;

                UINT s0T, s0R, s0S, s0Mod;
                UINT rIn = c->nextScratch++;
                UINT rt  = c->nextScratch++;
                UINT p;
                resolve_dst(c, &d, &dT, &dR, &dM, &dFl);
                pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
                emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
                p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rIn, 0x1u);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
                sm4_end_ins(b, p);
                if (dM & 0x1u) {
                    p = sm4_begin_ins(b, D3D10_SB_OPCODE_ROUND_NI, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x1u);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rIn, SM4_SWIZ_XXXX);
                    sm4_end_ins(b, p);
                    p = sm4_begin_ins(b, D3D10_SB_OPCODE_EXP, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x1u);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XXXX);
                    sm4_end_ins(b, p);
                }
                if (dM & 0x2u) {
                    p = sm4_begin_ins(b, D3D10_SB_OPCODE_FRC, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x2u);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rIn, SM4_SWIZ_XXXX);
                    sm4_end_ins(b, p);
                }
                if (dM & 0x4u) {
                    p = sm4_begin_ins(b, D3D10_SB_OPCODE_EXP, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x4u);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rIn, SM4_SWIZ_XXXX);
                    sm4_end_ins(b, p);
                }
                if (dM & 0x8u) {
                    emit_mov_imm4(b, rt, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
                }
                emit_2op(b, D3D10_SB_OPCODE_MOV, dFl, dT, dR, dM,
                         D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                apply_dst_shift(c, &d, dT, dR, dM);
                pred_end(c, &ps);
            } else {
                emit_alu_2(c, D3D10_SB_OPCODE_EXP, &d, hasPred, &pred, &s0);
            }
            break;
        }
        case D3DSIO_LOG:
        case D3DSIO_LOGP: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0Mod;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            UINT rt = c->nextScratch++;
            UINT absMod = D3D10_SB_OPERAND_MODIFIER_ABS;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAX, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, absMod);
            sm4_op_imm4f(b, 1e-30f, 1e-30f, 1e-30f, 1e-30f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_LOG, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_FRC: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            emit_alu_2(c, D3D10_SB_OPCODE_FRC, &d, hasPred, &pred, &s0);
            break;
        }
        case D3DSIO_ABS: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0Mod;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src_mod(b, s0T, s0R, s0S, D3D10_SB_OPERAND_MODIFIER_ABS);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_POW: {
            /* pow(s0, s1) = exp(s1 * log(abs(s0))) with s0==0 -> 0 */

            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            UINT rt = c->nextScratch++;
            UINT rz = c->nextScratch++;
            UINT absMod = D3D10_SB_OPERAND_MODIFIER_ABS;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_LOG, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, absMod);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1M);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_EXP, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_EQ, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rz, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOVC, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rz, SM4_SWIZ_XYZW);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_CRS: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            UINT rt0 = c->nextScratch++;
            UINT rt1 = c->nextScratch++;
            UINT a0 = (s0S == SM4_SWIZ_XYZW) ? 0u : s0.swiz[0];
            UINT a1 = (s0S == SM4_SWIZ_XYZW) ? 1u : s0.swiz[1];
            UINT a2 = (s0S == SM4_SWIZ_XYZW) ? 2u : s0.swiz[2];
            UINT a3 = (s0S == SM4_SWIZ_XYZW) ? 3u : s0.swiz[3];
            UINT b0 = (s1S == SM4_SWIZ_XYZW) ? 0u : s1.swiz[0];
            UINT b1 = (s1S == SM4_SWIZ_XYZW) ? 1u : s1.swiz[1];
            UINT b2 = (s1S == SM4_SWIZ_XYZW) ? 2u : s1.swiz[2];
            UINT b3 = (s1S == SM4_SWIZ_XYZW) ? 3u : s1.swiz[3];
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt0, 0x7u);
            sm4_op_src_mod(b, s0T, s0R, SM4_SWIZ(a1, a2, a0, a3), s0M);
            sm4_op_src_mod(b, s1T, s1R, SM4_SWIZ(b2, b0, b1, b3), s1M);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt1, 0x7u);
            sm4_op_src_mod(b, s0T, s0R, SM4_SWIZ(a2, a0, a1, a3), s0M);
            sm4_op_src_mod(b, s1T, s1R, SM4_SWIZ(b1, b2, b0, b3), s1M);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, dFl);
            emit_dst_operand(b, dT, dR, dM & 0x7u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt0, SM4_SWIZ_XYZW);
            sm4_op_src_mod(b, D3D10_SB_OPERAND_TYPE_TEMP, rt1, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_NRM: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            UINT rt = c->nextScratch++;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x1u);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAX, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x1u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XXXX);
            sm4_op_imm4f(b, 1e-30f, 1e-30f, 1e-30f, 1e-30f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_RSQ, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x1u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XXXX);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XXXX);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_SINCOS: {
            /* D3D9 sincos dst, src0 [, src1, src2]: dst.x = cos(src0), dst.y = sin(src0)!
             * SM4 sincos sinDst, cosDst, src: sinDst FIRST, cosDst SECOND! */

            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (pIdx < idx + len && !d9_decode_src(tok, &pIdx, idx + len, verMajor, &dummy)) return FALSE;
            if (pIdx < idx + len && !d9_decode_src(tok, &pIdx, idx + len, verMajor, &dummy)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            UINT rSin = c->nextScratch++;
            UINT rCos = c->nextScratch++;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_SINCOS, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rSin, 0x1u);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rCos, 0x1u);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_end_ins(b, p);
            if (dM & 0x1u) {
                emit_2op(b, D3D10_SB_OPCODE_MOV, dFl, dT, dR, 0x1u,
                         D3D10_SB_OPERAND_TYPE_TEMP, rCos, SM4_SWIZ_XXXX);
            }
            if (dM & 0x2u) {
                emit_2op(b, D3D10_SB_OPCODE_MOV, dFl, dT, dR, 0x2u,
                         D3D10_SB_OPERAND_TYPE_TEMP, rSin, SM4_SWIZ_XXXX);
            }
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_LIT: {
            /* dst.x = 1, dst.y = max(0, src.x), dst.z = (src.x>0 && src.y>0) ? pow(src.y, clamp(src.w,-128,128)) : 0, dst.w = 1 */

            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            UINT rt = c->nextScratch++;
            UINT rCond = c->nextScratch++;
            UINT rPow = c->nextScratch++;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_end_ins(b, p);
            /* Clamp power .w to [-128, 128] */
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAX, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x8u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_WWWW);
            sm4_op_imm4f(b, -128.0f, -128.0f, -128.0f, -128.0f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MIN, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x8u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_WWWW);
            sm4_op_imm4f(b, 128.0f, 128.0f, 128.0f, 128.0f);
            sm4_end_ins(b, p);
            /* rPow.z = exp(rt.w * log(max(rt.y, 1e-8))) */
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAX, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, 0x4u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_YYYY);
            sm4_op_imm4f(b, 1e-8f, 1e-8f, 1e-8f, 1e-8f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_LOG, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, 0x4u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, SM4_SWIZ_ZZZZ);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, 0x4u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, SM4_SWIZ_ZZZZ);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_WWWW);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_EXP, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, 0x4u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, SM4_SWIZ_ZZZZ);
            sm4_end_ins(b, p);
            /* rCond.x = (rt.x > 0), rCond.y = (rt.y > 0) */
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_LT, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rCond, 0x3u);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_AND, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rCond, 0x1u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rCond, SM4_SWIZ_XXXX);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rCond, SM4_SWIZ_YYYY);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOVC, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, 0x4u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rCond, SM4_SWIZ_XXXX);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, SM4_SWIZ_ZZZZ);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_end_ins(b, p);
            /* rPow.y = max(0, rt.x), .xw = 1 */
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAX, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rPow, 0x2u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XXXX);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_end_ins(b, p);
            emit_mov_imm4(b, rPow, 0x9u, 1.0f, 0.0f, 0.0f, 1.0f);
            emit_2op(b, D3D10_SB_OPCODE_MOV, dFl, dT, dR, dM,
                     D3D10_SB_OPERAND_TYPE_TEMP, rPow, SM4_SWIZ_XYZW);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_DST: {
            /* d.x=1, d.y=s0.y*s1.y, d.z=s0.z, d.w=s1.w */

            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            UINT rt = c->nextScratch++;
            emit_mov_imm4(b, rt, 0x1u, 1.0f, 1.0f, 1.0f, 1.0f);
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x2u);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1M);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x4u);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x8u);
            sm4_op_src_mod(b, s1T, s1R, s1S, s1M);
            sm4_end_ins(b, p);
            emit_2op(b, D3D10_SB_OPCODE_MOV, dFl, dT, dR, dM,
                     D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_SGN: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (pIdx < idx + len && !d9_decode_src(tok, &pIdx, idx + len, verMajor, &dummy)) return FALSE;
            if (pIdx < idx + len && !d9_decode_src(tok, &pIdx, idx + len, verMajor, &dummy)) return FALSE;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            UINT rGt = c->nextScratch++;
            UINT rLt = c->nextScratch++;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_LT, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rGt, 0xFu);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_LT, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rLt, 0xFu);
            sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_AND, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rGt, 0xFu);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rGt, SM4_SWIZ_XYZW);
            sm4_op_imm4f(b, 1.0f, 1.0f, 1.0f, 1.0f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_AND, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rLt, 0xFu);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rLt, SM4_SWIZ_XYZW);
            sm4_op_imm4f(b, -1.0f, -1.0f, -1.0f, -1.0f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, dFl);
            emit_dst_operand(b, dT, dR, dM);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rGt, SM4_SWIZ_XYZW);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rLt, SM4_SWIZ_XYZW);
            sm4_end_ins(b, p);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_M4x4:
        case D3DSIO_M4x3:
        case D3DSIO_M3x4:
        case D3DSIO_M3x3:
        case D3DSIO_M3x2: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT rows = d9_matrix_rows(op);
            UINT dpOp = (op == D3DSIO_M4x4 || op == D3DSIO_M4x3)
                            ? D3D10_SB_OPCODE_DP4 : D3D10_SB_OPCODE_DP3;
            UINT dT, dR, dM, dFl;
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            UINT s0T, s0R, s0S, s0M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            UINT rt = c->nextScratch++;
            UINT rowScratchBase = c->nextScratch;
            for (UINT r = 0; r < rows; ++r) {
                c->nextScratch = rowScratchBase;
                TR9_D9_SRC rowSrc = s1;
                rowSrc.reg += r;
                UINT rT, rR, rS, rM;
                emit_src_with_mod(c, &rowSrc, &rT, &rR, &rS, &rM);
                UINT p = sm4_begin_ins(b, dpOp, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 1u << r);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0M);
                sm4_op_src_mod(b, rT, rR, rS, rM);
                sm4_end_ins(b, p);
            }
            emit_2op(b, D3D10_SB_OPCODE_MOV, dFl, dT, dR, dM & ((1u << rows) - 1u),
                     D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_DSX: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            emit_alu_2(c, D3D10_SB_OPCODE_DERIV_RTX, &d, hasPred, &pred, &s0);
            break;
        }
        case D3DSIO_DSY: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            emit_alu_2(c, D3D10_SB_OPCODE_DERIV_RTY, &d, hasPred, &pred, &s0);
            break;
        }
        case D3DSIO_TEX: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (verMajor < 2 && c->sh->verMinor < 4) {
                memset(&coord, 0, sizeof(coord));
                coord.regType = D3DSPR_TEXTURE;
                coord.reg     = d.reg;
                coord.swiz[0] = 0; coord.swiz[1] = 1; coord.swiz[2] = 2; coord.swiz[3] = 3;
                emit_sample(c, D3DSIO_TEX, &d, hasPred, &pred, &coord, d.reg & 15u, NULL, NULL);
            } else if (verMajor < 2) {
                if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &coord)) return FALSE;
                emit_sample(c, D3DSIO_TEX, &d, hasPred, &pred, &coord, d.reg & 15u, NULL, NULL);
            } else {

                if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &coord)) return FALSE;
                if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &samp)) return FALSE;
                UINT texOp = D3DSIO_TEX;
                UINT ctrl = (opTok & D3DSI_TEXLD_PROJECT) ? 1u
                          : ((opTok & D3DSI_TEXLD_BIAS) ? 2u : 0u);
                if (ctrl == 1u) texOp = 0x1001u;
                else if (ctrl == 2u) texOp = 0x1002u;
                emit_sample(c, texOp, &d, hasPred, &pred, &coord, samp.reg & 15u, NULL, NULL);
            }
            break;
        }
        case D3DSIO_TEXCOORD: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (verMajor < 2 && c->sh->verMinor < 4) {
                /* PS 1.1-1.3 texcoord: saturate to [0,1] */
                UINT dT, dR, dM, dFl;
                resolve_dst(c, &d, &dT, &dR, &dM, &dFl);

                pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
                emit_2op(b, D3D10_SB_OPCODE_MOV, D3D10_SB_INSTRUCTION_SATURATE_MASK,
                         dT, dR, dM,
                         D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (d.reg & 7u), SM4_SWIZ_XYZW);
                pred_end(c, &ps);
            } else {

                if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
                emit_alu_2(c, D3D10_SB_OPCODE_MOV, &d, hasPred, &pred, &s0);
            }
            break;
        }
#ifdef VAG_KERNEL_TRITON
        case D3DSIO_TEXBEM:
        case D3DSIO_TEXBEML: {

            if (!c->isPS || verMajor != 1 || c->sh->verMinor >= 4 || len != 3u)
                break;
            if (!d9_decode_dst(tok, &pIdx, idx + len, verMajor, &d)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &src)) return FALSE;
            if (d.regType == D3DSPR_TEXTURE && d.reg < 4u &&
                src.regType == D3DSPR_TEXTURE && src.reg < d.reg)
                emit_ps1_bump_sample(c, &d, &src, op == D3DSIO_TEXBEML);
            break;
        }
#endif
        case D3DSIO_TEXM3x2PAD:
        case D3DSIO_TEXM3x3PAD: {

            UINT s0T, s0R, s0S, s0Mod;
            UINT rowMask = (c->texmRow == 0u) ? 0x1u : 0x2u;
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            {
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, rowMask);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (d.reg & 7u), SM4_SWIZ_XYZW);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
                sm4_end_ins(b, p);
            }
            if (c->texmRow < 2u) c->texmRowReg[c->texmRow] = d.reg & 7u;
            c->texmRow++;
            break;
        }
        case D3DSIO_TEXM3x2TEX: {

            UINT s0T, s0R, s0S, s0Mod;
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            {
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, 0x2u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (d.reg & 7u), SM4_SWIZ_XYZW);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
                sm4_end_ins(b, p);
            }
            emit_mov_imm4(b, c->rTexM3x3, 0xCu, 0.0f, 0.0f, 0.0f, 0.0f);
            emit_sample_temp(c, &d, hasPred, &pred, c->rTexM3x3, d.reg & 15u);
            c->texmRow = 0u;
            break;
        }
        case D3DSIO_TEXM3x3TEX: {

            UINT s0T, s0R, s0S, s0Mod;
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            {
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, 0x4u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (d.reg & 7u), SM4_SWIZ_XYZW);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
                sm4_end_ins(b, p);
            }
            emit_mov_imm4(b, c->rTexM3x3, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
            emit_sample_temp(c, &d, hasPred, &pred, c->rTexM3x3, d.reg & 15u);
            c->texmRow = 0u;
            break;
        }
        case D3DSIO_TEXM3x3: {

            UINT s0T, s0R, s0S, s0Mod, dT, dR, dM, dFl;

            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            {
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, 0x4u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (d.reg & 7u), SM4_SWIZ_XYZW);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
                sm4_end_ins(b, p);
            }
            emit_mov_imm4(b, c->rTexM3x3, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);
            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            emit_2op(b, D3D10_SB_OPCODE_MOV, dFl, dT, dR, dM,
                     D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, SM4_SWIZ_XYZW);
            pred_end(c, &ps);
            c->texmRow = 0u;
            break;
        }
        case D3DSIO_TEXM3x3SPEC:
        case D3DSIO_TEXM3x3VSPEC: {

            UINT s0T, s0R, s0S, s0Mod;
            UINT rE = c->nextScratch++;
            UINT rDot = c->nextScratch++;
            UINT rRefl = c->nextScratch++;
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (op == D3DSIO_TEXM3x3SPEC)
                if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            {
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, 0x4u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (d.reg & 7u), SM4_SWIZ_XYZW);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
                sm4_end_ins(b, p);
            }
            if (op == D3DSIO_TEXM3x3SPEC) {
                UINT s1T, s1R, s1S, s1Mod;
                emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1Mod);
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rE, 0x7u);
                sm4_op_src_mod(b, s1T, s1R, s1S, s1Mod);
                sm4_end_ins(b, p);
            } else {
                emit_2op(b, D3D10_SB_OPCODE_MOV, 0,
                         D3D10_SB_OPERAND_TYPE_TEMP, rE, 0x1u,
                         D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (c->texmRowReg[0] & 7u), SM4_SWIZ_WWWW);
                emit_2op(b, D3D10_SB_OPCODE_MOV, 0,
                         D3D10_SB_OPERAND_TYPE_TEMP, rE, 0x2u,
                         D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (c->texmRowReg[1] & 7u), SM4_SWIZ_WWWW);
                emit_2op(b, D3D10_SB_OPCODE_MOV, 0,
                         D3D10_SB_OPERAND_TYPE_TEMP, rE, 0x4u,
                         D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (d.reg & 7u), SM4_SWIZ_WWWW);
            }
            {
                /* R = 2 * (dot(N,E) / dot(N,N)) * N - E */
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDot, 0x1u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, SM4_SWIZ_XYZW);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rE, SM4_SWIZ_XYZW);
                sm4_end_ins(b, p);
                p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDot, 0x2u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, SM4_SWIZ_XYZW);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, SM4_SWIZ_XYZW);
                sm4_end_ins(b, p);
                p = sm4_begin_ins(b, D3D10_SB_OPCODE_DIV, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDot, 0x4u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDot, SM4_SWIZ_XXXX);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDot, SM4_SWIZ_YYYY);
                sm4_end_ins(b, p);
                p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDot, 0x4u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDot, SM4_SWIZ_ZZZZ);
                sm4_op_imm4f(b, 2.0f, 2.0f, 2.0f, 2.0f);
                sm4_end_ins(b, p);
                p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rRefl, 0x7u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDot, SM4_SWIZ_ZZZZ);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, SM4_SWIZ_XYZW);
                sm4_op_src_mod(b, D3D10_SB_OPERAND_TYPE_TEMP, rE, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
                sm4_end_ins(b, p);
                emit_mov_imm4(b, rRefl, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
            }
            emit_sample_temp(c, &d, hasPred, &pred, rRefl, d.reg & 15u);
            c->texmRow = 0u;
            break;
        }
        case D3DSIO_TEXDP3: {

            UINT s0T, s0R, s0S, s0Mod, dT, dR, dM, dFl;

            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            resolve_dst(c, &d, &dT, &dR, &dM, &dFl);
            pred_begin(c, hasPred, &pred, &dT, &dR, dM, &ps);
            {
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, dFl | D3D10_SB_INSTRUCTION_SATURATE_MASK);
                emit_dst_operand(b, dT, dR, dM);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (d.reg & 7u), SM4_SWIZ_XYZW);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
                sm4_end_ins(b, p);
            }
            pred_end(c, &ps);
            break;
        }
        case D3DSIO_TEXDP3TEX: {

            UINT s0T, s0R, s0S, s0Mod;
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0Mod);
            {
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP3, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rTexM3x3, 0x1u);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + (d.reg & 7u), SM4_SWIZ_XYZW);
                sm4_op_src_mod(b, s0T, s0R, s0S, s0Mod);
                sm4_end_ins(b, p);
            }
            emit_mov_imm4(b, c->rTexM3x3, 0xEu, 0.0f, 0.0f, 0.0f, 0.0f);
            emit_sample_temp(c, &d, hasPred, &pred, c->rTexM3x3, d.reg & 15u);
            break;
        }
        case D3DSIO_TEXLDL: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &coord)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &samp)) return FALSE;
            emit_sample(c, D3DSIO_TEXLDL, &d, hasPred, &pred, &coord, samp.reg & 15u, NULL, NULL);
            break;
        }
        case D3DSIO_TEXLDD: {
            if (!d9_decode_dst_pred(tok, &pIdx, idx + len, verMajor, opTok, &d, &pred, &hasPred)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &coord)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &samp)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &ddx)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &ddy)) return FALSE;
            emit_sample(c, D3DSIO_TEXLDD, &d, hasPred, &pred, &coord, samp.reg & 15u, &ddx, &ddy);
            break;
        }
        case D3DSIO_TEXKILL: {
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT sT, sR, sS, sM;
            emit_src_with_mod(c, &s0, &sT, &sR, &sS, &sM);
            UINT rt = c->nextScratch++;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_LT, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
            sm4_op_src_mod(b, sT, sR, sS, sM);
            sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_OR, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x1u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XXXX);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_YYYY);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_OR, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x1u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XXXX);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_ZZZZ);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_DISCARD,
                             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO));
            sm4_op_src_select1(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0u, D3D10_SB_OPERAND_MODIFIER_NONE);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_IF: {
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT sT, sR, sS, sM;
            emit_src_with_mod(c, &s0, &sT, &sR, &sS, &sM);
            UINT comp = (sS == SM4_SWIZ_XYZW) ? 0u : s0.swiz[0];
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_IF,
                             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO));
            sm4_op_src_select1(b, sT, sR, comp, sM);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_IFC: {
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            UINT rt = c->nextScratch++;
            UINT cmp = (opTok & D3DSP_OPCODESPECIFICCONTROL_MASK) >> D3DSP_OPCODESPECIFICCONTROL_SHIFT;
            emit_cmp_to_temp(c, cmp, rt, s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M);
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_IF,
                             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO));
            sm4_op_src_select1(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0u, D3D10_SB_OPERAND_MODIFIER_NONE);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_ELSE: {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ELSE, 0);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_ENDIF: {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ENDIF, 0);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_BREAK: {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_BREAK, 0);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_BREAKC: {
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            UINT rt = c->nextScratch++;
            UINT cmp = (opTok & D3DSP_OPCODESPECIFICCONTROL_MASK) >> D3DSP_OPCODESPECIFICCONTROL_SHIFT;
            emit_cmp_to_temp(c, cmp, rt, s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M);
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_BREAKC,
                             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO));
            sm4_op_src_select1(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0u, D3D10_SB_OPERAND_MODIFIER_NONE);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_REP: {
            /* rep iN -> rAL.y = count; loop; breakc_z rAL.y */

            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT sT, sR, sS, sM;
            emit_src_with_mod(c, &s0, &sT, &sR, &sS, &sM);
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, 0x2u);
            sm4_op_src(b, sT, sR, SM4_SWIZ_XXXX);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_LOOP, 0);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_BREAKC,
                             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_ZERO));
            sm4_op_src_select1(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, 1u, D3D10_SB_OPERAND_MODIFIER_NONE);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_IADD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, 0x2u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, SM4_SWIZ_YYYY);
            sm4_op_imm4(b, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_ENDREP: {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ENDLOOP, 0);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_LOOP: {
            /* loop aL, iN: iN.x = count, iN.y = init, iN.z = step */

            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT sT, sR, sS, sM;
            emit_src_with_mod(c, &s1, &sT, &sR, &sS, &sM);
            /* rAL.x = init (.y), rAL.y = remaining (.x), rAL.z = step (.z) */
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, 0x7u);
            sm4_op_src(b, sT, sR, SM4_SWIZ(1, 0, 2, 3));
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_LOOP, 0);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_BREAKC,
                             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_ZERO));
            sm4_op_src_select1(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, 1u, D3D10_SB_OPERAND_MODIFIER_NONE);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_ENDLOOP: {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_IADD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, 0x1u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, SM4_SWIZ_XXXX);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, SM4_SWIZ_ZZZZ);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_IADD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, 0x2u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rAL, SM4_SWIZ_YYYY);
            sm4_op_imm4(b, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_ENDLOOP, 0);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_SETP: {
            if (!d9_decode_dst(tok, &pIdx, idx + len, verMajor, &d)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s1)) return FALSE;
            UINT s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M;
            emit_src_with_mod(c, &s0, &s0T, &s0R, &s0S, &s0M);
            emit_src_with_mod(c, &s1, &s1T, &s1R, &s1S, &s1M);
            UINT cmp = (opTok & D3DSP_OPCODESPECIFICCONTROL_MASK) >> D3DSP_OPCODESPECIFICCONTROL_SHIFT;
            emit_cmp_to_temp_mask(c, cmp, c->rP0, d.mask, s0T, s0R, s0S, s0M, s1T, s1R, s1S, s1M);
            break;
        }
        case D3DSIO_BREAKP: {
            if (!d9_decode_src(tok, &pIdx, idx + len, verMajor, &s0)) return FALSE;
            UINT test = (s0.mod == D3DSPSM_NOT) ? D3D10_SB_INSTRUCTION_TEST_ZERO : D3D10_SB_INSTRUCTION_TEST_NONZERO;
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_BREAKC,
                             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(test));
            sm4_op_src_select1(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rP0, s0.swiz[0], D3D10_SB_OPERAND_MODIFIER_NONE);
            sm4_end_ins(b, p);
            break;
        }
        case D3DSIO_RET:
            /* Wait to emit final epilogue before main ret, or if inside subroutine emit ret */
            break;
        default: {
            static UINT s_unhandledOpLog = 0;
            if (++s_unhandledOpLog <= 32)
                TR9_LOG("unhandled D3D9 op=0x%x isPS=%d v%u.%u", op, c->isPS, verMajor, c->sh->verMinor);
            break;
        }
        }
        idx += len;
    }

    /* Epilogue */
    if (!c->isPS) {
        if (c->vsKey && c->vsKey->halfPixelOffset && !c->vsKey->hasPosT) {
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 0x3u);
            sm4_op_cb(b, 2, 0u, SM4_SWIZ_XYZW);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rPos, SM4_SWIZ_WWWW);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rPos, SM4_SWIZ_XYZW);
            sm4_end_ins(b, p);
            emit_2op(b, D3D10_SB_OPCODE_MOV, 0,
                     D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 0xCu,
                     D3D10_SB_OPERAND_TYPE_TEMP, c->rPos, SM4_SWIZ_XYZW);
        } else {
            emit_2op(b, D3D10_SB_OPCODE_MOV, 0,
                     D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 0xFu,
                     D3D10_SB_OPERAND_TYPE_TEMP, c->rPos, SM4_SWIZ_XYZW);
        }
        if (c->wroteFogOut) {
            emit_2op(b, D3D10_SB_OPCODE_MOV, D3D10_SB_INSTRUCTION_SATURATE_MASK,
                     D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_FOG_PSIZE, 0x1u,
                     D3D10_SB_OPERAND_TYPE_TEMP, c->rFogOut, SM4_SWIZ_XXXX);
        }
        for (UINT ai = 0; ai < 2u; ++ai) {
            if (c->wroteAttrOut[ai]) {
                UINT slot = (ai == 0u) ? TR9_LINK_COLOR0 : TR9_LINK_COLOR1;
                emit_2op(b, D3D10_SB_OPCODE_MOV, D3D10_SB_INSTRUCTION_SATURATE_MASK,
                         D3D10_SB_OPERAND_TYPE_OUTPUT, slot, 0xFu,
                         D3D10_SB_OPERAND_TYPE_TEMP, c->rAttrOut[ai], SM4_SWIZ_XYZW);
            }
        }
        if (c->vsKey && c->vsKey->clipPlaneMask) {
            for (UINT cp = 0; cp < 6; ++cp) {
                if (!(c->vsKey->clipPlaneMask & (1u << cp))) continue;
                UINT outReg  = (cp < 4) ? TR9_LINK_CLIP0 : TR9_LINK_CLIP1;
                UINT outMask = 1u << (cp & 3u);
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DP4, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_OUTPUT, outReg, outMask);
                sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rPos, SM4_SWIZ_XYZW);
                sm4_op_cb(b, 2, 1u + cp, SM4_SWIZ_XYZW);
                sm4_end_ins(b, p);
            }
        }
    } else {
        /* PS 1.x uses r0 as color output */
        if (verMajor < 2) {
            emit_2op(b, D3D10_SB_OPCODE_MOV, 0,
                     D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[0], 0xFu,
                     D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        }
        /* Fog on oC0.rgb */
        if (c->psKey && c->psKey->fogMode != 0) {
            UINT rt = TR9_SCRATCH_BASE;
            UINT rFog = TR9_SCRATCH_BASE + 1u;
            /* Clamp fog factor from v11.x to [0, 1] */
            UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, D3D10_SB_INSTRUCTION_SATURATE_MASK);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rFog, 0x1u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_FOG_PSIZE, SM4_SWIZ_XXXX);
            sm4_end_ins(b, p);
            /* rgb = fogColor + fogFactor * (rgb - fogColor) */
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[0], SM4_SWIZ_XYZW);
            sm4_op_cb_mod(b, 2, 1u, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
            sm4_end_ins(b, p);
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[0], 0x7u);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rFog, SM4_SWIZ_XXXX);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
            sm4_op_cb(b, 2, 1u, SM4_SWIZ_XYZW);
            sm4_end_ins(b, p);
        }
        /* Alpha test on oC0.w */
        if (c->psKey && c->psKey->alphaFunc != 0 && c->psKey->alphaFunc != D3DCMP_ALWAYS) {
            UINT rt = TR9_SCRATCH_BASE;
            if (c->psKey->alphaFunc == D3DCMP_NEVER) {
                UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DISCARD,
                                 ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO));
                sm4_op_imm1(b, 1u);
                sm4_end_ins(b, p);
            } else {
                /* Discard when test FAILS (so pass -> 0, fail -> nonzero) */
                UINT cmpOp = D3D10_SB_OPCODE_LT;
                BOOL swap = FALSE;
                UINT testBool = D3D10_SB_INSTRUCTION_TEST_ZERO; /* discard if pass == 0 */
                switch (c->psKey->alphaFunc) {
                case D3DCMP_LESS:         cmpOp = D3D10_SB_OPCODE_LT; break;
                case D3DCMP_EQUAL:        cmpOp = D3D10_SB_OPCODE_EQ; break;
                case D3DCMP_LESSEQUAL:    cmpOp = D3D10_SB_OPCODE_GE; swap = TRUE; break;
                case D3DCMP_GREATER:      cmpOp = D3D10_SB_OPCODE_LT; swap = TRUE; break;
                case D3DCMP_NOTEQUAL:     cmpOp = D3D10_SB_OPCODE_NE; break;
                case D3DCMP_GREATEREQUAL: cmpOp = D3D10_SB_OPCODE_GE; break;
                }
                UINT p = sm4_begin_ins(b, cmpOp, 0);
                sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x1u);
                if (!swap) {
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[0], SM4_SWIZ_WWWW);
                    sm4_op_cb(b, 2, 0u, SM4_SWIZ_XXXX);
                } else {
                    sm4_op_cb(b, 2, 0u, SM4_SWIZ_XXXX);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[0], SM4_SWIZ_WWWW);
                }
                sm4_end_ins(b, p);
                p = sm4_begin_ins(b, D3D10_SB_OPCODE_DISCARD,
                                 ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(testBool));
                sm4_op_src_select1(b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0u, D3D10_SB_OPERAND_MODIFIER_NONE);
                sm4_end_ins(b, p);
            }
        }
        /* Write bound color outputs (sanitize NaN and clamp FP16 RTs to avoid +/-Inf) */
        c->nextScratch = TR9_SCRATCH_BASE;
        {
            UINT rNan = c->nextScratch++;
            for (UINT rt = 0; rt < 4; ++rt) {
                if (c->colorOutMask & (1u << rt)) {
                    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_EQ, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rNan, 0xFu);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[rt], SM4_SWIZ_XYZW);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[rt], SM4_SWIZ_XYZW);
                    sm4_end_ins(b, p);
                    p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOVC, 0);
                    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[rt], 0xFu);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rNan, SM4_SWIZ_XYZW);
                    sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[rt], SM4_SWIZ_XYZW);
                    sm4_op_imm4f(b, 0.0f, 0.0f, 0.0f, 0.0f);
                    sm4_end_ins(b, p);
                    if (c->psKey && (c->psKey->fp16RtMask & (1u << rt))) {
                        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MIN, 0);
                        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[rt], 0xFu);
                        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[rt], SM4_SWIZ_XYZW);
                        sm4_op_imm4f(b, 65504.0f, 65504.0f, 65504.0f, 65504.0f);
                        sm4_end_ins(b, p);
                        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAX, 0);
                        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[rt], 0xFu);
                        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[rt], SM4_SWIZ_XYZW);
                        sm4_op_imm4f(b, -65504.0f, -65504.0f, -65504.0f, -65504.0f);
                        sm4_end_ins(b, p);
                    }
                    emit_2op(b, D3D10_SB_OPCODE_MOV, 0,
                             D3D10_SB_OPERAND_TYPE_OUTPUT, rt, 0xFu,
                             D3D10_SB_OPERAND_TYPE_TEMP, c->rColorOut[rt], SM4_SWIZ_XYZW);
                }
            }
        }
    }

    if (!retEmitted) {
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_RET, 0);
        sm4_end_ins(b, p);
    }
    return TRUE;
}

static void *tr9_compile_d3d9_to_dxbc(const TRITON_SHADER9 *sh,
                                      const TR9_VS_KEY *vsKey,
                                      const TR9_PS_KEY *psKey,
                                      SIZE_T *pcbOut,
                                      UINT *pMaxConstFOut)
{
    TR9_SH_CTX *ctx = (TR9_SH_CTX *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ctx));
    if (!ctx) return NULL;

    ctx->sh    = sh;
    ctx->vsKey = vsKey;
    ctx->psKey = psKey;
    ctx->isPS  = sh->isPS;
    for (UINT i = 0; i < 8; ++i) ctx->rTex1x[i] = 32u + i;
    ctx->rTexM3x3 = 47u;
    ctx->texmRow  = 0u;
    for (UINT i = 0; i < 16; ++i) ctx->rInputUnpack[i] = 32u + i;
    for (UINT i = 0; i < 4; ++i) ctx->rColorOut[i] = 48u + i;
    ctx->rPos    = 52u;
    ctx->rA0     = 53u;
    ctx->rAL     = 54u;
    ctx->rP0     = 55u;
    ctx->rFogOut = 48u; /* VS only */
    ctx->rAttrOut[0] = 49u; /* VS only: oD0 (saturated to [0,1] in epilogue) */
    ctx->rAttrOut[1] = 50u; /* VS only: oD1 (saturated to [0,1] in epilogue) */

    if (!ctx->isPS && vsKey) {
        for (UINT slot = 1; slot < 14; ++slot) {
            if (vsKey->psInMask & (1u << slot))
                ctx->outNeedLink[slot] = TRUE;
        }
    }

    if (!tr9_prescan_shader(ctx)) {
        HeapFree(GetProcessHeap(), 0, ctx);
        return NULL;
    }

    if (!ctx->isPS && vsKey) {
        for (UINT slot = 1; slot < 14; ++slot) {
            if (vsKey->psInMask & (1u << slot))
                ctx->outNeedLink[slot] = TRUE;
        }
    }

    sm4_init(&ctx->code, 1024);
    /* Header placeholder */
    sm4_emit(&ctx->code, 0);
    sm4_emit(&ctx->code, 0);

    sm4_dcl_global_flags(&ctx->code);

    /* Constant buffers */
    if (ctx->usesConstCB) {
        UINT cbSz = ctx->maxConstFUsed ? ctx->maxConstFUsed : 1u;
        sm4_dcl_cb(&ctx->code, 0, cbSz, ctx->usesConstRel);
    }
    if (ctx->usesIntBoolCB) {
        sm4_dcl_cb(&ctx->code, 1, 20u, FALSE);
    }
    if (!ctx->isPS) {
        if ((vsKey && vsKey->halfPixelOffset && !vsKey->hasPosT) ||
            (vsKey && vsKey->clipPlaneMask)) {
            sm4_dcl_cb(&ctx->code, 2, 8u, FALSE);
        }
    } else {
#ifdef VAG_KERNEL_TRITON
        if (ctx->usesBumpTss)
            sm4_dcl_cb(&ctx->code, 2, 8u, FALSE);
        else
#endif
        if (psKey && ((psKey->alphaFunc != 0 && psKey->alphaFunc != D3DCMP_ALWAYS) ||
                      psKey->fogMode != 0)) {
            sm4_dcl_cb(&ctx->code, 2, 2u, FALSE);
        }
    }

    /* Samplers & resources */
    if (ctx->isPS) {
        for (UINT s = 0; s < 16; ++s) {
            if (!(ctx->samplerMask & (1u << s))) continue;
            BOOL isShad = (psKey && (psKey->shadowMask & (1u << s)));
            sm4_dcl_sampler(&ctx->code, s, isShad);
            sm4_dcl_resource(&ctx->code, s, ctx->texTypes[s]);
        }
    } else if (ctx->samplerMask) {
        for (UINT s = 0; s < 4; ++s) {
            if (!(ctx->samplerMask & (1u << s))) continue;
            sm4_dcl_sampler(&ctx->code, s, FALSE);
            sm4_dcl_resource(&ctx->code, s, ctx->texTypes[s]);
        }
    }

    /* Inputs */
    if (!ctx->isPS) {
        for (UINT i = 0; i < 16; ++i) {
            if (ctx->inNeedLink[i]) {
                sm4_dcl_input_vs(&ctx->code, i, 0xFu);
            }
        }
    } else {
        if (ctx->usesVPos)
            sm4_dcl_input_ps_siv(&ctx->code, TR9_LINK_POS, 0xFu,
                                 D3D10_SB_INTERPOLATION_LINEAR, D3D10_SB_NAME_POSITION);
        for (UINT slot = 1; slot < 14; ++slot) {
            if (!ctx->inNeedLink[slot]) continue;
            UINT interp = D3D10_SB_INTERPOLATION_LINEAR;
            if (psKey && psKey->shadeMode == D3DSHADE_FLAT &&
                (slot == TR9_LINK_COLOR0 || slot == TR9_LINK_COLOR1)) {
                interp = D3D10_SB_INTERPOLATION_CONSTANT;
            }
            UINT m = 0xFu;
            sm4_dcl_input_ps(&ctx->code, slot, m, interp);
        }
        /* Emit vFace (reg 16) AFTER slots 1..13 so ISGN registers remain strictly ascending */
        if (ctx->usesVFace)
            sm4_dcl_input_ps_sgv(&ctx->code, TR9_PS_VFACE_REG, 0x1u,
                                 D3D10_SB_NAME_IS_FRONT_FACE);
    }

    /* Outputs */
    if (!ctx->isPS) {
        sm4_dcl_output_siv(&ctx->code, TR9_LINK_POS, 0xFu, D3D10_SB_NAME_POSITION);
        for (UINT slot = 1; slot < 14; ++slot) {
            if (slot == TR9_LINK_FOG_PSIZE && ctx->wroteFogOut) {
                sm4_dcl_output(&ctx->code, slot, 0xFu);
                continue;
            }
            if (!ctx->outNeedLink[slot]) continue;
            sm4_dcl_output(&ctx->code, slot, 0xFu);
        }
        if (vsKey && (vsKey->clipPlaneMask & 0x0Fu))
            sm4_dcl_output_siv(&ctx->code, TR9_LINK_CLIP0, vsKey->clipPlaneMask & 0x0Fu, D3D10_SB_NAME_CLIP_DISTANCE);
        if (vsKey && (vsKey->clipPlaneMask & 0x30u))
            sm4_dcl_output_siv(&ctx->code, TR9_LINK_CLIP1, (vsKey->clipPlaneMask >> 4) & 0x03u, D3D10_SB_NAME_CLIP_DISTANCE);
    } else {
        for (UINT rt = 0; rt < 4; ++rt) {
            if (ctx->colorOutMask & (1u << rt))
                sm4_dcl_output(&ctx->code, rt, 0xFu);
        }
        if (ctx->usesDepthOut)
            sm4_dcl_output_depth(&ctx->code);
    }

    sm4_dcl_temps(&ctx->code, 72u);

    /* Initialize output temps to safe defaults */
    if (!ctx->isPS) {
        emit_mov_imm4(&ctx->code, ctx->rPos, 0xFu, 0.0f, 0.0f, 0.0f, 1.0f);
        emit_mov_imm4(&ctx->code, ctx->rA0, 0xFu, 0.0f, 0.0f, 0.0f, 0.0f);
        emit_mov_imm4(&ctx->code, ctx->rFogOut, 0xFu, 1.0f, 1.0f, 1.0f, 1.0f);
        emit_mov_imm4(&ctx->code, ctx->rAttrOut[0], 0xFu, 1.0f, 1.0f, 1.0f, 1.0f);
        emit_mov_imm4(&ctx->code, ctx->rAttrOut[1], 0xFu, 0.0f, 0.0f, 0.0f, 1.0f);
        for (UINT slot = 1; slot < 14; ++slot) {
            BOOL decl = ctx->outNeedLink[slot] || (slot == TR9_LINK_FOG_PSIZE && ctx->wroteFogOut);
            if (!decl) continue;
            FLOAT defVal = (slot == TR9_LINK_COLOR0 || slot == TR9_LINK_FOG_PSIZE) ? 1.0f : 0.0f;
            UINT p = sm4_begin_ins(&ctx->code, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&ctx->code, D3D10_SB_OPERAND_TYPE_OUTPUT, slot, 0xFu);
            sm4_op_imm4f(&ctx->code, defVal, defVal, defVal, 1.0f);
            sm4_end_ins(&ctx->code, p);
        }
    } else {
        for (UINT rt = 0; rt < 4; ++rt) {
            if (ctx->colorOutMask & (1u << rt))
                emit_mov_imm4(&ctx->code, ctx->rColorOut[rt], 0xFu, 0.0f, 0.0f, 0.0f, 1.0f);
        }
    }

    if (!tr9_emit_body(ctx)) {
        sm4_free(&ctx->code);
        HeapFree(GetProcessHeap(), 0, ctx);
        return NULL;
    }

    if (pMaxConstFOut)
        *pMaxConstFOut = ctx->usesConstCB ? (ctx->maxConstFUsed ? ctx->maxConstFUsed : 1u) : 0u;

    void *dxbc = sm4_finalize_dxbc(&ctx->code, ctx->isPS, pcbOut);
    sm4_free(&ctx->code);
    HeapFree(GetProcessHeap(), 0, ctx);
    return dxbc;
}

#ifndef TR9_XP_STANDALONE
TR9_VS_VARIANT *tr9_shader_get_vs(TRITON_DEVICE9 *dev, TRITON_SHADER9 *sh, const TR9_VS_KEY *key)
{
    if (!dev || !dev->pDev1 || !sh || sh->isPS) return NULL;
    for (UINT i = 0; i < sh->nVsVars; ++i) {
        if (memcmp(&sh->vsVars[i].key, key, sizeof(*key)) == 0)
            return &sh->vsVars[i];
    }
    if (sh->nVsVars >= TR9_SHADER_VAR_CAP) {
        dev->nVsEvict++;
        /* Evict slot 0 */
        if (sh->vsVars[0].pVS) ID3D11VertexShader_Release(sh->vsVars[0].pVS);
        if (sh->vsVars[0].pDxbc) HeapFree(GetProcessHeap(), 0, sh->vsVars[0].pDxbc);
        memmove(&sh->vsVars[0], &sh->vsVars[1], (TR9_SHADER_VAR_CAP - 1) * sizeof(TR9_VS_VARIANT));
        sh->nVsVars = TR9_SHADER_VAR_CAP - 1;
    }

    dev->nVsCompile++;
    SIZE_T cb = 0;
    UINT maxConstF = 0;
    void *dxbc = tr9_compile_d3d9_to_dxbc(sh, key, NULL, &cb, &maxConstF);
    if (!dxbc) return NULL;

    /* Reconcile VS ISGN component types when integer vertex formats are bound */
    {
        BOOL anyNonFloat = FALSE;
        unsigned char compReg[32];
        memset(compReg, 0, sizeof(compReg));
        for (UINT r = 0; r < 16; ++r) {
            UCHAR ct = key->inputCompType[r];
            if (ct != 0) {
                anyNonFloat = TRUE;
                compReg[r] = (ct == 2) ? 2 : 1;
            }
        }
        if (anyNonFloat) {
            SIZE_T cbRecon = 0;
            void *pRecon = tritonReconcileVsInputSig(dxbc, cb, compReg, &cbRecon);
            if (pRecon) {
                HeapFree(GetProcessHeap(), 0, dxbc);
                dxbc = pRecon;
                cb   = cbRecon;
            }
        }
    }

    ID3D11VertexShader *pVS = NULL;
    HRESULT hr = ID3D11Device1_CreateVertexShader(dev->pDev1, dxbc, cb, NULL, &pVS);
    if (FAILED(hr) || !pVS) {
        TR9_LOG("CreateVertexShader failed hr=0x%08x cb=%u", (unsigned)hr, (unsigned)cb);
        HeapFree(GetProcessHeap(), 0, dxbc);
        return NULL;
    }

    TR9_VS_VARIANT *v = &sh->vsVars[sh->nVsVars++];
    v->key   = *key;
    v->pVS   = pVS;
    v->pDxbc = dxbc;
    v->cbDxbc = cb;
    v->inSigHash = tr9_fnv1a(dxbc, cb < 4096 ? cb : 4096) ^ sh->hash ^ tr9_fnv1a(key, sizeof(*key));
    v->maxConstF = maxConstF;
    return v;
}

TR9_PS_VARIANT *tr9_shader_get_ps(TRITON_DEVICE9 *dev, TRITON_SHADER9 *sh, const TR9_PS_KEY *key)
{
    if (!dev || !dev->pDev1 || !sh || !sh->isPS) return NULL;
    for (UINT i = 0; i < sh->nPsVars; ++i) {
        if (memcmp(&sh->psVars[i].key, key, sizeof(*key)) == 0)
            return &sh->psVars[i];
    }
    if (sh->nPsVars >= TR9_SHADER_VAR_CAP) {
        dev->nPsEvict++;
        if (sh->psVars[0].pPS) ID3D11PixelShader_Release(sh->psVars[0].pPS);
        memmove(&sh->psVars[0], &sh->psVars[1], (TR9_SHADER_VAR_CAP - 1) * sizeof(TR9_PS_VARIANT));
        sh->nPsVars = TR9_SHADER_VAR_CAP - 1;
    }

    dev->nPsCompile++;
    SIZE_T cb = 0;
    UINT maxConstF = 0;
    void *dxbc = tr9_compile_d3d9_to_dxbc(sh, NULL, key, &cb, &maxConstF);
    if (!dxbc) return NULL;

    ID3D11PixelShader *pPS = NULL;
    HRESULT hr = ID3D11Device1_CreatePixelShader(dev->pDev1, dxbc, cb, NULL, &pPS);
    HeapFree(GetProcessHeap(), 0, dxbc);
    if (FAILED(hr) || !pPS) {
        TR9_LOG("CreatePixelShader failed hr=0x%08x cb=%u", (unsigned)hr, (unsigned)cb);
        return NULL;
    }

    TR9_PS_VARIANT *v = &sh->psVars[sh->nPsVars++];
    v->key = *key;
    v->pPS = pPS;
    v->maxConstF = maxConstF;
    return v;
}

#endif /* !TR9_XP_STANDALONE */

void *tr9_compile_shader_dxbc_parsed(const TRITON_SHADER9 *sh,
                                     const TR9_VS_KEY *vsKey,
                                     const TR9_PS_KEY *psKey,
                                     SIZE_T *pcbOut,
                                     UINT *pMaxConstFOut)
{
    return tr9_compile_d3d9_to_dxbc(sh, vsKey, psKey, pcbOut, pMaxConstFOut);
}

/* Public entry for offline unit testing */
void *tr9_test_compile_shader_dxbc(const UINT *pD3D9Tokens,
                                   const TR9_VS_KEY *vsKey,
                                   const TR9_PS_KEY *psKey,
                                   SIZE_T *pcbOut)
{
    TRITON_SHADER9 sh;
    memset(&sh, 0, sizeof(sh));
    if (!tr9_shader_parse(&sh, pD3D9Tokens, 0))
        return NULL;
    void *dxbc = tr9_compile_d3d9_to_dxbc(&sh, vsKey, psKey, pcbOut, NULL);
    tr9_shader_free(&sh);
    return dxbc;
}
