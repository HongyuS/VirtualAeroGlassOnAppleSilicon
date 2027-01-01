// SPDX-License-Identifier: MIT
// Lightweight OpenGL 1.1-1.5 -> Direct3D 9 wrapper for XP Neptune (v0.8.0).
// Reuses the local d3d9.dll (Neptune v2 streaming ring + Triton + DXMT/Metal).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d9.h>
#include <d3d9types.h>
#include <gl/gl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ---- GL 1.2-1.5 / ARB constants not in XP <gl/gl.h> ---- */
#ifndef GL_BGR_EXT
#define GL_BGR_EXT                        0x80E0
#endif
#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT                       0x80E1
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE                  0x812F
#endif
#ifndef GL_TEXTURE0_ARB
#define GL_TEXTURE0_ARB                   0x84C0
#define GL_ACTIVE_TEXTURE_ARB             0x84E0
#define GL_CLIENT_ACTIVE_TEXTURE_ARB      0x84E1
#define GL_MAX_TEXTURE_UNITS_ARB          0x84E2
#endif
#ifndef GL_ARRAY_BUFFER_ARB
#define GL_ARRAY_BUFFER_ARB               0x8892
#define GL_ELEMENT_ARRAY_BUFFER_ARB       0x8893
#define GL_WRITE_ONLY_ARB                 0x88B9
#define GL_READ_ONLY_ARB                  0x88B8
#define GL_READ_WRITE_ARB                 0x88BA
#endif
#ifndef GL_COMBINE_ARB
#define GL_COMBINE_ARB                    0x8570
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#define GL_TEXTURE_MAX_ANISOTROPY_EXT     0x84FE
#endif
#ifndef GL_LIGHT_MODEL_COLOR_CONTROL
#define GL_LIGHT_MODEL_COLOR_CONTROL      0x81F8
#define GL_SINGLE_COLOR                   0x81F9
#define GL_SEPARATE_SPECULAR_COLOR        0x81FA
#endif
#ifndef GL_RESCALE_NORMAL
#define GL_RESCALE_NORMAL                 0x803A
#endif
#ifndef PFD_GENERIC_ACCELERATED
#define PFD_GENERIC_ACCELERATED           0x00001000
#endif
#ifndef GL_MULTISAMPLE_ARB
#define GL_MULTISAMPLE_ARB                0x809D
#endif
#ifndef GL_GENERATE_MIPMAP
#define GL_GENERATE_MIPMAP                0x8191
#endif
#ifndef GL_MAX_3D_TEXTURE_SIZE
#define GL_MAX_3D_TEXTURE_SIZE            0x8073
#endif
#ifndef GL_MAX_CUBE_MAP_TEXTURE_SIZE
#define GL_MAX_CUBE_MAP_TEXTURE_SIZE      0x851C
#endif
#ifndef GL_MAX_ELEMENTS_VERTICES
#define GL_MAX_ELEMENTS_VERTICES          0x80E8
#endif
#ifndef GL_MAX_ELEMENTS_INDICES
#define GL_MAX_ELEMENTS_INDICES           0x80E9
#endif
#ifndef GL_SMOOTH_POINT_SIZE_RANGE
#define GL_SMOOTH_POINT_SIZE_RANGE        0x0B12
#endif
#ifndef GL_SMOOTH_LINE_WIDTH_RANGE
#define GL_SMOOTH_LINE_WIDTH_RANGE        0x0B22
#endif
#ifndef GL_ALIASED_POINT_SIZE_RANGE
#define GL_ALIASED_POINT_SIZE_RANGE       0x846D
#endif
#ifndef GL_ALIASED_LINE_WIDTH_RANGE
#define GL_ALIASED_LINE_WIDTH_RANGE       0x846E
#endif
#ifndef GL_TEXTURE_BINDING_2D
#define GL_TEXTURE_BINDING_2D             0x8069
#endif
#ifndef GL_CURRENT_TEXTURE_COORDS
#define GL_CURRENT_TEXTURE_COORDS         0x0B03
#endif
#ifndef GL_ACTIVE_TEXTURE_ARB
#define GL_ACTIVE_TEXTURE_ARB             0x84E0
#endif

#ifndef VAG_GL_ICD
static HMODULE g_hGLMod = NULL;
#endif
static HMODULE g_hD3D9Mod = NULL;
static FILE *g_traceGL = NULL;
static bool g_traceGLInit = false;

static void traceGL(const char *fmt, ...) {
    if (!g_traceGLInit) {
        g_traceGLInit = true;
        char path[MAX_PATH];
        DWORD length = GetEnvironmentVariableA("VAG_XPGL_TRACE", path, sizeof(path));
        if (length && length < sizeof(path)) {
            g_traceGL = fopen(path, "a");
        }
    }
    if (!g_traceGL) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_traceGL, fmt, ap);
    va_end(ap);
    fflush(g_traceGL);
}

typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT);

static HMODULE load_local_d3d9() {
    if (g_hD3D9Mod) return g_hD3D9Mod;
    WCHAR path[MAX_PATH];
    size_t prefix;
#ifdef VAG_GL_ICD
    // The system ICD is loaded by unrelated OpenGL clients. Only load the
    // private backend installed by the driver INF in the system directory.
    // Do not fall back to the client directory, PATH or development folders.
    static const WCHAR backend[] = L"\\vagd3d9.dll";
    UINT length = GetSystemDirectoryW(path, MAX_PATH);
    if (!length || length >= MAX_PATH) return NULL;
    prefix = length;
#else
    // An application-local wrapper uses only its explicitly deployed sibling.
    static const WCHAR backend[] = L"d3d9.dll";
    DWORD length = g_hGLMod ? GetModuleFileNameW(g_hGLMod, path, MAX_PATH) : 0;
    // XP may not terminate the buffer if GetModuleFileNameW truncates it.
    if (!length || length >= MAX_PATH) return NULL;
    WCHAR *slash = wcsrchr(path, L'\\');
    if (!slash) return NULL;
    prefix = (size_t)(slash + 1 - path);
#endif
    if (prefix > MAX_PATH - sizeof(backend) / sizeof(backend[0])) return NULL;
    memcpy(path + prefix, backend, sizeof(backend));
    g_hD3D9Mod = LoadLibraryW(path);
    return g_hD3D9Mod;
}

/* ---- Math helpers (column-major OpenGL <-> row-major D3D9) ---- */
/* Note: OpenGL stores matrices column-major, which in memory is the exact same
   16-float layout as D3D9 row-major for row-vector multiplication (v * M)! */
