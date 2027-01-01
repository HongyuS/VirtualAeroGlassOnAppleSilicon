// SPDX-License-Identifier: MIT
// Local application-directory d3d9.dll for Windows XP SP3 x86.
// Translates D3D9 fixed-function & SM1/2/3 shaders via extracted WDDM-free
// Triton core (triton9/) and submits Neptune v2 D3D11 commands via xpnpt.sys.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <initguid.h>
#include <d3d9.h>
#include <d3d9types.h>
#include <d3d9caps.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>

// Optional startup diagnostics. The launcher sets an absolute log path.
static const char *adapter_trace_path()
{
    static int s_checked = 0;
    static char s_path[MAX_PATH];
    if (!s_checked) {
        DWORD length = GetEnvironmentVariableA("VAG_XPD3D9_TRACE", s_path, MAX_PATH);
        if (!length || length >= MAX_PATH) s_path[0] = '\0';
        s_checked = 1;
    }
    return s_path;
}

static void trace_adapter(const char *format, ...)
{
    const char *path = adapter_trace_path();
    if (!path[0]) return;
    FILE *file = fopen(path, "a");
    if (!file) return;
    va_list args;
    va_start(args, format);
    vfprintf(file, format, args);
    va_end(args);
    fflush(file);
    fclose(file);
}

struct FormatQueryTrace {
    DWORD adapterFormat, usage, resource, format, result, adapter, type;
};

static const char kFormatTraceLine[] =
    "CheckDeviceFormat adapter=%lu usage=0x%lx resource=%lu format=%lu -> 0x%08lx ordinal=%lu type=%lu";

class FormatTraceCache {
    struct Entry { FormatQueryTrace key; Entry *next; };
    Entry *buckets[256];
    CRITICAL_SECTION lock;
    bool seeded;

    bool Insert(const FormatQueryTrace &key) {
        const UINT bucket = (key.format ^ key.resource * 31u ^ key.usage ^ (key.usage >> 16) ^ key.type) & 255u;
        for (Entry *entry = buckets[bucket]; entry; entry = entry->next) {
            if (memcmp(&entry->key, &key, sizeof(key)) == 0) return false;
        }
        Entry *entry = (Entry *)malloc(sizeof(Entry));
        if (entry) {
            entry->key = key;
            entry->next = buckets[bucket];
            buckets[bucket] = entry;
        }
        return true;
    }
public:
    FormatTraceCache() : seeded(false) {
        memset(buckets, 0, sizeof(buckets));
        InitializeCriticalSection(&lock);
    }
    ~FormatTraceCache() {
        for (UINT i = 0; i < 256; ++i) {
            Entry *entry = buckets[i];
            while (entry) {
                Entry *next = entry->next;
                free(entry);
                entry = next;
            }
        }
        DeleteCriticalSection(&lock);
    }
    void Record(const FormatQueryTrace &key) {
        const char *path = adapter_trace_path();
        if (!path[0]) return;
        EnterCriticalSection(&lock);
        if (!seeded) {
            // A benchmark may unload and reload d3d9.dll during capability detection.
            FILE *prior = fopen(path, "r");
            if (prior) {
                char line[512];
                while (fgets(line, sizeof(line), prior)) {
                    FormatQueryTrace old;
                    if (sscanf(line, "CheckDeviceFormat adapter=%lu usage=0x%lx resource=%lu format=%lu -> 0x%lx ordinal=%lu type=%lu",
                               &old.adapterFormat, &old.usage, &old.resource, &old.format, &old.result,
                               &old.adapter, &old.type) == 7) Insert(old);
                }
                fclose(prior);
            }
            seeded = true;
        }
        if (Insert(key)) {
            FILE *out = fopen(path, "a");
            if (out) {
                fprintf(out, kFormatTraceLine, key.adapterFormat, key.usage, key.resource, key.format,
                        key.result, key.adapter, key.type);
                fputc('\n', out);
                fclose(out);
            }
        }
        LeaveCriticalSection(&lock);
    }
};

static FormatTraceCache g_formatTrace;

static void trace_limited(UINT *counter, UINT limit, const char *format, ...)
{
    if (*counter >= limit) return;
    (*counter)++;
    char buf[512];
    va_list args;
    va_start(args, format);
    _vsnprintf(buf, sizeof(buf) - 1, format, args);
    va_end(args);
    buf[sizeof(buf) - 1] = '\0';
    trace_adapter("%s", buf);
}

static const char *perf_trace_path()
{
    static char path[MAX_PATH];
    static bool checked = false;
    if (!checked) {
        const DWORD length = GetEnvironmentVariableA("VAG_XPD3D9_PERF", path, MAX_PATH);
        if (!length || length >= MAX_PATH) path[0] = '\0';
        checked = true;
    }
    return path;
}

static void trace_perf(const char *event, DWORD tick, UINT presents, UINT draws, const char *details = "")
{
    const char *path = perf_trace_path();
    if (!path[0]) return;
    FILE *file = fopen(path, "a");
    if (!file) return;
    fprintf(file, "[perf] %s tick=%lu presents=%u draws=%u%s\n", event, tick, presents, draws, details);
    fclose(file);
}

struct PerfSamples {
    UINT count;
    LONGLONG ticks, maxTicks;
};

class ScopedPerfTimer {
    PerfSamples *samples;
    LARGE_INTEGER start;
public:
    ScopedPerfTimer(PerfSamples &target, bool enabled) : samples(NULL) {
        if (enabled && QueryPerformanceCounter(&start)) samples = &target;
    }
    ~ScopedPerfTimer() { Stop(); }
    void Stop() {
        if (!samples) return;
        LARGE_INTEGER end;
        if (QueryPerformanceCounter(&end) && end.QuadPart >= start.QuadPart) {
            const LONGLONG elapsed = end.QuadPart - start.QuadPart;
            ++samples->count;
            samples->ticks += elapsed;
            if (elapsed > samples->maxTicks) samples->maxTicks = elapsed;
        }
        samples = NULL;
    }
};

static const char *g_lastApi = "init";
static UINT g_lastTexW = 0, g_lastTexH = 0, g_lastTexLvls = 0;
static DWORD g_lastTexFmt = 0, g_lastTexUsage = 0;
static HANDLE g_scanoutDevHandle = INVALID_HANDLE_VALUE;

extern "C" void xpd3d9_tr9_log(const char *fmt, ...)
{
    static UINT s_tr9Count = 0;
    if (s_tr9Count >= 64) return;
    ++s_tr9Count;
    char buf[512];
    va_list args;
    va_start(args, fmt);
    _vsnprintf(buf, sizeof(buf) - 1, fmt, args);
    va_end(args);
    buf[sizeof(buf) - 1] = '\0';
    trace_adapter("tr9: %s\n", buf);
}

static LONG WINAPI xp_crash_filter(EXCEPTION_POINTERS *ep)
{
    DWORD code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0;
    void *addr = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : NULL;
    char modName[MAX_PATH] = { 0 };
    ULONG_PTR modOff = 0;
    HMODULE hMod = NULL;
    if (addr && GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCSTR)addr, &hMod) && hMod) {
        GetModuleFileNameA(hMod, modName, MAX_PATH - 1);
        modOff = (ULONG_PTR)addr - (ULONG_PTR)hMod;
    }
    trace_adapter("CRASH code=0x%08lx addr=%p mod=%s+0x%lx lastApi=%s tex=(%ux%u lvls=%u fmt=%lu usage=0x%lx)\n",
                  code, addr, modName[0] ? modName : "unknown", (ULONG)modOff,
                  g_lastApi ? g_lastApi : "?",
                  g_lastTexW, g_lastTexH, g_lastTexLvls, g_lastTexFmt, g_lastTexUsage);
#if defined(_M_IX86)
    if (ep && ep->ContextRecord) {
        CONTEXT *ctx = ep->ContextRecord;
        trace_adapter("  regs EAX=%08lx EBX=%08lx ECX=%08lx EDX=%08lx ESI=%08lx EDI=%08lx\n",
                      ctx->Eax, ctx->Ebx, ctx->Ecx, ctx->Edx, ctx->Esi, ctx->Edi);
    }
    if (addr && !IsBadReadPtr(addr, 16)) {
        const unsigned char *ip = (const unsigned char *)addr;
        trace_adapter("  code %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
                      ip[0], ip[1], ip[2], ip[3], ip[4], ip[5], ip[6], ip[7],
                      ip[8], ip[9], ip[10], ip[11], ip[12], ip[13], ip[14], ip[15]);
    }
#endif
    /* Close the active scanout device handle so xpnpt.sys restores the XP 2D
     * desktop immediately instead of hiding the crash dialog behind a frozen frame. */
    if (g_scanoutDevHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_scanoutDevHandle);
        g_scanoutDevHandle = INVALID_HANDLE_VALUE;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

#include "triton9/tritonDDI9.h"
#include "triton9/tritonDxbc.h"
#include "xpnpt_d3d11.h"

/* Canonical linkage slot bits matching triton9/tritonDDI9_sm4.h */
#ifndef TR9_LINK_COLOR0
#define TR9_LINK_COLOR0    1u
#define TR9_LINK_COLOR1    2u
#define TR9_LINK_TEX0      3u
#define TR9_LINK_FOG_PSIZE 11u
#endif

#define XP_MAX_STREAMS      8
#define XP_PS_SAMPLERS      16u
#define XP_VS_SAMPLERS      4u
#define XP_SAMPLERS         (XP_PS_SAMPLERS + XP_VS_SAMPLERS)
#define XP_MAX_UP_VB_BYTES  262144UL
#define XP_MAX_UP_IB_BYTES  131072UL
#define XP_SHADER_CACHE_CAP 32
#define XP_FF_CACHE_CAP     128
#define XP_IL_CACHE_CAP     128
#define XP_RS_CACHE_CAP     64
#define XP_DS_CACHE_CAP     64
#define XP_BS_CACHE_CAP     64
#define XP_SAMP_CACHE_CAP   128

#ifndef D3D11_FILTER_MIN_MAG_MIP_POINT
#define D3D11_FILTER_MIN_MAG_MIP_POINT 0UL
#endif
#ifndef D3D11_FILTER_ANISOTROPIC
#define D3D11_FILTER_ANISOTROPIC 85UL
#endif
#ifndef D3D11_COMPARISON_NEVER
#define D3D11_COMPARISON_NEVER 1UL
#endif

static void set_identity(D3DMATRIX *m)
{
    memset(m, 0, sizeof(*m));
    m->m[0][0] = m->m[1][1] = m->m[2][2] = m->m[3][3] = 1.0f;
}

static ULONG decl_type_to_dxgi(BYTE t)
{
    switch (t) {
    case D3DDECLTYPE_FLOAT1:    return NPT11_DXGI_R32_FLOAT;
    case D3DDECLTYPE_FLOAT2:    return NPT11_DXGI_R32G32_FLOAT;
    case D3DDECLTYPE_FLOAT3:    return NPT11_DXGI_R32G32B32_FLOAT;
    case D3DDECLTYPE_FLOAT4:    return NPT11_DXGI_R32G32B32A32_FLOAT;
    case D3DDECLTYPE_D3DCOLOR:  return NPT11_DXGI_B8G8R8A8_UNORM;
    case D3DDECLTYPE_UBYTE4:    return NPT11_DXGI_R8G8B8A8_UINT;
    case D3DDECLTYPE_UBYTE4N:   return NPT11_DXGI_R8G8B8A8_UNORM;
    case D3DDECLTYPE_SHORT2:    return NPT11_DXGI_R16G16_SINT;
    case D3DDECLTYPE_SHORT4:    return NPT11_DXGI_R16G16B16A16_SINT;
    case D3DDECLTYPE_SHORT2N:   return NPT11_DXGI_R16G16_SNORM;
    case D3DDECLTYPE_SHORT4N:   return NPT11_DXGI_R16G16B16A16_SNORM;
    case D3DDECLTYPE_USHORT2N:  return NPT11_DXGI_R16G16_UNORM;
    case D3DDECLTYPE_USHORT4N:  return NPT11_DXGI_R16G16B16A16_UNORM;
    case D3DDECLTYPE_UDEC3:     return NPT11_DXGI_R32_UINT;
    case D3DDECLTYPE_DEC3N:     return NPT11_DXGI_R32_UINT;
    case D3DDECLTYPE_FLOAT16_2: return NPT11_DXGI_R16G16_FLOAT;
    case D3DDECLTYPE_FLOAT16_4: return NPT11_DXGI_R16G16B16A16_FLOAT;
    default:                    return NPT11_DXGI_R32G32B32A32_FLOAT;
    }
}

static UCHAR decl_type_comp_type(BYTE t)
{
    switch (t) {
    case D3DDECLTYPE_UBYTE4: return 1; /* uint -> utof */
    case D3DDECLTYPE_SHORT2:
    case D3DDECLTYPE_SHORT4: return 2; /* sint -> itof */
    case D3DDECLTYPE_UDEC3:  return 3; /* packed 10:10:10 unsigned */
    case D3DDECLTYPE_DEC3N:  return 4; /* packed 10:10:10 signed norm */
    default:                 return 0;
    }
}

static void pack_int_bool(const INT ci[16 * 4], const BOOL cb[16], INT out[20 * 4])
{
    memcpy(out, ci, 16 * 4 * sizeof(INT));
    for (UINT b = 0; b < 16; ++b)
        ((UINT *)out)[16 * 4 + b] = cb[b] ? 0xFFFFFFFFu : 0u;
}

static UINT ff_input_reg(const D3DVERTEXELEMENT9 *e)
{
    switch (e->Usage) {
    case D3DDECLUSAGE_POSITION:
    case D3DDECLUSAGE_POSITIONT: return 0u;
    case D3DDECLUSAGE_NORMAL:    return 1u;
    case D3DDECLUSAGE_COLOR:     return (e->UsageIndex == 0) ? 2u : 3u;
    case D3DDECLUSAGE_TEXCOORD:  return 4u + (e->UsageIndex & 7u);
    default:                     return 0xFFFFFFFFu;
    }
}

static ULONG map_d3d9_blend(DWORD b, BOOL isAlpha)
{
    switch (b) {
    case D3DBLEND_ZERO:            return 1;
    case D3DBLEND_ONE:             return 2;
    case D3DBLEND_SRCCOLOR:        return isAlpha ? 5 : 3;
    case D3DBLEND_INVSRCCOLOR:     return isAlpha ? 6 : 4;
    case D3DBLEND_SRCALPHA:        return 5;
    case D3DBLEND_INVSRCALPHA:     return 6;
    case D3DBLEND_DESTALPHA:       return 7;
    case D3DBLEND_INVDESTALPHA:    return 8;
    case D3DBLEND_DESTCOLOR:       return isAlpha ? 7 : 9;
    case D3DBLEND_INVDESTCOLOR:    return isAlpha ? 8 : 10;
    case D3DBLEND_SRCALPHASAT:     return 11;
    case D3DBLEND_BOTHSRCALPHA:    return 5;
    case D3DBLEND_BOTHINVSRCALPHA: return 6;
    case D3DBLEND_BLENDFACTOR:     return 14;
    case D3DBLEND_INVBLENDFACTOR:  return 15;
    default:                       return 2;
    }
}

static ULONG map_d3d9_blendop(DWORD op)
{
    switch (op) {
    case D3DBLENDOP_ADD:         return 1;
    case D3DBLENDOP_SUBTRACT:    return 2;
    case D3DBLENDOP_REVSUBTRACT: return 3;
    case D3DBLENDOP_MIN:         return 4;
    case D3DBLENDOP_MAX:         return 5;
    default:                     return 1;
    }
}

static ULONG map_d3d9_addr(DWORD a)
{
    switch (a) {
    case D3DTADDRESS_WRAP:       return 1;
    case D3DTADDRESS_MIRROR:     return 2;
    case D3DTADDRESS_CLAMP:      return 3;
    case D3DTADDRESS_BORDER:     return 4;
    case D3DTADDRESS_MIRRORONCE: return 5;
    default:                     return 1;
    }
}

static ULONG prim_vert_count(D3DPRIMITIVETYPE pt, UINT prims)
{
    switch (pt) {
    case D3DPT_POINTLIST:     return prims;
    case D3DPT_LINELIST:      return prims * 2;
    case D3DPT_LINESTRIP:     return prims + 1;
    case D3DPT_TRIANGLELIST:  return prims * 3;
    case D3DPT_TRIANGLESTRIP: return prims + 2;
    case D3DPT_TRIANGLEFAN:   return prims + 2;
    default:                  return 0;
    }
}

static ULONG map_topology(D3DPRIMITIVETYPE pt)
{
    switch (pt) {
    case D3DPT_POINTLIST:     return 1;
    case D3DPT_LINELIST:      return 2;
    case D3DPT_LINESTRIP:     return 3;
    case D3DPT_TRIANGLELIST:  return 4;
    case D3DPT_TRIANGLESTRIP: return 5;
    case D3DPT_TRIANGLEFAN:   return 4; /* expanded to TRIANGLELIST */
    default:                  return 4;
    }
}

struct XpTexFmtInfo {
    ULONG dxgi;
    UINT  bpp;       /* bytes per pixel (uncompressed) or bytes per 4x4 block (BC) */
    BOOL  isBC;
    BOOL  isOpaque;
    BOOL  needsConv; /* software convert on upload */
    UINT  convKind;  /* 1=A4R4G4B4, 2=L8, 3=A8B8G8R8, 4=R8G8B8, 5=L16->RGBA16, 6=A8L8->BGRA8 */
};

static BOOL map_tex_format(D3DFORMAT fmt, XpTexFmtInfo *out)
{
    memset(out, 0, sizeof(*out));
    switch (fmt) {
    case D3DFMT_A8R8G8B8:
        out->dxgi = NPT11_DXGI_B8G8R8A8_UNORM; out->bpp = 4; return TRUE;
    case D3DFMT_X8R8G8B8:
        out->dxgi = NPT11_DXGI_B8G8R8A8_UNORM; out->bpp = 4; out->isOpaque = TRUE; return TRUE;
    case D3DFMT_R5G6B5:
        out->dxgi = NPT11_DXGI_B5G6R5_UNORM; out->bpp = 2; out->isOpaque = TRUE; return TRUE;
    case D3DFMT_A1R5G5B5:
        out->dxgi = NPT11_DXGI_B5G5R5A1_UNORM; out->bpp = 2; return TRUE;
    case D3DFMT_X1R5G5B5:
        out->dxgi = NPT11_DXGI_B5G5R5A1_UNORM; out->bpp = 2; out->isOpaque = TRUE; return TRUE;
    case D3DFMT_A4R4G4B4:
        out->dxgi = NPT11_DXGI_B8G8R8A8_UNORM; out->bpp = 2; out->needsConv = TRUE; out->convKind = 1; return TRUE;
    case D3DFMT_L8:
        out->dxgi = NPT11_DXGI_B8G8R8A8_UNORM; out->bpp = 1; out->isOpaque = TRUE; out->needsConv = TRUE; out->convKind = 2; return TRUE;
    case D3DFMT_A8:
        out->dxgi = NPT11_DXGI_A8_UNORM; out->bpp = 1; return TRUE;
    case D3DFMT_A8L8:
        out->dxgi = NPT11_DXGI_B8G8R8A8_UNORM; out->bpp = 2; out->needsConv = TRUE; out->convKind = 6; return TRUE;
    case D3DFMT_L16:
        out->dxgi = NPT11_DXGI_R16G16B16A16_UNORM; out->bpp = 2; out->isOpaque = TRUE; out->needsConv = TRUE; out->convKind = 5; return TRUE;
    case D3DFMT_A8B8G8R8:
        out->dxgi = NPT11_DXGI_B8G8R8A8_UNORM; out->bpp = 4; out->needsConv = TRUE; out->convKind = 3; return TRUE;
    case D3DFMT_R8G8B8:
        out->dxgi = NPT11_DXGI_B8G8R8A8_UNORM; out->bpp = 3; out->isOpaque = TRUE; out->needsConv = TRUE; out->convKind = 4; return TRUE;
    case D3DFMT_G16R16:
        out->dxgi = NPT11_DXGI_R16G16_UNORM; out->bpp = 4; out->isOpaque = TRUE; return TRUE;
    case D3DFMT_A16B16G16R16:
        out->dxgi = NPT11_DXGI_R16G16B16A16_UNORM; out->bpp = 8; return TRUE;
    case D3DFMT_V8U8:
        out->dxgi = NPT11_DXGI_R8G8_SNORM; out->bpp = 2; out->isOpaque = TRUE; return TRUE;
    case D3DFMT_Q8W8V8U8:
        out->dxgi = NPT11_DXGI_R8G8B8A8_SNORM; out->bpp = 4; return TRUE;
    case D3DFMT_Q16W16V16U16:
        out->dxgi = NPT11_DXGI_R16G16B16A16_SNORM; out->bpp = 8; return TRUE;
    case D3DFMT_R16F:
        out->dxgi = NPT11_DXGI_R16_FLOAT; out->bpp = 2; out->isOpaque = TRUE; return TRUE;
    case D3DFMT_G16R16F:
        out->dxgi = NPT11_DXGI_R16G16_FLOAT; out->bpp = 4; out->isOpaque = TRUE; return TRUE;
    case D3DFMT_A16B16G16R16F:
        out->dxgi = NPT11_DXGI_R16G16B16A16_FLOAT; out->bpp = 8; return TRUE;
    case D3DFMT_R32F:
        out->dxgi = NPT11_DXGI_R32_FLOAT; out->bpp = 4; out->isOpaque = TRUE; return TRUE;
    case D3DFMT_G32R32F:
        out->dxgi = NPT11_DXGI_R32G32_FLOAT; out->bpp = 8; out->isOpaque = TRUE; return TRUE;
    case D3DFMT_A32B32G32R32F:
        out->dxgi = NPT11_DXGI_R32G32B32A32_FLOAT; out->bpp = 16; return TRUE;
    case D3DFMT_DXT1:
        out->dxgi = NPT11_DXGI_BC1_UNORM; out->bpp = 8; out->isBC = TRUE; return TRUE;
    case D3DFMT_DXT3:
        out->dxgi = NPT11_DXGI_BC2_UNORM; out->bpp = 16; out->isBC = TRUE; return TRUE;
    case D3DFMT_DXT5:
        out->dxgi = NPT11_DXGI_BC3_UNORM; out->bpp = 16; out->isBC = TRUE; return TRUE;
    default:
        return FALSE;
    }
}

static void convert_tex_row(UINT convKind, UINT w, const BYTE *s, BYTE *d)
{
    if (convKind == 1) { /* A4R4G4B4 -> BGRA8 */
        for (UINT x = 0; x < w; ++x) {
            WORD v = ((const WORD *)s)[x];
            d[x * 4 + 0] = (BYTE)(((v >> 0) & 0xF) * 17);
            d[x * 4 + 1] = (BYTE)(((v >> 4) & 0xF) * 17);
            d[x * 4 + 2] = (BYTE)(((v >> 8) & 0xF) * 17);
            d[x * 4 + 3] = (BYTE)(((v >> 12) & 0xF) * 17);
        }
    } else if (convKind == 2) { /* L8 -> BGRA8 */
        for (UINT x = 0; x < w; ++x) {
            BYTE l = s[x];
            d[x * 4 + 0] = l; d[x * 4 + 1] = l; d[x * 4 + 2] = l; d[x * 4 + 3] = 255;
        }
    } else if (convKind == 3) { /* A8B8G8R8 -> BGRA8 */
        for (UINT x = 0; x < w; ++x) {
            d[x * 4 + 0] = s[x * 4 + 2];
            d[x * 4 + 1] = s[x * 4 + 1];
            d[x * 4 + 2] = s[x * 4 + 0];
            d[x * 4 + 3] = s[x * 4 + 3];
        }
    } else if (convKind == 4) { /* R8G8B8 (BGR bytes) -> BGRA8 */
        for (UINT x = 0; x < w; ++x) {
            d[x * 4 + 0] = s[x * 3 + 0];
            d[x * 4 + 1] = s[x * 3 + 1];
            d[x * 4 + 2] = s[x * 3 + 2];
            d[x * 4 + 3] = 255;
        }
    } else if (convKind == 5) { /* L16 -> R16G16B16A16_UNORM */
        WORD *dw = (WORD *)d;
        for (UINT x = 0; x < w; ++x) {
            WORD l = ((const WORD *)s)[x];
            dw[x * 4 + 0] = l;
            dw[x * 4 + 1] = l;
            dw[x * 4 + 2] = l;
            dw[x * 4 + 3] = 0xFFFFu;
        }
    } else if (convKind == 6) { /* A8L8 -> BGRA8 */
        for (UINT x = 0; x < w; ++x) {
            BYTE l = s[x * 2 + 0];
            BYTE a = s[x * 2 + 1];
            d[x * 4 + 0] = l;
            d[x * 4 + 1] = l;
            d[x * 4 + 2] = l;
            d[x * 4 + 3] = a;
        }
    }
}

static BOOL supports_cube_format(D3DFORMAT format, DWORD usage)
{
    if (usage == D3DUSAGE_RENDERTARGET) return format == D3DFMT_R32F;
    if (usage) return FALSE;
    return format == D3DFMT_R32F || format == D3DFMT_A8R8G8B8 || format == D3DFMT_X8R8G8B8 ||
           format == D3DFMT_A16B16G16R16F || format == D3DFMT_A16B16G16R16 ||
           format == D3DFMT_DXT1 || format == D3DFMT_DXT3;
}

static UINT texture_slot(DWORD stage)
{
    if (stage < XP_PS_SAMPLERS) return stage;
    if (stage >= D3DVERTEXTEXTURESAMPLER0 && stage <= D3DVERTEXTEXTURESAMPLER3)
        return XP_PS_SAMPLERS + stage - D3DVERTEXTEXTURESAMPLER0;
    return XP_SAMPLERS;
}

static BOOL supports_vertex_texture(D3DFORMAT format)
{
    return format == D3DFMT_R32F || format == D3DFMT_A32B32G32R32F;
}

static UINT calc_mip_count(UINT w, UINT h, UINT levels)
{
    UINT maxL = 1;
    UINT cw = w, ch = h;
    while (cw > 1 || ch > 1) {
        if (cw > 1) cw >>= 1;
        if (ch > 1) ch >>= 1;
        ++maxL;
    }
    if (levels == 0) return maxL;
    return (levels < maxL) ? levels : maxL;
}

static UINT calc_vol_mip_count(UINT w, UINT h, UINT d, UINT levels)
{
    UINT maxL = 1;
    UINT cw = w, ch = h, cd = d;
    while (cw > 1 || ch > 1 || cd > 1) {
        if (cw > 1) cw >>= 1;
        if (ch > 1) ch >>= 1;
        if (cd > 1) cd >>= 1;
        ++maxL;
    }
    if (levels == 0) return maxL;
    return (levels < maxL) ? levels : maxL;
}

static BOOL arg_uses_texture(DWORD arg)
{
    return (arg & D3DTA_SELECTMASK) == D3DTA_TEXTURE;
}

static BOOL op_uses_arg0(DWORD op)
{
    return (op == D3DTOP_MULTIPLYADD || op == D3DTOP_LERP);
}

static BOOL op_uses_arg2(DWORD op)
{
    return (op != D3DTOP_DISABLE && op != D3DTOP_SELECTARG1 && op != D3DTOP_SELECTARG2);
}

static void fill_device_caps(D3DCAPS9 *c)
{
    memset(c, 0, sizeof(*c));
    c->DeviceType = D3DDEVTYPE_HAL;
    c->DevCaps = D3DDEVCAPS_HWTRANSFORMANDLIGHT | D3DDEVCAPS_HWRASTERIZATION |
                 D3DDEVCAPS_TEXTUREVIDEOMEMORY | D3DDEVCAPS_TEXTURESYSTEMMEMORY;
    c->PrimitiveMiscCaps = D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW |
                           D3DPMISCCAPS_COLORWRITEENABLE | D3DPMISCCAPS_BLENDOP |
                           D3DPMISCCAPS_SEPARATEALPHABLEND | D3DPMISCCAPS_MASKZ |
                           D3DPMISCCAPS_TSSARGTEMP;
    c->RasterCaps = D3DPRASTERCAPS_SCISSORTEST | D3DPRASTERCAPS_FOGVERTEX |
                    D3DPRASTERCAPS_FOGTABLE | D3DPRASTERCAPS_ZFOG | D3DPRASTERCAPS_ZTEST |
                    D3DPRASTERCAPS_MIPMAPLODBIAS | D3DPRASTERCAPS_ANISOTROPY;
    c->ZCmpCaps = 0xFFu;
    c->AlphaCmpCaps = 0xFFu;
    c->SrcBlendCaps = 0x3FFFu;
    c->DestBlendCaps = 0x3FFFu;
    c->ShadeCaps = D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_ALPHAGOURAUDBLEND |
                   D3DPSHADECAPS_SPECULARGOURAUDRGB | D3DPSHADECAPS_FOGGOURAUD;
    c->TextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA |
                     D3DPTEXTURECAPS_NONPOW2CONDITIONAL | D3DPTEXTURECAPS_MIPMAP |
                     D3DPTEXTURECAPS_CUBEMAP | D3DPTEXTURECAPS_CUBEMAP_POW2 |
                     D3DPTEXTURECAPS_MIPCUBEMAP | D3DPTEXTURECAPS_VOLUMEMAP |
                     D3DPTEXTURECAPS_MIPVOLUMEMAP;
    c->CubeTextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                               D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR |
                               D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR;
    c->VolumeTextureFilterCaps = c->CubeTextureFilterCaps;
    c->VertexTextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MAGFPOINT |
                                 D3DPTFILTERCAPS_MIPFPOINT;
    c->TextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                           D3DPTFILTERCAPS_MINFANISOTROPIC | D3DPTFILTERCAPS_MAGFPOINT |
                           D3DPTFILTERCAPS_MAGFLINEAR | D3DPTFILTERCAPS_MAGFANISOTROPIC |
                           D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR;
    c->TextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR |
                            D3DPTADDRESSCAPS_CLAMP | D3DPTADDRESSCAPS_BORDER |
                            D3DPTADDRESSCAPS_INDEPENDENTUV;
    c->VolumeTextureAddressCaps = c->TextureAddressCaps;
    c->TextureOpCaps = 0xFFFFFFu;
    c->MaxTextureWidth = c->MaxTextureHeight = 4096;
    c->MaxVolumeExtent = 256;
    c->MaxTextureRepeat = 8192;
    c->MaxTextureAspectRatio = 4096;
    c->MaxPointSize = 64.0f;
    c->MaxVertexW = 1e10f;
    c->NumSimultaneousRTs = 1;
    c->StencilCaps = 0x1FFu;
    c->FVFCaps = 8u | D3DFVFCAPS_PSIZE;
    c->PresentationIntervals = D3DPRESENT_INTERVAL_DEFAULT | D3DPRESENT_INTERVAL_ONE | D3DPRESENT_INTERVAL_IMMEDIATE;
    c->CursorCaps = D3DCURSORCAPS_COLOR;
    c->LineCaps = D3DLINECAPS_TEXTURE | D3DLINECAPS_ZTEST | D3DLINECAPS_BLEND |
                  D3DLINECAPS_ALPHACMP | D3DLINECAPS_FOG;
    c->DevCaps2 = D3DDEVCAPS2_STREAMOFFSET | D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES;
    c->MaxVertexBlendMatrices = 4;
    c->MaxVertexBlendMatrixIndex = 8;
    c->VertexProcessingCaps = D3DVTXPCAPS_TEXGEN | D3DVTXPCAPS_MATERIALSOURCE7 |
                              D3DVTXPCAPS_DIRECTIONALLIGHTS | D3DVTXPCAPS_POSITIONALLIGHTS |
                              D3DVTXPCAPS_LOCALVIEWER;
    c->MaxTextureBlendStages = 8;
    c->MaxSimultaneousTextures = 8;
    c->MaxAnisotropy = 16;
    c->MaxPrimitiveCount = 0xFFFFFu;
    c->MaxVertexIndex = 0xFFFFFu;
    c->MaxStreams = XP_MAX_STREAMS;
    c->MaxStreamStride = 256;
    c->MaxActiveLights = 8;
    c->MaxUserClipPlanes = 6;
    c->MaxVertexShaderConst = 256;
    c->VertexShaderVersion = D3DVS_VERSION(3, 0);
    c->PixelShaderVersion = D3DPS_VERSION(3, 0);
    c->PixelShader1xMaxValue = 8.0f;
    c->MaxVShaderInstructionsExecuted = 65535;
    c->MaxPShaderInstructionsExecuted = 65535;
    c->MaxVertexShader30InstructionSlots = 512;
    c->MaxPixelShader30InstructionSlots = 512;
    c->DeclTypes = 0x3FFu;
#ifdef D3DVS20CAPS_PREDICATION
    c->VS20Caps.Caps = D3DVS20CAPS_PREDICATION;
#endif
    c->VS20Caps.DynamicFlowControlDepth = 24;
    c->VS20Caps.NumTemps = 32;
    c->VS20Caps.StaticFlowControlDepth = 4;
#ifdef D3DPS20CAPS_ARBITRARYSWIZZLE
    c->PS20Caps.Caps = D3DPS20CAPS_ARBITRARYSWIZZLE | D3DPS20CAPS_GRADIENTINSTRUCTIONS |
                       D3DPS20CAPS_PREDICATION | D3DPS20CAPS_NODEPENDENTREADLIMIT |
                       D3DPS20CAPS_NOTEXINSTRUCTIONLIMIT;
#endif
    c->PS20Caps.DynamicFlowControlDepth = 24;
    c->PS20Caps.NumTemps = 32;
    c->PS20Caps.StaticFlowControlDepth = 4;
    c->PS20Caps.NumInstructionSlots = 512;
}

