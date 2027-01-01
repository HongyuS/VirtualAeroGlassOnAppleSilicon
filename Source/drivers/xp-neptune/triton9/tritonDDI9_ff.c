/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Fixed-Function Vertex & Pixel Shader SM4.0 (SHDR) DXBC generator.
 */

#include "tritonDDI9.h"
#include "tritonDDI9_sm4.h"
#include <math.h>

static void ff_emit_mov(SM4Buf *b, UINT dT, UINT dR, UINT dM, UINT sT, UINT sR, UINT sS)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
    sm4_op_dst(b, dT, dR, dM);
    sm4_op_src(b, sT, sR, sS);
    sm4_end_ins(b, p);
}

static void ff_emit_mov_imm4(SM4Buf *b, UINT rDst, UINT mask, FLOAT x, FLOAT y, FLOAT z, FLOAT w)
{
    UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
    sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
    sm4_op_imm4f(b, x, y, z, w);
    sm4_end_ins(b, p);
}

static void ff_mat4_mul(D3DMATRIX *out, const D3DMATRIX *a, const D3DMATRIX *b)
{
    D3DMATRIX r;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            r.m[i][j] = a->m[i][0] * b->m[0][j] +
                        a->m[i][1] * b->m[1][j] +
                        a->m[i][2] * b->m[2][j] +
                        a->m[i][3] * b->m[3][j];
        }
    }
    *out = r;
}

static void ff_mat4_transpose(FLOAT out[16], const D3DMATRIX *m)
{
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = m->m[c][r];
}

static BOOL ff_mat4_inv_transpose(FLOAT out[16], const D3DMATRIX *m)
{
    FLOAT inv[16];
    const FLOAT *a = &m->m[0][0];
    inv[0]  =  a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
    inv[4]  = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
    inv[8]  =  a[4]*a[9]*a[15]  - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
    inv[12] = -a[4]*a[9]*a[14]  + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];
    inv[1]  = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
    inv[5]  =  a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
    inv[9]  = -a[0]*a[9]*a[15]  + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
    inv[13] =  a[0]*a[9]*a[14]  - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];
    inv[2]  =  a[1]*a[6]*a[15]  - a[1]*a[7]*a[14]  - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7]  - a[13]*a[3]*a[6];
    inv[6]  = -a[0]*a[6]*a[15]  + a[0]*a[7]*a[14]  + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7]  + a[12]*a[3]*a[6];
    inv[10] =  a[0]*a[5]*a[15]  - a[0]*a[7]*a[13]  - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7]  - a[12]*a[3]*a[5];
    inv[14] = -a[0]*a[5]*a[14]  + a[0]*a[6]*a[13]  + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6]  + a[12]*a[2]*a[5];
    inv[3]  = -a[1]*a[6]*a[11]  + a[1]*a[7]*a[10]  + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7]   + a[9]*a[3]*a[6];
    inv[7]  =  a[0]*a[6]*a[11]  - a[0]*a[7]*a[10]  - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7]   - a[8]*a[3]*a[6];
    inv[11] = -a[0]*a[5]*a[11]  + a[0]*a[7]*a[9]   + a[4]*a[1]*a[11] - a[4]*a[3]*a[9]  - a[8]*a[1]*a[7]   + a[8]*a[3]*a[5];
    inv[15] =  a[0]*a[5]*a[10]  - a[0]*a[6]*a[9]   - a[4]*a[1]*a[10] + a[4]*a[2]*a[9]  + a[8]*a[1]*a[6]   - a[8]*a[2]*a[5];

    FLOAT det = a[0]*inv[0] + a[1]*inv[4] + a[2]*inv[8] + a[3]*inv[12];
    if (fabsf(det) < 1e-20f) {
        memset(out, 0, 16 * sizeof(FLOAT));
        out[0] = out[5] = out[10] = out[15] = 1.0f;
        return FALSE;
    }
    FLOAT invDet = 1.0f / det;
    /* Note: inv is already the transpose of the inverse in row-major if we swap indices */
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = inv[r * 4 + c] * invDet;
    return TRUE;
}

void tr9_ff_fill_vs_constants(TRITON_DEVICE9 *dev, const TR9_FF_VS_KEY *key, FLOAT *outVec4, UINT maxVec4)
{
    memset(outVec4, 0, (size_t)maxVec4 * 16);
    const D3DMATRIX *w = &dev->transforms[D3DTS_WORLD];
    const D3DMATRIX *v = &dev->transforms[D3DTS_VIEW];
    const D3DMATRIX *p = &dev->transforms[D3DTS_PROJECTION];

    D3DMATRIX wv, wvp;
    ff_mat4_mul(&wv, w, v);
    ff_mat4_mul(&wvp, &wv, p);

    ff_mat4_transpose(&outVec4[0 * 4], &wvp);
    ff_mat4_transpose(&outVec4[4 * 4], &wv);
    ff_mat4_inv_transpose(&outVec4[8 * 4], &wv);

    FLOAT vpW = dev->viewport.Width ? (FLOAT)dev->viewport.Width : 1.0f;
    FLOAT vpH = dev->viewport.Height ? (FLOAT)dev->viewport.Height : 1.0f;
    FLOAT vpX = (FLOAT)dev->viewport.X;
    FLOAT vpY = (FLOAT)dev->viewport.Y;
    if (key->hasPosT) {
        outVec4[12 * 4 + 0] =  2.0f / vpW;
        outVec4[12 * 4 + 1] = -2.0f / vpH;
        outVec4[12 * 4 + 2] = (1.0f - 2.0f * vpX) / vpW - 1.0f;
        outVec4[12 * 4 + 3] = 1.0f - (1.0f - 2.0f * vpY) / vpH;
    } else {
        outVec4[12 * 4 + 0] =  1.0f / vpW;
        outVec4[12 * 4 + 1] = -1.0f / vpH;
        outVec4[12 * 4 + 2] = 0.0f;
        outVec4[12 * 4 + 3] = 0.0f;
    }

    memcpy(&outVec4[13 * 4], &dev->material.Diffuse, 16);
    memcpy(&outVec4[14 * 4], &dev->material.Ambient, 16);
    memcpy(&outVec4[15 * 4], &dev->material.Specular, 12);
    outVec4[15 * 4 + 3] = dev->material.Power > 0.0f ? dev->material.Power : 1.0f;
    memcpy(&outVec4[16 * 4], &dev->material.Emissive, 16);

    FLOAT gAmb[4];
    tr9_color_to_float4(dev->rs[D3DRS_AMBIENT], gAmb);
    outVec4[17 * 4 + 0] = gAmb[0];
    outVec4[17 * 4 + 1] = gAmb[1];
    outVec4[17 * 4 + 2] = gAmb[2];
    memcpy(&outVec4[17 * 4 + 3], &dev->rs[D3DRS_FOGSTART], 4);

    FLOAT fogEnd = 1.0f, fogDens = 1.0f;
    memcpy(&fogEnd, &dev->rs[D3DRS_FOGEND], 4);
    memcpy(&fogDens, &dev->rs[D3DRS_FOGDENSITY], 4);
    FLOAT fogStart = outVec4[17 * 4 + 3];
    FLOAT invRange = (fogEnd != fogStart) ? (1.0f / (fogEnd - fogStart)) : 1.0f;
    outVec4[18 * 4 + 0] = fogEnd;
    outVec4[18 * 4 + 1] = fogDens;
    outVec4[18 * 4 + 2] = invRange;

    for (UINT cp = 0; cp < 6; ++cp)
        memcpy(&outVec4[(19 + cp) * 4], dev->clipPlanes[cp], 16);

    for (UINT t = 0; t < 8; ++t)
        ff_mat4_transpose(&outVec4[(25 + t * 4) * 4], &dev->transforms[D3DTS_TEXTURE0 + t]);

    for (UINT l = 0; l < 8; ++l) {
        if (!(key->lightMask & (1u << l))) continue;
        const D3DDDI_LIGHT *lt = &dev->lights[l].data;
        UINT base = (57 + l * 6) * 4;
        memcpy(&outVec4[base + 0], &lt->Diffuse, 16);
        memcpy(&outVec4[base + 4], &lt->Ambient, 16);
        memcpy(&outVec4[base + 8], &lt->Specular, 16);
        outVec4[base + 12] = lt->Position.x;
        outVec4[base + 13] = lt->Position.y;
        outVec4[base + 14] = lt->Position.z;
        outVec4[base + 15] = lt->Range;
        /* Normalized negated light dir for directional lights */
        FLOAT dx = lt->Direction.x, dy = lt->Direction.y, dz = lt->Direction.z;
        FLOAT dl = sqrtf(dx*dx + dy*dy + dz*dz);
        if (dl > 1e-8f) { dx /= dl; dy /= dl; dz /= dl; }
        outVec4[base + 16] = dx;
        outVec4[base + 17] = dy;
        outVec4[base + 18] = dz;
        outVec4[base + 19] = lt->Falloff;
        outVec4[base + 20] = lt->Attenuation0;
        outVec4[base + 21] = lt->Attenuation1;
        outVec4[base + 22] = lt->Attenuation2;
        outVec4[base + 23] = cosf(lt->Phi * 0.5f);
    }
}

