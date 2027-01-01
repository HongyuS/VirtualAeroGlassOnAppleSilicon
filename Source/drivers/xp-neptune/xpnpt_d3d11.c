/* SPDX-License-Identifier: MIT
 * Reusable Neptune v2 D3D11 wire client over xpnpt.sys (\\.\XpNeptune0).
 * Strict C89 compatible.
 */
#include "xpnpt_d3d11.h"
#include "xpnpt_ioctl.h"
#include "triton9/compat/stdint.h"
#include "triton9/compat/npt_workaround.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ULONG g_npt_wa_flags = 0UL;

uint32_t npt_host_workaround_flags(void)
{
    return (uint32_t)g_npt_wa_flags;
}

void npt_set_host_workaround_flags(uint32_t flags)
{
    g_npt_wa_flags = (ULONG)flags;
}

#define RING_BLOB_SIZE   2162688UL

#define RING_HEAD_OFF    0UL
#define RING_TAIL_OFF    64UL
#define RING_STATUS_OFF  128UL
#define RING_EXTRA_OFF   192UL
#define RING_EXTRA_SIZE  4UL
#define RING_WA_OFF      196UL
#define RING_BUF_OFF     256UL
#define RING_BUF_SIZE    2097152UL
#define RING_BUF_MASK    (RING_BUF_SIZE - 1UL)
#define RING_REPLY_OFF   2097408UL
#define RING_REPLY_SIZE  32768UL
#define RING_ID          1UL

#define NPT_RING_STATUS_IDLE_BIT  1UL
#define NPT_RING_STATUS_FATAL_BIT 2UL
#define NPT_CMD_FLAG_REPLY        1UL
#define NPT_MAP_ACCESS_READ       1UL

#define NPT_CMD_SET_REPLY_STREAM  0x00000000UL
#define NPT_CMD_RING_CREATE       0x00010000UL
#define NPT_CMD_RING_DESTROY      0x00010001UL
#define NPT_CMD_RING_NOTIFY       0x00010002UL
#define NPT_CMD_COM_RELEASE       0x00020000UL
#define NPT_CMD_RESOURCE_UPDATE      0x00030000UL
#define NPT_CMD_RESOURCE_MAP         0x00030001UL
#define NPT_CMD_RESOURCE_UNMAP       0x00030002UL
#define NPT_CMD_SHARED_EXPORT_BLOB   0x00040000UL
#define NPT_CMD_D3D11_CREATE_DEV     0x02000000UL

#define NPT_IFACE_D3D11_DEV       87UL
#define NPT_IFACE_D3D11_CTX       76UL
#define NPT_COM(iface, method)    (0xFF000000UL | ((ULONG)(iface) << 8) | (ULONG)(method))

#define D3D_DRIVER_TYPE_HARDWARE  1UL
#define D3D_FEATURE_LEVEL_11_0    0xb000UL
#define D3D_FEATURE_LEVEL_10_1    0xa100UL
#define D3D11_SDK_VERSION_VAL     7UL

typedef struct _NPT_HDR {
    ULONG cmd_type;
    ULONG cmd_flags;
    ULONGLONG object_id;
    ULONG cmd_size;
    ULONG reserved;
} NPT_HDR;

typedef struct _NPT_REPLY_HDR {
    ULONG cmd_type;
    ULONG cmd_return;
} NPT_REPLY_HDR;

typedef struct _NPT_CMD_SET_REPLY {
    NPT_HDR header;
    ULONG res_id;
    ULONG offset;
    ULONG size;
    ULONG pad;
} NPT_CMD_SET_REPLY;

typedef struct _NPT_CMD_CREATE_RING {
    NPT_HDR header;
    ULONGLONG ring_id;
    ULONG res_id;
    ULONG head_offset;
    ULONG tail_offset;
    ULONG status_offset;
    ULONG buffer_offset;
    ULONG buffer_size;
    ULONG extra_offset;
    ULONG extra_size;
    ULONGLONG idle_timeout;
    ULONG monitor_report_period_us;
    ULONG priority_valid;
    LONG priority;
    ULONG workaround_offset;
} NPT_CMD_CREATE_RING;

typedef struct _NPT_CMD_RING_SIMPLE {
    NPT_HDR header;
    ULONGLONG ring_id;
} NPT_CMD_RING_SIMPLE;

typedef struct _NPT_CMD_RES_UPDATE {
    NPT_HDR header;
    ULONG subresource;
    ULONG row_pitch;
    ULONG depth_pitch;
    ULONG byte_size;
    ULONG has_box;
    ULONG box_left;
    ULONG box_top;
    ULONG box_front;
    ULONG box_right;
    ULONG box_bottom;
    ULONG box_back;
    ULONG copy_flags;
    ULONGLONG context_id;
} NPT_CMD_RES_UPDATE;

typedef struct _NPT_CMD_MAP {
    NPT_HDR header;
    ULONGLONG context_id;
    ULONGLONG resource_id;
    ULONG subresource;
    ULONG access_flags;
    ULONG api_map_flags;
    ULONG shmem_res_id;
    ULONGLONG read_range_begin;
    ULONGLONG read_range_end;
    ULONGLONG byte_size;
    ULONG mip_rows;
    ULONG mip_depth;
    ULONG shmem_offset;
    ULONG pad;
} NPT_CMD_MAP;

typedef struct _NPT_MAP_REPLY {
    NPT_REPLY_HDR header;
    ULONG row_pitch;
    ULONG depth_pitch;
    ULONG mapped_size;
    ULONG external_cookie;
} NPT_MAP_REPLY;

typedef struct _NPT_CMD_UNMAP {
    NPT_HDR header;
    ULONGLONG context_id;
    ULONGLONG resource_id;
    ULONG subresource;
    ULONG shmem_res_id;
    ULONGLONG written_range_begin;
    ULONGLONG written_range_end;
    ULONGLONG byte_size;
    ULONG access_flags;
    ULONG shmem_offset;
} NPT_CMD_UNMAP;

typedef struct _NPT_CMD_EXPORT_BLOB {
    NPT_HDR header;
    ULONGLONG blob_id;
    ULONG shmem_res_id;
    ULONG shmem_offset;
} NPT_CMD_EXPORT_BLOB;

typedef char chk_hdr[(sizeof(NPT_HDR) == 24) ? 1 : -1];
typedef char chk_set_reply[(sizeof(NPT_CMD_SET_REPLY) == 40) ? 1 : -1];
typedef char chk_create_ring[(sizeof(NPT_CMD_CREATE_RING) == 88) ? 1 : -1];
typedef char chk_res_update[(sizeof(NPT_CMD_RES_UPDATE) == 80) ? 1 : -1];
typedef char chk_map[(sizeof(NPT_CMD_MAP) == 96) ? 1 : -1];
typedef char chk_map_reply[(sizeof(NPT_MAP_REPLY) == 24) ? 1 : -1];
typedef char chk_unmap[(sizeof(NPT_CMD_UNMAP) == 80) ? 1 : -1];
typedef char chk_export_blob[(sizeof(NPT_CMD_EXPORT_BLOB) == 40) ? 1 : -1];

typedef struct _WRITER {
    unsigned char *buf;
    ULONG cap;
    ULONG pos;
    BOOL heap;
    BOOL oom;
} WRITER;

static void full_barrier(void)
{
    volatile LONG dummy = 0;
    InterlockedExchange(&dummy, 1);
}

static ULONGLONG alloc_id(NPT11_CLIENT *c)
{
    return c->next_obj_id++;
}

static void w_init_buf(WRITER *w, unsigned char *buf, ULONG cap,
                       ULONG cmd_type, ULONG cmd_flags, ULONGLONG object_id)
{
    NPT_HDR hdr;
    w->buf = buf;
    w->cap = cap;
    w->pos = 0;
    w->heap = FALSE;
    w->oom = (buf == NULL || cap < sizeof(hdr));
    if (w->oom) return;
    memset(&hdr, 0, sizeof(hdr));
    hdr.cmd_type = cmd_type;
    hdr.cmd_flags = cmd_flags;
    hdr.object_id = object_id;
    memcpy(w->buf, &hdr, sizeof(hdr));
    w->pos = sizeof(hdr);
}