/* Report the active guest mode's nominal refresh rather than a fixed label.
 * This does not change Present timing or emulate a hardware vblank. */
static UINT xp_current_refresh_hz()
{
    DEVMODEW dm;
    memset(&dm, 0, sizeof(dm)); dm.dmSize=sizeof(dm);
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm) &&
        dm.dmDisplayFrequency>=24 && dm.dmDisplayFrequency<=240)
        return dm.dmDisplayFrequency;
    return 60;
}

class XpD3D9Device;
class XpTexture;

/* ---- IDirect3DVertexDeclaration9 ---- */
class XpVDecl : public IDirect3DVertexDeclaration9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    D3DVERTEXELEMENT9 elems[32];
    UINT count;
    BOOL hasPosT;
    UINT64 hash;

    XpVDecl(XpD3D9Device *d, const D3DVERTEXELEMENT9 *pElems);
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DVertexDeclaration9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(GetDeclaration)(D3DVERTEXELEMENT9 *pElem, UINT *pNum) {
        if (pNum) *pNum = count;
        if (pElem) memcpy(pElem, elems, count * sizeof(D3DVERTEXELEMENT9));
        return D3D_OK;
    }
};

/* ---- IDirect3DVertexShader9 ---- */
struct VsCacheEntry {
    TR9_VS_KEY key;
    ULONGLONG id;
    UINT64 sigHash;
    void *dxbc;
    SIZE_T cbDxbc;
    UINT floatRegisters;
};

class XpVS : public IDirect3DVertexShader9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    TRITON_SHADER9 sh;
    VsCacheEntry cache[XP_SHADER_CACHE_CAP];
    UINT nCache;
    UINT lastCacheIdx;

    XpVS(XpD3D9Device *d, const DWORD *pFn);
    ~XpVS();
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DVertexShader9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(GetFunction)(void *pData, UINT *pSize) {
        UINT sz = sh.cTokens * 4;
        if (pSize) *pSize = sz;
        if (pData && sh.pTokens) memcpy(pData, sh.pTokens, sz);
        return D3D_OK;
    }
};

/* ---- IDirect3DPixelShader9 ---- */
struct PsCacheEntry {
    TR9_PS_KEY key;
    ULONGLONG id;
    UINT floatRegisters;
};

class XpPS : public IDirect3DPixelShader9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    TRITON_SHADER9 sh;
    PsCacheEntry cache[XP_SHADER_CACHE_CAP];
    UINT nCache;
    UINT lastCacheIdx;

    XpPS(XpD3D9Device *d, const DWORD *pFn);
    ~XpPS();
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DPixelShader9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(GetFunction)(void *pData, UINT *pSize) {
        UINT sz = sh.cTokens * 4;
        if (pSize) *pSize = sz;
        if (pData && sh.pTokens) memcpy(pData, sh.pTokens, sz);
        return D3D_OK;
    }
};

/* ---- IDirect3DVertexBuffer9 ---- */
class XpVB : public IDirect3DVertexBuffer9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    UINT length;
    DWORD usage, fvf;
    D3DPOOL pool;
    BYTE *shadow;
    ULONGLONG id;
    BOOL dirty;
    UINT dirtyStart, dirtyEnd;
    UINT lockOff, lockLen;
    BOOL lockReadOnly;

    XpVB(XpD3D9Device *d, UINT len, DWORD u, DWORD f, D3DPOOL p);
    ~XpVB();
    BOOL FlushDirty();
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DResource9 || riid == IID_IDirect3DVertexBuffer9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) { return D3D_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) { return D3DERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) { return D3D_OK; }
    STDMETHOD_(DWORD, SetPriority)(DWORD) { return 0; }
    STDMETHOD_(DWORD, GetPriority)() { return 0; }
    STDMETHOD_(void, PreLoad)() {}
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_VERTEXBUFFER; }
    STDMETHOD(Lock)(UINT offset, UINT size, void **ppbData, DWORD flags) {
        if (!ppbData || !shadow) return D3DERR_INVALIDCALL;
        if (offset >= length) return D3DERR_INVALIDCALL;
        UINT len = (size == 0 || size > length - offset) ? (length - offset) : size;
        lockOff = offset;
        lockLen = len;
        lockReadOnly = (flags & D3DLOCK_READONLY) != 0;
        *ppbData = shadow + offset;
        return D3D_OK;
    }
    STDMETHOD(Unlock)() {
        if (!lockReadOnly && lockLen > 0) {
            UINT end = lockOff + lockLen;
            if (!dirty) {
                dirtyStart = lockOff;
                dirtyEnd = end;
                dirty = TRUE;
            } else {
                if (lockOff < dirtyStart) dirtyStart = lockOff;
                if (end > dirtyEnd) dirtyEnd = end;
            }
        }
        lockOff = 0; lockLen = 0; lockReadOnly = FALSE;
        return D3D_OK;
    }
    STDMETHOD(GetDesc)(D3DVERTEXBUFFER_DESC *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        pDesc->Format = D3DFMT_VERTEXDATA;
        pDesc->Type = D3DRTYPE_VERTEXBUFFER;
        pDesc->Usage = usage;
        pDesc->Pool = pool;
        pDesc->Size = length;
        pDesc->FVF = fvf;
        return D3D_OK;
    }
};

/* ---- IDirect3DIndexBuffer9 ---- */
class XpIB : public IDirect3DIndexBuffer9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    UINT length;
    DWORD usage;
    D3DFORMAT fmt;
    D3DPOOL pool;
    BYTE *shadow;
    ULONGLONG id;
    BOOL dirty;
    UINT dirtyStart, dirtyEnd;
    UINT lockOff, lockLen;
    BOOL lockReadOnly;

    XpIB(XpD3D9Device *d, UINT len, DWORD u, D3DFORMAT f, D3DPOOL p);
    ~XpIB();
    BOOL FlushDirty();
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DResource9 || riid == IID_IDirect3DIndexBuffer9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) { return D3D_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) { return D3DERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) { return D3D_OK; }
    STDMETHOD_(DWORD, SetPriority)(DWORD) { return 0; }
    STDMETHOD_(DWORD, GetPriority)() { return 0; }
    STDMETHOD_(void, PreLoad)() {}
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_INDEXBUFFER; }
    STDMETHOD(Lock)(UINT offset, UINT size, void **ppbData, DWORD flags) {
        if (!ppbData || !shadow || offset >= length) return D3DERR_INVALIDCALL;
        UINT len = (size == 0 || size > length - offset) ? (length - offset) : size;
        lockOff = offset;
        lockLen = len;
        lockReadOnly = (flags & D3DLOCK_READONLY) != 0;
        *ppbData = shadow + offset;
        return D3D_OK;
    }
    STDMETHOD(Unlock)() {
        if (!lockReadOnly && lockLen > 0) {
            UINT end = lockOff + lockLen;
            if (!dirty) {
                dirtyStart = lockOff;
                dirtyEnd = end;
                dirty = TRUE;
            } else {
                if (lockOff < dirtyStart) dirtyStart = lockOff;
                if (end > dirtyEnd) dirtyEnd = end;
            }
        }
        lockOff = 0; lockLen = 0; lockReadOnly = FALSE;
        return D3D_OK;
    }
    STDMETHOD(GetDesc)(D3DINDEXBUFFER_DESC *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        pDesc->Format = fmt;
        pDesc->Type = D3DRTYPE_INDEXBUFFER;
        pDesc->Usage = usage;
        pDesc->Pool = pool;
        pDesc->Size = length;
        return D3D_OK;
    }
};

/* ---- Surface base (backbuffer or texture mip) ---- */
class XpSurfaceBase : public IDirect3DSurface9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    BOOL isBackbuffer;
    XpTexture *ownerTex;
    UINT mipLevel;

    XpSurfaceBase(XpD3D9Device *d, BOOL bb, XpTexture *t, UINT lvl)
        : refs(1), dev(d), isBackbuffer(bb), ownerTex(t), mipLevel(lvl) {}
    virtual ~XpSurfaceBase() {}
    virtual ULONGLONG GetRtv() = 0;
    virtual ULONGLONG GetDsv() { return 0; }
    virtual UINT GetW() = 0;
    virtual UINT GetH() = 0;
    virtual UINT GetSubresource() const { return 0; }
    virtual BYTE *GetCpuPixels(UINT *, UINT *, UINT *, XpTexFmtInfo *) { return NULL; }
    virtual void MarkCpuDirty() {}

    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DResource9 || riid == IID_IDirect3DSurface9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) { return D3D_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) { return D3DERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) { return D3D_OK; }
    STDMETHOD_(DWORD, SetPriority)(DWORD) { return 0; }
    STDMETHOD_(DWORD, GetPriority)() { return 0; }
    STDMETHOD_(void, PreLoad)() {}
    STDMETHOD_(D3DRESOURCETYPE, GetType)() { return D3DRTYPE_SURFACE; }
    STDMETHOD(GetDC)(HDC *) {
        trace_adapter("Surface::GetDC NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD(ReleaseDC)(HDC) {
        trace_adapter("Surface::ReleaseDC NOTIMPL\n");
        return E_NOTIMPL;
    }
};

class XpBackbufSurface : public XpSurfaceBase {
public:
    XpBackbufSurface(XpD3D9Device *d) : XpSurfaceBase(d, TRUE, NULL, 0) {}
    ULONGLONG GetRtv();
    UINT GetW();
    UINT GetH();
    STDMETHOD(GetContainer)(REFIID, void **) { return E_NOINTERFACE; }
    STDMETHOD(GetDesc)(D3DSURFACE_DESC *pDesc);
    STDMETHOD(LockRect)(D3DLOCKED_RECT *pLR, const RECT *, DWORD);
    STDMETHOD(UnlockRect)() { return D3D_OK; }
};

#define XP_MAX_MIPS 16

class XpTexture : public IDirect3DTexture9, public IDirect3DCubeTexture9, public IDirect3DVolumeTexture9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    UINT width, height, depth, levels, faces;
    BOOL isVolume;
    DWORD usage;
    D3DFORMAT fmt;
    D3DPOOL pool;
    XpTexFmtInfo fi;
    ULONGLONG texId;
    ULONGLONG srvId;
    ULONGLONG rtvIds[6 * XP_MAX_MIPS];
    BYTE *mipData[6 * XP_MAX_MIPS];
    UINT mipW[XP_MAX_MIPS];
    UINT mipH[XP_MAX_MIPS];
    UINT mipD[XP_MAX_MIPS];
    UINT mipPitch[XP_MAX_MIPS];
    UINT mipSlicePitch[XP_MAX_MIPS];
    UINT mipSize[XP_MAX_MIPS];
    BOOL mipDirty[6 * XP_MAX_MIPS];
    BOOL anyDirty;
    BOOL faceLocked[6 * XP_MAX_MIPS];
    BOOL lockReadOnly[6 * XP_MAX_MIPS];

    XpTexture(XpD3D9Device *d, UINT w, UINT h, UINT lvls, DWORD u, D3DFORMAT f, D3DPOOL p,
              UINT faceCount = 1, UINT depthPx = 1, BOOL vol = FALSE);
    ~XpTexture();
    BOOL FlushDirtyMips();
    IDirect3DBaseTexture9 *BaseInterface() {
        if (isVolume) return static_cast<IDirect3DVolumeTexture9 *>(this);
        if (faces == 6) return static_cast<IDirect3DCubeTexture9 *>(this);
        return static_cast<IDirect3DTexture9 *>(this);
    }
    ULONGLONG EnsureRtv(UINT lvl, UINT face = 0);

    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DResource9 ||
            riid == IID_IDirect3DBaseTexture9 ||
            (!isVolume && faces == 1 && riid == IID_IDirect3DTexture9) ||
            (faces == 6 && riid == IID_IDirect3DCubeTexture9) ||
            (isVolume && riid == IID_IDirect3DVolumeTexture9)) {
            *ppv = BaseInterface(); AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) { return D3D_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) { return D3DERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) { return D3D_OK; }
    STDMETHOD_(DWORD, SetPriority)(DWORD) { return 0; }
    STDMETHOD_(DWORD, GetPriority)() { return 0; }
    STDMETHOD_(void, PreLoad)() { FlushDirtyMips(); }
    STDMETHOD_(D3DRESOURCETYPE, GetType)() {
        return isVolume ? D3DRTYPE_VOLUMETEXTURE
                        : (faces == 6 ? D3DRTYPE_CUBETEXTURE : D3DRTYPE_TEXTURE);
    }
    STDMETHOD_(DWORD, SetLOD)(DWORD) { return 0; }
    STDMETHOD_(DWORD, GetLOD)() { return 0; }
    STDMETHOD_(DWORD, GetLevelCount)() { return levels; }
    STDMETHOD(SetAutoGenFilterType)(D3DTEXTUREFILTERTYPE) { return D3D_OK; }
    STDMETHOD_(D3DTEXTUREFILTERTYPE, GetAutoGenFilterType)() { return D3DTEXF_LINEAR; }
    STDMETHOD_(void, GenerateMipSubLevels)() {}
    STDMETHOD(GetLevelDesc)(UINT lvl, D3DSURFACE_DESC *pDesc);
    STDMETHOD(GetSurfaceLevel)(UINT lvl, IDirect3DSurface9 **ppSurf);
    STDMETHOD(LockRect)(UINT lvl, D3DLOCKED_RECT *pLR, const RECT *, DWORD);
    STDMETHOD(UnlockRect)(UINT lvl);
    STDMETHOD(GetCubeMapSurface)(D3DCUBEMAP_FACES face, UINT lvl, IDirect3DSurface9 **surface);
    STDMETHOD(LockRect)(D3DCUBEMAP_FACES face, UINT lvl, D3DLOCKED_RECT *locked, const RECT *rect, DWORD flags);
    STDMETHOD(UnlockRect)(D3DCUBEMAP_FACES face, UINT lvl);
    STDMETHOD(AddDirtyRect)(D3DCUBEMAP_FACES face, const RECT *) {
        if (faces != 6 || (UINT)face >= faces || !levels) return D3DERR_INVALIDCALL;
        mipDirty[(UINT)face * levels] = TRUE;
        anyDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(AddDirtyRect)(const RECT *) { if (levels) { mipDirty[0] = TRUE; anyDirty = TRUE; } return D3D_OK; }
    STDMETHOD(GetLevelDesc)(UINT lvl, D3DVOLUME_DESC *pDesc);
    STDMETHOD(GetVolumeLevel)(UINT lvl, IDirect3DVolume9 **ppVol);
    STDMETHOD(LockBox)(UINT lvl, D3DLOCKED_BOX *pLB, const D3DBOX *pBox, DWORD flags);
    STDMETHOD(UnlockBox)(UINT lvl);
    STDMETHOD(AddDirtyBox)(const D3DBOX *) {
        if (isVolume && levels) { mipDirty[0] = TRUE; anyDirty = TRUE; }
        return D3D_OK;
    }
};

class XpVolume : public IDirect3DVolume9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    XpTexture *ownerTex;
    UINT mipLevel;

    XpVolume(XpD3D9Device *d, XpTexture *t, UINT lvl)
        : refs(1), dev(d), ownerTex(t), mipLevel(lvl) {
        if (ownerTex) ownerTex->AddRef();
    }
    ~XpVolume() {
        if (ownerTex) ownerTex->Release();
    }
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DVolume9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) { return D3D_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) { return D3DERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) { return D3D_OK; }
    STDMETHOD(GetContainer)(REFIID riid, void **ppv) {
        if (!ownerTex || !ppv) return E_NOINTERFACE;
        return ownerTex->QueryInterface(riid, ppv);
    }
    STDMETHOD(GetDesc)(D3DVOLUME_DESC *pDesc) {
        return ownerTex ? ownerTex->GetLevelDesc(mipLevel, pDesc) : D3DERR_INVALIDCALL;
    }
    STDMETHOD(LockBox)(D3DLOCKED_BOX *pLB, const D3DBOX *pBox, DWORD flags) {
        return ownerTex ? ownerTex->LockBox(mipLevel, pLB, pBox, flags) : D3DERR_INVALIDCALL;
    }
    STDMETHOD(UnlockBox)() {
        return ownerTex ? ownerTex->UnlockBox(mipLevel) : D3DERR_INVALIDCALL;
    }
};

class XpTexSurface : public XpSurfaceBase {
public:
    UINT face;
    XpTexSurface(XpD3D9Device *d, XpTexture *t, UINT lvl, UINT cubeFace = 0)
        : XpSurfaceBase(d, FALSE, t, lvl), face(cubeFace) {
        if (ownerTex) ownerTex->AddRef();
    }
    ~XpTexSurface() {
        if (ownerTex) ownerTex->Release();
    }
    ULONGLONG GetRtv() { return ownerTex ? ownerTex->EnsureRtv(mipLevel, face) : 0; }
    UINT GetW() { return ownerTex ? ownerTex->mipW[mipLevel] : 0; }
    UINT GetH() { return ownerTex ? ownerTex->mipH[mipLevel] : 0; }
    UINT GetSubresource() const { return face * ownerTex->levels + mipLevel; }
    BYTE *GetCpuPixels(UINT *outPitch, UINT *outW, UINT *outH, XpTexFmtInfo *outFi) {
        if (!ownerTex) return NULL;
        const UINT sub = face * ownerTex->levels + mipLevel;
        if (!ownerTex->mipData[sub]) return NULL;
        if (outPitch) *outPitch = ownerTex->mipPitch[mipLevel];
        if (outW) *outW = ownerTex->mipW[mipLevel];
        if (outH) *outH = ownerTex->mipH[mipLevel];
        if (outFi) *outFi = ownerTex->fi;
        return ownerTex->mipData[sub];
    }
    void MarkCpuDirty() {
        if (!ownerTex) return;
        const UINT sub = face * ownerTex->levels + mipLevel;
        ownerTex->mipDirty[sub] = TRUE;
        ownerTex->anyDirty = TRUE;
    }
    STDMETHOD(GetContainer)(REFIID riid, void **ppv) {
        if (!ownerTex || !ppv) return E_NOINTERFACE;
        return ownerTex->QueryInterface(riid, ppv);
    }
    STDMETHOD(GetDesc)(D3DSURFACE_DESC *pDesc) {
        return ownerTex ? ownerTex->GetLevelDesc(mipLevel, pDesc) : D3DERR_INVALIDCALL;
    }
    STDMETHOD(LockRect)(D3DLOCKED_RECT *pLR, const RECT *pR, DWORD flags) {
        if (!ownerTex) return D3DERR_INVALIDCALL;
        return ownerTex->faces == 6 ? ownerTex->LockRect((D3DCUBEMAP_FACES)face, mipLevel, pLR, pR, flags)
                                    : ownerTex->LockRect(mipLevel, pLR, pR, flags);
    }
    STDMETHOD(UnlockRect)() {
        if (!ownerTex) return D3DERR_INVALIDCALL;
        return ownerTex->faces == 6 ? ownerTex->UnlockRect((D3DCUBEMAP_FACES)face, mipLevel)
                                    : ownerTex->UnlockRect(mipLevel);
    }
};

class XpDepthSurface : public XpSurfaceBase {
public:
    UINT w, h;
    D3DFORMAT fmt;
    ULONGLONG texId, dsvId;
    BOOL ownsResources;

    XpDepthSurface(XpD3D9Device *d, UINT widthPx, UINT heightPx, D3DFORMAT f);
    XpDepthSurface(XpD3D9Device *d, UINT widthPx, UINT heightPx, D3DFORMAT f,
                   ULONGLONG existingTex, ULONGLONG existingDsv);
    ~XpDepthSurface();
    ULONGLONG GetRtv() { return 0; }
    ULONGLONG GetDsv() { return dsvId; }
    UINT GetW() { return w; }
    UINT GetH() { return h; }
    STDMETHOD(GetContainer)(REFIID, void **) { return E_NOINTERFACE; }
    STDMETHOD(GetDesc)(D3DSURFACE_DESC *pDesc);
    STDMETHOD(LockRect)(D3DLOCKED_RECT *, const RECT *, DWORD) { return D3DERR_INVALIDCALL; }
    STDMETHOD(UnlockRect)() { return D3DERR_INVALIDCALL; }
};

class XpOffscreenSurface : public XpSurfaceBase {
public:
    UINT w, h, pitch, size;
    D3DFORMAT fmt;
    D3DPOOL pool;
    XpTexFmtInfo fi;
    BYTE *pixels;

    XpOffscreenSurface(XpD3D9Device *d, UINT widthPx, UINT heightPx, D3DFORMAT f, D3DPOOL p)
        : XpSurfaceBase(d, FALSE, NULL, 0), w(widthPx), h(heightPx), pitch(0), size(0),
          fmt(f), pool(p), pixels(NULL)
    {
        memset(&fi, 0, sizeof(fi));
        if (!map_tex_format(f, &fi)) {
            fi.bpp = 4; fi.isBC = FALSE;
        }
        if (fi.isBC) {
            UINT bw = (w + 3u) / 4u;
            UINT bh = (h + 3u) / 4u;
            pitch = bw * fi.bpp;
            size = pitch * bh;
        } else {
            pitch = w * fi.bpp;
            size = pitch * h;
        }
        pixels = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 16);
    }
    ~XpOffscreenSurface() {
        if (pixels) HeapFree(GetProcessHeap(), 0, pixels);
    }
    ULONGLONG GetRtv() { return 0; }
    UINT GetW() { return w; }
    UINT GetH() { return h; }
    BYTE *GetCpuPixels(UINT *outPitch, UINT *outW, UINT *outH, XpTexFmtInfo *outFi) {
        if (!pixels) return NULL;
        if (outPitch) *outPitch = pitch;
        if (outW) *outW = w;
        if (outH) *outH = h;
        if (outFi) *outFi = fi;
        return pixels;
    }
    STDMETHOD(GetContainer)(REFIID, void **) { return E_NOINTERFACE; }
    STDMETHOD(GetDesc)(D3DSURFACE_DESC *pDesc) {
        if (!pDesc) return D3DERR_INVALIDCALL;
        memset(pDesc, 0, sizeof(*pDesc));
        pDesc->Format = fmt;
        pDesc->Type = D3DRTYPE_SURFACE;
        pDesc->Usage = 0;
        pDesc->Pool = pool;
        pDesc->Width = w;
        pDesc->Height = h;
        return D3D_OK;
    }
    STDMETHOD(LockRect)(D3DLOCKED_RECT *pLR, const RECT *pR, DWORD) {
        g_lastApi = "Offscreen::LockRect";
        if (!pLR || !pixels) return D3DERR_INVALIDCALL;
        pLR->Pitch = (INT)pitch;
        if (pR && !fi.isBC)
            pLR->pBits = pixels + pR->top * pitch + pR->left * fi.bpp;
        else
            pLR->pBits = pixels;
        return D3D_OK;
    }
    STDMETHOD(UnlockRect)() { return D3D_OK; }
};

/* ---- Minimal IDirect3DStateBlock9 ---- */
class XpStateBlock : public IDirect3DStateBlock9 {
public:
    LONG refs;
    XpD3D9Device *dev;
    D3DSTATEBLOCKTYPE type;
    UINT rs[TR9_MAX_RS];
    DWORD tss[8][36];
    DWORD sampState[16][16];
    D3DMATRIX transforms[8];
    XpVDecl *decl;
    XpVS *vs;
    XpPS *ps;

    XpStateBlock(XpD3D9Device *d, D3DSTATEBLOCKTYPE t);
    ~XpStateBlock();
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DStateBlock9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9 **ppDev);
    STDMETHOD(Capture)();
    STDMETHOD(Apply)();
};

struct FfVsCacheEntry { TR9_FF_VS_KEY key; ULONGLONG id; UINT64 sigHash; void *dxbc; SIZE_T cbDxbc; };
struct FfPsCacheEntry { TR9_FF_PS_KEY key; ULONGLONG id; };
struct IlCacheEntry   { UINT64 vdeclHash; UINT64 sigHash; ULONGLONG id; };
struct StateCacheEntry{ UINT64 hash; ULONGLONG id; };

enum { DRAW_TAIL_COUNT = 16, DRAW_TAIL_VERTICES = 6, DRAW_TAIL_BYTES = 48 };

static const D3DRENDERSTATETYPE kDrawTailStates[] = {
    D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_ALPHABLENDENABLE,
    D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP, D3DRS_ALPHATESTENABLE,
    D3DRS_ALPHAFUNC, D3DRS_ALPHAREF, D3DRS_COLORWRITEENABLE, D3DRS_STENCILENABLE,
    D3DRS_SCISSORTESTENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_SEPARATEALPHABLENDENABLE,
    D3DRS_SRCBLENDALPHA, D3DRS_DESTBLENDALPHA, D3DRS_BLENDOPALPHA
};

struct DrawTailTexture {
    ULONGLONG id, srv;
    UINT format, width, height, levels;
    DWORD usage, minFilter, magFilter, mipFilter, srgb;
};

struct DrawTailEntry {
    const char *api;
    UINT number, topology, prims, stride, count, elementCount;
    bool posT;
    ULONGLONG rtv, dsv, vs, ps;
    D3DVIEWPORT9 viewport;
    RECT scissor;
    DWORD states[sizeof(kDrawTailStates) / sizeof(kDrawTailStates[0])];
    DWORD colorOp, colorArg1, colorArg2, alphaOp, alphaArg1, alphaArg2, textureFactor;
    D3DVERTEXELEMENT9 elements[12];
    DrawTailTexture textures[XP_SAMPLERS];
    UINT vertex[DRAW_TAIL_VERTICES], bytes[DRAW_TAIL_VERTICES];
    BYTE data[DRAW_TAIL_VERTICES][DRAW_TAIL_BYTES];
};

/* D3D11 UpdateSubresource writes the entire constant buffer. Keep a few
 * packet sizes so a shader that uses a small prefix does not send 4 KB. */
static const UINT kSmallFloatCbRegisters[] = { 8, 16, 64, 128 };
enum { FLOAT_CB_FULL = sizeof(kSmallFloatCbRegisters) / sizeof(kSmallFloatCbRegisters[0]) };
struct FloatConstantBuffers {
    ULONGLONG ids[FLOAT_CB_FULL + 1];
    UINT validMask;

    FloatConstantBuffers() : validMask(0) { memset(ids, 0, sizeof(ids)); }
    void InvalidateFrom(UINT start) {
        UINT unaffected = 0;
        for (UINT i = 0; i < FLOAT_CB_FULL && kSmallFloatCbRegisters[i] <= start; ++i)
            unaffected |= 1u << i;
        validMask &= unaffected;
    }
};

/* ---- IDirect3DDevice9 ---- */
class XpD3D9Device : public IDirect3DDevice9 {
public:
    LONG refs;
    IDirect3D9 *parentD3D;
    NPT11_CLIENT npt;
    BOOL ok;
    HWND hwnd;
    UINT width, height;
    BOOL hasDepth;
    BOOL windowed;
    BOOL directScanout;
    ULONGLONG scanoutTex[2];
    ULONGLONG scanoutRtv[2];
    ULONG scanoutResId[2];
    ULONG scanoutStride[2];
    ULONG scanoutOffset[2];
    BOOL scanoutPending;
    UINT scanoutCur, scanoutPendingIdx;
    ULONGLONG rtTex, stgTex, rtv, dsTex, dsv;
    ULONGLONG upVB, upIB;
    ULONGLONG cbFFVS, cbVSMisc, cbPSMisc, cbVSIntBool, cbPSIntBool;
    FloatConstantBuffers vsFloatBuffers, psFloatBuffers;
    BYTE *lastFrame;

    TRITON_DEVICE9 ffState;
    FLOAT vsConstF[TR9_MAX_VS_CONST_F * 4];
    FLOAT psConstF[TR9_MAX_PS_CONST_F * 4];
    INT vsConstI[16 * 4];
    BOOL vsConstB[16];
    INT psConstI[16 * 4];
    BOOL psConstB[16];
    BOOL vsIntBoolDirty, psIntBoolDirty;
    DWORD tss[8][36];
    DWORD sampState[XP_SAMPLERS][16];
    RECT  scissorRect;

    XpSurfaceBase *curRT; /* NULL = backbuffer */
    XpSurfaceBase *curDS; /* NULL = no depth/stencil */
    XpTexture *textures[XP_SAMPLERS];
    XpVDecl *curDecl;
    XpVS *curVS;
    XpPS *curPS;
    XpVB *curVB[XP_MAX_STREAMS];
    UINT curVBOffset[XP_MAX_STREAMS], curVBStride[XP_MAX_STREAMS];
    XpIB *curIB;

    ULONGLONG boundRtv, boundDsv, boundRs, boundDs, boundBs, boundIl, boundVs, boundPs;
    ULONGLONG boundSrvs[16], boundSamps[16];
    UINT boundPsSlots;
    ULONGLONG boundVsSrvs[XP_VS_SAMPLERS], boundVsSamps[XP_VS_SAMPLERS];
    bool vsTexturesBound;
    ULONGLONG boundVb[XP_MAX_STREAMS];
    UINT boundVbStride[XP_MAX_STREAMS], boundVbOff[XP_MAX_STREAMS];
    ULONGLONG boundIb;
    ULONG boundIbFmt, boundTopo, boundStencilRef;
    float boundBlendFactor[4];
    NPT11_VIEWPORT boundVp;
    RECT boundScissor;
    ULONGLONG boundVsCb0, boundVsCb1, boundVsCb2;
    ULONGLONG boundPsCb0, boundPsCb1, boundPsCb2;
    FLOAT lastVsMisc[8 * 4], lastPsMisc[12 * 4], lastFfVsBuf[128 * 4];
    TR9_FF_VS_KEY lastFvk;
    BOOL validBoundState, validVsMisc, validPsMisc, validFfVsBuf, validLastFvk;
    BOOL rsDirty, dsDirty, bsDirty, ffVsConstDirty, vsMiscDirty, psMiscDirty;
    DWORD sampDirtyMask;
    BOOL lastHasActiveDsv;
    ULONGLONG cachedRsId, cachedDsId, cachedBsId, cachedSampId[XP_SAMPLERS];

    FfVsCacheEntry ffVsCache[XP_FF_CACHE_CAP];  UINT nFfVs;
    FfPsCacheEntry ffPsCache[XP_FF_CACHE_CAP];  UINT nFfPs;
    IlCacheEntry   ilCache[XP_IL_CACHE_CAP];    UINT nIl;
    StateCacheEntry rsCache[XP_RS_CACHE_CAP];   UINT nRs;
    StateCacheEntry dsCache[XP_DS_CACHE_CAP];   UINT nDs;
    StateCacheEntry bsCache[XP_BS_CACHE_CAP];   UINT nBs;
    StateCacheEntry sampCache[XP_SAMP_CACHE_CAP]; UINT nSamp;
    UINT traceVsCount, tracePsCount, tracePrepFailCount, traceNotImplCount, traceDrawFailCount, traceIntBoolCount, traceVdeclCount;
    UINT drawCount, presentCount;
    DWORD perfPresentTick;
    LARGE_INTEGER perfFrequency;
    UINT perfDrawCalls, perfFloatUploads, perfFloatUploadBytes, perfUnchangedFloats;
    PerfSamples perfDraw, perfEnqueue, perfPresent, perfFlushWait, perfFloatUpload;
    LONGLONG perfFloatRingTicks;
    bool tailEnabled, tailArmed, tailKeyDown;
    UINT tailDrawMark, tailBusyFrames, tailEntries;
    DrawTailEntry *drawTail;
    UINT64 lastIlDeclHash, lastIlSigHash;
    ULONGLONG lastIlId;

    XpD3D9Device(IDirect3D9 *parent, HWND h, const D3DPRESENT_PARAMETERS *pp);
    ~XpD3D9Device();