static void *tr9_compile_ff_vs(const TR9_FF_VS_KEY *k, SIZE_T *pcbOut)
{
    SM4Buf b;
    sm4_init(&b, 1024);
    sm4_emit(&b, 0);
    sm4_emit(&b, 0);

    sm4_dcl_global_flags(&b);
    sm4_dcl_cb(&b, 0, 105u, FALSE);

    /* Inputs: v0=pos, v1=norm, v2=diff, v3=spec, v4..11=tex0..7 */
    sm4_dcl_input_vs(&b, 0u, 0xFu);
    if (k->hasNormal) sm4_dcl_input_vs(&b, 1u, 0x7u);
    if (k->hasDiffuse) sm4_dcl_input_vs(&b, 2u, 0xFu);
    if (k->hasSpecular) sm4_dcl_input_vs(&b, 3u, 0xFu);
    for (UINT t = 0; t < k->numTexCoords; ++t)
        sm4_dcl_input_vs(&b, 4u + t, 0xFu);

    sm4_dcl_output_siv(&b, TR9_LINK_POS, 0xFu, D3D10_SB_NAME_POSITION);
    sm4_dcl_output(&b, TR9_LINK_COLOR0, 0xFu);
    BOOL needColor1 = (k->hasSpecular || k->specularEnable || (k->psInMask & (1u << TR9_LINK_COLOR1)));
    if (needColor1)
        sm4_dcl_output(&b, TR9_LINK_COLOR1, 0xFu);
    for (UINT t = 0; t < 8; ++t) {
        if (t < k->numStages || t < k->numTexCoords || k->tci[t] != 0 ||
            (k->psInMask & (1u << (TR9_LINK_TEX0 + t))))
            sm4_dcl_output(&b, TR9_LINK_TEX0 + t, 0xFu);
    }
    BOOL needFog = (k->fogMode != 0 || (k->psInMask & (1u << TR9_LINK_FOG_PSIZE)));
    if (needFog)
        sm4_dcl_output(&b, TR9_LINK_FOG_PSIZE, 0xFu);
    if (k->psInMask & (1u << TR9_LINK_EXTRA0))
        sm4_dcl_output(&b, TR9_LINK_EXTRA0, 0xFu);
    if (k->psInMask & (1u << (TR9_LINK_EXTRA0 + 1u)))
        sm4_dcl_output(&b, TR9_LINK_EXTRA0 + 1u, 0xFu);
    if (k->clipPlaneMask & 0x0Fu)
        sm4_dcl_output_siv(&b, TR9_LINK_CLIP0, k->clipPlaneMask & 0x0Fu, D3D10_SB_NAME_CLIP_DISTANCE);
    if (k->clipPlaneMask & 0x30u)
        sm4_dcl_output_siv(&b, TR9_LINK_CLIP1, (k->clipPlaneMask >> 4) & 0x03u, D3D10_SB_NAME_CLIP_DISTANCE);

    UINT unpackMask = 0;
    UINT rUnpack[12];
    memset(rUnpack, 0, sizeof(rUnpack));
    UINT nextUnpackTemp = 16u;
    for (UINT r = 0; r < 12u; ++r) {
        if (k->inputCompType[r] == 0) continue;
        BOOL decl = (r == 0u) ||
                    (r == 1u && k->hasNormal) ||
                    (r == 2u && k->hasDiffuse) ||
                    (r == 3u && k->hasSpecular) ||
                    (r >= 4u && r < 4u + (UINT)k->numTexCoords);
        if (!decl) continue;
        unpackMask |= (1u << r);
        rUnpack[r] = nextUnpackTemp++;
    }
    sm4_dcl_temps(&b, nextUnpackTemp);

    if (unpackMask) {
        for (UINT r = 0; r < 12u; ++r) {
            if (!(unpackMask & (1u << r))) continue;
            UCHAR ct = k->inputCompType[r];
            UINT rDst = rUnpack[r];
            UINT dMask = (r == 1u) ? 0x7u : 0xFu;
            if (ct == 1) {
                UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_UTOF, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, dMask);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, r, SM4_SWIZ_XYZW);
                sm4_end_ins(&b, p);
                if (r == 1u) ff_emit_mov_imm4(&b, rDst, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
            } else if (ct == 2) {
                UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_ITOF, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, dMask);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, r, SM4_SWIZ_XYZW);
                sm4_end_ins(&b, p);
                if (r == 1u) ff_emit_mov_imm4(&b, rDst, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
            } else {
                /* UDEC3 (3) or DEC3N (4): packed 10-10-10 in vR.x (R32_UINT) */
                UINT rt = 14u;
                if (ct == 3) {
                    UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_USHR, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, r, SM4_SWIZ_XXXX);
                    sm4_op_imm4(&b, 0u, 10u, 20u, 0u);
                    sm4_end_ins(&b, p);
                    p = sm4_begin_ins(&b, D3D10_SB_OPCODE_AND, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                    sm4_op_imm4(&b, 0x3FFu, 0x3FFu, 0x3FFu, 0u);
                    sm4_end_ins(&b, p);
                    p = sm4_begin_ins(&b, D3D10_SB_OPCODE_UTOF, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, 0x7u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                    sm4_end_ins(&b, p);
                } else {
                    UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_ISHL, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, r, SM4_SWIZ_XXXX);
                    sm4_op_imm4(&b, 22u, 12u, 2u, 0u);
                    sm4_end_ins(&b, p);
                    p = sm4_begin_ins(&b, D3D10_SB_OPCODE_ISHR, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, rt, 0x7u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                    sm4_op_imm4(&b, 22u, 22u, 22u, 0u);
                    sm4_end_ins(&b, p);
                    p = sm4_begin_ins(&b, D3D10_SB_OPCODE_ITOF, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, 0x7u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, rt, SM4_SWIZ_XYZW);
                    sm4_end_ins(&b, p);
                    p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MUL, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, 0x7u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, SM4_SWIZ_XYZW);
                    sm4_op_imm4f(&b, 1.0f / 511.0f, 1.0f / 511.0f, 1.0f / 511.0f, 1.0f);
                    sm4_end_ins(&b, p);
                }
                ff_emit_mov_imm4(&b, rDst, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
            }
        }
    }