static void w_init_heap(WRITER *w, ULONG cap,
                        ULONG cmd_type, ULONG cmd_flags, ULONGLONG object_id)
{
    unsigned char *mem = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, cap);
    w_init_buf(w, mem, cap, cmd_type, cmd_flags, object_id);
    w->heap = (mem != NULL);
}

static void w_free(WRITER *w)
{
    if (w->heap && w->buf) HeapFree(GetProcessHeap(), 0, w->buf);
    w->buf = NULL;
    w->cap = 0;
    w->pos = 0;
    w->heap = FALSE;
}

static void w_bytes(WRITER *w, const void *src, ULONG len)
{
    if (w->oom) return;
    if (w->pos + len > w->cap) {
        w->oom = TRUE;
        return;
    }
    memcpy(w->buf + w->pos, src, len);
    w->pos += len;
}

static void w_u32(WRITER *w, ULONG v) { w_bytes(w, &v, 4); }
static void w_i32(WRITER *w, LONG v) { w_bytes(w, &v, 4); }
static void w_u64(WRITER *w, ULONGLONG v) { w_bytes(w, &v, 8); }
static void w_f32(WRITER *w, float v) { w_bytes(w, &v, 4); }
static void w_ptr(WRITER *w, int non_null) { w_u64(w, non_null ? 1ULL : 0ULL); }
static void w_count(WRITER *w, ULONGLONG n) { w_u64(w, n); }
static void w_size_t(WRITER *w, ULONGLONG n) { w_u64(w, n); }

static void w_blob(WRITER *w, const void *src, ULONG len)
{
    ULONG padded = (len + 3UL) & ~3UL;
    w_bytes(w, src, len);
    if (padded > len) {
        ULONG zero = 0;
        w_bytes(w, &zero, padded - len);
    }
}

static void w_finish(WRITER *w)
{
    if (!w->oom && w->buf) {
        NPT_HDR *hdr = (NPT_HDR *)w->buf;
        hdr->cmd_size = w->pos;
    }
}

static BOOL submit_3d(NPT11_CLIENT *c, const void *data, ULONG len)
{
    DWORD bytes = 0;
    return DeviceIoControl(c->dev, IOCTL_XPNPT_SUBMIT_3D,
                           (LPVOID)data, len, NULL, 0, &bytes, NULL);
}

static BOOL ring_notify(NPT11_CLIENT *c)
{
    NPT_CMD_RING_SIMPLE cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.header.cmd_type = NPT_CMD_RING_NOTIFY;
    cmd.header.cmd_size = sizeof(cmd);
    cmd.ring_id = RING_ID;
    return submit_3d(c, &cmd, sizeof(cmd));
}

static BOOL ring_publish_and_wake(NPT11_CLIENT *c)
{
    full_barrier();
    *c->tail = c->cur_tail;
    full_barrier();
    if (*c->status & NPT_RING_STATUS_IDLE_BIT) {
        return ring_notify(c);
    }
    return TRUE;
}

static void ring_maybe_publish(NPT11_CLIENT *c)
{
    if ((ULONG)(c->cur_tail - *c->tail) >= 16384UL) {
        full_barrier();
        *c->tail = c->cur_tail;
    }
}

static BOOL ring_wait_for_space(NPT11_CLIENT *c, ULONG needed)
{
    ULONG start;
    ULONG spins = 0;
    /* Publish pending complete commands and wake the host if idle. */
    if (!ring_publish_and_wake(c)) return FALSE;
    start = GetTickCount();
    for (;;) {
        ULONG head = *c->head;
        ULONG st = *c->status;
        if (c->cur_tail + needed - head <= RING_BUF_SIZE) return TRUE;
        if (st & NPT_RING_STATUS_FATAL_BIT) return FALSE;
        if (spins == 64 || (spins > 64 && (st & NPT_RING_STATUS_IDLE_BIT))) {
            if (!ring_notify(c)) return FALSE;
        }
        if (spins < 2000) {
            YieldProcessor();
        } else if (spins < 2064) {
            Sleep(0);
        } else {
            if (GetTickCount() - start > 15000UL) return FALSE;
            Sleep(1);
        }
        ++spins;
    }
}

static BOOL ring_reserve(NPT11_CLIENT *c, ULONG needed)
{
    LARGE_INTEGER start, end;
    BOOL timed, ok;
    if (needed > RING_BUF_SIZE) return FALSE;
    if (c->cur_tail + needed - *c->head <= RING_BUF_SIZE) return TRUE;
    if (*c->status & NPT_RING_STATUS_FATAL_BIT) return FALSE;
    timed = c->profile_ring_wait && QueryPerformanceCounter(&start);
    ok = ring_wait_for_space(c, needed);
    if (timed && QueryPerformanceCounter(&end) && end.QuadPart >= start.QuadPart) {
        LONGLONG elapsed = end.QuadPart - start.QuadPart;
        ++c->ring_wait_count;
        c->ring_wait_ticks += elapsed;
        if (elapsed > c->ring_wait_max_ticks) c->ring_wait_max_ticks = elapsed;
    }
    return ok;
}

static BOOL ring_write(NPT11_CLIENT *c, const void *data, ULONG len)
{
    const unsigned char *src = (const unsigned char *)data;
    ULONG off, first;
    if (len > RING_BUF_SIZE) return FALSE;
    if (c->cur_tail + len - *c->head > RING_BUF_SIZE) {
        if (!ring_reserve(c, len)) return FALSE;
    }
    off = c->cur_tail & RING_BUF_MASK;
    if (off + len <= RING_BUF_SIZE) {
        memcpy(c->ring_buf + off, src, len);
    } else {
        first = RING_BUF_SIZE - off;
        memcpy(c->ring_buf + off, src, first);
        memcpy(c->ring_buf, src + first, len - first);
    }
    c->cur_tail += len;
    return TRUE;
}

BOOL npt11_flush_wait(NPT11_CLIENT *c, ULONG timeout_ms)
{
    ULONG target = c->cur_tail;
    ULONG start = GetTickCount();
    ULONG spins = 0;
    if (!ring_publish_and_wake(c)) return FALSE;
    for (;;) {
        ULONG head = *c->head;
        ULONG st = *c->status;
        if ((ULONG)(head - target) < 0x80000000UL) {
            full_barrier();
            return TRUE;
        }
        if (st & NPT_RING_STATUS_FATAL_BIT) return FALSE;
        if (st & NPT_RING_STATUS_IDLE_BIT) {
            if (!ring_notify(c)) return FALSE;
        }
        if (spins < 2000) {
            YieldProcessor();
        } else if (spins < 2064) {
            Sleep(0);
        } else {
            if (GetTickCount() - start > timeout_ms) return FALSE;
            Sleep(1);
        }
        ++spins;
    }
}

static BOOL ring_sync(NPT11_CLIENT *c, const void *cmd, ULONG cmd_len,
                      void *reply, ULONG reply_len)
{
    NPT_CMD_SET_REPLY set_cmd;
    NPT_REPLY_HDR *rh;
    const NPT_HDR *ch = (const NPT_HDR *)cmd;

    if (reply_len > RING_REPLY_SIZE || reply_len < sizeof(NPT_REPLY_HDR)) return FALSE;
    if (sizeof(set_cmd) + cmd_len > RING_BUF_SIZE) return FALSE;

    /* Ensure room in ring for SET_REPLY_STREAM + cmd together */
    if (!ring_reserve(c, sizeof(set_cmd) + cmd_len)) return FALSE;

    memset(c->reply_buf, 0, reply_len);
    full_barrier();

    memset(&set_cmd, 0, sizeof(set_cmd));
    set_cmd.header.cmd_type = NPT_CMD_SET_REPLY_STREAM;
    set_cmd.header.cmd_size = sizeof(set_cmd);
    set_cmd.res_id = c->ring_res_id;
    set_cmd.offset = RING_REPLY_OFF;
    set_cmd.size = reply_len;

    if (!ring_write(c, &set_cmd, sizeof(set_cmd))) return FALSE;
    if (!ring_write(c, cmd, cmd_len)) return FALSE;
    if (!npt11_flush_wait(c, 15000)) return FALSE;

    memcpy(reply, c->reply_buf, reply_len);
    rh = (NPT_REPLY_HDR *)reply;
    if (rh->cmd_type != ch->cmd_type) return FALSE;
    if ((LONG)rh->cmd_return < 0) return FALSE;
    return TRUE;
}