static void mat4_identity(float m[16]) {
    memset(m, 0, sizeof(float) * 16);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat4_mul(float out[16], const float a[16], const float b[16]) {
    float r[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    memcpy(out, r, sizeof(r));
}

static DWORD f_to_u8(float x) {
    if (x <= 0.0f) return 0;
    if (x >= 1.0f) return 255;
    return (DWORD)(x * 255.0f + 0.5f);
}

static DWORD pack_argb(float r, float g, float b, float a) {
    return (f_to_u8(a) << 24) | (f_to_u8(r) << 16) | (f_to_u8(g) << 8) | f_to_u8(b);
}

static DWORD map_gl_cmp(GLenum fn) {
    switch (fn) {
    case GL_NEVER:    return D3DCMP_NEVER;
    case GL_LESS:     return D3DCMP_LESS;
    case GL_EQUAL:    return D3DCMP_EQUAL;
    case GL_LEQUAL:   return D3DCMP_LESSEQUAL;
    case GL_GREATER:  return D3DCMP_GREATER;
    case GL_NOTEQUAL: return D3DCMP_NOTEQUAL;
    case GL_GEQUAL:   return D3DCMP_GREATEREQUAL;
    case GL_ALWAYS:   return D3DCMP_ALWAYS;
    default:          return D3DCMP_LESS;
    }
}

static DWORD map_gl_blend(GLenum fn) {
    switch (fn) {
    case GL_ZERO:                return D3DBLEND_ZERO;
    case GL_ONE:                 return D3DBLEND_ONE;
    case GL_SRC_COLOR:           return D3DBLEND_SRCCOLOR;
    case GL_ONE_MINUS_SRC_COLOR: return D3DBLEND_INVSRCCOLOR;
    case GL_SRC_ALPHA:           return D3DBLEND_SRCALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return D3DBLEND_INVSRCALPHA;
    case GL_DST_ALPHA:           return D3DBLEND_DESTALPHA;
    case GL_ONE_MINUS_DST_ALPHA: return D3DBLEND_INVDESTALPHA;
    case GL_DST_COLOR:           return D3DBLEND_DESTCOLOR;
    case GL_ONE_MINUS_DST_COLOR: return D3DBLEND_INVDESTCOLOR;
    case GL_SRC_ALPHA_SATURATE:  return D3DBLEND_SRCALPHASAT;
    default:                     return D3DBLEND_ONE;
    }
}

static DWORD map_gl_stencil_op(GLenum op) {
    switch (op) {
    case GL_KEEP:      return D3DSTENCILOP_KEEP;
    case GL_ZERO:      return D3DSTENCILOP_ZERO;
    case GL_REPLACE:   return D3DSTENCILOP_REPLACE;
    case GL_INCR:      return D3DSTENCILOP_INCRSAT;
    case GL_DECR:      return D3DSTENCILOP_DECRSAT;
    case GL_INVERT:    return D3DSTENCILOP_INVERT;
    default:           return D3DSTENCILOP_KEEP;
    }
}

static DWORD map_gl_wrap(GLint w) {
    if (w == GL_CLAMP || w == GL_CLAMP_TO_EDGE) return D3DTADDRESS_CLAMP;
    return D3DTADDRESS_WRAP;
}

static DWORD map_gl_filter(GLint f, bool isMin) {
    switch (f) {
    case GL_NEAREST:
    case GL_NEAREST_MIPMAP_NEAREST:
    case GL_NEAREST_MIPMAP_LINEAR:
        return D3DTEXF_POINT;
    default:
        return D3DTEXF_LINEAR;
    }
    (void)isMin;
}

static DWORD map_gl_mipfilter(GLint f) {
    switch (f) {
    case GL_NEAREST_MIPMAP_NEAREST:
    case GL_LINEAR_MIPMAP_NEAREST:
        return D3DTEXF_POINT;
    case GL_NEAREST_MIPMAP_LINEAR:
    case GL_LINEAR_MIPMAP_LINEAR:
        return D3DTEXF_LINEAR;
    default:
        return D3DTEXF_NONE;
    }
}

/* ---- Vertex format ---- */
struct XpGLVertex {
    float x, y, z;
    float nx, ny, nz;
    DWORD color;
    float u0, v0;
    float u1, v1;
};
#define XPGL_FVF (D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE | D3DFVF_TEX2)

/* ---- Textures ---- */
/* 4096 maximum dimension gives 13 levels including level zero. */
#define XPGL_MAX_MIPS 13u
struct XpGLTexLevel {
    UINT width, height;
    GLint internalFormat;
    BYTE *pixels; /* converted BGRA8 (D3DFMT_A8R8G8B8) */
    RECT dirtyRect;
    bool dirty;
};
struct XpGLTexture {
    GLuint id;
    GLint minFilter, magFilter, wrapS, wrapT;
    XpGLTexLevel image[XPGL_MAX_MIPS];
    IDirect3DTexture9 *tex9;
    UINT gpuWidth, gpuHeight, gpuLevels;
    XpGLTexture *next;
};

/* ---- VBOs (GL_ARB_vertex_buffer_object) ---- */
struct XpGLBuffer {
    GLuint id;
    UINT size;
    BYTE *data;
    XpGLBuffer *next;
};

/* ---- Display Lists ---- */
enum XpGLListOpKind {
    OP_BEGIN = 1, OP_END, OP_VERTEX, OP_COLOR, OP_NORMAL, OP_TEXCOORD,
    OP_ENABLE, OP_DISABLE, OP_BIND_TEX, OP_PUSH_MTX, OP_POP_MTX,
    OP_MULT_MTX, OP_MATERIAL_DIFF, OP_SHADE_MODEL
};

struct XpGLListCmd {
    int op;
    GLenum e;
    float v[4];
};

struct XpGLListBatch {
    D3DPRIMITIVETYPE pt;
    UINT primCount;
    UINT vertCount;
    DWORD shadeModel;
    D3DMATERIAL9 material;
    XpGLVertex *verts;
    IDirect3DVertexBuffer9 *vb9;
};

struct XpGLDisplayList {
    GLuint id;
    XpGLListCmd *cmds;
    UINT count, cap;
    XpGLListBatch *batches;
    UINT batchCount;
    bool compiled;
    bool compileFailed;
    XpGLDisplayList *next;
};

/* ---- WGL Context ---- */
#define XPGL_MAX_LIGHTS 8
#define XPGL_MAX_TEX_UNITS 2
#define XPGL_MTX_STACK_MAX 32

struct XpGLContext {
    HDC hdc;
    HWND hwnd;
    UINT width, height;
    IDirect3D9 *d3d9;
    IDirect3DDevice9 *dev9;
    bool inScene;
    bool fvfSet;
    bool statesDirty;
    bool texDirty;
    GLenum lastError;
    int swapInterval;

    /* Matrix stacks */
    GLenum matrixMode;
    float mvStack[XPGL_MTX_STACK_MAX][16];
    int mvTop;
    float projStack[XPGL_MTX_STACK_MAX][16];
    int projTop;
    float texStack[XPGL_MAX_TEX_UNITS][XPGL_MTX_STACK_MAX][16];
    int texTop[XPGL_MAX_TEX_UNITS];
    bool mtxDirty;

    /* Clear & viewport */
    float clearR, clearG, clearB, clearA;
    double clearDepth;
    GLint clearStencil;
    GLint vpX, vpY, vpW, vpH;
    double depthNear, depthFar;
    GLint scX, scY, scW, scH;

    /* Current vertex attributes */
    float curR, curG, curB, curA;
    float curNX, curNY, curNZ;
    float curTC[XPGL_MAX_TEX_UNITS][2];

    /* Immediate mode batch */
    bool inBegin;
    GLenum beginMode;
    XpGLVertex *batch;
    UINT batchCount, batchCap;
    XpGLVertex *scratch;
    UINT scratchCap;
    XpGLVertex *triBuf;
    UINT triCount, triCap;
    IDirect3DVertexBuffer9 *largeVB9;
    UINT largeVBCapBytes;

    /* Core GL states */
    bool depthTest, depthMask, blend, alphaTest, cullFace, scissorTest, stencilTest;
    bool lighting, normalize, fog, colorMaterial;
    bool tex2D[XPGL_MAX_TEX_UNITS];
    GLenum activeTexUnit, clientActiveTexUnit;
    GLenum cullMode, frontFace, shadeModel, polyMode;
    GLenum depthFunc, alphaFunc, blendSrc, blendDst;
    float alphaRef;
    GLenum stencilFunc, stencilFail, stencilZFail, stencilZPass;
    GLint stencilRef;
    GLuint stencilMask, stencilWriteMask;
    GLboolean colorMaskR, colorMaskG, colorMaskB, colorMaskA;
    GLint unpackAlign, unpackRowLen, unpackSkipRows, unpackSkipPixels;

    /* Lighting & material */
    bool lightEnabled[XPGL_MAX_LIGHTS];
    D3DLIGHT9 lights[XPGL_MAX_LIGHTS];
    D3DMATERIAL9 material;
    float lightModelAmbient[4];

    /* Fog */
    GLenum fogMode;
    float fogColor[4], fogStart, fogEnd, fogDensity;

    /* TexEnv */
    GLenum texEnvMode[XPGL_MAX_TEX_UNITS];

    /* Textures & bound textures */
    GLuint nextTexId;
    XpGLTexture *texList;
    XpGLTexture *texHash[1024];
    GLuint boundTex[XPGL_MAX_TEX_UNITS];
    IDirect3DTexture9 *sentTex9[XPGL_MAX_TEX_UNITS];
    GLenum sentTexEnv[XPGL_MAX_TEX_UNITS];
    bool sentTexEnabled[XPGL_MAX_TEX_UNITS];
    bool sentTexInit[XPGL_MAX_TEX_UNITS];

    /* VBOs */
    GLuint nextBufId;
    XpGLBuffer *bufList;
    GLuint boundArrayBuf, boundElemBuf;

    /* Vertex arrays */
    bool vaVertex, vaColor, vaNormal, vaTexCoord[XPGL_MAX_TEX_UNITS];
    GLint vaVSize, vaCSize, vaTSize[XPGL_MAX_TEX_UNITS];
    GLenum vaVType, vaCType, vaNType, vaTType[XPGL_MAX_TEX_UNITS];
    GLsizei vaVStride, vaCStride, vaNStride, vaTStride[XPGL_MAX_TEX_UNITS];
    const void *vaVPtr, *vaCPtr, *vaNPtr, *vaTPtr[XPGL_MAX_TEX_UNITS];

    /* Display lists */
    GLuint nextListId;
    XpGLDisplayList *listHead;
    GLuint recordingList;
    GLenum recordingMode;
    GLuint listBase;
    XpGLDisplayList *recPtr;

    XpGLContext *nextCtx;   /* process-wide live context list */
};

/* The current context is thread-local: wglMakeCurrent only affects the
 * calling thread, and ICD entry points may be called from worker threads. */
static DWORD g_ctxTlsIndex = TLS_OUT_OF_INDEXES;
static XpGLContext *g_ctxFallback = NULL;
static XpGLContext **cur_ctx_slot(void) {
    if (g_ctxTlsIndex != TLS_OUT_OF_INDEXES) {
        XpGLContext **slot = (XpGLContext **)TlsGetValue(g_ctxTlsIndex);
        if (!slot) {
            slot = (XpGLContext **)calloc(1, sizeof(XpGLContext *));
            if (slot) TlsSetValue(g_ctxTlsIndex, slot);
            else return &g_ctxFallback;
        }
        return slot;
    }
    return &g_ctxFallback;
}
#define g_curCtx (*cur_ctx_slot())
static XpGLContext *g_ctxList = NULL;
static int g_curPixelFormat = 1;

static XpGLTexture *find_tex(XpGLContext *c, GLuint id) {
    if (!id) return NULL;
    XpGLTexture *h = c->texHash[id & 1023u];
    if (h && h->id == id) return h;
    for (XpGLTexture *t = c->texList; t; t = t->next) {
        if (t->id == id) { c->texHash[id & 1023u] = t; return t; }
    }
    return NULL;
}

static XpGLTexture *get_or_create_tex(XpGLContext *c, GLuint id) {
    if (!id) return NULL;
    XpGLTexture *t = find_tex(c, id);
    if (t) return t;
    t = (XpGLTexture *)calloc(1, sizeof(XpGLTexture));
    if (!t) return NULL;
    t->id = id;
    t->minFilter = GL_NEAREST_MIPMAP_LINEAR;
    t->magFilter = GL_LINEAR;
    t->wrapS = t->wrapT = GL_REPEAT;
    t->next = c->texList; c->texList = t;
    c->texHash[id & 1023u] = t;
    if (id >= c->nextTexId) c->nextTexId = id + 1;
    return t;
}

static void gl_error(XpGLContext *c, GLenum error) {
    if (c && c->lastError == GL_NO_ERROR) c->lastError = error;
}

static void tex_dirty_rect(XpGLTexLevel &l, LONG x, LONG y, LONG w, LONG h) {
    RECT r = { x, y, x + w, y + h };
    if (!l.dirty) l.dirtyRect = r;
    else {
        if (r.left < l.dirtyRect.left) l.dirtyRect.left = r.left;
        if (r.top < l.dirtyRect.top) l.dirtyRect.top = r.top;
        if (r.right > l.dirtyRect.right) l.dirtyRect.right = r.right;
        if (r.bottom > l.dirtyRect.bottom) l.dirtyRect.bottom = r.bottom;
    }
    l.dirty = true;
}

static void invalidate_tex_bindings(XpGLContext *c, XpGLTexture *t) {
    for (UINT u = 0; u < XPGL_MAX_TEX_UNITS; ++u) {
        if (c->boundTex[u] == t->id || (t->tex9 && c->sentTex9[u] == t->tex9)) {
            c->sentTexInit[u] = false;
            c->sentTex9[u] = NULL;
        }
    }
    c->texDirty = true;
}

static void release_tex_gpu(XpGLContext *c, XpGLTexture *t) {
    invalidate_tex_bindings(c, t);
    if (t->tex9) t->tex9->Release();
    t->tex9 = NULL;
    t->gpuWidth = t->gpuHeight = t->gpuLevels = 0;
}

static void free_tex_images(XpGLTexture *t) {
    for (UINT i=0; i<XPGL_MAX_MIPS; ++i) free(t->image[i].pixels);
}

/* D3D allocates a contiguous chain. Keep explicitly defined GL levels and
 * use every dimension-compatible level from zero. For missing levels keep
 * the existing fallback using the contiguous subset; do not invent mip contents. */
static UINT tex_contiguous_levels(const XpGLTexture *t) {
    UINT w=t->image[0].width, h=t->image[0].height;
    if (!w || !h || !t->image[0].pixels) return 0;
    UINT n=1;
    while (n < XPGL_MAX_MIPS && (w > 1 || h > 1)) {
        w=w>1?w>>1:1; h=h>1?h>>1:1;
        if (!t->image[n].pixels || t->image[n].width != w || t->image[n].height != h) break;
        ++n;
    }
    return n;
}

static XpGLBuffer *find_buf(XpGLContext *c, GLuint id) {
    if (!id) return NULL;
    for (XpGLBuffer *b = c->bufList; b; b = b->next) if (b->id == id) return b;
    return NULL;
}

static XpGLDisplayList *find_list(XpGLContext *c, GLuint id) {
    if (!id) return NULL;
    for (XpGLDisplayList *l = c->listHead; l; l = l->next) if (l->id == id) return l;
    return NULL;
}

static void list_push_cmd(XpGLContext *c, int op, GLenum e, float x, float y, float z, float w) {
    XpGLDisplayList *l = c->recPtr;
    if (!l) return;
    if (l->count >= l->cap) {
        UINT nc = l->cap ? l->cap * 2 : 64;
        XpGLListCmd *np = (XpGLListCmd *)realloc(l->cmds, nc * sizeof(XpGLListCmd));
        if (!np) return;
        l->cmds = np; l->cap = nc;
    }
    XpGLListCmd &cmd = l->cmds[l->count++];
    cmd.op = op; cmd.e = e; cmd.v[0] = x; cmd.v[1] = y; cmd.v[2] = z; cmd.v[3] = w;
}

static float *cur_matrix(XpGLContext *c) {
    if (c->matrixMode == GL_PROJECTION) return c->projStack[c->projTop];
    if (c->matrixMode == GL_TEXTURE) {
        UINT u = (c->activeTexUnit >= GL_TEXTURE0_ARB && c->activeTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS)
                 ? (c->activeTexUnit - GL_TEXTURE0_ARB) : 0;
        return c->texStack[u][c->texTop[u]];
    }
    return c->mvStack[c->mvTop];
}

static void ensure_scene(XpGLContext *c) {
    if (!c || !c->dev9) return;
    if (!c->inScene) {
        c->dev9->BeginScene();
        c->inScene = true;
    }
}

static void sync_transforms(XpGLContext *c) {
    if (!c->mtxDirty) return;
    c->dev9->SetTransform(D3DTS_WORLD, (const D3DMATRIX *)c->mvStack[c->mvTop]);
    D3DMATRIX id; mat4_identity((float *)&id);
    c->dev9->SetTransform(D3DTS_VIEW, &id);
    /* Map OpenGL Z NDC [-1, 1] -> D3D9 Z NDC [0, 1] */
    float zfix[16];
    mat4_identity(zfix);
    zfix[10] = 0.5f;
    zfix[14] = 0.5f;
    float p[16];
    mat4_mul(p, zfix, c->projStack[c->projTop]);
    c->dev9->SetTransform(D3DTS_PROJECTION, (const D3DMATRIX *)p);
    c->mtxDirty = false;
}

static void sync_viewport(XpGLContext *c) {
    if (!c->dev9) return;
    D3DVIEWPORT9 vp;
    vp.X = (DWORD)(c->vpX < 0 ? 0 : c->vpX);
    GLint top = (GLint)c->height - (c->vpY + c->vpH);
    vp.Y = (DWORD)(top < 0 ? 0 : top);
    vp.Width = (DWORD)(c->vpW > 0 ? c->vpW : c->width);
    vp.Height = (DWORD)(c->vpH > 0 ? c->vpH : c->height);
    if (vp.X + vp.Width > c->width) vp.Width = (vp.X < c->width) ? (c->width - vp.X) : 1;
    if (vp.Y + vp.Height > c->height) vp.Height = (vp.Y < c->height) ? (c->height - vp.Y) : 1;
    vp.MinZ = (float)c->depthNear;
    vp.MaxZ = (float)c->depthFar;
    c->dev9->SetViewport(&vp);
}

static void sync_texture(XpGLContext *c, UINT unit) {
    if (!c->dev9) return;
    bool wantOn = c->tex2D[unit] && c->boundTex[unit] != 0;
    if (!wantOn) {
        if (!c->sentTexInit[unit] || c->sentTexEnabled[unit] || c->sentTex9[unit] != NULL) {
            c->dev9->SetTexture(unit, NULL);
            c->dev9->SetTextureStageState(unit, D3DTSS_COLOROP, D3DTOP_DISABLE);
            c->dev9->SetTextureStageState(unit, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
            c->sentTex9[unit] = NULL;
            c->sentTexEnabled[unit] = false;
            c->sentTexInit[unit] = true;
        }
        return;
    }
    XpGLTexture *t = find_tex(c, c->boundTex[unit]);
    if (!t || !t->image[0].pixels) {
        if (!c->sentTexInit[unit] || c->sentTexEnabled[unit] || c->sentTex9[unit] != NULL) {
            c->dev9->SetTexture(unit, NULL);
            c->dev9->SetTextureStageState(unit, D3DTSS_COLOROP, D3DTOP_DISABLE);
            c->dev9->SetTextureStageState(unit, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
            c->sentTex9[unit] = NULL;
            c->sentTexEnabled[unit] = false;
            c->sentTexInit[unit] = true;
        }
        return;
    }
    UINT levels=tex_contiguous_levels(t);
    if (!levels) return;
    UINT w=t->image[0].width, h=t->image[0].height;
    if (t->tex9 && (t->gpuWidth!=w || t->gpuHeight!=h || t->gpuLevels!=levels))
        release_tex_gpu(c,t);
    if (!t->tex9) {
        if (FAILED(c->dev9->CreateTexture(w,h,levels,0,D3DFMT_A8R8G8B8,D3DPOOL_MANAGED,&t->tex9,NULL)) || !t->tex9) {
            gl_error(c,GL_OUT_OF_MEMORY); return;
        }
        t->gpuWidth=w; t->gpuHeight=h; t->gpuLevels=levels;
        for (UINT i=0;i<levels;++i) {
            XpGLTexLevel &l=t->image[i];
            tex_dirty_rect(l,0,0,l.width,l.height);
        }
    }
    for (UINT i=0;i<levels;++i) {
        XpGLTexLevel &l=t->image[i];
        if (!l.dirty) continue;
        RECT r=l.dirtyRect; D3DLOCKED_RECT lr={};
        if (SUCCEEDED(t->tex9->LockRect(i,&lr,&r,0))) {
            UINT rowBytes=(UINT)(r.right-r.left)*4, pitch=l.width*4;
            const BYTE *src=l.pixels+(size_t)r.top*pitch+(size_t)r.left*4;
            for (LONG y=r.top;y<r.bottom;++y) {
                memcpy((BYTE *)lr.pBits+(y-r.top)*lr.Pitch,src+(y-r.top)*pitch,rowBytes);
            }
            if (SUCCEEDED(t->tex9->UnlockRect(i))) l.dirty=false;
        }
    }
    if (!c->sentTexInit[unit] || c->sentTex9[unit] != t->tex9) {
        c->dev9->SetTexture(unit, t->tex9);
        c->dev9->SetSamplerState(unit, D3DSAMP_ADDRESSU, map_gl_wrap(t->wrapS));
        c->dev9->SetSamplerState(unit, D3DSAMP_ADDRESSV, map_gl_wrap(t->wrapT));
        c->dev9->SetSamplerState(unit, D3DSAMP_MINFILTER, map_gl_filter(t->minFilter, true));
        c->dev9->SetSamplerState(unit, D3DSAMP_MAGFILTER, map_gl_filter(t->magFilter, false));
        c->dev9->SetSamplerState(unit, D3DSAMP_MIPFILTER, map_gl_mipfilter(t->minFilter));
        c->sentTex9[unit] = t->tex9;
    }
    if (!c->sentTexInit[unit] || !c->sentTexEnabled[unit] || c->sentTexEnv[unit] != c->texEnvMode[unit]) {
        DWORD cOp = D3DTOP_MODULATE, aOp = D3DTOP_MODULATE;
        if (c->texEnvMode[unit] == GL_REPLACE) { cOp = D3DTOP_SELECTARG1; aOp = D3DTOP_SELECTARG1; }
        else if (c->texEnvMode[unit] == GL_DECAL) { cOp = D3DTOP_BLENDTEXTUREALPHA; aOp = D3DTOP_SELECTARG2; }
        else if (c->texEnvMode[unit] == GL_ADD) { cOp = D3DTOP_ADD; aOp = D3DTOP_MODULATE; }
        c->dev9->SetTextureStageState(unit, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        c->dev9->SetTextureStageState(unit, D3DTSS_COLORARG2, unit == 0 ? D3DTA_DIFFUSE : D3DTA_CURRENT);
        c->dev9->SetTextureStageState(unit, D3DTSS_COLOROP, cOp);
        c->dev9->SetTextureStageState(unit, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        c->dev9->SetTextureStageState(unit, D3DTSS_ALPHAARG2, unit == 0 ? D3DTA_DIFFUSE : D3DTA_CURRENT);
        c->dev9->SetTextureStageState(unit, D3DTSS_ALPHAOP, aOp);
        c->dev9->SetTextureStageState(unit, D3DTSS_TEXCOORDINDEX, unit);
        c->sentTexEnv[unit] = c->texEnvMode[unit];
        c->sentTexEnabled[unit] = true;
        c->sentTexInit[unit] = true;
    }
}

static void sync_states(XpGLContext *c) {
    if (!c->dev9) return;
    ensure_scene(c);
    sync_transforms(c);
    if (!c->fvfSet) {
        c->dev9->SetVertexShader(NULL);
        c->dev9->SetPixelShader(NULL);
        c->dev9->SetFVF(XPGL_FVF);
        c->fvfSet = true;
    }
    if (!c->statesDirty && !c->texDirty) return;
    if (c->statesDirty) {
    c->dev9->SetRenderState(D3DRS_ZENABLE, c->depthTest ? D3DZB_TRUE : D3DZB_FALSE);
    c->dev9->SetRenderState(D3DRS_ZWRITEENABLE, c->depthMask ? TRUE : FALSE);
    c->dev9->SetRenderState(D3DRS_ZFUNC, map_gl_cmp(c->depthFunc));
    c->dev9->SetRenderState(D3DRS_ALPHABLENDENABLE, c->blend ? TRUE : FALSE);
    c->dev9->SetRenderState(D3DRS_SRCBLEND, map_gl_blend(c->blendSrc));
    c->dev9->SetRenderState(D3DRS_DESTBLEND, map_gl_blend(c->blendDst));
    c->dev9->SetRenderState(D3DRS_ALPHATESTENABLE, c->alphaTest ? TRUE : FALSE);
    c->dev9->SetRenderState(D3DRS_ALPHAFUNC, map_gl_cmp(c->alphaFunc));
    c->dev9->SetRenderState(D3DRS_ALPHAREF, f_to_u8(c->alphaRef));
    c->dev9->SetRenderState(D3DRS_SCISSORTESTENABLE, c->scissorTest ? TRUE : FALSE);
    if (c->scissorTest) {
        RECT r;
        r.left = c->scX; r.right = c->scX + c->scW;
        r.top = (LONG)c->height - (c->scY + c->scH);
        r.bottom = (LONG)c->height - c->scY;
        c->dev9->SetScissorRect(&r);
    }
    c->dev9->SetRenderState(D3DRS_STENCILENABLE, c->stencilTest ? TRUE : FALSE);
    c->dev9->SetRenderState(D3DRS_STENCILFUNC, map_gl_cmp(c->stencilFunc));
    c->dev9->SetRenderState(D3DRS_STENCILREF, (DWORD)c->stencilRef);
    c->dev9->SetRenderState(D3DRS_STENCILMASK, c->stencilMask);
    c->dev9->SetRenderState(D3DRS_STENCILWRITEMASK, c->stencilWriteMask);
    c->dev9->SetRenderState(D3DRS_STENCILFAIL, map_gl_stencil_op(c->stencilFail));
    c->dev9->SetRenderState(D3DRS_STENCILZFAIL, map_gl_stencil_op(c->stencilZFail));
    c->dev9->SetRenderState(D3DRS_STENCILPASS, map_gl_stencil_op(c->stencilZPass));

    DWORD cm = 0;
    if (c->colorMaskR) cm |= D3DCOLORWRITEENABLE_RED;
    if (c->colorMaskG) cm |= D3DCOLORWRITEENABLE_GREEN;
    if (c->colorMaskB) cm |= D3DCOLORWRITEENABLE_BLUE;
    if (c->colorMaskA) cm |= D3DCOLORWRITEENABLE_ALPHA;
    c->dev9->SetRenderState(D3DRS_COLORWRITEENABLE, cm);

    /* OpenGL CCW front face == D3D9 CULL_CW when culling back faces (no Z-flip needed!) */
    DWORD d3dCull = D3DCULL_NONE;
    if (c->cullFace) {
        bool ccwFront = (c->frontFace == GL_CCW);
        bool cullBack = (c->cullMode == GL_BACK);
        if (c->cullMode == GL_FRONT_AND_BACK) d3dCull = D3DCULL_CCW;
        else d3dCull = (ccwFront == cullBack) ? D3DCULL_CW : D3DCULL_CCW;
    }
    c->dev9->SetRenderState(D3DRS_CULLMODE, d3dCull);
    c->dev9->SetRenderState(D3DRS_SHADEMODE, (c->shadeModel == GL_FLAT) ? D3DSHADE_FLAT : D3DSHADE_GOURAUD);
    c->dev9->SetRenderState(D3DRS_FILLMODE, (c->polyMode == GL_LINE) ? D3DFILL_WIREFRAME : ((c->polyMode == GL_POINT) ? D3DFILL_POINT : D3DFILL_SOLID));

    c->dev9->SetRenderState(D3DRS_LIGHTING, c->lighting ? TRUE : FALSE);
    c->dev9->SetRenderState(D3DRS_NORMALIZENORMALS, c->normalize ? TRUE : FALSE);
    c->dev9->SetRenderState(D3DRS_COLORVERTEX, (!c->lighting || c->colorMaterial) ? TRUE : FALSE);
    c->dev9->SetRenderState(D3DRS_DIFFUSEMATERIALSOURCE, c->colorMaterial ? D3DMCS_COLOR1 : D3DMCS_MATERIAL);
    c->dev9->SetRenderState(D3DRS_AMBIENTMATERIALSOURCE, c->colorMaterial ? D3DMCS_COLOR1 : D3DMCS_MATERIAL);
    if (c->lighting) {
        c->dev9->SetRenderState(D3DRS_AMBIENT, pack_argb(c->lightModelAmbient[0], c->lightModelAmbient[1], c->lightModelAmbient[2], c->lightModelAmbient[3]));
        c->dev9->SetMaterial(&c->material);
        for (DWORD i = 0; i < XPGL_MAX_LIGHTS; ++i) {
            c->dev9->LightEnable(i, c->lightEnabled[i] ? TRUE : FALSE);
            if (c->lightEnabled[i]) c->dev9->SetLight(i, &c->lights[i]);
        }
    }

    c->dev9->SetRenderState(D3DRS_FOGENABLE, c->fog ? TRUE : FALSE);
    if (c->fog) {
        c->dev9->SetRenderState(D3DRS_FOGCOLOR, pack_argb(c->fogColor[0], c->fogColor[1], c->fogColor[2], c->fogColor[3]));
        DWORD fm = (c->fogMode == GL_EXP) ? D3DFOG_EXP : ((c->fogMode == GL_EXP2) ? D3DFOG_EXP2 : D3DFOG_LINEAR);
        c->dev9->SetRenderState(D3DRS_FOGTABLEMODE, fm);
        c->dev9->SetRenderState(D3DRS_FOGSTART, *(DWORD *)&c->fogStart);
        c->dev9->SetRenderState(D3DRS_FOGEND, *(DWORD *)&c->fogEnd);
        c->dev9->SetRenderState(D3DRS_FOGDENSITY, *(DWORD *)&c->fogDensity);
    }
    c->statesDirty = false;
    } /* if (c->statesDirty) */

    if (c->texDirty) {
        for (UINT u = 0; u < XPGL_MAX_TEX_UNITS; ++u) sync_texture(c, u);
        c->texDirty = false;
    }
}

static void push_vertex(XpGLContext *c, float x, float y, float z) {
    if (c->batchCount >= c->batchCap) {
        UINT nc = c->batchCap ? c->batchCap * 2 : 256;
        XpGLVertex *np = (XpGLVertex *)realloc(c->batch, nc * sizeof(XpGLVertex));
        if (!np) return;
        c->batch = np; c->batchCap = nc;
    }
    XpGLVertex &v = c->batch[c->batchCount++];
    v.x = x; v.y = y; v.z = z;
    v.nx = c->curNX; v.ny = c->curNY; v.nz = c->curNZ;
    v.color = pack_argb(c->curR, c->curG, c->curB, c->curA);
    v.u0 = c->curTC[0][0]; v.v0 = c->curTC[0][1];
    v.u1 = c->curTC[1][0]; v.v1 = c->curTC[1][1];
}

static XpGLVertex *get_scratch(XpGLContext *c, UINT count) {
    if (c->scratchCap < count) {
        UINT nc = count < 256 ? 256 : count * 2;
        XpGLVertex *np = (XpGLVertex *)realloc(c->scratch, nc * sizeof(XpGLVertex));
        if (!np) return NULL;
        c->scratch = np; c->scratchCap = nc;
    }
    return c->scratch;
}

static void submit_gl_prim(XpGLContext *c, D3DPRIMITIVETYPE pt, UINT primCount, const XpGLVertex *verts, UINT vertCount) {
    if (!c || !c->dev9 || !verts || !primCount || !vertCount) return;
    UINT bytes = vertCount * sizeof(XpGLVertex);
    if (bytes <= 245760u) {
        c->dev9->DrawPrimitiveUP(pt, primCount, verts, sizeof(XpGLVertex));
        return;
    }
    /* Exceeds d3d9.dll UP VB limit (256 KiB): use a real GPU-side managed VB */
    if (!c->largeVB9 || c->largeVBCapBytes < bytes) {
        if (c->largeVB9) { c->largeVB9->Release(); c->largeVB9 = NULL; }
        UINT newCap = bytes;
        if (FAILED(c->dev9->CreateVertexBuffer(newCap, 0, XPGL_FVF, D3DPOOL_MANAGED, &c->largeVB9, NULL)) || !c->largeVB9)
            return;
        c->largeVBCapBytes = newCap;
    }
    void *p = NULL;
    if (SUCCEEDED(c->largeVB9->Lock(0, bytes, &p, 0)) && p) {
        memcpy(p, verts, bytes);
        c->largeVB9->Unlock();
        c->dev9->SetStreamSource(0, c->largeVB9, 0, sizeof(XpGLVertex));
        c->dev9->DrawPrimitive(pt, 0, primCount);
    }
}

static void flush_tri_batch(XpGLContext *c) {
    if (!c || !c->triCount) return;
    UINT vc = c->triCount;
    c->triCount = 0;
    if (vc < 3) return;
    sync_states(c);
    submit_gl_prim(c, D3DPT_TRIANGLELIST, vc / 3, c->triBuf, vc);
}

static void append_tri(XpGLContext *c, const XpGLVertex &a, const XpGLVertex &b, const XpGLVertex &d) {
    if (c->triCount + 3 > c->triCap) {
        UINT nc = c->triCap ? c->triCap * 2 : 1024;
        if (nc < c->triCount + 3) nc = c->triCount + 1024;
        XpGLVertex *np = (XpGLVertex *)realloc(c->triBuf, nc * sizeof(XpGLVertex));
        if (!np) return;
        c->triBuf = np; c->triCap = nc;
    }
    c->triBuf[c->triCount++] = a;
    c->triBuf[c->triCount++] = b;
    c->triBuf[c->triCount++] = d;
    if (c->triCount * sizeof(XpGLVertex) >= 180000u) flush_tri_batch(c);
}

static void draw_gl_verts(XpGLContext *c, GLenum mode, const XpGLVertex *verts, UINT count) {
    if (!c || !c->dev9 || !verts || !count) return;
    if (mode == GL_TRIANGLES && count >= 3) {
        for (UINT i = 0; i + 2 < count; i += 3) append_tri(c, verts[i], verts[i + 1], verts[i + 2]);
    } else if (mode == GL_TRIANGLE_STRIP && count >= 3) {
        for (UINT i = 0; i + 2 < count; ++i) {
            if ((i & 1) == 0) append_tri(c, verts[i], verts[i + 1], verts[i + 2]);
            else              append_tri(c, verts[i + 1], verts[i], verts[i + 2]);
        }
    } else if ((mode == GL_TRIANGLE_FAN || mode == GL_POLYGON) && count >= 3) {
        for (UINT i = 1; i + 1 < count; ++i) append_tri(c, verts[0], verts[i], verts[i + 1]);
    } else if (mode == GL_QUADS && count >= 4) {
        for (UINT i = 0; i + 3 < count; i += 4) {
            append_tri(c, verts[i], verts[i + 1], verts[i + 2]);
            append_tri(c, verts[i], verts[i + 2], verts[i + 3]);
        }
    } else if (mode == GL_QUAD_STRIP && count >= 4) {
        for (UINT i = 0; i + 2 < count; ++i) {
            if ((i & 1) == 0) append_tri(c, verts[i], verts[i + 1], verts[i + 2]);
            else              append_tri(c, verts[i + 1], verts[i], verts[i + 2]);
        }
    } else if (mode == GL_LINES && count >= 2) {
        flush_tri_batch(c); sync_states(c);
        submit_gl_prim(c, D3DPT_LINELIST, count / 2, verts, count);
    } else if (mode == GL_LINE_STRIP && count >= 2) {
        flush_tri_batch(c); sync_states(c);
        submit_gl_prim(c, D3DPT_LINESTRIP, count - 1, verts, count);
    } else if (mode == GL_LINE_LOOP && count >= 2) {
        flush_tri_batch(c); sync_states(c);
        XpGLVertex *tmp = get_scratch(c, count + 1);
        if (!tmp) return;
        memcpy(tmp, verts, count * sizeof(XpGLVertex));
        tmp[count] = verts[0];
        submit_gl_prim(c, D3DPT_LINESTRIP, count, tmp, count + 1);
    } else if (mode == GL_POINTS && count >= 1) {
        flush_tri_batch(c); sync_states(c);
        submit_gl_prim(c, D3DPT_POINTLIST, count, verts, count);
    }
}

static void init_context_defaults(XpGLContext *c) {
    c->matrixMode = GL_MODELVIEW;
    mat4_identity(c->mvStack[0]);
    mat4_identity(c->projStack[0]);
    for (UINT u = 0; u < XPGL_MAX_TEX_UNITS; ++u) mat4_identity(c->texStack[u][0]);
    c->mtxDirty = true;
    c->statesDirty = true;
    c->texDirty = true;
    c->clearDepth = 1.0;
    c->curR = c->curG = c->curB = c->curA = 1.0f;
    c->curNZ = 1.0f;
    c->depthMask = true;
    c->depthFunc = GL_LESS;
    c->alphaFunc = GL_ALWAYS;
    c->blendSrc = GL_ONE; c->blendDst = GL_ZERO;
    c->cullMode = GL_BACK; c->frontFace = GL_CCW;
    c->shadeModel = GL_SMOOTH; c->polyMode = GL_FILL;
    c->stencilFunc = GL_ALWAYS;
    c->stencilFail = c->stencilZFail = c->stencilZPass = GL_KEEP;
    c->stencilMask = c->stencilWriteMask = 0xFFFFFFFFu;
    c->colorMaskR = c->colorMaskG = c->colorMaskB = c->colorMaskA = GL_TRUE;
    c->unpackAlign = 4;
    c->depthNear = 0.0; c->depthFar = 1.0;
    c->activeTexUnit = c->clientActiveTexUnit = GL_TEXTURE0_ARB;
    for (UINT u = 0; u < XPGL_MAX_TEX_UNITS; ++u) c->texEnvMode[u] = GL_MODULATE;
    c->lightModelAmbient[0] = c->lightModelAmbient[1] = c->lightModelAmbient[2] = 0.2f;
    c->lightModelAmbient[3] = 1.0f;
    c->material.Diffuse.r = c->material.Diffuse.g = c->material.Diffuse.b = 0.8f; c->material.Diffuse.a = 1.0f;
    c->material.Ambient.r = c->material.Ambient.g = c->material.Ambient.b = 0.2f; c->material.Ambient.a = 1.0f;
    for (int i = 0; i < XPGL_MAX_LIGHTS; ++i) {
        c->lights[i].Type = D3DLIGHT_DIRECTIONAL;
        c->lights[i].Direction.x = 0.0f; c->lights[i].Direction.y = 0.0f; c->lights[i].Direction.z = -1.0f;
        if (i == 0) {
            c->lights[i].Diffuse.r = c->lights[i].Diffuse.g = c->lights[i].Diffuse.b = 1.0f;
            c->lights[i].Specular.r = c->lights[i].Specular.g = c->lights[i].Specular.b = 1.0f;
        }
        c->lights[i].Attenuation0 = 1.0f;
        c->lights[i].Range = 10000.0f;
    }
    c->fogMode = GL_EXP; c->fogEnd = 1.0f; c->fogDensity = 1.0f;
    c->nextTexId = 1; c->nextBufId = 1; c->nextListId = 1;
}

/* ---- WGL exports ---- */
extern "C" {

int WINAPI wglChoosePixelFormat(HDC, CONST PIXELFORMATDESCRIPTOR *ppfd) {
    return ppfd ? 1 : 0;
}

int WINAPI wglDescribePixelFormat(HDC, int iPixelFormat, UINT nBytes, LPPIXELFORMATDESCRIPTOR ppfd) {
    /* Only one format exists. Returning 1 for every index makes enumeration
     * loops (for (i = 1; DescribePixelFormat(...); ++i)) run forever. */
    if (iPixelFormat != 1) return 0;
    if (ppfd && nBytes >= sizeof(PIXELFORMATDESCRIPTOR)) {
        memset(ppfd, 0, sizeof(*ppfd));
        ppfd->nSize = sizeof(*ppfd);
        ppfd->nVersion = 1;
#ifdef VAG_GL_ICD
        ppfd->dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
#else
        ppfd->dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER | PFD_GENERIC_ACCELERATED;
#endif
        ppfd->iPixelType = PFD_TYPE_RGBA;
        ppfd->cColorBits = 32;
        ppfd->cRedBits = 8; ppfd->cRedShift = 16;
        ppfd->cGreenBits = 8; ppfd->cGreenShift = 8;
        ppfd->cBlueBits = 8; ppfd->cBlueShift = 0;
        ppfd->cAlphaBits = 8; ppfd->cAlphaShift = 24;
        ppfd->cDepthBits = 24;
        ppfd->cStencilBits = 8;
        ppfd->iLayerType = PFD_MAIN_PLANE;
    }
    return 1;
}

int WINAPI wglGetPixelFormat(HDC) { return g_curPixelFormat; }
BOOL WINAPI wglSetPixelFormat(HDC, int iPF, CONST PIXELFORMATDESCRIPTOR *) {
#ifdef VAG_GL_ICD
    /* System opengl32.dll validates the index against its own format table. */
    if (iPF < 1) return FALSE;
    g_curPixelFormat = iPF;
    return TRUE;
#else
    if (iPF != 1) return FALSE;
    g_curPixelFormat = 1;
    return TRUE;
#endif
}

HGLRC WINAPI wglCreateContext(HDC hdc) {
    HMODULE h9 = load_local_d3d9();
    if (!h9) { traceGL("wglCreateContext FAIL: private D3D9 backend unavailable\n"); return NULL; }
    PFN_Direct3DCreate9 fn = (PFN_Direct3DCreate9)GetProcAddress(h9, "Direct3DCreate9");
    if (!fn) return NULL;
    IDirect3D9 *d3d9 = fn(D3D_SDK_VERSION);
    if (!d3d9) return NULL;
    HWND hwnd = WindowFromDC(hdc);
    UINT w = 640, h = 480;
    if (hwnd) {
        RECT rc;
        if (GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0) {
            w = (UINT)rc.right; h = (UINT)rc.bottom;
        }
    }
    bool isFullscreen = (w >= (UINT)GetSystemMetrics(SM_CXSCREEN) && h >= (UINT)GetSystemMetrics(SM_CYSCREEN));
    D3DPRESENT_PARAMETERS pp;
    memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth = w;
    pp.BackBufferHeight = h;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = D3DSWAPEFFECT_COPY;
    pp.hDeviceWindow = hwnd;
    pp.Windowed = isFullscreen ? FALSE : TRUE;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    IDirect3DDevice9 *dev9 = NULL;
    HRESULT hr = d3d9->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev9);
    if ((FAILED(hr) || !dev9) && !pp.Windowed) {
        pp.Windowed = TRUE;
        hr = d3d9->CreateDevice(0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev9);
    }
    if (FAILED(hr) || !dev9) {
        /* The XP Neptune transport exposes a single context per process.
         * Reuse the live device for additional WGL contexts instead of
         * failing creation, which breaks multi-context applications. */
        XpGLContext *donor = NULL;
        for (XpGLContext *p = g_ctxList; p; p = p->nextCtx) {
            if (p->dev9 && p->d3d9) { donor = p; break; }
        }
        if (donor) {
            traceGL("wglCreateContext CreateDevice %ux%u FAIL hr=0x%08lx; sharing live device %ux%u\n",
                    w, h, (unsigned long)hr, donor->width, donor->height);
            d3d9->Release();
            d3d9 = donor->d3d9; d3d9->AddRef();
            dev9 = donor->dev9; dev9->AddRef();
            w = donor->width; h = donor->height;
        } else {
            traceGL("wglCreateContext CreateDevice %ux%u FAIL hr=0x%08lx\n", w, h, (unsigned long)hr);
            d3d9->Release();
            return NULL;
        }
    }
    XpGLContext *c = (XpGLContext *)calloc(1, sizeof(XpGLContext));
    if (!c) {
        if (dev9) dev9->Release();
        d3d9->Release();
        return NULL;
    }
    c->hdc = hdc; c->hwnd = hwnd; c->width = w; c->height = h;
    c->d3d9 = d3d9; c->dev9 = dev9;
    c->vpW = (GLint)w; c->vpH = (GLint)h;
    c->scW = (GLint)w; c->scH = (GLint)h;
    init_context_defaults(c);
    sync_viewport(c);
    c->nextCtx = g_ctxList;
    g_ctxList = c;
    traceGL("wglCreateContext %ux%u -> OK (Neptune d3d9.dll)\n", w, h);
    return (HGLRC)c;
}

static void free_list_batches(XpGLDisplayList *l) {
    if (!l) return;
    for (UINT i = 0; i < l->batchCount; ++i) {
        if (l->batches[i].vb9) l->batches[i].vb9->Release();
        free(l->batches[i].verts);
    }
    free(l->batches);
    l->batches = NULL;
    l->batchCount = 0;
    l->compiled = false;
    l->compileFailed = false;
}

BOOL WINAPI wglDeleteContext(HGLRC hglrc) {
    XpGLContext *c = (XpGLContext *)hglrc;
    if (!c) return FALSE;
    if (g_curCtx == c) g_curCtx = NULL;
    {
        XpGLContext **pp = &g_ctxList;
        while (*pp) {
            if (*pp == c) { *pp = c->nextCtx; break; }
            pp = &(*pp)->nextCtx;
        }
    }
    for (XpGLTexture *t = c->texList; t; ) {
        XpGLTexture *nx = t->next;
        if (t->tex9) t->tex9->Release();
        free_tex_images(t); free(t); t = nx;
    }
    for (XpGLBuffer *b = c->bufList; b; ) {
        XpGLBuffer *nx = b->next;
        free(b->data); free(b); b = nx;
    }
    for (XpGLDisplayList *l = c->listHead; l; ) {
        XpGLDisplayList *nx = l->next;
        free_list_batches(l);
        free(l->cmds); free(l); l = nx;
    }
    free(c->batch);
    free(c->scratch);
    free(c->triBuf);
    if (c->largeVB9) c->largeVB9->Release();
    if (c->dev9) c->dev9->Release();
    if (c->d3d9) c->d3d9->Release();
    free(c);
    return TRUE;
}

BOOL WINAPI wglMakeCurrent(HDC hdc, HGLRC hglrc) {
    XpGLContext *c = (XpGLContext *)hglrc;
    XpGLContext *old = g_curCtx;
    if (!hglrc) { g_curCtx = NULL; return TRUE; }
    if (old && old != c && old->dev9 && c->dev9 == old->dev9) {
        flush_tri_batch(old);
        if (old->inScene) { old->dev9->EndScene(); old->inScene = false; }
    }
    c->hdc = hdc;
    c->hwnd = WindowFromDC(hdc);
    if (old != c) {
        /* Contexts may share one D3D device; re-sync all device state. */
        c->statesDirty = true;
        c->mtxDirty = true;
        c->texDirty = true;
        c->fvfSet = false;
        for (UINT u = 0; u < XPGL_MAX_TEX_UNITS; ++u) {
            c->sentTexInit[u] = false;
            c->sentTex9[u] = NULL;
            c->sentTexEnabled[u] = false;
        }
        if (c->dev9) sync_viewport(c);
    }
    g_curCtx = c;
    return TRUE;
}

HGLRC WINAPI wglGetCurrentContext(void) { return (HGLRC)g_curCtx; }
HDC WINAPI wglGetCurrentDC(void) { return g_curCtx ? g_curCtx->hdc : NULL; }
BOOL WINAPI wglShareLists(HGLRC, HGLRC) { return TRUE; }
BOOL WINAPI wglCopyContext(HGLRC, HGLRC, UINT) { return FALSE; }
HGLRC WINAPI wglCreateLayerContext(HDC hdc, int) { return wglCreateContext(hdc); }
BOOL WINAPI wglDescribeLayerPlane(HDC, int, int, UINT, LPLAYERPLANEDESCRIPTOR) { return FALSE; }
int WINAPI wglGetLayerPaletteEntries(HDC, int, int, int, COLORREF *) { return 0; }
int WINAPI wglSetLayerPaletteEntries(HDC, int, int, int, CONST COLORREF *) { return 0; }
BOOL WINAPI wglRealizeLayerPalette(HDC, int, BOOL) { return FALSE; }
BOOL WINAPI wglUseFontBitmapsA(HDC, DWORD, DWORD, DWORD) { return TRUE; }
BOOL WINAPI wglUseFontBitmapsW(HDC, DWORD, DWORD, DWORD) { return TRUE; }
BOOL WINAPI wglUseFontOutlinesA(HDC, DWORD, DWORD, DWORD, FLOAT, FLOAT, int, LPGLYPHMETRICSFLOAT) { return FALSE; }
BOOL WINAPI wglUseFontOutlinesW(HDC, DWORD, DWORD, DWORD, FLOAT, FLOAT, int, LPGLYPHMETRICSFLOAT) { return FALSE; }

static DWORD g_glSwapCount = 0, g_cntBegin = 0, g_cntDA = 0, g_cntDE = 0, g_cntDL = 0, g_cntTex = 0, g_cntProj = 0;

BOOL WINAPI wglSwapBuffers(HDC hdc) {
    if (!g_curCtx || !g_curCtx->dev9) return FALSE;
    flush_tri_batch(g_curCtx);
    if (g_curCtx->inScene) { g_curCtx->dev9->EndScene(); g_curCtx->inScene = false; }
    ++g_glSwapCount;
    if (g_glSwapCount <= 3 || g_glSwapCount == 60) {
        traceGL("SWAP #%lu (%ux%u) vp=(%d,%d,%d,%d) begin=%lu da=%lu de=%lu dl=%lu tex=%lu light=%d tex0=%u tex1=%u depth=%d cull=%d blend=%d\n",
                (unsigned long)g_glSwapCount, g_curCtx->width, g_curCtx->height,
                g_curCtx->vpX, g_curCtx->vpY, g_curCtx->vpW, g_curCtx->vpH,
                (unsigned long)g_cntBegin, (unsigned long)g_cntDA,
                (unsigned long)g_cntDE, (unsigned long)g_cntDL, (unsigned long)g_cntTex,
                g_curCtx->lighting ? 1 : 0, (unsigned)g_curCtx->boundTex[0], (unsigned)g_curCtx->boundTex[1],
                g_curCtx->depthTest ? 1 : 0, g_curCtx->cullFace ? 1 : 0, g_curCtx->blend ? 1 : 0);
    }
    HWND hw = hdc ? WindowFromDC(hdc) : g_curCtx->hwnd;
    return SUCCEEDED(g_curCtx->dev9->Present(NULL, NULL, hw ? hw : g_curCtx->hwnd, NULL));
}
BOOL WINAPI wglSwapLayerBuffers(HDC hdc, UINT) { return wglSwapBuffers(hdc); }

/* ---- GL 1.3 / 1.5 / WGL extension functions ---- */
static void APIENTRY xp_glActiveTextureARB(GLenum tex) { if (g_curCtx) g_curCtx->activeTexUnit = tex; }
static void APIENTRY xp_glClientActiveTextureARB(GLenum tex) { if (g_curCtx) g_curCtx->clientActiveTexUnit = tex; }
static void APIENTRY xp_glMultiTexCoord2fARB(GLenum target, GLfloat s, GLfloat t) {
    if (!g_curCtx) return;
    UINT u = (target >= GL_TEXTURE0_ARB && target < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS) ? (target - GL_TEXTURE0_ARB) : 0;
    g_curCtx->curTC[u][0] = s; g_curCtx->curTC[u][1] = t;
}
static void APIENTRY xp_glMultiTexCoord1fARB(GLenum target, GLfloat s) { xp_glMultiTexCoord2fARB(target, s, 0.0f); }
static void APIENTRY xp_glMultiTexCoord1fvARB(GLenum target, const GLfloat *v) { if (v) xp_glMultiTexCoord2fARB(target, v[0], 0.0f); }
static void APIENTRY xp_glMultiTexCoord1dARB(GLenum target, GLdouble s) { xp_glMultiTexCoord2fARB(target, (float)s, 0.0f); }
static void APIENTRY xp_glMultiTexCoord1dvARB(GLenum target, const GLdouble *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], 0.0f); }
static void APIENTRY xp_glMultiTexCoord1iARB(GLenum target, GLint s) { xp_glMultiTexCoord2fARB(target, (float)s, 0.0f); }
static void APIENTRY xp_glMultiTexCoord1ivARB(GLenum target, const GLint *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], 0.0f); }
static void APIENTRY xp_glMultiTexCoord1sARB(GLenum target, GLshort s) { xp_glMultiTexCoord2fARB(target, (float)s, 0.0f); }
static void APIENTRY xp_glMultiTexCoord1svARB(GLenum target, const GLshort *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], 0.0f); }
static void APIENTRY xp_glMultiTexCoord2fvARB(GLenum target, const GLfloat *v) { if (v) xp_glMultiTexCoord2fARB(target, v[0], v[1]); }
static void APIENTRY xp_glMultiTexCoord2dARB(GLenum target, GLdouble s, GLdouble t) { xp_glMultiTexCoord2fARB(target, (float)s, (float)t); }
static void APIENTRY xp_glMultiTexCoord2dvARB(GLenum target, const GLdouble *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], (float)v[1]); }
static void APIENTRY xp_glMultiTexCoord2iARB(GLenum target, GLint s, GLint t) { xp_glMultiTexCoord2fARB(target, (float)s, (float)t); }
static void APIENTRY xp_glMultiTexCoord2ivARB(GLenum target, const GLint *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], (float)v[1]); }
static void APIENTRY xp_glMultiTexCoord2sARB(GLenum target, GLshort s, GLshort t) { xp_glMultiTexCoord2fARB(target, (float)s, (float)t); }
static void APIENTRY xp_glMultiTexCoord2svARB(GLenum target, const GLshort *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], (float)v[1]); }
static void APIENTRY xp_glMultiTexCoord3fARB(GLenum target, GLfloat s, GLfloat t, GLfloat) { xp_glMultiTexCoord2fARB(target, s, t); }
static void APIENTRY xp_glMultiTexCoord3fvARB(GLenum target, const GLfloat *v) { if (v) xp_glMultiTexCoord2fARB(target, v[0], v[1]); }
static void APIENTRY xp_glMultiTexCoord3dARB(GLenum target, GLdouble s, GLdouble t, GLdouble) { xp_glMultiTexCoord2fARB(target, (float)s, (float)t); }
static void APIENTRY xp_glMultiTexCoord3dvARB(GLenum target, const GLdouble *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], (float)v[1]); }
static void APIENTRY xp_glMultiTexCoord3iARB(GLenum target, GLint s, GLint t, GLint) { xp_glMultiTexCoord2fARB(target, (float)s, (float)t); }
static void APIENTRY xp_glMultiTexCoord3ivARB(GLenum target, const GLint *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], (float)v[1]); }
static void APIENTRY xp_glMultiTexCoord3sARB(GLenum target, GLshort s, GLshort t, GLshort) { xp_glMultiTexCoord2fARB(target, (float)s, (float)t); }
static void APIENTRY xp_glMultiTexCoord3svARB(GLenum target, const GLshort *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], (float)v[1]); }
static void APIENTRY xp_glMultiTexCoord4fARB(GLenum target, GLfloat s, GLfloat t, GLfloat, GLfloat) { xp_glMultiTexCoord2fARB(target, s, t); }
static void APIENTRY xp_glMultiTexCoord4fvARB(GLenum target, const GLfloat *v) { if (v) xp_glMultiTexCoord2fARB(target, v[0], v[1]); }
static void APIENTRY xp_glMultiTexCoord4dARB(GLenum target, GLdouble s, GLdouble t, GLdouble, GLdouble) { xp_glMultiTexCoord2fARB(target, (float)s, (float)t); }
static void APIENTRY xp_glMultiTexCoord4dvARB(GLenum target, const GLdouble *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], (float)v[1]); }
static void APIENTRY xp_glMultiTexCoord4iARB(GLenum target, GLint s, GLint t, GLint, GLint) { xp_glMultiTexCoord2fARB(target, (float)s, (float)t); }
static void APIENTRY xp_glMultiTexCoord4ivARB(GLenum target, const GLint *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], (float)v[1]); }
static void APIENTRY xp_glMultiTexCoord4sARB(GLenum target, GLshort s, GLshort t, GLshort, GLshort) { xp_glMultiTexCoord2fARB(target, (float)s, (float)t); }
static void APIENTRY xp_glMultiTexCoord4svARB(GLenum target, const GLshort *v) { if (v) xp_glMultiTexCoord2fARB(target, (float)v[0], (float)v[1]); }
static void APIENTRY xp_glGenBuffersARB(GLsizei n, GLuint *buffers) {
    if (!g_curCtx || !buffers) return;
    for (GLsizei i = 0; i < n; ++i) {
        XpGLBuffer *b = (XpGLBuffer *)calloc(1, sizeof(XpGLBuffer));
        b->id = g_curCtx->nextBufId++;
        b->next = g_curCtx->bufList; g_curCtx->bufList = b;
        buffers[i] = b->id;
    }
}
static void APIENTRY xp_glDeleteBuffersARB(GLsizei n, const GLuint *buffers) {
    if (!g_curCtx || !buffers) return;
    for (GLsizei i = 0; i < n; ++i) {
        XpGLBuffer **pp = &g_curCtx->bufList;
        while (*pp) {
            if ((*pp)->id == buffers[i]) {
                XpGLBuffer *d = *pp; *pp = d->next; free(d->data); free(d); break;
            }
            pp = &(*pp)->next;
        }
    }
}
static void APIENTRY xp_glBindBufferARB(GLenum target, GLuint buffer) {
    if (!g_curCtx) return;
    if (target == GL_ARRAY_BUFFER_ARB) g_curCtx->boundArrayBuf = buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER_ARB) g_curCtx->boundElemBuf = buffer;
}
static void APIENTRY xp_glBufferDataARB(GLenum target, int size, const void *data, GLenum) {
    if (!g_curCtx || size < 0) return;
    GLuint id = (target == GL_ELEMENT_ARRAY_BUFFER_ARB) ? g_curCtx->boundElemBuf : g_curCtx->boundArrayBuf;
    XpGLBuffer *b = find_buf(g_curCtx, id);
    if (!b) return;
    free(b->data);
    b->size = (UINT)size;
    b->data = size ? (BYTE *)malloc((size_t)size) : NULL;
    if (b->data && data) memcpy(b->data, data, (size_t)size);
}
static void APIENTRY xp_glBufferSubDataARB(GLenum target, int offset, int size, const void *data) {
    if (!g_curCtx || !data || offset < 0 || size <= 0) return;
    GLuint id = (target == GL_ELEMENT_ARRAY_BUFFER_ARB) ? g_curCtx->boundElemBuf : g_curCtx->boundArrayBuf;
    XpGLBuffer *b = find_buf(g_curCtx, id);
    if (!b || !b->data || (UINT)(offset + size) > b->size) return;
    memcpy(b->data + offset, data, (size_t)size);
}
static void *APIENTRY xp_glMapBufferARB(GLenum target, GLenum) {
    if (!g_curCtx) return NULL;
    GLuint id = (target == GL_ELEMENT_ARRAY_BUFFER_ARB) ? g_curCtx->boundElemBuf : g_curCtx->boundArrayBuf;
    XpGLBuffer *b = find_buf(g_curCtx, id);
    return b ? b->data : NULL;
}
static GLboolean APIENTRY xp_glUnmapBufferARB(GLenum) { return GL_TRUE; }
static GLboolean APIENTRY xp_glIsBufferARB(GLuint buffer) {
    return (g_curCtx && find_buf(g_curCtx, buffer)) ? GL_TRUE : GL_FALSE;
}
static void APIENTRY xp_glGetBufferSubDataARB(GLenum target, int offset, int size, void *data) {
    if (!g_curCtx || !data || offset < 0 || size <= 0) return;
    GLuint id = (target == GL_ELEMENT_ARRAY_BUFFER_ARB) ? g_curCtx->boundElemBuf : g_curCtx->boundArrayBuf;
    XpGLBuffer *b = find_buf(g_curCtx, id);
    if (!b || !b->data || (UINT)(offset + size) > b->size) return;
    memcpy(data, b->data + offset, (size_t)size);
}
static void APIENTRY xp_glGetBufferParameterivARB(GLenum target, GLenum pname, GLint *params) {
    if (!g_curCtx || !params) return;
    GLuint id = (target == GL_ELEMENT_ARRAY_BUFFER_ARB) ? g_curCtx->boundElemBuf : g_curCtx->boundArrayBuf;
    XpGLBuffer *b = find_buf(g_curCtx, id);
    if (!b) { *params = 0; return; }
    if (pname == 0x8764 /* GL_BUFFER_SIZE */) *params = (GLint)b->size;
    else if (pname == 0x8765 /* GL_BUFFER_USAGE */) *params = 0x88E4;
    else if (pname == 0x88BC /* GL_BUFFER_MAPPED */) *params = 0;
    else *params = 0;
}
static void APIENTRY xp_glGetBufferPointervARB(GLenum target, GLenum, void **params) {
    if (!g_curCtx || !params) return;
    GLuint id = (target == GL_ELEMENT_ARRAY_BUFFER_ARB) ? g_curCtx->boundElemBuf : g_curCtx->boundArrayBuf;
    XpGLBuffer *b = find_buf(g_curCtx, id);
    *params = b ? b->data : NULL;
}
static void APIENTRY xp_glDrawRangeElements(GLenum mode, GLuint, GLuint, GLsizei count, GLenum type, const GLvoid *indices) {
    glDrawElements(mode, count, type, indices);
}
static void APIENTRY xp_glMultiDrawArrays(GLenum mode, const GLint *first, const GLsizei *count, GLsizei primcount) {
    if (!first || !count) return;
    for (GLsizei i = 0; i < primcount; ++i) glDrawArrays(mode, first[i], count[i]);
}
static void APIENTRY xp_glMultiDrawElements(GLenum mode, const GLsizei *count, GLenum type, const GLvoid *const *indices, GLsizei primcount) {
    if (!count || !indices) return;
    for (GLsizei i = 0; i < primcount; ++i) glDrawElements(mode, count[i], type, indices[i]);
}
static void APIENTRY xp_glLoadTransposeMatrixf(const GLfloat *m) {
    if (!m) return;
    float t[16];
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) t[c * 4 + r] = m[r * 4 + c];
    glLoadMatrixf(t);
}
static void APIENTRY xp_glLoadTransposeMatrixd(const GLdouble *m) {
    if (!m) return;
    float t[16];
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) t[c * 4 + r] = (float)m[r * 4 + c];
    glLoadMatrixf(t);
}
static void APIENTRY xp_glMultTransposeMatrixf(const GLfloat *m) {
    if (!m) return;
    float t[16];
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) t[c * 4 + r] = m[r * 4 + c];
    glMultMatrixf(t);
}
static void APIENTRY xp_glMultTransposeMatrixd(const GLdouble *m) {
    if (!m) return;
    float t[16];
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) t[c * 4 + r] = (float)m[r * 4 + c];
    glMultMatrixf(t);
}
static void APIENTRY xp_glBlendColor(GLclampf, GLclampf, GLclampf, GLclampf) {}
static void APIENTRY xp_glBlendEquation(GLenum) {}
static void APIENTRY xp_glBlendFuncSeparate(GLenum srgb, GLenum drgb, GLenum, GLenum) { glBlendFunc(srgb, drgb); }
static BOOL WINAPI xp_wglSwapIntervalEXT(int interval) { if (g_curCtx) g_curCtx->swapInterval = interval; return TRUE; }
static int WINAPI xp_wglGetSwapIntervalEXT(void) { return g_curCtx ? g_curCtx->swapInterval : 0; }
static const char * WINAPI xp_wglGetExtensionsStringARB(HDC) {
    return "WGL_ARB_extensions_string WGL_EXT_swap_control";
}
static const char * WINAPI xp_wglGetExtensionsStringEXT(void) {
    return "WGL_ARB_extensions_string WGL_EXT_swap_control";
}