#define FF_IN_TYPE(reg) ((unpackMask & (1u << (reg))) ? D3D10_SB_OPERAND_TYPE_TEMP : D3D10_SB_OPERAND_TYPE_INPUT)
#define FF_IN_REG(reg)  ((unpackMask & (1u << (reg))) ? rUnpack[(reg)] : (reg))

    /* r0 = clip position, r1 = view pos, r2 = view normal */
    if (k->hasPosT) {
        /* r0.xy = v0.xy * cb0[12].xy + cb0[12].zw */
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MAD, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x3u);
        sm4_op_src(&b, FF_IN_TYPE(0u), FF_IN_REG(0u), SM4_SWIZ_XYZW);
        sm4_op_cb(&b, 0, 12u, SM4_SWIZ_XYZW);
        sm4_op_cb(&b, 0, 12u, SM4_SWIZ(2, 3, 2, 3));
        sm4_end_ins(&b, p);
        /* r0.z = v0.z */
        ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x4u,
                    FF_IN_TYPE(0u), FF_IN_REG(0u), SM4_SWIZ_ZZZZ);
        /* r3.x = (v0.w == 0) ? 1.0 : 1.0 / v0.w */
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_EQ, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 3u, 0x1u);
        sm4_op_src(&b, FF_IN_TYPE(0u), FF_IN_REG(0u), SM4_SWIZ_WWWW);
        sm4_op_imm4f(&b, 0.0f, 0.0f, 0.0f, 0.0f);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_DIV, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, 0x1u);
        sm4_op_imm4f(&b, 1.0f, 1.0f, 1.0f, 1.0f);
        sm4_op_src(&b, FF_IN_TYPE(0u), FF_IN_REG(0u), SM4_SWIZ_WWWW);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOVC, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x8u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 3u, SM4_SWIZ_XXXX);
        sm4_op_imm4f(&b, 1.0f, 1.0f, 1.0f, 1.0f);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, SM4_SWIZ_XXXX);
        sm4_end_ins(&b, p);
        /* o0.xyz = r0.xyz * r0.www, o0.w = r0.w */
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MUL, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 0x7u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_WWWW);
        sm4_end_ins(&b, p);
        ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 0x8u,
                    D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
    } else {
        /* r3 = (v0.xyz, 1.0) */
        ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 3u, 0x7u,
                    FF_IN_TYPE(0u), FF_IN_REG(0u), SM4_SWIZ_XYZW);
        ff_emit_mov_imm4(&b, 3u, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
        for (UINT r = 0; r < 4; ++r) {
            UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_DP4, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 1u << r);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 3u, SM4_SWIZ_XYZW);
            sm4_op_cb(&b, 0, r, SM4_SWIZ_XYZW);
            sm4_end_ins(&b, p);
        }
        /* Half-pixel offset on o0.xy */
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MAD, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 0x3u);
        sm4_op_cb(&b, 0, 12u, SM4_SWIZ_XYZW);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_WWWW);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_end_ins(&b, p);
        ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_POS, 0xCu,
                    D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);

        /* View position r1 and view normal r2 if needed */
        BOOL anyTci = FALSE;
        for (UINT t = 0; t < 8; ++t) {
            if (k->tci[t]) { anyTci = TRUE; break; }
        }
        if (k->lighting || k->fogMode != 0 || anyTci) {
            for (UINT r = 0; r < 4; ++r) {
                UINT p2 = sm4_begin_ins(&b, D3D10_SB_OPCODE_DP4, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 1u, 1u << r);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 3u, SM4_SWIZ_XYZW);
                sm4_op_cb(&b, 0, 4u + r, SM4_SWIZ_XYZW);
                sm4_end_ins(&b, p2);
            }
            if (k->hasNormal) {
                for (UINT r = 0; r < 3; ++r) {
                    UINT p2 = sm4_begin_ins(&b, D3D10_SB_OPCODE_DP3, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 2u, 1u << r);
                    sm4_op_src(&b, FF_IN_TYPE(1u), FF_IN_REG(1u), SM4_SWIZ_XYZW);
                    sm4_op_cb(&b, 0, 8u + r, SM4_SWIZ_XYZW);
                    sm4_end_ins(&b, p2);
                }
                if (k->normalizeNormals) {
                    UINT p2 = sm4_begin_ins(&b, D3D10_SB_OPCODE_DP3, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, 0x1u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 2u, SM4_SWIZ_XYZW);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 2u, SM4_SWIZ_XYZW);
                    sm4_end_ins(&b, p2);
                    p2 = sm4_begin_ins(&b, D3D10_SB_OPCODE_MAX, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, 0x1u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, SM4_SWIZ_XXXX);
                    sm4_op_imm4f(&b, 1e-12f, 1e-12f, 1e-12f, 1e-12f);
                    sm4_end_ins(&b, p2);
                    p2 = sm4_begin_ins(&b, D3D10_SB_OPCODE_RSQ, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, 0x1u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, SM4_SWIZ_XXXX);
                    sm4_end_ins(&b, p2);
                    p2 = sm4_begin_ins(&b, D3D10_SB_OPCODE_MUL, 0);
                    sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 2u, 0x7u);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 2u, SM4_SWIZ_XYZW);
                    sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, SM4_SWIZ_XXXX);
                    sm4_end_ins(&b, p2);
                }
            } else {
                ff_emit_mov_imm4(&b, 2u, 0xFu, 0.0f, 0.0f, -1.0f, 0.0f);
            }
        }
        /* Clip planes */
        if (k->clipPlaneMask) {
            for (UINT cp = 0; cp < 6; ++cp) {
                if (!(k->clipPlaneMask & (1u << cp))) continue;
                UINT p2 = sm4_begin_ins(&b, D3D10_SB_OPCODE_DP4, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, (cp < 4) ? TR9_LINK_CLIP0 : TR9_LINK_CLIP1, 1u << (cp & 3u));
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
                sm4_op_cb(&b, 0, 19u + cp, SM4_SWIZ_XYZW);
                sm4_end_ins(&b, p2);
            }
        }
    }

    /* Color / Lighting */
    if (!k->lighting || k->hasPosT) {
        if (k->hasDiffuse)
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_COLOR0, 0xFu,
                        FF_IN_TYPE(2u), FF_IN_REG(2u), SM4_SWIZ_XYZW);
        else {
            UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_COLOR0, 0xFu);
            sm4_op_imm4f(&b, 1.0f, 1.0f, 1.0f, 1.0f);
            sm4_end_ins(&b, p);
        }
        if (k->hasSpecular)
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_COLOR1, 0xFu,
                        FF_IN_TYPE(3u), FF_IN_REG(3u), SM4_SWIZ_XYZW);
        else if (needColor1) {
            UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_COLOR1, 0xFu);
            sm4_op_imm4f(&b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_end_ins(&b, p);
        }
    } else {
        /* Material diffuse in r5, ambient in r6, emissive in r7, spec accum in r8 */
        if (k->colorVertex && k->diffuseSrc == 1 && k->hasDiffuse)
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0xFu, FF_IN_TYPE(2u), FF_IN_REG(2u), SM4_SWIZ_XYZW);
        else if (k->colorVertex && k->diffuseSrc == 2 && k->hasSpecular)
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0xFu, FF_IN_TYPE(3u), FF_IN_REG(3u), SM4_SWIZ_XYZW);
        else {
            UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 5u, 0xFu);
            sm4_op_cb(&b, 0, 13u, SM4_SWIZ_XYZW);
            sm4_end_ins(&b, p);
        }

        if (k->colorVertex && k->ambientSrc == 1 && k->hasDiffuse)
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 0xFu, FF_IN_TYPE(2u), FF_IN_REG(2u), SM4_SWIZ_XYZW);
        else {
            UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 0xFu);
            sm4_op_cb(&b, 0, 14u, SM4_SWIZ_XYZW);
            sm4_end_ins(&b, p);
        }

        /* r7 = emissive + globalAmbient * matAmbient */
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MAD, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 7u, 0x7u);
        sm4_op_cb(&b, 0, 17u, SM4_SWIZ_XYZW);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 6u, SM4_SWIZ_XYZW);
        sm4_op_cb(&b, 0, 16u, SM4_SWIZ_XYZW);
        sm4_end_ins(&b, p);
        ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 7u, 0x8u,
                    D3D10_SB_OPERAND_TYPE_TEMP, 5u, SM4_SWIZ_XYZW);
        ff_emit_mov_imm4(&b, 8u, 0xFu, 0.0f, 0.0f, 0.0f, 1.0f);

        /* World-space normal/pos approx via view-space normal r2 against view-space lights or world-space:
         * Note: D3D9 light pos/dir are in world space, so transform v0 by World? Wait: cb0[8..11] is WV^-T.
         * Use light direction in world/view approximation via view normal dot (-dir) for directional lights */
        for (UINT l = 0; l < 8; ++l) {
            if (!(k->lightMask & (1u << l))) continue;
            UINT lBase = 57u + l * 6u;
            /* Add ambient term: r7.rgb += lAmbient * matAmbient */
            p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MAD, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 7u, 0x7u);
            sm4_op_cb(&b, 0, lBase + 1u, SM4_SWIZ_XYZW);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 6u, SM4_SWIZ_XYZW);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 7u, SM4_SWIZ_XYZW);
            sm4_end_ins(&b, p);

            /* r9 = L direction (-lightDir for directional, or normalize(lightPos - v0)) */
            if (k->lightTypes[l] == D3DLIGHT_DIRECTIONAL) {
                p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 9u, 0x7u);
                sm4_op_cb_mod(&b, 0, lBase + 4u, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
                sm4_end_ins(&b, p);
            } else {
                p = sm4_begin_ins(&b, D3D10_SB_OPCODE_ADD, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 9u, 0x7u);
                sm4_op_cb(&b, 0, lBase + 3u, SM4_SWIZ_XYZW);
                sm4_op_src_mod(&b, FF_IN_TYPE(0u), FF_IN_REG(0u), SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
                sm4_end_ins(&b, p);
                p = sm4_begin_ins(&b, D3D10_SB_OPCODE_DP3, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 10u, 0x1u);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 9u, SM4_SWIZ_XYZW);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 9u, SM4_SWIZ_XYZW);
                sm4_end_ins(&b, p);
                p = sm4_begin_ins(&b, D3D10_SB_OPCODE_RSQ, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 10u, 0x1u);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 10u, SM4_SWIZ_XXXX);
                sm4_end_ins(&b, p);
                p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MUL, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 9u, 0x7u);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 9u, SM4_SWIZ_XYZW);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 10u, SM4_SWIZ_XXXX);
                sm4_end_ins(&b, p);
            }
            /* NdotL = sat(dp3(N, L)) using input normal v1 (or r2) */
            p = sm4_begin_ins(&b, D3D10_SB_OPCODE_DP3, D3D10_SB_INSTRUCTION_SATURATE_MASK);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 10u, 0x1u);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, k->hasNormal ? 2u : 2u, SM4_SWIZ_XYZW);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 9u, SM4_SWIZ_XYZW);
            sm4_end_ins(&b, p);
            /* r11.rgb = NdotL * lDiffuse * matDiffuse */
            p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MUL, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 11u, 0x7u);
            sm4_op_cb(&b, 0, lBase + 0u, SM4_SWIZ_XYZW);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 5u, SM4_SWIZ_XYZW);
            sm4_end_ins(&b, p);
            p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MAD, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 7u, 0x7u);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 11u, SM4_SWIZ_XYZW);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 10u, SM4_SWIZ_XXXX);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 7u, SM4_SWIZ_XYZW);
            sm4_end_ins(&b, p);
        }
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_COLOR0, 0xFu);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 7u, SM4_SWIZ_XYZW);
        sm4_end_ins(&b, p);
        if (k->specularEnable) {
            p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, D3D10_SB_INSTRUCTION_SATURATE_MASK);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_COLOR1, 0xFu);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 8u, SM4_SWIZ_XYZW);
            sm4_end_ins(&b, p);
        } else if (needColor1) {
            p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_COLOR1, 0xFu);
            sm4_op_imm4f(&b, 0.0f, 0.0f, 0.0f, 0.0f);
            sm4_end_ins(&b, p);
        }
    }

    /* Texcoords 0..7 */
    for (UINT t = 0; t < 8; ++t) {
        BOOL active = (t < k->numStages || t < k->numTexCoords || k->tci[t] != 0 ||
                       (k->psInMask & (1u << (TR9_LINK_TEX0 + t))));
        if (!active) continue;
        UINT srcIdx = k->texInCoordIdx[t];
        if (k->tci[t] == 1) {
            /* CAMERASPACENORMAL */
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 12u, 0x7u, D3D10_SB_OPERAND_TYPE_TEMP, 2u, SM4_SWIZ_XYZW);
            ff_emit_mov_imm4(&b, 12u, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
        } else if (k->tci[t] == 2) {
            /* CAMERASPACEPOSITION */
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 12u, 0xFu, D3D10_SB_OPERAND_TYPE_TEMP, 1u, SM4_SWIZ_XYZW);
        } else if (srcIdx < k->numTexCoords) {
            UINT tReg = 4u + srcIdx;
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 12u, 0xFu,
                        FF_IN_TYPE(tReg), FF_IN_REG(tReg), SM4_SWIZ_XYZW);
            if (k->texDim[t] != 0) {
                UCHAR comps = k->texInComps[srcIdx];
                if (comps == 1)
                    ff_emit_mov_imm4(&b, 12u, 0xEu, 0.0f, 1.0f, 0.0f, 0.0f);
                else if (comps == 2)
                    ff_emit_mov_imm4(&b, 12u, 0xCu, 0.0f, 0.0f, 1.0f, 0.0f);
                else if (comps == 3)
                    ff_emit_mov_imm4(&b, 12u, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);
            }
        } else {
            ff_emit_mov_imm4(&b, 12u, 0xFu, 0.0f, 0.0f, 0.0f, 1.0f);
        }

        if (k->texDim[t] != 0) {
            /* Multiply by texture transform matrix cb0[25 + t*4] into r13 */
            for (UINT r = 0; r < 4; ++r) {
                UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_DP4, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 13u, 1u << r);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 12u, SM4_SWIZ_XYZW);
                sm4_op_cb(&b, 0, 25u + t * 4u + r, SM4_SWIZ_XYZW);
                sm4_end_ins(&b, p);
            }
            if (k->texProj[t] && (k->texDim[t] == 3 || k->texDim[t] == 4)) {
                UINT divSwiz = (k->texDim[t] == 3) ? SM4_SWIZ_ZZZZ : SM4_SWIZ_WWWW;
                UINT divMask = (k->texDim[t] == 3) ? 0x3u : 0x7u;
                UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_DIV, 0);
                sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 13u, divMask);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 13u, SM4_SWIZ_XYZW);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 13u, divSwiz);
                sm4_end_ins(&b, p);
            }
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_TEX0 + t, 0xFu,
                        D3D10_SB_OPERAND_TYPE_TEMP, 13u, SM4_SWIZ_XYZW);
        } else {
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_TEX0 + t, 0xFu,
                        D3D10_SB_OPERAND_TYPE_TEMP, 12u, SM4_SWIZ_XYZW);
        }
    }

    /* Vertex/Table Fog */
    if (needFog) {
        if (k->fogMode == 0 || k->hasPosT) {
            ff_emit_mov_imm4(&b, 13u, 0x1u, 1.0f, 1.0f, 1.0f, 1.0f);
        } else {
            /* Linear fog using |r1.z|: (fogEnd - |z|) * invRange */
            UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_ADD, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 13u, 0x1u);
            sm4_op_cb(&b, 0, 18u, SM4_SWIZ_XXXX);
            sm4_op_src_mod(&b, D3D10_SB_OPERAND_TYPE_TEMP, 1u, SM4_SWIZ_ZZZZ, D3D10_SB_OPERAND_MODIFIER_ABSNEG);
            sm4_end_ins(&b, p);
            p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MUL, D3D10_SB_INSTRUCTION_SATURATE_MASK);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 13u, 0x1u);
            sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 13u, SM4_SWIZ_XXXX);
            sm4_op_cb(&b, 0, 18u, SM4_SWIZ_ZZZZ);
            sm4_end_ins(&b, p);
        }
        ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_FOG_PSIZE, 0x1u,
                    D3D10_SB_OPERAND_TYPE_TEMP, 13u, SM4_SWIZ_XXXX);
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_FOG_PSIZE, 0xEu);
        sm4_op_imm4f(&b, 0.0f, 1.0f, 0.0f, 1.0f);
        sm4_end_ins(&b, p);
    }
    if (k->psInMask & (1u << TR9_LINK_EXTRA0)) {
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_EXTRA0, 0xFu);
        sm4_op_imm4f(&b, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(&b, p);
    }
    if (k->psInMask & (1u << (TR9_LINK_EXTRA0 + 1u))) {
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, TR9_LINK_EXTRA0 + 1u, 0xFu);
        sm4_op_imm4f(&b, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(&b, p);
    }

    UINT retPos = sm4_begin_ins(&b, D3D10_SB_OPCODE_RET, 0);
    sm4_end_ins(&b, retPos);
