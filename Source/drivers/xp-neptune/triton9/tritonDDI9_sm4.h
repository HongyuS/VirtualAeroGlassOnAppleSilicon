/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * SM4.0 (SHDR) binary token emitter and canonical D3D9 VS<->PS linkage helpers
 * shared by tritonDDI9_shader.c and tritonDDI9_ff.c.
 */

#ifndef TRITON_DDI9_SM4_H_INCLUDED
#define TRITON_DDI9_SM4_H_INCLUDED

#include "tritonDDI9.h"
#include <d3d10TokenizedProgramFormat.hpp>

#define SM4_SWIZ(x, y, z, w) \
    ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE((x), (y), (z), (w))
#define SM4_SWIZ_XYZW SM4_SWIZ(0, 1, 2, 3)
#define SM4_SWIZ_XXXX SM4_SWIZ(0, 0, 0, 0)
#define SM4_SWIZ_YYYY SM4_SWIZ(1, 1, 1, 1)
#define SM4_SWIZ_ZZZZ SM4_SWIZ(2, 2, 2, 2)
#define SM4_SWIZ_WWWW SM4_SWIZ(3, 3, 3, 3)

typedef struct SM4Buf {
    UINT  *data;
    UINT   count;
    UINT   cap;
    BOOL   oom;
} SM4Buf;

static inline void sm4_init(SM4Buf *b, UINT initCap)
{
    b->cap = initCap ? initCap : 1024;
    b->data = (UINT *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)b->cap * sizeof(UINT));
    b->count = 0;
    b->oom = (b->data == NULL);
}

static inline void sm4_free(SM4Buf *b)
{
    if (b->data) HeapFree(GetProcessHeap(), 0, b->data);
    b->data = NULL;
    b->count = b->cap = 0;
}

static inline void sm4_emit(SM4Buf *b, UINT tok)
{
    if (b->oom) return;
    if (b->count >= b->cap) {
        UINT newCap = b->cap * 2;
        UINT *np = (UINT *)HeapReAlloc(GetProcessHeap(), 0, b->data, (SIZE_T)newCap * sizeof(UINT));
        if (!np) { b->oom = TRUE; return; }
        b->data = np;
        b->cap = newCap;
    }
    b->data[b->count++] = tok;
}

static inline UINT sm4_f2u(FLOAT f)
{
    UINT u;
    memcpy(&u, &f, 4);
    return u;
}

/* Instruction emission helpers: record start index, emit opcode, operands, then patch length */
static inline UINT sm4_begin_ins(SM4Buf *b, UINT opcode, UINT flags)
{
    UINT pos = b->count;
    sm4_emit(b, ENCODE_D3D10_SB_OPCODE_TYPE(opcode) | flags);
    return pos;
}

static inline void sm4_end_ins(SM4Buf *b, UINT pos)
{
    if (!b->oom && pos < b->count) {
        UINT len = b->count - pos;
        b->data[pos] |= ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(len);
    }
}

/* Operand helpers */
static inline void sm4_op_dst(SM4Buf *b, UINT opType, UINT reg, UINT mask)
{
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(((mask) & 0xFu) << 4) |
              ENCODE_D3D10_SB_OPERAND_TYPE(opType) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
    sm4_emit(b, ot);
    sm4_emit(b, reg);
}

static inline void sm4_op_null(SM4Buf *b)
{
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_0_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_NULL) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D);
    sm4_emit(b, ot);
}

static inline void sm4_op_depth(SM4Buf *b)
{
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D);
    sm4_emit(b, ot);
}

static inline void sm4_op_src_mod(SM4Buf *b, UINT opType, UINT reg, UINT swiz, UINT mod)
{
    UINT ext = (mod != D3D10_SB_OPERAND_MODIFIER_NONE) ? 1u : 0u;
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
              swiz |
              ENCODE_D3D10_SB_OPERAND_TYPE(opType) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_EXTENDED(ext);
    sm4_emit(b, ot);
    if (ext)
        sm4_emit(b, ENCODE_D3D10_SB_EXTENDED_OPERAND_MODIFIER(mod));
    sm4_emit(b, reg);
}

static inline void sm4_op_src(SM4Buf *b, UINT opType, UINT reg, UINT swiz)
{
    sm4_op_src_mod(b, opType, reg, swiz, D3D10_SB_OPERAND_MODIFIER_NONE);
}

static inline void sm4_op_src_select1(SM4Buf *b, UINT opType, UINT reg, UINT comp, UINT mod)
{
    UINT ext = (mod != D3D10_SB_OPERAND_MODIFIER_NONE) ? 1u : 0u;
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(comp) |
              ENCODE_D3D10_SB_OPERAND_TYPE(opType) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_EXTENDED(ext);
    sm4_emit(b, ot);
    if (ext)
        sm4_emit(b, ENCODE_D3D10_SB_EXTENDED_OPERAND_MODIFIER(mod));
    sm4_emit(b, reg);
}