static BOOL ring_sync_hr(NPT11_CLIENT *c, WRITER *w)
{
    NPT_REPLY_HDR rep;
    if (w->oom) return FALSE;
    w_finish(w);
    return ring_sync(c, w->buf, w->pos, &rep, sizeof(rep));
}

static BOOL ring_async(NPT11_CLIENT *c, WRITER *w)
{
    if (w->oom) return FALSE;
    w_finish(w);
    if (!ring_reserve(c, w->pos)) return FALSE;
    if (!ring_write(c, w->buf, w->pos)) return FALSE;
    ring_maybe_publish(c);
    return TRUE;
}

BOOL npt11_open(NPT11_CLIENT *c, const char *ctx_name, ULONG width, ULONG height)
{
    XPNPT_INFO info;
    XPNPT_CTX_CREATE_IN cin;
    XPNPT_CTX_CREATE_OUT cout;
    XPNPT_BLOB_CREATE_IN bin;
    XPNPT_BLOB_CREATE_OUT bout;
    NPT_CMD_CREATE_RING cr;
    ULONGLONG row_bytes, read_bytes;
    DWORD bytes = 0;

    memset(c, 0, sizeof(*c));
    if (!width || !height || width > 4096 || height > 4096) return FALSE;
    // D3D11 staging rows may be padded. Budget 256-byte row alignment.
    row_bytes = ((ULONGLONG)width * 4 + 255) & ~255ULL;
    read_bytes = (row_bytes * height + XPNPT_PAGE_SIZE - 1) &
                                 ~(ULONGLONG)(XPNPT_PAGE_SIZE - 1);
    if (read_bytes > XPNPT_MAX_BLOB_BYTES) return FALSE;
    c->read_size = (ULONG)read_bytes;
    c->dev = CreateFileA(XPNPT_WIN32_PATH_A, GENERIC_READ | GENERIC_WRITE,
                         0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (c->dev == INVALID_HANDLE_VALUE) return FALSE;

    memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(c->dev, IOCTL_XPNPT_GET_INFO,
                         NULL, 0, &info, sizeof(info), &bytes, NULL)) {
        npt11_close(c);
        return FALSE;
    }
    c->caps_flags = info.caps_flags;
    c->hostmem_size = info.hostmem_size;
    c->abi_version = info.abi_version;
    c->next_blob_id = 1ULL;

    memset(&cin, 0, sizeof(cin));
    if (ctx_name && ctx_name[0])
        lstrcpynA(cin.name, ctx_name, sizeof(cin.name));
    else
        lstrcpynA(cin.name, "xpd3d9", sizeof(cin.name));

    if (!DeviceIoControl(c->dev, IOCTL_XPNPT_CTX_CREATE,
                         &cin, sizeof(cin), &cout, sizeof(cout), &bytes, NULL)) {
        npt11_close(c);
        return FALSE;
    }
    c->ctx_id = cout.ctx_id;

    bin.size = RING_BLOB_SIZE;
    if (!DeviceIoControl(c->dev, IOCTL_XPNPT_BLOB_CREATE,
                         &bin, sizeof(bin), &bout, sizeof(bout), &bytes, NULL)) {
        npt11_close(c);
        return FALSE;
    }
    c->ring_res_id = bout.res_id;
    c->ring_va = (unsigned char *)(ULONG_PTR)bout.user_va;
    c->head = (volatile ULONG *)(c->ring_va + RING_HEAD_OFF);
    c->tail = (volatile ULONG *)(c->ring_va + RING_TAIL_OFF);
    c->status = (volatile ULONG *)(c->ring_va + RING_STATUS_OFF);
    c->ring_buf = c->ring_va + RING_BUF_OFF;
    c->reply_buf = c->ring_va + RING_REPLY_OFF;

    bin.size = c->read_size;
    if (!DeviceIoControl(c->dev, IOCTL_XPNPT_BLOB_CREATE,
                         &bin, sizeof(bin), &bout, sizeof(bout), &bytes, NULL)) {
        npt11_close(c);
        return FALSE;
    }
    c->read_res_id = bout.res_id;
    c->read_va = (unsigned char *)(ULONG_PTR)bout.user_va;

    *c->head = 0;
    *c->tail = 0;
    *c->status = 0;
    *(volatile ULONG *)(c->ring_va + RING_WA_OFF) = 0;
    full_barrier();

    memset(&cr, 0, sizeof(cr));
    cr.header.cmd_type = NPT_CMD_RING_CREATE;
    cr.header.cmd_size = sizeof(cr);
    cr.ring_id = RING_ID;
    cr.res_id = c->ring_res_id;
    cr.head_offset = RING_HEAD_OFF;
    cr.tail_offset = RING_TAIL_OFF;
    cr.status_offset = RING_STATUS_OFF;
    cr.buffer_offset = RING_BUF_OFF;
    cr.buffer_size = RING_BUF_SIZE;
    cr.extra_offset = RING_EXTRA_OFF;
    cr.extra_size = RING_EXTRA_SIZE;
    cr.idle_timeout = 50000000ULL;
    cr.workaround_offset = RING_WA_OFF;
    if (!submit_3d(c, &cr, sizeof(cr))) {
        npt11_close(c);
        return FALSE;
    }
    {
        ULONG raw_wa;
        full_barrier();
        raw_wa = *(volatile ULONG *)(c->ring_va + RING_WA_OFF);
        c->workaround_flags = (raw_wa & NPT_WA_FLAGS_PRESENT)
            ? (raw_wa & ~NPT_WA_FLAGS_PRESENT) : 0UL;
        npt_set_host_workaround_flags(c->workaround_flags);
    }
    c->ring_created = TRUE;
    c->dev_id = 1ULL;
    c->ctx_obj_id = 2ULL;
    c->next_obj_id = 3ULL;
    return TRUE;
}

void npt11_close(NPT11_CLIENT *c)
{
    DWORD bytes = 0;
    if (!c->dev || c->dev == INVALID_HANDLE_VALUE) return;

    if (c->ring_created) {
        NPT_CMD_RING_SIMPLE dr;
        (void)npt11_flush_wait(c, 5000);
        memset(&dr, 0, sizeof(dr));
        dr.header.cmd_type = NPT_CMD_RING_DESTROY;
        dr.header.cmd_size = sizeof(dr);
        dr.ring_id = RING_ID;
        (void)submit_3d(c, &dr, sizeof(dr));
        c->ring_created = FALSE;
    }
    if (c->read_res_id) {
        XPNPT_BLOB_DESTROY_IN bd;
        bd.res_id = c->read_res_id;
        (void)DeviceIoControl(c->dev, IOCTL_XPNPT_BLOB_DESTROY,
                              &bd, sizeof(bd), NULL, 0, &bytes, NULL);
        c->read_res_id = 0;
    }
    if (c->ring_res_id) {
        XPNPT_BLOB_DESTROY_IN bd;
        bd.res_id = c->ring_res_id;
        (void)DeviceIoControl(c->dev, IOCTL_XPNPT_BLOB_DESTROY,
                              &bd, sizeof(bd), NULL, 0, &bytes, NULL);
        c->ring_res_id = 0;
    }
    if (c->ctx_id) {
        (void)DeviceIoControl(c->dev, IOCTL_XPNPT_CTX_DESTROY,
                              NULL, 0, NULL, 0, &bytes, NULL);
        c->ctx_id = 0;
    }
    CloseHandle(c->dev);
    c->dev = INVALID_HANDLE_VALUE;
}

void npt11_release(NPT11_CLIENT *c, ULONGLONG obj_id)
{
    NPT_HDR hdr;
    if (!obj_id || !c->ring_created) return;
    memset(&hdr, 0, sizeof(hdr));
    hdr.cmd_type = NPT_CMD_COM_RELEASE;
    hdr.object_id = obj_id;
    hdr.cmd_size = sizeof(hdr);
    (void)ring_write(c, &hdr, sizeof(hdr));
}