#undef FF_IN_TYPE
#undef FF_IN_REG

    void *dxbc = sm4_finalize_dxbc(&b, FALSE, pcbOut);
    sm4_free(&b);
    return dxbc;
}

static void ff_ps_load_arg(SM4Buf *b, UINT rOut, UINT arg, UINT stage,
                           UINT rCur, UINT rTmp, UINT rTex)
{
    UINT src = arg & D3DTA_SELECTMASK;
    BOOL comp = !!(arg & D3DTA_COMPLEMENT);
    BOOL alphaRep = !!(arg & D3DTA_ALPHAREPLICATE);

    if (src == D3DTA_DIFFUSE) {
        ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, 0xFu,
                    D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_COLOR0, SM4_SWIZ_XYZW);
    } else if (src == D3DTA_TEXTURE) {
        ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, 0xFu,
                    D3D10_SB_OPERAND_TYPE_TEMP, rTex, SM4_SWIZ_XYZW);
    } else if (src == D3DTA_TFACTOR) {
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, 0xFu);
        sm4_op_cb(b, 2, 2u, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
    } else if (src == D3DTA_CONSTANT) {
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, 0xFu);
        sm4_op_cb(b, 2, 3u + stage, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
    } else if (src == D3DTA_SPECULAR) {
        ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, 0xFu,
                    D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_COLOR1, SM4_SWIZ_XYZW);
    } else if (src == D3DTA_TEMP) {
        ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, 0xFu,
                    D3D10_SB_OPERAND_TYPE_TEMP, rTmp, SM4_SWIZ_XYZW);
    } else {
        /* D3DTA_CURRENT */
        ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, 0xFu,
                    D3D10_SB_OPERAND_TYPE_TEMP, rCur, SM4_SWIZ_XYZW);
    }

    if (alphaRep) {
        ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, 0xFu,
                    D3D10_SB_OPERAND_TYPE_TEMP, rOut, SM4_SWIZ_WWWW);
    }
    if (comp) {
        UINT p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, 0xFu);
        sm4_op_src_mod(b, D3D10_SB_OPERAND_TYPE_TEMP, rOut, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
        sm4_op_imm4f(b, 1.0f, 1.0f, 1.0f, 1.0f);
        sm4_end_ins(b, p);
    }
}