PROC WINAPI wglGetProcAddress(LPCSTR name) {
    if (!name) return NULL;
    if (!strcmp(name, "glActiveTextureARB") || !strcmp(name, "glActiveTexture")) return (PROC)xp_glActiveTextureARB;
    if (!strcmp(name, "glClientActiveTextureARB") || !strcmp(name, "glClientActiveTexture")) return (PROC)xp_glClientActiveTextureARB;
#define MT_MATCH(fn) if (!strcmp(name, #fn "ARB") || !strcmp(name, #fn)) return (PROC)xp_##fn##ARB;
    MT_MATCH(glMultiTexCoord1f) MT_MATCH(glMultiTexCoord1fv) MT_MATCH(glMultiTexCoord1d) MT_MATCH(glMultiTexCoord1dv)
    MT_MATCH(glMultiTexCoord1i) MT_MATCH(glMultiTexCoord1iv) MT_MATCH(glMultiTexCoord1s) MT_MATCH(glMultiTexCoord1sv)
    MT_MATCH(glMultiTexCoord2f) MT_MATCH(glMultiTexCoord2fv) MT_MATCH(glMultiTexCoord2d) MT_MATCH(glMultiTexCoord2dv)
    MT_MATCH(glMultiTexCoord2i) MT_MATCH(glMultiTexCoord2iv) MT_MATCH(glMultiTexCoord2s) MT_MATCH(glMultiTexCoord2sv)
    MT_MATCH(glMultiTexCoord3f) MT_MATCH(glMultiTexCoord3fv) MT_MATCH(glMultiTexCoord3d) MT_MATCH(glMultiTexCoord3dv)
    MT_MATCH(glMultiTexCoord3i) MT_MATCH(glMultiTexCoord3iv) MT_MATCH(glMultiTexCoord3s) MT_MATCH(glMultiTexCoord3sv)
    MT_MATCH(glMultiTexCoord4f) MT_MATCH(glMultiTexCoord4fv) MT_MATCH(glMultiTexCoord4d) MT_MATCH(glMultiTexCoord4dv)
    MT_MATCH(glMultiTexCoord4i) MT_MATCH(glMultiTexCoord4iv) MT_MATCH(glMultiTexCoord4s) MT_MATCH(glMultiTexCoord4sv)
#undef MT_MATCH
    if (!strcmp(name, "glGenBuffersARB") || !strcmp(name, "glGenBuffers")) return (PROC)xp_glGenBuffersARB;
    if (!strcmp(name, "glDeleteBuffersARB") || !strcmp(name, "glDeleteBuffers")) return (PROC)xp_glDeleteBuffersARB;
    if (!strcmp(name, "glBindBufferARB") || !strcmp(name, "glBindBuffer")) return (PROC)xp_glBindBufferARB;
    if (!strcmp(name, "glBufferDataARB") || !strcmp(name, "glBufferData")) return (PROC)xp_glBufferDataARB;
    if (!strcmp(name, "glBufferSubDataARB") || !strcmp(name, "glBufferSubData")) return (PROC)xp_glBufferSubDataARB;
    if (!strcmp(name, "glMapBufferARB") || !strcmp(name, "glMapBuffer")) return (PROC)xp_glMapBufferARB;
    if (!strcmp(name, "glUnmapBufferARB") || !strcmp(name, "glUnmapBuffer")) return (PROC)xp_glUnmapBufferARB;
    if (!strcmp(name, "glIsBufferARB") || !strcmp(name, "glIsBuffer")) return (PROC)xp_glIsBufferARB;
    if (!strcmp(name, "glGetBufferSubDataARB") || !strcmp(name, "glGetBufferSubData")) return (PROC)xp_glGetBufferSubDataARB;
    if (!strcmp(name, "glGetBufferParameterivARB") || !strcmp(name, "glGetBufferParameteriv")) return (PROC)xp_glGetBufferParameterivARB;
    if (!strcmp(name, "glGetBufferPointervARB") || !strcmp(name, "glGetBufferPointerv")) return (PROC)xp_glGetBufferPointervARB;
    if (!strcmp(name, "glDrawRangeElements") || !strcmp(name, "glDrawRangeElementsEXT")) return (PROC)xp_glDrawRangeElements;
    if (!strcmp(name, "glMultiDrawArrays") || !strcmp(name, "glMultiDrawArraysEXT")) return (PROC)xp_glMultiDrawArrays;
    if (!strcmp(name, "glMultiDrawElements") || !strcmp(name, "glMultiDrawElementsEXT")) return (PROC)xp_glMultiDrawElements;
    if (!strcmp(name, "glLoadTransposeMatrixf") || !strcmp(name, "glLoadTransposeMatrixfARB")) return (PROC)xp_glLoadTransposeMatrixf;
    if (!strcmp(name, "glLoadTransposeMatrixd") || !strcmp(name, "glLoadTransposeMatrixdARB")) return (PROC)xp_glLoadTransposeMatrixd;
    if (!strcmp(name, "glMultTransposeMatrixf") || !strcmp(name, "glMultTransposeMatrixfARB")) return (PROC)xp_glMultTransposeMatrixf;
    if (!strcmp(name, "glMultTransposeMatrixd") || !strcmp(name, "glMultTransposeMatrixdARB")) return (PROC)xp_glMultTransposeMatrixd;
    if (!strcmp(name, "glBlendColor") || !strcmp(name, "glBlendColorEXT")) return (PROC)xp_glBlendColor;
    if (!strcmp(name, "glBlendEquation") || !strcmp(name, "glBlendEquationEXT")) return (PROC)xp_glBlendEquation;
    if (!strcmp(name, "glBlendFuncSeparate") || !strcmp(name, "glBlendFuncSeparateEXT")) return (PROC)xp_glBlendFuncSeparate;
    if (!strcmp(name, "wglSwapIntervalEXT")) return (PROC)xp_wglSwapIntervalEXT;
    if (!strcmp(name, "wglGetSwapIntervalEXT")) return (PROC)xp_wglGetSwapIntervalEXT;
    if (!strcmp(name, "wglGetExtensionsStringARB")) return (PROC)xp_wglGetExtensionsStringARB;
    if (!strcmp(name, "wglGetExtensionsStringEXT")) return (PROC)xp_wglGetExtensionsStringEXT;
    traceGL("wglGetProcAddress MISS: %s\n", name);
    return NULL;
}