BOOL npt11_create_device(NPT11_CLIENT *c, ULONG *out_fl)
{
    unsigned char buf[256];
    unsigned char rep[20];
    WRITER w;
    ULONG fl = 0;

    w_init_buf(&w, buf, sizeof(buf), NPT_CMD_D3D11_CREATE_DEV, NPT_CMD_FLAG_REPLY, 0);
    w_u64(&w, 0);
    w_u32(&w, D3D_DRIVER_TYPE_HARDWARE);
    w_u64(&w, 0);
    w_u32(&w, 0);
    w_count(&w, 2);
    w_u32(&w, D3D_FEATURE_LEVEL_11_0);
    w_u32(&w, D3D_FEATURE_LEVEL_10_1);
    w_u32(&w, 2);
    w_u32(&w, D3D11_SDK_VERSION_VAL);
    w_u64(&w, c->dev_id);
    w_u64(&w, c->ctx_obj_id);
    w_finish(&w);
    if (w.oom || !ring_sync(c, w.buf, w.pos, rep, sizeof(rep))) return FALSE;
    memcpy(&fl, rep + 16, 4);
    c->feature_level = fl;
    {
        ULONG raw_wa;
        full_barrier();
        raw_wa = *(volatile ULONG *)(c->ring_va + RING_WA_OFF);
        c->workaround_flags = (raw_wa & NPT_WA_FLAGS_PRESENT)
            ? (raw_wa & ~NPT_WA_FLAGS_PRESENT) : 0UL;
        npt_set_host_workaround_flags(c->workaround_flags);
    }
    if (out_fl) *out_fl = fl;
    return TRUE;
}

BOOL npt11_create_buffer(NPT11_CLIENT *c, ULONG byte_width, ULONG usage,
                         ULONG bind_flags, ULONG cpu_access, ULONGLONG *out_id)
{
    unsigned char buf[256];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 0), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_ptr(&w, 1);
    w_u32(&w, byte_width);
    w_u32(&w, usage);
    w_u32(&w, bind_flags);
    w_u32(&w, cpu_access);
    w_u32(&w, 0);
    w_u32(&w, 0);
    w_ptr(&w, 0);
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

static BOOL create_tex2d_array(NPT11_CLIENT *c, ULONG w_px, ULONG h_px, ULONG mips,
                             ULONG dxgi_fmt, ULONG usage, ULONG bind_flags,
                             ULONG cpu_access, ULONG array_size, ULONG misc_flags, ULONGLONG *out_id)
{
    unsigned char buf[256];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 2), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_ptr(&w, 1);
    w_u32(&w, w_px);
    w_u32(&w, h_px);
    w_u32(&w, mips ? mips : 1UL);
    w_u32(&w, array_size);
    w_u32(&w, dxgi_fmt);
    w_u32(&w, 1);
    w_u32(&w, 0);
    w_u32(&w, usage);
    w_u32(&w, bind_flags);
    w_u32(&w, cpu_access);
    w_u32(&w, misc_flags);
    w_count(&w, 0);
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}


BOOL npt11_create_tex2d_misc(NPT11_CLIENT *c, ULONG w_px, ULONG h_px, ULONG mips,
                             ULONG dxgi_fmt, ULONG usage, ULONG bind_flags,
                             ULONG cpu_access, ULONG misc_flags,
                             ULONGLONG *out_id)
{
    return create_tex2d_array(c, w_px, h_px, mips, dxgi_fmt, usage, bind_flags,
                              cpu_access, 1, misc_flags, out_id);
}

BOOL npt11_create_tex2d_mips(NPT11_CLIENT *c, ULONG w_px, ULONG h_px, ULONG mips,
                            ULONG dxgi_fmt, ULONG usage, ULONG bind_flags,
                            ULONG cpu_access, ULONGLONG *out_id)
{
    return npt11_create_tex2d_misc(c, w_px, h_px, mips, dxgi_fmt, usage, bind_flags,
                                   cpu_access, 0, out_id);
}

BOOL npt11_create_cube(NPT11_CLIENT *c, ULONG edge, ULONG mips, ULONG format,
                       ULONG bind_flags, ULONGLONG *out_id)
{
    return create_tex2d_array(c, edge, edge, mips, format, NPT11_USAGE_DEFAULT,
                              bind_flags, 0, 6, 4, out_id);
}

BOOL npt11_create_tex3d(NPT11_CLIENT *c, ULONG w_px, ULONG h_px, ULONG d_px,
                        ULONG mips, ULONG dxgi_fmt, ULONG usage,
                        ULONG bind_flags, ULONG cpu_access, ULONG misc_flags,
                        ULONGLONG *out_id)
{
    unsigned char buf[256];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 3), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_ptr(&w, 1);
    w_u32(&w, w_px);
    w_u32(&w, h_px);
    w_u32(&w, d_px ? d_px : 1UL);
    w_u32(&w, mips ? mips : 1UL);
    w_u32(&w, dxgi_fmt);
    w_u32(&w, usage);
    w_u32(&w, bind_flags);
    w_u32(&w, cpu_access);
    w_u32(&w, misc_flags);
    w_count(&w, 0);
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_tex2d(NPT11_CLIENT *c, ULONG w_px, ULONG h_px, ULONG dxgi_fmt,
                        ULONG usage, ULONG bind_flags, ULONG cpu_access,
                        ULONGLONG *out_id)
{
    return npt11_create_tex2d_mips(c, w_px, h_px, 1UL, dxgi_fmt,
                                   usage, bind_flags, cpu_access, out_id);
}

BOOL npt11_create_srv(NPT11_CLIENT *c, ULONGLONG tex_id, ULONGLONG *out_id)
{
    unsigned char buf[128];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 4), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_u64(&w, tex_id);
    w_ptr(&w, 0);
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_rtv_mip(NPT11_CLIENT *c, ULONGLONG tex_id, ULONG dxgi_fmt,
                          ULONG mip_slice, ULONGLONG *out_id)
{
    unsigned char buf[128];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 6), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_u64(&w, tex_id);
    if (mip_slice == 0 && dxgi_fmt == 0) {
        w_ptr(&w, 0);
    } else {
        w_ptr(&w, 1);
        w_u32(&w, dxgi_fmt);
        w_u32(&w, 4UL); /* D3D11_RTV_DIMENSION_TEXTURE2D */
        w_u32(&w, mip_slice);
    }
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_rtv(NPT11_CLIENT *c, ULONGLONG tex_id, ULONGLONG *out_id)
{
    return npt11_create_rtv_mip(c, tex_id, 0UL, 0UL, out_id);
}