static void ff_ps_emit_op(SM4Buf *b, UINT op, UINT rDst, UINT mask,
                          UINT rA1, UINT rA2, UINT rA0, UINT rCur)
{
    UINT p;
    switch (op) {
    case D3DTOP_SELECTARG1:
        ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        break;
    case D3DTOP_SELECTARG2:
        ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW);
        break;
    case D3DTOP_MODULATE:
    case D3DTOP_MODULATE2X:
    case D3DTOP_MODULATE4X:
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
        if (op != D3DTOP_MODULATE) {
            FLOAT sc = (op == D3DTOP_MODULATE2X) ? 2.0f : 4.0f;
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, D3D10_SB_INSTRUCTION_SATURATE_MASK);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, SM4_SWIZ_XYZW);
            sm4_op_imm4f(b, sc, sc, sc, sc);
            sm4_end_ins(b, p);
        }
        break;
    case D3DTOP_ADD:
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
        break;
    case D3DTOP_SUBTRACT:
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        sm4_op_src_mod(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
        sm4_end_ins(b, p);
        break;
    case D3DTOP_ADDSMOOTH:
        /* a1 + a2 - a1*a2 */
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src_mod(b, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
        break;
    case D3DTOP_MULTIPLYADD:
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA0, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
        break;
    case D3DTOP_LERP: {
        UINT rDiff = 10u;
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDiff, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        sm4_op_src_mod(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
        sm4_end_ins(b, p);
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA0, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDiff, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
        break;
    }
    case D3DTOP_BLENDTEXTUREALPHA:
    case D3DTOP_BLENDDIFFUSEALPHA:
    case D3DTOP_BLENDCURRENTALPHA:
    case D3DTOP_BLENDFACTORALPHA: {
        /* a1*factor + a2*(1-factor) */
        UINT rF = 10u, rD = 11u;
        if (op == D3DTOP_BLENDDIFFUSEALPHA)
            ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rF, 0xFu, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_COLOR0, SM4_SWIZ_WWWW);
        else if (op == D3DTOP_BLENDCURRENTALPHA)
            ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rF, 0xFu, D3D10_SB_OPERAND_TYPE_TEMP, rCur, SM4_SWIZ_WWWW);
        else if (op == D3DTOP_BLENDFACTORALPHA) {
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MOV, 0);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rF, 0xFu);
            sm4_op_cb(b, 2, 2u, SM4_SWIZ_WWWW);
            sm4_end_ins(b, p);
        } else {
            /* rA0 holds texture or use r6 (rTex) */
            ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rF, 0xFu, D3D10_SB_OPERAND_TYPE_TEMP, 6u, SM4_SWIZ_WWWW);
        }
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rD, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        sm4_op_src_mod(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
        sm4_end_ins(b, p);
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_MAD, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rF, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rD, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
        break;
    }
    case D3DTOP_ADDSIGNED:
    case D3DTOP_ADDSIGNED2X:
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, 0);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rA2, SM4_SWIZ_XYZW);
        sm4_end_ins(b, p);
        p = sm4_begin_ins(b, D3D10_SB_OPCODE_ADD, (op == D3DTOP_ADDSIGNED) ? D3D10_SB_INSTRUCTION_SATURATE_MASK : 0);
        sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
        sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, SM4_SWIZ_XYZW);
        sm4_op_imm4f(b, -0.5f, -0.5f, -0.5f, -0.5f);
        sm4_end_ins(b, p);
        if (op == D3DTOP_ADDSIGNED2X) {
            p = sm4_begin_ins(b, D3D10_SB_OPCODE_MUL, D3D10_SB_INSTRUCTION_SATURATE_MASK);
            sm4_op_dst(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask);
            sm4_op_src(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, SM4_SWIZ_XYZW);
            sm4_op_imm4f(b, 2.0f, 2.0f, 2.0f, 2.0f);
            sm4_end_ins(b, p);
        }
        break;
    default:
        ff_emit_mov(b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, mask, D3D10_SB_OPERAND_TYPE_TEMP, rA1, SM4_SWIZ_XYZW);
        break;
    }
}

