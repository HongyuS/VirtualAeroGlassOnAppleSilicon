// SPDX-License-Identifier: MIT
// Standard <d3d9.h> XP SP3 test suite exercising local d3d9.dll:
//   Test 1: Fixed-function transformed XYZRHW | DIFFUSE (DrawPrimitiveUP)
//   Test 2: Fixed-function 3D XYZ | DIFFUSE + WVP + VB + Z-buffer occlusion
//   Test 3: Programmable SM2.0 vs_2_0 / ps_2_0 via Triton + PS constant tint
//   Test 4: 2D Texture + FF MODULATE + Point sampler + TRIANGLEFAN expansion
//   Test 5: Alpha Blend + Alpha Test + Scissor Rect
//   Test 6: Render-To-Texture (RTT) + IndexBuffer + DrawIndexedPrimitive
//   Test 7: Fixed-Function Directional Lighting + Material + Normals
//   Test 8: Programmable SM3.0 vs_3_0 / ps_3_0 texld + constant tint
//   Test 9: Sampled cube textures (A8R8G8B8, DXT1, DXT3) with mip 3
//   Test 10: SM1.1 VS+FFPS linkage, ps_1_1 tex t0 linkage, partial VB Lock

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d9.h>
#include <d3d9types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT);

#define WIN_W 384
#define WIN_H 384

struct VtxRhw    { float x, y, z, rhw; DWORD color; };
struct VtxRhwTex { float x, y, z, rhw; DWORD color; float u, v; };
struct Vtx3D     { float x, y, z; DWORD color; };
struct Vtx3DNorm { float x, y, z; float nx, ny, nz; };
struct Vtx3DTex  { float x, y, z; float u, v; };
struct Vtx3DTex3 { float x, y, z; float u, v, w; };

/* Helper macros for clean, exact D3D9 shader token streams */
#define D9_REG(type, num) \
    (0x80000000u | \
     (((DWORD)(type) << D3DSP_REGTYPE_SHIFT) & D3DSP_REGTYPE_MASK) | \
     (((DWORD)(type) << D3DSP_REGTYPE_SHIFT2) & D3DSP_REGTYPE_MASK2) | \
     ((DWORD)(num) & D3DSP_REGNUM_MASK))
#define D9_DST(type, num, mask) (D9_REG(type, num) | (((DWORD)(mask) & 0xFu) << 16))
#define D9_SRC(type, num)       (D9_REG(type, num) | D3DVS_NOSWIZZLE)
#define D9_OP(op, len)          ((DWORD)(op) | (((DWORD)(len) & 0xFu) << D3DSI_INSTLENGTH_SHIFT))
#define D9_DCL_USAGE(u, idx)    (0x80000000u | ((DWORD)(u) & D3DSP_DCL_USAGE_MASK) | \
                                 (((DWORD)(idx) << D3DSP_DCL_USAGEINDEX_SHIFT) & D3DSP_DCL_USAGEINDEX_MASK))
#define D9_DCL_TEX(tt)          (0x80000000u | (DWORD)(tt))

/* SM2.0 VS: add oPos, v0, c0; mov oD0, v1 */
static const DWORD kVS20_PassOffset[] = {
    D3DVS_VERSION(2, 0),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_COLOR, 0),    D9_DST(D3DSPR_INPUT, 1, 0xF),
    D9_OP(D3DSIO_ADD, 3), D9_DST(D3DSPR_RASTOUT, D3DSRO_POSITION, 0xF), D9_SRC(D3DSPR_INPUT, 0), D9_SRC(D3DSPR_CONST, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_ATTROUT, 0, 0xF), D9_SRC(D3DSPR_INPUT, 1),
    D3DVS_END()
};

/* SM2.0 VS: mov r0, c0; rep i0; add r0, r0, c1; endrep; if b0; add r0, r0, c2; endif; mov oPos, v0; mov oD0, r0 */
static const DWORD kVS20_IntBool[] = {
    D3DVS_VERSION(2, 0),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_CONST, 0),
    D9_OP(D3DSIO_REP, 1), D9_SRC(D3DSPR_CONSTINT, 0),
    D9_OP(D3DSIO_ADD, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0), D9_SRC(D3DSPR_CONST, 1),
    D9_OP(D3DSIO_ENDREP, 0),
    D9_OP(D3DSIO_IF, 1),  D9_SRC(D3DSPR_CONSTBOOL, 0),
    D9_OP(D3DSIO_ADD, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0), D9_SRC(D3DSPR_CONST, 2),
    D9_OP(D3DSIO_ENDIF, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_RASTOUT, D3DSRO_POSITION, 0xF), D9_SRC(D3DSPR_INPUT, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_ATTROUT, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0),
    D3DVS_END()
};

/* SM2.0 PS: mul r0, v0, c0; mov oC0, r0 */
static const DWORD kPS20_Tint[] = {
    D3DPS_VERSION(2, 0),
    D9_OP(D3DSIO_DCL, 2), 0x80000000u, D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_MUL, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_INPUT, 0), D9_SRC(D3DSPR_CONST, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0),
    D3DPS_END()
};

/* SM3.0 VS: dcl_position v0; dcl_texcoord0 v1; dcl_position o0; dcl_texcoord0 o1; mov o0, v0; mov o1, v1 */
static const DWORD kVS30_Tex[] = {
    D3DVS_VERSION(3, 0),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_INPUT,  0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_TEXCOORD, 0), D9_DST(D3DSPR_INPUT,  1, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_OUTPUT, 0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_TEXCOORD, 0), D9_DST(D3DSPR_OUTPUT, 1, 0xF),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_OUTPUT, 0, 0xF), D9_SRC(D3DSPR_INPUT, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_OUTPUT, 1, 0xF), D9_SRC(D3DSPR_INPUT, 1),
    D3DVS_END()
};

/* SM1.1 VS (no oT0): dcl_position v0; dcl_color0 v1; mov oPos, v0; mov oD0, v1 */
static const DWORD kVS11_NoTex[] = {
    D3DVS_VERSION(1, 1),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_COLOR, 0),    D9_DST(D3DSPR_INPUT, 1, 0xF),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_RASTOUT, D3DSRO_POSITION, 0xF), D9_SRC(D3DSPR_INPUT, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_ATTROUT, 0, 0xF), D9_SRC(D3DSPR_INPUT, 1),
    D3DVS_END()
};

/* SM1.1 VS (with oT0): dcl_position v0; dcl_texcoord0 v1; mov oPos, v0; mov oT0, v1 */
static const DWORD kVS11_Tex[] = {
    D3DVS_VERSION(1, 1),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_TEXCOORD, 0), D9_DST(D3DSPR_INPUT, 1, 0xF),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_RASTOUT, D3DSRO_POSITION, 0xF), D9_SRC(D3DSPR_INPUT, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEXCRDOUT, 0, 0xF), D9_SRC(D3DSPR_INPUT, 1),
    D3DVS_END()
};

/* SM1.1 PS: tex t0; mov r0, t0 */
static const DWORD kPS11_Tex[] = {
    D3DPS_VERSION(1, 1),
    D9_OP(D3DSIO_TEX, 1), D9_DST(D3DSPR_TEXTURE, 0, 0xF),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_TEXTURE, 0),
    D3DPS_END()
};

/* SM2.0 VS: dcl_position v0; dcl_texcoord0 v1; mov oPos, v0; mov oT0, v1 */
static const DWORD kVS20_PosTex3[] = {
    D3DVS_VERSION(2, 0),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_TEXCOORD, 0), D9_DST(D3DSPR_INPUT, 1, 0xF),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_RASTOUT, D3DSRO_POSITION, 0xF), D9_SRC(D3DSPR_INPUT, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEXCRDOUT, 0, 0xF), D9_SRC(D3DSPR_INPUT, 1),
    D3DVS_END()
};

/* SM2.0 PS: dcl t0.xyz; dcl_volume s0; texld r0, t0, s0; mov oC0, r0 */
static const DWORD kPS20_VolTex[] = {
    D3DPS_VERSION(2, 0),
    D9_OP(D3DSIO_DCL, 2), 0x80000000u,               D9_DST(D3DSPR_TEXTURE, 0, 0x7),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_TEX(D3DSTT_VOLUME), D9_DST(D3DSPR_SAMPLER, 0, 0xF),
    D9_OP(D3DSIO_TEX, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_TEXTURE, 0), D9_SRC(D3DSPR_SAMPLER, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0),
    D3DPS_END()
};

/* SM1.1 VS: expp r0, c0.x; mul r0, r0, c1; mov oT2, r0 */
static const DWORD kVS11_Expp[] = {
    D3DVS_VERSION(1, 1),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_RASTOUT, D3DSRO_POSITION, 0xF), D9_SRC(D3DSPR_INPUT, 0),
    D9_OP(D3DSIO_EXPP, 2), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_REG(D3DSPR_CONST, 0) | D3DVS_X_X | D3DVS_Y_X | D3DVS_Z_X | D3DVS_W_X,
    D9_OP(D3DSIO_MUL, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0), D9_SRC(D3DSPR_CONST, 1),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEXCRDOUT, 2, 0xF), D9_SRC(D3DSPR_TEMP, 0),
    D3DVS_END()
};

/* SM1.4 PS: def c0, 0, 0, 0, 1; texcrd r0.rgb, t2.xyz; mov r0.a, c0.a */
static const DWORD kPS14_Texcrd[] = {
    D3DPS_VERSION(1, 4),
    D9_OP(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xF), 0u, 0u, 0u, 0x3F800000u,
    D9_OP(D3DSIO_TEXCOORD, 2), D9_DST(D3DSPR_TEMP, 0, 0x7), D9_SRC(D3DSPR_TEXTURE, 2),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEMP, 0, 0x8), D9_SRC(D3DSPR_CONST, 0),
    D3DPS_END()
};

/* SM3.0 PS: dcl_texcoord0 v0; dcl_2d s0; texld r0, v0, s0; mul r0, r0, c0; mov oC0, r0 */
static const DWORD kPS30_TexTint[] = {
    D3DPS_VERSION(3, 0),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_TEXCOORD, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_TEX(D3DSTT_2D),                  D9_DST(D3DSPR_SAMPLER, 0, 0xF),
    D9_OP(D3DSIO_TEX, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_INPUT, 0), D9_SRC(D3DSPR_SAMPLER, 0),
    D9_OP(D3DSIO_MUL, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0),  D9_SRC(D3DSPR_CONST, 0),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0),
    D3DPS_END()
};

/* SM3.0 PS: sample the highest D3D9 pixel sampler slot. */
static const DWORD kPS30_Tex15[] = {
    D3DPS_VERSION(3, 0),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_TEXCOORD, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_TEX(D3DSTT_2D), D9_DST(D3DSPR_SAMPLER, 15, 0xF),
    D9_OP(D3DSIO_TEX, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_INPUT, 0), D9_SRC(D3DSPR_SAMPLER, 15),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0),
    D3DPS_END()
};

/* SM3.0 vertex texture fetch into COLOR0. */
static const DWORD kVS30_Fetch[] = {
    D3DVS_VERSION(3, 0),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_TEXCOORD, 0), D9_DST(D3DSPR_INPUT, 1, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_POSITION, 0), D9_DST(D3DSPR_OUTPUT, 0, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_COLOR, 0), D9_DST(D3DSPR_OUTPUT, 1, 0xF),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_TEX(D3DSTT_2D), D9_DST(D3DSPR_SAMPLER, 3, 0xF),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_OUTPUT, 0, 0xF), D9_SRC(D3DSPR_INPUT, 0),
    D9_OP(D3DSIO_TEXLDL, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_INPUT, 1), D9_SRC(D3DSPR_SAMPLER, 3),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_OUTPUT, 1, 0xF), D9_SRC(D3DSPR_TEMP, 0),
    D3DVS_END()
};

static const DWORD kPS30_VertexColor[] = {
    D3DPS_VERSION(3, 0),
    D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_COLOR, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
    D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xF), D9_SRC(D3DSPR_INPUT, 0),
    D3DPS_END()
};

static void set_identity(D3DMATRIX *m) {
    memset(m, 0, sizeof(*m));
    m->m[0][0] = m->m[1][1] = m->m[2][2] = m->m[3][3] = 1.0f;
}

static bool sample_bb(IDirect3DDevice9 *dev, int x, int y, int *r, int *g, int *b) {
    IDirect3DSurface9 *bb = NULL;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return false;
    D3DLOCKED_RECT lr;
    if (FAILED(bb->LockRect(&lr, NULL, D3DLOCK_READONLY))) { bb->Release(); return false; }
    const unsigned char *p = (const unsigned char *)lr.pBits + y * lr.Pitch + x * 4;
    *b = p[0]; *g = p[1]; *r = p[2];
    bb->UnlockRect();
    bb->Release();
    return true;
}