BOOL npt11_create_rtv_cube_face(NPT11_CLIENT *c, ULONGLONG tex_id, ULONG dxgi_fmt,
                                ULONG mip_slice, ULONG face, ULONGLONG *out_id)
{
    unsigned char buf[128];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 6), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_u64(&w, tex_id);
    w_ptr(&w, 1);
    w_u32(&w, dxgi_fmt);
    w_u32(&w, 5UL); /* D3D11_RTV_DIMENSION_TEXTURE2DARRAY */
    w_u32(&w, mip_slice);
    w_u32(&w, face);
    w_u32(&w, 1UL); /* ArraySize */
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_sampler(NPT11_CLIENT *c, const NPT11_SAMPLER_DESC *d,
                          ULONGLONG *out_id)
{
    unsigned char buf[256];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 20), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_ptr(&w, 1);
    w_u32(&w, d->filter);
    w_u32(&w, d->addr_u);
    w_u32(&w, d->addr_v);
    w_u32(&w, d->addr_w);
    w_f32(&w, d->mip_lod_bias);
    w_u32(&w, d->max_aniso);
    w_u32(&w, d->cmp_func);
    w_count(&w, 4);
    w_f32(&w, d->border[0]);
    w_f32(&w, d->border[1]);
    w_f32(&w, d->border[2]);
    w_f32(&w, d->border[3]);
    w_f32(&w, d->min_lod);
    w_f32(&w, d->max_lod);
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_dsv(NPT11_CLIENT *c, ULONGLONG tex_id, ULONGLONG *out_id)
{
    unsigned char buf[128];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 7), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_u64(&w, tex_id);
    w_ptr(&w, 0);
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_vs(NPT11_CLIENT *c, const void *dxbc, ULONG len, ULONGLONG *out_id)
{
    WRITER w;
    ULONGLONG id = alloc_id(c);
    BOOL ok;
    ULONG cap = len + 128UL;
    w_init_heap(&w, cap, NPT_COM(NPT_IFACE_D3D11_DEV, 9), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_count(&w, len);
    w_blob(&w, dxbc, len);
    w_size_t(&w, len);
    w_u64(&w, 0);
    w_u64(&w, id);
    ok = ring_sync_hr(c, &w);
    w_free(&w);
    if (!ok) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_ps(NPT11_CLIENT *c, const void *dxbc, ULONG len, ULONGLONG *out_id)
{
    WRITER w;
    ULONGLONG id = alloc_id(c);
    BOOL ok;
    ULONG cap = len + 128UL;
    w_init_heap(&w, cap, NPT_COM(NPT_IFACE_D3D11_DEV, 12), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_count(&w, len);
    w_blob(&w, dxbc, len);
    w_size_t(&w, len);
    w_u64(&w, 0);
    w_u64(&w, id);
    ok = ring_sync_hr(c, &w);
    w_free(&w);
    if (!ok) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_input_layout(NPT11_CLIENT *c, const NPT11_INPUT_ELEM *elems,
                               ULONG count, const void *sig_dxbc, ULONG sig_len,
                               ULONGLONG *out_id)
{
    WRITER w;
    ULONGLONG id = alloc_id(c);
    ULONG i, cap = sig_len + 256UL + count * 128UL;
    BOOL ok;

    w_init_heap(&w, cap, NPT_COM(NPT_IFACE_D3D11_DEV, 8), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_count(&w, count);
    for (i = 0; i < count; ++i) {
        ULONG slen = (ULONG)strlen(elems[i].semantic_name) + 1;
        w_count(&w, slen);
        w_blob(&w, elems[i].semantic_name, slen);
        w_u32(&w, elems[i].semantic_index);
        w_u32(&w, elems[i].dxgi_format);
        w_u32(&w, elems[i].input_slot);
        w_u32(&w, elems[i].byte_offset);
        w_u32(&w, elems[i].slot_class);
        w_u32(&w, elems[i].step_rate);
    }
    w_u32(&w, count);
    w_count(&w, sig_len);
    w_blob(&w, sig_dxbc, sig_len);
    w_size_t(&w, sig_len);
    w_u64(&w, id);
    ok = ring_sync_hr(c, &w);
    w_free(&w);
    if (!ok) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_rs_state(NPT11_CLIENT *c, ULONG fill_mode, ULONG cull_mode,
                           ULONG front_ccw, ULONG depth_clip, ULONG scissor,
                           ULONGLONG *out_id)
{
    unsigned char buf[128];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 19), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_ptr(&w, 1);
    w_u32(&w, fill_mode);
    w_u32(&w, cull_mode);
    w_u32(&w, front_ccw);
    w_u32(&w, 0);
    w_f32(&w, 0.0f);
    w_f32(&w, 0.0f);
    w_u32(&w, depth_clip);
    w_u32(&w, scissor);
    w_u32(&w, 0);
    w_u32(&w, 0);
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_ds_state(NPT11_CLIENT *c, const NPT11_DS_DESC *d,
                           ULONGLONG *out_id)
{
    unsigned char buf[256];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 18), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_ptr(&w, 1);
    w_u32(&w, d->depth_enable);
    w_u32(&w, d->depth_write_mask);
    w_u32(&w, d->depth_func);
    w_u32(&w, d->stencil_enable);
    w_u32(&w, d->stencil_read_mask);
    w_u32(&w, d->stencil_write_mask);
    w_u32(&w, d->front_fail);
    w_u32(&w, d->front_depth_fail);
    w_u32(&w, d->front_pass);
    w_u32(&w, d->front_func);
    w_u32(&w, d->back_fail);
    w_u32(&w, d->back_depth_fail);
    w_u32(&w, d->back_pass);
    w_u32(&w, d->back_func);
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_create_blend_state(NPT11_CLIENT *c, const NPT11_BLEND_DESC *d,
                              ULONGLONG *out_id)
{
    unsigned char buf[512];
    WRITER w;
    ULONGLONG id = alloc_id(c);
    ULONG i;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_DEV, 17), NPT_CMD_FLAG_REPLY, c->dev_id);
    w_ptr(&w, 1);
    w_u32(&w, 0); /* AlphaToCoverageEnable */
    w_u32(&w, 0); /* IndependentBlendEnable */
    w_count(&w, 8);
    for (i = 0; i < 8; ++i) {
        w_u32(&w, d->blend_enable);
        w_u32(&w, d->src_blend);
        w_u32(&w, d->dest_blend);
        w_u32(&w, d->blend_op);
        w_u32(&w, d->src_blend_alpha);
        w_u32(&w, d->dest_blend_alpha);
        w_u32(&w, d->blend_op_alpha);
        w_u32(&w, d->write_mask);
    }
    w_u64(&w, id);
    if (!ring_sync_hr(c, &w)) return FALSE;
    *out_id = id;
    return TRUE;
}

BOOL npt11_update_buffer_range(NPT11_CLIENT *c, ULONGLONG res_id,
                               ULONG dst_off, const void *data,
                               ULONG byte_size)
{
    const unsigned char *src = (const unsigned char *)data;
    ULONG off = 0;
    static const unsigned char zeros[8] = { 0 };
    if (!byte_size || !data) return FALSE;
    while (off < byte_size) {
        NPT_CMD_RES_UPDATE upd;
        ULONG chunk = byte_size - off;
        ULONG aligned;
        if (chunk > 32768UL) chunk = 32768UL;
        aligned = (chunk + 7UL) & ~7UL;
        if (!ring_reserve(c, sizeof(upd) + aligned)) return FALSE;
        memset(&upd, 0, sizeof(upd));
        upd.header.cmd_type = NPT_CMD_RESOURCE_UPDATE;
        upd.header.object_id = res_id;
        upd.header.cmd_size = sizeof(upd) + aligned;
        upd.row_pitch = chunk;
        upd.byte_size = chunk;
        upd.has_box = 1;
        upd.box_left = dst_off + off;
        upd.box_top = 0;
        upd.box_front = 0;
        upd.box_right = dst_off + off + chunk;
        upd.box_bottom = 1;
        upd.box_back = 1;
        upd.context_id = c->ctx_obj_id;
        if (!ring_write(c, &upd, sizeof(upd))) return FALSE;
        if (!ring_write(c, src + off, chunk)) return FALSE;
        if (aligned > chunk) {
            if (!ring_write(c, zeros, aligned - chunk)) return FALSE;
        }
        ring_maybe_publish(c);
        off += chunk;
    }
    return TRUE;
}

BOOL npt11_update_subresource(NPT11_CLIENT *c, ULONGLONG res_id,
                              const void *data, ULONG byte_size)
{
    return npt11_update_buffer_range(c, res_id, 0UL, data, byte_size);
}

BOOL npt11_update_cb(NPT11_CLIENT *c, ULONGLONG res_id,
                     const void *data, ULONG byte_size)
{
    NPT_CMD_RES_UPDATE upd;
    ULONG aligned;
    static const unsigned char zeros[8] = { 0 };

    if (!c || !res_id || !data || !byte_size || byte_size > 32768UL) return FALSE;
    aligned = (byte_size + 7UL) & ~7UL;
    if (!ring_reserve(c, sizeof(upd) + aligned)) return FALSE;
    memset(&upd, 0, sizeof(upd));
    upd.header.cmd_type = NPT_CMD_RESOURCE_UPDATE;
    upd.header.object_id = res_id;
    upd.header.cmd_size = sizeof(upd) + aligned;
    upd.row_pitch = byte_size;
    upd.byte_size = byte_size;
    upd.has_box = 0;
    upd.context_id = c->ctx_obj_id;
    if (!ring_write(c, &upd, sizeof(upd))) return FALSE;
    if (!ring_write(c, data, byte_size)) return FALSE;
    if (aligned > byte_size) {
        if (!ring_write(c, zeros, aligned - byte_size)) return FALSE;
    }
    ring_maybe_publish(c);
    return TRUE;
}

BOOL npt11_update_tex2d_subresource(NPT11_CLIENT *c, ULONGLONG tex_id,
                                    ULONG subres, ULONG w_px, ULONG h_px,
                                    ULONG row_pitch, const void *data,
                                    BOOL is_bc)
{
    const unsigned char *src = (const unsigned char *)data;
    ULONG y = 0;
    ULONG max_units;
    static const unsigned char zeros[8] = { 0 };

    if (!w_px || !h_px || !row_pitch || !data) return FALSE;
    max_units = 32768UL / row_pitch;
    if (max_units == 0) max_units = 1UL;

    while (y < h_px) {
        NPT_CMD_RES_UPDATE upd;
        ULONG y_end, strip_bytes, aligned, src_off, box_b;
        if (is_bc) {
            ULONG total_rows_bc = (h_px + 3UL) & ~3UL;
            ULONG step_rows = max_units * 4UL;
            y_end = y + step_rows;
            if (y_end > total_rows_bc) y_end = total_rows_bc;
            src_off = (y / 4UL) * row_pitch;
            strip_bytes = ((y_end - y) / 4UL) * row_pitch;
            box_b = y_end;
        } else {
            y_end = y + max_units;
            if (y_end > h_px) y_end = h_px;
            src_off = y * row_pitch;
            strip_bytes = (y_end - y) * row_pitch;
            box_b = y_end;
        }
        aligned = (strip_bytes + 7UL) & ~7UL;
        if (sizeof(upd) + aligned > RING_BUF_SIZE) return FALSE;
        if (!ring_reserve(c, sizeof(upd) + aligned)) return FALSE;
        memset(&upd, 0, sizeof(upd));
        upd.header.cmd_type = NPT_CMD_RESOURCE_UPDATE;
        upd.header.object_id = tex_id;
        upd.header.cmd_size = sizeof(upd) + aligned;
        upd.subresource = subres;
        upd.row_pitch = row_pitch;
        upd.depth_pitch = strip_bytes;
        upd.byte_size = strip_bytes;
        // A whole-mip upload needs no box. BC payloads still use whole blocks
        // even when the logical mip is smaller than one block (2x2 or 1x1).
        if (y || box_b < h_px) {
            upd.has_box = 1;
            upd.box_top = y;
            upd.box_right = w_px;
            upd.box_bottom = box_b < h_px ? box_b : h_px;
            upd.box_back = 1;
        }
        upd.context_id = c->ctx_obj_id;
        if (!ring_write(c, &upd, sizeof(upd))) return FALSE;
        if (!ring_write(c, src + src_off, strip_bytes)) return FALSE;
        if (aligned > strip_bytes) {
            if (!ring_write(c, zeros, aligned - strip_bytes)) return FALSE;
        }
        ring_maybe_publish(c);
        y = y_end;
    }
    return TRUE;
}

BOOL npt11_update_tex3d_slice(NPT11_CLIENT *c, ULONGLONG tex_id, ULONG subres,
                              ULONG w_px, ULONG h_px, ULONG z_slice,
                              ULONG row_pitch, const void *slice_data, BOOL is_bc)
{
    const unsigned char *src = (const unsigned char *)slice_data;
    ULONG y = 0;
    ULONG max_units;
    static const unsigned char zeros[8] = { 0 };

    if (!w_px || !h_px || !row_pitch || !slice_data) return FALSE;
    max_units = 32768UL / row_pitch;
    if (max_units == 0) max_units = 1UL;

    while (y < h_px) {
        NPT_CMD_RES_UPDATE upd;
        ULONG y_end, strip_bytes, aligned, src_off, box_b;
        if (is_bc) {
            ULONG total_rows_bc = (h_px + 3UL) & ~3UL;
            ULONG step_rows = max_units * 4UL;
            y_end = y + step_rows;
            if (y_end > total_rows_bc) y_end = total_rows_bc;
            src_off = (y / 4UL) * row_pitch;
            strip_bytes = ((y_end - y) / 4UL) * row_pitch;
            box_b = y_end;
        } else {
            y_end = y + max_units;
            if (y_end > h_px) y_end = h_px;
            src_off = y * row_pitch;
            strip_bytes = (y_end - y) * row_pitch;
            box_b = y_end;
        }
        aligned = (strip_bytes + 7UL) & ~7UL;
        if (sizeof(upd) + aligned > RING_BUF_SIZE) return FALSE;
        if (!ring_reserve(c, sizeof(upd) + aligned)) return FALSE;
        memset(&upd, 0, sizeof(upd));
        upd.header.cmd_type = NPT_CMD_RESOURCE_UPDATE;
        upd.header.object_id = tex_id;
        upd.header.cmd_size = sizeof(upd) + aligned;
        upd.subresource = subres;
        upd.row_pitch = row_pitch;
        upd.depth_pitch = strip_bytes;
        upd.byte_size = strip_bytes;
        upd.has_box = 1;
        upd.box_left = 0;
        upd.box_right = w_px;
        upd.box_top = y;
        upd.box_bottom = box_b < h_px ? box_b : h_px;
        upd.box_front = z_slice;
        upd.box_back = z_slice + 1UL;
        upd.context_id = c->ctx_obj_id;
        if (!ring_write(c, &upd, sizeof(upd))) return FALSE;
        if (!ring_write(c, src + src_off, strip_bytes)) return FALSE;
        if (aligned > strip_bytes) {
            if (!ring_write(c, zeros, aligned - strip_bytes)) return FALSE;
        }
        ring_maybe_publish(c);
        y = y_end;
    }
    return TRUE;
}

BOOL npt11_om_set_rt(NPT11_CLIENT *c, ULONGLONG rtv_id, ULONGLONG dsv_id)
{
    unsigned char buf[128];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 26), 0, c->ctx_obj_id);
    w_u32(&w, 1); w_count(&w, 1); w_u64(&w, rtv_id); w_u64(&w, dsv_id);
    return ring_async(c, &w);
}

BOOL npt11_om_set_blend(NPT11_CLIENT *c, ULONGLONG bs_id, const float factor[4],
                        ULONG sample_mask)
{
    unsigned char buf[128];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 28), 0, c->ctx_obj_id);
    w_u64(&w, bs_id);
    if (factor) {
        w_count(&w, 4);
        w_f32(&w, factor[0]); w_f32(&w, factor[1]);
        w_f32(&w, factor[2]); w_f32(&w, factor[3]);
    } else {
        w_count(&w, 0);
    }
    w_u32(&w, sample_mask);
    return ring_async(c, &w);
}