static inline void sm4_op_cb_mod(SM4Buf *b, UINT cbSlot, UINT idx, UINT swiz, UINT mod)
{
    UINT ext = (mod != D3D10_SB_OPERAND_MODIFIER_NONE) ? 1u : 0u;
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
              swiz |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_EXTENDED(ext);
    sm4_emit(b, ot);
    if (ext)
        sm4_emit(b, ENCODE_D3D10_SB_EXTENDED_OPERAND_MODIFIER(mod));
    sm4_emit(b, cbSlot);
    sm4_emit(b, idx);
}

static inline void sm4_op_cb(SM4Buf *b, UINT cbSlot, UINT idx, UINT swiz)
{
    sm4_op_cb_mod(b, cbSlot, idx, swiz, D3D10_SB_OPERAND_MODIFIER_NONE);
}

static inline void sm4_op_cb_select1(SM4Buf *b, UINT cbSlot, UINT idx, UINT comp)
{
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(comp) |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
    sm4_emit(b, ot);
    sm4_emit(b, cbSlot);
    sm4_emit(b, idx);
}

/* cbSlot[imm + relReg.relComp] */
static inline void sm4_op_cb_rel_mod(SM4Buf *b, UINT cbSlot, UINT imm,
                                     UINT relReg, UINT relComp, UINT swiz, UINT mod)
{
    UINT ext = (mod != D3D10_SB_OPERAND_MODIFIER_NONE) ? 1u : 0u;
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
              swiz |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) |
              ENCODE_D3D10_SB_OPERAND_EXTENDED(ext);
    sm4_emit(b, ot);
    if (ext)
        sm4_emit(b, ENCODE_D3D10_SB_EXTENDED_OPERAND_MODIFIER(mod));
    sm4_emit(b, cbSlot);
    sm4_emit(b, imm);
    sm4_op_src_select1(b, D3D10_SB_OPERAND_TYPE_TEMP, relReg, relComp, D3D10_SB_OPERAND_MODIFIER_NONE);
}

static inline void sm4_op_imm1(SM4Buf *b, UINT u0)
{
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_1_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D);
    sm4_emit(b, ot);
    sm4_emit(b, u0);
}

static inline void sm4_op_imm4(SM4Buf *b, UINT u0, UINT u1, UINT u2, UINT u3)
{
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_0D);
    sm4_emit(b, ot);
    sm4_emit(b, u0);
    sm4_emit(b, u1);
    sm4_emit(b, u2);
    sm4_emit(b, u3);
}

static inline void sm4_op_imm4f(SM4Buf *b, FLOAT f0, FLOAT f1, FLOAT f2, FLOAT f3)
{
    sm4_op_imm4(b, sm4_f2u(f0), sm4_f2u(f1), sm4_f2u(f2), sm4_f2u(f3));
}

static inline void sm4_op_resource(SM4Buf *b, UINT slot)
{
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
              SM4_SWIZ_XYZW |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_RESOURCE) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
    sm4_emit(b, ot);
    sm4_emit(b, slot);
}

static inline void sm4_op_sampler(SM4Buf *b, UINT slot)
{
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_0_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_SAMPLER) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
    sm4_emit(b, ot);
    sm4_emit(b, slot);
}

/* Declaration helpers */
static inline void sm4_dcl_global_flags(SM4Buf *b)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS,
                           D3D10_SB_GLOBAL_FLAG_REFACTORING_ALLOWED);
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_cb(SM4Buf *b, UINT slot, UINT vec4Count, BOOL dynamicIdx)
{
    UINT pat = dynamicIdx ? D3D10_SB_CONSTANT_BUFFER_DYNAMIC_INDEXED
                          : D3D10_SB_CONSTANT_BUFFER_IMMEDIATE_INDEXED;
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER,
                           ENCODE_D3D10_SB_D3D10_SB_CONSTANT_BUFFER_ACCESS_PATTERN(pat));
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) |
              SM4_SWIZ_XYZW |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
    sm4_emit(b, ot);
    sm4_emit(b, slot);
    sm4_emit(b, vec4Count);
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_sampler(SM4Buf *b, UINT slot, BOOL comparison)
{
    UINT mode = comparison ? D3D10_SB_SAMPLER_MODE_COMPARISON : D3D10_SB_SAMPLER_MODE_DEFAULT;
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_SAMPLER,
                           ENCODE_D3D10_SB_SAMPLER_MODE(mode));
    sm4_op_sampler(b, slot);
    sm4_end_ins(b, p);
}