/* ---- Core GL 1.1 state & rendering ---- */
const GLubyte *APIENTRY glGetString(GLenum name) {
    switch (name) {
    case GL_VENDOR:     return (const GLubyte *)"Virtual Aero Glass";
    case GL_RENDERER:   return (const GLubyte *)"XP Neptune (Metal via DXMT/D3D9)";
    case GL_VERSION:    return (const GLubyte *)"1.5.0 XP Neptune";
    case GL_EXTENSIONS: return (const GLubyte *)"GL_ARB_multitexture GL_ARB_texture_env_add GL_ARB_texture_env_combine GL_ARB_vertex_buffer_object GL_EXT_bgra GL_EXT_texture_edge_clamp GL_EXT_texture_filter_anisotropic WGL_EXT_swap_control";
    default:            return (const GLubyte *)"";
    }
}

GLenum APIENTRY glGetError(void) {
    if (!g_curCtx) return GL_NO_ERROR;
    GLenum e = g_curCtx->lastError; g_curCtx->lastError = GL_NO_ERROR; return e;
}

void APIENTRY glFlush(void) {}
void APIENTRY glFinish(void) {
    if (g_curCtx && g_curCtx->dev9) {
        flush_tri_batch(g_curCtx);
        if (g_curCtx->inScene) { g_curCtx->dev9->EndScene(); g_curCtx->inScene = false; }
    }
}

void APIENTRY glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
    if (!g_curCtx) return; g_curCtx->clearR = r; g_curCtx->clearG = g; g_curCtx->clearB = b; g_curCtx->clearA = a;
}
void APIENTRY glClearDepth(GLclampd d) { if (g_curCtx) g_curCtx->clearDepth = d; }
void APIENTRY glClearStencil(GLint s) { if (g_curCtx) g_curCtx->clearStencil = s; }

void APIENTRY glClear(GLbitfield mask) {
    if (!g_curCtx || !g_curCtx->dev9) return;
    flush_tri_batch(g_curCtx);
    DWORD fl = 0;
    if (mask & GL_COLOR_BUFFER_BIT) fl |= D3DCLEAR_TARGET;
    if (mask & GL_DEPTH_BUFFER_BIT) fl |= D3DCLEAR_ZBUFFER;
    if (mask & GL_STENCIL_BUFFER_BIT) fl |= D3DCLEAR_STENCIL;
    if (fl) g_curCtx->dev9->Clear(0, NULL, fl, pack_argb(g_curCtx->clearR, g_curCtx->clearG, g_curCtx->clearB, g_curCtx->clearA), (float)g_curCtx->clearDepth, (DWORD)g_curCtx->clearStencil);
}

void APIENTRY glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (!g_curCtx) return;
    flush_tri_batch(g_curCtx);
    g_curCtx->vpX = x; g_curCtx->vpY = y; g_curCtx->vpW = w; g_curCtx->vpH = h;
    sync_viewport(g_curCtx);
}
void APIENTRY glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (!g_curCtx) return; flush_tri_batch(g_curCtx); g_curCtx->scX = x; g_curCtx->scY = y; g_curCtx->scW = w; g_curCtx->scH = h; g_curCtx->statesDirty = true;
}
void APIENTRY glDepthRange(GLclampd n, GLclampd f) {
    if (!g_curCtx) return; flush_tri_batch(g_curCtx); g_curCtx->depthNear = n; g_curCtx->depthFar = f; sync_viewport(g_curCtx);
}

static void set_cap(XpGLContext *c, GLenum cap, bool on) {
    if (c->recordingList) { list_push_cmd(c, on ? OP_ENABLE : OP_DISABLE, cap, 0, 0, 0, 0); if (c->recordingMode == GL_COMPILE) return; }
    bool changed = false;
    switch (cap) {
    case GL_DEPTH_TEST:    if (c->depthTest != on) { flush_tri_batch(c); c->depthTest = on; changed = true; } break;
    case GL_BLEND:         if (c->blend != on) { flush_tri_batch(c); c->blend = on; changed = true; } break;
    case GL_ALPHA_TEST:    if (c->alphaTest != on) { flush_tri_batch(c); c->alphaTest = on; changed = true; } break;
    case GL_CULL_FACE:     if (c->cullFace != on) { flush_tri_batch(c); c->cullFace = on; changed = true; } break;
    case GL_SCISSOR_TEST:  if (c->scissorTest != on) { flush_tri_batch(c); c->scissorTest = on; changed = true; } break;
    case GL_STENCIL_TEST:  if (c->stencilTest != on) { flush_tri_batch(c); c->stencilTest = on; changed = true; } break;
    case GL_LIGHTING:      if (c->lighting != on) { flush_tri_batch(c); c->lighting = on; changed = true; } break;
    case GL_NORMALIZE:     if (c->normalize != on) { flush_tri_batch(c); c->normalize = on; changed = true; } break;
    case GL_FOG:           if (c->fog != on) { flush_tri_batch(c); c->fog = on; changed = true; } break;
    case GL_COLOR_MATERIAL:if (c->colorMaterial != on) { flush_tri_batch(c); c->colorMaterial = on; changed = true; } break;
    case GL_TEXTURE_2D: {
        UINT u = (c->activeTexUnit >= GL_TEXTURE0_ARB && c->activeTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS) ? (c->activeTexUnit - GL_TEXTURE0_ARB) : 0;
        if (c->tex2D[u] != on) { flush_tri_batch(c); c->tex2D[u] = on; c->texDirty = true; }
        return;
    }
    default:
        if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + XPGL_MAX_LIGHTS) {
            UINT li = cap - GL_LIGHT0;
            if (c->lightEnabled[li] != on) { flush_tri_batch(c); c->lightEnabled[li] = on; changed = true; }
        }
        break;
    }
    if (changed) c->statesDirty = true;
}
void APIENTRY glEnable(GLenum cap) { if (g_curCtx) set_cap(g_curCtx, cap, true); }
void APIENTRY glDisable(GLenum cap) { if (g_curCtx) set_cap(g_curCtx, cap, false); }
GLboolean APIENTRY glIsEnabled(GLenum cap) {
    if (!g_curCtx) return GL_FALSE;
    switch (cap) {
    case GL_DEPTH_TEST: return g_curCtx->depthTest;
    case GL_BLEND:      return g_curCtx->blend;
    case GL_ALPHA_TEST: return g_curCtx->alphaTest;
    case GL_CULL_FACE:  return g_curCtx->cullFace;
    case GL_LIGHTING:   return g_curCtx->lighting;
    case GL_TEXTURE_2D: return g_curCtx->tex2D[0];
    default: return GL_FALSE;
    }
}

void APIENTRY glDepthMask(GLboolean flag) { if (g_curCtx) { bool n = (flag != GL_FALSE); if (g_curCtx->depthMask != n) { flush_tri_batch(g_curCtx); g_curCtx->depthMask = n; g_curCtx->statesDirty = true; } } }
void APIENTRY glDepthFunc(GLenum fn) { if (g_curCtx && g_curCtx->depthFunc != fn) { flush_tri_batch(g_curCtx); g_curCtx->depthFunc = fn; g_curCtx->statesDirty = true; } }
void APIENTRY glBlendFunc(GLenum s, GLenum d) { if (g_curCtx && (g_curCtx->blendSrc != s || g_curCtx->blendDst != d)) { flush_tri_batch(g_curCtx); g_curCtx->blendSrc = s; g_curCtx->blendDst = d; g_curCtx->statesDirty = true; } }
void APIENTRY glAlphaFunc(GLenum fn, GLclampf ref) { if (g_curCtx && (g_curCtx->alphaFunc != fn || g_curCtx->alphaRef != ref)) { flush_tri_batch(g_curCtx); g_curCtx->alphaFunc = fn; g_curCtx->alphaRef = ref; g_curCtx->statesDirty = true; } }
void APIENTRY glCullFace(GLenum m) { if (g_curCtx && g_curCtx->cullMode != m) { flush_tri_batch(g_curCtx); g_curCtx->cullMode = m; g_curCtx->statesDirty = true; } }
void APIENTRY glFrontFace(GLenum m) { if (g_curCtx && g_curCtx->frontFace != m) { flush_tri_batch(g_curCtx); g_curCtx->frontFace = m; g_curCtx->statesDirty = true; } }
void APIENTRY glShadeModel(GLenum m) {
    if (!g_curCtx) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_SHADE_MODEL, m, 0, 0, 0, 0); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    if (g_curCtx->shadeModel != m) { flush_tri_batch(g_curCtx); g_curCtx->shadeModel = m; g_curCtx->statesDirty = true; }
}
void APIENTRY glPolygonMode(GLenum, GLenum mode) { if (g_curCtx && g_curCtx->polyMode != mode) { flush_tri_batch(g_curCtx); g_curCtx->polyMode = mode; g_curCtx->statesDirty = true; } }
void APIENTRY glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    if (!g_curCtx) return; flush_tri_batch(g_curCtx); g_curCtx->colorMaskR = r; g_curCtx->colorMaskG = g; g_curCtx->colorMaskB = b; g_curCtx->colorMaskA = a; g_curCtx->statesDirty = true;
}
void APIENTRY glStencilFunc(GLenum fn, GLint ref, GLuint mask) {
    if (!g_curCtx) return; flush_tri_batch(g_curCtx); g_curCtx->stencilFunc = fn; g_curCtx->stencilRef = ref; g_curCtx->stencilMask = mask; g_curCtx->statesDirty = true;
}
void APIENTRY glStencilOp(GLenum f, GLenum zf, GLenum zp) {
    if (!g_curCtx) return; flush_tri_batch(g_curCtx); g_curCtx->stencilFail = f; g_curCtx->stencilZFail = zf; g_curCtx->stencilZPass = zp; g_curCtx->statesDirty = true;
}
void APIENTRY glStencilMask(GLuint m) { if (g_curCtx) { flush_tri_batch(g_curCtx); g_curCtx->stencilWriteMask = m; g_curCtx->statesDirty = true; } }