static bool fill_float_surface(IDirect3DSurface9 *surface, UINT edge) {
    D3DLOCKED_RECT lock;
    if (FAILED(surface->LockRect(&lock, NULL, 0))) return false;
    for (UINT y = 0; y < edge; ++y) {
        float *row = (float *)((BYTE *)lock.pBits + y * lock.Pitch);
        for (UINT x = 0; x < edge; ++x) {
            row[x * 4 + 0] = 0.25f;
            row[x * 4 + 1] = 0.5f;
            row[x * 4 + 2] = 0.75f;
            row[x * 4 + 3] = 1.0f;
        }
    }
    return SUCCEEDED(surface->UnlockRect());
}

static IDirect3DTexture9 *make_quad_tex(IDirect3DDevice9 *dev) {
    IDirect3DTexture9 *tex = NULL;
    if (FAILED(dev->CreateTexture(64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, NULL)) || !tex)
        return NULL;
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(tex->LockRect(0, &lr, NULL, 0))) {
        for (int y = 0; y < 64; ++y) {
            DWORD *row = (DWORD *)((unsigned char *)lr.pBits + y * lr.Pitch);
            for (int x = 0; x < 64; ++x) {
                if (y < 32 && x < 32)      row[x] = 0xFFFF0000u; /* TL: Red */
                else if (y < 32)           row[x] = 0xFF00FF00u; /* TR: Green */
                else if (x < 32)           row[x] = 0xFF0000FFu; /* BL: Blue */
                else                       row[x] = 0xFFFFFF00u; /* BR: Yellow */
            }
        }
        tex->UnlockRect(0);
    }
    return tex;
}

static bool test_cube(IDirect3DDevice9 *dev, D3DFORMAT format) {
    static const DWORD colors[6] = {
        0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffff00, 0xffff00ff, 0xff00ffff
    };
    static const WORD colors565[6] = { 0xf800, 0x07e0, 0x001f, 0xffe0, 0xf81f, 0x07ff };
    const bool renderTarget = format == D3DFMT_R32F;
    const bool compressed = format == D3DFMT_DXT1 || format == D3DFMT_DXT3;
    const bool wide = format == D3DFMT_A16B16G16R16F || format == D3DFMT_A16B16G16R16;
    const UINT sampleMip = wide ? 2 : 3;
    IDirect3DCubeTexture9 *cube = NULL;
    HRESULT hr = dev->CreateCubeTexture(8, 4, renderTarget ? D3DUSAGE_RENDERTARGET : 0,
        format, renderTarget ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED, &cube, NULL);
    if (FAILED(hr) || !cube) {
        printf("Cube format %08lx CreateCubeTexture = %08lx\n", (DWORD)format, (DWORD)hr);
        return false;
    }
    bool ok = true;
    IDirect3DSurface9 *savedRT = NULL;
    if (renderTarget) ok = SUCCEEDED(dev->GetRenderTarget(0, &savedRT)) && savedRT;
    for (UINT face = 0; face < 6 && ok; ++face) {
        IDirect3DSurface9 *surface = NULL;
        D3DLOCKED_RECT lock;
        hr = cube->GetCubeMapSurface((D3DCUBEMAP_FACES)face, sampleMip, &surface);
        if (SUCCEEDED(hr) && renderTarget) {
            hr = dev->SetRenderTarget(0, surface);
            if (SUCCEEDED(hr)) {
                const D3DCOLOR color = 0xff000000u | ((face + 1) * 32u << 16);
                hr = dev->Clear(0, NULL, D3DCLEAR_TARGET, color, 1.0f, 0);
            }
        } else if (SUCCEEDED(hr)) {
            hr = surface->LockRect(&lock, NULL, 0);
        }
        if (SUCCEEDED(hr) && !renderTarget) {
            BYTE *data = (BYTE *)lock.pBits;
            if (compressed) {
                const UINT alpha = format == D3DFMT_DXT3 ? 8 : 0;
                memset(data, 0xff, alpha);
                memset(data + alpha, 0, 8);
                memcpy(data + alpha, &colors565[face], sizeof(WORD));
            } else if (wide) {
                // The axis sample lies between both columns of the 2x2 mip.
                const WORD one = format == D3DFMT_A16B16G16R16F ? 0x3c00 : 0xffff;
                const DWORD color = colors[face];
                const WORD row[8] = { 0, 0, 0, one,
                    (WORD)((color & 0xff0000u) ? one : 0), (WORD)((color & 0xff00u) ? one : 0),
                    (WORD)((color & 0xffu) ? one : 0), one };
                memcpy(data, row, sizeof(row));
                memcpy(data + lock.Pitch, row, sizeof(row));
            } else {
                memcpy(data, &colors[face], sizeof(DWORD));
            }
            hr = surface->UnlockRect();
        }
        if (surface) surface->Release();
        ok = SUCCEEDED(hr);
    }
    if (savedRT) {
        ok = SUCCEEDED(dev->SetRenderTarget(0, savedRT)) && ok;
        savedRT->Release();
    }
    DWORD minFilter = D3DTEXF_POINT, magFilter = D3DTEXF_POINT, mipFilter = D3DTEXF_NONE;
    if (renderTarget || wide) {
        dev->GetSamplerState(0, D3DSAMP_MINFILTER, &minFilter);
        dev->GetSamplerState(0, D3DSAMP_MAGFILTER, &magFilter);
        dev->GetSamplerState(0, D3DSAMP_MIPFILTER, &mipFilter);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, wide ? D3DTEXF_LINEAR : D3DTEXF_POINT);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, wide ? D3DTEXF_LINEAR : D3DTEXF_POINT);
        dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT);
    }
    dev->SetVertexShader(NULL);
    dev->SetPixelShader(NULL);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dev->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, sampleMip);
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE3(0));
    ok = SUCCEEDED(dev->SetTexture(0, cube)) && ok;
    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0);
    if (ok && SUCCEEDED(dev->BeginScene())) {
        for (UINT face = 0; face < 6; ++face) {
            const float x = 16.0f + (face % 3) * 112.0f;
            const float y = 16.0f + (face / 3) * 112.0f;
            const float dir = (face & 1) ? -1.0f : 1.0f;
            const float u = face < 2 ? dir : 0.0f;
            const float v = face >= 2 && face < 4 ? dir : 0.0f;
            const float w = face >= 4 ? dir : 0.0f;
            struct Vertex { float x, y, z, rhw, u, v, w; } verts[] = {
                {x, y, 0.5f, 1, u, v, w}, {x + 96, y, 0.5f, 1, u, v, w},
                {x + 96, y + 96, 0.5f, 1, u, v, w}, {x, y + 96, 0.5f, 1, u, v, w}
            };
            ok = SUCCEEDED(dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, verts, sizeof(Vertex))) && ok;
        }
        ok = SUCCEEDED(dev->EndScene()) && ok;
    } else ok = false;
    ok = SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) && ok;
    for (UINT face = 0; face < 6 && ok; ++face) {
        int r = 0, g = 0, b = 0;
        const DWORD color = renderTarget ? (face + 1) * 32u << 16 : colors[face];
        const UINT divisor = wide ? 2 : 1;
        ok = sample_bb(dev, 64 + (face % 3) * 112, 64 + (face / 3) * 112, &r, &g, &b) &&
             abs(r - (int)(((color >> 16) & 255) / divisor)) <= 4 &&
             abs(g - (int)(((color >> 8) & 255) / divisor)) <= 4 &&
             abs(b - (int)((color & 255) / divisor)) <= 4;
        if (!ok) printf("Cube format %08lx face %u: (%d,%d,%d)\n", (DWORD)format, face, r, g, b);
    }
    dev->SetTexture(0, NULL);
    cube->Release();
    dev->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);
    if (renderTarget || wide) {
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, minFilter);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, magFilter);
        dev->SetSamplerState(0, D3DSAMP_MIPFILTER, mipFilter);
    }
    printf("Cube format %08lx: %s\n", (DWORD)format, ok ? "PASS" : "FAIL");
    return ok;
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