    void InitDefaults();
    void ResetBoundState();
    BOOL InitDirectScanout();
    void ReleaseDirectScanout();
    BOOL ReadbackBackbuffer(BOOL deferUnmap=FALSE);
    ULONGLONG GetRsState();
    ULONGLONG GetDsState(BOOL hasActiveDsv);
    ULONGLONG GetBlendState();
    ULONGLONG GetSamplerState(UINT slot);
    ULONGLONG GetInputLayout(const void *sigDxbc, SIZE_T cbSig, UINT64 sigHash, const TRITON_SHADER9 *progVS);
    BOOL PrepareDraw(bool sample);
    BOOL PrepareFloatConstants(FloatConstantBuffers &buffers, const FLOAT *data,
                               UINT used, UINT capacity, bool sample, ULONGLONG &buffer);
    BOOL BindVertexTextures(UINT mask);
    bool SampleDrawTiming();
    BOOL SubmitDraw(UINT vertices, UINT start, bool sample);
    BOOL SubmitIndexedDraw(UINT indices, UINT start, INT base, bool sample);
    BOOL WaitForScanout();
    void CaptureDrawTail(D3DPRIMITIVETYPE pt, UINT prims, UINT first, INT base,
                         const void *indices, UINT indexBytes, UINT indexSize,
                         const void *vertices = NULL, UINT vertexBytes = 0, UINT stride = 0);
    void FinishDrawTail();
    BOOL ExpandFanIndices(UINT primCount, UINT startV, BOOL is32);
    BOOL ExpandIndexedFan(const void *idxSrc, UINT startI, UINT primCount, BOOL is32);

    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3DDevice9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }

    STDMETHOD(TestCooperativeLevel)() { return D3D_OK; }
    STDMETHOD_(UINT, GetAvailableTextureMem)() {
        g_lastApi = "GetAvailableTextureMem";
        return npt.hostmem_size ? (UINT)npt.hostmem_size : (64u * 1024u * 1024u);
    }
    STDMETHOD(EvictManagedResources)() { return D3D_OK; }
    STDMETHOD(GetDirect3D)(IDirect3D9 **ppD3D) {
        g_lastApi = "GetDirect3D";
        if (!ppD3D) return D3DERR_INVALIDCALL;
        if (!parentD3D) return D3DERR_INVALIDCALL;
        *ppD3D = parentD3D;
        parentD3D->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetDeviceCaps)(D3DCAPS9 *pCaps) {
        g_lastApi = "GetDeviceCaps";
        if (!pCaps) return D3DERR_INVALIDCALL;
        fill_device_caps(pCaps);
        return D3D_OK;
    }
    STDMETHOD(GetDisplayMode)(UINT, D3DDISPLAYMODE *pMode) {
        if (!pMode) return D3DERR_INVALIDCALL;
        pMode->Width = width; pMode->Height = height; pMode->RefreshRate = xp_current_refresh_hz(); pMode->Format = D3DFMT_X8R8G8B8;
        return D3D_OK;
    }
    STDMETHOD(GetCreationParameters)(D3DDEVICE_CREATION_PARAMETERS *p) {
        if (!p) return D3DERR_INVALIDCALL;
        memset(p, 0, sizeof(*p)); p->DeviceType = D3DDEVTYPE_HAL; p->hFocusWindow = hwnd;
        return D3D_OK;
    }
    STDMETHOD(SetCursorProperties)(UINT, UINT, IDirect3DSurface9 *) { return D3D_OK; }
    STDMETHOD_(void, SetCursorPosition)(int, int, DWORD) {}
    STDMETHOD_(BOOL, ShowCursor)(BOOL) { return TRUE; }
    STDMETHOD(CreateAdditionalSwapChain)(D3DPRESENT_PARAMETERS *, IDirect3DSwapChain9 **) {
        trace_limited(&traceNotImplCount, 24, "CreateAdditionalSwapChain NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD(GetSwapChain)(UINT, IDirect3DSwapChain9 **) {
        trace_limited(&traceNotImplCount, 24, "GetSwapChain NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD_(UINT, GetNumberOfSwapChains)() { return 1; }
    STDMETHOD(Reset)(D3DPRESENT_PARAMETERS *pp) {
        trace_limited(&traceNotImplCount, 12, "Reset called (%ux%u windowed=%d)\n",
                      pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0,
                      pp ? pp->Windowed : -1);
        if (pp) {
            BOOL nextWin = pp->Windowed ? TRUE : FALSE;
            if (nextWin != windowed) {
                windowed = nextWin;
                ReleaseDirectScanout();
                InitDirectScanout();
            }
        }
        InitDefaults();
        ResetBoundState();
        return D3D_OK;
    }
    bool presentLogged, presentFailureLogged;
    STDMETHOD(Present)(const RECT *, const RECT *, HWND hDest, const RGNDATA *);
    void TracePresentedFrame();
    STDMETHOD(GetBackBuffer)(UINT, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9 **ppBB) {
        if (!ppBB) return D3DERR_INVALIDCALL;
        *ppBB = new XpBackbufSurface(this);
        return D3D_OK;
    }
    STDMETHOD(GetRasterStatus)(UINT, D3DRASTER_STATUS *p) {
        if (p) { p->InVBlank = TRUE; p->ScanLine = 0; } return D3D_OK;
    }
    STDMETHOD(SetDialogBoxMode)(BOOL) { return D3D_OK; }
    STDMETHOD_(void, SetGammaRamp)(UINT, DWORD, const D3DGAMMARAMP *) {}
    STDMETHOD_(void, GetGammaRamp)(UINT, D3DGAMMARAMP *) {}
    STDMETHOD(CreateTexture)(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt,
                             D3DPOOL pool, IDirect3DTexture9 **ppTex, HANDLE *) {
        g_lastApi = "CreateTexture";
        g_lastTexW = w; g_lastTexH = h; g_lastTexLvls = levels;
        g_lastTexFmt = (DWORD)fmt; g_lastTexUsage = usage;
        if (!ppTex) return D3DERR_INVALIDCALL;
        *ppTex = NULL;
        if (!w || !h) return D3DERR_INVALIDCALL;
        if (usage & D3DUSAGE_DEPTHSTENCIL) {
            trace_limited(&traceNotImplCount, 12, "CreateTexture NOTAVAIL depth/stencil %ux%u fmt=%u\n",
                          w, h, (unsigned)fmt);
            return D3DERR_NOTAVAILABLE;
        }
        XpTexture *t = new XpTexture(this, w, h, levels, usage, fmt, pool);
        if (!t->texId || !t->srvId) {
            trace_limited(&traceNotImplCount, 12, "CreateTexture FAIL %ux%u lvls=%u usage=0x%lx fmt=%u\n",
                          w, h, levels, usage, (unsigned)fmt);
            delete t; return D3DERR_NOTAVAILABLE;
        }
        *ppTex = t;
        return D3D_OK;
    }
    STDMETHOD(CreateVolumeTexture)(UINT w, UINT h, UINT d, UINT lvls, DWORD usage, D3DFORMAT fmt,
                                   D3DPOOL pool, IDirect3DVolumeTexture9 **ppVolTex, HANDLE *) {
        g_lastApi = "CreateVolumeTexture";
        g_lastTexW = w; g_lastTexH = h; g_lastTexLvls = lvls; g_lastTexFmt = (DWORD)fmt; g_lastTexUsage = usage;
        if (!ppVolTex) return D3DERR_INVALIDCALL;
        *ppVolTex = NULL;
        if (!w || !h || !d) return D3DERR_INVALIDCALL;
        if (usage & D3DUSAGE_DEPTHSTENCIL) return D3DERR_NOTAVAILABLE;
        XpTexFmtInfo fi;
        if (!map_tex_format(fmt, &fi)) {
            trace_limited(&traceNotImplCount, 12, "CreateVolumeTexture UNSUP %ux%ux%u lvls=%u fmt=%u\n",
                          w, h, d, lvls, (unsigned)fmt);
            return D3DERR_INVALIDCALL;
        }
        XpTexture *t = new XpTexture(this, w, h, lvls, usage, fmt, pool, 1, d, TRUE);
        if (!t->texId || !t->srvId) {
            trace_limited(&traceNotImplCount, 12, "CreateVolumeTexture FAIL %ux%ux%u lvls=%u fmt=%u\n",
                          w, h, d, lvls, (unsigned)fmt);
            delete t;
            return D3DERR_OUTOFVIDEOMEMORY;
        }
        trace_limited(&traceNotImplCount, 12, "CreateVolumeTexture OK %ux%ux%u lvls=%u fmt=%u -> dxgi=%lu\n",
                      w, h, d, t->levels, (unsigned)fmt, fi.dxgi);
        *ppVolTex = static_cast<IDirect3DVolumeTexture9 *>(t);
        return D3D_OK;
    }
    STDMETHOD(CreateCubeTexture)(UINT edge, UINT levels, DWORD usage, D3DFORMAT format,
                                  D3DPOOL pool, IDirect3DCubeTexture9 **out, HANDLE *shared) {
        g_lastApi = "CreateCubeTexture";
        if (!out) return D3DERR_INVALIDCALL;
        *out = NULL;
        if (!edge || edge > 4096 || (edge & (edge - 1)) || levels > calc_mip_count(edge, edge, 0))
            return D3DERR_INVALIDCALL;
        if (shared || (pool != D3DPOOL_MANAGED && pool != D3DPOOL_DEFAULT) ||
            ((usage & D3DUSAGE_RENDERTARGET) && pool != D3DPOOL_DEFAULT) ||
            !supports_cube_format(format, usage)) {
            trace_limited(&traceNotImplCount, 12, "CreateCubeTexture NOTAVAIL edge=%u usage=0x%lx fmt=%u\n",
                          edge, usage, (unsigned)format);
            return D3DERR_NOTAVAILABLE;
        }
        XpTexture *tex = new XpTexture(this, edge, edge, levels, usage, format, pool, 6);
        if (!tex->srvId || ((usage & D3DUSAGE_RENDERTARGET) && !tex->EnsureRtv(0))) {
            trace_limited(&traceNotImplCount, 12, "CreateCubeTexture FAIL edge=%u usage=0x%lx fmt=%u\n",
                          edge, usage, (unsigned)format);
            delete tex; return D3DERR_NOTAVAILABLE;
        }
        if (usage & D3DUSAGE_RENDERTARGET)
            trace_adapter("CreateCubeTexture OK edge=%u lvls=%u usage=0x%lx fmt=%u\n",
                          edge, tex->levels, usage, (unsigned)format);
        if ((usage & D3DUSAGE_RENDERTARGET) && perf_trace_path()[0])
            trace_perf("cube_rt", GetTickCount(), presentCount, drawCount);
        *out = static_cast<IDirect3DCubeTexture9 *>(tex);
        return D3D_OK;
    }
    STDMETHOD(CreateVertexBuffer)(UINT len, DWORD u, DWORD fvf, D3DPOOL p, IDirect3DVertexBuffer9 **ppVB, HANDLE *) {
        g_lastApi = "CreateVertexBuffer";
        if (!ppVB) return D3DERR_INVALIDCALL;
        XpVB *vb = new XpVB(this, len, u, fvf, p);
        if (!vb->id || !vb->shadow) { delete vb; return E_OUTOFMEMORY; }
        *ppVB = vb; return D3D_OK;
    }
    STDMETHOD(CreateIndexBuffer)(UINT len, DWORD u, D3DFORMAT fmt, D3DPOOL p, IDirect3DIndexBuffer9 **ppIB, HANDLE *) {
        g_lastApi = "CreateIndexBuffer";
        if (!ppIB) return D3DERR_INVALIDCALL;
        XpIB *ib = new XpIB(this, len, u, fmt, p);
        if (!ib->id || !ib->shadow) { delete ib; return E_OUTOFMEMORY; }
        *ppIB = ib; return D3D_OK;
    }
    STDMETHOD(CreateRenderTarget)(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9 **ppSurf, HANDLE *) {
        if (!ppSurf || !w || !h) return D3DERR_INVALIDCALL;
        *ppSurf = NULL;
        XpTexture *t = new XpTexture(this, w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT);
        if (!t->texId || !t->srvId || !t->EnsureRtv(0)) {
            trace_limited(&traceNotImplCount, 12, "CreateRenderTarget FAIL %ux%u fmt=%u\n", w, h, (unsigned)fmt);
            t->Release();
            return D3DERR_NOTAVAILABLE;
        }
        XpTexSurface *s = new XpTexSurface(this, t, 0);
        t->Release(); /* XpTexSurface retains its own reference */
        *ppSurf = s;
        return D3D_OK;
    }
    STDMETHOD(CreateDepthStencilSurface)(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9 **ppSurf, HANDLE *) {
        if (!ppSurf || !w || !h) return D3DERR_INVALIDCALL;
        *ppSurf = NULL;
        XpDepthSurface *s = new XpDepthSurface(this, w, h, fmt);
        if (!s->dsvId) {
            trace_limited(&traceNotImplCount, 12, "CreateDepthStencilSurface FAIL %ux%u fmt=%u\n", w, h, (unsigned)fmt);
            delete s;
            return D3DERR_NOTAVAILABLE;
        }
        *ppSurf = s;
        return D3D_OK;
    }
    STDMETHOD(UpdateSurface)(IDirect3DSurface9 *pSrc, const RECT *pSrcRect,
                             IDirect3DSurface9 *pDst, const POINT *pDstPt) {
        g_lastApi = "UpdateSurface";
        if (!pSrc || !pDst) return D3DERR_INVALIDCALL;
        XpSurfaceBase *ss = (XpSurfaceBase *)pSrc;
        XpSurfaceBase *ds = (XpSurfaceBase *)pDst;
        UINT sp = 0, sw = 0, sh = 0, dp = 0, dw = 0, dh = 0;
        XpTexFmtInfo sfi, dfi;
        BYTE *spix = ss->GetCpuPixels(&sp, &sw, &sh, &sfi);
        BYTE *dpix = ds->GetCpuPixels(&dp, &dw, &dh, &dfi);
        if (!spix || !dpix || sfi.bpp != dfi.bpp || sfi.isBC != dfi.isBC) {
            trace_limited(&traceNotImplCount, 24, "UpdateSurface FAIL/UNSUP spix=%p dpix=%p\n", spix, dpix);
            return D3DERR_INVALIDCALL;
        }
        LONG sx = pSrcRect ? pSrcRect->left : 0;
        LONG sy = pSrcRect ? pSrcRect->top : 0;
        LONG cw = pSrcRect ? (pSrcRect->right - pSrcRect->left) : (LONG)sw;
        LONG ch = pSrcRect ? (pSrcRect->bottom - pSrcRect->top) : (LONG)sh;
        LONG dx = pDstPt ? pDstPt->x : 0;
        LONG dy = pDstPt ? pDstPt->y : 0;
        if (sx < 0 || sy < 0 || dx < 0 || dy < 0 || cw <= 0 || ch <= 0) return D3DERR_INVALIDCALL;
        if ((UINT)(sx + cw) > sw) cw = (LONG)sw - sx;
        if ((UINT)(sy + ch) > sh) ch = (LONG)sh - sy;
        if ((UINT)(dx + cw) > dw) cw = (LONG)dw - dx;
        if ((UINT)(dy + ch) > dh) ch = (LONG)dh - dy;
        if (cw <= 0 || ch <= 0) return D3D_OK;
        if (sfi.isBC) {
            UINT bx = (UINT)sx / 4u, by = (UINT)sy / 4u;
            UINT dbx = (UINT)dx / 4u, dby = (UINT)dy / 4u;
            UINT nbw = ((UINT)cw + 3u) / 4u, nbh = ((UINT)ch + 3u) / 4u;
            for (UINT r = 0; r < nbh; ++r)
                memcpy(dpix + (dby + r) * dp + dbx * dfi.bpp,
                       spix + (by + r) * sp + bx * sfi.bpp, nbw * sfi.bpp);
        } else {
            for (LONG r = 0; r < ch; ++r)
                memcpy(dpix + ((UINT)dy + (UINT)r) * dp + (UINT)dx * dfi.bpp,
                       spix + ((UINT)sy + (UINT)r) * sp + (UINT)sx * sfi.bpp, (UINT)cw * sfi.bpp);
        }
        ds->MarkCpuDirty();
        return D3D_OK;
    }
    STDMETHOD(UpdateTexture)(IDirect3DBaseTexture9 *pSrc, IDirect3DBaseTexture9 *pDst) {
        g_lastApi = "UpdateTexture";
        if (!pSrc || !pDst) return D3DERR_INVALIDCALL;
        D3DRESOURCETYPE st = pSrc->GetType();
        D3DRESOURCETYPE dt = pDst->GetType();
        if (st != dt || (st != D3DRTYPE_TEXTURE && st != D3DRTYPE_CUBETEXTURE)) {
            trace_limited(&traceNotImplCount, 24, "UpdateTexture UNSUP st=%u dt=%u\n", (unsigned)st, (unsigned)dt);
            return D3DERR_INVALIDCALL;
        }
        XpTexture *s = (st == D3DRTYPE_CUBETEXTURE)
            ? static_cast<XpTexture *>(static_cast<IDirect3DCubeTexture9 *>(pSrc))
            : static_cast<XpTexture *>(static_cast<IDirect3DTexture9 *>(pSrc));
        XpTexture *d = (dt == D3DRTYPE_CUBETEXTURE)
            ? static_cast<XpTexture *>(static_cast<IDirect3DCubeTexture9 *>(pDst))
            : static_cast<XpTexture *>(static_cast<IDirect3DTexture9 *>(pDst));
        UINT faces = (s->faces < d->faces) ? s->faces : d->faces;
        UINT lvls = (s->levels < d->levels) ? s->levels : d->levels;
        for (UINT f = 0; f < faces; ++f) {
            for (UINT l = 0; l < lvls; ++l) {
                UINT sSub = f * s->levels + l;
                UINT dSub = f * d->levels + l;
                if (!s->mipData[sSub]) continue;
                if (!d->mipData[dSub]) {
                    d->mipData[dSub] = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, d->mipSize[l]);
                    if (!d->mipData[dSub]) continue;
                }
                if (s->mipW[l] == d->mipW[l] && s->mipH[l] == d->mipH[l] && s->mipSize[l] == d->mipSize[l]) {
                    memcpy(d->mipData[dSub], s->mipData[sSub], d->mipSize[l]);
                    d->mipDirty[dSub] = TRUE;
                    d->anyDirty = TRUE;
                }
            }
        }
        return D3D_OK;
    }
    STDMETHOD(GetRenderTargetData)(IDirect3DSurface9 *, IDirect3DSurface9 *) {
        trace_limited(&traceNotImplCount, 24, "GetRenderTargetData NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD(GetFrontBufferData)(UINT, IDirect3DSurface9 *) {
        trace_limited(&traceNotImplCount, 24, "GetFrontBufferData NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD(StretchRect)(IDirect3DSurface9 *src, const RECT *srcRect, IDirect3DSurface9 *dst,
                           const RECT *dstRect, D3DTEXTUREFILTERTYPE filter);
    STDMETHOD(ColorFill)(IDirect3DSurface9 *pSurf, const RECT *, D3DCOLOR color) {
        g_lastApi = "ColorFill";
        if (!pSurf) return D3DERR_INVALIDCALL;
        XpSurfaceBase *s = (XpSurfaceBase *)pSurf;
        ULONGLONG surfRtv = s->GetRtv();
        if (surfRtv) {
            float rgba[4];
            tr9_color_to_float4(color, rgba);
            npt11_clear_rtv(&npt, surfRtv, rgba);
            return D3D_OK;
        }
        UINT pitch = 0, w = 0, h = 0;
        XpTexFmtInfo fi;
        BYTE *pix = s->GetCpuPixels(&pitch, &w, &h, &fi);
        if (pix && !fi.isBC && fi.bpp == 4) {
            for (UINT y = 0; y < h; ++y) {
                DWORD *row = (DWORD *)(pix + y * pitch);
                for (UINT x = 0; x < w; ++x) row[x] = color;
            }
            s->MarkCpuDirty();
            return D3D_OK;
        }
        return D3D_OK;
    }
    STDMETHOD(CreateOffscreenPlainSurface)(UINT w, UINT h, D3DFORMAT fmt, D3DPOOL pool,
                                           IDirect3DSurface9 **ppSurf, HANDLE *) {
        g_lastApi = "CreateOffscreenPlainSurface";
        if (!ppSurf || !w || !h) return D3DERR_INVALIDCALL;
        XpOffscreenSurface *s = new XpOffscreenSurface(this, w, h, fmt, pool);
        if (!s->pixels) { delete s; return E_OUTOFMEMORY; }
        *ppSurf = s;
        return D3D_OK;
    }
    STDMETHOD(SetRenderTarget)(DWORD idx, IDirect3DSurface9 *pSurf) {
        if (idx != 0) return D3D_OK;
        XpSurfaceBase *s = (XpSurfaceBase *)pSurf;
        if (curRT) curRT->Release();
        if (!s || s->isBackbuffer) {
            curRT = NULL;
            ffState.viewport.X = 0; ffState.viewport.Y = 0;
            ffState.viewport.Width = width; ffState.viewport.Height = height;
        } else {
            curRT = s;
            curRT->AddRef();
            ffState.viewport.X = 0; ffState.viewport.Y = 0;
            ffState.viewport.Width = curRT->GetW(); ffState.viewport.Height = curRT->GetH();
        }
        ffState.viewport.MinZ = 0.0f; ffState.viewport.MaxZ = 1.0f;
        vsMiscDirty = TRUE;
        ffVsConstDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetRenderTarget)(DWORD idx, IDirect3DSurface9 **ppRT) {
        if (idx != 0 || !ppRT) return D3DERR_INVALIDCALL;
        if (curRT) { *ppRT = curRT; curRT->AddRef(); }
        else *ppRT = new XpBackbufSurface(this);
        return D3D_OK;
    }
    STDMETHOD(SetDepthStencilSurface)(IDirect3DSurface9 *pDS) {
        XpSurfaceBase *s = (XpSurfaceBase *)pDS;
        if (s) s->AddRef();
        if (curDS) curDS->Release();
        curDS = s;
        return D3D_OK;
    }
    STDMETHOD(GetDepthStencilSurface)(IDirect3DSurface9 **ppDS) {
        if (!ppDS) return D3DERR_INVALIDCALL;
        if (!curDS) { *ppDS = NULL; return D3DERR_NOTFOUND; }
        *ppDS = curDS;
        curDS->AddRef();
        return D3D_OK;
    }
    STDMETHOD(BeginScene)() { return D3D_OK; }
    STDMETHOD(EndScene)() { return D3D_OK; }
    STDMETHOD(Clear)(DWORD, const D3DRECT *, DWORD Flags, D3DCOLOR Color, float Z, DWORD Stencil);
    STDMETHOD(SetTransform)(D3DTRANSFORMSTATETYPE State, const D3DMATRIX *pM) {
        if (!pM || (UINT)State >= TR9_MAX_TRANSFORMS) return D3DERR_INVALIDCALL;
        ffState.transforms[(UINT)State] = *pM;
        ffVsConstDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetTransform)(D3DTRANSFORMSTATETYPE State, D3DMATRIX *pM) {
        if (!pM || (UINT)State >= TR9_MAX_TRANSFORMS) return D3DERR_INVALIDCALL;
        *pM = ffState.transforms[(UINT)State];
        return D3D_OK;
    }
    STDMETHOD(MultiplyTransform)(D3DTRANSFORMSTATETYPE, const D3DMATRIX *) { return D3D_OK; }
    STDMETHOD(SetViewport)(const D3DVIEWPORT9 *pVP) {
        if (!pVP) return D3DERR_INVALIDCALL;
        ffState.viewport = *pVP;
        vsMiscDirty = TRUE;
        ffVsConstDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetViewport)(D3DVIEWPORT9 *pVP) {
        if (!pVP) return D3DERR_INVALIDCALL;
        *pVP = ffState.viewport;
        return D3D_OK;
    }
    STDMETHOD(SetMaterial)(const D3DMATERIAL9 *pM) {
        if (pM) { ffState.material = *pM; ffVsConstDirty = TRUE; }
        return D3D_OK;
    }
    STDMETHOD(GetMaterial)(D3DMATERIAL9 *pM) {
        if (pM) *pM = ffState.material; return D3D_OK;
    }
    STDMETHOD(SetLight)(DWORD idx, const D3DLIGHT9 *pL) {
        if (idx >= TR9_MAX_LIGHTS || !pL) return D3DERR_INVALIDCALL;
        ffState.lights[idx].data = *pL; ffState.lights[idx].defined = TRUE;
        ffVsConstDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetLight)(DWORD idx, D3DLIGHT9 *pL) {
        if (idx >= TR9_MAX_LIGHTS || !pL) return D3DERR_INVALIDCALL;
        *pL = ffState.lights[idx].data; return D3D_OK;
    }
    STDMETHOD(LightEnable)(DWORD idx, BOOL Enable) {
        if (idx >= TR9_MAX_LIGHTS) return D3DERR_INVALIDCALL;
        ffState.lights[idx].enabled = Enable ? TRUE : FALSE;
        ffVsConstDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetLightEnable)(DWORD idx, BOOL *pEn) {
        if (idx >= TR9_MAX_LIGHTS || !pEn) return D3DERR_INVALIDCALL;
        *pEn = ffState.lights[idx].enabled; return D3D_OK;
    }
    STDMETHOD(SetClipPlane)(DWORD idx, const float *pP) {
        if (idx >= TR9_MAX_CLIP_PLANES || !pP) return D3DERR_INVALIDCALL;
        memcpy(ffState.clipPlanes[idx], pP, 16);
        ffVsConstDirty = TRUE;
        vsMiscDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetClipPlane)(DWORD idx, float *pP) {
        if (idx >= TR9_MAX_CLIP_PLANES || !pP) return D3DERR_INVALIDCALL;
        memcpy(pP, ffState.clipPlanes[idx], 16); return D3D_OK;
    }
    STDMETHOD(SetRenderState)(D3DRENDERSTATETYPE s, DWORD v) {
        if ((UINT)s < TR9_MAX_RS) {
            if (ffState.rs[(UINT)s] == v) return D3D_OK;
            ffState.rs[(UINT)s] = v;
            switch (s) {
            case D3DRS_FILLMODE:
            case D3DRS_CULLMODE:
            case D3DRS_SCISSORTESTENABLE:
                rsDirty = TRUE;
                break;
            case D3DRS_ZENABLE:
            case D3DRS_ZWRITEENABLE:
            case D3DRS_ZFUNC:
            case D3DRS_STENCILENABLE:
            case D3DRS_STENCILFAIL:
            case D3DRS_STENCILZFAIL:
            case D3DRS_STENCILPASS:
            case D3DRS_STENCILFUNC:
            case D3DRS_STENCILMASK:
            case D3DRS_STENCILWRITEMASK:
            case D3DRS_TWOSIDEDSTENCILMODE:
            case D3DRS_CCW_STENCILFAIL:
            case D3DRS_CCW_STENCILZFAIL:
            case D3DRS_CCW_STENCILPASS:
            case D3DRS_CCW_STENCILFUNC:
                dsDirty = TRUE;
                break;
            case D3DRS_ALPHABLENDENABLE:
            case D3DRS_SRCBLEND:
            case D3DRS_DESTBLEND:
            case D3DRS_BLENDOP:
            case D3DRS_SEPARATEALPHABLENDENABLE:
            case D3DRS_SRCBLENDALPHA:
            case D3DRS_DESTBLENDALPHA:
            case D3DRS_BLENDOPALPHA:
            case D3DRS_COLORWRITEENABLE:
                bsDirty = TRUE;
                break;
            case D3DRS_CLIPPLANEENABLE:
                vsMiscDirty = TRUE;
                ffVsConstDirty = TRUE;
                break;
            case D3DRS_ALPHAREF:
            case D3DRS_FOGCOLOR:
            case D3DRS_FOGSTART:
            case D3DRS_FOGEND:
            case D3DRS_FOGDENSITY:
            case D3DRS_TEXTUREFACTOR:
                psMiscDirty = TRUE;
                ffVsConstDirty = TRUE;
                break;
            default:
                ffVsConstDirty = TRUE;
                break;
            }
        }
        return D3D_OK;
    }
    STDMETHOD(GetRenderState)(D3DRENDERSTATETYPE s, DWORD *pv) {
        if (!pv || (UINT)s >= TR9_MAX_RS) return D3DERR_INVALIDCALL;
        *pv = ffState.rs[(UINT)s]; return D3D_OK;
    }
    STDMETHOD(CreateStateBlock)(D3DSTATEBLOCKTYPE t, IDirect3DStateBlock9 **ppSB) {
        if (!ppSB) return D3DERR_INVALIDCALL;
        *ppSB = new XpStateBlock(this, t);
        return D3D_OK;
    }
    STDMETHOD(BeginStateBlock)() {
        trace_limited(&traceNotImplCount, 12, "BeginStateBlock NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD(EndStateBlock)(IDirect3DStateBlock9 **) {
        trace_limited(&traceNotImplCount, 24, "EndStateBlock NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD(SetClipStatus)(const D3DCLIPSTATUS9 *) { return D3D_OK; }
    STDMETHOD(GetClipStatus)(D3DCLIPSTATUS9 *) { return D3D_OK; }
    STDMETHOD(GetTexture)(DWORD stage, IDirect3DBaseTexture9 **ppTex) {
        const UINT slot = texture_slot(stage);
        if (!ppTex || slot >= XP_SAMPLERS) return D3DERR_INVALIDCALL;
        *ppTex = textures[slot] ? textures[slot]->BaseInterface() : NULL;
        if (textures[slot]) textures[slot]->AddRef();
        return D3D_OK;
    }
    STDMETHOD(SetTexture)(DWORD stage, IDirect3DBaseTexture9 *pTex) {
        const UINT slot = texture_slot(stage);
        if (slot >= XP_SAMPLERS) return D3D_OK;
        XpTexture *next = NULL;
        if (pTex) {
            const D3DRESOURCETYPE type = pTex->GetType();
            if (type == D3DRTYPE_TEXTURE)
                next = static_cast<XpTexture *>(static_cast<IDirect3DTexture9 *>(pTex));
            else if (type == D3DRTYPE_CUBETEXTURE)
                next = static_cast<XpTexture *>(static_cast<IDirect3DCubeTexture9 *>(pTex));
            else if (type == D3DRTYPE_VOLUMETEXTURE)
                next = static_cast<XpTexture *>(static_cast<IDirect3DVolumeTexture9 *>(pTex));
            else return D3DERR_INVALIDCALL;
            if (slot >= XP_PS_SAMPLERS && (type != D3DRTYPE_TEXTURE || !supports_vertex_texture(next->fmt)))
                return D3DERR_INVALIDCALL;
            next->AddRef();
        }
        if (textures[slot]) textures[slot]->Release();
        textures[slot] = next;
        return D3D_OK;
    }
    STDMETHOD(GetTextureStageState)(DWORD s, D3DTEXTURESTAGESTATETYPE t, DWORD *pv) {
        if (!pv || s >= 8 || (UINT)t >= 36) return D3DERR_INVALIDCALL;
        *pv = tss[s][(UINT)t];
        return D3D_OK;
    }
    STDMETHOD(SetTextureStageState)(DWORD s, D3DTEXTURESTAGESTATETYPE t, DWORD v) {
        if (s < 8 && (UINT)t < 36) {
            if (tss[s][(UINT)t] != v) {
                tss[s][(UINT)t] = v;
                psMiscDirty = TRUE;
                ffVsConstDirty = TRUE;
            }
        }
        return D3D_OK;
    }
    STDMETHOD(GetSamplerState)(DWORD s, D3DSAMPLERSTATETYPE t, DWORD *pv) {
        s = texture_slot(s);
        if (!pv || s >= XP_SAMPLERS || (UINT)t >= 16) return D3DERR_INVALIDCALL;
        *pv = sampState[s][(UINT)t];
        return D3D_OK;
    }
    STDMETHOD(SetSamplerState)(DWORD s, D3DSAMPLERSTATETYPE t, DWORD v) {
        s = texture_slot(s);
        if (s < XP_SAMPLERS && (UINT)t < 16) {
            if (sampState[s][(UINT)t] != v) {
                sampState[s][(UINT)t] = v;
                sampDirtyMask |= 1u << s;
            }
        }
        return D3D_OK;
    }
    STDMETHOD(ValidateDevice)(DWORD *pPasses) { if (pPasses) *pPasses = 1; return D3D_OK; }
    STDMETHOD(SetPaletteEntries)(UINT, const PALETTEENTRY *) { return D3D_OK; }
    STDMETHOD(GetPaletteEntries)(UINT, PALETTEENTRY *) { return D3D_OK; }
    STDMETHOD(SetCurrentTexturePalette)(UINT) { return D3D_OK; }
    STDMETHOD(GetCurrentTexturePalette)(UINT *p) { if (p) *p = 0; return D3D_OK; }
    STDMETHOD(SetScissorRect)(const RECT *pR) {
        if (!pR) return D3DERR_INVALIDCALL;
        scissorRect = *pR;
        return D3D_OK;
    }
    STDMETHOD(GetScissorRect)(RECT *pR) {
        if (!pR) return D3DERR_INVALIDCALL;
        *pR = scissorRect;
        return D3D_OK;
    }
    STDMETHOD(SetSoftwareVertexProcessing)(BOOL) { return D3D_OK; }
    STDMETHOD_(BOOL, GetSoftwareVertexProcessing)() { return FALSE; }
    STDMETHOD(SetNPatchMode)(float) { return D3D_OK; }
    STDMETHOD_(float, GetNPatchMode)() { return 0.0f; }
    STDMETHOD(DrawPrimitive)(D3DPRIMITIVETYPE pt, UINT startV, UINT primCount);
    STDMETHOD(DrawIndexedPrimitive)(D3DPRIMITIVETYPE pt, INT baseV, UINT minV, UINT numV, UINT startI, UINT primCount);
    STDMETHOD(DrawPrimitiveUP)(D3DPRIMITIVETYPE pt, UINT primCount, const void *pVerts, UINT stride);
    STDMETHOD(DrawIndexedPrimitiveUP)(D3DPRIMITIVETYPE pt, UINT minV, UINT numV, UINT primCount,
                                      const void *pIdx, D3DFORMAT idxFmt, const void *pVerts, UINT stride);
    STDMETHOD(ProcessVertices)(UINT, UINT, UINT, IDirect3DVertexBuffer9 *, IDirect3DVertexDeclaration9 *, DWORD) {
        trace_limited(&traceNotImplCount, 24, "ProcessVertices NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD(CreateVertexDeclaration)(const D3DVERTEXELEMENT9 *pElems, IDirect3DVertexDeclaration9 **ppDecl) {
        g_lastApi = "CreateVertexDeclaration";
        if (!ppDecl || !pElems) return D3DERR_INVALIDCALL;
        XpVDecl *d = new XpVDecl(this, pElems);
        BOOL hasNonFloat = FALSE;
        for (UINT i = 0; i < d->count; ++i) {
            if (d->elems[i].Type > D3DDECLTYPE_FLOAT4) { hasNonFloat = TRUE; break; }
        }
        if ((d->count >= 5 || hasNonFloat) && traceVdeclCount < 16) {
            ++traceVdeclCount;
            trace_adapter("VDecl #%u count=%u:\n", traceVdeclCount, d->count);
            for (UINT i = 0; i < d->count; ++i) {
                const D3DVERTEXELEMENT9 *e = &d->elems[i];
                trace_adapter("  [%u] st=%u off=%u type=%u usage=%u idx=%u\n",
                              i, (unsigned)e->Stream, (unsigned)e->Offset,
                              (unsigned)e->Type, (unsigned)e->Usage, (unsigned)e->UsageIndex);
            }
        }
        *ppDecl = d;
        return D3D_OK;
    }
    STDMETHOD(SetVertexDeclaration)(IDirect3DVertexDeclaration9 *pDecl) {
        if (curDecl) curDecl->Release();
        curDecl = (XpVDecl *)pDecl;
        if (curDecl) curDecl->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetVertexDeclaration)(IDirect3DVertexDeclaration9 **ppDecl) {
        if (!ppDecl) return D3DERR_INVALIDCALL;
        *ppDecl = curDecl; if (curDecl) curDecl->AddRef(); return D3D_OK;
    }
    STDMETHOD(SetFVF)(DWORD fvf);
    STDMETHOD(GetFVF)(DWORD *pFvf) { if (pFvf) *pFvf = 0; return D3D_OK; }
    STDMETHOD(CreateVertexShader)(const DWORD *pFn, IDirect3DVertexShader9 **ppVS) {
        g_lastApi = "CreateVertexShader";
        if (!ppVS || !pFn) return D3DERR_INVALIDCALL;
        XpVS *vs = new XpVS(this, pFn);
        if (!vs->sh.pTokens) { delete vs; return D3DERR_INVALIDCALL; }
        trace_limited(&traceVsCount, 12, "CreateVS v%u.%u inMask=0x%x tokens=%u\n",
                      vs->sh.verMajor, vs->sh.verMinor, vs->sh.inMask, vs->sh.cTokens);
        *ppVS = vs; return D3D_OK;
    }
    STDMETHOD(SetVertexShader)(IDirect3DVertexShader9 *pVS) {
        if (curVS) curVS->Release();
        curVS = (XpVS *)pVS;
        if (curVS) curVS->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetVertexShader)(IDirect3DVertexShader9 **ppVS) {
        if (!ppVS) return D3DERR_INVALIDCALL;
        *ppVS = curVS; if (curVS) curVS->AddRef(); return D3D_OK;
    }
    STDMETHOD(SetVertexShaderConstantF)(UINT start, const float *pData, UINT vec4Count) {
        if (!pData || start > TR9_MAX_VS_CONST_F || vec4Count > TR9_MAX_VS_CONST_F - start)
            return D3DERR_INVALIDCALL;
        if (!vec4Count) return D3D_OK;
        const UINT bytes = vec4Count * 16;
        FLOAT *dest = &vsConstF[start * 4];
        if (memcmp(dest, pData, bytes) == 0) {
            if (perfFrequency.QuadPart) ++perfUnchangedFloats;
            return D3D_OK;
        }
        memcpy(dest, pData, bytes);
        vsFloatBuffers.InvalidateFrom(start);
        return D3D_OK;
    }
    STDMETHOD(GetVertexShaderConstantF)(UINT start, float *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > TR9_MAX_VS_CONST_F) return D3DERR_INVALIDCALL;
        memcpy(pData, &vsConstF[start * 4], vec4Count * 16);
        return D3D_OK;
    }
    STDMETHOD(SetVertexShaderConstantI)(UINT start, const int *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > 16u) return D3DERR_INVALIDCALL;
        if (vec4Count == 0) return D3D_OK;
        trace_limited(&traceIntBoolCount, 4, "SetVertexShaderConstantI start=%u count=%u v0=%d\n",
                      start, vec4Count, pData[0]);
        memcpy(&vsConstI[start * 4], pData, vec4Count * 16);
        vsIntBoolDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetVertexShaderConstantI)(UINT start, int *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > 16u) return D3DERR_INVALIDCALL;
        memcpy(pData, &vsConstI[start * 4], vec4Count * 16);
        return D3D_OK;
    }
    STDMETHOD(SetVertexShaderConstantB)(UINT start, const BOOL *pData, UINT boolCount) {
        if (!pData || start + boolCount > 16u) return D3DERR_INVALIDCALL;
        if (boolCount == 0) return D3D_OK;
        trace_limited(&traceIntBoolCount, 4, "SetVertexShaderConstantB start=%u count=%u b0=%d\n",
                      start, boolCount, pData[0] ? 1 : 0);
        memcpy(&vsConstB[start], pData, boolCount * sizeof(BOOL));
        vsIntBoolDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetVertexShaderConstantB)(UINT start, BOOL *pData, UINT boolCount) {
        if (!pData || start + boolCount > 16u) return D3DERR_INVALIDCALL;
        memcpy(pData, &vsConstB[start], boolCount * sizeof(BOOL));
        return D3D_OK;
    }
    STDMETHOD(SetStreamSource)(UINT slot, IDirect3DVertexBuffer9 *pVB, UINT off, UINT stride) {
        if (slot >= XP_MAX_STREAMS) return D3DERR_INVALIDCALL;
        if (curVB[slot]) curVB[slot]->Release();
        curVB[slot] = (XpVB *)pVB;
        if (curVB[slot]) curVB[slot]->AddRef();
        curVBOffset[slot] = off; curVBStride[slot] = stride;
        return D3D_OK;
    }
    STDMETHOD(GetStreamSource)(UINT slot, IDirect3DVertexBuffer9 **ppVB, UINT *pOff, UINT *pStride) {
        if (slot >= XP_MAX_STREAMS || !ppVB) return D3DERR_INVALIDCALL;
        *ppVB = curVB[slot]; if (curVB[slot]) curVB[slot]->AddRef();
        if (pOff) *pOff = curVBOffset[slot];
        if (pStride) *pStride = curVBStride[slot];
        return D3D_OK;
    }
    STDMETHOD(SetStreamSourceFreq)(UINT, UINT) { return D3D_OK; }
    STDMETHOD(GetStreamSourceFreq)(UINT, UINT *p) { if (p) *p = 1; return D3D_OK; }
    STDMETHOD(SetIndices)(IDirect3DIndexBuffer9 *pIB) {
        if (curIB) curIB->Release();
        curIB = (XpIB *)pIB;
        if (curIB) curIB->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetIndices)(IDirect3DIndexBuffer9 **ppIB) {
        if (!ppIB) return D3DERR_INVALIDCALL;
        *ppIB = curIB; if (curIB) curIB->AddRef(); return D3D_OK;
    }
    STDMETHOD(CreatePixelShader)(const DWORD *pFn, IDirect3DPixelShader9 **ppPS) {
        g_lastApi = "CreatePixelShader";
        if (!ppPS || !pFn) return D3DERR_INVALIDCALL;
        XpPS *ps = new XpPS(this, pFn);
        if (!ps->sh.pTokens) { delete ps; return D3DERR_INVALIDCALL; }
        trace_limited(&tracePsCount, 12, "CreatePS v%u.%u psInMask=0x%x texMask=0x%x tokens=%u\n",
                      ps->sh.verMajor, ps->sh.verMinor, ps->sh.psInLinkMask,
                      ps->sh.usesTexMask, ps->sh.cTokens);
        *ppPS = ps; return D3D_OK;
    }
    STDMETHOD(SetPixelShader)(IDirect3DPixelShader9 *pPS) {
        if (curPS) curPS->Release();
        curPS = (XpPS *)pPS;
        if (curPS) curPS->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetPixelShader)(IDirect3DPixelShader9 **ppPS) {
        if (!ppPS) return D3DERR_INVALIDCALL;
        *ppPS = curPS; if (curPS) curPS->AddRef(); return D3D_OK;
    }
    STDMETHOD(SetPixelShaderConstantF)(UINT start, const float *pData, UINT vec4Count) {
        if (!pData || start > TR9_MAX_PS_CONST_F || vec4Count > TR9_MAX_PS_CONST_F - start)
            return D3DERR_INVALIDCALL;
        if (!vec4Count) return D3D_OK;
        const UINT bytes = vec4Count * 16;
        FLOAT *dest = &psConstF[start * 4];
        if (memcmp(dest, pData, bytes) == 0) {
            if (perfFrequency.QuadPart) ++perfUnchangedFloats;
            return D3D_OK;
        }
        memcpy(dest, pData, bytes);
        psFloatBuffers.InvalidateFrom(start);
        return D3D_OK;
    }
    STDMETHOD(GetPixelShaderConstantF)(UINT start, float *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > TR9_MAX_PS_CONST_F) return D3DERR_INVALIDCALL;
        memcpy(pData, &psConstF[start * 4], vec4Count * 16);
        return D3D_OK;
    }
    STDMETHOD(SetPixelShaderConstantI)(UINT start, const int *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > 16u) return D3DERR_INVALIDCALL;
        if (vec4Count == 0) return D3D_OK;
        trace_limited(&traceIntBoolCount, 4, "SetPixelShaderConstantI start=%u count=%u v0=%d\n",
                      start, vec4Count, pData[0]);
        memcpy(&psConstI[start * 4], pData, vec4Count * 16);
        psIntBoolDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetPixelShaderConstantI)(UINT start, int *pData, UINT vec4Count) {
        if (!pData || start + vec4Count > 16u) return D3DERR_INVALIDCALL;
        memcpy(pData, &psConstI[start * 4], vec4Count * 16);
        return D3D_OK;
    }
    STDMETHOD(SetPixelShaderConstantB)(UINT start, const BOOL *pData, UINT boolCount) {
        if (!pData || start + boolCount > 16u) return D3DERR_INVALIDCALL;
        if (boolCount == 0) return D3D_OK;
        trace_limited(&traceIntBoolCount, 4, "SetPixelShaderConstantB start=%u count=%u b0=%d\n",
                      start, boolCount, pData[0] ? 1 : 0);
        memcpy(&psConstB[start], pData, boolCount * sizeof(BOOL));
        psIntBoolDirty = TRUE;
        return D3D_OK;
    }
    STDMETHOD(GetPixelShaderConstantB)(UINT start, BOOL *pData, UINT boolCount) {
        if (!pData || start + boolCount > 16u) return D3DERR_INVALIDCALL;
        memcpy(pData, &psConstB[start], boolCount * sizeof(BOOL));
        return D3D_OK;
    }
    STDMETHOD(DrawRectPatch)(UINT, const float *, const D3DRECTPATCH_INFO *) {
        trace_limited(&traceNotImplCount, 24, "DrawRectPatch NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD(DrawTriPatch)(UINT, const float *, const D3DTRIPATCH_INFO *) {
        trace_limited(&traceNotImplCount, 24, "DrawTriPatch NOTIMPL\n");
        return E_NOTIMPL;
    }
    STDMETHOD(DeletePatch)(UINT) { return D3D_OK; }
    STDMETHOD(CreateQuery)(D3DQUERYTYPE type, IDirect3DQuery9 **) {
        trace_limited(&traceNotImplCount, 12, "CreateQuery NOTIMPL type=%u\n", (unsigned)type);
        return E_NOTIMPL;
    }
};

/* ---- Out-of-line method implementations ---- */
XpVDecl::XpVDecl(XpD3D9Device *d, const D3DVERTEXELEMENT9 *pElems) : refs(1), dev(d), count(0), hasPosT(FALSE) {
    while (count < 31 && pElems[count].Stream != 0xFF) {
        elems[count] = pElems[count];
        if (elems[count].Usage == D3DDECLUSAGE_POSITIONT) hasPosT = TRUE;
        ++count;
    }
    hash = tr9_fnv1a(elems, count * sizeof(D3DVERTEXELEMENT9));
}
STDMETHODIMP XpVDecl::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

XpVS::XpVS(XpD3D9Device *d, const DWORD *pFn) : refs(1), dev(d), nCache(0), lastCacheIdx(0) {
    memset(&sh, 0, sizeof(sh));
    memset(cache, 0, sizeof(cache));
    tr9_shader_parse(&sh, (const UINT *)pFn, 0);
}
XpVS::~XpVS() {
    for (UINT i = 0; i < nCache; ++i) {
        if (cache[i].id) npt11_release(&dev->npt, cache[i].id);
        if (cache[i].dxbc) HeapFree(GetProcessHeap(), 0, cache[i].dxbc);
    }
    tr9_shader_free(&sh);
}
STDMETHODIMP XpVS::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

XpPS::XpPS(XpD3D9Device *d, const DWORD *pFn) : refs(1), dev(d), nCache(0), lastCacheIdx(0) {
    memset(&sh, 0, sizeof(sh));
    memset(cache, 0, sizeof(cache));
    tr9_shader_parse(&sh, (const UINT *)pFn, 0);
}
XpPS::~XpPS() {
    for (UINT i = 0; i < nCache; ++i) {
        if (cache[i].id) npt11_release(&dev->npt, cache[i].id);
    }
    tr9_shader_free(&sh);
}
STDMETHODIMP XpPS::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

XpVB::XpVB(XpD3D9Device *d, UINT len, DWORD u, DWORD f, D3DPOOL p)
    : refs(1), dev(d), length(len), usage(u), fvf(f), pool(p), shadow(NULL), id(0),
      dirty(FALSE), dirtyStart(0), dirtyEnd(0), lockOff(0), lockLen(0), lockReadOnly(FALSE) {
    shadow = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, len ? len : 16);
    if (!shadow) return;
    npt11_create_buffer(&dev->npt, (len + 15u) & ~15u, NPT11_USAGE_DEFAULT, NPT11_BIND_VERTEX_BUFFER, 0, &id);
}
XpVB::~XpVB() {
    if (id) npt11_release(&dev->npt, id);
    if (shadow) HeapFree(GetProcessHeap(), 0, shadow);
}
BOOL XpVB::FlushDirty() {
    if (!dirty) return TRUE;
    if (dirtyEnd <= dirtyStart || dirtyEnd > length) {
        dirty = FALSE; dirtyStart = dirtyEnd = 0; return TRUE;
    }
    if (!npt11_update_buffer_range(&dev->npt, id, dirtyStart, shadow + dirtyStart, dirtyEnd - dirtyStart))
        return FALSE;
    dirty = FALSE; dirtyStart = dirtyEnd = 0;
    return TRUE;
}
STDMETHODIMP XpVB::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

XpIB::XpIB(XpD3D9Device *d, UINT len, DWORD u, D3DFORMAT f, D3DPOOL p)
    : refs(1), dev(d), length(len), usage(u), fmt(f), pool(p), shadow(NULL), id(0),
      dirty(FALSE), dirtyStart(0), dirtyEnd(0), lockOff(0), lockLen(0), lockReadOnly(FALSE) {
    shadow = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, len ? len : 16);
    if (!shadow) return;
    npt11_create_buffer(&dev->npt, (len + 15u) & ~15u, NPT11_USAGE_DEFAULT, NPT11_BIND_INDEX_BUFFER, 0, &id);
}
XpIB::~XpIB() {
    if (id) npt11_release(&dev->npt, id);
    if (shadow) HeapFree(GetProcessHeap(), 0, shadow);
}
BOOL XpIB::FlushDirty() {
    if (!dirty) return TRUE;
    if (dirtyEnd <= dirtyStart || dirtyEnd > length) {
        dirty = FALSE; dirtyStart = dirtyEnd = 0; return TRUE;
    }
    if (!npt11_update_buffer_range(&dev->npt, id, dirtyStart, shadow + dirtyStart, dirtyEnd - dirtyStart))
        return FALSE;
    dirty = FALSE; dirtyStart = dirtyEnd = 0;
    return TRUE;
}
STDMETHODIMP XpIB::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

STDMETHODIMP XpSurfaceBase::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }
ULONGLONG XpBackbufSurface::GetRtv() { return dev->rtv; }
UINT XpBackbufSurface::GetW() { return dev->width; }
UINT XpBackbufSurface::GetH() { return dev->height; }