/* ---- Matrix operations ---- */
void APIENTRY glMatrixMode(GLenum mode) { if (g_curCtx) g_curCtx->matrixMode = mode; }
void APIENTRY glLoadIdentity(void) { if (g_curCtx) { flush_tri_batch(g_curCtx); mat4_identity(cur_matrix(g_curCtx)); g_curCtx->mtxDirty = true; } }
void APIENTRY glLoadMatrixf(const GLfloat *m) { if (g_curCtx && m) { flush_tri_batch(g_curCtx); memcpy(cur_matrix(g_curCtx), m, 64); g_curCtx->mtxDirty = true; } }
void APIENTRY glLoadMatrixd(const GLdouble *m) {
    if (!g_curCtx || !m) return;
    flush_tri_batch(g_curCtx);
    float *d = cur_matrix(g_curCtx); for (int i = 0; i < 16; ++i) d[i] = (float)m[i];
    g_curCtx->mtxDirty = true;
}
void APIENTRY glMultMatrixf(const GLfloat *m) {
    if (!g_curCtx || !m) return;
    flush_tri_batch(g_curCtx);
    float *dst = cur_matrix(g_curCtx);
    mat4_mul(dst, dst, m);
    g_curCtx->mtxDirty = true;
}
void APIENTRY glMultMatrixd(const GLdouble *m) {
    if (!m) return;
    float f[16]; for (int i = 0; i < 16; ++i) f[i] = (float)m[i]; glMultMatrixf(f);
}
void APIENTRY glPushMatrix(void) {
    if (!g_curCtx) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_PUSH_MTX, 0, 0, 0, 0, 0); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    flush_tri_batch(g_curCtx);
    if (g_curCtx->matrixMode == GL_PROJECTION && g_curCtx->projTop + 1 < XPGL_MTX_STACK_MAX) {
        memcpy(g_curCtx->projStack[g_curCtx->projTop + 1], g_curCtx->projStack[g_curCtx->projTop], 64); ++g_curCtx->projTop;
    } else if (g_curCtx->matrixMode == GL_MODELVIEW && g_curCtx->mvTop + 1 < XPGL_MTX_STACK_MAX) {
        memcpy(g_curCtx->mvStack[g_curCtx->mvTop + 1], g_curCtx->mvStack[g_curCtx->mvTop], 64); ++g_curCtx->mvTop;
    } else if (g_curCtx->matrixMode == GL_TEXTURE) {
        UINT u = (g_curCtx->activeTexUnit >= GL_TEXTURE0_ARB && g_curCtx->activeTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS) ? (g_curCtx->activeTexUnit - GL_TEXTURE0_ARB) : 0;
        if (g_curCtx->texTop[u] + 1 < XPGL_MTX_STACK_MAX) {
            memcpy(g_curCtx->texStack[u][g_curCtx->texTop[u] + 1], g_curCtx->texStack[u][g_curCtx->texTop[u]], 64); ++g_curCtx->texTop[u];
        }
    }
}
void APIENTRY glPopMatrix(void) {
    if (!g_curCtx) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_POP_MTX, 0, 0, 0, 0, 0); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    flush_tri_batch(g_curCtx);
    if (g_curCtx->matrixMode == GL_PROJECTION && g_curCtx->projTop > 0) --g_curCtx->projTop;
    else if (g_curCtx->matrixMode == GL_MODELVIEW && g_curCtx->mvTop > 0) --g_curCtx->mvTop;
    else if (g_curCtx->matrixMode == GL_TEXTURE) {
        UINT u = (g_curCtx->activeTexUnit >= GL_TEXTURE0_ARB && g_curCtx->activeTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS) ? (g_curCtx->activeTexUnit - GL_TEXTURE0_ARB) : 0;
        if (g_curCtx->texTop[u] > 0) --g_curCtx->texTop[u];
    }
    g_curCtx->mtxDirty = true;
}
void APIENTRY glTranslatef(GLfloat x, GLfloat y, GLfloat z) {
    float m[16]; mat4_identity(m); m[12] = x; m[13] = y; m[14] = z; glMultMatrixf(m);
}
void APIENTRY glTranslated(GLdouble x, GLdouble y, GLdouble z) { glTranslatef((float)x, (float)y, (float)z); }
void APIENTRY glScalef(GLfloat x, GLfloat y, GLfloat z) {
    float m[16]; mat4_identity(m); m[0] = x; m[5] = y; m[10] = z; glMultMatrixf(m);
}
void APIENTRY glScaled(GLdouble x, GLdouble y, GLdouble z) { glScalef((float)x, (float)y, (float)z); }
void APIENTRY glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) {
    float len = (float)sqrt(x*x + y*y + z*z);
    if (len < 1e-6f) return;
    x /= len; y /= len; z /= len;
    float rad = angle * 3.14159265358979f / 180.0f;
    float s = (float)sin(rad), c = (float)cos(rad), ic = 1.0f - c;
    float m[16]; mat4_identity(m);
    m[0] = x*x*ic + c;    m[4] = x*y*ic - z*s; m[8]  = x*z*ic + y*s;
    m[1] = y*x*ic + z*s;  m[5] = y*y*ic + c;   m[9]  = y*z*ic - x*s;
    m[2] = z*x*ic - y*s;  m[6] = z*y*ic + x*s; m[10] = z*z*ic + c;
    glMultMatrixf(m);
}
void APIENTRY glRotated(GLdouble a, GLdouble x, GLdouble y, GLdouble z) { glRotatef((float)a, (float)x, (float)y, (float)z); }
void APIENTRY glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    float m[16]; memset(m, 0, sizeof(m));
    m[0] = (float)(2.0 / (r - l)); m[5] = (float)(2.0 / (t - b)); m[10] = (float)(-2.0 / (f - n));
    m[12] = (float)(-(r + l) / (r - l)); m[13] = (float)(-(t + b) / (t - b)); m[14] = (float)(-(f + n) / (f - n)); m[15] = 1.0f;
    glMultMatrixf(m);
}
void APIENTRY glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    float m[16]; memset(m, 0, sizeof(m));
    m[0] = (float)(2.0 * n / (r - l)); m[5] = (float)(2.0 * n / (t - b));
    m[8] = (float)((r + l) / (r - l)); m[9] = (float)((t + b) / (t - b));
    m[10] = (float)(-(f + n) / (f - n)); m[11] = -1.0f;
    m[14] = (float)(-2.0 * f * n / (f - n));
    glMultMatrixf(m);
}

/* ---- Immediate mode & Display Lists ---- */
void APIENTRY glBegin(GLenum mode) {
    ++g_cntBegin;
    if (!g_curCtx) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_BEGIN, mode, 0, 0, 0, 0); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    g_curCtx->inBegin = true; g_curCtx->beginMode = mode; g_curCtx->batchCount = 0;
}
void APIENTRY glEnd(void) {
    if (!g_curCtx) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_END, 0, 0, 0, 0, 0); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    if (g_curCtx->inBegin) {
        draw_gl_verts(g_curCtx, g_curCtx->beginMode, g_curCtx->batch, g_curCtx->batchCount);
        g_curCtx->inBegin = false; g_curCtx->batchCount = 0;
    }
}
void APIENTRY glVertex3f(GLfloat x, GLfloat y, GLfloat z) {
    if (!g_curCtx) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_VERTEX, 0, x, y, z, 1.0f); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    if (g_curCtx->inBegin) push_vertex(g_curCtx, x, y, z);
}
void APIENTRY glVertex2f(GLfloat x, GLfloat y) { glVertex3f(x, y, 0.0f); }
void APIENTRY glVertex2d(GLdouble x, GLdouble y) { glVertex3f((float)x, (float)y, 0.0f); }
void APIENTRY glVertex2i(GLint x, GLint y) { glVertex3f((float)x, (float)y, 0.0f); }
void APIENTRY glVertex2s(GLshort x, GLshort y) { glVertex3f((float)x, (float)y, 0.0f); }
void APIENTRY glVertex3d(GLdouble x, GLdouble y, GLdouble z) { glVertex3f((float)x, (float)y, (float)z); }
void APIENTRY glVertex3i(GLint x, GLint y, GLint z) { glVertex3f((float)x, (float)y, (float)z); }
void APIENTRY glVertex3s(GLshort x, GLshort y, GLshort z) { glVertex3f((float)x, (float)y, (float)z); }
void APIENTRY glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { float iw = w ? (1.0f / w) : 1.0f; glVertex3f(x*iw, y*iw, z*iw); }
void APIENTRY glVertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { glVertex4f((float)x, (float)y, (float)z, (float)w); }
void APIENTRY glVertex4i(GLint x, GLint y, GLint z, GLint w) { glVertex4f((float)x, (float)y, (float)z, (float)w); }
void APIENTRY glVertex4s(GLshort x, GLshort y, GLshort z, GLshort w) { glVertex4f((float)x, (float)y, (float)z, (float)w); }
void APIENTRY glVertex2fv(const GLfloat *v) { if (v) glVertex2f(v[0], v[1]); }
void APIENTRY glVertex2dv(const GLdouble *v) { if (v) glVertex2d(v[0], v[1]); }
void APIENTRY glVertex2iv(const GLint *v) { if (v) glVertex2i(v[0], v[1]); }
void APIENTRY glVertex2sv(const GLshort *v) { if (v) glVertex2s(v[0], v[1]); }
void APIENTRY glVertex3fv(const GLfloat *v) { if (v) glVertex3f(v[0], v[1], v[2]); }
void APIENTRY glVertex3dv(const GLdouble *v) { if (v) glVertex3d(v[0], v[1], v[2]); }
void APIENTRY glVertex3iv(const GLint *v) { if (v) glVertex3i(v[0], v[1], v[2]); }
void APIENTRY glVertex3sv(const GLshort *v) { if (v) glVertex3s(v[0], v[1], v[2]); }
void APIENTRY glVertex4fv(const GLfloat *v) { if (v) glVertex4f(v[0], v[1], v[2], v[3]); }
void APIENTRY glVertex4dv(const GLdouble *v) { if (v) glVertex4d(v[0], v[1], v[2], v[3]); }
void APIENTRY glVertex4iv(const GLint *v) { if (v) glVertex4i(v[0], v[1], v[2], v[3]); }
void APIENTRY glVertex4sv(const GLshort *v) { if (v) glVertex4s(v[0], v[1], v[2], v[3]); }

void APIENTRY glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    if (!g_curCtx) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_COLOR, 0, r, g, b, a); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    g_curCtx->curR = r; g_curCtx->curG = g; g_curCtx->curB = b; g_curCtx->curA = a;
}
void APIENTRY glColor3f(GLfloat r, GLfloat g, GLfloat b) { glColor4f(r, g, b, 1.0f); }
void APIENTRY glColor3ub(GLubyte r, GLubyte g, GLubyte b) { glColor4f(r/255.0f, g/255.0f, b/255.0f, 1.0f); }
void APIENTRY glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a) { glColor4f(r/255.0f, g/255.0f, b/255.0f, a/255.0f); }
void APIENTRY glColor3d(GLdouble r, GLdouble g, GLdouble b) { glColor4f((float)r, (float)g, (float)b, 1.0f); }
void APIENTRY glColor4d(GLdouble r, GLdouble g, GLdouble b, GLdouble a) { glColor4f((float)r, (float)g, (float)b, (float)a); }
void APIENTRY glColor3fv(const GLfloat *v) { if (v) glColor3f(v[0], v[1], v[2]); }
void APIENTRY glColor4fv(const GLfloat *v) { if (v) glColor4f(v[0], v[1], v[2], v[3]); }
void APIENTRY glColor3ubv(const GLubyte *v) { if (v) glColor3ub(v[0], v[1], v[2]); }
void APIENTRY glColor4ubv(const GLubyte *v) { if (v) glColor4ub(v[0], v[1], v[2], v[3]); }
void APIENTRY glColor3dv(const GLdouble *v) { if (v) glColor3d(v[0], v[1], v[2]); }
void APIENTRY glColor4dv(const GLdouble *v) { if (v) glColor4d(v[0], v[1], v[2], v[3]); }

void APIENTRY glNormal3f(GLfloat x, GLfloat y, GLfloat z) {
    if (!g_curCtx) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_NORMAL, 0, x, y, z, 0); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    g_curCtx->curNX = x; g_curCtx->curNY = y; g_curCtx->curNZ = z;
}
void APIENTRY glNormal3d(GLdouble x, GLdouble y, GLdouble z) { glNormal3f((float)x, (float)y, (float)z); }
void APIENTRY glNormal3fv(const GLfloat *v) { if (v) glNormal3f(v[0], v[1], v[2]); }
void APIENTRY glNormal3dv(const GLdouble *v) { if (v) glNormal3d(v[0], v[1], v[2]); }

void APIENTRY glTexCoord2f(GLfloat s, GLfloat t) {
    if (!g_curCtx) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_TEXCOORD, 0, s, t, 0, 0); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    g_curCtx->curTC[0][0] = s; g_curCtx->curTC[0][1] = t;
}
void APIENTRY glTexCoord2d(GLdouble s, GLdouble t) { glTexCoord2f((float)s, (float)t); }
void APIENTRY glTexCoord2i(GLint s, GLint t) { glTexCoord2f((float)s, (float)t); }
void APIENTRY glTexCoord2fv(const GLfloat *v) { if (v) glTexCoord2f(v[0], v[1]); }
void APIENTRY glTexCoord2dv(const GLdouble *v) { if (v) glTexCoord2d(v[0], v[1]); }
void APIENTRY glTexCoord1f(GLfloat s) { glTexCoord2f(s, 0.0f); }
void APIENTRY glTexCoord3f(GLfloat s, GLfloat t, GLfloat) { glTexCoord2f(s, t); }
void APIENTRY glTexCoord4f(GLfloat s, GLfloat t, GLfloat, GLfloat) { glTexCoord2f(s, t); }

void APIENTRY glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2) {
    glBegin(GL_QUADS); glVertex2f(x1, y1); glVertex2f(x2, y1); glVertex2f(x2, y2); glVertex2f(x1, y2); glEnd();
}

/* ---- Textures ---- */
void APIENTRY glPixelStorei(GLenum pname, GLint param) {
    if (!g_curCtx) return;
    if (pname == GL_UNPACK_ALIGNMENT && (param == 1 || param == 2 || param == 4 || param == 8))
        g_curCtx->unpackAlign = param;
    else if (pname == GL_UNPACK_ROW_LENGTH && param >= 0)
        g_curCtx->unpackRowLen = param;
    else if (pname == GL_UNPACK_SKIP_ROWS && param >= 0)
        g_curCtx->unpackSkipRows = param;
    else if (pname == GL_UNPACK_SKIP_PIXELS && param >= 0)
        g_curCtx->unpackSkipPixels = param;
}
void APIENTRY glPixelStoref(GLenum p, GLfloat v) { glPixelStorei(p, (GLint)v); }

void APIENTRY glGenTextures(GLsizei n, GLuint *textures) {
    if (!g_curCtx || !textures) return;
    for (GLsizei i = 0; i < n; ++i) {
        XpGLTexture *t = (XpGLTexture *)calloc(1, sizeof(XpGLTexture));
        t->id = g_curCtx->nextTexId++;
        t->minFilter = GL_NEAREST_MIPMAP_LINEAR;
        t->magFilter = GL_LINEAR;
        t->wrapS = t->wrapT = GL_REPEAT;
        t->next = g_curCtx->texList; g_curCtx->texList = t;
        textures[i] = t->id;
    }
}
void APIENTRY glDeleteTextures(GLsizei n, const GLuint *textures) {
    if (!g_curCtx || !textures || n <= 0) return;
    flush_tri_batch(g_curCtx);
    for (GLsizei i = 0; i < n; ++i) {
        if (g_curCtx->texHash[textures[i] & 1023u] && g_curCtx->texHash[textures[i] & 1023u]->id == textures[i])
            g_curCtx->texHash[textures[i] & 1023u] = NULL;
        XpGLTexture **pp = &g_curCtx->texList;
        while (*pp) {
            if ((*pp)->id == textures[i]) {
                XpGLTexture *d = *pp; *pp = d->next;
                release_tex_gpu(g_curCtx,d);
                for (UINT u = 0; u < XPGL_MAX_TEX_UNITS; ++u)
                    if (g_curCtx->boundTex[u] == d->id) g_curCtx->boundTex[u] = 0;
                free_tex_images(d); free(d); break;
            }
            pp = &(*pp)->next;
        }
    }
}
void APIENTRY glBindTexture(GLenum target, GLuint texture) {
    if (!g_curCtx || target != GL_TEXTURE_2D) return;
    if (g_curCtx->recordingList) { list_push_cmd(g_curCtx, OP_BIND_TEX, texture, 0, 0, 0, 0); if (g_curCtx->recordingMode == GL_COMPILE) return; }
    if (texture) (void)get_or_create_tex(g_curCtx, texture);
    UINT u = (g_curCtx->activeTexUnit >= GL_TEXTURE0_ARB && g_curCtx->activeTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS) ? (g_curCtx->activeTexUnit - GL_TEXTURE0_ARB) : 0;
    if (g_curCtx->boundTex[u] != texture) { flush_tri_batch(g_curCtx); g_curCtx->boundTex[u] = texture; g_curCtx->texDirty = true; }
}
GLboolean APIENTRY glIsTexture(GLuint id) { return (g_curCtx && find_tex(g_curCtx, id)) ? GL_TRUE : GL_FALSE; }

static void unpack_to_bgra(BYTE *dst, UINT dstPitch, UINT w, UINT h, GLenum format, const BYTE *src, UINT align, UINT rowLen, UINT skipRows, UINT skipPixels) {
    UINT comps = 4;
    if (format == GL_RGB || format == GL_BGR_EXT) comps = 3;
    else if (format == GL_LUMINANCE_ALPHA) comps = 2;
    else if (format == GL_LUMINANCE || format == GL_ALPHA || format == GL_INTENSITY) comps = 1;
    UINT pitchPixels = rowLen ? rowLen : w;
    UINT rawStride = pitchPixels * comps;
    UINT stride = (rawStride + align - 1) & ~(align - 1);
    const BYTE *base = src + (size_t)skipRows * stride + (size_t)skipPixels * comps;
    for (UINT y = 0; y < h; ++y) {
        const BYTE *sr = base + y * stride;
        DWORD *dr = (DWORD *)(dst + y * dstPitch);
        for (UINT x = 0; x < w; ++x) {
            BYTE r = 255, g = 255, b = 255, a = 255;
            const BYTE *p = sr + x * comps;
            if (format == GL_RGBA) { r = p[0]; g = p[1]; b = p[2]; a = p[3]; }
            else if (format == GL_BGRA_EXT) { b = p[0]; g = p[1]; r = p[2]; a = p[3]; }
            else if (format == GL_RGB) { r = p[0]; g = p[1]; b = p[2]; }
            else if (format == GL_BGR_EXT) { b = p[0]; g = p[1]; r = p[2]; }
            else if (format == GL_LUMINANCE_ALPHA) { r = g = b = p[0]; a = p[1]; }
            else if (format == GL_ALPHA) { a = p[0]; }
            else { r = g = b = p[0]; }
            dr[x] = ((DWORD)a << 24) | ((DWORD)r << 16) | ((DWORD)g << 8) | (DWORD)b;
        }
    }
}

static UINT gl_upload_components(GLenum format) {
    switch(format) {
    case GL_RGBA: case GL_BGRA_EXT: return 4;
    case GL_RGB: case GL_BGR_EXT: return 3;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_LUMINANCE: case GL_ALPHA: case GL_INTENSITY: return 1;
    default: return 0;
    }
}

/* Validate integer calculations before unpacking user rows/offsets. */
static bool gl_upload_valid(XpGLContext *c, UINT w, UINT h, GLenum format, GLenum type) {
    UINT comps=gl_upload_components(format);
    if (!comps || type!=GL_UNSIGNED_BYTE) { gl_error(c,GL_INVALID_ENUM); return false; }
    if (!w || !h) return true;
    UINT row=c->unpackRowLen?(UINT)c->unpackRowLen:w;
    const UINT max=0x7fffffffu;
    UINT a=(UINT)c->unpackAlign;
    if (!a || row>(max-(a-1))/comps) { gl_error(c,GL_INVALID_VALUE); return false; }
    UINT pitch=(row*comps+a-1)&~(a-1);
    UINT skipRows=(UINT)c->unpackSkipRows, skipPixels=(UINT)c->unpackSkipPixels;
    if (!pitch || skipRows>max/pitch || h-1>(max-skipRows*pitch)/pitch ||
        skipPixels>max/comps || w>(max-skipPixels*comps)/comps ||
        (skipRows+h-1)*pitch>max-(skipPixels+w)*comps) { gl_error(c,GL_INVALID_VALUE); return false; }
    return true;
}

void APIENTRY glTexImage2D(GLenum target, GLint level, GLint intFmt, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels) {
    if (g_cntTex < 24) traceGL("glTexImage2D lvl=%d intFmt=0x%x %dx%d fmt=0x%x type=0x%x pix=%d\n",level,intFmt,width,height,format,type,pixels?1:0);
    ++g_cntTex;
    XpGLContext *c=g_curCtx;
    if (!c) return;
    if (target!=GL_TEXTURE_2D) { gl_error(c,GL_INVALID_ENUM);return; }
    if (level<0 || (UINT)level>=XPGL_MAX_MIPS || width<0 || height<0 || width>4096 || height>4096 || border!=0) {gl_error(c,GL_INVALID_VALUE);return;}
    if (!gl_upload_valid(c,width,height,format,type)) return;
    UINT u=(c->activeTexUnit>=GL_TEXTURE0_ARB&&c->activeTexUnit<GL_TEXTURE0_ARB+XPGL_MAX_TEX_UNITS)?c->activeTexUnit-GL_TEXTURE0_ARB:0;
    XpGLTexture *t=get_or_create_tex(c,c->boundTex[u]);if(!t)return;
    BYTE *data=NULL; if(width&&height){data=(BYTE *)calloc((size_t)width*height*4,1);if(!data){gl_error(c,GL_OUT_OF_MEMORY);return;}}
    if(data&&pixels)unpack_to_bgra(data,width*4,width,height,format,(const BYTE *)pixels,c->unpackAlign,c->unpackRowLen,c->unpackSkipRows,c->unpackSkipPixels);
    /* All earlier queued draws see the old image and sampler definition. */
    flush_tri_batch(c);
    XpGLTexLevel &l=t->image[level];free(l.pixels);memset(&l,0,sizeof(l));
    l.width=width;l.height=height;l.internalFormat=intFmt;l.pixels=data;
    if(data)tex_dirty_rect(l,0,0,width,height);
    c->texDirty=true;
}