BOOL npt11_om_set_ds(NPT11_CLIENT *c, ULONGLONG ds_id, ULONG stencil_ref)
{
    unsigned char buf[128];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 29), 0, c->ctx_obj_id);
    w_u64(&w, ds_id);
    w_u32(&w, stencil_ref);
    return ring_async(c, &w);
}

BOOL npt11_rs_set_state(NPT11_CLIENT *c, ULONGLONG rs_id)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 36), 0, c->ctx_obj_id);
    w_u64(&w, rs_id);
    return ring_async(c, &w);
}

BOOL npt11_rs_set_viewport(NPT11_CLIENT *c, const NPT11_VIEWPORT *vp)
{
    unsigned char buf[128];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 37), 0, c->ctx_obj_id);
    w_u32(&w, 1); w_count(&w, 1);
    w_f32(&w, vp->top_left_x); w_f32(&w, vp->top_left_y);
    w_f32(&w, vp->width); w_f32(&w, vp->height);
    w_f32(&w, vp->min_depth); w_f32(&w, vp->max_depth);
    return ring_async(c, &w);
}

BOOL npt11_rs_set_scissor(NPT11_CLIENT *c, LONG left, LONG top,
                          LONG right, LONG bottom)
{
    unsigned char buf[128];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 38), 0, c->ctx_obj_id);
    w_u32(&w, 1); w_count(&w, 1);
    w_i32(&w, left); w_i32(&w, top);
    w_i32(&w, right); w_i32(&w, bottom);
    return ring_async(c, &w);
}

BOOL npt11_clear_rtv(NPT11_CLIENT *c, ULONGLONG rtv_id, const float rgba[4])
{
    unsigned char buf[128];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 43), 0, c->ctx_obj_id);
    w_u64(&w, rtv_id); w_count(&w, 4);
    w_f32(&w, rgba[0]); w_f32(&w, rgba[1]); w_f32(&w, rgba[2]); w_f32(&w, rgba[3]);
    return ring_async(c, &w);
}