STDMETHODIMP XpBackbufSurface::GetDesc(D3DSURFACE_DESC *pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    memset(pDesc, 0, sizeof(*pDesc));
    pDesc->Format = D3DFMT_A8R8G8B8;
    pDesc->Type = D3DRTYPE_SURFACE;
    pDesc->Usage = D3DUSAGE_RENDERTARGET;
    pDesc->Pool = D3DPOOL_DEFAULT;
    pDesc->Width = dev->width;
    pDesc->Height = dev->height;
    return D3D_OK;
}
STDMETHODIMP XpBackbufSurface::LockRect(D3DLOCKED_RECT *pLR, const RECT *, DWORD) {
    if (!pLR) return D3DERR_INVALIDCALL;
    if (!dev->ReadbackBackbuffer()) return D3DERR_DEVICELOST;
    pLR->Pitch = (INT)(dev->width * 4);
    pLR->pBits = dev->lastFrame;
    return D3D_OK;
}

static bool valid_copy_rect(const RECT &rect, UINT width, UINT height)
{
    return rect.left >= 0 && rect.top >= 0 && rect.right > rect.left && rect.bottom > rect.top &&
           (UINT)rect.right <= width && (UINT)rect.bottom <= height;
}

STDMETHODIMP XpD3D9Device::StretchRect(IDirect3DSurface9 *src, const RECT *srcRect,
                                      IDirect3DSurface9 *dst, const RECT *dstRect,
                                      D3DTEXTUREFILTERTYPE filter)
{
    g_lastApi = "StretchRect";
    if (!src || !dst || src == dst || (filter != D3DTEXF_NONE && filter != D3DTEXF_POINT &&
                                      filter != D3DTEXF_LINEAR)) return D3DERR_INVALIDCALL;

    XpSurfaceBase *source = static_cast<XpSurfaceBase *>(src);
    XpSurfaceBase *target = static_cast<XpSurfaceBase *>(dst);
    if (source->dev != this || target->dev != this) return D3DERR_INVALIDCALL;
    D3DSURFACE_DESC from, to;
    if (FAILED(src->GetDesc(&from)) || FAILED(dst->GetDesc(&to))) return D3DERR_INVALIDCALL;
    g_lastApi = "StretchRect";

    RECT crop, area;
    if (srcRect) crop = *srcRect;
    else SetRect(&crop, 0, 0, from.Width, from.Height);
    if (dstRect) area = *dstRect;
    else SetRect(&area, 0, 0, to.Width, to.Height);
    if (!valid_copy_rect(crop, from.Width, from.Height) || !valid_copy_rect(area, to.Width, to.Height))
        return D3DERR_INVALIDCALL;

    XpTexFmtInfo format;
    if (from.Format != to.Format || !map_tex_format(from.Format, &format) || format.isBC ||
        from.MultiSampleType != D3DMULTISAMPLE_NONE || to.MultiSampleType != D3DMULTISAMPLE_NONE ||
        from.Pool != D3DPOOL_DEFAULT || to.Pool != D3DPOOL_DEFAULT ||
        !(to.Usage & D3DUSAGE_RENDERTARGET) ||
        crop.right - crop.left != area.right - area.left || crop.bottom - crop.top != area.bottom - area.top) {
        trace_limited(&traceNotImplCount, 24,
                      "StretchRect NOTAVAIL src=%ldx%ld fmt=%u pool=%u dst=%ldx%ld fmt=%u pool=%u filter=%u\n",
                      crop.right - crop.left, crop.bottom - crop.top, (unsigned)from.Format, (unsigned)from.Pool,
                      area.right - area.left, area.bottom - area.top, (unsigned)to.Format, (unsigned)to.Pool,
                      (unsigned)filter);
        return D3DERR_NOTAVAILABLE;
    }

    XpTexture *srcTex = source->ownerTex;
    XpTexture *dstTex = target->ownerTex;
    const ULONGLONG srcId = source->isBackbuffer ? rtTex : (srcTex ? srcTex->texId : 0);
    const ULONGLONG dstId = target->isBackbuffer ? rtTex : (dstTex ? dstTex->texId : 0);
    const UINT srcSub = source->GetSubresource();
    const UINT dstSub = target->GetSubresource();
    if (!dstId || (srcId == dstId && srcSub == dstSub)) return D3DERR_INVALIDCALL;

    const bool wholeSrc = !crop.left && !crop.top && (UINT)crop.right == from.Width && (UINT)crop.bottom == from.Height;
    const bool wholeDst = !area.left && !area.top && (UINT)area.right == to.Width && (UINT)area.bottom == to.Height;
    BOOL copied;
    if (srcId) {
        if (srcTex && !srcTex->FlushDirtyMips()) return D3DERR_INVALIDCALL;
        const bool wholeResource = wholeSrc && wholeDst &&
            (!srcTex || (srcTex->faces == 1 && srcTex->levels == 1)) &&
            (!dstTex || (dstTex->faces == 1 && dstTex->levels == 1));
        copied = wholeResource ? npt11_copy_resource(&npt, dstId, srcId) :
            npt11_copy_tex2d_region(&npt, dstId, dstSub, area.left, area.top, srcId, srcSub, &crop);
    } else {
        if (!wholeSrc || !wholeDst || format.needsConv) return D3DERR_NOTAVAILABLE;
        UINT pitch = 0;
        const BYTE *pixels = source->GetCpuPixels(&pitch, NULL, NULL, NULL);
        if (!pixels) return D3DERR_NOTAVAILABLE;
        copied = npt11_update_tex2d_subresource(&npt, dstId, dstSub, to.Width, to.Height, pitch, pixels, FALSE);
    }

    static UINT s_copyTrace = 0;
    trace_limited(&s_copyTrace, 16, "StretchRect %s %s src=%ux%u dst=%ux%u fmt=%u sub=%u/%u\n",
                  copied ? "OK" : "FAIL", srcId ? "GPU" : "upload", from.Width, from.Height,
                  to.Width, to.Height, (unsigned)to.Format, srcSub, dstSub);
    return copied ? D3D_OK : D3DERR_INVALIDCALL;
}

XpDepthSurface::XpDepthSurface(XpD3D9Device *d, UINT widthPx, UINT heightPx, D3DFORMAT f)
    : XpSurfaceBase(d, FALSE, NULL, 0), w(widthPx), h(heightPx), fmt(f),
      texId(0), dsvId(0), ownsResources(TRUE)
{
    if (!npt11_create_tex2d(&dev->npt, w, h, NPT11_DXGI_D24_UNORM_S8_UINT,
                            NPT11_USAGE_DEFAULT, NPT11_BIND_DEPTH_STENCIL, 0, &texId))
        return;
    if (!npt11_create_dsv(&dev->npt, texId, &dsvId)) {
        npt11_release(&dev->npt, texId);
        texId = 0;
    }
}

XpDepthSurface::XpDepthSurface(XpD3D9Device *d, UINT widthPx, UINT heightPx, D3DFORMAT f,
                               ULONGLONG existingTex, ULONGLONG existingDsv)
    : XpSurfaceBase(d, FALSE, NULL, 0), w(widthPx), h(heightPx), fmt(f),
      texId(existingTex), dsvId(existingDsv), ownsResources(FALSE)
{
}

XpDepthSurface::~XpDepthSurface() {
    if (ownsResources) {
        if (dsvId) npt11_release(&dev->npt, dsvId);
        if (texId) npt11_release(&dev->npt, texId);
    }
}

STDMETHODIMP XpDepthSurface::GetDesc(D3DSURFACE_DESC *pDesc) {
    if (!pDesc) return D3DERR_INVALIDCALL;
    memset(pDesc, 0, sizeof(*pDesc));
    pDesc->Format = fmt;
    pDesc->Type = D3DRTYPE_SURFACE;
    pDesc->Usage = D3DUSAGE_DEPTHSTENCIL;
    pDesc->Pool = D3DPOOL_DEFAULT;
    pDesc->Width = w;
    pDesc->Height = h;
    return D3D_OK;
}

XpTexture::XpTexture(XpD3D9Device *d, UINT w, UINT h, UINT lvls, DWORD u, D3DFORMAT f, D3DPOOL p,
                     UINT faceCount, UINT depthPx, BOOL vol)
    : refs(1), dev(d), width(w), height(h), depth(vol ? depthPx : 1u), levels(0),
      faces(vol ? 1u : faceCount), isVolume(vol), usage(u), fmt(f), pool(p), texId(0), srvId(0)
{
    memset(&fi, 0, sizeof(fi));
    memset(rtvIds, 0, sizeof(rtvIds));
    memset(mipData, 0, sizeof(mipData));
    memset(mipW, 0, sizeof(mipW));
    memset(mipH, 0, sizeof(mipH));
    memset(mipD, 0, sizeof(mipD));
    memset(mipPitch, 0, sizeof(mipPitch));
    memset(mipSlicePitch, 0, sizeof(mipSlicePitch));
    memset(mipSize, 0, sizeof(mipSize));
    memset(mipDirty, 0, sizeof(mipDirty));
    anyDirty = FALSE;
    memset(faceLocked, 0, sizeof(faceLocked));
    memset(lockReadOnly, 0, sizeof(lockReadOnly));

    if (!map_tex_format(f, &fi)) return;
    levels = isVolume ? calc_vol_mip_count(w, h, depth, lvls) : calc_mip_count(w, h, lvls);
    if (levels > XP_MAX_MIPS) levels = XP_MAX_MIPS;

    ULONG bind = NPT11_BIND_SHADER_RESOURCE;
    if (!isVolume && (u & D3DUSAGE_RENDERTARGET)) bind |= NPT11_BIND_RENDER_TARGET;

    if (isVolume) {
        if (!npt11_create_tex3d(&dev->npt, w, h, depth, levels, fi.dxgi, NPT11_USAGE_DEFAULT, bind, 0, 0, &texId))
            return;
    } else if (faces == 6) {
        if (!npt11_create_cube(&dev->npt, w, levels, fi.dxgi, bind, &texId)) return;
    } else if (!npt11_create_tex2d_mips(&dev->npt, w, h, levels, fi.dxgi, NPT11_USAGE_DEFAULT, bind, 0, &texId))
        return;
    if (!npt11_create_srv(&dev->npt, texId, &srvId)) {
        npt11_release(&dev->npt, texId); texId = 0; return;
    }

    UINT cw = w, ch = h, cd = depth;
    for (UINT i = 0; i < levels; ++i) {
        mipW[i] = cw;
        mipH[i] = ch;
        mipD[i] = isVolume ? cd : 1u;
        if (fi.isBC) {
            UINT bw = (cw + 3u) / 4u;
            UINT bh = (ch + 3u) / 4u;
            mipPitch[i] = bw * fi.bpp;
            mipSlicePitch[i] = mipPitch[i] * bh;
        } else {
            mipPitch[i] = cw * fi.bpp;
            mipSlicePitch[i] = mipPitch[i] * ch;
        }
        mipSize[i] = mipSlicePitch[i] * mipD[i];
        if (isVolume || (faces == 1 && !(u & D3DUSAGE_RENDERTARGET))) {
            mipData[i] = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, mipSize[i] ? mipSize[i] : 16);
        }
        if (cw > 1) cw >>= 1;
        if (ch > 1) ch >>= 1;
        if (cd > 1) cd >>= 1;
    }
}

XpTexture::~XpTexture() {
    for (UINT i = 0; i < faces * levels; ++i) {
        if (rtvIds[i]) npt11_release(&dev->npt, rtvIds[i]);
    }
    for (UINT i = 0; i < faces * levels; ++i) {
        if (mipData[i]) HeapFree(GetProcessHeap(), 0, mipData[i]);
    }
    if (srvId) npt11_release(&dev->npt, srvId);
    if (texId) npt11_release(&dev->npt, texId);
}

ULONGLONG XpTexture::EnsureRtv(UINT lvl, UINT face) {
    if (lvl >= levels || face >= faces || !texId || !(usage & D3DUSAGE_RENDERTARGET)) return 0;
    ULONGLONG &view = rtvIds[face * levels + lvl];
    if (!view) {
        if (faces == 6)
            npt11_create_rtv_cube_face(&dev->npt, texId, fi.dxgi, lvl, face, &view);
        else
            npt11_create_rtv_mip(&dev->npt, texId, (lvl == 0) ? 0UL : fi.dxgi, lvl, &view);
    }
    return view;
}

BOOL XpTexture::FlushDirtyMips() {
    if (!anyDirty) return TRUE;
    for (UINT sub = 0; sub < faces * levels; ++sub) {
        if (!mipDirty[sub] || !mipData[sub] || !texId) continue;
        if (faceLocked[sub]) return FALSE;
        const UINT i = sub % levels;
        BOOL uploaded = FALSE;
        if (isVolume) {
            if (fi.needsConv) {
                const UINT dstBpp = (fi.convKind == 5) ? 8u : 4u;
                const UINT dstPitch = mipW[i] * dstBpp;
                BYTE *tmp = (BYTE *)HeapAlloc(GetProcessHeap(), 0, dstPitch * mipH[i]);
                if (tmp) {
                    uploaded = TRUE;
                    for (UINT z = 0; z < mipD[i]; ++z) {
                        const BYTE *sliceSrc = mipData[sub] + z * mipSlicePitch[i];
                        for (UINT y = 0; y < mipH[i]; ++y) {
                            convert_tex_row(fi.convKind, mipW[i],
                                            sliceSrc + y * mipPitch[i],
                                            tmp + y * dstPitch);
                        }
                        if (!npt11_update_tex3d_slice(&dev->npt, texId, i, mipW[i], mipH[i],
                                                      z, dstPitch, tmp, FALSE)) {
                            uploaded = FALSE;
                            break;
                        }
                    }
                    HeapFree(GetProcessHeap(), 0, tmp);
                }
            } else {
                uploaded = TRUE;
                for (UINT z = 0; z < mipD[i]; ++z) {
                    if (!npt11_update_tex3d_slice(&dev->npt, texId, i, mipW[i], mipH[i],
                                                  z, mipPitch[i],
                                                  mipData[sub] + z * mipSlicePitch[i], fi.isBC)) {
                        uploaded = FALSE;
                        break;
                    }
                }
            }
        } else if (fi.needsConv) {
            const UINT dstBpp = (fi.convKind == 5) ? 8u : 4u;
            const UINT dstPitch = mipW[i] * dstBpp;
            BYTE *tmp = (BYTE *)HeapAlloc(GetProcessHeap(), 0, dstPitch * mipH[i]);
            if (tmp) {
                for (UINT y = 0; y < mipH[i]; ++y) {
                    convert_tex_row(fi.convKind, mipW[i],
                                    mipData[sub] + y * mipPitch[i],
                                    tmp + y * dstPitch);
                }
                uploaded = npt11_update_tex2d_subresource(&dev->npt, texId, sub, mipW[i], mipH[i],
                                                          dstPitch, tmp, FALSE);
                HeapFree(GetProcessHeap(), 0, tmp);
            }
        } else {
            uploaded = npt11_update_tex2d_subresource(&dev->npt, texId, sub, mipW[i], mipH[i],
                                                      mipPitch[i], mipData[sub], fi.isBC);
        }
        if (!uploaded) return FALSE;
        mipDirty[sub] = FALSE;
    }
    anyDirty = FALSE;
    return TRUE;
}