void APIENTRY glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels) {
    XpGLContext *c=g_curCtx;if(!c)return;
    if(target!=GL_TEXTURE_2D){gl_error(c,GL_INVALID_ENUM);return;}
    if(level<0||(UINT)level>=XPGL_MAX_MIPS||xoff<0||yoff<0||width<0||height<0){gl_error(c,GL_INVALID_VALUE);return;}
    if(!gl_upload_valid(c,width,height,format,type))return;
    UINT u=(c->activeTexUnit>=GL_TEXTURE0_ARB&&c->activeTexUnit<GL_TEXTURE0_ARB+XPGL_MAX_TEX_UNITS)?c->activeTexUnit-GL_TEXTURE0_ARB:0;
    XpGLTexture *t=find_tex(c,c->boundTex[u]);
    if(!t||!t->image[level].pixels){gl_error(c,GL_INVALID_OPERATION);return;}
    XpGLTexLevel &l=t->image[level];
    if((UINT)xoff>l.width||(UINT)yoff>l.height||(UINT)width>l.width-(UINT)xoff||(UINT)height>l.height-(UINT)yoff){gl_error(c,GL_INVALID_VALUE);return;}
    if(!width||!height)return;
    if(!pixels){gl_error(c,GL_INVALID_VALUE);return;}
    flush_tri_batch(c);
    /* Decode directly into the actual level's rows. Avoid allocating a
     * temporary rectangle and then copying every row a second time. */
    unpack_to_bgra(l.pixels+((size_t)yoff*l.width+xoff)*4,l.width*4,width,height,format,(const BYTE *)pixels,c->unpackAlign,c->unpackRowLen,c->unpackSkipRows,c->unpackSkipPixels);
    tex_dirty_rect(l,xoff,yoff,width,height);c->texDirty=true;
}

void APIENTRY glTexParameteri(GLenum target, GLenum pname, GLint param) {
    XpGLContext *c=g_curCtx;if(!c||target!=GL_TEXTURE_2D)return;
    UINT u=(c->activeTexUnit>=GL_TEXTURE0_ARB&&c->activeTexUnit<GL_TEXTURE0_ARB+XPGL_MAX_TEX_UNITS)?c->activeTexUnit-GL_TEXTURE0_ARB:0;
    XpGLTexture *t=get_or_create_tex(c,c->boundTex[u]);if(!t)return;
    GLint *slot=NULL;
    if(pname==GL_TEXTURE_MIN_FILTER)slot=&t->minFilter;
    else if(pname==GL_TEXTURE_MAG_FILTER)slot=&t->magFilter;
    else if(pname==GL_TEXTURE_WRAP_S)slot=&t->wrapS;
    else if(pname==GL_TEXTURE_WRAP_T)slot=&t->wrapT;
    if(slot&&*slot!=param){flush_tri_batch(c);*slot=param;invalidate_tex_bindings(c,t);}
}
void APIENTRY glTexParameterf(GLenum t, GLenum p, GLfloat v) { glTexParameteri(t, p, (GLint)v); }
void APIENTRY glTexParameteriv(GLenum t, GLenum p, const GLint *v) { if (v) glTexParameteri(t, p, *v); }
void APIENTRY glTexParameterfv(GLenum t, GLenum p, const GLfloat *v) { if (v) glTexParameteri(t, p, (GLint)*v); }

void APIENTRY glTexEnvi(GLenum target, GLenum pname, GLint param) {
    if (!g_curCtx || target != GL_TEXTURE_ENV || pname != GL_TEXTURE_ENV_MODE) return;
    UINT u = (g_curCtx->activeTexUnit >= GL_TEXTURE0_ARB && g_curCtx->activeTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS) ? (g_curCtx->activeTexUnit - GL_TEXTURE0_ARB) : 0;
    if (g_curCtx->texEnvMode[u] != (GLenum)param) { flush_tri_batch(g_curCtx); g_curCtx->texEnvMode[u] = (GLenum)param; g_curCtx->texDirty = true; }
}
void APIENTRY glTexEnvf(GLenum t, GLenum p, GLfloat v) { glTexEnvi(t, p, (GLint)v); }
void APIENTRY glTexEnviv(GLenum t, GLenum p, const GLint *v) { if (v) glTexEnvi(t, p, *v); }
void APIENTRY glTexEnvfv(GLenum t, GLenum p, const GLfloat *v) { if (v) glTexEnvi(t, p, (GLint)*v); }

/* ---- Lighting & Fog ---- */
void APIENTRY glLightfv(GLenum light, GLenum pname, const GLfloat *params) {
    if (!g_curCtx || !params || light < GL_LIGHT0 || light >= GL_LIGHT0 + XPGL_MAX_LIGHTS) return;
    D3DLIGHT9 &l = g_curCtx->lights[light - GL_LIGHT0];
    if (pname == GL_AMBIENT) { l.Ambient.r = params[0]; l.Ambient.g = params[1]; l.Ambient.b = params[2]; l.Ambient.a = params[3]; }
    else if (pname == GL_DIFFUSE) { l.Diffuse.r = params[0]; l.Diffuse.g = params[1]; l.Diffuse.b = params[2]; l.Diffuse.a = params[3]; }
    else if (pname == GL_SPECULAR) { l.Specular.r = params[0]; l.Specular.g = params[1]; l.Specular.b = params[2]; l.Specular.a = params[3]; }
    else if (pname == GL_POSITION) {
        if (params[3] == 0.0f) { l.Type = D3DLIGHT_DIRECTIONAL; l.Direction.x = -params[0]; l.Direction.y = -params[1]; l.Direction.z = -params[2]; }
        else { l.Type = D3DLIGHT_POINT; l.Position.x = params[0]; l.Position.y = params[1]; l.Position.z = params[2]; }
    }
    g_curCtx->statesDirty = true;
}
void APIENTRY glLightf(GLenum light, GLenum pname, GLfloat v) {
    if (!g_curCtx || light < GL_LIGHT0 || light >= GL_LIGHT0 + XPGL_MAX_LIGHTS) return;
    D3DLIGHT9 &l = g_curCtx->lights[light - GL_LIGHT0];
    if (pname == GL_CONSTANT_ATTENUATION) l.Attenuation0 = v;
    else if (pname == GL_LINEAR_ATTENUATION) l.Attenuation1 = v;
    else if (pname == GL_QUADRATIC_ATTENUATION) l.Attenuation2 = v;
    g_curCtx->statesDirty = true;
}
void APIENTRY glLightModelfv(GLenum pname, const GLfloat *p) {
    if (g_curCtx && p && pname == GL_LIGHT_MODEL_AMBIENT) { memcpy(g_curCtx->lightModelAmbient, p, 16); g_curCtx->statesDirty = true; }
}
void APIENTRY glMaterialfv(GLenum, GLenum pname, const GLfloat *p) {
    if (!g_curCtx || !p) return;
    if (g_curCtx->recordingList && (pname == GL_DIFFUSE || pname == GL_AMBIENT_AND_DIFFUSE)) {
        list_push_cmd(g_curCtx, OP_MATERIAL_DIFF, pname, p[0], p[1], p[2], p[3]);
        if (g_curCtx->recordingMode == GL_COMPILE) return;
    }
    if (pname == GL_AMBIENT || pname == GL_AMBIENT_AND_DIFFUSE) { g_curCtx->material.Ambient.r = p[0]; g_curCtx->material.Ambient.g = p[1]; g_curCtx->material.Ambient.b = p[2]; g_curCtx->material.Ambient.a = p[3]; }
    if (pname == GL_DIFFUSE || pname == GL_AMBIENT_AND_DIFFUSE) { g_curCtx->material.Diffuse.r = p[0]; g_curCtx->material.Diffuse.g = p[1]; g_curCtx->material.Diffuse.b = p[2]; g_curCtx->material.Diffuse.a = p[3]; }
    if (pname == GL_SPECULAR) { g_curCtx->material.Specular.r = p[0]; g_curCtx->material.Specular.g = p[1]; g_curCtx->material.Specular.b = p[2]; g_curCtx->material.Specular.a = p[3]; }
    if (pname == GL_EMISSION) { g_curCtx->material.Emissive.r = p[0]; g_curCtx->material.Emissive.g = p[1]; g_curCtx->material.Emissive.b = p[2]; g_curCtx->material.Emissive.a = p[3]; }
    g_curCtx->statesDirty = true;
}
void APIENTRY glMaterialf(GLenum, GLenum pname, GLfloat v) { if (g_curCtx && pname == GL_SHININESS) { g_curCtx->material.Power = v; g_curCtx->statesDirty = true; } }
void APIENTRY glColorMaterial(GLenum, GLenum) {}

void APIENTRY glFogf(GLenum pname, GLfloat v) {
    if (!g_curCtx) return;
    if (pname == GL_FOG_MODE) g_curCtx->fogMode = (GLenum)v;
    else if (pname == GL_FOG_START) g_curCtx->fogStart = v;
    else if (pname == GL_FOG_END) g_curCtx->fogEnd = v;
    else if (pname == GL_FOG_DENSITY) g_curCtx->fogDensity = v;
    g_curCtx->statesDirty = true;
}
void APIENTRY glFogi(GLenum p, GLint v) { glFogf(p, (GLfloat)v); }
void APIENTRY glFogfv(GLenum pname, const GLfloat *p) {
    if (!g_curCtx || !p) return;
    if (pname == GL_FOG_COLOR) { memcpy(g_curCtx->fogColor, p, 16); g_curCtx->statesDirty = true; }
    else glFogf(pname, *p);
}
void APIENTRY glFogiv(GLenum p, const GLint *v) { if (v) glFogi(p, *v); }

/* ---- Vertex Arrays (with VBO support) ---- */
void APIENTRY glEnableClientState(GLenum cap) {
    if (!g_curCtx) return;
    UINT u = (g_curCtx->clientActiveTexUnit >= GL_TEXTURE0_ARB && g_curCtx->clientActiveTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS) ? (g_curCtx->clientActiveTexUnit - GL_TEXTURE0_ARB) : 0;
    if (cap == GL_VERTEX_ARRAY) g_curCtx->vaVertex = true;
    else if (cap == GL_COLOR_ARRAY) g_curCtx->vaColor = true;
    else if (cap == GL_NORMAL_ARRAY) g_curCtx->vaNormal = true;
    else if (cap == GL_TEXTURE_COORD_ARRAY) g_curCtx->vaTexCoord[u] = true;
}
void APIENTRY glDisableClientState(GLenum cap) {
    if (!g_curCtx) return;
    UINT u = (g_curCtx->clientActiveTexUnit >= GL_TEXTURE0_ARB && g_curCtx->clientActiveTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS) ? (g_curCtx->clientActiveTexUnit - GL_TEXTURE0_ARB) : 0;
    if (cap == GL_VERTEX_ARRAY) g_curCtx->vaVertex = false;
    else if (cap == GL_COLOR_ARRAY) g_curCtx->vaColor = false;
    else if (cap == GL_NORMAL_ARRAY) g_curCtx->vaNormal = false;
    else if (cap == GL_TEXTURE_COORD_ARRAY) g_curCtx->vaTexCoord[u] = false;
}
static const BYTE *resolve_va_ptr(XpGLContext *c, const void *ptr) {
    if (c->boundArrayBuf) {
        XpGLBuffer *b = find_buf(c, c->boundArrayBuf);
        if (b && b->data) return b->data + (size_t)ptr;
    }
    return (const BYTE *)ptr;
}
void APIENTRY glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    if (!g_curCtx) return; g_curCtx->vaVSize = size; g_curCtx->vaVType = type; g_curCtx->vaVStride = stride; g_curCtx->vaVPtr = resolve_va_ptr(g_curCtx, ptr);
}
void APIENTRY glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    if (!g_curCtx) return; g_curCtx->vaCSize = size; g_curCtx->vaCType = type; g_curCtx->vaCStride = stride; g_curCtx->vaCPtr = resolve_va_ptr(g_curCtx, ptr);
}
void APIENTRY glNormalPointer(GLenum type, GLsizei stride, const GLvoid *ptr) {
    if (!g_curCtx) return; g_curCtx->vaNType = type; g_curCtx->vaNStride = stride; g_curCtx->vaNPtr = resolve_va_ptr(g_curCtx, ptr);
}
void APIENTRY glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    if (!g_curCtx) return;
    UINT u = (g_curCtx->clientActiveTexUnit >= GL_TEXTURE0_ARB && g_curCtx->clientActiveTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS) ? (g_curCtx->clientActiveTexUnit - GL_TEXTURE0_ARB) : 0;
    g_curCtx->vaTSize[u] = size; g_curCtx->vaTType[u] = type; g_curCtx->vaTStride[u] = stride; g_curCtx->vaTPtr[u] = resolve_va_ptr(g_curCtx, ptr);
}

static void fetch_va_vertex(XpGLContext *c, UINT idx, XpGLVertex &v) {
    v.x = v.y = v.z = 0.0f; v.nx = c->curNX; v.ny = c->curNY; v.nz = c->curNZ;
    v.color = pack_argb(c->curR, c->curG, c->curB, c->curA);
    v.u0 = c->curTC[0][0]; v.v0 = c->curTC[0][1]; v.u1 = c->curTC[1][0]; v.v1 = c->curTC[1][1];
    if (c->vaVertex && c->vaVPtr) {
        UINT st = c->vaVStride ? (UINT)c->vaVStride : (UINT)(c->vaVSize * sizeof(float));
        const float *p = (const float *)((const BYTE *)c->vaVPtr + idx * st);
        v.x = p[0]; if (c->vaVSize >= 2) v.y = p[1]; if (c->vaVSize >= 3) v.z = p[2];
    }
    if (c->vaNormal && c->vaNPtr) {
        UINT st = c->vaNStride ? (UINT)c->vaNStride : (UINT)(3 * sizeof(float));
        const float *p = (const float *)((const BYTE *)c->vaNPtr + idx * st);
        v.nx = p[0]; v.ny = p[1]; v.nz = p[2];
    }
    if (c->vaColor && c->vaCPtr) {
        if (c->vaCType == GL_UNSIGNED_BYTE) {
            UINT st = c->vaCStride ? (UINT)c->vaCStride : (UINT)c->vaCSize;
            const BYTE *p = (const BYTE *)c->vaCPtr + idx * st;
            v.color = ((DWORD)((c->vaCSize >= 4) ? p[3] : 255) << 24) | ((DWORD)p[0] << 16) | ((DWORD)p[1] << 8) | p[2];
        } else {
            UINT st = c->vaCStride ? (UINT)c->vaCStride : (UINT)(c->vaCSize * sizeof(float));
            const float *p = (const float *)((const BYTE *)c->vaCPtr + idx * st);
            v.color = pack_argb(p[0], p[1], p[2], (c->vaCSize >= 4) ? p[3] : 1.0f);
        }
    }
    for (UINT u = 0; u < XPGL_MAX_TEX_UNITS; ++u) {
        if (c->vaTexCoord[u] && c->vaTPtr[u]) {
            UINT st = c->vaTStride[u] ? (UINT)c->vaTStride[u] : (UINT)(c->vaTSize[u] * sizeof(float));
            const float *p = (const float *)((const BYTE *)c->vaTPtr[u] + idx * st);
            if (u == 0) { v.u0 = p[0]; if (c->vaTSize[u] >= 2) v.v0 = p[1]; }
            else        { v.u1 = p[0]; if (c->vaTSize[u] >= 2) v.v1 = p[1]; }
        }
    }
}

void APIENTRY glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    ++g_cntDA;
    if (!g_curCtx || !g_curCtx->vaVertex || count <= 0) return;
    XpGLVertex *tmp = get_scratch(g_curCtx, (UINT)count);
    if (!tmp) return;
    for (GLsizei i = 0; i < count; ++i) fetch_va_vertex(g_curCtx, (UINT)(first + i), tmp[i]);
    draw_gl_verts(g_curCtx, mode, tmp, (UINT)count);
}
void APIENTRY glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices) {
    ++g_cntDE;
    if (g_cntDE <= 5) {
        traceGL("glDrawElements mode=0x%x cnt=%d type=0x%x vbo=%u ibo=%u vSize=%d vType=0x%x\n",
                mode, count, type, (unsigned)(g_curCtx ? g_curCtx->boundArrayBuf : 0),
                (unsigned)(g_curCtx ? g_curCtx->boundElemBuf : 0),
                g_curCtx ? g_curCtx->vaVSize : 0, g_curCtx ? g_curCtx->vaVType : 0);
    }
    if (!g_curCtx || !g_curCtx->vaVertex || count <= 0) return;
    const BYTE *ip = (const BYTE *)indices;
    if (g_curCtx->boundElemBuf) {
        XpGLBuffer *b = find_buf(g_curCtx, g_curCtx->boundElemBuf);
        if (b && b->data) ip = b->data + (size_t)indices;
    }
    if (!ip) return;
    XpGLVertex *tmp = get_scratch(g_curCtx, (UINT)count);
    if (!tmp) return;
    for (GLsizei i = 0; i < count; ++i) {
        UINT idx = 0;
        if (type == GL_UNSIGNED_BYTE) idx = ip[i];
        else if (type == GL_UNSIGNED_SHORT) idx = ((const WORD *)ip)[i];
        else idx = ((const DWORD *)ip)[i];
        fetch_va_vertex(g_curCtx, idx, tmp[i]);
    }
    draw_gl_verts(g_curCtx, mode, tmp, (UINT)count);
}

/* ---- Display Lists ---- */
GLuint APIENTRY glGenLists(GLsizei range) {
    if (!g_curCtx || range <= 0) return 0;
    GLuint base = g_curCtx->nextListId;
    g_curCtx->nextListId += (GLuint)range;
    return base;
}
void APIENTRY glDeleteLists(GLuint list, GLsizei range) {
    if (!g_curCtx) return;
    for (GLsizei i = 0; i < range; ++i) {
        XpGLDisplayList **pp = &g_curCtx->listHead;
        while (*pp) {
            if ((*pp)->id == list + (GLuint)i) { XpGLDisplayList *d = *pp; *pp = d->next; free_list_batches(d); free(d->cmds); free(d); break; }
            pp = &(*pp)->next;
        }
    }
}
void APIENTRY glNewList(GLuint list, GLenum mode) {
    if (!g_curCtx || !list) return;
    XpGLDisplayList *l = find_list(g_curCtx, list);
    if (!l) {
        l = (XpGLDisplayList *)calloc(1, sizeof(XpGLDisplayList));
        l->id = list; l->next = g_curCtx->listHead; g_curCtx->listHead = l;
    }
    free_list_batches(l);
    l->count = 0;
    g_curCtx->recordingList = list; g_curCtx->recordingMode = mode; g_curCtx->recPtr = l;
}
void APIENTRY glEndList(void) { if (g_curCtx) { g_curCtx->recordingList = 0; g_curCtx->recPtr = NULL; } }
GLboolean APIENTRY glIsList(GLuint list) { return (g_curCtx && find_list(g_curCtx, list)) ? GL_TRUE : GL_FALSE; }
void APIENTRY glListBase(GLuint base) { if (g_curCtx) g_curCtx->listBase = base; }
static void compile_display_list(XpGLContext *c, XpGLDisplayList *l) {
    if (!c || !l || l->compiled || l->compileFailed) return;
    /* Only compile pure geometry + material + shadeModel lists into cached VBs */
    for (UINT i = 0; i < l->count; ++i) {
        int op = l->cmds[i].op;
        if (op != OP_BEGIN && op != OP_END && op != OP_VERTEX && op != OP_COLOR &&
            op != OP_NORMAL && op != OP_TEXCOORD && op != OP_MATERIAL_DIFF && op != OP_SHADE_MODEL) {
            l->compileFailed = true;
            return;
        }
    }
    XpGLListBatch *batches = NULL;
    UINT bCount = 0, bCap = 0;
    XpGLVertex *curVerts = NULL;
    UINT vCount = 0, vCap = 0;
    DWORD curShade = (c->shadeModel == GL_FLAT) ? D3DSHADE_FLAT : D3DSHADE_GOURAUD;
    D3DMATERIAL9 curMat = c->material;
    bool hasMat = false;
    float nr = c->curNX, ng = c->curNY, nb = c->curNZ;
    float cr = c->curR, cg = c->curG, cb = c->curB, ca = c->curA;
    float tu = c->curTC[0][0], tv = c->curTC[0][1];
    GLenum mode = 0;
    XpGLVertex *raw = NULL;
    UINT rawCount = 0, rawCap = 0;

    /* Helper using C++98-safe struct for WDK 7.1 */
    struct TriEmit {
        static void push(XpGLVertex **arr, UINT *cnt, UINT *cap, const XpGLVertex &v) {
            if (*cnt >= *cap) {
                UINT nc = *cap ? (*cap * 2) : 128;
                XpGLVertex *np = (XpGLVertex *)realloc(*arr, nc * sizeof(XpGLVertex));
                if (!np) return;
                *arr = np; *cap = nc;
            }
            (*arr)[(*cnt)++] = v;
        }
        static void flushBatch(XpGLContext *ctx, XpGLListBatch **bs, UINT *bc, UINT *bcap,
                               XpGLVertex **vs, UINT *vc, UINT *vcap, DWORD sh, const D3DMATERIAL9 &mat) {
            if (*vc < 3) { free(*vs); *vs = NULL; *vc = 0; *vcap = 0; return; }
            if (*bc >= *bcap) {
                UINT nc = *bcap ? (*bcap * 2) : 4;
                XpGLListBatch *np = (XpGLListBatch *)realloc(*bs, nc * sizeof(XpGLListBatch));
                if (!np) return;
                *bs = np; *bcap = nc;
            }
            XpGLListBatch &b = (*bs)[(*bc)++];
            b.pt = D3DPT_TRIANGLELIST;
            b.vertCount = *vc;
            b.primCount = *vc / 3;
            b.shadeModel = sh;
            b.material = mat;
            b.verts = *vs;
            b.vb9 = NULL;
            UINT sz = (*vc) * sizeof(XpGLVertex);
            if (ctx->dev9 && sz && SUCCEEDED(ctx->dev9->CreateVertexBuffer(sz, 0, XPGL_FVF, D3DPOOL_MANAGED, &b.vb9, NULL)) && b.vb9) {
                void *p = NULL;
                if (SUCCEEDED(b.vb9->Lock(0, sz, &p, 0)) && p) {
                    memcpy(p, b.verts, sz);
                    b.vb9->Unlock();
                }
            }
            *vs = NULL; *vc = 0; *vcap = 0;
        }
    };

    for (UINT i = 0; i < l->count; ++i) {
        const XpGLListCmd &cmd = l->cmds[i];
        if (cmd.op == OP_MATERIAL_DIFF) {
            TriEmit::flushBatch(c, &batches, &bCount, &bCap, &curVerts, &vCount, &vCap, curShade, curMat);
            if (cmd.e == GL_AMBIENT || cmd.e == GL_AMBIENT_AND_DIFFUSE) {
                curMat.Ambient.r = cmd.v[0]; curMat.Ambient.g = cmd.v[1]; curMat.Ambient.b = cmd.v[2]; curMat.Ambient.a = cmd.v[3];
            }
            if (cmd.e == GL_DIFFUSE || cmd.e == GL_AMBIENT_AND_DIFFUSE) {
                curMat.Diffuse.r = cmd.v[0]; curMat.Diffuse.g = cmd.v[1]; curMat.Diffuse.b = cmd.v[2]; curMat.Diffuse.a = cmd.v[3];
            }
        } else if (cmd.op == OP_SHADE_MODEL) {
            DWORD ns = (cmd.e == GL_FLAT) ? D3DSHADE_FLAT : D3DSHADE_GOURAUD;
            if (ns != curShade) {
                TriEmit::flushBatch(c, &batches, &bCount, &bCap, &curVerts, &vCount, &vCap, curShade, curMat);
                curShade = ns;
            }
        } else if (cmd.op == OP_NORMAL) {
            nr = cmd.v[0]; ng = cmd.v[1]; nb = cmd.v[2];
        } else if (cmd.op == OP_COLOR) {
            cr = cmd.v[0]; cg = cmd.v[1]; cb = cmd.v[2]; ca = cmd.v[3];
        } else if (cmd.op == OP_TEXCOORD) {
            tu = cmd.v[0]; tv = cmd.v[1];
        } else if (cmd.op == OP_BEGIN) {
            mode = cmd.e; rawCount = 0;
        } else if (cmd.op == OP_VERTEX) {
            XpGLVertex v;
            v.x = cmd.v[0]; v.y = cmd.v[1]; v.z = cmd.v[2];
            v.nx = nr; v.ny = ng; v.nz = nb;
            v.color = pack_argb(cr, cg, cb, ca);
            v.u0 = tu; v.v0 = tv; v.u1 = c->curTC[1][0]; v.v1 = c->curTC[1][1];
            TriEmit::push(&raw, &rawCount, &rawCap, v);
        } else if (cmd.op == OP_END) {
            if (mode == GL_TRIANGLES && rawCount >= 3) {
                for (UINT j = 0; j + 2 < rawCount; j += 3) {
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j]);
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 1]);
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 2]);
                }
            } else if (mode == GL_QUADS && rawCount >= 4) {
                for (UINT j = 0; j + 3 < rawCount; j += 4) {
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j]);
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 1]);
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 2]);
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j]);
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 2]);
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 3]);
                }
            } else if ((mode == GL_QUAD_STRIP || mode == GL_TRIANGLE_STRIP) && rawCount >= 3) {
                for (UINT j = 0; j + 2 < rawCount; ++j) {
                    if ((j & 1) == 0) {
                        TriEmit::push(&curVerts, &vCount, &vCap, raw[j]);
                        TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 1]);
                        TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 2]);
                    } else {
                        TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 1]);
                        TriEmit::push(&curVerts, &vCount, &vCap, raw[j]);
                        TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 2]);
                    }
                }
            } else if ((mode == GL_TRIANGLE_FAN || mode == GL_POLYGON) && rawCount >= 3) {
                for (UINT j = 1; j + 1 < rawCount; ++j) {
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[0]);
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j]);
                    TriEmit::push(&curVerts, &vCount, &vCap, raw[j + 1]);
                }
            } else if (rawCount > 0) {
                free(raw);
                free(curVerts);
                for (UINT k = 0; k < bCount; ++k) { if (batches[k].vb9) batches[k].vb9->Release(); free(batches[k].verts); }
                free(batches);
                l->compileFailed = true;
                return;
            }
            rawCount = 0;
        }
    }
    free(raw);
    TriEmit::flushBatch(c, &batches, &bCount, &bCap, &curVerts, &vCount, &vCap, curShade, curMat);
    l->batches = batches;
    l->batchCount = bCount;
    l->compiled = true;
}