int main(int argc, char **argv) {
    int hold_sec = 0;
    bool caps_only = false;
    bool system_runtime = false;
    bool large_present = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--hold") && i + 1 < argc) hold_sec = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--caps-only")) caps_only = true;
        else if (!strcmp(argv[i], "--system-runtime")) system_runtime = true;
        else if (!strcmp(argv[i], "--present-1280x800")) large_present = true;
    }

    const char *dll = "d3d9.dll";
    char system_dll[MAX_PATH];
    if (system_runtime) {
        UINT len = GetSystemDirectoryA(system_dll, MAX_PATH);
        if (!len || len >= MAX_PATH || len + sizeof("\\d3d9.dll") > MAX_PATH) {
            fprintf(stderr, "Cannot resolve the system d3d9.dll path\n");
            return 1;
        }
        memcpy(system_dll + len, "\\d3d9.dll", sizeof("\\d3d9.dll"));
        dll = system_dll;
    }
    HMODULE hMod = LoadLibraryA(dll);
    if (!hMod) { fprintf(stderr, "LoadLibrary(d3d9.dll) failed err=%lu\n", GetLastError()); return 1; }
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(hMod, path, MAX_PATH);
    printf("Loaded d3d9.dll: %s\n", path);

    PFN_Direct3DCreate9 pCreate = (PFN_Direct3DCreate9)GetProcAddress(hMod, "Direct3DCreate9");
    if (!pCreate) { fprintf(stderr, "Direct3DCreate9 not found\n"); return 2; }

    IDirect3D9 *d3d = pCreate(D3D_SDK_VERSION);
    if (!d3d) { fprintf(stderr, "Direct3DCreate9 returned NULL\n"); return 3; }
    if (caps_only) {
        D3DCAPS9 caps;
        memset(&caps, 0, sizeof(caps));
        HRESULT hr = d3d->GetDeviceCaps(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &caps);
        printf("GetDeviceCaps(adapter 0, HAL) = 0x%08lx\n", (unsigned long)hr);
        if (SUCCEEDED(hr)) {
            printf("Reported VS %u.%u, PS %u.%u\n",
                   (unsigned)D3DSHADER_VERSION_MAJOR(caps.VertexShaderVersion),
                   (unsigned)D3DSHADER_VERSION_MINOR(caps.VertexShaderVersion),
                   (unsigned)D3DSHADER_VERSION_MAJOR(caps.PixelShaderVersion),
                   (unsigned)D3DSHADER_VERSION_MINOR(caps.PixelShaderVersion));
        }
        d3d->Release();
        FreeLibrary(hMod);
        return FAILED(hr) ? 1 : 0;
    }
    D3DADAPTER_IDENTIFIER9 aid;
    d3d->GetAdapterIdentifier(0, 0, &aid);
    printf("Adapter: %s (%s)\n", aid.Description, aid.Driver);

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "XpD3D9TestCls";
    RegisterClassA(&wc);
    RECT wr = { 0, 0, WIN_W, WIN_H };
    AdjustWindowRect(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE);
    HWND hwnd = CreateWindowA("XpD3D9TestCls",
                              "XP D3D9.0c (Triton -> Neptune -> Metal)",
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                              40, 20, wr.right - wr.left, wr.bottom - wr.top,
                              NULL, NULL, wc.hInstance, NULL);

    D3DPRESENT_PARAMETERS pp;
    memset(&pp, 0, sizeof(pp));
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferWidth = large_present ? 1280 : WIN_W;
    pp.BackBufferHeight = large_present ? 800 : WIN_H;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    pp.hDeviceWindow = hwnd;

    IDirect3DDevice9 *dev = NULL;
    HRESULT hr = d3d->CreateDevice(0, D3DDEVTYPE_HAL, hwnd,
                                   D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    if (FAILED(hr) || !dev) {
        fprintf(stderr, "CreateDevice failed hr=0x%08lx\n", (unsigned long)hr);
        d3d->Release();
        return 4;
    }
    if (large_present) {
        int r = 0, g = 0, b = 0;
        const bool passed = SUCCEEDED(dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff336699, 1.0f, 0)) &&
                            SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) &&
                            sample_bb(dev, 1279, 799, &r, &g, &b) &&
                            r == 0x33 && g == 0x66 && b == 0x99;
        printf("1280x800 Present + last pixel (%d,%d,%d): %s\n", r, g, b,
               passed ? "PASS" : "FAIL");
        dev->Release();
        d3d->Release();
        DestroyWindow(hwnd);
        FreeLibrary(hMod);
        return passed ? 0 : 5;
    }
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);

    int r=0, g=0, b=0, r2=0, g2=0, b2=0, r3=0, g3=0, b3=0, r4=0, g4=0, b4=0;
    D3DMATRIX id; set_identity(&id);

    /* ---- Test 1: Fixed-function transformed XYZRHW | DIFFUSE ---- */
    static const VtxRhw v1[3] = {
        { 192.0f,  42.0f, 0.5f, 1.0f, 0xFFFF0000u },
        { 342.0f, 342.0f, 0.5f, 1.0f, 0xFF00FF00u },
        {  42.0f, 342.0f, 0.5f, 1.0f, 0xFF0000FFu },
    };
    dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF0A2828u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, v1, sizeof(VtxRhw));
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    sample_bb(dev, 8, 8, &r, &g, &b);
    sample_bb(dev, 192, 95, &r2, &g2, &b2);
    sample_bb(dev, 290, 300, &r3, &g3, &b3);
    bool ok1 = (g > r + 15 && b > r + 15) && (r2 > 160 && r2 > g2 + 80) && (g3 > 160 && g3 > r3 + 80);
    printf("Test1(FF-XYZRHW): bg=(%d,%d,%d) top=(%d,%d,%d) br=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, r3, g3, b3, ok1 ? "PASS" : "FAIL");

    /* ---- Test 2: FF 3D + WVP + VB + Z-buffer occlusion ---- */
    dev->SetTransform(D3DTS_WORLD, &id);
    dev->SetTransform(D3DTS_VIEW, &id);
    dev->SetTransform(D3DTS_PROJECTION, &id);
    dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);

    Vtx3D v2[9] = {
        {  0.00f,  0.60f, 0.3f, 0xFF00FF00u },
        {  0.55f, -0.50f, 0.3f, 0xFF00FF00u },
        { -0.55f, -0.50f, 0.3f, 0xFF00FF00u },
        { -0.85f,  0.85f, 0.8f, 0xFFFF0000u },
        {  0.85f,  0.85f, 0.8f, 0xFFFF0000u },
        {  0.85f, -0.85f, 0.8f, 0xFFFF0000u },
        { -0.85f,  0.85f, 0.8f, 0xFFFF0000u },
        {  0.85f, -0.85f, 0.8f, 0xFFFF0000u },
        { -0.85f, -0.85f, 0.8f, 0xFFFF0000u },
    };
    IDirect3DVertexBuffer9 *vb = NULL;
    dev->CreateVertexBuffer(sizeof(v2), 0, D3DFVF_XYZ | D3DFVF_DIFFUSE, D3DPOOL_DEFAULT, &vb, NULL);
    void *ptr = NULL;
    if (vb && SUCCEEDED(vb->Lock(0, 0, &ptr, 0))) {
        memcpy(ptr, v2, sizeof(v2));
        vb->Unlock();
    }
    dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF101020u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    dev->SetStreamSource(0, vb, 0, sizeof(Vtx3D));
    dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0, 3);
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    sample_bb(dev, 192, 192, &r, &g, &b);
    sample_bb(dev, 50, 50, &r2, &g2, &b2);
    bool ok2 = (g > 180 && r < 40) && (r2 > 180 && g2 < 40);
    printf("Test2(FF-3D+VB+ZBuf): center=(%d,%d,%d) outer=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, ok2 ? "PASS" : "FAIL");
    if (vb) vb->Release();

    /* ---- Test 3: Programmable SM2.0 VS/PS via Triton translator ---- */
    IDirect3DVertexShader9 *vs2 = NULL;
    IDirect3DPixelShader9 *ps2 = NULL;
    hr = dev->CreateVertexShader(kVS20_PassOffset, &vs2);
    if (SUCCEEDED(hr)) hr = dev->CreatePixelShader(kPS20_Tint, &ps2);

    static const Vtx3D v3[3] = {
        {  0.00f,  0.78f, 0.5f, 0xFFFF0000u },
        {  0.78f, -0.75f, 0.5f, 0xFF00FF00u },
        { -0.78f, -0.75f, 0.5f, 0xFF0000FFu },
    };
    const float vsOff[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
    const float psTint[4] = { 1.0f, 0.9f, 1.0f, 1.0f };

    dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF142448u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    dev->SetVertexShader(vs2);
    dev->SetPixelShader(ps2);
    dev->SetVertexShaderConstantF(0, vsOff, 1);
    dev->SetPixelShaderConstantF(0, psTint, 1);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, v3, sizeof(Vtx3D));
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    sample_bb(dev, 8, 8, &r, &g, &b);
    sample_bb(dev, 192, 95, &r2, &g2, &b2);
    sample_bb(dev, 285, 300, &r3, &g3, &b3);
    sample_bb(dev, 99, 300, &r4, &g4, &b4);
    bool ok3 = (vs2 && ps2) &&
               (b > r + 30 && b > 50) &&
               (r2 > 160 && r2 > g2 + 80) &&
               (g3 > 140 && g3 > r3 + 60) &&
               (b4 > 160 && b4 > r4 + 80);
    printf("Test3(SM2.0-VS/PS): bg=(%d,%d,%d) top=(%d,%d,%d) br=(%d,%d,%d) bl=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, r3, g3, b3, r4, g4, b4, ok3 ? "PASS" : "FAIL");
    dev->SetVertexShader(NULL);
    dev->SetPixelShader(NULL);

    /* ---- Test 4: 2D Texture + FF MODULATE + Point Sampler + TRIANGLEFAN ---- */
    IDirect3DTexture9 *quadTex = make_quad_tex(dev);
    static const VtxRhwTex v4[4] = {
        {  32.0f,  32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f },
        { 352.0f,  32.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f },
        { 352.0f, 352.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f },
        {  32.0f, 352.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f },
    };
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetTexture(0, quadTex);
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v4, sizeof(VtxRhwTex));
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    sample_bb(dev, 112, 112, &r, &g, &b);   /* TL: Red */
    sample_bb(dev, 272, 112, &r2, &g2, &b2);/* TR: Green */
    sample_bb(dev, 112, 272, &r3, &g3, &b3);/* BL: Blue */
    sample_bb(dev, 272, 272, &r4, &g4, &b4);/* BR: Yellow */
    bool ok4 = quadTex &&
               (r > 200 && g < 30 && b < 30) &&
               (g2 > 200 && r2 < 30 && b2 < 30) &&
               (b3 > 200 && r3 < 30 && g3 < 30) &&
               (r4 > 200 && g4 > 200 && b4 < 30);
    printf("Test4(Tex2D+FF+Fan): tl=(%d,%d,%d) tr=(%d,%d,%d) bl=(%d,%d,%d) br=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, r3, g3, b3, r4, g4, b4, ok4 ? "PASS" : "FAIL");
    dev->SetTexture(0, NULL);

    /* ---- Test 5: Alpha Blend + Alpha Test + Scissor Rect ---- */
    IDirect3DStateBlock9 *sb = NULL;
    dev->CreateStateBlock(D3DSBT_ALL, &sb);

    static const VtxRhw v5_blend[4] = {
        {   0.0f,   0.0f, 0.5f, 1.0f, 0x80FF0000u },
        { 384.0f,   0.0f, 0.5f, 1.0f, 0x80FF0000u },
        { 384.0f, 384.0f, 0.5f, 1.0f, 0x80FF0000u },
        {   0.0f, 384.0f, 0.5f, 1.0f, 0x80FF0000u },
    };
    static const VtxRhw v5_pass[4] = {
        { 128.0f, 160.0f, 0.5f, 1.0f, 0xC800FF00u }, /* alpha=200 > 128: PASS */
        { 192.0f, 160.0f, 0.5f, 1.0f, 0xC800FF00u },
        { 192.0f, 224.0f, 0.5f, 1.0f, 0xC800FF00u },
        { 128.0f, 224.0f, 0.5f, 1.0f, 0xC800FF00u },
    };
    static const VtxRhw v5_fail[4] = {
        { 192.0f, 160.0f, 0.5f, 1.0f, 0x4000FF00u }, /* alpha=64 <= 128: DISCARD */
        { 256.0f, 160.0f, 0.5f, 1.0f, 0x4000FF00u },
        { 256.0f, 224.0f, 0.5f, 1.0f, 0x4000FF00u },
        { 192.0f, 224.0f, 0.5f, 1.0f, 0x4000FF00u },
    };
    RECT sc = { 96, 96, 288, 288 };
    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000080u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    dev->SetScissorRect(&sc);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v5_blend, sizeof(VtxRhw));
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
    dev->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
    dev->SetRenderState(D3DRS_ALPHAREF, 128);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v5_pass, sizeof(VtxRhw));
    dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v5_fail, sizeof(VtxRhw));
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    sample_bb(dev, 32, 32, &r, &g, &b);     /* outside scissor: pure blue (0,0,128) */
    sample_bb(dev, 112, 112, &r2, &g2, &b2);/* inside scissor: blended purple (~128,0,64) */
    sample_bb(dev, 160, 192, &r3, &g3, &b3);/* alpha test pass: green (0,255,0) */
    sample_bb(dev, 224, 192, &r4, &g4, &b4);/* alpha test fail: stays purple (~128,0,64) */
    bool ok5 = (r < 20 && g < 20 && b > 100) &&
               (r2 > 95 && r2 < 165 && b2 > 40 && b2 < 95) &&
               (g3 > 200 && r3 < 30) &&
               (r4 > 95 && g4 < 30 && b4 > 40);
    printf("Test5(Blend+ATest+Scissor): out=(%d,%d,%d) in=(%d,%d,%d) pass=(%d,%d,%d) disc=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, r3, g3, b3, r4, g4, b4, ok5 ? "PASS" : "FAIL");
    if (sb) { sb->Apply(); sb->Release(); }

    /* ---- Test 6: Render-To-Texture + IndexBuffer + DrawIndexedPrimitive ---- */
    IDirect3DTexture9 *rttTex = NULL;
    IDirect3DSurface9 *rttSurf = NULL, *bbSurf = NULL;
    IDirect3DVertexBuffer9 *vb6 = NULL;
    IDirect3DIndexBuffer9 *ib6 = NULL;
    dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bbSurf);
    hr = dev->CreateTexture(128, 128, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                            D3DPOOL_DEFAULT, &rttTex, NULL);
    bool ok6 = false;
    if (SUCCEEDED(hr) && rttTex && SUCCEEDED(rttTex->GetSurfaceLevel(0, &rttSurf))) {
        static const VtxRhw rttTri[3] = {
            {  64.0f,  16.0f, 0.5f, 1.0f, 0xFFFFFF00u },
            { 112.0f, 112.0f, 0.5f, 1.0f, 0xFFFFFF00u },
            {  16.0f, 112.0f, 0.5f, 1.0f, 0xFFFFFF00u },
        };
        dev->SetRenderTarget(0, rttSurf);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF00DCE0u, 1.0f, 0);
        dev->BeginScene();
        dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, rttTri, sizeof(VtxRhw));
        dev->EndScene();

        dev->SetRenderTarget(0, bbSurf);
        static const VtxRhwTex q6[4] = {
            {  64.0f,  64.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f },
            { 320.0f,  64.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f },
            { 320.0f, 320.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f },
            {  64.0f, 320.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f },
        };
        static const WORD i6[6] = { 0, 1, 2, 0, 2, 3 };
        dev->CreateVertexBuffer(sizeof(q6), 0, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1, D3DPOOL_DEFAULT, &vb6, NULL);
        dev->CreateIndexBuffer(sizeof(i6), 0, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib6, NULL);
        void *p = NULL;
        if (vb6 && SUCCEEDED(vb6->Lock(0, 0, &p, 0))) { memcpy(p, q6, sizeof(q6)); vb6->Unlock(); }
        if (ib6 && SUCCEEDED(ib6->Lock(0, 0, &p, 0))) { memcpy(p, i6, sizeof(i6)); ib6->Unlock(); }

        dev->SetTexture(0, rttTex);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF141414u, 1.0f, 0);
        dev->BeginScene();
        dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
        dev->SetStreamSource(0, vb6, 0, sizeof(VtxRhwTex));
        dev->SetIndices(ib6);
        dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
        dev->EndScene();
        dev->Present(NULL, NULL, NULL, NULL);
        dev->SetTexture(0, NULL);

        sample_bb(dev, 16, 16, &r, &g, &b);     /* bg dark gray */
        sample_bb(dev, 80, 80, &r2, &g2, &b2);  /* RTT corner: cyan */
        sample_bb(dev, 192, 200, &r3, &g3, &b3);/* RTT center: yellow */
        ok6 = (r < 40 && g < 40 && b < 40) &&
              (r2 < 30 && g2 > 180 && b2 > 180) &&
              (r3 > 200 && g3 > 200 && b3 < 30);
    }
    printf("Test6(RTT+IB+DIP): bg=(%d,%d,%d) corner=(%d,%d,%d) center=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, r3, g3, b3, ok6 ? "PASS" : "FAIL");
    if (ib6) ib6->Release();
    if (vb6) vb6->Release();
    if (rttSurf) rttSurf->Release();
    if (rttTex) rttTex->Release();
    if (bbSurf) bbSurf->Release();

    /* ---- Test 7: Fixed-Function Directional Lighting ---- */
    D3DMATERIAL9 mat;
    memset(&mat, 0, sizeof(mat));
    mat.Diffuse.r = mat.Diffuse.g = mat.Diffuse.b = mat.Diffuse.a = 1.0f;
    mat.Ambient.r = mat.Ambient.g = mat.Ambient.b = mat.Ambient.a = 1.0f;
    D3DLIGHT9 lt;
    memset(&lt, 0, sizeof(lt));
    lt.Type = D3DLIGHT_DIRECTIONAL;
    lt.Diffuse.r = 1.0f; lt.Diffuse.g = 0.5f; lt.Diffuse.b = 0.0f; lt.Diffuse.a = 1.0f;
    lt.Direction.x = 0.0f; lt.Direction.y = 0.0f; lt.Direction.z = 1.0f;
    dev->SetTransform(D3DTS_WORLD, &id);
    dev->SetTransform(D3DTS_VIEW, &id);
    dev->SetTransform(D3DTS_PROJECTION, &id);
    dev->SetMaterial(&mat);
    dev->SetLight(0, &lt);
    dev->LightEnable(0, TRUE);
    dev->SetRenderState(D3DRS_LIGHTING, TRUE);
    dev->SetRenderState(D3DRS_COLORVERTEX, FALSE);
    dev->SetRenderState(D3DRS_AMBIENT, 0xFF101010u);

    static const Vtx3DNorm v7_lit[4] = {
        { -0.8f,  0.6f, 0.5f,  0.0f, 0.0f, -1.0f },
        { -0.1f,  0.6f, 0.5f,  0.0f, 0.0f, -1.0f },
        { -0.1f, -0.6f, 0.5f,  0.0f, 0.0f, -1.0f },
        { -0.8f, -0.6f, 0.5f,  0.0f, 0.0f, -1.0f },
    };
    static const Vtx3DNorm v7_dark[4] = {
        {  0.1f,  0.6f, 0.5f,  0.0f, 0.0f,  1.0f },
        {  0.8f,  0.6f, 0.5f,  0.0f, 0.0f,  1.0f },
        {  0.8f, -0.6f, 0.5f,  0.0f, 0.0f,  1.0f },
        {  0.1f, -0.6f, 0.5f,  0.0f, 0.0f,  1.0f },
    };
    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000020u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v7_lit, sizeof(Vtx3DNorm));
    dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v7_dark, sizeof(Vtx3DNorm));
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    sample_bb(dev, 110, 192, &r, &g, &b);   /* lit orange */
    sample_bb(dev, 274, 192, &r2, &g2, &b2);/* dark ambient */
    bool ok7 = (r > 200 && g > 95 && g < 165 && b < 40) &&
               (r2 < 40 && g2 < 40 && b2 < 40);
    printf("Test7(FF-Lighting): lit=(%d,%d,%d) dark=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, ok7 ? "PASS" : "FAIL");
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_COLORVERTEX, TRUE);

    /* ---- Test 8: Programmable SM3.0 VS/PS with texld + constant tint ---- */
    IDirect3DVertexShader9 *vs3 = NULL;
    IDirect3DPixelShader9 *ps3 = NULL;
    hr = dev->CreateVertexShader(kVS30_Tex, &vs3);
    if (SUCCEEDED(hr)) hr = dev->CreatePixelShader(kPS30_TexTint, &ps3);
    static const Vtx3DTex v8[4] = {
        { -0.82f,  0.82f, 0.5f, 0.0f, 0.0f },
        {  0.82f,  0.82f, 0.5f, 1.0f, 0.0f },
        {  0.82f, -0.82f, 0.5f, 1.0f, 1.0f },
        { -0.82f, -0.82f, 0.5f, 0.0f, 1.0f },
    };
    const float ps3Tint[4] = { 0.5f, 1.0f, 1.0f, 1.0f };
    dev->SetTexture(0, quadTex);
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101828u, 1.0f, 0);
    dev->BeginScene();
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    dev->SetVertexShader(vs3);
    dev->SetPixelShader(ps3);
    dev->SetPixelShaderConstantF(0, ps3Tint, 1);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v8, sizeof(Vtx3DTex));
    dev->EndScene();
    dev->Present(NULL, NULL, NULL, NULL);

    sample_bb(dev, 112, 112, &r, &g, &b);   /* TL: half-Red (~128,0,0) */
    sample_bb(dev, 272, 112, &r2, &g2, &b2);/* TR: Green (0,255,0) */
    sample_bb(dev, 112, 272, &r3, &g3, &b3);/* BL: Blue (0,0,255) */
    sample_bb(dev, 272, 272, &r4, &g4, &b4);/* BR: green-tinted Yellow (~128,255,0) */
    bool ok8 = (vs3 && ps3 && quadTex) &&
               (r > 95 && r < 160 && g < 30 && b < 30) &&
               (g2 > 200 && r2 < 30 && b2 < 30) &&
               (b3 > 200 && r3 < 30 && g3 < 30) &&
               (r4 > 95 && r4 < 160 && g4 > 200 && b4 < 30);
    printf("Test8(SM3.0-texld): tl=(%d,%d,%d) tr=(%d,%d,%d) bl=(%d,%d,%d) br=(%d,%d,%d) %s\n",
           r, g, b, r2, g2, b2, r3, g3, b3, r4, g4, b4, ok8 ? "PASS" : "FAIL");

    IDirect3DPixelShader9 *ps15 = NULL;
    bool ok19 = false;
    if (vs3 && quadTex && SUCCEEDED(dev->CreatePixelShader(kPS30_Tex15, &ps15))) {
        dev->SetTexture(0, NULL);
        dev->SetTexture(15, quadTex);
        dev->SetSamplerState(15, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(15, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        dev->SetPixelShader(ps15);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0);
        dev->BeginScene();
        const HRESULT draw = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v8, sizeof(Vtx3DTex));
        dev->EndScene();
        ok19 = SUCCEEDED(draw) && SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) &&
            sample_bb(dev, 112, 112, &r, &g, &b) && r > 220 && g < 20 && b < 20 &&
            sample_bb(dev, 272, 112, &r2, &g2, &b2) && r2 < 20 && g2 > 220 && b2 < 20;
        dev->SetTexture(15, NULL);
        dev->SetPixelShader(NULL);
        ps15->Release();
    }
    printf("Test19(SM3.0-texld-s15): %s\n", ok19 ? "PASS" : "FAIL");

    IDirect3DVertexShader9 *fetchVS = NULL;
    IDirect3DPixelShader9 *fetchPS = NULL;
    IDirect3DTexture9 *fetchTex = NULL;
    IDirect3DSurface9 *fetchSurface = NULL;
    D3DCAPS9 fetchCaps;
    const D3DFORMAT fetchFmt = D3DFMT_A32B32G32R32F;
    bool ok20 = false;
    if (SUCCEEDED(dev->GetDeviceCaps(&fetchCaps)) && (fetchCaps.VertexTextureFilterCaps & D3DPTFILTERCAPS_MINFPOINT) &&
        SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
            D3DUSAGE_QUERY_VERTEXTEXTURE | D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, fetchFmt)) &&
        SUCCEEDED(dev->CreateVertexShader(kVS30_Fetch, &fetchVS)) &&
        SUCCEEDED(dev->CreatePixelShader(kPS30_VertexColor, &fetchPS)) &&
        SUCCEEDED(dev->CreateTexture(4, 4, 1, D3DUSAGE_RENDERTARGET, fetchFmt, D3DPOOL_DEFAULT, &fetchTex, NULL)) &&
        SUCCEEDED(fetchTex->GetSurfaceLevel(0, &fetchSurface)) &&
        SUCCEEDED(dev->ColorFill(fetchSurface, NULL, 0xff4090e0u)) &&
        SUCCEEDED(dev->SetTexture(D3DVERTEXTEXTURESAMPLER3, fetchTex))) {
        dev->SetVertexShader(fetchVS);
        dev->SetPixelShader(fetchPS);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0);
        dev->BeginScene();
        const HRESULT draw = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v8, sizeof(Vtx3DTex));
        dev->EndScene();
        r = g = b = 0;
        ok20 = SUCCEEDED(draw) && SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) &&
            sample_bb(dev, 192, 192, &r, &g, &b) && abs(r - 64) <= 4 && abs(g - 144) <= 4 && abs(b - 224) <= 4;
        printf("Test20(VS3.0-texldl-s3): rgb=(%d,%d,%d) %s\n", r, g, b, ok20 ? "PASS" : "FAIL");
    } else {
        printf("Test20(VS3.0-texldl-s3): setup FAIL\n");
    }
    dev->SetTexture(D3DVERTEXTEXTURESAMPLER3, NULL);
    dev->SetVertexShader(NULL);
    dev->SetPixelShader(NULL);
    if (fetchSurface) fetchSurface->Release();
    if (fetchTex) fetchTex->Release();
    if (fetchVS) fetchVS->Release();
    if (fetchPS) fetchPS->Release();

    const bool cubeRGBA = test_cube(dev, D3DFMT_A8R8G8B8);
    const bool cubeDXT1 = test_cube(dev, D3DFMT_DXT1);
    const bool cubeDXT3 = test_cube(dev, D3DFMT_DXT3);
    const bool ok9 = cubeRGBA && cubeDXT1 && cubeDXT3;

    /* ---- Test 10: SM1.1 VS+FFPS linkage, ps_1_1 tex t0 linkage, partial VB Lock ---- */
    IDirect3DVertexShader9 *vs1NoTex = NULL, *vs1Tex = NULL;
    IDirect3DPixelShader9 *ps1Tex = NULL;
    IDirect3DVertexBuffer9 *vb10 = NULL;
    bool ok10a = false, ok10b = false, ok10c = false;
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);

    /* 10a: vs_1_1 without oT0 paired with FF PS reading TEXCOORD0 (user(reg3_0)) */
    HRESULT hr10a = E_FAIL, hr10b = E_FAIL;
    if (SUCCEEDED(dev->CreateVertexShader(kVS11_NoTex, &vs1NoTex)) && vs1NoTex && quadTex) {
        static const Vtx3D v10a[4] = {
            { -0.7f,  0.7f, 0.5f, 0xFFFFFFFFu },
            {  0.7f,  0.7f, 0.5f, 0xFFFFFFFFu },
            {  0.7f, -0.7f, 0.5f, 0xFFFFFFFFu },
            { -0.7f, -0.7f, 0.5f, 0xFFFFFFFFu },
        };
        dev->SetTexture(0, quadTex);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000040u, 1.0f, 0);
        dev->BeginScene();
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
        dev->SetVertexShader(vs1NoTex);
        dev->SetPixelShader(NULL);
        hr10a = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v10a, sizeof(Vtx3D));
        dev->EndScene();
        dev->Present(NULL, NULL, NULL, NULL);
        sample_bb(dev, 192, 192, &r, &g, &b);
        ok10a = SUCCEEDED(hr10a) && (r > 200 && g < 30 && b < 30);
    }

    /* 10b: vs_1_1 + ps_1_1 (tex t0; mov r0, t0) */
    if (SUCCEEDED(dev->CreateVertexShader(kVS11_Tex, &vs1Tex)) && vs1Tex &&
        SUCCEEDED(dev->CreatePixelShader(kPS11_Tex, &ps1Tex)) && ps1Tex && quadTex) {
        dev->SetTexture(0, quadTex);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101828u, 1.0f, 0);
        dev->BeginScene();
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
        dev->SetVertexShader(vs1Tex);
        dev->SetPixelShader(ps1Tex);
        hr10b = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v8, sizeof(Vtx3DTex));
        dev->EndScene();
        dev->Present(NULL, NULL, NULL, NULL);
        sample_bb(dev, 112, 112, &r, &g, &b);
        sample_bb(dev, 272, 112, &r2, &g2, &b2);
        sample_bb(dev, 112, 272, &r3, &g3, &b3);
        sample_bb(dev, 272, 272, &r4, &g4, &b4);
        ok10b = SUCCEEDED(hr10b) &&
                (r > 200 && g < 30 && b < 30) &&
                (g2 > 200 && r2 < 30 && b2 < 30) &&
                (b3 > 200 && r3 < 30 && g3 < 30) &&
                (r4 > 200 && g4 > 200 && b4 < 30);
        if (!ok10b) {
            printf("Test10b(ps_1_1): hr=0x%08lx tl=(%d,%d,%d) tr=(%d,%d,%d) bl=(%d,%d,%d) br=(%d,%d,%d)\n",
                   (DWORD)hr10b, r, g, b, r2, g2, b2, r3, g3, b3, r4, g4, b4);
        }
    } else {
        printf("Test10b(ps_1_1): create failed vs=%p ps=%p tex=%p\n", vs1Tex, ps1Tex, quadTex);
    }

    /* 10c: Partial VB dirty-range Lock + D3DLOCK_READONLY */
    if (SUCCEEDED(dev->CreateVertexBuffer(6 * sizeof(VtxRhw), 0,
                                          D3DFVF_XYZRHW | D3DFVF_DIFFUSE,
                                          D3DPOOL_DEFAULT, &vb10, NULL)) && vb10) {
        static const VtxRhw triA[3] = {
            {  48.0f,  48.0f, 0.5f, 1.0f, 0xFF00FF00u },
            { 160.0f,  48.0f, 0.5f, 1.0f, 0xFF00FF00u },
            { 104.0f, 320.0f, 0.5f, 1.0f, 0xFF00FF00u },
        };
        static const VtxRhw triB[3] = {
            { 224.0f,  48.0f, 0.5f, 1.0f, 0xFFFF00FFu },
            { 336.0f,  48.0f, 0.5f, 1.0f, 0xFFFF00FFu },
            { 280.0f, 320.0f, 0.5f, 1.0f, 0xFFFF00FFu },
        };
        void *p = NULL;
        if (SUCCEEDED(vb10->Lock(0, sizeof(triA), &p, 0))) {
            memcpy(p, triA, sizeof(triA));
            vb10->Unlock();
        }
        dev->SetVertexShader(NULL);
        dev->SetPixelShader(NULL);
        dev->SetTexture(0, NULL);
        dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        dev->SetStreamSource(0, vb10, 0, sizeof(VtxRhw));
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
        dev->BeginScene();
        dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0, 1);
        dev->EndScene();
        /* Now update only the second triangle via offset lock + readonly check */
        if (SUCCEEDED(vb10->Lock(3 * sizeof(VtxRhw), sizeof(triB), &p, 0))) {
            memcpy(p, triB, sizeof(triB));
            vb10->Unlock();
        }
        if (SUCCEEDED(vb10->Lock(0, sizeof(triA), &p, D3DLOCK_READONLY))) {
            vb10->Unlock();
        }
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
        dev->BeginScene();
        dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0, 2);
        dev->EndScene();
        dev->Present(NULL, NULL, NULL, NULL);
        sample_bb(dev, 104, 140, &r, &g, &b);
        sample_bb(dev, 280, 140, &r2, &g2, &b2);
        ok10c = (g > 200 && r < 30 && b < 30) &&
                (r2 > 200 && g2 < 30 && b2 > 200);
    }
    /* 10d: Ring-wrap stress test (> 600 KiB of async commands before Present) */
    bool ok10d = true;
    dev->SetVertexShader(NULL);
    dev->SetPixelShader(NULL);
    dev->SetTexture(0, NULL);
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
    if (SUCCEEDED(dev->BeginScene())) {
        static const VtxRhw qWrap[4] = {
            { 160.0f, 160.0f, 0.5f, 1.0f, 0xFF00FFFFu },
            { 224.0f, 160.0f, 0.5f, 1.0f, 0xFF00FFFFu },
            { 224.0f, 224.0f, 0.5f, 1.0f, 0xFF00FFFFu },
            { 160.0f, 224.0f, 0.5f, 1.0f, 0xFF00FFFFu },
        };
        /* 66 triangles = 198 vertices (~4 KiB) per draw, so 150 draws emit > 1 MiB
         * into the 512 KiB ring buffer (forces multiple ring_reserve wraps). */
        static VtxRhw bigBatch[198];
        for (int t = 0; t < 66; ++t) {
            bigBatch[t * 3 + 0] = qWrap[0];
            bigBatch[t * 3 + 1] = (t & 1) ? qWrap[2] : qWrap[1];
            bigBatch[t * 3 + 2] = (t & 1) ? qWrap[3] : qWrap[2];
        }
        for (int i = 0; i < 150 && ok10d; ++i) {
            if (FAILED(dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 66, bigBatch, sizeof(VtxRhw))))
                ok10d = false;
        }
        dev->EndScene();
    } else {
        ok10d = false;
    }
    if (ok10d) {
        dev->Present(NULL, NULL, NULL, NULL);
        sample_bb(dev, 192, 192, &r, &g, &b);
        ok10d = (r < 30 && g > 200 && b > 200);
    }

    const bool ok10 = ok10a && ok10b && ok10c && ok10d;
    printf("Test10(SM1.1+PartialVB): vs1+ff=%d ps1_1=%d partialVB=%d ringWrap=%d %s\n",
           ok10a ? 1 : 0, ok10b ? 1 : 0, ok10c ? 1 : 0, ok10d ? 1 : 0, ok10 ? "PASS" : "FAIL");
    if (vb10) vb10->Release();
    if (ps1Tex) ps1Tex->Release();
    if (vs1Tex) vs1Tex->Release();
    if (vs1NoTex) vs1NoTex->Release();

    int passed = (ok1?1:0)+(ok2?1:0)+(ok3?1:0)+(ok4?1:0)+(ok5?1:0)+(ok6?1:0)+(ok7?1:0)+(ok8?1:0)+(ok9?1:0)+(ok10?1:0);

    /* ---- Test 11: Custom CreateRenderTarget + CreateDepthStencilSurface + Stencil ---- */
    bool ok11 = false;
    {
        IDirect3DSurface9 *origRT = NULL, *origDS = NULL;
        IDirect3DSurface9 *customRT = NULL, *customDS = NULL;
        IDirect3DTexture9 *rtt11 = NULL;
        IDirect3DSurface9 *rtt11Surf = NULL;
        dev->GetRenderTarget(0, &origRT);
        dev->GetDepthStencilSurface(&origDS);
        HRESULT hrRT = dev->CreateRenderTarget(128, 128, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &customRT, NULL);
        HRESULT hrDS = dev->CreateDepthStencilSurface(128, 128, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &customDS, NULL);
        HRESULT hrTex = dev->CreateTexture(128, 128, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &rtt11, NULL);
        bool rtDescOk = false;
        if (SUCCEEDED(hrRT) && customRT) {
            D3DSURFACE_DESC desc;
            if (SUCCEEDED(customRT->GetDesc(&desc)))
                rtDescOk = (desc.Width == 128 && desc.Height == 128 && (desc.Usage & D3DUSAGE_RENDERTARGET));
        }
        if (rtDescOk && SUCCEEDED(hrDS) && customDS && SUCCEEDED(hrTex) && rtt11 &&
            SUCCEEDED(rtt11->GetSurfaceLevel(0, &rtt11Surf)) && rtt11Surf) {
            dev->SetRenderTarget(0, customRT);
            dev->SetDepthStencilSurface(customDS);
            dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0xFF000000u, 1.0f, 0);

            dev->SetRenderTarget(0, rtt11Surf);
            dev->SetDepthStencilSurface(customDS);
            dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0xFF000000u, 1.0f, 0);
            dev->SetVertexShader(NULL);
            dev->SetPixelShader(NULL);
            dev->SetTexture(0, NULL);
            dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            dev->SetRenderState(D3DRS_LIGHTING, FALSE);
            dev->SetRenderState(D3DRS_ZENABLE, TRUE);
            dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
            dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
            dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
            dev->SetRenderState(D3DRS_STENCILMASK, 0xFF);
            dev->SetRenderState(D3DRS_STENCILWRITEMASK, 0xFF);
            dev->SetRenderState(D3DRS_STENCILREF, 1);
            dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
            dev->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
            dev->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
            dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
            static const VtxRhw qGreen[4] = {
                { 16.0f, 16.0f, 0.3f, 1.0f, 0xFF00FF00u },
                { 80.0f, 16.0f, 0.3f, 1.0f, 0xFF00FF00u },
                { 80.0f, 80.0f, 0.3f, 1.0f, 0xFF00FF00u },
                { 16.0f, 80.0f, 0.3f, 1.0f, 0xFF00FF00u },
            };
            static const VtxRhw qRed[4] = {
                { 48.0f, 16.0f, 0.1f, 1.0f, 0xFFFF0000u },
                {112.0f, 16.0f, 0.1f, 1.0f, 0xFFFF0000u },
                {112.0f, 80.0f, 0.1f, 1.0f, 0xFFFF0000u },
                { 48.0f, 80.0f, 0.1f, 1.0f, 0xFFFF0000u },
            };
            dev->BeginScene();
            dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, qGreen, sizeof(VtxRhw));
            /* Draw closer red quad only where stencil == 1 */
            dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
            dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, qRed, sizeof(VtxRhw));
            dev->EndScene();
            dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);

            /* Restore original RT/DS and blit rtt11 to backbuffer (384x384) */
            dev->SetRenderTarget(0, origRT);
            dev->SetDepthStencilSurface(origDS);
            dev->SetRenderState(D3DRS_ZENABLE, FALSE);
            dev->SetTexture(0, rtt11);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            static const VtxRhwTex qBlit[4] = {
                {   0.0f,   0.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 0.0f },
                { 384.0f,   0.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 0.0f },
                { 384.0f, 384.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 1.0f, 1.0f },
                {   0.0f, 384.0f, 0.5f, 1.0f, 0xFFFFFFFFu, 0.0f, 1.0f },
            };
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000040u, 1.0f, 0);
            dev->BeginScene();
            dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, qBlit, sizeof(VtxRhwTex));
            dev->EndScene();
            dev->Present(NULL, NULL, NULL, NULL);
            dev->SetTexture(0, NULL);

            int rl, gl, bl, rm, gm, bm, rr, gr, br;
            sample_bb(dev, 96, 144, &rl, &gl, &bl);   /* x=32/128: green only */
            sample_bb(dev, 192, 144, &rm, &gm, &bm);  /* x=64/128: overlap -> red (stencil==1) */
            sample_bb(dev, 288, 144, &rr, &gr, &br);  /* x=96/128: outside stencil -> black */
            ok11 = (gl > 200 && rl < 30 && bl < 30) &&
                   (rm > 200 && gm < 30 && bm < 30) &&
                   (rr < 30 && gr < 30 && br < 30);
            printf("Test11(CustomRT+DS+Stencil): green=(%d,%d,%d) red=(%d,%d,%d) black=(%d,%d,%d) %s\n",
                   rl, gl, bl, rm, gm, bm, rr, gr, br, ok11 ? "PASS" : "FAIL");
        } else {
            printf("Test11(CustomRT+DS+Stencil): create failed rt=0x%08lx ds=0x%08lx tex=0x%08lx FAIL\n",
                   (DWORD)hrRT, (DWORD)hrDS, (DWORD)hrTex);
        }
        if (rtt11Surf) rtt11Surf->Release();
        if (rtt11) rtt11->Release();
        if (customDS) customDS->Release();
        if (customRT) customRT->Release();
        if (origDS) origDS->Release();
        if (origRT) origRT->Release();
    }
    passed += (ok11 ? 1 : 0);

    /* ---- Test 12: vs_2_0 rep i0 + if b0 + user ClipPlane0 ---- */
    bool ok12 = false;
    {
        IDirect3DVertexShader9 *vs12 = NULL;
        HRESULT hr12 = dev->CreateVertexShader(kVS20_IntBool, &vs12);
        if (SUCCEEDED(hr12) && vs12) {
            static const float v12_xyz[4][3] = {
                { -0.8f,  0.8f, 0.5f },
                {  0.8f,  0.8f, 0.5f },
                {  0.8f, -0.8f, 0.5f },
                { -0.8f, -0.8f, 0.5f },
            };
            static const float c0[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            static const float c1[4] = { 0.25f, 0.0f, 0.0f, 0.0f };
            static const float c2[4] = { 0.0f, 0.8f, 0.0f, 0.0f };
            static const int i0[4] = { 3, 0, 0, 0 };
            static const BOOL b0[1] = { TRUE };
            static const float plane0[4] = { 1.0f, 0.0f, 0.0f, 0.0f }; /* keep x >= 0 */

            dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            dev->SetRenderState(D3DRS_ZENABLE, FALSE);
            dev->SetRenderState(D3DRS_LIGHTING, FALSE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
            dev->SetTexture(0, NULL);
            dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
            dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            dev->SetVertexShader(vs12);
            dev->SetPixelShader(NULL);
            dev->SetVertexShaderConstantF(0, c0, 1);
            dev->SetVertexShaderConstantF(1, c1, 1);
            dev->SetVertexShaderConstantF(2, c2, 1);
            dev->SetVertexShaderConstantI(0, i0, 1);
            dev->SetVertexShaderConstantB(0, b0, 1);
            dev->SetClipPlane(0, plane0);
            dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 1);

            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101830u, 1.0f, 0);
            dev->BeginScene();
            dev->SetFVF(D3DFVF_XYZ);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v12_xyz, sizeof(v12_xyz[0]));
            dev->EndScene();
            dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
            dev->Present(NULL, NULL, NULL, NULL);

            int rl, gl, bl, rr, gr, br;
            sample_bb(dev, 96, 192, &rl, &gl, &bl);   /* clipped left: bg (16,24,48) */
            sample_bb(dev, 288, 192, &rr, &gr, &br);  /* visible right: (191,204,0) */
            ok12 = (rl < 40 && gl < 50 && bl > 25 && bl < 80) &&
                   (rr > 155 && rr < 225 && gr > 165 && gr < 235 && br < 30);
            printf("Test12(VS2-IntBool+ClipPlane): clipped=(%d,%d,%d) lit=(%d,%d,%d) %s\n",
                   rl, gl, bl, rr, gr, br, ok12 ? "PASS" : "FAIL");
            vs12->Release();
        } else {
            printf("Test12(VS2-IntBool+ClipPlane): create failed hr=0x%08lx FAIL\n", (DWORD)hr12);
        }
    }
    passed += (ok12 ? 1 : 0);

    /* ---- Test 13: 3D VolumeTexture (D3DFMT_L16) + ps_2_0 dcl_volume ---- */
    bool ok13 = false;
    {
        IDirect3DVolumeTexture9 *volTex = NULL;
        IDirect3DVertexShader9 *vs13 = NULL;
        IDirect3DPixelShader9 *ps13 = NULL;
        HRESULT hrV = dev->CreateVolumeTexture(16, 16, 16, 1, 0, D3DFMT_L16, D3DPOOL_MANAGED, &volTex, NULL);
        HRESULT hrVS = dev->CreateVertexShader(kVS20_PosTex3, &vs13);
        HRESULT hrPS = dev->CreatePixelShader(kPS20_VolTex, &ps13);
        if (SUCCEEDED(hrV) && volTex && SUCCEEDED(hrVS) && vs13 && SUCCEEDED(hrPS) && ps13) {
            bool descOk = false;
            IDirect3DVolume9 *vol0 = NULL;
            if (SUCCEEDED(volTex->GetVolumeLevel(0, &vol0)) && vol0) {
                D3DVOLUME_DESC vd;
                if (SUCCEEDED(vol0->GetDesc(&vd))) {
                    descOk = (vd.Width == 16 && vd.Height == 16 && vd.Depth == 16 && vd.Format == D3DFMT_L16);
                }
                vol0->Release();
            }
            D3DLOCKED_BOX lb;
            if (descOk && SUCCEEDED(volTex->LockBox(0, &lb, NULL, 0))) {
                for (UINT z = 0; z < 16; ++z) {
                    WORD val = (z < 8) ? 0x4000u : 0xC000u;
                    BYTE *slice = (BYTE *)lb.pBits + z * (UINT)lb.SlicePitch;
                    for (UINT y = 0; y < 16; ++y) {
                        WORD *row = (WORD *)(slice + y * (UINT)lb.RowPitch);
                        for (UINT x = 0; x < 16; ++x) row[x] = val;
                    }
                }
                volTex->UnlockBox(0);

                static const Vtx3DTex3 v13[12] = {
                    /* Left quad: z=0.25 (expected L=0x4000 -> ~64) */
                    { -0.9f,  0.8f, 0.5f, 0.5f, 0.5f, 0.25f },
                    { -0.1f,  0.8f, 0.5f, 0.5f, 0.5f, 0.25f },
                    { -0.1f, -0.8f, 0.5f, 0.5f, 0.5f, 0.25f },
                    { -0.9f,  0.8f, 0.5f, 0.5f, 0.5f, 0.25f },
                    { -0.1f, -0.8f, 0.5f, 0.5f, 0.5f, 0.25f },
                    { -0.9f, -0.8f, 0.5f, 0.5f, 0.5f, 0.25f },
                    /* Right quad: z=0.75 (expected L=0xC000 -> ~191) */
                    {  0.1f,  0.8f, 0.5f, 0.5f, 0.5f, 0.75f },
                    {  0.9f,  0.8f, 0.5f, 0.5f, 0.5f, 0.75f },
                    {  0.9f, -0.8f, 0.5f, 0.5f, 0.5f, 0.75f },
                    {  0.1f,  0.8f, 0.5f, 0.5f, 0.5f, 0.75f },
                    {  0.9f, -0.8f, 0.5f, 0.5f, 0.5f, 0.75f },
                    {  0.1f, -0.8f, 0.5f, 0.5f, 0.5f, 0.75f },
                };

                dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
                dev->SetRenderState(D3DRS_ZENABLE, FALSE);
                dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
                dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
                dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
                dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
                dev->SetTexture(0, volTex);
                dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
                dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
                dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
                dev->SetSamplerState(0, D3DSAMP_ADDRESSW, D3DTADDRESS_CLAMP);
                dev->SetVertexShader(vs13);
                dev->SetPixelShader(ps13);

                dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101830u, 1.0f, 0);
                dev->BeginScene();
                dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE3(0));
                dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 4, v13, sizeof(v13[0]));
                dev->EndScene();
                dev->Present(NULL, NULL, NULL, NULL);

                int rl, gl, bl, rr, gr, br;
                sample_bb(dev, 96, 192, &rl, &gl, &bl);
                sample_bb(dev, 288, 192, &rr, &gr, &br);
                ok13 = (rl >= 45 && rl <= 85 && gl >= 45 && gl <= 85 && bl >= 45 && bl <= 85) &&
                       (rr >= 170 && rr <= 215 && gr >= 170 && gr <= 215 && br >= 170 && br <= 215);
                printf("Test13(VolTex-L16+PS2.0): z0=(%d,%d,%d) z1=(%d,%d,%d) %s\n",
                       rl, gl, bl, rr, gr, br, ok13 ? "PASS" : "FAIL");
            } else {
                printf("Test13(VolTex-L16+PS2.0): desc/lock failed descOk=%d FAIL\n", descOk ? 1 : 0);
            }
        } else {
            printf("Test13(VolTex-L16+PS2.0): create failed v=0x%08lx vs=0x%08lx ps=0x%08lx FAIL\n",
                   (DWORD)hrV, (DWORD)hrVS, (DWORD)hrPS);
        }
        if (ps13) ps13->Release();
        if (vs13) vs13->Release();
        if (volTex) volTex->Release();
    }
    passed += (ok13 ? 1 : 0);

    /* ---- Test 14: vs_1_1 expp + ps_1_4 texcrd r0, t2 ---- */
    bool ok14 = false;
    {
        IDirect3DVertexShader9 *vs14 = NULL;
        IDirect3DPixelShader9 *ps14 = NULL;
        HRESULT hrVS = dev->CreateVertexShader(kVS11_Expp, &vs14);
        HRESULT hrPS = dev->CreatePixelShader(kPS14_Texcrd, &ps14);
        if (SUCCEEDED(hrVS) && vs14 && SUCCEEDED(hrPS) && ps14) {
            static const float v14[6][3] = {
                { -1.0f,  1.0f, 0.5f },
                {  1.0f,  1.0f, 0.5f },
                {  1.0f, -1.0f, 0.5f },
                { -1.0f,  1.0f, 0.5f },
                {  1.0f, -1.0f, 0.5f },
                { -1.0f, -1.0f, 0.5f },
            };
            static const float c0[4] = { 3.25f, 0.0f, 0.0f, 0.0f };
            static const float c1[4] = { 1.0f / 16.0f, 1.0f, 1.0f / 16.0f, 1.0f };

            dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            dev->SetRenderState(D3DRS_ZENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
            dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
            dev->SetTexture(0, NULL);
            dev->SetVertexShader(vs14);
            dev->SetPixelShader(ps14);
            dev->SetVertexShaderConstantF(0, c0, 1);
            dev->SetVertexShaderConstantF(1, c1, 1);

            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF101830u, 1.0f, 0);
            dev->BeginScene();
            dev->SetFVF(D3DFVF_XYZ);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, v14, sizeof(v14[0]));
            dev->EndScene();
            dev->Present(NULL, NULL, NULL, NULL);

            int r, g, b;
            sample_bb(dev, 192, 192, &r, &g, &b);
            /* expp(3.25) = (8.0, 0.25, 9.514, 1.0); * (1/16, 1, 1/16, 1) = (0.5, 0.25, 0.595, 1.0) */
            ok14 = (r >= 110 && r <= 145 && g >= 50 && g <= 80 && b >= 135 && b <= 170);
            printf("Test14(VS1.1-EXPP+PS1.4-TEXCRD): rgb=(%d,%d,%d) %s\n",
                   r, g, b, ok14 ? "PASS" : "FAIL");
        } else {
            printf("Test14(VS1.1-EXPP+PS1.4-TEXCRD): create failed vs=0x%08lx ps=0x%08lx FAIL\n",
                   (DWORD)hrVS, (DWORD)hrPS);
        }
        if (ps14) ps14->Release();
        if (vs14) vs14->Release();
    }
    passed += (ok14 ? 1 : 0);

    /* ---- Test 15: D3DBLEND_DESTCOLOR and changed/repeated float constants ---- */
    bool ok15 = false;
    {
        if (vs2 && ps2) {
            static const Vtx3D v15[6] = {
                { -1.0f,  1.0f, 0.5f, 0xFFFFFFFFu },
                {  1.0f,  1.0f, 0.5f, 0xFFFFFFFFu },
                {  1.0f, -1.0f, 0.5f, 0xFFFFFFFFu },
                { -1.0f,  1.0f, 0.5f, 0xFFFFFFFFu },
                {  1.0f, -1.0f, 0.5f, 0xFFFFFFFFu },
                { -1.0f, -1.0f, 0.5f, 0xFFFFFFFFu },
            };
            static const float zero4[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            static const float tints[2][4] = {
                { 0.5f, 1.0f, 0.5f, 1.0f }, { 1.0f, 0.5f, 1.0f, 1.0f }
            };
            static const int expected[2][3] = { { 100, 100, 25 }, { 200, 50, 50 } };
            static const float dummy[4] = { 0.1f, 0.2f, 0.3f, 0.4f };

            dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            dev->SetRenderState(D3DRS_ZENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
            dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
            dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_DESTCOLOR);
            dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ZERO);
            dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
            dev->SetTexture(0, NULL);
            dev->SetVertexShader(vs2);
            dev->SetPixelShader(ps2);
            dev->SetVertexShaderConstantF(0, zero4, 1);
            dev->SetPixelShaderConstantF(4, dummy, 1);

            dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
            ok15 = true;
            for (UINT pass = 0; pass < 3; ++pass) {
                const UINT tint = pass == 2 ? 1 : 0;
                // Writing an identical value must preserve any pending upload.
                ok15 = SUCCEEDED(dev->SetPixelShaderConstantF(0, tints[tint], 1)) && ok15;
                ok15 = SUCCEEDED(dev->SetPixelShaderConstantF(0, tints[tint], 1)) && ok15;
                dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFFC86432u, 1.0f, 0);
                dev->BeginScene();
                ok15 = SUCCEEDED(dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, v15, sizeof(v15[0]))) && ok15;
                dev->EndScene();
                ok15 = SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) && ok15;

                int r = 0, g = 0, b = 0;
                const bool matches = sample_bb(dev, 192, 192, &r, &g, &b) &&
                    abs(r - expected[tint][0]) <= 15 && abs(g - expected[tint][1]) <= 15 &&
                    abs(b - expected[tint][2]) <= 13;
                ok15 = ok15 && matches;
                printf("Test15(DestColorBlend+FullCB) pass %u: rgb=(%d,%d,%d) %s\n",
                       pass + 1, r, g, b, matches ? "PASS" : "FAIL");
            }
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        } else {
            printf("Test15(DestColorBlend+FullCB): vs2/ps2 missing FAIL\n");
        }
    }
    passed += (ok15 ? 1 : 0);

    /* Test 16: vs_1_1 oD0 [0,1] clamp (3DMark03 GT4 projected shadow dp3 oD0.xyz) */
    bool ok16 = false;
    {
        static const DWORD vs16Tok[] = {
            0xFFFE0101u,                                     /* vs_1_1 */
            0x0000001Fu, 0x80000000u, 0x900F0000u,           /* dcl_position v0 */
            0x0000001Fu, 0x80000003u, 0x900F0001u,           /* dcl_normal v1 */
            0x00000001u, 0xC00F0000u, 0x90E40000u,           /* mov oPos, v0 */
            0x00000008u, 0xD0070000u, 0xA0E40000u, 0x90E40001u, /* dp3 oD0.xyz, c0, v1 */
            0x0000FFFFu
        };
        static const DWORD ps16Tok[] = {
            0xFFFF0101u,                                     /* ps_1_1 */
            0x00000002u, 0x800F0000u, 0xA0E40000u, 0x90E40000u, /* add r0, c0, v0 */
            0x0000FFFFu
        };
        struct VtxPN { float x, y, z, nx, ny, nz; };
        static const VtxPN v16[6] = {
            { -1.0f,  1.0f, 0.5f, 0.0f, 1.0f, 0.0f },
            {  1.0f,  1.0f, 0.5f, 0.0f, 1.0f, 0.0f },
            {  1.0f, -1.0f, 0.5f, 0.0f, 1.0f, 0.0f },
            { -1.0f,  1.0f, 0.5f, 0.0f, 1.0f, 0.0f },
            {  1.0f, -1.0f, 0.5f, 0.0f, 1.0f, 0.0f },
            { -1.0f, -1.0f, 0.5f, 0.0f, 1.0f, 0.0f },
        };
        static const float negDir[4] = { 0.0f, -2.0f, 0.0f, 0.0f };
        static const float green4[4] = { 0.0f,  1.0f, 0.0f, 1.0f };
        IDirect3DVertexShader9 *vs16 = NULL;
        IDirect3DPixelShader9 *ps16 = NULL;
        if (SUCCEEDED(dev->CreateVertexShader(vs16Tok, &vs16)) &&
            SUCCEEDED(dev->CreatePixelShader(ps16Tok, &ps16))) {
            dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            dev->SetRenderState(D3DRS_ZENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            dev->SetVertexShader(vs16);
            dev->SetPixelShader(ps16);
            dev->SetVertexShaderConstantF(0, negDir, 1);
            dev->SetPixelShaderConstantF(0, green4, 1);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
            dev->BeginScene();
            dev->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, v16, sizeof(v16[0]));
            dev->EndScene();
            dev->Present(NULL, NULL, NULL, NULL);
            int r, g, b;
            sample_bb(dev, 192, 192, &r, &g, &b);
            ok16 = (r < 20 && g > 220 && b < 20);
            printf("Test16(VS1.1-oD0-Clamp): rgb=(%d,%d,%d) %s\n", r, g, b, ok16 ? "PASS" : "FAIL");
        } else {
            printf("Test16(VS1.1-oD0-Clamp): shader create FAIL\n");
        }
        if (ps16) ps16->Release();
        if (vs16) vs16->Release();
    }
    passed += (ok16 ? 1 : 0);

    /* Test 17: 3DMark06 probes D32 as a depth texture before trying to create it. */
    const HRESULT depthTextureCaps = d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
        D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, D3DFMT_D32);
    IDirect3DTexture9 *depthTexture = NULL;
    const HRESULT depthTextureCreate = dev->CreateTexture(2048, 2048, 1, D3DUSAGE_DEPTHSTENCIL,
        D3DFMT_D32, D3DPOOL_DEFAULT, &depthTexture, NULL);
    const HRESULT depthSurfaceCaps = d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
        D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, D3DFMT_D24S8);
    const bool ok17 = depthTextureCaps == D3DERR_NOTAVAILABLE &&
                      depthTextureCreate == D3DERR_NOTAVAILABLE && !depthTexture &&
                      depthSurfaceCaps == D3D_OK;
    if (depthTexture) depthTexture->Release();
    printf("Test17(DepthTextureCaps): D32 query=0x%08lx create=0x%08lx D24S8 surface=0x%08lx %s\n",
           (DWORD)depthTextureCaps, (DWORD)depthTextureCreate, (DWORD)depthSurfaceCaps,
           ok17 ? "PASS" : "FAIL");
    passed += (ok17 ? 1 : 0);

    const HRESULT cubeRtCaps = d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
        D3DUSAGE_RENDERTARGET, D3DRTYPE_CUBETEXTURE, D3DFMT_R32F);
    const bool ok18 = cubeRtCaps == D3D_OK && test_cube(dev, D3DFMT_R32F);
    printf("Test18(R32F-CubeRT): query=0x%08lx %s\n", (DWORD)cubeRtCaps, ok18 ? "PASS" : "FAIL");
    passed += (ok18 ? 1 : 0);
    passed += (ok19 ? 1 : 0);
    passed += (ok20 ? 1 : 0);

    /* Test 21: Shader Particles' full float copy plus GPU region and CPU source copies. */
    bool ok21 = false;
    const UINT copyEdge = 640;
    const D3DFORMAT copyFmt = D3DFMT_A32B32G32R32F;
    IDirect3DTexture9 *copySrc = NULL, *copyDst = NULL;
    IDirect3DSurface9 *copySrcSurface = NULL, *copyDstSurface = NULL, *copyCpuSurface = NULL;
    if (vs3 && ps3 &&
        SUCCEEDED(dev->CreateTexture(copyEdge, copyEdge, 1, 0, copyFmt, D3DPOOL_DEFAULT, &copySrc, NULL)) &&
        SUCCEEDED(dev->CreateTexture(copyEdge, copyEdge, 1, D3DUSAGE_RENDERTARGET, copyFmt, D3DPOOL_DEFAULT, &copyDst, NULL)) &&
        SUCCEEDED(copySrc->GetSurfaceLevel(0, &copySrcSurface)) &&
        SUCCEEDED(copyDst->GetSurfaceLevel(0, &copyDstSurface)) &&
        SUCCEEDED(dev->CreateOffscreenPlainSurface(copyEdge, copyEdge, copyFmt, D3DPOOL_DEFAULT, &copyCpuSurface, NULL)) &&
        fill_float_surface(copySrcSurface, copyEdge) && fill_float_surface(copyCpuSurface, copyEdge)) {
        const RECT crop = { 64, 64, 384, 384 };
        const RECT area = { 320, 0, 640, 320 };
        const float white[4] = { 1, 1, 1, 1 };
        dev->SetVertexShader(vs3);
        dev->SetPixelShader(ps3);
        dev->SetPixelShaderConstantF(0, white, 1);
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        ok21 = true;
        for (UINT pass = 0; pass < 3; ++pass) {
            const bool region = pass == 1;
            dev->SetTexture(0, NULL);
            const HRESULT clear = dev->ColorFill(copyDstSurface, NULL, 0xff000000u);
            const HRESULT copy = dev->StretchRect(pass == 2 ? copyCpuSurface : copySrcSurface,
                region ? &crop : NULL, copyDstSurface, region ? &area : NULL, D3DTEXF_NONE);
            dev->SetTexture(0, copyDst);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0);
            dev->BeginScene();
            const HRESULT draw = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v8, sizeof(Vtx3DTex));
            dev->EndScene();
            r = g = b = r2 = g2 = b2 = 0;
            const bool matches = SUCCEEDED(clear) && SUCCEEDED(copy) && SUCCEEDED(draw) &&
                SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) &&
                sample_bb(dev, 272, 112, &r, &g, &b) && abs(r - 64) <= 4 && abs(g - 128) <= 4 && abs(b - 191) <= 4 &&
                (!region || (sample_bb(dev, 112, 112, &r2, &g2, &b2) && r2 < 5 && g2 < 5 && b2 < 5));
            ok21 = ok21 && matches;
            printf("Test21(StretchRect) pass %u: copy=0x%08lx rgb=(%d,%d,%d) %s\n",
                   pass + 1, (DWORD)copy, r, g, b, matches ? "PASS" : "FAIL");
        }
        dev->SetTexture(0, NULL);
    } else {
        printf("Test21(StretchRect): setup FAIL\n");
    }
    if (copyCpuSurface) copyCpuSurface->Release();
    if (copyDstSurface) copyDstSurface->Release();
    if (copySrcSurface) copySrcSurface->Release();
    if (copyDst) copyDst->Release();
    if (copySrc) copySrc->Release();
    passed += (ok21 ? 1 : 0);

    const DWORD cubeQueries = D3DUSAGE_QUERY_FILTER | D3DUSAGE_QUERY_WRAPANDMIP;
    const bool fp16Cube = SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
        cubeQueries, D3DRTYPE_CUBETEXTURE, D3DFMT_A16B16G16R16F)) && test_cube(dev, D3DFMT_A16B16G16R16F);
    const bool unormCube = SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
        cubeQueries, D3DRTYPE_CUBETEXTURE, D3DFMT_A16B16G16R16)) && test_cube(dev, D3DFMT_A16B16G16R16);
    const bool ok22 = fp16Cube && unormCube;
    printf("Test22(HDR-CubeTextures): FP16=%s UNORM16=%s %s\n",
           fp16Cube ? "PASS" : "FAIL", unormCube ? "PASS" : "FAIL", ok22 ? "PASS" : "FAIL");
    passed += (ok22 ? 1 : 0);

    bool ok23 = false;
    IDirect3DTexture9 *hdr = NULL;
    IDirect3DSurface9 *hdrRT = NULL, *savedRT = NULL;
    const D3DFORMAT hdrFmt = D3DFMT_A16B16G16R16F;
    const DWORD hdrQuery = D3DUSAGE_RENDERTARGET | D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING;
    const HRESULT hdrCaps = d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
        hdrQuery, D3DRTYPE_TEXTURE, hdrFmt);
    const HRESULT shadowCaps = d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
        D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, D3DFMT_R32F);
    r = g = b = 0;
    if (SUCCEEDED(hdrCaps) && SUCCEEDED(shadowCaps) && vs2 && ps2 && vs3 && ps3 &&
        SUCCEEDED(dev->CreateTexture(16, 16, 1, D3DUSAGE_RENDERTARGET, hdrFmt, D3DPOOL_DEFAULT, &hdr, NULL)) &&
        SUCCEEDED(hdr->GetSurfaceLevel(0, &hdrRT)) && SUCCEEDED(dev->GetRenderTarget(0, &savedRT)) &&
        SUCCEEDED(dev->SetRenderTarget(0, hdrRT))) {
        static const Vtx3D hdrQuad[4] = {
            { -1, 1, 0.5f, 0xffffffffu }, { 1, 1, 0.5f, 0xffffffffu },
            { 1, -1, 0.5f, 0xffffffffu }, { -1, -1, 0.5f, 0xffffffffu }
        };
        const float zero[4] = { 0, 0, 0, 0 };
        const float light[4] = { 1.5f, 0.25f, 0.5f, 1 };
        const float exposure[4] = { 0.25f, 0.25f, 0.25f, 1 };
        dev->SetVertexShader(vs2);
        dev->SetPixelShader(ps2);
        dev->SetVertexShaderConstantF(0, zero, 1);
        dev->SetPixelShaderConstantF(0, light, 1);
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
        dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
        dev->BeginScene();
        const HRESULT draw1 = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, hdrQuad, sizeof(Vtx3D));
        const HRESULT draw2 = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, hdrQuad, sizeof(Vtx3D));
        dev->EndScene();

        const HRESULT restored = dev->SetRenderTarget(0, savedRT);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        dev->SetVertexShader(vs3);
        dev->SetPixelShader(ps3);
        dev->SetPixelShaderConstantF(0, exposure, 1);
        dev->SetTexture(0, hdr);
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0);
        dev->BeginScene();
        const HRESULT sampleDraw = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v8, sizeof(Vtx3DTex));
        dev->EndScene();
        // After exposure the unclamped FP16 accumulation (3,0.5,1) maps to (191,32,64).
        ok23 = SUCCEEDED(draw1) && SUCCEEDED(draw2) && SUCCEEDED(restored) && SUCCEEDED(sampleDraw) &&
            SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) && sample_bb(dev, 192, 192, &r, &g, &b) &&
            abs(r - 191) <= 4 && abs(g - 32) <= 4 && abs(b - 64) <= 4;
        dev->SetTexture(0, NULL);
    }
    if (savedRT) savedRT->Release();
    if (hdrRT) hdrRT->Release();
    if (hdr) hdr->Release();
    printf("Test23(HDR-FP16-Blend): hdr=0x%08lx shadow=0x%08lx rgb=(%d,%d,%d) %s\n",
           (DWORD)hdrCaps, (DWORD)shadowCaps, r, g, b, ok23 ? "PASS" : "FAIL");
    passed += (ok23 ? 1 : 0);

    DWORD textureFactor = 0;
    bool ok24 = SUCCEEDED(dev->GetRenderState(D3DRS_TEXTUREFACTOR, &textureFactor)) &&
        textureFactor == 0xffffffffu && vs3 && quadTex;
    dev->SetVertexShader(vs3);
    dev->SetPixelShader(NULL);
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    dev->SetTexture(0, quadTex);
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_TFACTOR);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
    dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    for (UINT pass = 0; pass < 2; ++pass) {
        if (pass)
            dev->SetRenderState(D3DRS_TEXTUREFACTOR, 0x80ffffffu);
        r = g = b = 0;
        dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0);
        dev->BeginScene();
        const HRESULT draw = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, v8, sizeof(Vtx3DTex));
        dev->EndScene();
        const int expectedRed = pass ? 128 : 255;
        const bool matches = SUCCEEDED(draw) && SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) &&
            sample_bb(dev, 112, 112, &r, &g, &b) && abs(r - expectedRed) <= 4 && g < 5 && b < 5;
        ok24 = ok24 && matches;
        printf("Test24(FF-TextureFactor) pass %u: rgb=(%d,%d,%d) %s\n",
               pass + 1, r, g, b, matches ? "PASS" : "FAIL");
    }
    dev->SetRenderState(D3DRS_TEXTUREFACTOR, textureFactor);
    printf("Test24(FF-TextureFactor): default=0x%08lx %s\n", textureFactor, ok24 ? "PASS" : "FAIL");
    passed += (ok24 ? 1 : 0);

    /* Sample halfway between red and green FP16 texels while switching
       between a short constant buffer and one that reaches c160. */
    DWORD highTintCode[sizeof(kPS30_TexTint) / sizeof(DWORD)];
    memcpy(highTintCode, kPS30_TexTint, sizeof(highTintCode));
    highTintCode[sizeof(highTintCode) / sizeof(DWORD) - 5] = D9_SRC(D3DSPR_CONST, 160);
    IDirect3DPixelShader9 *highTint = NULL;
    IDirect3DTexture9 *filterTex = NULL;
    D3DLOCKED_RECT filterLock;
    bool ok25 = vs3 && ps3 &&
        SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
            D3DUSAGE_QUERY_FILTER, D3DRTYPE_TEXTURE, hdrFmt)) &&
        SUCCEEDED(dev->CreatePixelShader(highTintCode, &highTint)) &&
        SUCCEEDED(dev->CreateTexture(2, 1, 1, 0, hdrFmt, D3DPOOL_MANAGED, &filterTex, NULL)) &&
        SUCCEEDED(filterTex->LockRect(0, &filterLock, NULL, 0));
    if (ok25) {
        static const WORD texels[] = { 0x3c00, 0, 0, 0x3c00, 0, 0x3c00, 0, 0x3c00 };
        memcpy(filterLock.pBits, texels, sizeof(texels));
        ok25 = SUCCEEDED(filterTex->UnlockRect(0));
        static const Vtx3DTex sampleQuad[] = {
            { -1, 1, 0.5f, 0.5f, 0.5f }, { 1, 1, 0.5f, 0.5f, 0.5f },
            { 1, -1, 0.5f, 0.5f, 0.5f }, { -1, -1, 0.5f, 0.5f, 0.5f }
        };
        const float white[] = { 1, 1, 1, 1 };
        const float halfRed[] = { 0.5f, 1, 1, 1 };
        const float halfGreen[] = { 1, 0.5f, 1, 1 };
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        dev->SetTexture(0, filterTex);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetPixelShaderConstantF(0, white, 1);
        dev->SetPixelShaderConstantF(160, halfRed, 1);
        for (UINT pass = 0; pass < 4; ++pass) {
            if (pass == 2) dev->SetPixelShaderConstantF(0, halfGreen, 1);
            dev->SetPixelShader((pass & 1) ? highTint : ps3);
            r = g = b = 0;
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0);
            dev->BeginScene();
            const HRESULT draw = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, sampleQuad, sizeof(Vtx3DTex));
            dev->EndScene();
            const int expectedRed = (pass & 1) ? 64 : 128;
            const int expectedGreen = pass == 2 ? 64 : 128;
            const bool matches = SUCCEEDED(draw) && SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) &&
                sample_bb(dev, 192, 192, &r, &g, &b) &&
                abs(r - expectedRed) <= 4 && abs(g - expectedGreen) <= 4 && b < 5;
            ok25 = ok25 && matches;
            printf("Test25(FP16-Linear, shorter and full CB) pass %u: rgb=(%d,%d,%d) %s\n",
                   pass + 1, r, g, b, matches ? "PASS" : "FAIL");
        }
        dev->SetTexture(0, NULL);
        dev->SetPixelShader(NULL);
    }
    if (filterTex) filterTex->Release();
    if (highTint) highTint->Release();
    printf("Test25(FP16-Linear, shorter and full CB): %s\n", ok25 ? "PASS" : "FAIL");
    passed += (ok25 ? 1 : 0);

    /* Test 26: SM3.0 NaN guard (nrm/rsq/rcp at 0) + FP16 RT overflow clamp */
    bool ok26 = false;
    {
        static const DWORD kPS30_NanAndFp16Write[] = {
            D3DPS_VERSION(3, 0),
            D9_OP(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xF), 0u, 0u, 0u, 0u,
            D9_OP(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 1, 0xF), 0x47C35000u, 0u, 0u, 0x3F800000u, /* 100000.0, 0, 0, 1 */
            D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_CONST, 0),
            D9_OP(D3DSIO_NRM, 2), D9_DST(D3DSPR_TEMP, 0, 0x7), D9_SRC(D3DSPR_CONST, 0),
            D9_OP(D3DSIO_RSQ, 2), D9_DST(D3DSPR_TEMP, 1, 0xF), D9_SRC(D3DSPR_CONST, 0),
            D9_OP(D3DSIO_RCP, 2), D9_DST(D3DSPR_TEMP, 2, 0xF), D9_SRC(D3DSPR_CONST, 0),
            D9_OP(D3DSIO_ADD, 3), D9_DST(D3DSPR_TEMP, 1, 0xF), D9_SRC(D3DSPR_TEMP, 1), D9_SRC(D3DSPR_TEMP, 2),
            D9_OP(D3DSIO_MUL, 3), D9_DST(D3DSPR_TEMP, 1, 0xF), D9_SRC(D3DSPR_TEMP, 1), D9_SRC(D3DSPR_CONST, 0),
            D9_OP(D3DSIO_ADD, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0), D9_SRC(D3DSPR_TEMP, 1),
            D9_OP(D3DSIO_ADD, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0), D9_SRC(D3DSPR_CONST, 1),
            D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0),
            D3DPS_END()
        };
        static const DWORD kPS30_Reinhard[] = {
            D3DPS_VERSION(3, 0),
            D9_OP(D3DSIO_DCL, 2), D9_DCL_USAGE(D3DDECLUSAGE_TEXCOORD, 0), D9_DST(D3DSPR_INPUT, 0, 0xF),
            D9_OP(D3DSIO_DCL, 2), D9_DCL_TEX(D3DSTT_2D), D9_DST(D3DSPR_SAMPLER, 0, 0xF),
            D9_OP(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xF), 0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u,
            D9_OP(D3DSIO_TEX, 3), D9_DST(D3DSPR_TEMP, 0, 0xF), D9_SRC(D3DSPR_INPUT, 0), D9_SRC(D3DSPR_SAMPLER, 0),
            D9_OP(D3DSIO_ADD, 3), D9_DST(D3DSPR_TEMP, 1, 0xF), D9_SRC(D3DSPR_TEMP, 0), D9_SRC(D3DSPR_CONST, 0),
            D9_OP(D3DSIO_RCP, 2), D9_DST(D3DSPR_TEMP, 1, 0x7), D9_SRC(D3DSPR_TEMP, 1),
            D9_OP(D3DSIO_MUL, 3), D9_DST(D3DSPR_TEMP, 0, 0x7), D9_SRC(D3DSPR_TEMP, 0), D9_SRC(D3DSPR_TEMP, 1),
            D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEMP, 0, 0x8), D9_SRC(D3DSPR_CONST, 0),
            D9_OP(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xF), D9_SRC(D3DSPR_TEMP, 0),
            D3DPS_END()
        };
        static const Vtx3DTex q26[4] = {
            { -1, 1, 0.5f, 0.0f, 0.0f }, { 1, 1, 0.5f, 1.0f, 0.0f },
            { 1, -1, 0.5f, 1.0f, 1.0f }, { -1, -1, 0.5f, 0.0f, 1.0f }
        };
        IDirect3DTexture9 *fp16Rt = NULL;
        IDirect3DSurface9 *fp16Surf = NULL;
        IDirect3DSurface9 *origRt = NULL;
        IDirect3DPixelShader9 *psWrite = NULL;
        IDirect3DPixelShader9 *psTone = NULL;
        if (vs3 &&
            SUCCEEDED(dev->GetRenderTarget(0, &origRt)) &&
            SUCCEEDED(dev->CreateTexture(32, 32, 1, D3DUSAGE_RENDERTARGET, hdrFmt, D3DPOOL_DEFAULT, &fp16Rt, NULL)) &&
            SUCCEEDED(fp16Rt->GetSurfaceLevel(0, &fp16Surf)) &&
            SUCCEEDED(dev->CreatePixelShader(kPS30_NanAndFp16Write, &psWrite)) &&
            SUCCEEDED(dev->CreatePixelShader(kPS30_Reinhard, &psTone))) {
            dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            dev->SetRenderState(D3DRS_ZENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
            dev->SetVertexShader(vs3);

            dev->SetRenderTarget(0, fp16Surf);
            dev->SetPixelShader(psWrite);
            dev->SetTexture(0, NULL);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
            dev->BeginScene();
            HRESULT d1 = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, q26, sizeof(q26[0]));
            dev->EndScene();

            dev->SetRenderTarget(0, origRt);
            dev->SetPixelShader(psTone);
            dev->SetTexture(0, fp16Rt);
            dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
            dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000u, 1.0f, 0);
            dev->BeginScene();
            HRESULT d2 = dev->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, q26, sizeof(q26[0]));
            dev->EndScene();
            dev->SetTexture(0, NULL);
            dev->SetPixelShader(NULL);

            r = g = b = 0;
            if (SUCCEEDED(d1) && SUCCEEDED(d2) && SUCCEEDED(dev->Present(NULL, NULL, NULL, NULL)) &&
                sample_bb(dev, 192, 192, &r, &g, &b)) {
                ok26 = (r > 240 && g < 10 && b < 10);
            }
            printf("Test26(SM3.0-NaN-FP16-Guard): rgb=(%d,%d,%d) %s\n", r, g, b, ok26 ? "PASS" : "FAIL");
        } else {
            printf("Test26(SM3.0-NaN-FP16-Guard): setup FAIL\n");
        }
        if (psTone) psTone->Release();
        if (psWrite) psWrite->Release();
        if (fp16Surf) fp16Surf->Release();
        if (fp16Rt) fp16Rt->Release();
        if (origRt) origRt->Release();
    }
    passed += (ok26 ? 1 : 0);
    printf("SUMMARY: %d/26 PASS\n", passed);

    if (hold_sec > 0) {
        DWORD end = GetTickCount() + (DWORD)hold_sec * 1000u;
        MSG msg;
        while ((LONG)(end - GetTickCount()) > 0) {
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
            dev->Present(NULL, NULL, NULL, NULL);
            Sleep(100);
        }
    }

    if (ps3) ps3->Release();
    if (vs3) vs3->Release();
    if (ps2) ps2->Release();
    if (vs2) vs2->Release();
    if (quadTex) quadTex->Release();
    dev->Release();
    d3d->Release();
    DestroyWindow(hwnd);
    FreeLibrary(hMod);
    return (passed == 26) ? 0 : 5;
}