STDMETHODIMP XpTexture::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }

STDMETHODIMP XpTexture::GetLevelDesc(UINT lvl, D3DSURFACE_DESC *pDesc) {
    g_lastApi = "Texture::GetLevelDesc";
    if (!pDesc || lvl >= levels) return D3DERR_INVALIDCALL;
    memset(pDesc, 0, sizeof(*pDesc));
    pDesc->Format = fmt;
    pDesc->Type = D3DRTYPE_SURFACE;
    pDesc->Usage = usage;
    pDesc->Pool = pool;
    pDesc->Width = mipW[lvl];
    pDesc->Height = mipH[lvl];
    return D3D_OK;
}

STDMETHODIMP XpTexture::GetSurfaceLevel(UINT lvl, IDirect3DSurface9 **ppSurf) {
    g_lastApi = "Texture::GetSurfaceLevel";
    if (!ppSurf || lvl >= levels) return D3DERR_INVALIDCALL;
    *ppSurf = new XpTexSurface(dev, this, lvl);
    return D3D_OK;
}

STDMETHODIMP XpTexture::LockRect(UINT lvl, D3DLOCKED_RECT *pLR, const RECT *pR, DWORD) {
    g_lastApi = "Texture::LockRect";
    if (!pLR || lvl >= levels || !mipData[lvl]) return D3DERR_INVALIDCALL;
    pLR->Pitch = (INT)mipPitch[lvl];
    if (pR && !fi.isBC) {
        pLR->pBits = mipData[lvl] + pR->top * mipPitch[lvl] + pR->left * fi.bpp;
    } else {
        pLR->pBits = mipData[lvl];
    }
    return D3D_OK;
}

STDMETHODIMP XpTexture::UnlockRect(UINT lvl) {
    g_lastApi = "Texture::UnlockRect";
    if (lvl >= levels) return D3DERR_INVALIDCALL;
    if (mipData[lvl]) { mipDirty[lvl] = TRUE; anyDirty = TRUE; }
    return D3D_OK;
}

STDMETHODIMP XpTexture::GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT lvl, IDirect3DSurface9 **surface) {
    if (!surface) return D3DERR_INVALIDCALL;
    *surface = NULL;
    if (faces != 6 || (UINT)face >= faces || lvl >= levels) return D3DERR_INVALIDCALL;
    if ((usage & D3DUSAGE_RENDERTARGET) && !EnsureRtv(lvl, (UINT)face)) {
        trace_adapter("GetCubeMapSurface FAIL face=%u mip=%u fmt=%u\n", (UINT)face, lvl, (unsigned)fmt);
        return D3DERR_NOTAVAILABLE;
    }
    *surface = new XpTexSurface(dev, this, lvl, (UINT)face);
    return D3D_OK;
}

STDMETHODIMP XpTexture::LockRect(D3DCUBEMAP_FACES face, UINT lvl, D3DLOCKED_RECT *locked,
                                const RECT *rect, DWORD flags) {
    if (!locked || faces != 6 || (UINT)face >= faces || lvl >= levels || (usage & D3DUSAGE_RENDERTARGET))
        return D3DERR_INVALIDCALL;
    const UINT sub = (UINT)face * levels + lvl;
    if (faceLocked[sub]) return D3DERR_INVALIDCALL;
    UINT offset = 0;
    if (rect) {
        if (rect->left < 0 || rect->top < 0 || rect->right <= rect->left ||
            rect->bottom <= rect->top || (UINT)rect->right > mipW[lvl] ||
            (UINT)rect->bottom > mipH[lvl]) return D3DERR_INVALIDCALL;
        if (fi.isBC) {
            if ((rect->left & 3) || (rect->top & 3) ||
                ((rect->right & 3) && (UINT)rect->right != mipW[lvl]) ||
                ((rect->bottom & 3) && (UINT)rect->bottom != mipH[lvl]))
                return D3DERR_INVALIDCALL;
            offset = (rect->top / 4) * mipPitch[lvl] + (rect->left / 4) * fi.bpp;
        } else {
            offset = rect->top * mipPitch[lvl] + rect->left * fi.bpp;
        }
    }
    if (!mipData[sub]) {
        mipData[sub] = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, mipSize[lvl]);
        if (!mipData[sub]) return E_OUTOFMEMORY;
    }
    faceLocked[sub] = TRUE;
    lockReadOnly[sub] = (flags & D3DLOCK_READONLY) != 0;
    locked->Pitch = (INT)mipPitch[lvl];
    locked->pBits = mipData[sub] + offset;
    return D3D_OK;
}

STDMETHODIMP XpTexture::UnlockRect(D3DCUBEMAP_FACES face, UINT lvl) {
    if (faces != 6 || (UINT)face >= faces || lvl >= levels) return D3DERR_INVALIDCALL;
    const UINT sub = (UINT)face * levels + lvl;
    if (!faceLocked[sub]) return D3DERR_INVALIDCALL;
    faceLocked[sub] = FALSE;
    if (!lockReadOnly[sub]) { mipDirty[sub] = TRUE; anyDirty = TRUE; }
    return D3D_OK;
}

STDMETHODIMP XpTexture::GetLevelDesc(UINT lvl, D3DVOLUME_DESC *pDesc) {
    g_lastApi = "VolumeTexture::GetLevelDesc";
    if (!pDesc || !isVolume || lvl >= levels) return D3DERR_INVALIDCALL;
    memset(pDesc, 0, sizeof(*pDesc));
    pDesc->Format = fmt;
    pDesc->Type = D3DRTYPE_VOLUME;
    pDesc->Usage = usage;
    pDesc->Pool = pool;
    pDesc->Width = mipW[lvl];
    pDesc->Height = mipH[lvl];
    pDesc->Depth = mipD[lvl];
    return D3D_OK;
}

STDMETHODIMP XpTexture::GetVolumeLevel(UINT lvl, IDirect3DVolume9 **ppVol) {
    g_lastApi = "VolumeTexture::GetVolumeLevel";
    if (!ppVol || !isVolume || lvl >= levels) return D3DERR_INVALIDCALL;
    *ppVol = new XpVolume(dev, this, lvl);
    return D3D_OK;
}

STDMETHODIMP XpTexture::LockBox(UINT lvl, D3DLOCKED_BOX *pLB, const D3DBOX *pBox, DWORD flags) {
    g_lastApi = "VolumeTexture::LockBox";
    if (!pLB || !isVolume || lvl >= levels || !mipData[lvl]) return D3DERR_INVALIDCALL;
    if (faceLocked[lvl]) return D3DERR_INVALIDCALL;
    UINT offset = 0;
    if (pBox) {
        if (pBox->Right <= pBox->Left || pBox->Bottom <= pBox->Top || pBox->Back <= pBox->Front ||
            pBox->Right > mipW[lvl] || pBox->Bottom > mipH[lvl] || pBox->Back > mipD[lvl])
            return D3DERR_INVALIDCALL;
        if (fi.isBC) {
            if ((pBox->Left & 3) || (pBox->Top & 3)) return D3DERR_INVALIDCALL;
            offset = pBox->Front * mipSlicePitch[lvl] + (pBox->Top / 4) * mipPitch[lvl] + (pBox->Left / 4) * fi.bpp;
        } else {
            offset = pBox->Front * mipSlicePitch[lvl] + pBox->Top * mipPitch[lvl] + pBox->Left * fi.bpp;
        }
    }
    faceLocked[lvl] = TRUE;
    lockReadOnly[lvl] = (flags & D3DLOCK_READONLY) != 0;
    pLB->RowPitch = (INT)mipPitch[lvl];
    pLB->SlicePitch = (INT)mipSlicePitch[lvl];
    pLB->pBits = mipData[lvl] + offset;
    return D3D_OK;
}

STDMETHODIMP XpTexture::UnlockBox(UINT lvl) {
    g_lastApi = "VolumeTexture::UnlockBox";
    if (!isVolume || lvl >= levels || !faceLocked[lvl]) return D3DERR_INVALIDCALL;
    faceLocked[lvl] = FALSE;
    if (!lockReadOnly[lvl]) { mipDirty[lvl] = TRUE; anyDirty = TRUE; }
    return D3D_OK;
}

STDMETHODIMP XpVolume::GetDevice(IDirect3DDevice9 **ppDev) {
    if (!ppDev) return D3DERR_INVALIDCALL;
    *ppDev = dev;
    dev->AddRef();
    return D3D_OK;
}

/* ---- XpStateBlock ---- */
XpStateBlock::XpStateBlock(XpD3D9Device *d, D3DSTATEBLOCKTYPE t)
    : refs(1), dev(d), type(t), decl(NULL), vs(NULL), ps(NULL)
{
    Capture();
}
XpStateBlock::~XpStateBlock() {
    if (decl) decl->Release();
    if (vs) vs->Release();
    if (ps) ps->Release();
}
STDMETHODIMP XpStateBlock::GetDevice(IDirect3DDevice9 **ppDev) { *ppDev = dev; dev->AddRef(); return D3D_OK; }
STDMETHODIMP XpStateBlock::Capture() {
    memcpy(rs, dev->ffState.rs, sizeof(rs));
    memcpy(tss, dev->tss, sizeof(tss));
    memcpy(sampState, dev->sampState, sizeof(sampState));
    for (UINT i = 0; i < 8; ++i) transforms[i] = dev->ffState.transforms[i];
    if (decl) decl->Release(); decl = dev->curDecl; if (decl) decl->AddRef();
    if (vs) vs->Release();     vs = dev->curVS;     if (vs) vs->AddRef();
    if (ps) ps->Release();     ps = dev->curPS;     if (ps) ps->AddRef();
    return D3D_OK;
}
STDMETHODIMP XpStateBlock::Apply() {
    memcpy(dev->ffState.rs, rs, sizeof(rs));
    if (type == D3DSBT_ALL || type == D3DSBT_PIXELSTATE) {
        memcpy(dev->tss, tss, sizeof(tss));
        memcpy(dev->sampState, sampState, sizeof(sampState));
        dev->SetPixelShader(ps);
    }
    if (type == D3DSBT_ALL || type == D3DSBT_VERTEXSTATE) {
        for (UINT i = 0; i < 8; ++i) dev->ffState.transforms[i] = transforms[i];
        dev->SetVertexDeclaration(decl);
        dev->SetVertexShader(vs);
    }
    dev->rsDirty = dev->dsDirty = dev->bsDirty = TRUE;
    dev->ffVsConstDirty = dev->vsMiscDirty = dev->psMiscDirty = TRUE;
    dev->sampDirtyMask |= 0xFFFFu;
    dev->validLastFvk = FALSE;
    return D3D_OK;
}

/* ---- XpD3D9Device ---- */
XpD3D9Device::XpD3D9Device(IDirect3D9 *parent, HWND h, const D3DPRESENT_PARAMETERS *pp)
    : refs(1), parentD3D(parent), ok(FALSE), hwnd(h), width(384), height(384), hasDepth(FALSE),
      windowed(TRUE), directScanout(FALSE), scanoutPending(FALSE), scanoutCur(0), scanoutPendingIdx(0),
      rtTex(0), stgTex(0), rtv(0), dsTex(0), dsv(0), upVB(0), upIB(0),
      cbFFVS(0), cbVSMisc(0), cbPSMisc(0), cbVSIntBool(0), cbPSIntBool(0),
      lastFrame(NULL), curRT(NULL), curDS(NULL), curDecl(NULL), curVS(NULL), curPS(NULL),
      curIB(NULL), vsTexturesBound(false),
      nFfVs(0), nFfPs(0), nIl(0), nRs(0), nDs(0), nBs(0), nSamp(0),
      traceVsCount(0), tracePsCount(0), tracePrepFailCount(0), traceNotImplCount(0), traceDrawFailCount(0), traceIntBoolCount(0), traceVdeclCount(0),
      drawCount(0), presentCount(0), perfPresentTick(0), perfDrawCalls(0),
      perfFloatUploads(0), perfFloatUploadBytes(0), perfUnchangedFloats(0), perfFloatRingTicks(0),
      tailEnabled(false), tailArmed(false), tailKeyDown(false), tailDrawMark(0), tailBusyFrames(0),
      tailEntries(0), drawTail(NULL),
      lastIlDeclHash(0), lastIlSigHash(0), lastIlId(0),
      vsIntBoolDirty(TRUE), psIntBoolDirty(TRUE)
{
    if (parentD3D) parentD3D->AddRef();
    perfFrequency.QuadPart = 0;
    if (perf_trace_path()[0] && !QueryPerformanceFrequency(&perfFrequency)) perfFrequency.QuadPart = 0;
    char tailOption[8] = { 0 };
    tailEnabled = adapter_trace_path()[0] &&
        GetEnvironmentVariableA("VAG_XPD3D9_DRAW_TAIL", tailOption, sizeof(tailOption)) == 1 && tailOption[0] == '1';
    memset(&perfDraw, 0, sizeof(perfDraw));
    memset(&perfEnqueue, 0, sizeof(perfEnqueue));
    memset(&perfPresent, 0, sizeof(perfPresent));
    memset(&perfFlushWait, 0, sizeof(perfFlushWait));
    memset(&perfFloatUpload, 0, sizeof(perfFloatUpload));
    presentLogged = presentFailureLogged = false;
    memset(&npt, 0, sizeof(npt));
    memset(scanoutTex, 0, sizeof(scanoutTex));
    memset(scanoutRtv, 0, sizeof(scanoutRtv));
    memset(scanoutResId, 0, sizeof(scanoutResId));
    memset(scanoutStride, 0, sizeof(scanoutStride));
    memset(scanoutOffset, 0, sizeof(scanoutOffset));
    memset(&ffState, 0, sizeof(ffState));
    memset(vsConstF, 0, sizeof(vsConstF));
    memset(psConstF, 0, sizeof(psConstF));
    memset(vsConstI, 0, sizeof(vsConstI));
    memset(vsConstB, 0, sizeof(vsConstB));
    memset(psConstI, 0, sizeof(psConstI));
    memset(psConstB, 0, sizeof(psConstB));
    memset(tss, 0, sizeof(tss));
    memset(sampState, 0, sizeof(sampState));
    memset(textures, 0, sizeof(textures));
    memset(curVB, 0, sizeof(curVB));
    memset(curVBOffset, 0, sizeof(curVBOffset));
    memset(curVBStride, 0, sizeof(curVBStride));
    memset(ffVsCache, 0, sizeof(ffVsCache));
    memset(ffPsCache, 0, sizeof(ffPsCache));
    memset(ilCache, 0, sizeof(ilCache));
    memset(rsCache, 0, sizeof(rsCache));
    memset(dsCache, 0, sizeof(dsCache));
    memset(bsCache, 0, sizeof(bsCache));
    memset(sampCache, 0, sizeof(sampCache));

    if (pp) {
        if (pp->BackBufferWidth) width = pp->BackBufferWidth;
        if (pp->BackBufferHeight) height = pp->BackBufferHeight;
        if (pp->hDeviceWindow) hwnd = pp->hDeviceWindow;
        hasDepth = pp->EnableAutoDepthStencil ? TRUE : FALSE;
        windowed = pp->Windowed ? TRUE : FALSE;
    }
    if (hwnd && (!pp || !pp->BackBufferWidth)) {
        RECT rc;
        if (GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0) {
            width = (UINT)rc.right; height = (UINT)rc.bottom;
        }
    }
    if (!npt11_open(&npt, "xpd3d9", width, height)) return;
    npt.profile_ring_wait = perfFrequency.QuadPart != 0;
    lastFrame = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)width * height * 4);
    if (!lastFrame) return;
    ULONG fl = 0;
    if (!npt11_create_device(&npt, &fl)) return;

    if (!npt11_create_tex2d(&npt, width, height, NPT11_DXGI_B8G8R8A8_UNORM,
                            NPT11_USAGE_DEFAULT, NPT11_BIND_RENDER_TARGET, 0, &rtTex)) return;
    if (!npt11_create_tex2d(&npt, width, height, NPT11_DXGI_B8G8R8A8_UNORM,
                            NPT11_USAGE_STAGING, 0, NPT11_CPU_ACCESS_READ, &stgTex)) return;
    if (!npt11_create_rtv(&npt, rtTex, &rtv)) return;

    if (hasDepth) {
        if (!npt11_create_tex2d(&npt, width, height, NPT11_DXGI_D24_UNORM_S8_UINT,
                                NPT11_USAGE_DEFAULT, NPT11_BIND_DEPTH_STENCIL, 0, &dsTex)) return;
        if (!npt11_create_dsv(&npt, dsTex, &dsv)) return;
        curDS = new XpDepthSurface(this, width, height, D3DFMT_D24S8, dsTex, dsv);
    }

    if (!npt11_create_buffer(&npt, XP_MAX_UP_VB_BYTES, NPT11_USAGE_DEFAULT, NPT11_BIND_VERTEX_BUFFER, 0, &upVB)) return;
    if (!npt11_create_buffer(&npt, XP_MAX_UP_IB_BYTES, NPT11_USAGE_DEFAULT, NPT11_BIND_INDEX_BUFFER, 0, &upIB)) return;
    if (!npt11_create_buffer(&npt, 128 * 16, NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbFFVS)) return;
    if (!npt11_create_buffer(&npt, sizeof(vsConstF), NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &vsFloatBuffers.ids[FLOAT_CB_FULL])) return;
    if (!npt11_create_buffer(&npt, 8 * 16,   NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbVSMisc)) return;
    if (!npt11_create_buffer(&npt, sizeof(psConstF), NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &psFloatBuffers.ids[FLOAT_CB_FULL])) return;
    if (!npt11_create_buffer(&npt, 12 * 16,  NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbPSMisc)) return;
    if (!npt11_create_buffer(&npt, 20 * 16,  NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbVSIntBool)) return;
    if (!npt11_create_buffer(&npt, 20 * 16,  NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &cbPSIntBool)) return;

    (void)InitDirectScanout();
    InitDefaults();
    ResetBoundState();
    if (perf_trace_path()[0]) trace_perf("device_ready", GetTickCount(), 0, 0);
    trace_adapter("Device ready %ux%u abi=%lu windowed=%d directScanout=%d hostmem=%lu bytes readback=%lu bytes\n",
                  width, height, npt.abi_version, windowed, directScanout, npt.hostmem_size, npt.read_size);
    ok = TRUE;
}

XpD3D9Device::~XpD3D9Device() {
    free(drawTail);
    ReleaseDirectScanout();
    if (curRT) curRT->Release();
    if (curDS) curDS->Release();
    for (UINT i = 0; i < XP_SAMPLERS; ++i) if (textures[i]) textures[i]->Release();
    if (curDecl) curDecl->Release();
    if (curVS) curVS->Release();
    if (curPS) curPS->Release();
    for (UINT s = 0; s < XP_MAX_STREAMS; ++s) if (curVB[s]) curVB[s]->Release();
    if (curIB) curIB->Release();
    for (UINT i = 0; i < nFfVs; ++i) {
        if (ffVsCache[i].id) npt11_release(&npt, ffVsCache[i].id);
        if (ffVsCache[i].dxbc) HeapFree(GetProcessHeap(), 0, ffVsCache[i].dxbc);
    }
    for (UINT i = 0; i < nFfPs; ++i) npt11_release(&npt, ffPsCache[i].id);
    for (UINT i = 0; i < nIl; ++i)   npt11_release(&npt, ilCache[i].id);
    for (UINT i = 0; i < nRs; ++i)   npt11_release(&npt, rsCache[i].id);
    for (UINT i = 0; i < nDs; ++i)   npt11_release(&npt, dsCache[i].id);
    for (UINT i = 0; i < nBs; ++i)   npt11_release(&npt, bsCache[i].id);
    for (UINT i = 0; i < nSamp; ++i) npt11_release(&npt, sampCache[i].id);
    if (cbPSIntBool) npt11_release(&npt, cbPSIntBool);
    if (cbVSIntBool) npt11_release(&npt, cbVSIntBool);
    if (cbPSMisc)  npt11_release(&npt, cbPSMisc);
    if (cbVSMisc)  npt11_release(&npt, cbVSMisc);
    for (UINT i = 0; i <= FLOAT_CB_FULL; ++i) {
        if (vsFloatBuffers.ids[i]) npt11_release(&npt, vsFloatBuffers.ids[i]);
        if (psFloatBuffers.ids[i]) npt11_release(&npt, psFloatBuffers.ids[i]);
    }
    if (cbFFVS)    npt11_release(&npt, cbFFVS);
    if (upIB)      npt11_release(&npt, upIB);
    if (upVB)      npt11_release(&npt, upVB);
    if (dsv)       npt11_release(&npt, dsv);
    if (dsTex)     npt11_release(&npt, dsTex);
    if (rtv)       npt11_release(&npt, rtv);
    if (stgTex)    npt11_release(&npt, stgTex);
    if (rtTex)     npt11_release(&npt, rtTex);
    if (npt.dev_id) npt11_release(&npt, npt.ctx_obj_id);
    if (npt.dev_id) npt11_release(&npt, npt.dev_id);
    npt11_close(&npt);
    if (lastFrame) HeapFree(GetProcessHeap(), 0, lastFrame);
    if (parentD3D) { parentD3D->Release(); parentD3D = NULL; }
}

void XpD3D9Device::ResetBoundState() {
    boundRtv = boundDsv = boundRs = boundDs = boundBs = boundIl = boundVs = boundPs = 0;
    boundPsSlots = 16;
    memset(boundSrvs, 0, sizeof(boundSrvs));
    memset(boundSamps, 0, sizeof(boundSamps));
    memset(boundVsSrvs, 0, sizeof(boundVsSrvs));
    memset(boundVsSamps, 0, sizeof(boundVsSamps));
    memset(boundVb, 0, sizeof(boundVb));
    memset(boundVbStride, 0, sizeof(boundVbStride));
    memset(boundVbOff, 0, sizeof(boundVbOff));
    boundIb = 0;
    boundIbFmt = 0;
    boundTopo = 0;
    boundStencilRef = 0;
    memset(boundBlendFactor, 0, sizeof(boundBlendFactor));
    memset(&boundVp, 0, sizeof(boundVp));
    memset(&boundScissor, 0, sizeof(boundScissor));
    boundVsCb0 = boundVsCb1 = boundVsCb2 = 0;
    boundPsCb0 = boundPsCb1 = boundPsCb2 = 0;
    validBoundState = FALSE;
    validVsMisc = FALSE;
    validPsMisc = FALSE;
    validFfVsBuf = FALSE;
    validLastFvk = FALSE;
    rsDirty = dsDirty = bsDirty = ffVsConstDirty = vsMiscDirty = psMiscDirty = TRUE;
    sampDirtyMask = (1u << XP_SAMPLERS) - 1u;
    lastHasActiveDsv = FALSE;
    cachedRsId = cachedDsId = cachedBsId = 0;
    memset(cachedSampId, 0, sizeof(cachedSampId));
    memset(&lastFvk, 0, sizeof(lastFvk));
}

BOOL XpD3D9Device::InitDirectScanout() {
    char env[16] = { 0 };
    if (windowed) return FALSE;
    if (GetEnvironmentVariableA("VAG_XPD3D9_DIRECT_SCANOUT", env, sizeof(env)) && env[0] == '0') {
        trace_adapter("DirectScanout disabled by env\n");
        return FALSE;
    }
    if (npt.abi_version < 2UL) {
        trace_adapter("DirectScanout unavailable: xpnpt.sys abi=%lu (<2), using readback\n", npt.abi_version);
        return FALSE;
    }
    for (UINT i = 0; i < 2; ++i) {
        if (!npt11_create_tex2d_misc(&npt, width, height, 1,
                                     NPT11_DXGI_B8G8R8A8_UNORM,
                                     NPT11_USAGE_DEFAULT,
                                     NPT11_BIND_RENDER_TARGET | NPT11_BIND_SHADER_RESOURCE,
                                     0,
                                     NPT11_MISC_SHARED | NPT11_MISC_LINEAR_EXPORT,
                                     &scanoutTex[i])) {
            trace_adapter("DirectScanout FAIL: create_tex2d_misc[%u]\n", i);
            ReleaseDirectScanout();
            return FALSE;
        }
        ULONG sz = 0;
        if (!npt11_export_scanout_blob(&npt, scanoutTex[i],
                                       &scanoutResId[i], &scanoutStride[i],
                                       &scanoutOffset[i], &sz)) {
            trace_adapter("DirectScanout FAIL: export_scanout_blob[%u]\n", i);
            ReleaseDirectScanout();
            return FALSE;
        }
        (void)npt11_create_rtv(&npt, scanoutTex[i], &scanoutRtv[i]);
    }
    scanoutCur = 0;
    scanoutPending = FALSE;
    scanoutPendingIdx = 0;
    directScanout = TRUE;
    g_scanoutDevHandle = npt.dev;
    trace_adapter("DirectScanout enabled %ux%u res=(%lu,%lu) stride=%lu off=%lu\n",
                  width, height, scanoutResId[0], scanoutResId[1],
                  scanoutStride[0], scanoutOffset[0]);
    return TRUE;
}

void XpD3D9Device::ReleaseDirectScanout() {
    BOOL hadAny = directScanout || scanoutTex[0] || scanoutTex[1] || scanoutResId[0] || scanoutResId[1];
    directScanout = FALSE;
    scanoutPending = FALSE;
    if (g_scanoutDevHandle == npt.dev) g_scanoutDevHandle = INVALID_HANDLE_VALUE;
    if (!hadAny) return;
    for (UINT i = 0; i < 2; ++i) {
        if (scanoutRtv[i]) {
            npt11_release(&npt, scanoutRtv[i]);
            scanoutRtv[i] = 0;
        }
        if (scanoutTex[i]) {
            npt11_release(&npt, scanoutTex[i]);
            scanoutTex[i] = 0;
        }
    }
    if (npt.ring_created) (void)npt11_flush_wait(&npt, 2000);
    for (UINT i = 0; i < 2; ++i) {
        if (scanoutResId[i]) {
            npt11_destroy_scanout_blob(&npt, scanoutResId[i]);
            scanoutResId[i] = 0;
        }
        scanoutStride[i] = 0;
        scanoutOffset[i] = 0;
    }
    scanoutCur = 0;
}