void APIENTRY glCallList(GLuint list) {
    ++g_cntDL;
    if (!g_curCtx) return;
    flush_tri_batch(g_curCtx);
    XpGLDisplayList *l = find_list(g_curCtx, list);
    if (!l) return;
    if (!l->compiled && !l->compileFailed) compile_display_list(g_curCtx, l);
    if (l->compiled) {
        sync_states(g_curCtx);
        for (UINT i = 0; i < l->batchCount; ++i) {
            const XpGLListBatch &b = l->batches[i];
            g_curCtx->dev9->SetRenderState(D3DRS_SHADEMODE, b.shadeModel);
            if (g_curCtx->lighting) g_curCtx->dev9->SetMaterial(&b.material);
            if (b.vb9) {
                g_curCtx->dev9->SetStreamSource(0, b.vb9, 0, sizeof(XpGLVertex));
                g_curCtx->dev9->DrawPrimitive(b.pt, 0, b.primCount);
            } else {
                g_curCtx->dev9->DrawPrimitiveUP(b.pt, b.primCount, b.verts, sizeof(XpGLVertex));
            }
            g_curCtx->shadeModel = (b.shadeModel == D3DSHADE_FLAT) ? GL_FLAT : GL_SMOOTH;
            g_curCtx->material = b.material;
        }
        return;
    }
    for (UINT i = 0; i < l->count; ++i) {
        const XpGLListCmd &c = l->cmds[i];
        switch (c.op) {
        case OP_BEGIN: glBegin(c.e); break;
        case OP_END: glEnd(); break;
        case OP_VERTEX: glVertex3f(c.v[0], c.v[1], c.v[2]); break;
        case OP_COLOR: glColor4f(c.v[0], c.v[1], c.v[2], c.v[3]); break;
        case OP_NORMAL: glNormal3f(c.v[0], c.v[1], c.v[2]); break;
        case OP_TEXCOORD: glTexCoord2f(c.v[0], c.v[1]); break;
        case OP_ENABLE: glEnable(c.e); break;
        case OP_DISABLE: glDisable(c.e); break;
        case OP_BIND_TEX: glBindTexture(GL_TEXTURE_2D, c.e); break;
        case OP_PUSH_MTX: glPushMatrix(); break;
        case OP_POP_MTX: glPopMatrix(); break;
        case OP_MATERIAL_DIFF: glMaterialfv(GL_FRONT, c.e, c.v); break;
        case OP_SHADE_MODEL: glShadeModel(c.e); break;
        default: break;
        }
    }
}
void APIENTRY glCallLists(GLsizei n, GLenum type, const GLvoid *lists) {
    if (!g_curCtx || !lists) return;
    for (GLsizei i = 0; i < n; ++i) {
        GLuint id = 0;
        if (type == GL_UNSIGNED_BYTE) id = ((const BYTE *)lists)[i];
        else if (type == GL_UNSIGNED_SHORT) id = ((const WORD *)lists)[i];
        else id = ((const DWORD *)lists)[i];
        glCallList(g_curCtx->listBase + id);
    }
}