BOOL npt11_clear_dsv(NPT11_CLIENT *c, ULONGLONG dsv_id, ULONG flags,
                     float depth, ULONG stencil)
{
    unsigned char buf[128];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 46), 0, c->ctx_obj_id);
    w_u64(&w, dsv_id);
    w_u32(&w, flags);
    w_f32(&w, depth);
    w_u32(&w, stencil & 0xFFUL);
    return ring_async(c, &w);
}

BOOL npt11_ia_set_il(NPT11_CLIENT *c, ULONGLONG il_id)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 10), 0, c->ctx_obj_id);
    w_u64(&w, il_id);
    return ring_async(c, &w);
}

BOOL npt11_ia_set_vb(NPT11_CLIENT *c, ULONG slot, ULONGLONG vb_id,
                     ULONG stride, ULONG offset)
{
    unsigned char buf[128];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 11), 0, c->ctx_obj_id);
    w_u32(&w, slot); w_u32(&w, 1);
    w_count(&w, 1); w_u64(&w, vb_id);
    w_count(&w, 1); w_u32(&w, stride);
    w_count(&w, 1); w_u32(&w, offset);
    return ring_async(c, &w);
}

BOOL npt11_ia_set_ib(NPT11_CLIENT *c, ULONGLONG ib_id, ULONG dxgi_fmt, ULONG offset)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 12), 0, c->ctx_obj_id);
    w_u64(&w, ib_id);
    w_u32(&w, dxgi_fmt);
    w_u32(&w, offset);
    return ring_async(c, &w);
}

BOOL npt11_ia_set_topology(NPT11_CLIENT *c, ULONG topology)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 17), 0, c->ctx_obj_id);
    w_u32(&w, topology);
    return ring_async(c, &w);
}

BOOL npt11_vs_set_shader(NPT11_CLIENT *c, ULONGLONG vs_id)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 4), 0, c->ctx_obj_id);
    w_u64(&w, vs_id); w_count(&w, 0); w_u32(&w, 0);
    return ring_async(c, &w);
}

BOOL npt11_ps_set_shader(NPT11_CLIENT *c, ULONGLONG ps_id)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 2), 0, c->ctx_obj_id);
    w_u64(&w, ps_id); w_count(&w, 0); w_u32(&w, 0);
    return ring_async(c, &w);
}

BOOL npt11_vs_set_cb(NPT11_CLIENT *c, ULONG slot, ULONGLONG cb_id)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 0), 0, c->ctx_obj_id);
    w_u32(&w, slot); w_u32(&w, 1); w_count(&w, 1); w_u64(&w, cb_id);
    return ring_async(c, &w);
}

BOOL npt11_ps_set_cb(NPT11_CLIENT *c, ULONG slot, ULONGLONG cb_id)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 9), 0, c->ctx_obj_id);
    w_u32(&w, slot); w_u32(&w, 1); w_count(&w, 1); w_u64(&w, cb_id);
    return ring_async(c, &w);
}

static BOOL set_texture_slots(NPT11_CLIENT *c, ULONG method, ULONG start_slot,
                              ULONG count, const ULONGLONG *ids)
{
    unsigned char buf[256];
    WRITER w;
    ULONG i;
    if (count > 16) return FALSE;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, method), 0, c->ctx_obj_id);
    w_u32(&w, start_slot);
    w_u32(&w, count);
    w_count(&w, count);
    for (i = 0; i < count; ++i)
        w_u64(&w, ids ? ids[i] : (ULONGLONG)0);
    return ring_async(c, &w);
}

BOOL npt11_ps_set_srvs(NPT11_CLIENT *c, ULONG start_slot, ULONG num_views,
                        const ULONGLONG *srv_ids)
{
    return set_texture_slots(c, 1, start_slot, num_views, srv_ids);
}

BOOL npt11_ps_set_samplers(NPT11_CLIENT *c, ULONG start_slot, ULONG num_samps,
                           const ULONGLONG *samp_ids)
{
    return set_texture_slots(c, 3, start_slot, num_samps, samp_ids);
}

BOOL npt11_vs_set_srvs(NPT11_CLIENT *c, ULONG count, const ULONGLONG *ids)
{
    return set_texture_slots(c, 18, 0, count, ids);
}

BOOL npt11_vs_set_samplers(NPT11_CLIENT *c, ULONG count, const ULONGLONG *ids)
{
    return set_texture_slots(c, 19, 0, count, ids);
}

BOOL npt11_draw(NPT11_CLIENT *c, ULONG vertex_count, ULONG start_vertex)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 6), 0, c->ctx_obj_id);
    w_u32(&w, vertex_count);
    w_u32(&w, start_vertex);
    return ring_async(c, &w);
}

BOOL npt11_draw_indexed(NPT11_CLIENT *c, ULONG index_count,
                        ULONG start_index, LONG base_vertex)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 5), 0, c->ctx_obj_id);
    w_u32(&w, index_count);
    w_u32(&w, start_index);
    w_i32(&w, base_vertex);
    return ring_async(c, &w);
}

BOOL npt11_copy_resource(NPT11_CLIENT *c, ULONGLONG dst_id, ULONGLONG src_id)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 40), 0, c->ctx_obj_id);
    w_u64(&w, dst_id);
    w_u64(&w, src_id);
    return ring_async(c, &w);
}

BOOL npt11_copy_tex2d_region(NPT11_CLIENT *c, ULONGLONG dst_id, ULONG dst_subres, ULONG x, ULONG y,
                             ULONGLONG src_id, ULONG src_subres, const RECT *box)
{
    unsigned char buf[128];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 39), 0, c->ctx_obj_id);
    w_u64(&w, dst_id);
    w_u32(&w, dst_subres);
    w_u32(&w, x);
    w_u32(&w, y);
    w_u32(&w, 0);
    w_u64(&w, src_id);
    w_u32(&w, src_subres);
    w_ptr(&w, box != NULL);
    if (box) {
        w_u32(&w, (ULONG)box->left);
        w_u32(&w, (ULONG)box->top);
        w_u32(&w, 0);
        w_u32(&w, (ULONG)box->right);
        w_u32(&w, (ULONG)box->bottom);
        w_u32(&w, 1);
    }
    return ring_async(c, &w);
}

BOOL npt11_flush(NPT11_CLIENT *c)
{
    unsigned char buf[64];
    WRITER w;
    w_init_buf(&w, buf, sizeof(buf), NPT_COM(NPT_IFACE_D3D11_CTX, 104), 0, c->ctx_obj_id);
    return ring_async(c, &w);
}