static void *tr9_compile_ff_ps(const TR9_FF_PS_KEY *k, SIZE_T *pcbOut)
{
    SM4Buf b;
    sm4_init(&b, 1024);
    sm4_emit(&b, 0);
    sm4_emit(&b, 0);

    sm4_dcl_global_flags(&b);
    sm4_dcl_cb(&b, 2, 11u, FALSE);

    for (UINT s = 0; s < k->numStages; ++s) {
        sm4_dcl_sampler(&b, s, FALSE);
        sm4_dcl_resource(&b, s, k->texDim[s]);
    }

    sm4_dcl_input_ps(&b, TR9_LINK_COLOR0, 0xFu, D3D10_SB_INTERPOLATION_LINEAR);
    if (k->hasSpecular || k->specularEnable)
        sm4_dcl_input_ps(&b, TR9_LINK_COLOR1, 0xFu, D3D10_SB_INTERPOLATION_LINEAR);
    for (UINT s = 0; s < k->numStages; ++s)
        sm4_dcl_input_ps(&b, TR9_LINK_TEX0 + s, 0xFu, D3D10_SB_INTERPOLATION_LINEAR);
    if (k->fogMode != 0)
        sm4_dcl_input_ps(&b, TR9_LINK_FOG_PSIZE, 0xFu, D3D10_SB_INTERPOLATION_LINEAR);

    sm4_dcl_output(&b, 0u, 0xFu);
    sm4_dcl_temps(&b, 12u);

    /* r0 = CURRENT (start with DIFFUSE), r1 = TEMP, r2 = result */
    ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0xFu,
                D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_COLOR0, SM4_SWIZ_XYZW);
    ff_emit_mov_imm4(&b, 1u, 0xFu, 0.0f, 0.0f, 0.0f, 0.0f);

    for (UINT s = 0; s < k->numStages; ++s) {
        /* r6 = sample(tS, sS) */
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_SAMPLE, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 6u, 0xFu);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_TEX0 + s, SM4_SWIZ_XYZW);
        sm4_op_resource(&b, s);
        sm4_op_sampler(&b, s);
        sm4_end_ins(&b, p);
        if (k->opaqueTexMask & (1u << s))
            ff_emit_mov_imm4(&b, 6u, 0x8u, 0.0f, 0.0f, 0.0f, 1.0f);

        UINT rDst = (k->resultArg[s] == 1) ? 1u : 0u;
        ff_ps_load_arg(&b, 3u, k->colorArg1[s], s, 0u, 1u, 6u);
        ff_ps_load_arg(&b, 4u, k->colorArg2[s], s, 0u, 1u, 6u);
        ff_ps_load_arg(&b, 5u, k->colorArg0[s], s, 0u, 1u, 6u);
        ff_ps_emit_op(&b, k->colorOp[s], 2u, 0x7u, 3u, 4u, 5u, 0u);

        if (k->alphaOp[s] != D3DTOP_DISABLE) {
            ff_ps_load_arg(&b, 7u, k->alphaArg1[s], s, 0u, 1u, 6u);
            ff_ps_load_arg(&b, 8u, k->alphaArg2[s], s, 0u, 1u, 6u);
            ff_ps_load_arg(&b, 9u, k->alphaArg0[s], s, 0u, 1u, 6u);
            ff_ps_emit_op(&b, k->alphaOp[s], 2u, 0x8u, 7u, 8u, 9u, 0u);
        } else {
            ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, 2u, 0x8u,
                        D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        }
        ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_TEMP, rDst, 0xFu,
                    D3D10_SB_OPERAND_TYPE_TEMP, 2u, SM4_SWIZ_XYZW);
    }

    if (k->specularEnable) {
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_ADD, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x7u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_COLOR1, SM4_SWIZ_XYZW);
        sm4_end_ins(&b, p);
    }

    if (k->fogMode != 0) {
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, D3D10_SB_INSTRUCTION_SATURATE_MASK);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 3u, 0x1u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, TR9_LINK_FOG_PSIZE, SM4_SWIZ_XXXX);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_ADD, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, 0x7u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_op_cb_mod(&b, 2, 1u, SM4_SWIZ_XYZW, D3D10_SB_OPERAND_MODIFIER_NEG);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MAD, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x7u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 3u, SM4_SWIZ_XXXX);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 4u, SM4_SWIZ_XYZW);
        sm4_op_cb(&b, 2, 1u, SM4_SWIZ_XYZW);
        sm4_end_ins(&b, p);
    }

    if (k->alphaFunc != 0 && k->alphaFunc != D3DCMP_ALWAYS) {
        if (k->alphaFunc == D3DCMP_NEVER) {
            UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_DISCARD,
                             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_NONZERO));
            sm4_op_imm1(&b, 1u);
            sm4_end_ins(&b, p);
        } else {
            UINT cmpOp = D3D10_SB_OPCODE_LT;
            BOOL swap = FALSE;
            switch (k->alphaFunc) {
            case D3DCMP_LESS:         cmpOp = D3D10_SB_OPCODE_LT; break;
            case D3DCMP_EQUAL:        cmpOp = D3D10_SB_OPCODE_EQ; break;
            case D3DCMP_LESSEQUAL:    cmpOp = D3D10_SB_OPCODE_GE; swap = TRUE; break;
            case D3DCMP_GREATER:      cmpOp = D3D10_SB_OPCODE_LT; swap = TRUE; break;
            case D3DCMP_NOTEQUAL:     cmpOp = D3D10_SB_OPCODE_NE; break;
            case D3DCMP_GREATEREQUAL: cmpOp = D3D10_SB_OPCODE_GE; break;
            }
            UINT p = sm4_begin_ins(&b, cmpOp, 0);
            sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 3u, 0x1u);
            if (!swap) {
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_WWWW);
                sm4_op_cb(&b, 2, 0u, SM4_SWIZ_XXXX);
            } else {
                sm4_op_cb(&b, 2, 0u, SM4_SWIZ_XXXX);
                sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_WWWW);
            }
            sm4_end_ins(&b, p);
            p = sm4_begin_ins(&b, D3D10_SB_OPCODE_DISCARD,
                             ENCODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(D3D10_SB_INSTRUCTION_TEST_ZERO));
            sm4_op_src_select1(&b, D3D10_SB_OPERAND_TYPE_TEMP, 3u, 0u, D3D10_SB_OPERAND_MODIFIER_NONE);
            sm4_end_ins(&b, p);
        }
    }

    ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, 0u, 0xFu,
                D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
    UINT retPos = sm4_begin_ins(&b, D3D10_SB_OPCODE_RET, 0);
    sm4_end_ins(&b, retPos);

    void *dxbc = sm4_finalize_dxbc(&b, TRUE, pcbOut);
    sm4_free(&b);
    return dxbc;
}