/* texType: 0=2D, 1=CUBE, 2=3D */
static inline void sm4_dcl_resource(SM4Buf *b, UINT slot, UINT texType)
{
    UINT dim = D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D;
    if (texType == 1) dim = D3D10_SB_RESOURCE_DIMENSION_TEXTURECUBE;
    else if (texType == 2) dim = D3D10_SB_RESOURCE_DIMENSION_TEXTURE3D;
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_RESOURCE,
                           ENCODE_D3D10_SB_RESOURCE_DIMENSION(dim));
    UINT ot = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_0_COMPONENT) |
              ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_RESOURCE) |
              ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_1D) |
              ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
    sm4_emit(b, ot);
    sm4_emit(b, slot);
    UINT ret = ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(D3D10_SB_RETURN_TYPE_FLOAT, 0) |
               ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(D3D10_SB_RETURN_TYPE_FLOAT, 1) |
               ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(D3D10_SB_RETURN_TYPE_FLOAT, 2) |
               ENCODE_D3D10_SB_RESOURCE_RETURN_TYPE(D3D10_SB_RETURN_TYPE_FLOAT, 3);
    sm4_emit(b, ret);
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_input_vs(SM4Buf *b, UINT reg, UINT mask)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_INPUT, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_INPUT, reg, mask);
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_input_ps(SM4Buf *b, UINT reg, UINT mask, UINT interp)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_INPUT_PS,
                           ENCODE_D3D10_SB_INPUT_INTERPOLATION_MODE(interp));
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_INPUT, reg, mask);
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_input_ps_siv(SM4Buf *b, UINT reg, UINT mask, UINT interp, UINT name)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_INPUT_PS_SIV,
                           ENCODE_D3D10_SB_INPUT_INTERPOLATION_MODE(interp));
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_INPUT, reg, mask);
    sm4_emit(b, ENCODE_D3D10_SB_NAME(name));
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_input_ps_sgv(SM4Buf *b, UINT reg, UINT mask, UINT name)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_INPUT_PS_SGV, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_INPUT, reg, mask);
    sm4_emit(b, ENCODE_D3D10_SB_NAME(name));
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_output(SM4Buf *b, UINT reg, UINT mask)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_OUTPUT, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_OUTPUT, reg, mask);
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_output_siv(SM4Buf *b, UINT reg, UINT mask, UINT name)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_OUTPUT_SIV, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_OUTPUT, reg, mask);
    sm4_emit(b, ENCODE_D3D10_SB_NAME(name));
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_output_depth(SM4Buf *b)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_OUTPUT, 0);
    sm4_op_depth(b);
    sm4_end_ins(b, p);
}

static inline void sm4_dcl_temps(SM4Buf *b, UINT nTemps)
{
    if (!nTemps) return;
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_DCL_TEMPS, 0);
    sm4_emit(b, nTemps);
    sm4_end_ins(b, p);
}

/* Canonical VS -> PS inter-stage register mapping */
#define TR9_LINK_POS         0u
#define TR9_LINK_COLOR0      1u
#define TR9_LINK_COLOR1      2u
#define TR9_LINK_TEX0        3u   /* 3..10 = TEXCOORD0..7 */
#define TR9_LINK_FOG_PSIZE   11u  /* .x = fog, .y = psize */
#define TR9_LINK_EXTRA0      12u  /* 12..13 = extra SM3 linkage */
#define TR9_LINK_CLIP0       14u  /* SV_ClipDistance0 (planes 0..3) */
#define TR9_LINK_CLIP1       15u  /* SV_ClipDistance1 (planes 4..5) */
#define TR9_PS_VFACE_REG     16u  /* PS SGV vFace (non-linked) */

static inline UINT tr9_canonical_linkage_slot(UINT usage, UINT usageIdx)
{
    switch (usage) {
    case D3DDECLUSAGE_POSITION:
        return (usageIdx == 0) ? TR9_LINK_POS : TR9_LINK_EXTRA0;
    case D3DDECLUSAGE_COLOR:
        if (usageIdx == 0) return TR9_LINK_COLOR0;
        if (usageIdx == 1) return TR9_LINK_COLOR1;
        return TR9_LINK_EXTRA0;
    case D3DDECLUSAGE_TEXCOORD:
        if (usageIdx < 8) return TR9_LINK_TEX0 + usageIdx;
        if (usageIdx == 8) return TR9_LINK_EXTRA0;
        return TR9_LINK_EXTRA0 + 1u;
    case D3DDECLUSAGE_FOG:
    case D3DDECLUSAGE_PSIZE:
        return TR9_LINK_FOG_PSIZE;
    case D3DDECLUSAGE_NORMAL:
    case D3DDECLUSAGE_TANGENT:
    case D3DDECLUSAGE_BINORMAL:
        return TR9_LINK_EXTRA0 + ((usage + usageIdx) & 1u);
    default:
        return TR9_LINK_EXTRA0;
    }
}

static inline void *sm4_finalize_dxbc(SM4Buf *b, BOOL isPS, SIZE_T *pcbOut)
{
    if (b->oom || b->count < 2) {
        if (pcbOut) *pcbOut = 0;
        return NULL;
    }
    b->data[0] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_VERSION_TOKEN(
        isPS ? D3D10_SB_PIXEL_SHADER : D3D10_SB_VERTEX_SHADER, 4, 0);
    b->data[1] = ENCODE_D3D10_SB_TOKENIZED_PROGRAM_LENGTH(b->count);
    return tritonBuildDxbc(b->data, (SIZE_T)b->count * sizeof(UINT),
                           NULL, 0, NULL, 0, NULL, 0, 12, pcbOut);
}

#endif /* TRITON_DDI9_SM4_H_INCLUDED */