void XpD3D9Device::InitDefaults() {
    vsFloatBuffers.validMask = psFloatBuffers.validMask = 0;
    vsIntBoolDirty = TRUE; psIntBoolDirty = TRUE;
    set_identity(&ffState.transforms[D3DTS_WORLD]);
    set_identity(&ffState.transforms[D3DTS_VIEW]);
    set_identity(&ffState.transforms[D3DTS_PROJECTION]);
    for (UINT t = 0; t < 8; ++t) set_identity(&ffState.transforms[D3DTS_TEXTURE0 + t]);
    ffState.viewport.X = 0; ffState.viewport.Y = 0;
    ffState.viewport.Width = width; ffState.viewport.Height = height;
    ffState.viewport.MinZ = 0.0f; ffState.viewport.MaxZ = 1.0f;
    scissorRect.left = 0; scissorRect.top = 0;
    scissorRect.right = (LONG)width; scissorRect.bottom = (LONG)height;

    ffState.rs[D3DRS_FILLMODE] = D3DFILL_SOLID;
    ffState.rs[D3DRS_CULLMODE] = D3DCULL_CCW;
    ffState.rs[D3DRS_ZENABLE] = hasDepth ? D3DZB_TRUE : D3DZB_FALSE;
    ffState.rs[D3DRS_ZWRITEENABLE] = TRUE;
    ffState.rs[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
    ffState.rs[D3DRS_STENCILENABLE] = FALSE;
    ffState.rs[D3DRS_STENCILFAIL] = D3DSTENCILOP_KEEP;
    ffState.rs[D3DRS_STENCILZFAIL] = D3DSTENCILOP_KEEP;
    ffState.rs[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
    ffState.rs[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
    ffState.rs[D3DRS_STENCILREF] = 0;
    ffState.rs[D3DRS_STENCILMASK] = 0xFFFFFFFFu;
    ffState.rs[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFFu;
    ffState.rs[D3DRS_TWOSIDEDSTENCILMODE] = FALSE;
    ffState.rs[D3DRS_CCW_STENCILFAIL] = D3DSTENCILOP_KEEP;
    ffState.rs[D3DRS_CCW_STENCILZFAIL] = D3DSTENCILOP_KEEP;
    ffState.rs[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
    ffState.rs[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
    ffState.rs[D3DRS_LIGHTING] = TRUE;
    ffState.rs[D3DRS_COLORVERTEX] = TRUE;
    ffState.rs[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
    ffState.rs[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    ffState.rs[D3DRS_AMBIENTMATERIALSOURCE] = D3DMCS_MATERIAL;
    ffState.rs[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
    ffState.rs[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
    ffState.rs[D3DRS_SRCBLEND] = D3DBLEND_ONE;
    ffState.rs[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
    ffState.rs[D3DRS_BLENDOP] = D3DBLENDOP_ADD;
    ffState.rs[D3DRS_SRCBLENDALPHA] = D3DBLEND_ONE;
    ffState.rs[D3DRS_DESTBLENDALPHA] = D3DBLEND_ZERO;
    ffState.rs[D3DRS_BLENDOPALPHA] = D3DBLENDOP_ADD;
    ffState.rs[D3DRS_BLENDFACTOR] = 0xFFFFFFFFu;
    ffState.rs[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFFu;
    ffState.rs[D3DRS_COLORWRITEENABLE] = 0xFu;

    for (UINT s = 0; s < 8; ++s) {
        tss[s][D3DTSS_COLOROP]   = (s == 0) ? D3DTOP_MODULATE : D3DTOP_DISABLE;
        tss[s][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
        tss[s][D3DTSS_COLORARG2] = D3DTA_CURRENT;
        tss[s][D3DTSS_ALPHAOP]   = (s == 0) ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
        tss[s][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        tss[s][D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        tss[s][D3DTSS_TEXCOORDINDEX] = s;
        tss[s][D3DTSS_RESULTARG] = D3DTA_CURRENT;
    }
    for (UINT s = 0; s < XP_SAMPLERS; ++s) {
        sampState[s][D3DSAMP_ADDRESSU] = D3DTADDRESS_WRAP;
        sampState[s][D3DSAMP_ADDRESSV] = D3DTADDRESS_WRAP;
        sampState[s][D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
        sampState[s][D3DSAMP_MINFILTER] = D3DTEXF_POINT;
        sampState[s][D3DSAMP_MAGFILTER] = D3DTEXF_POINT;
        sampState[s][D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
        sampState[s][D3DSAMP_MAXANISOTROPY] = 1;
        sampState[s][D3DSAMP_BORDERCOLOR] = 0;
        sampState[s][D3DSAMP_MAXMIPLEVEL] = 0;
    }
}

STDMETHODIMP XpD3D9Device::SetFVF(DWORD fvf) {
    g_lastApi = "SetFVF";
    D3DVERTEXELEMENT9 elems[16];
    UINT n = 0;
    WORD off = 0;
    DWORD pos = fvf & D3DFVF_POSITION_MASK;
    if (pos == D3DFVF_XYZ) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_FLOAT3;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_POSITION; elems[n].UsageIndex = 0;
        ++n; off += 12;
    } else if (pos == D3DFVF_XYZRHW) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_FLOAT4;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_POSITIONT; elems[n].UsageIndex = 0;
        ++n; off += 16;
    } else if (pos >= D3DFVF_XYZB1 && pos <= D3DFVF_XYZB5) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_FLOAT3;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_POSITION; elems[n].UsageIndex = 0;
        ++n; off += 12;
        UINT nb = (UINT)((pos - D3DFVF_XYZB1) >> 1) + 1u;
        BOOL hasBetaIdx = (fvf & (D3DFVF_LASTBETA_UBYTE4 | D3DFVF_LASTBETA_D3DCOLOR)) != 0;
        UINT nf = hasBetaIdx ? (nb - 1u) : nb;
        if (nf > 4u) nf = 4u;
        if (nf > 0u) {
            static const BYTE bwTypes[4] = { D3DDECLTYPE_FLOAT1, D3DDECLTYPE_FLOAT2, D3DDECLTYPE_FLOAT3, D3DDECLTYPE_FLOAT4 };
            elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = bwTypes[nf - 1u];
            elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_BLENDWEIGHT; elems[n].UsageIndex = 0;
            ++n; off += (WORD)(nf * 4u);
        }
        if (hasBetaIdx) {
            elems[n].Stream = 0; elems[n].Offset = off;
            elems[n].Type = (fvf & D3DFVF_LASTBETA_D3DCOLOR) ? D3DDECLTYPE_D3DCOLOR : D3DDECLTYPE_UBYTE4;
            elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_BLENDINDICES; elems[n].UsageIndex = 0;
            ++n; off += 4;
        }
    }
    if (fvf & D3DFVF_NORMAL) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_FLOAT3;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_NORMAL; elems[n].UsageIndex = 0;
        ++n; off += 12;
    }
    if (fvf & D3DFVF_DIFFUSE) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_D3DCOLOR;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_COLOR; elems[n].UsageIndex = 0;
        ++n; off += 4;
    }
    if (fvf & D3DFVF_SPECULAR) {
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = D3DDECLTYPE_D3DCOLOR;
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_COLOR; elems[n].UsageIndex = 1;
        ++n; off += 4;
    }
    UINT nTex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    static const BYTE coordTypes[] = {
        D3DDECLTYPE_FLOAT2, D3DDECLTYPE_FLOAT3, D3DDECLTYPE_FLOAT4, D3DDECLTYPE_FLOAT1
    };
    static const WORD coordBytes[] = {8, 12, 16, 4};
    if (nTex > 8) return D3DERR_INVALIDCALL;
    for (UINT t = 0; t < nTex && n < 15; ++t) {
        const UINT sizeCode = (fvf >> (16 + 2 * t)) & 3;
        elems[n].Stream = 0; elems[n].Offset = off; elems[n].Type = coordTypes[sizeCode];
        elems[n].Method = 0; elems[n].Usage = D3DDECLUSAGE_TEXCOORD; elems[n].UsageIndex = (BYTE)t;
        ++n; off += coordBytes[sizeCode];
    }
    elems[n].Stream = 0xFF; elems[n].Offset = 0; elems[n].Type = D3DDECLTYPE_UNUSED;
    elems[n].Method = 0; elems[n].Usage = 0; elems[n].UsageIndex = 0;
    if (curDecl) curDecl->Release();
    curDecl = new XpVDecl(this, elems);
    return D3D_OK;
}

ULONGLONG XpD3D9Device::GetRsState() {
    ULONG fill = (ffState.rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME) ? NPT11_FILL_WIREFRAME : NPT11_FILL_SOLID;
    ULONG cull = NPT11_CULL_BACK;
    if (ffState.rs[D3DRS_CULLMODE] == D3DCULL_NONE) cull = NPT11_CULL_NONE;
    else if (ffState.rs[D3DRS_CULLMODE] == D3DCULL_CW) cull = NPT11_CULL_FRONT;
    ULONG scissor = ffState.rs[D3DRS_SCISSORTESTENABLE] ? 1UL : 0UL;
    UINT64 h = (UINT64)fill | ((UINT64)cull << 8) | ((UINT64)scissor << 16);
    for (UINT i = 0; i < nRs; ++i) if (rsCache[i].hash == h) return rsCache[i].id;
    ULONGLONG id = 0;
    if (npt11_create_rs_state(&npt, fill, cull, 0, 1, scissor, &id) && nRs < XP_RS_CACHE_CAP) {
        rsCache[nRs].hash = h; rsCache[nRs].id = id; ++nRs;
    }
    return id;
}

static ULONG clamp_stencil_op(DWORD op) {
    return (op >= 1 && op <= 8) ? (ULONG)op : 1UL;
}

static ULONG clamp_cmp_func(DWORD f) {
    return (f >= 1 && f <= 8) ? (ULONG)f : 8UL;
}

ULONGLONG XpD3D9Device::GetDsState(BOOL hasActiveDsv) {
    NPT11_DS_DESC d;
    memset(&d, 0, sizeof(d));
    d.depth_enable = (hasActiveDsv && ffState.rs[D3DRS_ZENABLE]) ? 1 : 0;
    d.depth_write_mask = (d.depth_enable && ffState.rs[D3DRS_ZWRITEENABLE]) ? 1 : 0;
    d.depth_func = clamp_cmp_func(ffState.rs[D3DRS_ZFUNC]);
    d.stencil_enable = (hasActiveDsv && ffState.rs[D3DRS_STENCILENABLE]) ? 1 : 0;
    d.stencil_read_mask = ffState.rs[D3DRS_STENCILMASK] & 0xFFu;
    d.stencil_write_mask = ffState.rs[D3DRS_STENCILWRITEMASK] & 0xFFu;
    d.front_fail = clamp_stencil_op(ffState.rs[D3DRS_STENCILFAIL]);
    d.front_depth_fail = clamp_stencil_op(ffState.rs[D3DRS_STENCILZFAIL]);
    d.front_pass = clamp_stencil_op(ffState.rs[D3DRS_STENCILPASS]);
    d.front_func = clamp_cmp_func(ffState.rs[D3DRS_STENCILFUNC]);
    if (ffState.rs[D3DRS_TWOSIDEDSTENCILMODE]) {
        d.back_fail = clamp_stencil_op(ffState.rs[D3DRS_CCW_STENCILFAIL]);
        d.back_depth_fail = clamp_stencil_op(ffState.rs[D3DRS_CCW_STENCILZFAIL]);
        d.back_pass = clamp_stencil_op(ffState.rs[D3DRS_CCW_STENCILPASS]);
        d.back_func = clamp_cmp_func(ffState.rs[D3DRS_CCW_STENCILFUNC]);
    } else {
        d.back_fail = d.front_fail;
        d.back_depth_fail = d.front_depth_fail;
        d.back_pass = d.front_pass;
        d.back_func = d.front_func;
    }
    UINT64 h = tr9_fnv1a(&d, sizeof(d));
    for (UINT i = 0; i < nDs; ++i) if (dsCache[i].hash == h) return dsCache[i].id;
    ULONGLONG id = 0;
    if (npt11_create_ds_state(&npt, &d, &id) && nDs < XP_DS_CACHE_CAP) {
        dsCache[nDs].hash = h; dsCache[nDs].id = id; ++nDs;
    }
    return id;
}

ULONGLONG XpD3D9Device::GetBlendState() {
    NPT11_BLEND_DESC d;
    memset(&d, 0, sizeof(d));
    d.blend_enable = ffState.rs[D3DRS_ALPHABLENDENABLE] ? 1 : 0;
    DWORD srcB = ffState.rs[D3DRS_SRCBLEND];
    DWORD dstB = ffState.rs[D3DRS_DESTBLEND];
    if (srcB == D3DBLEND_BOTHSRCALPHA)    dstB = D3DBLEND_INVSRCALPHA;
    if (srcB == D3DBLEND_BOTHINVSRCALPHA) dstB = D3DBLEND_SRCALPHA;
    BOOL sepA = ffState.rs[D3DRS_SEPARATEALPHABLENDENABLE] ? TRUE : FALSE;
    DWORD srcA = sepA ? ffState.rs[D3DRS_SRCBLENDALPHA] : srcB;
    DWORD dstA = sepA ? ffState.rs[D3DRS_DESTBLENDALPHA] : dstB;
    d.src_blend = map_d3d9_blend(srcB, FALSE);
    d.dest_blend = map_d3d9_blend(dstB, FALSE);
    d.blend_op = map_d3d9_blendop(ffState.rs[D3DRS_BLENDOP]);
    d.src_blend_alpha = map_d3d9_blend(srcA, TRUE);
    d.dest_blend_alpha = map_d3d9_blend(dstA, TRUE);
    d.blend_op_alpha = map_d3d9_blendop(sepA ? ffState.rs[D3DRS_BLENDOPALPHA] : ffState.rs[D3DRS_BLENDOP]);
    d.write_mask = ffState.rs[D3DRS_COLORWRITEENABLE] & 0xFu;
    UINT64 h = tr9_fnv1a(&d, sizeof(d));
    for (UINT i = 0; i < nBs; ++i) if (bsCache[i].hash == h) return bsCache[i].id;
    ULONGLONG id = 0;
    if (npt11_create_blend_state(&npt, &d, &id)) {
        if (nBs < XP_BS_CACHE_CAP) {
            bsCache[nBs].hash = h; bsCache[nBs].id = id; ++nBs;
        }
    } else {
        trace_limited(&traceNotImplCount, 12,
                      "CreateBlendState FAIL en=%lu src=%lu dst=%lu op=%lu srcA=%lu dstA=%lu opA=%lu wm=0x%lx\n",
                      d.blend_enable, d.src_blend, d.dest_blend, d.blend_op,
                      d.src_blend_alpha, d.dest_blend_alpha, d.blend_op_alpha, d.write_mask);
    }
    return id;
}

ULONGLONG XpD3D9Device::GetSamplerState(UINT slot) {
    const DWORD *ss = sampState[slot];
    NPT11_SAMPLER_DESC d;
    memset(&d, 0, sizeof(d));
    BOOL minLin = (ss[D3DSAMP_MINFILTER] >= D3DTEXF_LINEAR);
    BOOL magLin = (ss[D3DSAMP_MAGFILTER] >= D3DTEXF_LINEAR);
    BOOL mipLin = (ss[D3DSAMP_MIPFILTER] >= D3DTEXF_LINEAR);
    BOOL aniso  = (ss[D3DSAMP_MINFILTER] == D3DTEXF_ANISOTROPIC || ss[D3DSAMP_MAGFILTER] == D3DTEXF_ANISOTROPIC) &&
                  ss[D3DSAMP_MAXANISOTROPY] > 1;
    if (aniso) {
        d.filter = D3D11_FILTER_ANISOTROPIC;
    } else {
        d.filter = (minLin ? 0x10UL : 0UL) | (magLin ? 0x04UL : 0UL) | (mipLin ? 0x01UL : 0UL);
    }
    d.addr_u = map_d3d9_addr(ss[D3DSAMP_ADDRESSU]);
    d.addr_v = map_d3d9_addr(ss[D3DSAMP_ADDRESSV]);
    d.addr_w = map_d3d9_addr(ss[D3DSAMP_ADDRESSW]);
    memcpy(&d.mip_lod_bias, &ss[D3DSAMP_MIPMAPLODBIAS], 4);
    d.max_aniso = (ss[D3DSAMP_MAXANISOTROPY] > 1) ? (ss[D3DSAMP_MAXANISOTROPY] <= 16 ? ss[D3DSAMP_MAXANISOTROPY] : 16) : 1;
    d.cmp_func = D3D11_COMPARISON_NEVER;
    tr9_color_to_float4(ss[D3DSAMP_BORDERCOLOR], d.border);
    d.min_lod = (float)ss[D3DSAMP_MAXMIPLEVEL];
    d.max_lod = (ss[D3DSAMP_MIPFILTER] == D3DTEXF_NONE) ? d.min_lod : 3.402823466e+38f;
    UINT64 h = tr9_fnv1a(&d, sizeof(d));
    for (UINT i = 0; i < nSamp; ++i) if (sampCache[i].hash == h) return sampCache[i].id;
    ULONGLONG id = 0;
    if (npt11_create_sampler(&npt, &d, &id) && nSamp < XP_SAMP_CACHE_CAP) {
        sampCache[nSamp].hash = h; sampCache[nSamp].id = id; ++nSamp;
    }
    return id;
}

ULONGLONG XpD3D9Device::GetInputLayout(const void *sigDxbc, SIZE_T cbSig, UINT64 sigHash, const TRITON_SHADER9 *progVS) {
    if (!curDecl || curDecl->count == 0) return 0;
    if (lastIlId && lastIlDeclHash == curDecl->hash && lastIlSigHash == sigHash)
        return lastIlId;
    for (UINT i = 0; i < nIl; ++i) {
        if (ilCache[i].vdeclHash == curDecl->hash && ilCache[i].sigHash == sigHash) {
            lastIlDeclHash = curDecl->hash; lastIlSigHash = sigHash; lastIlId = ilCache[i].id;
            return ilCache[i].id;
        }
    }
    NPT11_INPUT_ELEM elems[32];
    const char *names[32];
    UINT semIdx[32], regs[32];
    UINT n = 0;
    UINT32 seen = 0;
    for (UINT i = 0; i < curDecl->count; ++i) {
        const D3DVERTEXELEMENT9 *e = &curDecl->elems[i];
        UINT reg = 0xFFFFFFFFu;
        if (progVS) {
            for (UINT r = 0; r < 16; ++r) {
                if ((progVS->inMask & (1u << r)) &&
                    progVS->inUsage[r] == e->Usage &&
                    progVS->inUsageIdx[r] == e->UsageIndex) {
                    reg = r; break;
                }
            }
        } else {
            reg = ff_input_reg(e);
        }
        if (reg >= 16u || (seen & (1u << reg))) continue;
        seen |= (1u << reg);
        elems[n].semantic_name = "ATTRIB";
        elems[n].semantic_index = reg * 4u;
        elems[n].dxgi_format = decl_type_to_dxgi(e->Type);
        elems[n].input_slot = e->Stream;
        elems[n].byte_offset = e->Offset;
        elems[n].slot_class = 0;
        elems[n].step_rate = 0;
        names[n] = "ATTRIB"; semIdx[n] = reg * 4u; regs[n] = reg;
        ++n;
    }
    if (!n) return 0;
    for (UINT i = 1; i < n; ++i) {
        NPT11_INPUT_ELEM te = elems[i]; const char *tn = names[i]; UINT ts = semIdx[i], tr = regs[i];
        UINT j = i;
        while (j > 0 && regs[j - 1] > tr) {
            elems[j] = elems[j - 1]; names[j] = names[j - 1]; semIdx[j] = semIdx[j - 1]; regs[j] = regs[j - 1]; --j;
        }
        elems[j] = te; names[j] = tn; semIdx[j] = ts; regs[j] = tr;
    }
    SIZE_T cbSynth = 0;
    void *pSynth = tritonBuildInputSigDxbc(names, semIdx, regs, n, &cbSynth);
    const void *pUseSig = pSynth ? pSynth : sigDxbc;
    ULONG cbUseSig = pSynth ? (ULONG)cbSynth : (ULONG)cbSig;
    ULONGLONG id = 0;
    BOOL okIl = npt11_create_input_layout(&npt, elems, n, pUseSig, cbUseSig, &id);
    if (pSynth) HeapFree(GetProcessHeap(), 0, pSynth);
    if (okIl && nIl < XP_IL_CACHE_CAP) {
        ilCache[nIl].vdeclHash = curDecl->hash; ilCache[nIl].sigHash = sigHash; ilCache[nIl].id = id; ++nIl;
    }
    if (okIl) { lastIlDeclHash = curDecl->hash; lastIlSigHash = sigHash; lastIlId = id; }
    return okIl ? id : 0;
}

BOOL XpD3D9Device::BindVertexTextures(UINT mask)
{
    if (!mask && !vsTexturesBound) return TRUE;
    ULONGLONG views[XP_VS_SAMPLERS] = { 0 };
    ULONGLONG samplers[XP_VS_SAMPLERS] = { 0 };
    for (UINT s = 0; s < XP_VS_SAMPLERS; ++s) {
        if (!(mask & (1u << s))) continue;
        const UINT slot = XP_PS_SAMPLERS + s;
        XpTexture *texture = textures[slot];
        if (texture && (!curRT || texture != curRT->ownerTex)) {
            if (texture->anyDirty && !texture->FlushDirtyMips()) return FALSE;
            views[s] = texture->srvId;
        }
        if ((sampDirtyMask & (1u << slot)) || !cachedSampId[slot]) {
            cachedSampId[slot] = GetSamplerState(slot);
            if (!cachedSampId[slot]) return FALSE;
            sampDirtyMask &= ~(1u << slot);
        }
        samplers[s] = cachedSampId[slot];
    }
    if (!validBoundState || memcmp(views, boundVsSrvs, sizeof(views)) != 0) {
        if (!npt11_vs_set_srvs(&npt, XP_VS_SAMPLERS, views)) return FALSE;
        memcpy(boundVsSrvs, views, sizeof(views));
    }
    if (mask) vsTexturesBound = true;
    if (!validBoundState || memcmp(samplers, boundVsSamps, sizeof(samplers)) != 0) {
        if (!npt11_vs_set_samplers(&npt, XP_VS_SAMPLERS, samplers)) return FALSE;
        memcpy(boundVsSamps, samplers, sizeof(samplers));
    }
    vsTexturesBound = mask != 0;
    return TRUE;
}

static UINT16 compute_active_ps_in_mask(const XpPS *curPS, const TR9_FF_PS_KEY *fpk)
{
    UINT16 mask = 0;
    if (curPS) {
        mask = curPS->sh.psInLinkMask;
    } else {
        mask |= (UINT16)(1u << TR9_LINK_COLOR0);
        if (fpk->hasSpecular || fpk->specularEnable)
            mask |= (UINT16)(1u << TR9_LINK_COLOR1);
        for (UINT s = 0; s < fpk->numStages && s < 8; ++s)
            mask |= (UINT16)(1u << (TR9_LINK_TEX0 + s));
    }
    if (fpk->fogMode != 0)
        mask |= (UINT16)(1u << TR9_LINK_FOG_PSIZE);
    return mask;
}

BOOL XpD3D9Device::PrepareFloatConstants(FloatConstantBuffers &buffers, const FLOAT *data,
                                           UINT used, UINT capacity, bool sample, ULONGLONG &buffer)
{
    buffer = 0;
    if (!used) return TRUE;
    if (used > capacity) return FALSE;

    UINT slot = 0;
    while (slot < FLOAT_CB_FULL && kSmallFloatCbRegisters[slot] < used)
        ++slot;
    if (slot < FLOAT_CB_FULL && !buffers.ids[slot] &&
        !npt11_create_buffer(&npt, kSmallFloatCbRegisters[slot] * 16,
                            NPT11_USAGE_DEFAULT, NPT11_BIND_CONSTANT_BUFFER, 0, &buffers.ids[slot]))
        slot = FLOAT_CB_FULL;
    buffer = buffers.ids[slot];
    const UINT bit = 1u << slot;
    if (buffers.validMask & bit) return TRUE;
    const UINT bytes = (slot == FLOAT_CB_FULL ? capacity : kSmallFloatCbRegisters[slot]) * 16;
    const LONGLONG ringBefore = sample ? npt.ring_wait_ticks : 0;
    ScopedPerfTimer timer(perfFloatUpload, sample);
    const BOOL uploaded = npt11_update_cb(&npt, buffer, data, bytes);
    timer.Stop();
    if (sample) perfFloatRingTicks += npt.ring_wait_ticks - ringBefore;
    if (uploaded) {
        buffers.validMask |= bit;
        if (perfFrequency.QuadPart) {
            ++perfFloatUploads;
            perfFloatUploadBytes += bytes;
        }
    }
    return uploaded;
}

BOOL XpD3D9Device::PrepareDraw(bool sample) {
    if (!ok || !curDecl) {
        trace_limited(&tracePrepFailCount, 12, "PrepareDraw FAIL: ok=%d curDecl=%p\n", ok, curDecl);
        return FALSE;
    }

    /* Flush any dirty textures before binding */
    for (UINT s = 0; s < 16; ++s) {
        if (textures[s] && textures[s]->anyDirty && !textures[s]->FlushDirtyMips()) {
            trace_limited(&tracePrepFailCount, 12, "PrepareDraw FAIL: FlushDirtyMips slot=%u\n", s);
            return FALSE;
        }
    }

    /* Determine active RT/DS; unbind PS SRVs before switching RT
     * to avoid D3D11 simultaneous RT+SRV hazard during Render-To-Texture. */
    ULONGLONG activeRtv = curRT ? curRT->GetRtv() : rtv;
    UINT activeW = curRT ? curRT->GetW() : width;
    UINT activeH = curRT ? curRT->GetH() : height;
    ULONGLONG activeDsv = (curDS && curDS->GetDsv() && curDS->GetW() == activeW && curDS->GetH() == activeH)
        ? curDS->GetDsv() : 0;
    if (!activeRtv) return FALSE;

    if (!validBoundState || activeRtv != boundRtv || activeDsv != boundDsv) {
        ULONGLONG nullSrvs[16] = { 0 };
        npt11_ps_set_srvs(&npt, 0, boundPsSlots, nullSrvs);
        memset(boundSrvs, 0, sizeof(boundSrvs));
        if (vsTexturesBound) {
            if (!npt11_vs_set_srvs(&npt, XP_VS_SAMPLERS, NULL)) return FALSE;
            memset(boundVsSrvs, 0, sizeof(boundVsSrvs));
        }
        npt11_om_set_rt(&npt, activeRtv, activeDsv);
        boundRtv = activeRtv;
        boundDsv = activeDsv;
    }

    BOOL useProgVS = (curVS != NULL) && !curDecl->hasPosT;
    const UINT vertexTextureMask = useProgVS ? (curVS->sh.usesTexMask & 0xFu) : 0;
    if (!BindVertexTextures(vertexTextureMask)) {
        trace_limited(&tracePrepFailCount, 12, "PrepareDraw FAIL: vertex texture bindings mask=0x%x\n",
                      vertexTextureMask);
        return FALSE;
    }

    /* Build FF keys only when needed (skip decl/tss scans for full programmable VS+PS) */
    TR9_FF_PS_KEY fpk;
    TR9_FF_VS_KEY fvk;
    memset(&fpk, 0, sizeof(fpk));
    memset(&fvk, 0, sizeof(fvk));

    fpk.alphaFunc = ffState.rs[D3DRS_ALPHATESTENABLE] ? (UCHAR)ffState.rs[D3DRS_ALPHAFUNC] : (UCHAR)D3DCMP_ALWAYS;
    fpk.specularEnable = ffState.rs[D3DRS_SPECULARENABLE] ? TRUE : FALSE;
    if (ffState.rs[D3DRS_FOGENABLE]) {
        UINT fm = ffState.rs[D3DRS_FOGTABLEMODE] ? ffState.rs[D3DRS_FOGTABLEMODE] : ffState.rs[D3DRS_FOGVERTEXMODE];
        fpk.fogMode = (UCHAR)(fm & 3u);
        fvk.fogMode = fpk.fogMode;
    }
    if (!useProgVS || !curPS) {
        for (UINT i = 0; i < curDecl->count; ++i) {
            const D3DVERTEXELEMENT9 *e = &curDecl->elems[i];
            if (e->Usage == D3DDECLUSAGE_NORMAL) fvk.hasNormal = TRUE;
            else if (e->Usage == D3DDECLUSAGE_COLOR && e->UsageIndex == 0) fvk.hasDiffuse = TRUE;
            else if (e->Usage == D3DDECLUSAGE_COLOR && e->UsageIndex == 1) fvk.hasSpecular = TRUE;
            else if (e->Usage == D3DDECLUSAGE_TEXCOORD && e->UsageIndex < 8) {
                if (e->UsageIndex + 1 > fvk.numTexCoords) fvk.numTexCoords = (UCHAR)(e->UsageIndex + 1);
                UCHAR comps = 4;
                if (e->Type == D3DDECLTYPE_FLOAT1) comps = 1;
                else if (e->Type == D3DDECLTYPE_FLOAT2) comps = 2;
                else if (e->Type == D3DDECLTYPE_FLOAT3) comps = 3;
                fvk.texInComps[e->UsageIndex] = comps;
            }
        }
        fpk.hasDiffuse = fvk.hasDiffuse;
        fpk.hasSpecular = fvk.hasSpecular;
    }
    if (!curPS) {
        for (UINT s = 0; s < 8; ++s) {
            DWORD cop = tss[s][D3DTSS_COLOROP];
            if (cop == D3DTOP_DISABLE) break;
            BOOL usesTex = arg_uses_texture(tss[s][D3DTSS_COLORARG1]) ||
                           (op_uses_arg2(cop) && arg_uses_texture(tss[s][D3DTSS_COLORARG2])) ||
                           (op_uses_arg0(cop) && arg_uses_texture(tss[s][D3DTSS_COLORARG0]));
            if (usesTex && !textures[s]) break;
            fpk.numStages = (UCHAR)(s + 1);
            fpk.colorOp[s]   = (UCHAR)cop;
            fpk.colorArg0[s] = (UCHAR)tss[s][D3DTSS_COLORARG0];
            fpk.colorArg1[s] = (UCHAR)tss[s][D3DTSS_COLORARG1];
            fpk.colorArg2[s] = (UCHAR)tss[s][D3DTSS_COLORARG2];
            fpk.alphaOp[s]   = (UCHAR)tss[s][D3DTSS_ALPHAOP];
            fpk.alphaArg0[s] = (UCHAR)tss[s][D3DTSS_ALPHAARG0];
            fpk.alphaArg1[s] = (UCHAR)tss[s][D3DTSS_ALPHAARG1];
            fpk.alphaArg2[s] = (UCHAR)tss[s][D3DTSS_ALPHAARG2];
            fpk.resultArg[s] = (tss[s][D3DTSS_RESULTARG] == D3DTA_TEMP) ? 1u : 0u;
            if (textures[s]) {
                if (textures[s]->isVolume) fpk.texDim[s] = 2;
                else if (textures[s]->faces == 6) fpk.texDim[s] = 1;
            }
            if (textures[s] && textures[s]->fi.isOpaque)
                fpk.opaqueTexMask |= (UCHAR)(1u << s);
        }
    }

    const UINT16 activePsInMask = compute_active_ps_in_mask(curPS, &fpk);

    ULONGLONG vsId = 0, psId = 0, sigHash = 0;
    const void *sigDxbc = NULL;
    SIZE_T cbSig = 0;
    TRITON_SHADER9 *progVS = NULL;

    /* 1. Vertex shader */
    if (useProgVS) {
        TR9_VS_KEY vk;
        memset(&vk, 0, sizeof(vk));
        vk.halfPixelOffset = TRUE;
        vk.hasPosT = curDecl->hasPosT;
        vk.psInMask = activePsInMask;
        vk.clipPlaneMask = (UCHAR)(ffState.rs[D3DRS_CLIPPLANEENABLE] & 0x3Fu);
        for (UINT i = 0; i < curDecl->count; ++i) {
            const D3DVERTEXELEMENT9 *e = &curDecl->elems[i];
            UCHAR ct = decl_type_comp_type(e->Type);
            if (!ct) continue;
            for (UINT r = 0; r < 16; ++r) {
                if ((curVS->sh.inMask & (1u << r)) &&
                    curVS->sh.inUsage[r] == e->Usage &&
                    curVS->sh.inUsageIdx[r] == e->UsageIndex) {
                    vk.inputCompType[r] = ct;
                    break;
                }
            }
        }
        UINT floatRegisters = 0;
        if (curVS->lastCacheIdx < curVS->nCache &&
            memcmp(&curVS->cache[curVS->lastCacheIdx].key, &vk, sizeof(vk)) == 0) {
            UINT li = curVS->lastCacheIdx;
            floatRegisters = curVS->cache[li].floatRegisters;
            vsId = curVS->cache[li].id; sigDxbc = curVS->cache[li].dxbc;
            cbSig = curVS->cache[li].cbDxbc; sigHash = curVS->cache[li].sigHash;
        } else {
            for (UINT i = 0; i < curVS->nCache; ++i) {
                if (memcmp(&curVS->cache[i].key, &vk, sizeof(vk)) == 0) {
                    floatRegisters = curVS->cache[i].floatRegisters;
                    vsId = curVS->cache[i].id; sigDxbc = curVS->cache[i].dxbc;
                    cbSig = curVS->cache[i].cbDxbc; sigHash = curVS->cache[i].sigHash;
                    curVS->lastCacheIdx = i;
                    break;
                }
            }
        }
        if (!vsId) {
            SIZE_T cb = 0;
            void *dxbc = tr9_compile_shader_dxbc_parsed(&curVS->sh, &vk, NULL, &cb, &floatRegisters);
            if (dxbc) {
                BOOL anyNonFloat = FALSE;
                unsigned char compReg[32];
                memset(compReg, 0, sizeof(compReg));
                for (UINT r = 0; r < 16; ++r) {
                    if (vk.inputCompType[r] != 0) {
                        anyNonFloat = TRUE;
                        compReg[r] = (vk.inputCompType[r] == 2) ? 2 : 1;
                    }
                }
                if (anyNonFloat) {
                    SIZE_T cbRecon = 0;
                    void *pRecon = tritonReconcileVsInputSig(dxbc, cb, compReg, &cbRecon);
                    if (pRecon) { HeapFree(GetProcessHeap(), 0, dxbc); dxbc = pRecon; cb = cbRecon; }
                }
            }
            if (!dxbc || !npt11_create_vs(&npt, dxbc, (ULONG)cb, &vsId)) {
                trace_limited(&tracePrepFailCount, 12,
                              "PrepareDraw FAIL: create_vs v%u.%u psInMask=0x%x\n",
                              curVS->sh.verMajor, curVS->sh.verMinor, vk.psInMask);
                if (dxbc) HeapFree(GetProcessHeap(), 0, dxbc);
                return FALSE;
            }
            sigDxbc = dxbc; cbSig = cb;
            sigHash = tr9_fnv1a(dxbc, cb < 512 ? cb : 512) ^ curVS->sh.hash;
            if (curVS->nCache >= XP_SHADER_CACHE_CAP) {
                if (curVS->cache[0].id) npt11_release(&npt, curVS->cache[0].id);
                if (curVS->cache[0].dxbc) HeapFree(GetProcessHeap(), 0, curVS->cache[0].dxbc);
                memmove(&curVS->cache[0], &curVS->cache[1], (XP_SHADER_CACHE_CAP - 1) * sizeof(VsCacheEntry));
                curVS->nCache = XP_SHADER_CACHE_CAP - 1;
            }
            curVS->cache[curVS->nCache].key = vk;
            curVS->cache[curVS->nCache].id = vsId;
            curVS->cache[curVS->nCache].sigHash = sigHash;
            curVS->cache[curVS->nCache].dxbc = dxbc;
            curVS->cache[curVS->nCache].cbDxbc = cb;
            curVS->cache[curVS->nCache].floatRegisters = floatRegisters;
            ++curVS->nCache;
        }
        progVS = &curVS->sh;
        ULONGLONG floatBuffer;
        if (!PrepareFloatConstants(vsFloatBuffers, vsConstF, floatRegisters,
                                   TR9_MAX_VS_CONST_F, sample, floatBuffer)) {
            trace_limited(&tracePrepFailCount, 12, "PrepareDraw FAIL: VS float constants\n");
            return FALSE;
        }
        if (vsIntBoolDirty) {
            INT ibBuf[20 * 4];
            pack_int_bool(vsConstI, vsConstB, ibBuf);
            npt11_update_cb(&npt, cbVSIntBool, ibBuf, sizeof(ibBuf));
            vsIntBoolDirty = FALSE;
        }
        if (vsMiscDirty || !validVsMisc) {
            FLOAT vsMisc[8 * 4];
            memset(vsMisc, 0, sizeof(vsMisc));
            vsMisc[0] = 1.0f / (ffState.viewport.Width ? (FLOAT)ffState.viewport.Width : 1.0f);
            vsMisc[1] = -1.0f / (ffState.viewport.Height ? (FLOAT)ffState.viewport.Height : 1.0f);
            memcpy(&vsMisc[4], ffState.clipPlanes, 6 * 16);
            if (!validVsMisc || memcmp(lastVsMisc, vsMisc, sizeof(vsMisc)) != 0) {
                npt11_update_cb(&npt, cbVSMisc, vsMisc, sizeof(vsMisc));
                memcpy(lastVsMisc, vsMisc, sizeof(vsMisc));
                validVsMisc = TRUE;
            }
            vsMiscDirty = FALSE;
        }
        if (floatBuffer && boundVsCb0 != floatBuffer) {
            if (!npt11_vs_set_cb(&npt, 0, floatBuffer)) return FALSE;
            boundVsCb0 = floatBuffer;
        }
        if (boundVsCb1 != cbVSIntBool) { npt11_vs_set_cb(&npt, 1, cbVSIntBool); boundVsCb1 = cbVSIntBool; }
        if (boundVsCb2 != cbVSMisc)    { npt11_vs_set_cb(&npt, 2, cbVSMisc);    boundVsCb2 = cbVSMisc; }
    } else {
        fvk.hasPosT = curDecl->hasPosT;
        fvk.lighting = ffState.rs[D3DRS_LIGHTING] ? TRUE : FALSE;
        fvk.colorVertex = ffState.rs[D3DRS_COLORVERTEX] ? TRUE : FALSE;
        fvk.localViewer = ffState.rs[D3DRS_LOCALVIEWER] ? TRUE : FALSE;
        fvk.normalizeNormals = ffState.rs[D3DRS_NORMALIZENORMALS] ? TRUE : FALSE;
        fvk.specularEnable = fpk.specularEnable;
        fvk.diffuseSrc = (UCHAR)ffState.rs[D3DRS_DIFFUSEMATERIALSOURCE];
        fvk.specularSrc = (UCHAR)ffState.rs[D3DRS_SPECULARMATERIALSOURCE];
        fvk.ambientSrc = (UCHAR)ffState.rs[D3DRS_AMBIENTMATERIALSOURCE];
        fvk.emissiveSrc = (UCHAR)ffState.rs[D3DRS_EMISSIVEMATERIALSOURCE];
        fvk.clipPlaneMask = (UCHAR)(ffState.rs[D3DRS_CLIPPLANEENABLE] & 0x3Fu);
        for (UINT l = 0; l < 8; ++l) {
            if (ffState.lights[l].enabled && ffState.lights[l].defined) {
                fvk.lightMask |= (1u << l);
                fvk.lightTypes[l] = (UCHAR)ffState.lights[l].data.Type;
            }
        }
        for (UINT t = 0; t < 8; ++t) {
            if (fvk.hasPosT && curPS) {
                fvk.texInCoordIdx[t] = (UCHAR)t;
            } else {
                UINT tciRaw = tss[t][D3DTSS_TEXCOORDINDEX];
                fvk.texInCoordIdx[t] = (UCHAR)(tciRaw & 7u);
                fvk.tci[t] = fvk.hasPosT ? 0u : (UCHAR)((tciRaw >> 16) & 3u);
                UINT ttff = tss[t][D3DTSS_TEXTURETRANSFORMFLAGS];
                fvk.texDim[t] = (UCHAR)(ttff & 0xFFu);
                fvk.texProj[t] = (UCHAR)((ttff & D3DTTFF_PROJECTED) ? 1 : 0);
            }
        }
        fvk.numStages = fpk.numStages;
        fvk.psInMask = activePsInMask;
        for (UINT i = 0; i < curDecl->count; ++i) {
            const D3DVERTEXELEMENT9 *e = &curDecl->elems[i];
            UCHAR ct = decl_type_comp_type(e->Type);
            if (!ct) continue;
            UINT reg = ff_input_reg(e);
            if (reg < 12u) fvk.inputCompType[reg] = ct;
        }
        for (UINT i = 0; i < nFfVs; ++i) {
            if (memcmp(&ffVsCache[i].key, &fvk, sizeof(fvk)) == 0) {
                vsId = ffVsCache[i].id; sigDxbc = ffVsCache[i].dxbc;
                cbSig = ffVsCache[i].cbDxbc; sigHash = ffVsCache[i].sigHash;
                break;
            }
        }
        if (!vsId) {
            SIZE_T cb = 0;
            void *dxbc = tr9_test_compile_ff_dxbc(FALSE, &fvk, NULL, &cb);
            if (dxbc) {
                BOOL anyNonFloat = FALSE;
                unsigned char compReg[32];
                memset(compReg, 0, sizeof(compReg));
                for (UINT r = 0; r < 12u; ++r) {
                    if (fvk.inputCompType[r] != 0) {
                        anyNonFloat = TRUE;
                        compReg[r] = (fvk.inputCompType[r] == 2) ? 2 : 1;
                    }
                }
                if (anyNonFloat) {
                    SIZE_T cbRecon = 0;
                    void *pRecon = tritonReconcileVsInputSig(dxbc, cb, compReg, &cbRecon);
                    if (pRecon) { HeapFree(GetProcessHeap(), 0, dxbc); dxbc = pRecon; cb = cbRecon; }
                }
            }
            if (!dxbc || !npt11_create_vs(&npt, dxbc, (ULONG)cb, &vsId)) {
                trace_limited(&tracePrepFailCount, 12, "PrepareDraw FAIL: create_ff_vs psInMask=0x%x\n", fvk.psInMask);
                if (dxbc) HeapFree(GetProcessHeap(), 0, dxbc);
                return FALSE;
            }
            sigDxbc = dxbc; cbSig = cb;
            sigHash = tr9_fnv1a(dxbc, cb < 512 ? cb : 512);
            if (nFfVs >= XP_FF_CACHE_CAP) {
                if (ffVsCache[0].id) npt11_release(&npt, ffVsCache[0].id);
                if (ffVsCache[0].dxbc) HeapFree(GetProcessHeap(), 0, ffVsCache[0].dxbc);
                memmove(&ffVsCache[0], &ffVsCache[1], (XP_FF_CACHE_CAP - 1) * sizeof(FfVsCacheEntry));
                nFfVs = XP_FF_CACHE_CAP - 1;
            }
            ffVsCache[nFfVs].key = fvk; ffVsCache[nFfVs].id = vsId;
            ffVsCache[nFfVs].sigHash = sigHash; ffVsCache[nFfVs].dxbc = dxbc;
            ffVsCache[nFfVs].cbDxbc = cb; ++nFfVs;
        }
        if (ffVsConstDirty || !validFfVsBuf || !validLastFvk || memcmp(&fvk, &lastFvk, sizeof(fvk)) != 0) {
            FLOAT ffBuf[128 * 4];
            tr9_ff_fill_vs_constants(&ffState, &fvk, ffBuf, 128);
            if (!validFfVsBuf || memcmp(lastFfVsBuf, ffBuf, sizeof(ffBuf)) != 0) {
                npt11_update_cb(&npt, cbFFVS, ffBuf, sizeof(ffBuf));
                memcpy(lastFfVsBuf, ffBuf, sizeof(ffBuf));
                validFfVsBuf = TRUE;
            }
            memcpy(&lastFvk, &fvk, sizeof(fvk));
            validLastFvk = TRUE;
            ffVsConstDirty = FALSE;
        }
        if (boundVsCb0 != cbFFVS) { npt11_vs_set_cb(&npt, 0, cbFFVS); boundVsCb0 = cbFFVS; }
    }

    /* 2. Upload cbPSMisc for both FF and programmable PS */
    if (psMiscDirty || !validPsMisc) {
        FLOAT psMisc[12 * 4];
        memset(psMisc, 0, sizeof(psMisc));
        psMisc[0] = (FLOAT)(ffState.rs[D3DRS_ALPHAREF] & 0xFFu) / 255.0f;
        memcpy(&psMisc[1], &ffState.rs[D3DRS_FOGSTART], 4);
        memcpy(&psMisc[2], &ffState.rs[D3DRS_FOGEND], 4);
        memcpy(&psMisc[3], &ffState.rs[D3DRS_FOGDENSITY], 4);
        tr9_color_to_float4(ffState.rs[D3DRS_FOGCOLOR], &psMisc[4]);
        tr9_color_to_float4(ffState.rs[D3DRS_TEXTUREFACTOR], &psMisc[8]);
        for (UINT s = 0; s < 8; ++s)
            tr9_color_to_float4(tss[s][D3DTSS_CONSTANT], &psMisc[(3 + s) * 4]);
        if (!validPsMisc || memcmp(lastPsMisc, psMisc, sizeof(psMisc)) != 0) {
            npt11_update_cb(&npt, cbPSMisc, psMisc, sizeof(psMisc));
            memcpy(lastPsMisc, psMisc, sizeof(psMisc));
            validPsMisc = TRUE;
        }
        psMiscDirty = FALSE;
    }

    /* 3. Pixel shader */
    if (curPS) {
        TR9_PS_KEY pk;
        memset(&pk, 0, sizeof(pk));
        pk.alphaFunc = fpk.alphaFunc;
        pk.fogMode = fpk.fogMode;
        pk.shadeMode = D3DSHADE_GOURAUD;
        pk.rtMask = 1;
        if (curRT) {
            D3DSURFACE_DESC rtDesc;
            if (SUCCEEDED(curRT->GetDesc(&rtDesc)) &&
                (rtDesc.Format == D3DFMT_R16F ||
                 rtDesc.Format == D3DFMT_G16R16F ||
                 rtDesc.Format == D3DFMT_A16B16G16R16F)) {
                pk.fp16RtMask = 1u;
            }
        }
        for (UINT s = 0; s < 16; ++s) {
            if (!(curPS->sh.usesTexMask & (1u << s))) continue;
            if (textures[s]) {
                if (textures[s]->fi.isOpaque) pk.opaqueTexMask |= (UINT16)(1u << s);
                if (curPS->sh.verMajor < 2) {
                    pk.boundTexMask |= (1u << s);
                    if (textures[s]->isVolume) pk.texDimMask |= (2u << (s * 2));
                    else if (textures[s]->faces == 6) pk.texDimMask |= (1u << (s * 2));
                }
            }
        }
        UINT floatRegisters = 0;
        if (curPS->lastCacheIdx < curPS->nCache &&
            memcmp(&curPS->cache[curPS->lastCacheIdx].key, &pk, sizeof(pk)) == 0) {
            floatRegisters = curPS->cache[curPS->lastCacheIdx].floatRegisters;
            psId = curPS->cache[curPS->lastCacheIdx].id;
        } else {
            for (UINT i = 0; i < curPS->nCache; ++i) {
                if (memcmp(&curPS->cache[i].key, &pk, sizeof(pk)) == 0) {
                    floatRegisters = curPS->cache[i].floatRegisters;
                    psId = curPS->cache[i].id;
                    curPS->lastCacheIdx = i;
                    break;
                }
            }
        }
        if (!psId) {
            SIZE_T cb = 0;
            void *dxbc = tr9_compile_shader_dxbc_parsed(&curPS->sh, NULL, &pk, &cb, &floatRegisters);
            if (!dxbc) return FALSE;
            BOOL okPs = npt11_create_ps(&npt, dxbc, (ULONG)cb, &psId);
            HeapFree(GetProcessHeap(), 0, dxbc);
            if (!okPs) {
                trace_limited(&tracePrepFailCount, 12,
                              "PrepareDraw FAIL: create_ps v%u.%u psInMask=0x%x\n",
                              curPS->sh.verMajor, curPS->sh.verMinor, curPS->sh.psInLinkMask);
                return FALSE;
            }
            if (curPS->nCache >= XP_SHADER_CACHE_CAP) {
                if (curPS->cache[0].id) npt11_release(&npt, curPS->cache[0].id);
                memmove(&curPS->cache[0], &curPS->cache[1], (XP_SHADER_CACHE_CAP - 1) * sizeof(PsCacheEntry));
                curPS->nCache = XP_SHADER_CACHE_CAP - 1;
            }
            curPS->cache[curPS->nCache].key = pk; curPS->cache[curPS->nCache].id = psId;
            curPS->cache[curPS->nCache].floatRegisters = floatRegisters;
            ++curPS->nCache;
        }
        ULONGLONG floatBuffer;
        if (!PrepareFloatConstants(psFloatBuffers, psConstF, floatRegisters,
                                   TR9_MAX_PS_CONST_F, sample, floatBuffer)) {
            trace_limited(&tracePrepFailCount, 12, "PrepareDraw FAIL: PS float constants\n");
            return FALSE;
        }
        if (psIntBoolDirty) {
            INT ibBuf[20 * 4];
            pack_int_bool(psConstI, psConstB, ibBuf);
            npt11_update_cb(&npt, cbPSIntBool, ibBuf, sizeof(ibBuf));
            psIntBoolDirty = FALSE;
        }
        if (floatBuffer && boundPsCb0 != floatBuffer) {
            if (!npt11_ps_set_cb(&npt, 0, floatBuffer)) return FALSE;
            boundPsCb0 = floatBuffer;
        }
        if (boundPsCb1 != cbPSIntBool) { npt11_ps_set_cb(&npt, 1, cbPSIntBool); boundPsCb1 = cbPSIntBool; }
        if (boundPsCb2 != cbPSMisc)    { npt11_ps_set_cb(&npt, 2, cbPSMisc);    boundPsCb2 = cbPSMisc; }
    } else {
        for (UINT i = 0; i < nFfPs; ++i) {
            if (memcmp(&ffPsCache[i].key, &fpk, sizeof(fpk)) == 0) { psId = ffPsCache[i].id; break; }
        }
        if (!psId) {
            SIZE_T cb = 0;
            void *dxbc = tr9_test_compile_ff_dxbc(TRUE, NULL, &fpk, &cb);
            if (!dxbc) return FALSE;
            BOOL okPs = npt11_create_ps(&npt, dxbc, (ULONG)cb, &psId);
            HeapFree(GetProcessHeap(), 0, dxbc);
            if (!okPs) {
                trace_limited(&tracePrepFailCount, 12, "PrepareDraw FAIL: create_ff_ps stages=%u\n", fpk.numStages);
                return FALSE;
            }
            if (nFfPs >= XP_FF_CACHE_CAP) {
                if (ffPsCache[0].id) npt11_release(&npt, ffPsCache[0].id);
                memmove(&ffPsCache[0], &ffPsCache[1], (XP_FF_CACHE_CAP - 1) * sizeof(FfPsCacheEntry));
                nFfPs = XP_FF_CACHE_CAP - 1;
            }
            ffPsCache[nFfPs].key = fpk; ffPsCache[nFfPs].id = psId; ++nFfPs;
        }
        if (boundPsCb2 != cbPSMisc) { npt11_ps_set_cb(&npt, 2, cbPSMisc); boundPsCb2 = cbPSMisc; }
    }

    ULONGLONG ilId = GetInputLayout(sigDxbc, cbSig, sigHash, progVS);
    if (!ilId) {
        trace_limited(&tracePrepFailCount, 12, "PrepareDraw FAIL: GetInputLayout useProgVS=%d\n", useProgVS);
        return FALSE;
    }

    /* 4. Bind SRVs & Samplers for active slots (only send when changed) */
    UINT16 activeMask = curPS
        ? (UINT16)curPS->sh.usesTexMask
        : (UINT16)((fpk.numStages >= 8u) ? 0xFFu : ((1u << fpk.numStages) - 1u));
    const UINT activePsSlots = (activeMask & 0xFF00u) ? 16u : 8u;
    // Clear upper SRVs when returning to fixed function or a shader with fewer slots.
    const UINT slots = (activePsSlots > boundPsSlots) ? activePsSlots : boundPsSlots;
    const SIZE_T slotBytes = slots * sizeof(ULONGLONG);
    ULONGLONG srvs[16];
    ULONGLONG samps[16];
    for (UINT s = 0; s < slots; ++s) {
        if (activeMask & (1u << s)) {
            srvs[s] = textures[s] ? textures[s]->srvId : 0ULL;
            if ((sampDirtyMask & (1u << s)) || !cachedSampId[s]) {
                cachedSampId[s] = GetSamplerState(s);
                sampDirtyMask &= ~(1u << s);
            }
            samps[s] = cachedSampId[s];
        } else {
            srvs[s] = 0;
            samps[s] = boundSamps[s];
        }
    }
    if (!validBoundState || memcmp(srvs, boundSrvs, slotBytes) != 0) {
        npt11_ps_set_srvs(&npt, 0, slots, srvs);
        memcpy(boundSrvs, srvs, slotBytes);
    }
    if (activeMask && (!validBoundState || memcmp(samps, boundSamps, slotBytes) != 0)) {
        npt11_ps_set_samplers(&npt, 0, slots, samps);
        memcpy(boundSamps, samps, slotBytes);
    }
    boundPsSlots = activePsSlots;

    NPT11_VIEWPORT vp;
    vp.top_left_x = (float)ffState.viewport.X;
    vp.top_left_y = (float)ffState.viewport.Y;
    vp.width = (float)ffState.viewport.Width;
    vp.height = (float)ffState.viewport.Height;
    vp.min_depth = ffState.viewport.MinZ;
    vp.max_depth = ffState.viewport.MaxZ;

    BOOL hasActiveDsv = (activeDsv != 0);
    if (rsDirty || !cachedRsId) {
        cachedRsId = GetRsState();
        rsDirty = FALSE;
    }
    if (dsDirty || !cachedDsId || hasActiveDsv != lastHasActiveDsv) {
        cachedDsId = GetDsState(hasActiveDsv);
        lastHasActiveDsv = hasActiveDsv;
        dsDirty = FALSE;
    }
    if (bsDirty || !cachedBsId) {
        cachedBsId = GetBlendState();
        bsDirty = FALSE;
    }
    ULONGLONG rsId = cachedRsId;
    ULONGLONG dsId = cachedDsId;
    ULONG sref = ffState.rs[D3DRS_STENCILREF];
    ULONGLONG bsId = cachedBsId;
    float bf[4];
    tr9_color_to_float4(ffState.rs[D3DRS_BLENDFACTOR], bf);

    if (!validBoundState || rsId != boundRs) {
        npt11_rs_set_state(&npt, rsId);
        boundRs = rsId;
    }
    if (!validBoundState || memcmp(&scissorRect, &boundScissor, sizeof(RECT)) != 0) {
        npt11_rs_set_scissor(&npt, scissorRect.left, scissorRect.top, scissorRect.right, scissorRect.bottom);
        boundScissor = scissorRect;
    }
    if (!validBoundState || dsId != boundDs || sref != boundStencilRef) {
        npt11_om_set_ds(&npt, dsId, sref);
        boundDs = dsId;
        boundStencilRef = sref;
    }
    if (!validBoundState || bsId != boundBs || memcmp(bf, boundBlendFactor, sizeof(bf)) != 0) {
        npt11_om_set_blend(&npt, bsId, bf, 0xFFFFFFFFUL);
        boundBs = bsId;
        memcpy(boundBlendFactor, bf, sizeof(bf));
    }
    if (!validBoundState || memcmp(&vp, &boundVp, sizeof(vp)) != 0) {
        npt11_rs_set_viewport(&npt, &vp);
        boundVp = vp;
    }
    if (!validBoundState || ilId != boundIl) {
        npt11_ia_set_il(&npt, ilId);
        boundIl = ilId;
    }
    if (!validBoundState || vsId != boundVs) {
        npt11_vs_set_shader(&npt, vsId);
        boundVs = vsId;
    }
    if (!validBoundState || psId != boundPs) {
        npt11_ps_set_shader(&npt, psId);
        boundPs = psId;
    }
    validBoundState = TRUE;
    return TRUE;
}

BOOL XpD3D9Device::ExpandFanIndices(UINT primCount, UINT startV, BOOL is32) {
    UINT ic = primCount * 3u;
    if (is32) {
        if (ic * 4u > XP_MAX_UP_IB_BYTES) return FALSE;
        UINT *idx = (UINT *)HeapAlloc(GetProcessHeap(), 0, ic * 4u);
        if (!idx) return FALSE;
        for (UINT i = 0; i < primCount; ++i) {
            idx[i * 3 + 0] = startV;
            idx[i * 3 + 1] = startV + i + 1u;
            idx[i * 3 + 2] = startV + i + 2u;
        }
        BOOL okU = npt11_update_subresource(&npt, upIB, idx, ic * 4u);
        HeapFree(GetProcessHeap(), 0, idx);
        return okU;
    } else {
        if (ic * 2u > XP_MAX_UP_IB_BYTES) return FALSE;
        USHORT *idx = (USHORT *)HeapAlloc(GetProcessHeap(), 0, ic * 2u);
        if (!idx) return FALSE;
        for (UINT i = 0; i < primCount; ++i) {
            idx[i * 3 + 0] = (USHORT)startV;
            idx[i * 3 + 1] = (USHORT)(startV + i + 1u);
            idx[i * 3 + 2] = (USHORT)(startV + i + 2u);
        }
        BOOL okU = npt11_update_subresource(&npt, upIB, idx, ic * 2u);
        HeapFree(GetProcessHeap(), 0, idx);
        return okU;
    }
}

BOOL XpD3D9Device::ExpandIndexedFan(const void *idxSrc, UINT startI, UINT primCount, BOOL is32) {
    UINT ic = primCount * 3u;
    if (!idxSrc || !primCount) return FALSE;
    if (is32) {
        if (ic * 4u > XP_MAX_UP_IB_BYTES) return FALSE;
        const UINT *src = (const UINT *)idxSrc + startI;
        UINT *dst = (UINT *)HeapAlloc(GetProcessHeap(), 0, ic * 4u);
        if (!dst) return FALSE;
        for (UINT i = 0; i < primCount; ++i) {
            dst[i * 3 + 0] = src[0];
            dst[i * 3 + 1] = src[i + 1u];
            dst[i * 3 + 2] = src[i + 2u];
        }
        BOOL okU = npt11_update_subresource(&npt, upIB, dst, ic * 4u);
        HeapFree(GetProcessHeap(), 0, dst);
        return okU;
    } else {
        if (ic * 2u > XP_MAX_UP_IB_BYTES) return FALSE;
        const USHORT *src = (const USHORT *)idxSrc + startI;
        USHORT *dst = (USHORT *)HeapAlloc(GetProcessHeap(), 0, ic * 2u);
        if (!dst) return FALSE;
        for (UINT i = 0; i < primCount; ++i) {
            dst[i * 3 + 0] = src[0];
            dst[i * 3 + 1] = src[i + 1u];
            dst[i * 3 + 2] = src[i + 2u];
        }
        BOOL okU = npt11_update_subresource(&npt, upIB, dst, ic * 2u);
        HeapFree(GetProcessHeap(), 0, dst);
        return okU;
    }
}

STDMETHODIMP XpD3D9Device::Clear(DWORD, const D3DRECT *, DWORD Flags, D3DCOLOR Color, float Z, DWORD Stencil) {
    if (!ok) return D3DERR_DEVICELOST;
    ULONGLONG activeRtv = curRT ? curRT->GetRtv() : rtv;
    UINT activeW = curRT ? curRT->GetW() : width;
    UINT activeH = curRT ? curRT->GetH() : height;
    if ((Flags & D3DCLEAR_TARGET) && activeRtv) {
        float rgba[4];
        tr9_color_to_float4(Color, rgba);
        npt11_clear_rtv(&npt, activeRtv, rgba);
    }
    if (curDS && curDS->GetDsv() && curDS->GetW() == activeW && curDS->GetH() == activeH &&
        (Flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL))) {
        ULONG f = 0;
        if (Flags & D3DCLEAR_ZBUFFER) f |= NPT11_CLEAR_DEPTH;
        if (Flags & D3DCLEAR_STENCIL) f |= NPT11_CLEAR_STENCIL;
        npt11_clear_dsv(&npt, curDS->GetDsv(), f, Z, Stencil);
    }
    return D3D_OK;
}

bool XpD3D9Device::SampleDrawTiming()
{
    // Sample sparsely so querying the guest clock does not dominate the draw path.
    return perfFrequency.QuadPart != 0 && (++perfDrawCalls % 31u) == 0;
}

BOOL XpD3D9Device::SubmitDraw(UINT vertices, UINT start, bool sample)
{
    ScopedPerfTimer timer(perfEnqueue, sample);
    return npt11_draw(&npt, vertices, start);
}

BOOL XpD3D9Device::SubmitIndexedDraw(UINT indices, UINT start, INT base, bool sample)
{
    ScopedPerfTimer timer(perfEnqueue, sample);
    return npt11_draw_indexed(&npt, indices, start, base);
}

void XpD3D9Device::CaptureDrawTail(D3DPRIMITIVETYPE pt, UINT prims, UINT first, INT base,
                                  const void *indices, UINT indexBytes, UINT indexSize,
                                  const void *vertices, UINT vertexBytes, UINT stride)
{
    DrawTailEntry &entry = drawTail[tailEntries++ % DRAW_TAIL_COUNT];
    memset(&entry, 0, sizeof(entry));
    entry.api = g_lastApi;
    entry.number = drawCount + 1;
    entry.topology = pt;
    entry.prims = prims;
    entry.rtv = boundRtv;
    entry.dsv = boundDsv;
    entry.vs = boundVs;
    entry.ps = boundPs;
    entry.viewport = ffState.viewport;
    entry.scissor = scissorRect;
    for (UINT i = 0; i < sizeof(kDrawTailStates) / sizeof(kDrawTailStates[0]); ++i)
        entry.states[i] = ffState.rs[kDrawTailStates[i]];
    entry.colorOp = tss[0][D3DTSS_COLOROP]; entry.colorArg1 = tss[0][D3DTSS_COLORARG1];
    entry.colorArg2 = tss[0][D3DTSS_COLORARG2];
    entry.alphaOp = tss[0][D3DTSS_ALPHAOP]; entry.alphaArg1 = tss[0][D3DTSS_ALPHAARG1];
    entry.alphaArg2 = tss[0][D3DTSS_ALPHAARG2];
    entry.textureFactor = ffState.rs[D3DRS_TEXTUREFACTOR];
    for (UINT i = 0; i < XP_SAMPLERS; ++i) {
        if (!textures[i]) continue;
        XpTexture *tex = textures[i];
        DrawTailTexture &record = entry.textures[i];
        record.id = tex->texId;
        record.srv = i < XP_PS_SAMPLERS ? boundSrvs[i] : boundVsSrvs[i - XP_PS_SAMPLERS];
        record.format = tex->fmt; record.width = tex->width; record.height = tex->height;
        record.levels = tex->levels; record.usage = tex->usage;
        record.minFilter = sampState[i][D3DSAMP_MINFILTER];
        record.magFilter = sampState[i][D3DSAMP_MAGFILTER];
        record.mipFilter = sampState[i][D3DSAMP_MIPFILTER];
        record.srgb = sampState[i][D3DSAMP_SRGBTEXTURE];
    }
    entry.posT = curDecl->hasPosT != FALSE;
    entry.elementCount = curDecl->count < 12 ? curDecl->count : 12;
    memcpy(entry.elements, curDecl->elems, entry.elementCount * sizeof(entry.elements[0]));
    if (!vertices && curVB[0] && curVB[0]->shadow && curVBOffset[0] < curVB[0]->length) {
        vertices = curVB[0]->shadow + curVBOffset[0];
        vertexBytes = curVB[0]->length - curVBOffset[0];
        stride = curVBStride[0];
    }
    entry.stride = stride;
    if (!vertices || !stride) return;
    const UINT count = prim_vert_count(pt, prims);
    for (UINT i = 0; i < count && i < DRAW_TAIL_VERTICES; ++i) {
        LONGLONG vertex = (LONGLONG)first + i;
        if (indices) {
            const ULONGLONG offset = (ULONGLONG)vertex * indexSize;
            if (!indexSize || offset + indexSize > indexBytes) break;
            DWORD index = 0;
            memcpy(&index, (const BYTE *)indices + (UINT)offset, indexSize);
            vertex = (LONGLONG)base + index;
        }
        if (vertex < 0) continue;
        const ULONGLONG offset = (ULONGLONG)vertex * stride;
        const UINT bytes = stride < DRAW_TAIL_BYTES ? stride : DRAW_TAIL_BYTES;
        if (offset > vertexBytes || bytes > vertexBytes - offset) continue;
        const UINT slot = entry.count++;
        entry.vertex[slot] = (UINT)vertex;
        entry.bytes[slot] = bytes;
        memcpy(entry.data[slot], (const BYTE *)vertices + (UINT)offset, bytes);
    }
}

void XpD3D9Device::FinishDrawTail()
{
    if (!tailEnabled) return;
    static bool autoCaptured = false;
    const bool keyDown = hwnd == GetForegroundWindow() && (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (tailArmed) {
        const UINT kept = tailEntries < DRAW_TAIL_COUNT ? tailEntries : DRAW_TAIL_COUNT;
        trace_adapter("[drawtail] frame=%u draws=%u kept=%u\n", presentCount, tailEntries, kept);
        for (UINT i = tailEntries - kept; i < tailEntries; ++i) {
            const DrawTailEntry &d = drawTail[i % DRAW_TAIL_COUNT];
            trace_adapter("[drawtail] draw=%u %s topology=%u prims=%u stride0=%u posT=%u rtv=%I64x dsv=%I64x vs=%I64x ps=%I64x\n",
                          d.number, d.api, d.topology, d.prims, d.stride, (UINT)d.posT, d.rtv, d.dsv, d.vs, d.ps);
            trace_adapter("  z=%lu zwrite=%lu zfunc=%lu blend=%lu src=%lu dst=%lu blendOp=%lu alphaTest=%lu alphaFunc=%lu alphaRef=%lu colorWrite=0x%lx stencil=%lu scissor=%lu srgbWrite=%lu separateAlpha=%lu srcAlpha=%lu dstAlpha=%lu alphaOp=%lu\n",
                          d.states[0], d.states[1], d.states[2], d.states[3], d.states[4], d.states[5],
                          d.states[6], d.states[7], d.states[8], d.states[9], d.states[10], d.states[11],
                          d.states[12], d.states[13], d.states[14], d.states[15], d.states[16], d.states[17]);
            trace_adapter("  viewport=%lu,%lu %lux%lu z=%g..%g scissorRect=%ld,%ld..%ld,%ld\n",
                          d.viewport.X, d.viewport.Y, d.viewport.Width, d.viewport.Height, d.viewport.MinZ,
                          d.viewport.MaxZ, d.scissor.left, d.scissor.top, d.scissor.right, d.scissor.bottom);
            trace_adapter("  tss0 colorOp=%lu colorArg1=0x%lx colorArg2=0x%lx alphaOp=%lu alphaArg1=0x%lx alphaArg2=0x%lx textureFactor=0x%08lx\n",
                          d.colorOp, d.colorArg1, d.colorArg2, d.alphaOp, d.alphaArg1, d.alphaArg2, d.textureFactor);
            for (UINT s = 0; s < XP_SAMPLERS; ++s) {
                const DrawTailTexture &t = d.textures[s];
                if (t.id) trace_adapter("  tex %s%u id=%I64x boundSrv=%I64x fmt=%u %ux%u levels=%u usage=0x%lx min=%lu mag=%lu mip=%lu srgb=%lu\n",
                    s < XP_PS_SAMPLERS ? "PS" : "VS", s < XP_PS_SAMPLERS ? s : s - XP_PS_SAMPLERS,
                    t.id, t.srv, t.format, t.width, t.height, t.levels, t.usage, t.minFilter, t.magFilter,
                    t.mipFilter, t.srgb);
            }
            for (UINT v = 0; v < d.elementCount; ++v) {
                const D3DVERTEXELEMENT9 &e = d.elements[v];
                trace_adapter("  decl stream=%u offset=%u type=%u usage=%u:%u\n", (UINT)e.Stream,
                              (UINT)e.Offset, (UINT)e.Type, (UINT)e.Usage, (UINT)e.UsageIndex);
            }
            for (UINT v = 0; v < d.count; ++v) {
                static const char hex[] = "0123456789abcdef";
                char raw[DRAW_TAIL_BYTES * 2 + 1];
                for (UINT b = 0; b < d.bytes[v]; ++b) {
                    raw[b * 2] = hex[d.data[v][b] >> 4];
                    raw[b * 2 + 1] = hex[d.data[v][b] & 15u];
                }
                raw[d.bytes[v] * 2] = '\0';
                trace_adapter("  vertex stream=0 index=%u bytes=%s\n", d.vertex[v], raw);
            }
        }
        trace_adapter("[drawtail] end frame=%u\n", presentCount);
        tailArmed = false;
    }
    tailBusyFrames = (drawCount - tailDrawMark >= 100) ? tailBusyFrames + 1 : 0;
    tailDrawMark = drawCount;
    if ((!autoCaptured && tailBusyFrames >= 3) || (keyDown && !tailKeyDown)) {
        if (!drawTail) drawTail = (DrawTailEntry *)malloc(DRAW_TAIL_COUNT * sizeof(DrawTailEntry));
        if (drawTail) {
            tailEntries = 0;
            tailArmed = true;
            autoCaptured = true;
        }
    }
    tailKeyDown = keyDown;
}

STDMETHODIMP XpD3D9Device::DrawPrimitive(D3DPRIMITIVETYPE pt, UINT startV, UINT primCount) {
    const bool sample = SampleDrawTiming();
    ScopedPerfTimer timer(perfDraw, sample);
    g_lastApi = "DrawPrimitive";
    if (!curVB[0] || !primCount) return D3DERR_INVALIDCALL;
    for (UINT s = 0; s < XP_MAX_STREAMS; ++s) {
        if (curVB[s] && !curVB[s]->FlushDirty()) {
            trace_limited(&traceDrawFailCount, 8, "DrawPrimitive FAIL: VB FlushDirty slot=%u\n", s);
            return D3DERR_INVALIDCALL;
        }
    }
    if (!PrepareDraw(sample)) return D3DERR_INVALIDCALL;
    if (tailArmed) CaptureDrawTail(pt, primCount, startV, 0, NULL, 0, 0);
    if (drawCount++ == 0) {
        trace_adapter("First Draw (DP pt=%u prims=%u progVS=%d progPS=%d)\n",
                      (unsigned)pt, primCount, curVS != NULL, curPS != NULL);
    }
    for (UINT s = 0; s < XP_MAX_STREAMS; ++s) {
        if (curVB[s] && (boundVb[s] != curVB[s]->id || boundVbStride[s] != curVBStride[s] || boundVbOff[s] != curVBOffset[s])) {
            npt11_ia_set_vb(&npt, s, curVB[s]->id, curVBStride[s], curVBOffset[s]);
            boundVb[s] = curVB[s]->id; boundVbStride[s] = curVBStride[s]; boundVbOff[s] = curVBOffset[s];
        }
    }
    if (pt == D3DPT_TRIANGLEFAN) {
        if (!ExpandFanIndices(primCount, startV, FALSE)) {
            trace_limited(&traceDrawFailCount, 8, "DrawPrimitive FAIL: ExpandFanIndices\n");
            return D3DERR_INVALIDCALL;
        }
        if (boundIb != upIB || boundIbFmt != NPT11_DXGI_R16_UINT) {
            npt11_ia_set_ib(&npt, upIB, NPT11_DXGI_R16_UINT, 0);
            boundIb = upIB; boundIbFmt = NPT11_DXGI_R16_UINT;
        }
        if (boundTopo != 4) { npt11_ia_set_topology(&npt, 4); boundTopo = 4; }
        SubmitIndexedDraw(primCount * 3u, 0, 0, sample);
        return D3D_OK;
    }
    ULONG topo = map_topology(pt);
    if (boundTopo != topo) { npt11_ia_set_topology(&npt, topo); boundTopo = topo; }
    if (!SubmitDraw(prim_vert_count(pt, primCount), startV, sample)) {
        trace_limited(&traceDrawFailCount, 8, "DrawPrimitive FAIL: ring submit\n");
        return D3DERR_INVALIDCALL;
    }
    return D3D_OK;
}

STDMETHODIMP XpD3D9Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE pt, INT baseV, UINT, UINT, UINT startI, UINT primCount) {
    const bool sample = SampleDrawTiming();
    ScopedPerfTimer timer(perfDraw, sample);
    g_lastApi = "DrawIndexedPrimitive";
    if (!curVB[0] || !curIB || !primCount) return D3DERR_INVALIDCALL;
    for (UINT s = 0; s < XP_MAX_STREAMS; ++s) {
        if (curVB[s] && !curVB[s]->FlushDirty()) {
            trace_limited(&traceDrawFailCount, 8, "DrawIndexedPrimitive FAIL: VB FlushDirty slot=%u\n", s);
            return D3DERR_INVALIDCALL;
        }
    }
    if (!curIB->FlushDirty()) {
        trace_limited(&traceDrawFailCount, 8, "DrawIndexedPrimitive FAIL: IB FlushDirty\n");
        return D3DERR_INVALIDCALL;
    }
    if (!PrepareDraw(sample)) return D3DERR_INVALIDCALL;
    if (tailArmed) CaptureDrawTail(pt, primCount, startI, baseV, curIB->shadow, curIB->length,
                                  curIB->fmt == D3DFMT_INDEX32 ? 4 : 2);
    if (drawCount++ == 0) {
        trace_adapter("First Draw (DIP pt=%u prims=%u progVS=%d progPS=%d)\n",
                      (unsigned)pt, primCount, curVS != NULL, curPS != NULL);
    }
    for (UINT s = 0; s < XP_MAX_STREAMS; ++s) {
        if (curVB[s] && (boundVb[s] != curVB[s]->id || boundVbStride[s] != curVBStride[s] || boundVbOff[s] != curVBOffset[s])) {
            npt11_ia_set_vb(&npt, s, curVB[s]->id, curVBStride[s], curVBOffset[s]);
            boundVb[s] = curVB[s]->id; boundVbStride[s] = curVBStride[s]; boundVbOff[s] = curVBOffset[s];
        }
    }
    ULONG ibFmt = (curIB->fmt == D3DFMT_INDEX32) ? NPT11_DXGI_R32_UINT : NPT11_DXGI_R16_UINT;
    if (pt == D3DPT_TRIANGLEFAN) {
        static UINT s_dipFan = 0;
        trace_limited(&s_dipFan, 4, "DIP TRIANGLEFAN prims=%u startI=%u is32=%d\n",
                      primCount, startI, curIB->fmt == D3DFMT_INDEX32);
        if (!ExpandIndexedFan(curIB->shadow, startI, primCount, curIB->fmt == D3DFMT_INDEX32)) {
            trace_limited(&traceDrawFailCount, 8, "DrawIndexedPrimitive FAIL: ExpandIndexedFan prims=%u\n", primCount);
            return D3DERR_INVALIDCALL;
        }
        if (boundIb != upIB || boundIbFmt != ibFmt) {
            npt11_ia_set_ib(&npt, upIB, ibFmt, 0);
            boundIb = upIB; boundIbFmt = ibFmt;
        }
        if (boundTopo != 4) { npt11_ia_set_topology(&npt, 4); boundTopo = 4; }
        if (!SubmitIndexedDraw(primCount * 3u, 0, baseV, sample)) {
            trace_limited(&traceDrawFailCount, 8, "DrawIndexedPrimitive FAN FAIL: ring submit\n");
            return D3DERR_INVALIDCALL;
        }
        return D3D_OK;
    }
    if (boundIb != curIB->id || boundIbFmt != ibFmt) {
        npt11_ia_set_ib(&npt, curIB->id, ibFmt, 0);
        boundIb = curIB->id; boundIbFmt = ibFmt;
    }
    ULONG topo = map_topology(pt);
    if (boundTopo != topo) { npt11_ia_set_topology(&npt, topo); boundTopo = topo; }
    if (!SubmitIndexedDraw(prim_vert_count(pt, primCount), startI, baseV, sample)) {
        trace_limited(&traceDrawFailCount, 8, "DrawIndexedPrimitive FAIL: ring submit\n");
        return D3DERR_INVALIDCALL;
    }
    return D3D_OK;
}

STDMETHODIMP XpD3D9Device::DrawPrimitiveUP(D3DPRIMITIVETYPE pt, UINT primCount, const void *pVerts, UINT stride) {
    const bool sample = SampleDrawTiming();
    ScopedPerfTimer timer(perfDraw, sample);
    g_lastApi = "DrawPrimitiveUP";
    UINT vc = prim_vert_count(pt, primCount);
    ULONG bytes = vc * stride;
    if (!pVerts || !vc || !stride || bytes > XP_MAX_UP_VB_BYTES) {
        trace_limited(&traceDrawFailCount, 8, "DrawPrimitiveUP FAIL: bytes=%lu stride=%u vc=%u\n", bytes, stride, vc);
        return D3DERR_INVALIDCALL;
    }
    if (!npt11_update_subresource(&npt, upVB, pVerts, bytes)) return D3DERR_INVALIDCALL;
    if (!PrepareDraw(sample)) return D3DERR_INVALIDCALL;
    if (tailArmed) CaptureDrawTail(pt, primCount, 0, 0, NULL, 0, 0, pVerts, bytes, stride);
    if (drawCount++ == 0) {
        trace_adapter("First Draw (DPUP pt=%u prims=%u progVS=%d progPS=%d)\n",
                      (unsigned)pt, primCount, curVS != NULL, curPS != NULL);
    }
    if (boundVb[0] != upVB || boundVbStride[0] != stride || boundVbOff[0] != 0) {
        npt11_ia_set_vb(&npt, 0, upVB, stride, 0);
        boundVb[0] = upVB; boundVbStride[0] = stride; boundVbOff[0] = 0;
    }
    if (pt == D3DPT_TRIANGLEFAN) {
        if (!ExpandFanIndices(primCount, 0, FALSE)) return D3DERR_INVALIDCALL;
        if (boundIb != upIB || boundIbFmt != NPT11_DXGI_R16_UINT) {
            npt11_ia_set_ib(&npt, upIB, NPT11_DXGI_R16_UINT, 0);
            boundIb = upIB; boundIbFmt = NPT11_DXGI_R16_UINT;
        }
        if (boundTopo != 4) { npt11_ia_set_topology(&npt, 4); boundTopo = 4; }
        SubmitIndexedDraw(primCount * 3u, 0, 0, sample);
        return D3D_OK;
    }
    ULONG topo = map_topology(pt);
    if (boundTopo != topo) { npt11_ia_set_topology(&npt, topo); boundTopo = topo; }
    SubmitDraw(vc, 0, sample);
    return D3D_OK;
}

STDMETHODIMP XpD3D9Device::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE pt, UINT minV, UINT numV, UINT primCount,
                                                  const void *pIdx, D3DFORMAT idxFmt, const void *pVerts, UINT stride) {
    const bool sample = SampleDrawTiming();
    ScopedPerfTimer timer(perfDraw, sample);
    g_lastApi = "DrawIndexedPrimitiveUP";
    UINT ic = prim_vert_count(pt, primCount);
    ULONG vbytes = (minV + numV) * stride;
    ULONG ibytes = ic * ((idxFmt == D3DFMT_INDEX32) ? 4u : 2u);
    if (!pVerts || !pIdx || !ic || !vbytes || vbytes > XP_MAX_UP_VB_BYTES || ibytes > XP_MAX_UP_IB_BYTES) {
        trace_limited(&traceDrawFailCount, 8,
                      "DrawIndexedPrimitiveUP FAIL: minV=%u numV=%u stride=%u vbytes=%lu ibytes=%lu\n",
                      minV, numV, stride, vbytes, ibytes);
        return D3DERR_INVALIDCALL;
    }
    if (!npt11_update_subresource(&npt, upVB, pVerts, vbytes)) return D3DERR_INVALIDCALL;
    const UINT indexSize = idxFmt == D3DFMT_INDEX32 ? 4 : 2;
    if (pt == D3DPT_TRIANGLEFAN) {
        static UINT s_dipupFan = 0;
        trace_limited(&s_dipupFan, 4, "DIPUP TRIANGLEFAN prims=%u minV=%u numV=%u is32=%d\n",
                      primCount, minV, numV, idxFmt == D3DFMT_INDEX32);
        if (!ExpandIndexedFan(pIdx, 0, primCount, idxFmt == D3DFMT_INDEX32)) {
            trace_limited(&traceDrawFailCount, 8, "DrawIndexedPrimitiveUP FAIL: ExpandIndexedFan\n");
            return D3DERR_INVALIDCALL;
        }
        if (!PrepareDraw(sample)) return D3DERR_INVALIDCALL;
        if (tailArmed) CaptureDrawTail(pt, primCount, 0, 0, pIdx, ibytes, indexSize, pVerts, vbytes, stride);
        if (drawCount++ == 0) {
            trace_adapter("First Draw (DIPUP-FAN pt=%u prims=%u progVS=%d progPS=%d)\n",
                          (unsigned)pt, primCount, curVS != NULL, curPS != NULL);
        }
        if (boundVb[0] != upVB || boundVbStride[0] != stride || boundVbOff[0] != 0) {
            npt11_ia_set_vb(&npt, 0, upVB, stride, 0);
            boundVb[0] = upVB; boundVbStride[0] = stride; boundVbOff[0] = 0;
        }
        ULONG ibFmt = (idxFmt == D3DFMT_INDEX32) ? NPT11_DXGI_R32_UINT : NPT11_DXGI_R16_UINT;
        if (boundIb != upIB || boundIbFmt != ibFmt) {
            npt11_ia_set_ib(&npt, upIB, ibFmt, 0);
            boundIb = upIB; boundIbFmt = ibFmt;
        }
        if (boundTopo != 4) { npt11_ia_set_topology(&npt, 4); boundTopo = 4; }
        SubmitIndexedDraw(primCount * 3u, 0, 0, sample);
        return D3D_OK;
    }
    if (!npt11_update_subresource(&npt, upIB, pIdx, ibytes)) return D3DERR_INVALIDCALL;
    if (!PrepareDraw(sample)) return D3DERR_INVALIDCALL;
    if (tailArmed) CaptureDrawTail(pt, primCount, 0, 0, pIdx, ibytes, indexSize, pVerts, vbytes, stride);
    if (drawCount++ == 0) {
        trace_adapter("First Draw (DIPUP pt=%u prims=%u progVS=%d progPS=%d)\n",
                      (unsigned)pt, primCount, curVS != NULL, curPS != NULL);
    }
    if (boundVb[0] != upVB || boundVbStride[0] != stride || boundVbOff[0] != 0) {
        npt11_ia_set_vb(&npt, 0, upVB, stride, 0);
        boundVb[0] = upVB; boundVbStride[0] = stride; boundVbOff[0] = 0;
    }
    ULONG ibFmt = (idxFmt == D3DFMT_INDEX32) ? NPT11_DXGI_R32_UINT : NPT11_DXGI_R16_UINT;
    if (boundIb != upIB || boundIbFmt != ibFmt) {
        npt11_ia_set_ib(&npt, upIB, ibFmt, 0);
        boundIb = upIB; boundIbFmt = ibFmt;
    }
    ULONG topo = map_topology(pt);
    if (boundTopo != topo) { npt11_ia_set_topology(&npt, topo); boundTopo = topo; }
    SubmitIndexedDraw(ic, 0, 0, sample);
    return D3D_OK;
}

BOOL XpD3D9Device::ReadbackBackbuffer(BOOL deferUnmap) {
    if (!ok) return FALSE;
    if (!npt11_copy_resource(&npt, stgTex, rtTex) || !npt11_flush(&npt)) return FALSE;
    ULONG pitch = 0;
    return npt11_map_read_tex2d(&npt, stgTex, width, height, lastFrame, &pitch, deferUnmap);
}

void XpD3D9Device::TracePresentedFrame()
{
    if (!perf_trace_path()[0]) return;
    const DWORD tick = GetTickCount();
    if (!perfPresentTick || tick - perfPresentTick >= 5000) {
        char details[640] = "";
        if (perfFrequency.QuadPart) {
            const double usPerTick = 1000000.0 / (double)perfFrequency.QuadPart;
            _snprintf(details, sizeof(details) - 1,
                      " draw_calls=%u draw_samples=%u draw_sample_us=%.1f enqueue_samples=%u enqueue_sample_us=%.1f"
                      " present_calls=%u present_us=%.1f flush_wait_calls=%u flush_wait_us=%.1f flush_wait_max_us=%.1f"
                      " float_uploads=%u float_upload_bytes=%u unchanged_float_sets=%u"
                      " cb_samples=%u cb_sample_us=%.1f cb_ring_sample_us=%.1f"
                      " ring_wait_calls=%lu ring_wait_us=%.1f ring_wait_max_us=%.1f",
                      perfDrawCalls, perfDraw.count, perfDraw.ticks * usPerTick, perfEnqueue.count,
                      perfEnqueue.ticks * usPerTick, perfPresent.count, perfPresent.ticks * usPerTick,
                      perfFlushWait.count, perfFlushWait.ticks * usPerTick, perfFlushWait.maxTicks * usPerTick,
                      perfFloatUploads, perfFloatUploadBytes, perfUnchangedFloats, perfFloatUpload.count,
                      perfFloatUpload.ticks * usPerTick, perfFloatRingTicks * usPerTick,
                      npt.ring_wait_count, npt.ring_wait_ticks * usPerTick, npt.ring_wait_max_ticks * usPerTick);
            details[sizeof(details) - 1] = '\0';
            perfDrawCalls = 0;
            perfFloatUploads = perfFloatUploadBytes = perfUnchangedFloats = 0;
            perfFloatRingTicks = 0;
            npt.ring_wait_count = 0;
            npt.ring_wait_ticks = npt.ring_wait_max_ticks = 0;
            memset(&perfFloatUpload, 0, sizeof(perfFloatUpload));
            memset(&perfDraw, 0, sizeof(perfDraw));
            memset(&perfEnqueue, 0, sizeof(perfEnqueue));
            memset(&perfPresent, 0, sizeof(perfPresent));
            memset(&perfFlushWait, 0, sizeof(perfFlushWait));
        }
        trace_perf("present", tick, presentCount, drawCount, details);
        perfPresentTick = tick;
    }
}

BOOL XpD3D9Device::WaitForScanout()
{
    ScopedPerfTimer timer(perfFlushWait, perfFrequency.QuadPart != 0);
    return npt11_flush_wait(&npt, 2000);
}

STDMETHODIMP XpD3D9Device::Present(const RECT *, const RECT *, HWND hDest, const RGNDATA *) {
    ScopedPerfTimer timer(perfPresent, perfFrequency.QuadPart != 0);
    g_lastApi = "Present";
    ++presentCount;
    if (directScanout) {
        if (!presentLogged) {
            trace_adapter("First Present (DirectScanout) backbuffer=%ux%u draws=%u\n",
                          width, height, drawCount);
            presentLogged = true;
        } else if ((presentCount % 60u) == 0u) {
            trace_adapter("Present #%u (DirectScanout) draws=%u\n", presentCount, drawCount);
        }
        /* True double-buffered async DirectScanout:
         * 1. Wait for previous frame (N-1) and flip it live.
         * 2. Submit current frame (N) copy+flush WITHOUT waiting, so XP runs
         *    game logic & input polling in parallel with Apple Silicon GPU. */
        char asyncEnv[16] = { 0 };
        BOOL useAsync = !(GetEnvironmentVariableA("VAG_XPD3D9_ASYNC_SCANOUT", asyncEnv, sizeof(asyncEnv)) == 1 && asyncEnv[0] == '0');
        UINT idx = scanoutCur;
        BOOL okFlip = TRUE;
        if (useAsync) {
            if (scanoutPending) {
                if (!WaitForScanout() ||
                    !npt11_set_scanout_blob(&npt, scanoutResId[scanoutPendingIdx], width, height,
                                            NPT11_VIRTIO_FMT_B8G8R8A8_UNORM,
                                            scanoutStride[scanoutPendingIdx], scanoutOffset[scanoutPendingIdx])) {
                    okFlip = FALSE;
                }
            }
            if (okFlip) {
                if (!npt11_copy_resource(&npt, scanoutTex[idx], rtTex)) {
                    okFlip = FALSE;
                } else {
                    if (scanoutRtv[idx]) {
                        CURSORINFO ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.cbSize = sizeof(ci);
                        if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) &&
                            ci.ptScreenPos.x >= 0 && ci.ptScreenPos.y >= 0 &&
                            ci.ptScreenPos.x < (LONG)width && ci.ptScreenPos.y < (LONG)height &&
                            !npt11_has_hardware_cursor(&npt)) {
                            struct CurVert { float x, y, z, rhw; DWORD col; };
                            float sx = (float)ci.ptScreenPos.x, sy = (float)ci.ptScreenPos.y;
                            DWORD blk = 0xFF000000u, wht = 0xFFFFFFFFu;
                            CurVert outline[6] = {
                                { sx - 1.0f, sy - 1.0f, 0.0f, 1.0f, blk }, { sx + 14.0f, sy + 13.0f, 0.0f, 1.0f, blk }, { sx - 1.0f, sy + 19.0f, 0.0f, 1.0f, blk },
                                { sx + 4.0f,  sy + 13.0f, 0.0f, 1.0f, blk }, { sx + 10.0f, sy + 21.0f, 0.0f, 1.0f, blk }, { sx + 6.0f,  sy + 22.0f, 0.0f, 1.0f, blk }
                            };
                            CurVert fill[3] = {
                                { sx, sy + 1.0f, 0.0f, 1.0f, wht }, { sx + 11.0f, sy + 12.0f, 0.0f, 1.0f, wht }, { sx + 1.0f, sy + 16.0f, 0.0f, 1.0f, wht }
                            };
                            ULONGLONG savedRtv = rtv;
                            XpSurfaceBase *savedCurRT = curRT;
                            XpSurfaceBase *savedCurDS = curDS;
                            XpVDecl *savedDecl = curDecl;
                            XpTexture *savedT0 = textures[0];
                            XpVS *savedVS = curVS;
                            XpPS *savedPS = curPS;
                            DWORD savedZ = ffState.rs[D3DRS_ZENABLE], savedCull = ffState.rs[D3DRS_CULLMODE];
                            DWORD savedBlend = ffState.rs[D3DRS_ALPHABLENDENABLE], savedAT = ffState.rs[D3DRS_ALPHATESTENABLE];
                            DWORD savedSc = ffState.rs[D3DRS_SCISSORTESTENABLE];
                            DWORD savedT0Op = tss[0][D3DTSS_COLOROP];
                            DWORD savedT1Op = tss[1][D3DTSS_COLOROP];
                            rtv = scanoutRtv[idx]; curRT = NULL; curDS = NULL;
                            curVS = NULL; curPS = NULL; textures[0] = NULL;
                            tss[0][D3DTSS_COLOROP] = D3DTOP_DISABLE;
                            tss[1][D3DTSS_COLOROP] = D3DTOP_DISABLE;
                            ffState.rs[D3DRS_ZENABLE] = D3DZB_FALSE; ffState.rs[D3DRS_CULLMODE] = D3DCULL_NONE;
                            ffState.rs[D3DRS_ALPHABLENDENABLE] = FALSE; ffState.rs[D3DRS_ALPHATESTENABLE] = FALSE;
                            ffState.rs[D3DRS_SCISSORTESTENABLE] = FALSE;
                            if (savedDecl) savedDecl->AddRef();
                            (void)SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
                            ResetBoundState();
                            (void)DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, outline, sizeof(CurVert));
                            (void)DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, fill, sizeof(CurVert));
                            if (curDecl) curDecl->Release();
                            curDecl = savedDecl;
                            rtv = savedRtv; curRT = savedCurRT; curDS = savedCurDS;
                            curVS = savedVS; curPS = savedPS; textures[0] = savedT0;
                            tss[0][D3DTSS_COLOROP] = savedT0Op;
                            tss[1][D3DTSS_COLOROP] = savedT1Op;
                            ffState.rs[D3DRS_ZENABLE] = savedZ; ffState.rs[D3DRS_CULLMODE] = savedCull;
                            ffState.rs[D3DRS_ALPHABLENDENABLE] = savedBlend; ffState.rs[D3DRS_ALPHATESTENABLE] = savedAT;
                            ffState.rs[D3DRS_SCISSORTESTENABLE] = savedSc;
                            ResetBoundState();
                        }
                    }
                    if (!npt11_flush(&npt)) {
                        okFlip = FALSE;
                    } else {
                        scanoutPending = TRUE;
                        scanoutPendingIdx = idx;
                        scanoutCur = idx ^ 1u;
                    }
                }
            }
        } else {
            if (!npt11_copy_resource(&npt, scanoutTex[idx], rtTex) ||
                !npt11_flush(&npt) ||
                !WaitForScanout() ||
                !npt11_set_scanout_blob(&npt, scanoutResId[idx], width, height,
                                        NPT11_VIRTIO_FMT_B8G8R8A8_UNORM,
                                        scanoutStride[idx], scanoutOffset[idx])) {
                okFlip = FALSE;
            } else {
                scanoutCur = idx ^ 1u;
            }
        }
        if (!okFlip) {
            if (!presentFailureLogged) {
                trace_adapter("DirectScanout Present failed -> falling back to readback\n");
                presentFailureLogged = true;
            }
            ReleaseDirectScanout();
        } else {
            timer.Stop();
            FinishDrawTail();
            TracePresentedFrame();
            return D3D_OK;
        }
    }
    if (!presentLogged) {
        trace_adapter("First Present backbuffer=%ux%u readback=%lu bytes draws=%u\n", width, height,
                      npt.read_size, drawCount);
        presentLogged = true;
    } else if ((presentCount % 60u) == 0u) {
        trace_adapter("Present #%u draws=%u\n", presentCount, drawCount);
    }
    /* Read-only Present cleanup does not need a blocking round trip.
     * Keep a runtime rollback switch for host compatibility/diagnosis. */
    static int deferUnmap=-1;
    if (deferUnmap<0) {
        char e[8]={0};
        deferUnmap=!(GetEnvironmentVariableA("VAG_XPD3D9_DEFER_READ_UNMAP",e,sizeof(e))==1 && e[0]=='0');
    }
    if (!ReadbackBackbuffer(deferUnmap ? TRUE : FALSE)) {
        if (!presentFailureLogged) {
            trace_adapter("Present readback failed -> D3DERR_DEVICELOST\n");
            presentFailureLogged = true;
        }
        return D3DERR_DEVICELOST;
    }
    HWND target = hDest ? hDest : hwnd;
    if (target && IsWindow(target)) {
        HDC hdc = GetDC(target);
        if (hdc) {
            RECT rc;
            GetClientRect(target, &rc);
            int dw = rc.right - rc.left, dh = rc.bottom - rc.top;
            if (dw <= 0) dw = (int)width;
            if (dh <= 0) dh = (int)height;
            BITMAPINFO bmi;
            memset(&bmi, 0, sizeof(bmi));
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = (LONG)width;
            bmi.bmiHeader.biHeight = -(LONG)height;
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            StretchDIBits(hdc, 0, 0, dw, dh, 0, 0, (int)width, (int)height,
                          lastFrame, &bmi, DIB_RGB_COLORS, SRCCOPY);
            ReleaseDC(target, hdc);
        }
    }
    timer.Stop();
    FinishDrawTail();
    TracePresentedFrame();
    return D3D_OK;
}

/* ---- IDirect3D9 ---- */
class XpD3D9 : public IDirect3D9 {
public:
    LONG refs;
    XpD3D9() : refs(1) {}
    STDMETHOD(QueryInterface)(REFIID riid, void **ppv) {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirect3D9) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() { return (ULONG)InterlockedIncrement(&refs); }
    STDMETHOD_(ULONG, Release)() {
        LONG r = InterlockedDecrement(&refs);
        if (!r) delete this;
        return (ULONG)r;
    }
    STDMETHOD(RegisterSoftwareDevice)(void *) { return D3D_OK; }
    STDMETHOD_(UINT, GetAdapterCount)() { return 1; }
    STDMETHOD(GetAdapterIdentifier)(UINT, DWORD, D3DADAPTER_IDENTIFIER9 *pId) {
        if (!pId) return D3DERR_INVALIDCALL;
        memset(pId, 0, sizeof(*pId));
        lstrcpynA(pId->Driver, "xpnpt.sys", sizeof(pId->Driver));
        lstrcpynA(pId->Description, "Virtual Aero Glass XP Neptune (Metal)", sizeof(pId->Description));
        lstrcpynA(pId->DeviceName, "\\\\.\\DISPLAY1", sizeof(pId->DeviceName));
        pId->VendorId = 0x1AF4; pId->DeviceId = 0x1050;
        return D3D_OK;
    }
    STDMETHOD_(UINT, GetAdapterModeCount)(UINT adapter, D3DFORMAT fmt) {
        trace_adapter("GetAdapterModeCount adapter=%u format=%u -> 1\n", adapter, (unsigned)fmt);
        return 1;
    }
    STDMETHOD(EnumAdapterModes)(UINT, D3DFORMAT fmt, UINT idx, D3DDISPLAYMODE *pMode) {
        trace_adapter("EnumAdapterModes format=%u index=%u\n", (unsigned)fmt, idx);
        if (idx > 0 || !pMode) return D3DERR_INVALIDCALL;
        pMode->Width = (UINT)GetSystemMetrics(SM_CXSCREEN);
        pMode->Height = (UINT)GetSystemMetrics(SM_CYSCREEN);
        pMode->RefreshRate = xp_current_refresh_hz();
        pMode->Format = fmt;
        return D3D_OK;
    }
    STDMETHOD(GetAdapterDisplayMode)(UINT, D3DDISPLAYMODE *pMode) {
        if (!pMode) return D3DERR_INVALIDCALL;
        pMode->Width = (UINT)GetSystemMetrics(SM_CXSCREEN);
        pMode->Height = (UINT)GetSystemMetrics(SM_CYSCREEN);
        pMode->RefreshRate = xp_current_refresh_hz();
        pMode->Format = D3DFMT_X8R8G8B8;
        return D3D_OK;
    }
    STDMETHOD(CheckDeviceType)(UINT, D3DDEVTYPE type, D3DFORMAT display, D3DFORMAT backbuffer, BOOL windowed) {
        trace_adapter("CheckDeviceType type=%u display=%u backbuffer=%u windowed=%d -> S_OK\n",
                      (unsigned)type, (unsigned)display, (unsigned)backbuffer, windowed);
        return D3D_OK;
    }
    STDMETHOD(CheckDeviceFormat)(UINT ordinal, D3DDEVTYPE type, D3DFORMAT adapter, DWORD usage, D3DRESOURCETYPE resource, D3DFORMAT fmt) {
        HRESULT result = D3D_OK;
        if ((usage & D3DUSAGE_QUERY_VERTEXTEXTURE) &&
            (resource != D3DRTYPE_TEXTURE || !supports_vertex_texture(fmt) ||
             (usage & D3DUSAGE_QUERY_FILTER))) {
            result = D3DERR_NOTAVAILABLE;
        } else if (resource == D3DRTYPE_CUBETEXTURE) {
            const DWORD queryFlags = D3DUSAGE_QUERY_FILTER | D3DUSAGE_QUERY_WRAPANDMIP;
            if (!supports_cube_format(fmt, usage & ~queryFlags) ||
                (fmt == D3DFMT_R32F && (usage & D3DUSAGE_QUERY_FILTER)))
                result = D3DERR_NOTAVAILABLE;
        } else if (resource == D3DRTYPE_TEXTURE || resource == D3DRTYPE_VOLUMETEXTURE) {
            // Depth-stencil surfaces have a DSV path, but textures cannot be sampled as depth.
            XpTexFmtInfo tmp;
            if ((usage & D3DUSAGE_DEPTHSTENCIL) || !map_tex_format(fmt, &tmp))
                result = D3DERR_NOTAVAILABLE;
        }
        const FormatQueryTrace query = { (DWORD)adapter, usage, (DWORD)resource, (DWORD)fmt,
                                        (DWORD)result, ordinal, (DWORD)type };
        g_formatTrace.Record(query);
        return result;
    }
    STDMETHOD(CheckDeviceMultiSampleType)(UINT, D3DDEVTYPE, D3DFORMAT, BOOL, D3DMULTISAMPLE_TYPE ms, DWORD *pQ) {
        trace_adapter("CheckDeviceMultiSampleType samples=%u -> %s\n", (unsigned)ms,
                      ms == D3DMULTISAMPLE_NONE ? "S_OK" : "D3DERR_NOTAVAILABLE");
        if (pQ) *pQ = 1;
        return (ms == D3DMULTISAMPLE_NONE) ? D3D_OK : D3DERR_NOTAVAILABLE;
    }
    STDMETHOD(CheckDepthStencilMatch)(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, D3DFORMAT) { return D3D_OK; }
    STDMETHOD(CheckDeviceFormatConversion)(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT) { return D3D_OK; }
    STDMETHOD(GetDeviceCaps)(UINT adapter, D3DDEVTYPE type, D3DCAPS9 *c) {
        static UINT s_capsTrace = 0;
        trace_limited(&s_capsTrace, 8, "GetDeviceCaps adapter=%u type=%u output=%s\n",
                      adapter, (unsigned)type, c ? "present" : "null");
        if (!c) return D3DERR_INVALIDCALL;
        fill_device_caps(c);
        return D3D_OK;
    }
    STDMETHOD_(HMONITOR, GetAdapterMonitor)(UINT) { return MonitorFromWindow(GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY); }
    STDMETHOD(CreateDevice)(UINT adapter, D3DDEVTYPE type, HWND hFocus, DWORD flags, D3DPRESENT_PARAMETERS *pp, IDirect3DDevice9 **ppDev) {
        trace_adapter("CreateDevice adapter=%u type=%u flags=0x%lx\n", adapter, (unsigned)type, flags);
        if (!ppDev) return D3DERR_INVALIDCALL;
        if (pp) trace_adapter("  backbuffer=%ux%u format=%u depth=%u windowed=%d\n",
                              pp->BackBufferWidth, pp->BackBufferHeight, (unsigned)pp->BackBufferFormat,
                              (unsigned)pp->AutoDepthStencilFormat, pp->Windowed);
        XpD3D9Device *dev = new XpD3D9Device(this, hFocus, pp);
        trace_adapter("  result=%s\n", dev->ok ? "S_OK" : "D3DERR_NOTAVAILABLE");
        if (!dev->ok) { delete dev; return D3DERR_NOTAVAILABLE; }
        *ppDev = dev;
        return D3D_OK;
    }
};

extern "C" IDirect3D9 * WINAPI Direct3DCreate9(UINT sdk)
{
    static BOOL s_crashHooked = FALSE;
    static bool perfStarted = false;
    if (!perfStarted && perf_trace_path()[0]) {
        trace_perf("runtime", GetTickCount(), 0, 0);
        perfStarted = true;
    }
    char traceEnv[MAX_PATH] = { 0 };
    if (!s_crashHooked && GetEnvironmentVariableA("VAG_XPD3D9_TRACE", traceEnv, MAX_PATH) > 0) {
        SetUnhandledExceptionFilter(xp_crash_filter);
        s_crashHooked = TRUE;
    }
    char executable[MAX_PATH] = {0};
    char module[MAX_PATH] = {0};
    GetModuleFileNameA(NULL, executable, MAX_PATH - 1);
    HMODULE self = GetModuleHandleA("d3d9.dll");
    if (self) GetModuleFileNameA(self, module, MAX_PATH - 1);
    trace_adapter("Direct3DCreate9 sdk=%u exe=%s dll=%s\n", sdk, executable, module);
    return new XpD3D9();
}