/* ---- ReadPixels & GetIntegerv ---- */
void APIENTRY glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum, GLvoid *pixels) {
    if (!g_curCtx || !g_curCtx->dev9 || !pixels || width <= 0 || height <= 0) return;
    flush_tri_batch(g_curCtx);
    if (g_curCtx->inScene) { g_curCtx->dev9->EndScene(); g_curCtx->inScene = false; }
    IDirect3DSurface9 *bb = NULL;
    if (FAILED(g_curCtx->dev9->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(bb->LockRect(&lr, NULL, D3DLOCK_READONLY))) {
        BYTE *out = (BYTE *)pixels;
        for (GLsizei row = 0; row < height; ++row) {
            GLint sy = (GLint)g_curCtx->height - 1 - (y + row);
            if (sy < 0 || sy >= (GLint)g_curCtx->height) continue;
            const DWORD *sr = (const DWORD *)((const BYTE *)lr.pBits + sy * lr.Pitch);
            for (GLsizei col = 0; col < width; ++col) {
                GLint sx = x + col;
                if (sx < 0 || sx >= (GLint)g_curCtx->width) continue;
                DWORD bgra = sr[sx];
                BYTE r = (BYTE)((bgra >> 16) & 0xFF), g = (BYTE)((bgra >> 8) & 0xFF), b = (BYTE)(bgra & 0xFF), a = (BYTE)((bgra >> 24) & 0xFF);
                if (format == GL_RGBA) { BYTE *d = out + (row * width + col) * 4; d[0] = r; d[1] = g; d[2] = b; d[3] = a; }
                else if (format == GL_BGRA_EXT) { BYTE *d = out + (row * width + col) * 4; d[0] = b; d[1] = g; d[2] = r; d[3] = a; }
                else if (format == GL_RGB) { BYTE *d = out + (row * width + col) * 3; d[0] = r; d[1] = g; d[2] = b; }
            }
        }
        bb->UnlockRect();
    }
    bb->Release();
}

static UINT gl_active_tex_unit(XpGLContext *c) {
    if (c && c->activeTexUnit >= GL_TEXTURE0_ARB &&
        c->activeTexUnit < GL_TEXTURE0_ARB + XPGL_MAX_TEX_UNITS)
        return (UINT)(c->activeTexUnit - GL_TEXTURE0_ARB);
    return 0;
}

static int gl_state_int(GLenum pname, GLint *p) {
    XpGLContext *c = g_curCtx;
    UINT unit = gl_active_tex_unit(c);
    switch (pname) {
    case 0x0B71: /* GL_DEPTH_TEST */ p[0] = c && c->depthTest; return 1;
    case 0x0BE2: /* GL_BLEND */ p[0] = c && c->blend; return 1;
    case 0x0BC0: /* GL_ALPHA_TEST */ p[0] = c && c->alphaTest; return 1;
    case 0x0B44: /* GL_CULL_FACE */ p[0] = c && c->cullFace; return 1;
    case 0x0C11: /* GL_SCISSOR_TEST */ p[0] = c && c->scissorTest; return 1;
    case 0x0B90: /* GL_STENCIL_TEST */ p[0] = c && c->stencilTest; return 1;
    case 0x0B50: /* GL_LIGHTING */ p[0] = c && c->lighting; return 1;
    case 0x0BA1: /* GL_NORMALIZE */ p[0] = c && c->normalize; return 1;
    case 0x0B60: /* GL_FOG */ p[0] = c && c->fog; return 1;
    case 0x0B57: /* GL_COLOR_MATERIAL */ p[0] = c && c->colorMaterial; return 1;
    case GL_TEXTURE_2D: p[0] = c && c->tex2D[unit]; return 1;
    case 0x0B72: /* GL_DEPTH_WRITEMASK */ p[0] = !c || c->depthMask; return 1;
    case 0x0C23: /* GL_COLOR_WRITEMASK */
        if (c) {
            p[0] = c->colorMaskR != 0; p[1] = c->colorMaskG != 0;
            p[2] = c->colorMaskB != 0; p[3] = c->colorMaskA != 0;
        } else {
            p[0] = p[1] = p[2] = p[3] = 1;
        }
        return 4;
    case 0x0B45: /* GL_CULL_FACE_MODE */ p[0] = c ? (GLint)c->cullMode : (GLint)GL_BACK; return 1;
    case 0x0B46: /* GL_FRONT_FACE */ p[0] = c ? (GLint)c->frontFace : (GLint)GL_CCW; return 1;
    case 0x0B54: /* GL_SHADE_MODEL */ p[0] = c ? (GLint)c->shadeModel : (GLint)GL_SMOOTH; return 1;
    case 0x0BA0: /* GL_MATRIX_MODE */ p[0] = c ? (GLint)c->matrixMode : (GLint)GL_MODELVIEW; return 1;
    case 0x0BE1: /* GL_BLEND_SRC */ p[0] = c ? (GLint)c->blendSrc : (GLint)GL_ONE; return 1;
    case 0x0BE0: /* GL_BLEND_DST */ p[0] = c ? (GLint)c->blendDst : (GLint)GL_ZERO; return 1;
    case 0x0B74: /* GL_DEPTH_FUNC */ p[0] = c ? (GLint)c->depthFunc : (GLint)GL_LESS; return 1;
    case 0x0BC1: /* GL_ALPHA_TEST_FUNC */ p[0] = c ? (GLint)c->alphaFunc : (GLint)GL_ALWAYS; return 1;
    case 0x0BC2: /* GL_ALPHA_TEST_REF */ p[0] = c ? (GLint)(c->alphaRef * 255.0f + 0.5f) : 255; return 1;
    case 0x0B92: /* GL_STENCIL_FUNC */ p[0] = c ? (GLint)c->stencilFunc : (GLint)GL_ALWAYS; return 1;
    case 0x0B97: /* GL_STENCIL_REF */ p[0] = c ? c->stencilRef : 0; return 1;
    case 0x0B93: /* GL_STENCIL_VALUE_MASK */ p[0] = c ? (GLint)c->stencilMask : (GLint)0xFFFFFFFF; return 1;
    case 0x0B98: /* GL_STENCIL_WRITEMASK */ p[0] = c ? (GLint)c->stencilWriteMask : (GLint)0xFFFFFFFF; return 1;
    case 0x0B94: /* GL_STENCIL_FAIL */ p[0] = c ? (GLint)c->stencilFail : (GLint)GL_KEEP; return 1;
    case 0x0B95: /* GL_STENCIL_PASS_DEPTH_FAIL */ p[0] = c ? (GLint)c->stencilZFail : (GLint)GL_KEEP; return 1;
    case 0x0B96: /* GL_STENCIL_PASS_DEPTH_PASS */ p[0] = c ? (GLint)c->stencilZPass : (GLint)GL_KEEP; return 1;
    case 0x0B91: /* GL_STENCIL_CLEAR_VALUE */ p[0] = c ? c->clearStencil : 0; return 1;
    case 0x0B40: /* GL_POLYGON_MODE */
        p[0] = GL_FRONT;
        p[1] = c ? (GLint)(c->polyMode == GL_LINE ? GL_LINE : (c->polyMode == GL_POINT ? GL_POINT : GL_FILL)) : (GLint)GL_FILL;
        return 2;
    case 0x0C10: /* GL_SCISSOR_BOX */
        if (c) { p[0] = c->scX; p[1] = c->scY; p[2] = c->scW; p[3] = c->scH; }
        else { p[0] = p[1] = p[2] = p[3] = 0; }
        return 4;
    case GL_VIEWPORT:
        if (c) { p[0] = c->vpX; p[1] = c->vpY; p[2] = c->vpW; p[3] = c->vpH; }
        else { p[0] = p[1] = p[2] = p[3] = 0; }
        return 4;
    case 0x0C22: /* GL_COLOR_CLEAR_VALUE */
        if (c) {
            p[0] = (GLint)(c->clearR * 255.0f + 0.5f);
            p[1] = (GLint)(c->clearG * 255.0f + 0.5f);
            p[2] = (GLint)(c->clearB * 255.0f + 0.5f);
            p[3] = (GLint)(c->clearA * 255.0f + 0.5f);
        } else {
            p[0] = p[1] = p[2] = p[3] = 0;
        }
        return 4;
    case 0x0B73: /* GL_DEPTH_CLEAR_VALUE */ p[0] = c ? (GLint)c->clearDepth : 1; return 1;
    case 0x0B70: /* GL_DEPTH_RANGE */
        if (c) { p[0] = (GLint)c->depthNear; p[1] = (GLint)c->depthFar; }
        else { p[0] = 0; p[1] = 1; }
        return 2;
    case 0x0CF5: /* GL_UNPACK_ALIGNMENT */ p[0] = c ? c->unpackAlign : 4; return 1;
    case 0x0D05: /* GL_PACK_ALIGNMENT */ p[0] = 4; return 1;
    case GL_TEXTURE_BINDING_2D: p[0] = c ? (GLint)c->boundTex[unit] : 0; return 1;
    case GL_ACTIVE_TEXTURE_ARB: p[0] = c ? (GLint)c->activeTexUnit : GL_TEXTURE0_ARB; return 1;
    case GL_MAX_VIEWPORT_DIMS: p[0] = 4096; p[1] = 4096; return 2;
    case GL_SUBPIXEL_BITS: p[0] = 4; return 1;
    case GL_MAX_TEXTURE_SIZE: p[0] = 4096; return 1;
    case GL_MAX_TEXTURE_UNITS_ARB: p[0] = XPGL_MAX_TEX_UNITS; return 1;
    case GL_MAX_LIGHTS: p[0] = XPGL_MAX_LIGHTS; return 1;
    case GL_MAX_CLIP_PLANES: p[0] = 6; return 1;
    case GL_MAX_ATTRIB_STACK_DEPTH: p[0] = 16; return 1;
    case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: p[0] = 16; return 1;
    case GL_MAX_MODELVIEW_STACK_DEPTH: p[0] = XPGL_MTX_STACK_MAX; return 1;
    case GL_MAX_PROJECTION_STACK_DEPTH: p[0] = XPGL_MTX_STACK_MAX; return 1;
    case GL_MAX_TEXTURE_STACK_DEPTH: p[0] = XPGL_MTX_STACK_MAX; return 1;
    case GL_MAX_NAME_STACK_DEPTH: p[0] = 64; return 1;
    case GL_MAX_LIST_NESTING: p[0] = 64; return 1;
    case GL_MAX_PIXEL_MAP_TABLE: p[0] = 256; return 1;
    case GL_MAX_EVAL_ORDER: p[0] = 8; return 1;
    case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT: p[0] = 16; return 1;
    case GL_MAX_3D_TEXTURE_SIZE: p[0] = 0; return 1;
    case GL_MAX_CUBE_MAP_TEXTURE_SIZE: p[0] = 0; return 1;
    case GL_MAX_ELEMENTS_VERTICES: p[0] = 4096; return 1;
    case GL_MAX_ELEMENTS_INDICES: p[0] = 4096; return 1;
    case GL_DEPTH_BITS: p[0] = 24; return 1;
    case GL_STENCIL_BITS: p[0] = 8; return 1;
    case GL_ALPHA_BITS: case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: p[0] = 8; return 1;
    default: p[0] = 0; return 1;
    }
}

static int gl_state_float(GLenum pname, GLfloat *p) {
    XpGLContext *c = g_curCtx;
    UINT unit = gl_active_tex_unit(c);
    switch (pname) {
    case GL_MODELVIEW_MATRIX:
        if (c) memcpy(p, c->mvStack[c->mvTop], 64);
        else { for (int i = 0; i < 16; ++i) p[i] = (i % 5 == 0) ? 1.0f : 0.0f; }
        return 16;
    case GL_PROJECTION_MATRIX:
        if (c) memcpy(p, c->projStack[c->projTop], 64);
        else { for (int i = 0; i < 16; ++i) p[i] = (i % 5 == 0) ? 1.0f : 0.0f; }
        return 16;
    case 0x0BA8: /* GL_TEXTURE_MATRIX */
        if (c) memcpy(p, c->texStack[unit][c->texTop[unit]], 64);
        else { for (int i = 0; i < 16; ++i) p[i] = (i % 5 == 0) ? 1.0f : 0.0f; }
        return 16;
    case 0x0C22: /* GL_COLOR_CLEAR_VALUE */
        if (c) { p[0] = c->clearR; p[1] = c->clearG; p[2] = c->clearB; p[3] = c->clearA; }
        else { p[0] = p[1] = p[2] = p[3] = 0.0f; }
        return 4;
    case 0x0B73: /* GL_DEPTH_CLEAR_VALUE */ p[0] = c ? (GLfloat)c->clearDepth : 1.0f; return 1;
    case 0x0B70: /* GL_DEPTH_RANGE */
        if (c) { p[0] = (GLfloat)c->depthNear; p[1] = (GLfloat)c->depthFar; }
        else { p[0] = 0.0f; p[1] = 1.0f; }
        return 2;
    case GL_POINT_SIZE_RANGE: case GL_ALIASED_POINT_SIZE_RANGE:
        p[0] = 1.0f; p[1] = 64.0f; return 2;
    case GL_POINT_SIZE_GRANULARITY: p[0] = 0.125f; return 1;
    case GL_LINE_WIDTH_RANGE: case GL_ALIASED_LINE_WIDTH_RANGE:
        p[0] = 1.0f; p[1] = 10.0f; return 2;
    case GL_LINE_WIDTH_GRANULARITY: p[0] = 0.125f; return 1;
    case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT: p[0] = 16.0f; return 1;
    case 0x0B00: /* GL_CURRENT_COLOR */
        if (c) { p[0] = c->curR; p[1] = c->curG; p[2] = c->curB; p[3] = c->curA; }
        else { p[0] = p[1] = p[2] = p[3] = 1.0f; }
        return 4;
    case 0x0B03: /* GL_CURRENT_TEXTURE_COORDS */
        if (c) { p[0] = c->curTC[unit][0]; p[1] = c->curTC[unit][1]; }
        else { p[0] = p[1] = 0.0f; }
        p[2] = 0.0f; p[3] = 1.0f;
        return 4;
    case 0x0B53: /* GL_LIGHT_MODEL_AMBIENT */
        if (c) memcpy(p, c->lightModelAmbient, 16);
        else { p[0] = p[1] = p[2] = p[3] = 0.0f; }
        return 4;
    case 0x0B11: /* GL_POINT_SIZE */ p[0] = 1.0f; return 1;
    case 0x0B21: /* GL_LINE_WIDTH */ p[0] = 1.0f; return 1;
    case 0x0BC2: /* GL_ALPHA_TEST_REF */ p[0] = c ? c->alphaRef : 1.0f; return 1;
    case 0x0B66: /* GL_FOG_COLOR */
        if (c) memcpy(p, c->fogColor, 16);
        else { p[0] = p[1] = p[2] = p[3] = 0.0f; }
        return 4;
    case 0x0B63: /* GL_FOG_START */ p[0] = c ? c->fogStart : 0.0f; return 1;
    case 0x0B64: /* GL_FOG_END */ p[0] = c ? c->fogEnd : 1.0f; return 1;
    case 0x0B62: /* GL_FOG_DENSITY */ p[0] = c ? c->fogDensity : 1.0f; return 1;
    default: p[0] = 0.0f; return 1;
    }
}

void APIENTRY glGetIntegerv(GLenum pname, GLint *params) {
    if (!params) return;
    gl_state_int(pname, params);
}
void APIENTRY glGetFloatv(GLenum pname, GLfloat *params) {
    if (!params) return;
    gl_state_float(pname, params);
}
void APIENTRY glGetBooleanv(GLenum pname, GLboolean *params) {
    GLint iv[16];
    int n, i;
    if (!params) return;
    n = gl_state_int(pname, iv);
    for (i = 0; i < n; ++i) params[i] = iv[i] ? GL_TRUE : GL_FALSE;
}
void APIENTRY glGetDoublev(GLenum pname, GLdouble *params) {
    GLfloat fv[16];
    int n, i;
    if (!params) return;
    n = gl_state_float(pname, fv);
    for (i = 0; i < n; ++i) params[i] = (GLdouble)fv[i];
}

/* ---- Stubs for remaining GL 1.1 exports ---- */
#define STUB0(name) void APIENTRY name(void) {}
#define STUB1(name, t1) void APIENTRY name(t1) {}
#define STUB2(name, t1, t2) void APIENTRY name(t1, t2) {}
#define STUB3(name, t1, t2, t3) void APIENTRY name(t1, t2, t3) {}
#define STUB4(name, t1, t2, t3, t4) void APIENTRY name(t1, t2, t3, t4) {}
STUB2(glAccum, GLenum, GLfloat)
GLboolean APIENTRY glAreTexturesResident(GLsizei n, const GLuint *, GLboolean *r) { if (r) for (GLsizei i = 0; i < n; ++i) r[i] = GL_TRUE; return GL_TRUE; }
void APIENTRY glArrayElement(GLint idx) {
    if (!g_curCtx || !g_curCtx->inBegin || idx < 0) return;
    XpGLVertex v;
    fetch_va_vertex(g_curCtx, (UINT)idx, v);
    if (g_curCtx->batchCount >= g_curCtx->batchCap) {
        UINT nc = g_curCtx->batchCap ? g_curCtx->batchCap * 2 : 256;
        XpGLVertex *np = (XpGLVertex *)realloc(g_curCtx->batch, nc * sizeof(XpGLVertex));
        if (!np) return;
        g_curCtx->batch = np; g_curCtx->batchCap = nc;
    }
    g_curCtx->batch[g_curCtx->batchCount++] = v;
}
void APIENTRY glBitmap(GLsizei, GLsizei, GLfloat, GLfloat, GLfloat, GLfloat, const GLubyte *) {}
STUB2(glClipPlane, GLenum, const GLdouble *)
STUB3(glColor3b, GLbyte, GLbyte, GLbyte) STUB1(glColor3bv, const GLbyte *)
STUB3(glColor3i, GLint, GLint, GLint) STUB1(glColor3iv, const GLint *)
STUB3(glColor3s, GLshort, GLshort, GLshort) STUB1(glColor3sv, const GLshort *)
STUB3(glColor3ui, GLuint, GLuint, GLuint) STUB1(glColor3uiv, const GLuint *)
STUB3(glColor3us, GLushort, GLushort, GLushort) STUB1(glColor3usv, const GLushort *)
STUB4(glColor4b, GLbyte, GLbyte, GLbyte, GLbyte) STUB1(glColor4bv, const GLbyte *)
STUB4(glColor4i, GLint, GLint, GLint, GLint) STUB1(glColor4iv, const GLint *)
STUB4(glColor4s, GLshort, GLshort, GLshort, GLshort) STUB1(glColor4sv, const GLshort *)
STUB4(glColor4ui, GLuint, GLuint, GLuint, GLuint) STUB1(glColor4uiv, const GLuint *)
STUB4(glColor4us, GLushort, GLushort, GLushort, GLushort) STUB1(glColor4usv, const GLushort *)
STUB4(glClearAccum, GLfloat, GLfloat, GLfloat, GLfloat)
STUB1(glClearIndex, GLfloat)
void APIENTRY glCopyPixels(GLint, GLint, GLsizei, GLsizei, GLenum) {}
void APIENTRY glCopyTexImage1D(GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLint) {}
void APIENTRY glCopyTexImage2D(GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLsizei, GLint) {}
void APIENTRY glCopyTexSubImage1D(GLenum, GLint, GLint, GLint, GLint, GLsizei) {}
void APIENTRY glCopyTexSubImage2D(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei) {}
STUB1(glDrawBuffer, GLenum)
void APIENTRY glDrawPixels(GLsizei, GLsizei, GLenum, GLenum, const GLvoid *) {}
STUB1(glEdgeFlag, GLboolean) STUB2(glEdgeFlagPointer, GLsizei, const GLvoid *) STUB1(glEdgeFlagv, const GLboolean *)
STUB1(glEvalCoord1d, GLdouble) STUB1(glEvalCoord1dv, const GLdouble *) STUB1(glEvalCoord1f, GLfloat) STUB1(glEvalCoord1fv, const GLfloat *)
STUB2(glEvalCoord2d, GLdouble, GLdouble) STUB1(glEvalCoord2dv, const GLdouble *) STUB2(glEvalCoord2f, GLfloat, GLfloat) STUB1(glEvalCoord2fv, const GLfloat *)
STUB3(glEvalMesh1, GLenum, GLint, GLint) void APIENTRY glEvalMesh2(GLenum, GLint, GLint, GLint, GLint) {}
STUB1(glEvalPoint1, GLint) STUB2(glEvalPoint2, GLint, GLint)
STUB3(glFeedbackBuffer, GLsizei, GLenum, GLfloat *)
STUB2(glGetClipPlane, GLenum, GLdouble *) STUB3(glGetLightfv, GLenum, GLenum, GLfloat *) STUB3(glGetLightiv, GLenum, GLenum, GLint *)
STUB3(glGetMapdv, GLenum, GLenum, GLdouble *) STUB3(glGetMapfv, GLenum, GLenum, GLfloat *) STUB3(glGetMapiv, GLenum, GLenum, GLint *)
STUB3(glGetMaterialfv, GLenum, GLenum, GLfloat *) STUB3(glGetMaterialiv, GLenum, GLenum, GLint *)
STUB2(glGetPixelMapfv, GLenum, GLfloat *) STUB2(glGetPixelMapuiv, GLenum, GLuint *) STUB2(glGetPixelMapusv, GLenum, GLushort *)
STUB2(glGetPointerv, GLenum, GLvoid **) STUB1(glGetPolygonStipple, GLubyte *)
STUB3(glGetTexEnvfv, GLenum, GLenum, GLfloat *) STUB3(glGetTexEnviv, GLenum, GLenum, GLint *)
STUB3(glGetTexGendv, GLenum, GLenum, GLdouble *) STUB3(glGetTexGenfv, GLenum, GLenum, GLfloat *) STUB3(glGetTexGeniv, GLenum, GLenum, GLint *)
void APIENTRY glGetTexImage(GLenum, GLint, GLenum, GLenum, GLvoid *) {}
STUB4(glGetTexLevelParameterfv, GLenum, GLint, GLenum, GLfloat *) STUB4(glGetTexLevelParameteriv, GLenum, GLint, GLenum, GLint *)
STUB3(glGetTexParameterfv, GLenum, GLenum, GLfloat *) STUB3(glGetTexParameteriv, GLenum, GLenum, GLint *)
STUB2(glHint, GLenum, GLenum) STUB1(glIndexMask, GLuint) STUB3(glIndexPointer, GLenum, GLsizei, const GLvoid *)
STUB1(glIndexd, GLdouble) STUB1(glIndexdv, const GLdouble *) STUB1(glIndexf, GLfloat) STUB1(glIndexfv, const GLfloat *)
STUB1(glIndexi, GLint) STUB1(glIndexiv, const GLint *) STUB1(glIndexs, GLshort) STUB1(glIndexsv, const GLshort *)
STUB1(glIndexub, GLubyte) STUB1(glIndexubv, const GLubyte *) STUB0(glInitNames)
void APIENTRY glInterleavedArrays(GLenum fmt, GLsizei stride, const GLvoid *ptr) {
    if (!g_curCtx || !ptr) return;
    const BYTE *p = (const BYTE *)ptr;
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    switch (fmt) {
    case GL_V2F:
        if (!stride) stride = 8;
        glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(2, GL_FLOAT, stride, p); break;
    case GL_V3F:
        if (!stride) stride = 12;
        glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(3, GL_FLOAT, stride, p); break;
    case GL_C3F_V3F:
        if (!stride) stride = 24;
        glEnableClientState(GL_COLOR_ARRAY); glColorPointer(3, GL_FLOAT, stride, p);
        glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(3, GL_FLOAT, stride, p + 12); break;
    case GL_N3F_V3F:
        if (!stride) stride = 24;
        glEnableClientState(GL_NORMAL_ARRAY); glNormalPointer(GL_FLOAT, stride, p);
        glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(3, GL_FLOAT, stride, p + 12); break;
    case GL_C4F_N3F_V3F:
        if (!stride) stride = 40;
        glEnableClientState(GL_COLOR_ARRAY); glColorPointer(4, GL_FLOAT, stride, p);
        glEnableClientState(GL_NORMAL_ARRAY); glNormalPointer(GL_FLOAT, stride, p + 16);
        glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(3, GL_FLOAT, stride, p + 28); break;
    case GL_T2F_V3F:
        if (!stride) stride = 20;
        glEnableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoordPointer(2, GL_FLOAT, stride, p);
        glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(3, GL_FLOAT, stride, p + 8); break;
    case GL_T2F_C3F_V3F:
        if (!stride) stride = 32;
        glEnableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoordPointer(2, GL_FLOAT, stride, p);
        glEnableClientState(GL_COLOR_ARRAY); glColorPointer(3, GL_FLOAT, stride, p + 8);
        glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(3, GL_FLOAT, stride, p + 20); break;
    case GL_T2F_N3F_V3F:
        if (!stride) stride = 32;
        glEnableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoordPointer(2, GL_FLOAT, stride, p);
        glEnableClientState(GL_NORMAL_ARRAY); glNormalPointer(GL_FLOAT, stride, p + 8);
        glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(3, GL_FLOAT, stride, p + 20); break;
    case GL_T2F_C4F_N3F_V3F:
        if (!stride) stride = 48;
        glEnableClientState(GL_TEXTURE_COORD_ARRAY); glTexCoordPointer(2, GL_FLOAT, stride, p);
        glEnableClientState(GL_COLOR_ARRAY); glColorPointer(4, GL_FLOAT, stride, p + 8);
        glEnableClientState(GL_NORMAL_ARRAY); glNormalPointer(GL_FLOAT, stride, p + 24);
        glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(3, GL_FLOAT, stride, p + 36); break;
    default: break;
    }
}
STUB2(glLightModelf, GLenum, GLfloat) STUB2(glLightModeli, GLenum, GLint) STUB2(glLightModeliv, GLenum, const GLint *)
STUB3(glLighti, GLenum, GLenum, GLint) STUB3(glLightiv, GLenum, GLenum, const GLint *)
STUB2(glLineStipple, GLint, GLushort) STUB1(glLineWidth, GLfloat) STUB1(glLoadName, GLuint) STUB1(glLogicOp, GLenum)
void APIENTRY glMap1d(GLenum, GLdouble, GLdouble, GLint, GLint, const GLdouble *) {}
void APIENTRY glMap1f(GLenum, GLfloat, GLfloat, GLint, GLint, const GLfloat *) {}
void APIENTRY glMap2d(GLenum, GLdouble, GLdouble, GLint, GLint, GLdouble, GLdouble, GLint, GLint, const GLdouble *) {}
void APIENTRY glMap2f(GLenum, GLfloat, GLfloat, GLint, GLint, GLfloat, GLfloat, GLint, GLint, const GLfloat *) {}
STUB3(glMapGrid1d, GLint, GLdouble, GLdouble) STUB3(glMapGrid1f, GLint, GLfloat, GLfloat)
void APIENTRY glMapGrid2d(GLint, GLdouble, GLdouble, GLint, GLdouble, GLdouble) {}
void APIENTRY glMapGrid2f(GLint, GLfloat, GLfloat, GLint, GLfloat, GLfloat) {}
STUB3(glMateriali, GLenum, GLenum, GLint) STUB3(glMaterialiv, GLenum, GLenum, const GLint *)
STUB3(glNormal3b, GLbyte, GLbyte, GLbyte) STUB1(glNormal3bv, const GLbyte *)
STUB3(glNormal3i, GLint, GLint, GLint) STUB1(glNormal3iv, const GLint *)
STUB3(glNormal3s, GLshort, GLshort, GLshort) STUB1(glNormal3sv, const GLshort *)
STUB1(glPassThrough, GLfloat)
STUB3(glPixelMapfv, GLenum, GLsizei, const GLfloat *) STUB3(glPixelMapuiv, GLenum, GLsizei, const GLuint *) STUB3(glPixelMapusv, GLenum, GLsizei, const GLushort *)
STUB2(glPixelTransferf, GLenum, GLfloat) STUB2(glPixelTransferi, GLenum, GLint) STUB2(glPixelZoom, GLfloat, GLfloat)
STUB1(glPointSize, GLfloat) STUB2(glPolygonOffset, GLfloat, GLfloat) STUB1(glPolygonStipple, const GLubyte *)
STUB0(glPopAttrib) STUB0(glPopClientAttrib) STUB0(glPopName) STUB3(glPrioritizeTextures, GLsizei, const GLuint *, const GLclampf *)
STUB1(glPushAttrib, GLbitfield) STUB1(glPushClientAttrib, GLbitfield) STUB1(glPushName, GLuint)
STUB2(glRasterPos2d, GLdouble, GLdouble) STUB1(glRasterPos2dv, const GLdouble *) STUB2(glRasterPos2f, GLfloat, GLfloat) STUB1(glRasterPos2fv, const GLfloat *)
STUB2(glRasterPos2i, GLint, GLint) STUB1(glRasterPos2iv, const GLint *) STUB2(glRasterPos2s, GLshort, GLshort) STUB1(glRasterPos2sv, const GLshort *)
STUB3(glRasterPos3d, GLdouble, GLdouble, GLdouble) STUB1(glRasterPos3dv, const GLdouble *) STUB3(glRasterPos3f, GLfloat, GLfloat, GLfloat) STUB1(glRasterPos3fv, const GLfloat *)
STUB3(glRasterPos3i, GLint, GLint, GLint) STUB1(glRasterPos3iv, const GLint *) STUB3(glRasterPos3s, GLshort, GLshort, GLshort) STUB1(glRasterPos3sv, const GLshort *)
STUB4(glRasterPos4d, GLdouble, GLdouble, GLdouble, GLdouble) STUB1(glRasterPos4dv, const GLdouble *) STUB4(glRasterPos4f, GLfloat, GLfloat, GLfloat, GLfloat) STUB1(glRasterPos4fv, const GLfloat *)
STUB4(glRasterPos4i, GLint, GLint, GLint, GLint) STUB1(glRasterPos4iv, const GLint *) STUB4(glRasterPos4s, GLshort, GLshort, GLshort, GLshort) STUB1(glRasterPos4sv, const GLshort *)
STUB1(glReadBuffer, GLenum)
STUB4(glRectd, GLdouble, GLdouble, GLdouble, GLdouble) STUB2(glRectdv, const GLdouble *, const GLdouble *) STUB2(glRectfv, const GLfloat *, const GLfloat *)
STUB4(glRecti, GLint, GLint, GLint, GLint) STUB2(glRectiv, const GLint *, const GLint *) STUB4(glRects, GLshort, GLshort, GLshort, GLshort) STUB2(glRectsv, const GLshort *, const GLshort *)
GLint APIENTRY glRenderMode(GLenum) { return 0; }
STUB2(glSelectBuffer, GLsizei, GLuint *)
STUB1(glTexCoord1d, GLdouble) STUB1(glTexCoord1dv, const GLdouble *) STUB1(glTexCoord1fv, const GLfloat *)
STUB1(glTexCoord1i, GLint) STUB1(glTexCoord1iv, const GLint *) STUB1(glTexCoord1s, GLshort) STUB1(glTexCoord1sv, const GLshort *)
STUB1(glTexCoord2iv, const GLint *) STUB2(glTexCoord2s, GLshort, GLshort) STUB1(glTexCoord2sv, const GLshort *)
STUB3(glTexCoord3d, GLdouble, GLdouble, GLdouble) STUB1(glTexCoord3dv, const GLdouble *) STUB1(glTexCoord3fv, const GLfloat *)
STUB3(glTexCoord3i, GLint, GLint, GLint) STUB1(glTexCoord3iv, const GLint *) STUB3(glTexCoord3s, GLshort, GLshort, GLshort) STUB1(glTexCoord3sv, const GLshort *)
STUB4(glTexCoord4d, GLdouble, GLdouble, GLdouble, GLdouble) STUB1(glTexCoord4dv, const GLdouble *) STUB1(glTexCoord4fv, const GLfloat *)
STUB4(glTexCoord4i, GLint, GLint, GLint, GLint) STUB1(glTexCoord4iv, const GLint *) STUB4(glTexCoord4s, GLshort, GLshort, GLshort, GLshort) STUB1(glTexCoord4sv, const GLshort *)
STUB3(glTexGend, GLenum, GLenum, GLdouble) STUB3(glTexGendv, GLenum, GLenum, const GLdouble *)
STUB3(glTexGenf, GLenum, GLenum, GLfloat) STUB3(glTexGenfv, GLenum, GLenum, const GLfloat *)
STUB3(glTexGeni, GLenum, GLenum, GLint) STUB3(glTexGeniv, GLenum, GLenum, const GLint *)
void APIENTRY glTexImage1D(GLenum, GLint, GLint, GLsizei, GLint, GLenum, GLenum, const GLvoid *) {}
void APIENTRY glTexSubImage1D(GLenum, GLint, GLint, GLsizei, GLenum, GLenum, const GLvoid *) {}

} /* extern "C" */

#ifdef VAG_GL_ICD
#include "xpgl_icd_table.h"
typedef VOID (APIENTRY *PFN_ICD_SETPROCTABLE)(const VAGGL_PROCTABLE *);

extern "C" {
BOOL APIENTRY DrvValidateVersion(ULONG ulVersion) {
    return (ulVersion <= 2) ? TRUE : FALSE;
}
BOOL APIENTRY DrvCopyContext(HGLRC src, HGLRC dst, UINT mask) {
    return wglCopyContext(src, dst, mask);
}
HGLRC APIENTRY DrvCreateContext(HDC hdc) {
    return wglCreateContext(hdc);
}
HGLRC APIENTRY DrvCreateLayerContext(HDC hdc, int plane) {
    return wglCreateLayerContext(hdc, plane);
}
BOOL APIENTRY DrvDeleteContext(HGLRC hglrc) {
    return wglDeleteContext(hglrc);
}
BOOL APIENTRY DrvDescribeLayerPlane(HDC hdc, int iPF, int plane, UINT bytes, LPLAYERPLANEDESCRIPTOR lpd) {
    return wglDescribeLayerPlane(hdc, iPF, plane, bytes, lpd);
}
int APIENTRY DrvDescribePixelFormat(HDC hdc, int iPF, UINT bytes, LPPIXELFORMATDESCRIPTOR ppfd) {
    return wglDescribePixelFormat(hdc, iPF, bytes, ppfd);
}
int APIENTRY DrvGetLayerPaletteEntries(HDC hdc, int plane, int start, int entries, COLORREF *cr) {
    return wglGetLayerPaletteEntries(hdc, plane, start, entries, cr);
}
PROC APIENTRY DrvGetProcAddress(LPCSTR name) {
    return wglGetProcAddress(name);
}
BOOL APIENTRY DrvRealizeLayerPalette(HDC hdc, int plane, BOOL realize) {
    return wglRealizeLayerPalette(hdc, plane, realize);
}
BOOL APIENTRY DrvReleaseContext(HGLRC hglrc) {
    if (g_curCtx && (HGLRC)g_curCtx == hglrc) g_curCtx = NULL;
    return TRUE;
}
const VAGGL_PROCTABLE *APIENTRY DrvSetContext(HDC hdc, HGLRC hglrc, PFN_ICD_SETPROCTABLE callback) {
    if (!wglMakeCurrent(hdc, hglrc)) return NULL;
    if (callback) callback(&g_icdProcTable);
    return &g_icdProcTable;
}
int APIENTRY DrvSetLayerPaletteEntries(HDC hdc, int plane, int start, int entries, CONST COLORREF *cr) {
    return wglSetLayerPaletteEntries(hdc, plane, start, entries, cr);
}
BOOL APIENTRY DrvSetPixelFormat(HDC hdc, int iPF) {
    return wglSetPixelFormat(hdc, iPF, NULL);
}
BOOL APIENTRY DrvShareLists(HGLRC a, HGLRC b) {
    return wglShareLists(a, b);
}
BOOL APIENTRY DrvSwapBuffers(HDC hdc) {
    return wglSwapBuffers(hdc);
}
BOOL APIENTRY DrvSwapLayerBuffers(HDC hdc, UINT planes) {
    return wglSwapLayerBuffers(hdc, planes);
}
} /* extern "C" */
#endif

BOOL APIENTRY DllMain(HMODULE hMod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
#ifndef VAG_GL_ICD
        g_hGLMod = hMod;
#endif
        g_ctxTlsIndex = TlsAlloc();
        DisableThreadLibraryCalls(hMod);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_ctxTlsIndex != TLS_OUT_OF_INDEXES) {
            TlsFree(g_ctxTlsIndex);
            g_ctxTlsIndex = TLS_OUT_OF_INDEXES;
        }
    }
    return TRUE;
}