BOOL npt11_map_read_tex2d(NPT11_CLIENT *c, ULONGLONG stg_tex_id,
                          ULONG w_px, ULONG h_px, unsigned char *out_bgra,
                          ULONG *out_pitch, BOOL defer_unmap)
{
    NPT_CMD_MAP map_cmd;
    NPT_MAP_REPLY map_rep;
    NPT_CMD_UNMAP unmap_cmd;
    NPT_REPLY_HDR unmap_rep;
    ULONG y;

    memset(&map_cmd, 0, sizeof(map_cmd));
    map_cmd.header.cmd_type = NPT_CMD_RESOURCE_MAP;
    map_cmd.header.cmd_flags = NPT_CMD_FLAG_REPLY;
    map_cmd.header.cmd_size = sizeof(map_cmd);
    map_cmd.context_id = c->ctx_obj_id;
    map_cmd.resource_id = stg_tex_id;
    map_cmd.access_flags = NPT_MAP_ACCESS_READ;
    map_cmd.shmem_res_id = c->read_res_id;
    map_cmd.byte_size = c->read_size;
    map_cmd.mip_rows = h_px;
    map_cmd.mip_depth = 1;
    if (!ring_sync(c, &map_cmd, sizeof(map_cmd), &map_rep, sizeof(map_rep)))
        return FALSE;

    if (out_pitch) *out_pitch = map_rep.row_pitch;
    if (map_rep.row_pitch < w_px * 4 ||
        (ULONGLONG)map_rep.row_pitch * h_px > c->read_size ||
        map_rep.mapped_size < (ULONG)(map_rep.row_pitch * h_px)) {
        memset(&unmap_cmd, 0, sizeof(unmap_cmd));
        unmap_cmd.header.cmd_type = NPT_CMD_RESOURCE_UNMAP;
        unmap_cmd.header.cmd_flags = NPT_CMD_FLAG_REPLY;
        unmap_cmd.header.cmd_size = sizeof(unmap_cmd);
        unmap_cmd.context_id = c->ctx_obj_id;
        unmap_cmd.resource_id = stg_tex_id;
        unmap_cmd.shmem_res_id = c->read_res_id;
        (void)ring_sync(c, &unmap_cmd, sizeof(unmap_cmd), &unmap_rep, sizeof(unmap_rep));
        return FALSE;
    }

    if (map_rep.row_pitch == w_px * 4) {
        memcpy(out_bgra, c->read_va, (ULONG)h_px * w_px * 4);
    } else {
        for (y = 0; y < h_px; ++y) {
            memcpy(out_bgra + (ULONG)y * w_px * 4,
                   c->read_va + (ULONG)y * map_rep.row_pitch,
                   w_px * 4);
        }
    }

    memset(&unmap_cmd, 0, sizeof(unmap_cmd));
    unmap_cmd.header.cmd_type = NPT_CMD_RESOURCE_UNMAP;
    unmap_cmd.header.cmd_flags = NPT_CMD_FLAG_REPLY;
    unmap_cmd.header.cmd_size = sizeof(unmap_cmd);
    unmap_cmd.context_id = c->ctx_obj_id;
    unmap_cmd.resource_id = stg_tex_id;
    unmap_cmd.shmem_res_id = c->read_res_id;
    /* A successful Present has copied the read-only mapping to private
     * guest memory. The paired UNMAP performs no SHM writeback; host
     * resource ordering is preserved by the FIFO. Next MAP/Copy and
     * release are ordered behind it, and npt11_close drains the ring.
     * Retain synchronous UNMAP for explicit readback and failure cleanup. */
    if (defer_unmap) {
        if (!c->ring_created || (*c->status & NPT_RING_STATUS_FATAL_BIT)) return FALSE;
        unmap_cmd.header.cmd_flags = 0;
        if (!ring_reserve(c, sizeof(unmap_cmd)) ||
            !ring_write(c, &unmap_cmd, sizeof(unmap_cmd))) return FALSE;
        ring_maybe_publish(c);
        return (*c->status & NPT_RING_STATUS_FATAL_BIT) == 0;
    }
    return ring_sync(c, &unmap_cmd, sizeof(unmap_cmd), &unmap_rep, sizeof(unmap_rep));
}

BOOL npt11_export_scanout_blob(NPT11_CLIENT *c, ULONGLONG tex_id,
                               ULONG *out_res_id, ULONG *out_stride,
                               ULONG *out_offset, ULONG *out_size)
{
    NPT_CMD_EXPORT_BLOB cmd;
    NPT_REPLY_HDR rep;
    XPNPT_SCANOUT_BLOB_CREATE_IN cin;
    XPNPT_SCANOUT_BLOB_CREATE_OUT cout;
    ULONGLONG blob_id, total_size, plane0_offset, plane0_pitch, full_size;
    ULONG num_planes;
    unsigned char meta[88];
    DWORD bytes = 0;

    if (!c || !c->ring_created || c->abi_version < 2UL || !tex_id || !c->read_va)
        return FALSE;
    if (c->read_size < 88UL)
        return FALSE;

    blob_id = c->next_blob_id++;
    if (!blob_id) blob_id = c->next_blob_id++;

    memset(c->read_va, 0, 88);
    full_barrier();

    memset(&cmd, 0, sizeof(cmd));
    cmd.header.cmd_type = NPT_CMD_SHARED_EXPORT_BLOB;
    cmd.header.cmd_flags = NPT_CMD_FLAG_REPLY;
    cmd.header.object_id = tex_id;
    cmd.header.cmd_size = sizeof(cmd);
    cmd.blob_id = blob_id;
    cmd.shmem_res_id = c->read_res_id;
    cmd.shmem_offset = 0UL;

    if (!ring_sync(c, &cmd, sizeof(cmd), &rep, sizeof(rep)))
        return FALSE;

    full_barrier();
    memcpy(meta, c->read_va, sizeof(meta));
    /* Verified layout written by _npt_shared_export_blob (88 bytes):
     * +0x00 u64 drm_modifier
     * +0x08 u64 size
     * +0x10 u32 num_planes
     * +0x14 u32 flags
     * +0x18 u64 planes[0].offset
     * +0x20 u64 planes[0].pitch
     */
    memcpy(&total_size, meta + 8, 8);
    memcpy(&num_planes, meta + 16, 4);
    memcpy(&plane0_offset, meta + 24, 8);
    memcpy(&plane0_pitch, meta + 32, 8);

    if (num_planes < 1UL || !plane0_pitch || !total_size)
        return FALSE;
    full_size = plane0_offset + total_size;
    if (full_size < total_size || full_size > 0xFFFFFFFFULL)
        return FALSE;

    memset(&cin, 0, sizeof(cin));
    cin.size = (ULONG)full_size;
    cin.blob_id = blob_id;
    memset(&cout, 0, sizeof(cout));
    if (!DeviceIoControl(c->dev, IOCTL_XPNPT_SCANOUT_BLOB_CREATE,
                         &cin, sizeof(cin), &cout, sizeof(cout), &bytes, NULL))
        return FALSE;

    if (out_res_id) *out_res_id = cout.res_id;
    if (out_stride) *out_stride = (ULONG)plane0_pitch;
    if (out_offset) *out_offset = (ULONG)plane0_offset;
    if (out_size)   *out_size   = (ULONG)total_size;
    return TRUE;
}

void npt11_destroy_scanout_blob(NPT11_CLIENT *c, ULONG res_id)
{
    XPNPT_BLOB_DESTROY_IN bd;
    DWORD bytes = 0;
    if (!c || !c->dev || c->dev == INVALID_HANDLE_VALUE || !res_id) return;
    bd.res_id = res_id;
    (void)DeviceIoControl(c->dev, IOCTL_XPNPT_BLOB_DESTROY,
                          &bd, sizeof(bd), NULL, 0, &bytes, NULL);
}

BOOL npt11_set_scanout_blob(NPT11_CLIENT *c, ULONG res_id,
                            ULONG w, ULONG h, ULONG virtio_fmt,
                            ULONG stride, ULONG offset)
{
    XPNPT_SET_SCANOUT_BLOB_IN in;
    DWORD bytes = 0;
    if (!c || !c->dev || c->dev == INVALID_HANDLE_VALUE || c->abi_version < 2UL)
        return FALSE;
    memset(&in, 0, sizeof(in));
    in.scanout_id = 0UL;
    in.res_id = res_id;
    in.x = 0UL;
    in.y = 0UL;
    in.width = w;
    in.height = h;
    in.format = virtio_fmt;
    in.stride = stride;
    in.offset = offset;
    return DeviceIoControl(c->dev, IOCTL_XPNPT_SET_SCANOUT_BLOB,
                           &in, sizeof(in), NULL, 0, &bytes, NULL);
}

BOOL npt11_flush_scanout(NPT11_CLIENT *c, ULONG res_id, ULONG w, ULONG h)
{
    XPNPT_FLUSH_SCANOUT_IN in;
    DWORD bytes = 0;
    if (!c || !c->dev || c->dev == INVALID_HANDLE_VALUE || c->abi_version < 2UL)
        return FALSE;
    memset(&in, 0, sizeof(in));
    in.res_id = res_id;
    in.x = 0UL;
    in.y = 0UL;
    in.width = w;
    in.height = h;
    return DeviceIoControl(c->dev, IOCTL_XPNPT_FLUSH_SCANOUT,
                           &in, sizeof(in), NULL, 0, &bytes, NULL);
}

BOOL npt11_has_hardware_cursor(NPT11_CLIENT *c)
{
    DWORD returned = 0;
    ULONG active = 0;
    return DeviceIoControl(c->dev, IOCTL_XPNPT_GET_CURSOR_STATUS, NULL, 0,
                           &active, sizeof(active), &returned, NULL) &&
           returned == sizeof(active) && active != 0;
}