#ifndef TR9_XP_STANDALONE
TR9_FF_VS_ENTRY *tr9_ff_get_vs(TRITON_DEVICE9 *dev, const TR9_FF_VS_KEY *key)
{
    UINT lru = 0;
    for (UINT i = 0; i < TR9_FF_CACHE_CAP; ++i) {
        if (dev->ffVsCache[i].pVS && memcmp(&dev->ffVsCache[i].key, key, sizeof(*key)) == 0) {
            dev->ffVsCache[i].lastUse = ++dev->cacheClock;
            return &dev->ffVsCache[i];
        }
        if (!dev->ffVsCache[i].pVS) { lru = i; break; }
        if (dev->ffVsCache[i].lastUse < dev->ffVsCache[lru].lastUse) lru = i;
    }

    SIZE_T cb = 0;
    void *dxbc = tr9_compile_ff_vs(key, &cb);
    if (!dxbc) return NULL;

    /* Reconcile VS ISGN component types when integer vertex formats are bound
     * (matching tr9_shader_get_vs for UBYTE4 / SHORT2 / SHORT4 / UDEC3 / DEC3N). */
    {
        BOOL anyNonFloat = FALSE;
        unsigned char compReg[32];
        memset(compReg, 0, sizeof(compReg));
        for (UINT r = 0; r < 12u; ++r) {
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
        TR9_LOG("FF CreateVertexShader failed hr=0x%08x", (unsigned)hr);
        HeapFree(GetProcessHeap(), 0, dxbc);
        return NULL;
    }

    TR9_FF_VS_ENTRY *e = &dev->ffVsCache[lru];
    if (e->pVS) ID3D11VertexShader_Release(e->pVS);
    if (e->pDxbc) HeapFree(GetProcessHeap(), 0, e->pDxbc);
    e->key = *key;
    e->pVS = pVS;
    e->pDxbc = dxbc;
    e->cbDxbc = cb;
    e->inSigHash = tr9_fnv1a(dxbc, cb < 512 ? cb : 512);
    e->lastUse = ++dev->cacheClock;
    return e;
}

TR9_FF_PS_ENTRY *tr9_ff_get_ps(TRITON_DEVICE9 *dev, const TR9_FF_PS_KEY *key)
{
    UINT lru = 0;
    for (UINT i = 0; i < TR9_FF_CACHE_CAP; ++i) {
        if (dev->ffPsCache[i].pPS && memcmp(&dev->ffPsCache[i].key, key, sizeof(*key)) == 0) {
            dev->ffPsCache[i].lastUse = ++dev->cacheClock;
            return &dev->ffPsCache[i];
        }
        if (!dev->ffPsCache[i].pPS) { lru = i; break; }
        if (dev->ffPsCache[i].lastUse < dev->ffPsCache[lru].lastUse) lru = i;
    }

    SIZE_T cb = 0;
    void *dxbc = tr9_compile_ff_ps(key, &cb);
    if (!dxbc) return NULL;
    ID3D11PixelShader *pPS = NULL;
    HRESULT hr = ID3D11Device1_CreatePixelShader(dev->pDev1, dxbc, cb, NULL, &pPS);
    HeapFree(GetProcessHeap(), 0, dxbc);
    if (FAILED(hr) || !pPS) {
        TR9_LOG("FF CreatePixelShader failed hr=0x%08x", (unsigned)hr);
        return NULL;
    }

    TR9_FF_PS_ENTRY *e = &dev->ffPsCache[lru];
    if (e->pPS) ID3D11PixelShader_Release(e->pPS);
    e->key = *key;
    e->pPS = pPS;
    e->lastUse = ++dev->cacheClock;
    return e;
}

void tr9_ff_clear_cache(TRITON_DEVICE9 *dev)
{
    for (UINT i = 0; i < TR9_FF_CACHE_CAP; ++i) {
        if (dev->ffVsCache[i].pVS) ID3D11VertexShader_Release(dev->ffVsCache[i].pVS);
        if (dev->ffVsCache[i].pDxbc) HeapFree(GetProcessHeap(), 0, dev->ffVsCache[i].pDxbc);
        if (dev->ffPsCache[i].pPS) ID3D11PixelShader_Release(dev->ffPsCache[i].pPS);
    }
    memset(dev->ffVsCache, 0, sizeof(dev->ffVsCache));
    memset(dev->ffPsCache, 0, sizeof(dev->ffPsCache));
}

#endif /* !TR9_XP_STANDALONE */

void *tr9_test_compile_ff_dxbc(BOOL isPS, const TR9_FF_VS_KEY *vsKey, const TR9_FF_PS_KEY *psKey, SIZE_T *pcbOut)
{
    return isPS ? tr9_compile_ff_ps(psKey, pcbOut) : tr9_compile_ff_vs(vsKey, pcbOut);
}

/* Helper shaders for GPU Blt and sub-rect Clear/ColorFill (compiled via SM4 emitter) */
void *tr9_test_compile_helper_dxbc(UINT which, SIZE_T *pcbOut)
{
    SM4Buf b;
    void *dxbc = NULL;
    if (which == 0) {
        /* 1. Clear / Blit VS: SV_VertexID (0,1,2) -> fullscreen triangle, z = cb0[0].x */
        sm4_init(&b, 256);
        sm4_emit(&b, 0); sm4_emit(&b, 0);
        sm4_dcl_global_flags(&b);
        sm4_dcl_cb(&b, 0, 1u, FALSE);
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_DCL_INPUT_SGV, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_INPUT, 0u, 0x1u);
        sm4_emit(&b, ENCODE_D3D10_SB_NAME(D3D10_SB_NAME_VERTEX_ID));
        sm4_end_ins(&b, p);
        sm4_dcl_output_siv(&b, 0u, 0xFu, D3D10_SB_NAME_POSITION);
        sm4_dcl_output(&b, 1u, 0x3u);
        sm4_dcl_temps(&b, 1u);

        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_ISHL, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x1u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, 0u, SM4_SWIZ_XXXX);
        sm4_op_imm4(&b, 1u, 0u, 0u, 0u);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_AND, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x1u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XXXX);
        sm4_op_imm4(&b, 2u, 0u, 0u, 0u);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_AND, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x2u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, 0u, SM4_SWIZ_XXXX);
        sm4_op_imm4(&b, 0u, 2u, 0u, 0u);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_UTOF, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x3u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MAD, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, 0u, 0x3u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_op_imm4f(&b, 2.0f, -2.0f, 0.0f, 0.0f);
        sm4_op_imm4f(&b, -1.0f, 1.0f, 0.0f, 0.0f);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, 0u, 0x4u);
        sm4_op_cb(&b, 0, 0u, SM4_SWIZ_XXXX);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, 0u, 0x8u);
        sm4_op_imm4f(&b, 0.0f, 0.0f, 0.0f, 1.0f);
        sm4_end_ins(&b, p);
        ff_emit_mov(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, 1u, 0x3u,
                    D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_RET, 0);
        sm4_end_ins(&b, p);

        dxbc = sm4_finalize_dxbc(&b, FALSE, pcbOut);
        sm4_free(&b);
    } else if (which == 1) {
        /* 2. Blit PS: sample_l t0, s0 at v1.xy * cb0[0].xy + cb0[0].zw */
        sm4_init(&b, 256);
        sm4_emit(&b, 0); sm4_emit(&b, 0);
        sm4_dcl_global_flags(&b);
        sm4_dcl_cb(&b, 0, 1u, FALSE);
        sm4_dcl_sampler(&b, 0u, FALSE);
        sm4_dcl_resource(&b, 0u, 0u);
        sm4_dcl_input_ps(&b, 1u, 0x3u, D3D10_SB_INTERPOLATION_LINEAR);
        sm4_dcl_output(&b, 0u, 0xFu);
        sm4_dcl_temps(&b, 1u);

        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MAD, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, 0x3u);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_INPUT, 1u, SM4_SWIZ_XYZW);
        sm4_op_cb(&b, 0, 0u, SM4_SWIZ_XYZW);
        sm4_op_cb(&b, 0, 0u, SM4_SWIZ(2, 3, 2, 3));
        sm4_end_ins(&b, p);

        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_SAMPLE_L, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, 0u, 0xFu);
        sm4_op_src(&b, D3D10_SB_OPERAND_TYPE_TEMP, 0u, SM4_SWIZ_XYZW);
        sm4_op_resource(&b, 0u);
        sm4_op_sampler(&b, 0u);
        sm4_op_imm1(&b, 0u);
        sm4_end_ins(&b, p);

        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_RET, 0);
        sm4_end_ins(&b, p);

        dxbc = sm4_finalize_dxbc(&b, TRUE, pcbOut);
        sm4_free(&b);
    } else if (which == 2) {
        /* 3. Solid Clear PS: outputs cb0[0] */
        sm4_init(&b, 128);
        sm4_emit(&b, 0); sm4_emit(&b, 0);
        sm4_dcl_global_flags(&b);
        sm4_dcl_cb(&b, 0, 1u, FALSE);
        sm4_dcl_output(&b, 0u, 0xFu);
        UINT p = sm4_begin_ins(&b, D3D10_SB_OPCODE_MOV, 0);
        sm4_op_dst(&b, D3D10_SB_OPERAND_TYPE_OUTPUT, 0u, 0xFu);
        sm4_op_cb(&b, 0, 0u, SM4_SWIZ_XYZW);
        sm4_end_ins(&b, p);
        p = sm4_begin_ins(&b, D3D10_SB_OPCODE_RET, 0);
        sm4_end_ins(&b, p);

        dxbc = sm4_finalize_dxbc(&b, TRUE, pcbOut);
        sm4_free(&b);
    }
    return dxbc;
}

