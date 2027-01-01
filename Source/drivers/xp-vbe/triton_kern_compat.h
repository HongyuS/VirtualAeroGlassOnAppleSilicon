/* SPDX-License-Identifier: MIT
 * Kernel-mode (win32k.sys) CRT/heap compatibility shim for compiling
 * Triton (tritonDxbc.c + tritonDDI9_shader.c) into vagdisp.dll.
 * Force-included via /FI on WDK 7.1 x86 builds.
 */
#ifndef VAG_TRITON_KERN_COMPAT_H
#define VAG_TRITON_KERN_COMPAT_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef DIRECT3D_VERSION
#define DIRECT3D_VERSION 0x0900
#endif

#include <windows.h>
#include <d3d9.h>
#include <d3d9caps.h>
#include <d3d9types.h>
#include <winddi.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VAG_TRITON_TAG 'rTgV'

#ifndef HEAP_ZERO_MEMORY
#define HEAP_ZERO_MEMORY 0x00000008
#endif

static __inline void *vag_kmemcpy(void *dst, const void *src, size_t n)
{
    volatile unsigned char *d = (volatile unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

static __inline void *vag_kmemset(void *dst, int val, size_t n)
{
    volatile unsigned char *d = (volatile unsigned char *)dst;
    unsigned char v = (unsigned char)val;
    while (n--) *d++ = v;
    return dst;
}

static __inline size_t vag_kstrlen(const char *s)
{
    size_t n = 0;
    if (!s) return 0;
    while (s[n]) ++n;
    return n;
}

static __inline int vag_kstrcmp(const char *a, const char *b)
{
    while (*a && (*a == *b)) { ++a; ++b; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static __inline const void *vag_kmemchr(const void *s, int c, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    unsigned char uc = (unsigned char)c;
    while (n--) {
        if (*p == uc) return (const void *)p;
        ++p;
    }
    return NULL;
}

static __inline void *vag_triton_alloc(size_t sz, int zero)
{
    unsigned char *raw;
    ULONG total;
    if (sz == 0) sz = 1;
    if (sz > 16UL * 1024UL * 1024UL) return NULL;
    total = (ULONG)sz + 8UL;
    raw = (unsigned char *)EngAllocMem(zero ? FL_ZERO_MEMORY : 0, total, VAG_TRITON_TAG);
    if (!raw) return NULL;
    *(ULONG *)raw = (ULONG)sz;
    return (void *)(raw + 8);
}

static __inline void vag_triton_free(void *ptr)
{
    if (!ptr) return;
    EngFreeMem((unsigned char *)ptr - 8);
}

static __inline void *vag_triton_realloc(void *ptr, size_t newSz)
{
    void *np;
    ULONG oldSz;
    if (!ptr) return vag_triton_alloc(newSz, 0);
    if (newSz == 0) { vag_triton_free(ptr); return NULL; }
    oldSz = *(ULONG *)((unsigned char *)ptr - 8);
    np = vag_triton_alloc(newSz, 0);
    if (!np) return NULL;
    vag_kmemcpy(np, ptr, oldSz < (ULONG)newSz ? (size_t)oldSz : newSz);
    vag_triton_free(ptr);
    return np;
}

/* Redirect Win32 heap calls to EngAllocMem/EngFreeMem */
#ifdef GetProcessHeap
#undef GetProcessHeap
#endif
#define GetProcessHeap() ((HANDLE)0)

#ifdef HeapAlloc
#undef HeapAlloc
#endif
#define HeapAlloc(heap, flags, bytes) vag_triton_alloc((size_t)(bytes), ((flags) & HEAP_ZERO_MEMORY) != 0)

#ifdef HeapReAlloc
#undef HeapReAlloc
#endif
#define HeapReAlloc(heap, flags, ptr, bytes) vag_triton_realloc((ptr), (size_t)(bytes))

#ifdef HeapFree
#undef HeapFree
#endif
#define HeapFree(heap, flags, ptr) vag_triton_free((ptr))

/* Redirect CRT string/memory routines to inline byte loops */
#define memcpy  vag_kmemcpy
#define memset  vag_kmemset
#define memchr  vag_kmemchr
#define strlen  vag_kstrlen
#define strcmp  vag_kstrcmp

/* Ensure Triton uses no-op logging in kernel mode */
#ifndef TR_LOG
#define TR_LOG(...) ((void)0)
#endif
#ifndef TR9_LOG
#define TR9_LOG(...) ((void)0)
#endif

/* Fallback D3DDECLUSAGE constants if WDK d3d9types.h omits them under kernel build */
#ifndef D3DDECLUSAGE_POSITION
#define D3DDECLUSAGE_POSITION     0
#define D3DDECLUSAGE_BLENDWEIGHT  1
#define D3DDECLUSAGE_BLENDINDICES 2
#define D3DDECLUSAGE_NORMAL       3
#define D3DDECLUSAGE_PSIZE        4
#define D3DDECLUSAGE_TEXCOORD     5
#define D3DDECLUSAGE_TANGENT      6
#define D3DDECLUSAGE_BINORMAL     7
#define D3DDECLUSAGE_TESSFACTOR   8
#define D3DDECLUSAGE_POSITIONT    9
#define D3DDECLUSAGE_COLOR        10
#define D3DDECLUSAGE_FOG          11
#endif

/* Exported from vagdd.c (or stub) for Triton's DXBC workaround flags */
unsigned int npt_host_workaround_flags(void);
void         npt_set_host_workaround_flags(unsigned int flags);

#ifdef __cplusplus
}
#endif

#endif /* VAG_TRITON_KERN_COMPAT_H */