#ifndef TR9_XP_STANDALONE
BOOL tr9_create_helper_shaders(TRITON_DEVICE9 *dev)
{
    if (!dev || !dev->pDev1) return FALSE;
    SIZE_T cb = 0;

    void *dxbc0 = tr9_test_compile_helper_dxbc(0, &cb);
    if (dxbc0) {
        ID3D11Device1_CreateVertexShader(dev->pDev1, dxbc0, cb, NULL, &dev->pBlitVS);
        HeapFree(GetProcessHeap(), 0, dxbc0);
    }
    void *dxbc1 = tr9_test_compile_helper_dxbc(1, &cb);
    if (dxbc1) {
        ID3D11Device1_CreatePixelShader(dev->pDev1, dxbc1, cb, NULL, &dev->pBlitPS);
        HeapFree(GetProcessHeap(), 0, dxbc1);
    }
    void *dxbc2 = tr9_test_compile_helper_dxbc(2, &cb);
    if (dxbc2) {
        ID3D11Device1_CreatePixelShader(dev->pDev1, dxbc2, cb, NULL, &dev->pClearPS);
        HeapFree(GetProcessHeap(), 0, dxbc2);
    }

    return (dev->pBlitVS != NULL && dev->pBlitPS != NULL && dev->pClearPS != NULL);
}

#endif /* !TR9_XP_STANDALONE */
