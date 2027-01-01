// SPDX-License-Identifier: MIT
// XP SP3 x86 user-mode client: submits Neptune v2 D3D11 commands over the
// xpnpt.sys shared ring to libdxmt-native.dylib (Metal), renders two distinct
// frames to a 256x256 BGRA8 offscreen target, reads back via RESOURCE_MAP,
// verifies pixels, and presents Frame 1 in a Win32 window via StretchDIBits.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xpnpt_ioctl.h"

#define TEX_W            256
#define TEX_H            256
#define RING_BLOB_SIZE   65536UL
#define READ_BLOB_SIZE   (512UL * 1024UL)

#define RING_HEAD_OFF    0UL
#define RING_TAIL_OFF    64UL
#define RING_STATUS_OFF  128UL
#define RING_EXTRA_OFF   192UL
#define RING_EXTRA_SIZE  4UL
#define RING_BUF_OFF     256UL
#define RING_BUF_SIZE    32768UL
#define RING_BUF_MASK    (RING_BUF_SIZE - 1UL)
#define RING_REPLY_OFF   36864UL
#define RING_REPLY_SIZE  16384UL
#define RING_ID          1UL

#define NPT_RING_STATUS_FATAL_BIT 2UL
#define NPT_CMD_FLAG_REPLY        1UL
#define NPT_MAP_ACCESS_READ       1UL

#define NPT_CMD_SET_REPLY_STREAM  0x00000000UL
#define NPT_CMD_RING_CREATE       0x00010000UL
#define NPT_CMD_RING_DESTROY      0x00010001UL
#define NPT_CMD_RING_NOTIFY       0x00010002UL
#define NPT_CMD_COM_RELEASE       0x00020000UL
#define NPT_CMD_RESOURCE_UPDATE   0x00030000UL
#define NPT_CMD_RESOURCE_MAP      0x00030001UL
#define NPT_CMD_RESOURCE_UNMAP    0x00030002UL
#define NPT_CMD_D3D11_CREATE_DEV  0x02000000UL

#define NPT_IFACE_D3D11_DEV       87UL
#define NPT_IFACE_D3D11_CTX       76UL
#define NPT_COM(iface, method)    (0xFF000000UL | ((ULONG)(iface) << 8) | (ULONG)(method))

#define DXGI_FORMAT_R32G32B32A32_FLOAT 2UL
#define DXGI_FORMAT_R32G32B32_FLOAT    6UL
#define DXGI_FORMAT_R32G32_FLOAT       16UL
#define DXGI_FORMAT_B8G8R8A8_UNORM     87UL

#define D3D_DRIVER_TYPE_HARDWARE       1UL
#define D3D_FEATURE_LEVEL_11_0         0xb000UL
#define D3D_FEATURE_LEVEL_10_1         0xa100UL
#define D3D11_SDK_VERSION_VAL          7UL
#define D3D11_USAGE_DEFAULT            0UL
#define D3D11_USAGE_STAGING            3UL
#define D3D11_BIND_VERTEX_BUFFER       1UL
#define D3D11_BIND_RENDER_TARGET       32UL
#define D3D11_CPU_ACCESS_READ          0x20000UL
#define D3D11_FILL_SOLID               3UL
#define D3D11_CULL_NONE                1UL
#define D3D11_PRIMITIVE_TRIANGLELIST   4UL

#define ID_DEVICE   1ULL
#define ID_CONTEXT  2ULL
#define ID_RT_TEX   3ULL
#define ID_STG_TEX  4ULL
#define ID_RTV      5ULL
#define ID_VB       6ULL
#define ID_VS       7ULL
#define ID_PS       8ULL
#define ID_IL       9ULL
#define ID_RS       10ULL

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

typedef struct _VTX4 {
    float x, y, z;
    float u, v;
    float r, g, b, a;
} VTX4;

/* Compile-time layout assertions (C89 safe) */
typedef char chk_hdr[(sizeof(NPT_HDR) == 24) ? 1 : -1];
typedef char chk_set_reply[(sizeof(NPT_CMD_SET_REPLY) == 40) ? 1 : -1];
typedef char chk_create_ring[(sizeof(NPT_CMD_CREATE_RING) == 88) ? 1 : -1];
typedef char chk_ring_simple[(sizeof(NPT_CMD_RING_SIMPLE) == 32) ? 1 : -1];
typedef char chk_res_update[(sizeof(NPT_CMD_RES_UPDATE) == 80) ? 1 : -1];
typedef char chk_map[(sizeof(NPT_CMD_MAP) == 96) ? 1 : -1];
typedef char chk_map_reply[(sizeof(NPT_MAP_REPLY) == 24) ? 1 : -1];
typedef char chk_unmap[(sizeof(NPT_CMD_UNMAP) == 80) ? 1 : -1];
typedef char chk_vtx4[(sizeof(VTX4) == 36) ? 1 : -1];

/* Verified MD5-signed SM4 DXBC blobs from Source/probes/win7-d3d/dxtest/shaders_dxtest.h */
static const unsigned char kDXBC_VS4_PosUvCol[452] = {
    0x44, 0x58, 0x42, 0x43, 0x15, 0x43, 0xf4, 0x5d, 0xce, 0xef, 0x65, 0x78,
    0x2a, 0xe8, 0xca, 0xe9, 0xf7, 0xef, 0x7c, 0xf7, 0x01, 0x00, 0x00, 0x00,
    0xc4, 0x01, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x2c, 0x00, 0x00, 0x00,
    0x9c, 0x00, 0x00, 0x00, 0x10, 0x01, 0x00, 0x00, 0x49, 0x53, 0x47, 0x4e,
    0x68, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x07, 0x00, 0x00,
    0x59, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x03, 0x00, 0x00,
    0x62, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x0f, 0x0f, 0x00, 0x00,
    0x50, 0x4f, 0x53, 0x49, 0x54, 0x49, 0x4f, 0x4e, 0x00, 0x54, 0x45, 0x58,
    0x43, 0x4f, 0x4f, 0x52, 0x44, 0x00, 0x43, 0x4f, 0x4c, 0x4f, 0x52, 0x00,
    0x4f, 0x53, 0x47, 0x4e, 0x6c, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x08, 0x00, 0x00, 0x00, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0f, 0x00, 0x00, 0x00, 0x5c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x03, 0x0c, 0x00, 0x00, 0x65, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x0f, 0x00, 0x00, 0x00, 0x53, 0x56, 0x5f, 0x50, 0x6f, 0x73, 0x69, 0x74,
    0x69, 0x6f, 0x6e, 0x00, 0x54, 0x45, 0x58, 0x43, 0x4f, 0x4f, 0x52, 0x44,
    0x00, 0x43, 0x4f, 0x4c, 0x4f, 0x52, 0x00, 0xab, 0x53, 0x48, 0x44, 0x52,
    0xac, 0x00, 0x00, 0x00, 0x40, 0x00, 0x01, 0x00, 0x2b, 0x00, 0x00, 0x00,
    0x6a, 0x08, 0x00, 0x01, 0x5f, 0x00, 0x00, 0x03, 0x72, 0x10, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x5f, 0x00, 0x00, 0x03, 0x32, 0x10, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x5f, 0x00, 0x00, 0x03, 0xf2, 0x10, 0x10, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x67, 0x00, 0x00, 0x04, 0xf2, 0x20, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x03,
    0x32, 0x20, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x03,
    0xf2, 0x20, 0x10, 0x00, 0x02, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x05,
    0x72, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x1e, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x05, 0x82, 0x20, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x40, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3f,
    0x36, 0x00, 0x00, 0x05, 0x32, 0x20, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x46, 0x1e, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x05,
    0xf2, 0x20, 0x10, 0x00, 0x02, 0x00, 0x00, 0x00, 0x46, 0x1e, 0x10, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x3e, 0x00, 0x00, 0x01
};

static const unsigned char kDXBC_PS4_Color[280] = {
    0x44, 0x58, 0x42, 0x43, 0x13, 0x3f, 0x0f, 0x16, 0xa8, 0x99, 0x68, 0xcc,
    0x90, 0x20, 0xae, 0xe7, 0xc6, 0x07, 0x42, 0xf2, 0x01, 0x00, 0x00, 0x00,
    0x18, 0x01, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x2c, 0x00, 0x00, 0x00,
    0xa0, 0x00, 0x00, 0x00, 0xd4, 0x00, 0x00, 0x00, 0x49, 0x53, 0x47, 0x4e,
    0x6c, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00,
    0x5c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x65, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x0f, 0x0f, 0x00, 0x00,
    0x53, 0x56, 0x5f, 0x50, 0x6f, 0x73, 0x69, 0x74, 0x69, 0x6f, 0x6e, 0x00,
    0x54, 0x45, 0x58, 0x43, 0x4f, 0x4f, 0x52, 0x44, 0x00, 0x43, 0x4f, 0x4c,
    0x4f, 0x52, 0x00, 0xab, 0x4f, 0x53, 0x47, 0x4e, 0x2c, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x53, 0x56, 0x5f, 0x54,
    0x61, 0x72, 0x67, 0x65, 0x74, 0x00, 0xab, 0xab, 0x53, 0x48, 0x44, 0x52,
    0x3c, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00,
    0x6a, 0x08, 0x00, 0x01, 0x62, 0x10, 0x00, 0x03, 0xf2, 0x10, 0x10, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x03, 0xf2, 0x20, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x05, 0xf2, 0x20, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x46, 0x1e, 0x10, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x3e, 0x00, 0x00, 0x01
};

typedef struct _CLIENT {
    HANDLE dev;
    ULONG ctx_id;
    ULONG ring_res_id;
    ULONG read_res_id;
    unsigned char *ring_va;
    unsigned char *read_va;
    volatile ULONG *head;
    volatile ULONG *tail;
    volatile ULONG *status;
    unsigned char *ring_buf;
    unsigned char *reply_buf;
    ULONG cur_tail;
    BOOL ring_created;
} CLIENT;

typedef struct _WRITER {
    unsigned char buf[2048];
    ULONG pos;
} WRITER;

static void full_barrier(void)
{
    volatile LONG dummy = 0;
    InterlockedExchange(&dummy, 1);
}

static void w_init(WRITER *w, ULONG cmd_type, ULONG cmd_flags, ULONGLONG object_id)
{
    NPT_HDR hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.cmd_type = cmd_type;
    hdr.cmd_flags = cmd_flags;
    hdr.object_id = object_id;
    w->pos = 0;
    memcpy(w->buf, &hdr, sizeof(hdr));
    w->pos = sizeof(hdr);
}

static void w_bytes(WRITER *w, const void *src, ULONG len)
{
    if (w->pos + len > sizeof(w->buf)) {
        fprintf(stderr, "writer overflow\n");
        exit(99);
    }
    memcpy(w->buf + w->pos, src, len);
    w->pos += len;
}

static void w_u32(WRITER *w, ULONG v) { w_bytes(w, &v, 4); }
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
    NPT_HDR *hdr = (NPT_HDR *)w->buf;
    hdr->cmd_size = w->pos;
}

static BOOL submit_3d(CLIENT *c, const void *data, ULONG len)
{
    DWORD bytes = 0;
    return DeviceIoControl(c->dev, IOCTL_XPNPT_SUBMIT_3D,
                           (LPVOID)data, len, NULL, 0, &bytes, NULL);
}

static BOOL ring_notify(CLIENT *c)
{
    NPT_CMD_RING_SIMPLE cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.header.cmd_type = NPT_CMD_RING_NOTIFY;
    cmd.header.cmd_size = sizeof(cmd);
    cmd.ring_id = RING_ID;
    return submit_3d(c, &cmd, sizeof(cmd));
}

static BOOL ring_write(CLIENT *c, const void *data, ULONG len)
{
    const unsigned char *src = (const unsigned char *)data;
    ULONG off, first, head, spins = 0;
    if (len > RING_BUF_SIZE) return FALSE;
    while (spins < 5000) {
        head = *c->head;
        if (c->cur_tail + len - head <= RING_BUF_SIZE) break;
        if (*c->status & NPT_RING_STATUS_FATAL_BIT) {
            fprintf(stderr, "ring FATAL bit set while waiting for space\n");
            return FALSE;
        }
        Sleep(1);
        ++spins;
    }
    if (spins >= 5000) {
        fprintf(stderr, "ring space timeout\n");
        return FALSE;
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

static BOOL ring_flush_wait(CLIENT *c, ULONG timeout_ms)
{
    ULONG target = c->cur_tail;
    ULONG start = GetTickCount();
    full_barrier();
    *c->tail = target;
    full_barrier();
    if (!ring_notify(c)) {
        fprintf(stderr, "NOTIFY_RING failed err=%lu\n", GetLastError());
        return FALSE;
    }
    for (;;) {
        ULONG head = *c->head;
        ULONG st = *c->status;
        if ((ULONG)(head - target) < 0x80000000UL) {
            full_barrier();
            return TRUE;
        }
        if (st & NPT_RING_STATUS_FATAL_BIT) {
            fprintf(stderr, "ring FATAL! status=0x%08lx head=%lu target=%lu\n",
                    st, head, target);
            return FALSE;
        }
        if (GetTickCount() - start > timeout_ms) {
            fprintf(stderr, "ring wait timeout! status=0x%08lx head=%lu target=%lu\n",
                    st, head, target);
            return FALSE;
        }
        Sleep(1);
    }
}

static BOOL ring_sync(CLIENT *c, const void *cmd, ULONG cmd_len,
                      void *reply, ULONG reply_len, const char *label)
{
    NPT_CMD_SET_REPLY set_cmd;
    NPT_REPLY_HDR *rh;
    const NPT_HDR *ch = (const NPT_HDR *)cmd;

    if (reply_len > RING_REPLY_SIZE || reply_len < sizeof(NPT_REPLY_HDR)) return FALSE;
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
    if (!ring_flush_wait(c, 15000)) {
        fprintf(stderr, "%s: ring wait failed\n", label);
        return FALSE;
    }
    memcpy(reply, c->reply_buf, reply_len);
    rh = (NPT_REPLY_HDR *)reply;
    if (rh->cmd_type != ch->cmd_type) {
        fprintf(stderr, "%s: reply cmd_type mismatch got=0x%08lx expected=0x%08lx\n",
                label, rh->cmd_type, ch->cmd_type);
        return FALSE;
    }
    if ((LONG)rh->cmd_return < 0) {
        fprintf(stderr, "%s: HRESULT failed 0x%08lx\n", label, rh->cmd_return);
        return FALSE;
    }
    return TRUE;
}

static BOOL ring_sync_hr(CLIENT *c, WRITER *w, const char *label)
{
    NPT_REPLY_HDR rep;
    w_finish(w);
    return ring_sync(c, w->buf, w->pos, &rep, sizeof(rep), label);
}

static BOOL ring_async(CLIENT *c, WRITER *w)
{
    w_finish(w);
    return ring_write(c, w->buf, w->pos);
}

static void send_com_release(CLIENT *c, ULONGLONG obj_id)
{
    NPT_HDR hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.cmd_type = NPT_CMD_COM_RELEASE;
    hdr.object_id = obj_id;
    hdr.cmd_size = sizeof(hdr);
    (void)ring_write(c, &hdr, sizeof(hdr));
}

static BOOL setup_client(CLIENT *c)
{
    XPNPT_INFO info;
    XPNPT_CTX_CREATE_IN cin;
    XPNPT_CTX_CREATE_OUT cout;
    XPNPT_BLOB_CREATE_IN bin;
    XPNPT_BLOB_CREATE_OUT bout;
    NPT_CMD_CREATE_RING cr;
    DWORD bytes = 0;

    memset(c, 0, sizeof(*c));
    c->dev = CreateFileA(XPNPT_WIN32_PATH_A, GENERIC_READ | GENERIC_WRITE,
                         0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (c->dev == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Failed to open %s (err=%lu)\n",
                XPNPT_WIN32_PATH_A, GetLastError());
        return FALSE;
    }

    memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(c->dev, IOCTL_XPNPT_GET_INFO,
                         NULL, 0, &info, sizeof(info), &bytes, NULL)) {
        fprintf(stderr, "GET_INFO failed (err=%lu)\n", GetLastError());
        return FALSE;
    }
    printf("xpnpt abi=%lu wire=%lu caps=0x%08lx capsets=%lu bar4=0x%08lx%08lx (%lu MiB)\n",
           info.abi_version, info.wire_version, info.caps_flags, info.capset_count,
           info.bar4_hi, info.bar4_lo, info.hostmem_size / (1024UL * 1024UL));

    memset(&cin, 0, sizeof(cin));
    strcpy(cin.name, "xptri");
    if (!DeviceIoControl(c->dev, IOCTL_XPNPT_CTX_CREATE,
                         &cin, sizeof(cin), &cout, sizeof(cout), &bytes, NULL)) {
        fprintf(stderr, "CTX_CREATE failed (err=%lu)\n", GetLastError());
        return FALSE;
    }
    c->ctx_id = cout.ctx_id;

    /* Create ring blob */
    bin.size = RING_BLOB_SIZE;
    if (!DeviceIoControl(c->dev, IOCTL_XPNPT_BLOB_CREATE,
                         &bin, sizeof(bin), &bout, sizeof(bout), &bytes, NULL)) {
        fprintf(stderr, "ring BLOB_CREATE failed (err=%lu)\n", GetLastError());
        return FALSE;
    }
    c->ring_res_id = bout.res_id;
    c->ring_va = (unsigned char *)(ULONG_PTR)bout.user_va;
    c->head = (volatile ULONG *)(c->ring_va + RING_HEAD_OFF);
    c->tail = (volatile ULONG *)(c->ring_va + RING_TAIL_OFF);
    c->status = (volatile ULONG *)(c->ring_va + RING_STATUS_OFF);
    c->ring_buf = c->ring_va + RING_BUF_OFF;
    c->reply_buf = c->ring_va + RING_REPLY_OFF;

    /* Create readback blob BEFORE CREATE_RING so it is visible immediately */
    bin.size = READ_BLOB_SIZE;
    if (!DeviceIoControl(c->dev, IOCTL_XPNPT_BLOB_CREATE,
                         &bin, sizeof(bin), &bout, sizeof(bout), &bytes, NULL)) {
        fprintf(stderr, "readback BLOB_CREATE failed (err=%lu)\n", GetLastError());
        return FALSE;
    }
    c->read_res_id = bout.res_id;
    c->read_va = (unsigned char *)(ULONG_PTR)bout.user_va;

    /* Host requires head and status to be 0 before CREATE_RING */
    *c->head = 0;
    *c->tail = 0;
    *c->status = 0;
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
    cr.idle_timeout = 1000000ULL;
    if (!submit_3d(c, &cr, sizeof(cr))) {
        fprintf(stderr, "CREATE_RING failed (err=%lu)\n", GetLastError());
        return FALSE;
    }
    c->ring_created = TRUE;
    printf("ctx=%lu ring_res=%lu read_res=%lu ring_va=%p read_va=%p\n",
           c->ctx_id, c->ring_res_id, c->read_res_id, c->ring_va, c->read_va);
    return TRUE;
}

static void teardown_client(CLIENT *c, BOOL release_d3d)
{
    DWORD bytes = 0;
    if (c->dev == INVALID_HANDLE_VALUE || !c->dev) return;

    if (c->ring_created && release_d3d) {
        send_com_release(c, ID_RS);
        send_com_release(c, ID_IL);
        send_com_release(c, ID_PS);
        send_com_release(c, ID_VS);
        send_com_release(c, ID_VB);
        send_com_release(c, ID_RTV);
        send_com_release(c, ID_STG_TEX);
        send_com_release(c, ID_RT_TEX);
        send_com_release(c, ID_CONTEXT);
        send_com_release(c, ID_DEVICE);
        (void)ring_flush_wait(c, 5000);
    }

    if (c->ring_created) {
        NPT_CMD_RING_SIMPLE dr;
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

static BOOL create_d3d11_pipeline(CLIENT *c, ULONG *out_fl)
{
    WRITER w;
    unsigned char fl_reply[20];
    ULONG fl = 0;
    const char *names[3];
    ULONG offsets[3];
    ULONG fmts[3];
    int i;

    /* D3D11CreateDevice */
    w_init(&w, NPT_CMD_D3D11_CREATE_DEV, NPT_CMD_FLAG_REPLY, 0);
    w_u64(&w, 0);                       /* pAdapter */
    w_u32(&w, D3D_DRIVER_TYPE_HARDWARE);/* DriverType */
    w_u64(&w, 0);                       /* Software */
    w_u32(&w, 0);                       /* Flags */
    w_count(&w, 2);                     /* pFeatureLevels count */
    w_u32(&w, D3D_FEATURE_LEVEL_11_0);
    w_u32(&w, D3D_FEATURE_LEVEL_10_1);
    w_u32(&w, 2);                       /* FeatureLevels */
    w_u32(&w, D3D11_SDK_VERSION_VAL);   /* SDKVersion */
    w_u64(&w, ID_DEVICE);               /* ppDevice */
    w_u64(&w, ID_CONTEXT);              /* ppImmediateContext */
    w_finish(&w);
    if (!ring_sync(c, w.buf, w.pos, fl_reply, sizeof(fl_reply), "D3D11CreateDevice"))
        return FALSE;
    memcpy(&fl, fl_reply + 16, 4);
    *out_fl = fl;
    printf("D3D11CreateDevice S_OK, FeatureLevel=0x%04lx\n", fl);

    /* Render target texture (256x256 BGRA8) */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_DEV, 2), NPT_CMD_FLAG_REPLY, ID_DEVICE);
    w_ptr(&w, 1);
    w_u32(&w, TEX_W); w_u32(&w, TEX_H); w_u32(&w, 1); w_u32(&w, 1);
    w_u32(&w, DXGI_FORMAT_B8G8R8A8_UNORM);
    w_u32(&w, 1); w_u32(&w, 0);         /* SampleDesc */
    w_u32(&w, D3D11_USAGE_DEFAULT);
    w_u32(&w, D3D11_BIND_RENDER_TARGET);
    w_u32(&w, 0); w_u32(&w, 0);         /* CPUAccess, Misc */
    w_count(&w, 0);                     /* pInitialData */
    w_u64(&w, ID_RT_TEX);
    if (!ring_sync_hr(c, &w, "CreateTexture2D(RT)")) return FALSE;

    /* Staging texture (256x256 BGRA8) */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_DEV, 2), NPT_CMD_FLAG_REPLY, ID_DEVICE);
    w_ptr(&w, 1);
    w_u32(&w, TEX_W); w_u32(&w, TEX_H); w_u32(&w, 1); w_u32(&w, 1);
    w_u32(&w, DXGI_FORMAT_B8G8R8A8_UNORM);
    w_u32(&w, 1); w_u32(&w, 0);
    w_u32(&w, D3D11_USAGE_STAGING);
    w_u32(&w, 0);
    w_u32(&w, D3D11_CPU_ACCESS_READ);
    w_u32(&w, 0);
    w_count(&w, 0);
    w_u64(&w, ID_STG_TEX);
    if (!ring_sync_hr(c, &w, "CreateTexture2D(Staging)")) return FALSE;

    /* RenderTargetView */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_DEV, 6), NPT_CMD_FLAG_REPLY, ID_DEVICE);
    w_u64(&w, ID_RT_TEX);
    w_ptr(&w, 0);                       /* pDesc = NULL */
    w_u64(&w, ID_RTV);
    if (!ring_sync_hr(c, &w, "CreateRenderTargetView")) return FALSE;

    /* Vertex buffer (3 vertices * 36 bytes = 108 bytes) */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_DEV, 0), NPT_CMD_FLAG_REPLY, ID_DEVICE);
    w_ptr(&w, 1);
    w_u32(&w, sizeof(VTX4) * 3);
    w_u32(&w, D3D11_USAGE_DEFAULT);
    w_u32(&w, D3D11_BIND_VERTEX_BUFFER);
    w_u32(&w, 0); w_u32(&w, 0); w_u32(&w, 0);
    w_ptr(&w, 0);                       /* pInitialData = NULL */
    w_u64(&w, ID_VB);
    if (!ring_sync_hr(c, &w, "CreateBuffer(VB)")) return FALSE;

    /* Vertex shader */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_DEV, 9), NPT_CMD_FLAG_REPLY, ID_DEVICE);
    w_count(&w, sizeof(kDXBC_VS4_PosUvCol));
    w_blob(&w, kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol));
    w_size_t(&w, sizeof(kDXBC_VS4_PosUvCol));
    w_u64(&w, 0);                       /* pClassLinkage */
    w_u64(&w, ID_VS);
    if (!ring_sync_hr(c, &w, "CreateVertexShader")) return FALSE;

    /* Pixel shader */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_DEV, 12), NPT_CMD_FLAG_REPLY, ID_DEVICE);
    w_count(&w, sizeof(kDXBC_PS4_Color));
    w_blob(&w, kDXBC_PS4_Color, sizeof(kDXBC_PS4_Color));
    w_size_t(&w, sizeof(kDXBC_PS4_Color));
    w_u64(&w, 0);                       /* pClassLinkage */
    w_u64(&w, ID_PS);
    if (!ring_sync_hr(c, &w, "CreatePixelShader")) return FALSE;

    /* Input layout */
    names[0] = "POSITION"; offsets[0] = 0;  fmts[0] = DXGI_FORMAT_R32G32B32_FLOAT;
    names[1] = "TEXCOORD"; offsets[1] = 12; fmts[1] = DXGI_FORMAT_R32G32_FLOAT;
    names[2] = "COLOR";    offsets[2] = 20; fmts[2] = DXGI_FORMAT_R32G32B32A32_FLOAT;

    w_init(&w, NPT_COM(NPT_IFACE_D3D11_DEV, 8), NPT_CMD_FLAG_REPLY, ID_DEVICE);
    w_count(&w, 3);
    for (i = 0; i < 3; ++i) {
        ULONG slen = (ULONG)strlen(names[i]) + 1;
        w_count(&w, slen);
        w_blob(&w, names[i], slen);
        w_u32(&w, 0);                   /* SemanticIndex */
        w_u32(&w, fmts[i]);             /* Format */
        w_u32(&w, 0);                   /* InputSlot */
        w_u32(&w, offsets[i]);          /* AlignedByteOffset */
        w_u32(&w, 0);                   /* PER_VERTEX_DATA */
        w_u32(&w, 0);                   /* InstanceDataStepRate */
    }
    w_u32(&w, 3);                       /* NumElements */
    w_count(&w, sizeof(kDXBC_VS4_PosUvCol));
    w_blob(&w, kDXBC_VS4_PosUvCol, sizeof(kDXBC_VS4_PosUvCol));
    w_size_t(&w, sizeof(kDXBC_VS4_PosUvCol));
    w_u64(&w, ID_IL);
    if (!ring_sync_hr(c, &w, "CreateInputLayout")) return FALSE;

    /* Rasterizer state (SOLID, CULL_NONE) */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_DEV, 19), NPT_CMD_FLAG_REPLY, ID_DEVICE);
    w_ptr(&w, 1);
    w_u32(&w, D3D11_FILL_SOLID);
    w_u32(&w, D3D11_CULL_NONE);
    w_u32(&w, 0);                       /* FrontCCW */
    w_u32(&w, 0);                       /* DepthBias */
    w_f32(&w, 0.0f);                    /* DepthBiasClamp */
    w_f32(&w, 0.0f);                    /* SlopeScaledDepthBias */
    w_u32(&w, 1);                       /* DepthClipEnable */
    w_u32(&w, 0);                       /* ScissorEnable */
    w_u32(&w, 0);                       /* MultisampleEnable */
    w_u32(&w, 0);                       /* AntialiasedLineEnable */
    w_u64(&w, ID_RS);
    if (!ring_sync_hr(c, &w, "CreateRasterizerState")) return FALSE;

    return TRUE;
}

static BOOL render_and_readback(CLIENT *c, const float clear[4], const VTX4 verts[3],
                                unsigned char *out_bgra, ULONG *out_pitch,
                                ULONG *out_mapped, const char *label)
{
    WRITER w;
    NPT_CMD_RES_UPDATE upd;
    unsigned char upd_payload[112];
    NPT_CMD_MAP map_cmd;
    NPT_MAP_REPLY map_rep;
    NPT_CMD_UNMAP unmap_cmd;
    NPT_REPLY_HDR unmap_rep;
    int y;

    /* Update vertex buffer (108 bytes, 8-aligned to 112 bytes) */
    memset(&upd, 0, sizeof(upd));
    upd.header.cmd_type = NPT_CMD_RESOURCE_UPDATE;
    upd.header.object_id = ID_VB;
    upd.header.cmd_size = sizeof(upd) + sizeof(upd_payload);
    upd.row_pitch = sizeof(VTX4) * 3;
    upd.byte_size = sizeof(VTX4) * 3;
    upd.context_id = ID_CONTEXT;
    memset(upd_payload, 0, sizeof(upd_payload));
    memcpy(upd_payload, verts, sizeof(VTX4) * 3);
    if (!ring_write(c, &upd, sizeof(upd))) return FALSE;
    if (!ring_write(c, upd_payload, sizeof(upd_payload))) return FALSE;

    /* OMSetRenderTargets */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 26), 0, ID_CONTEXT);
    w_u32(&w, 1); w_count(&w, 1); w_u64(&w, ID_RTV); w_u64(&w, 0);
    if (!ring_async(c, &w)) return FALSE;

    /* RSSetState */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 36), 0, ID_CONTEXT);
    w_u64(&w, ID_RS);
    if (!ring_async(c, &w)) return FALSE;

    /* RSSetViewports */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 37), 0, ID_CONTEXT);
    w_u32(&w, 1); w_count(&w, 1);
    w_f32(&w, 0.0f); w_f32(&w, 0.0f);
    w_f32(&w, (float)TEX_W); w_f32(&w, (float)TEX_H);
    w_f32(&w, 0.0f); w_f32(&w, 1.0f);
    if (!ring_async(c, &w)) return FALSE;

    /* ClearRenderTargetView */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 43), 0, ID_CONTEXT);
    w_u64(&w, ID_RTV); w_count(&w, 4);
    w_f32(&w, clear[0]); w_f32(&w, clear[1]);
    w_f32(&w, clear[2]); w_f32(&w, clear[3]);
    if (!ring_async(c, &w)) return FALSE;

    /* IASetInputLayout */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 10), 0, ID_CONTEXT);
    w_u64(&w, ID_IL);
    if (!ring_async(c, &w)) return FALSE;

    /* IASetVertexBuffers */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 11), 0, ID_CONTEXT);
    w_u32(&w, 0); w_u32(&w, 1);
    w_count(&w, 1); w_u64(&w, ID_VB);
    w_count(&w, 1); w_u32(&w, sizeof(VTX4));
    w_count(&w, 1); w_u32(&w, 0);
    if (!ring_async(c, &w)) return FALSE;

    /* IASetPrimitiveTopology */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 17), 0, ID_CONTEXT);
    w_u32(&w, D3D11_PRIMITIVE_TRIANGLELIST);
    if (!ring_async(c, &w)) return FALSE;

    /* VSSetShader / PSSetShader */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 4), 0, ID_CONTEXT);
    w_u64(&w, ID_VS); w_count(&w, 0); w_u32(&w, 0);
    if (!ring_async(c, &w)) return FALSE;

    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 2), 0, ID_CONTEXT);
    w_u64(&w, ID_PS); w_count(&w, 0); w_u32(&w, 0);
    if (!ring_async(c, &w)) return FALSE;

    /* Draw(3, 0) */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 6), 0, ID_CONTEXT);
    w_u32(&w, 3); w_u32(&w, 0);
    if (!ring_async(c, &w)) return FALSE;

    /* CopyResource(staging, rt) */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 40), 0, ID_CONTEXT);
    w_u64(&w, ID_STG_TEX); w_u64(&w, ID_RT_TEX);
    if (!ring_async(c, &w)) return FALSE;

    /* Flush */
    w_init(&w, NPT_COM(NPT_IFACE_D3D11_CTX, 104), 0, ID_CONTEXT);
    if (!ring_async(c, &w)) return FALSE;

    /* Map staging texture for READ */
    memset(&map_cmd, 0, sizeof(map_cmd));
    map_cmd.header.cmd_type = NPT_CMD_RESOURCE_MAP;
    map_cmd.header.cmd_flags = NPT_CMD_FLAG_REPLY;
    map_cmd.header.cmd_size = sizeof(map_cmd);
    map_cmd.context_id = ID_CONTEXT;
    map_cmd.resource_id = ID_STG_TEX;
    map_cmd.access_flags = NPT_MAP_ACCESS_READ;
    map_cmd.shmem_res_id = c->read_res_id;
    map_cmd.byte_size = READ_BLOB_SIZE;
    map_cmd.mip_rows = TEX_H;
    map_cmd.mip_depth = 1;
    if (!ring_sync(c, &map_cmd, sizeof(map_cmd), &map_rep, sizeof(map_rep), label))
        return FALSE;

    *out_pitch = map_rep.row_pitch;
    *out_mapped = map_rep.mapped_size;
    if (map_rep.row_pitch < TEX_W * 4 ||
        (ULONGLONG)map_rep.row_pitch * TEX_H > READ_BLOB_SIZE ||
        map_rep.mapped_size < (ULONG)(map_rep.row_pitch * TEX_H)) {
        fprintf(stderr, "%s: invalid map geometry pitch=%lu mapped=%lu\n",
                label, map_rep.row_pitch, map_rep.mapped_size);
        return FALSE;
    }

    for (y = 0; y < TEX_H; ++y) {
        memcpy(out_bgra + (ULONG)y * TEX_W * 4,
               c->read_va + (ULONG)y * map_rep.row_pitch,
               TEX_W * 4);
    }

    /* Unmap */
    memset(&unmap_cmd, 0, sizeof(unmap_cmd));
    unmap_cmd.header.cmd_type = NPT_CMD_RESOURCE_UNMAP;
    unmap_cmd.header.cmd_flags = NPT_CMD_FLAG_REPLY;
    unmap_cmd.header.cmd_size = sizeof(unmap_cmd);
    unmap_cmd.context_id = ID_CONTEXT;
    unmap_cmd.resource_id = ID_STG_TEX;
    unmap_cmd.shmem_res_id = c->read_res_id;
    if (!ring_sync(c, &unmap_cmd, sizeof(unmap_cmd), &unmap_rep, sizeof(unmap_rep), "UNMAP"))
        return FALSE;

    return TRUE;
}

static void get_rgb(const unsigned char *img, int x, int y, int *r, int *g, int *b)
{
    const unsigned char *p = img + (y * TEX_W + x) * 4;
    *b = p[0]; *g = p[1]; *r = p[2];
}

static void save_bmp(const char *path, const unsigned char *bgra)
{
    FILE *fp = fopen(path, "wb");
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    if (!fp) return;
    memset(&fh, 0, sizeof(fh));
    memset(&ih, 0, sizeof(ih));
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + TEX_W * TEX_H * 4;
    ih.biSize = sizeof(ih);
    ih.biWidth = TEX_W;
    ih.biHeight = -TEX_H;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    fwrite(&fh, 1, sizeof(fh), fp);
    fwrite(&ih, 1, sizeof(ih), fp);
    fwrite(bgra, 1, TEX_W * TEX_H * 4, fp);
    fclose(fp);
}

static unsigned char g_frame1[TEX_W * TEX_H * 4];
static char g_status_line[160];

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        BITMAPINFO bmi;
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(220, 240, 255));
        TextOutA(hdc, 14, 12, g_status_line, (int)strlen(g_status_line));
        TextOutA(hdc, 14, 30, "XP SP3 -> xpnpt.sys -> Neptune v2 -> libdxmt-native -> Metal", 60);
        memset(&bmi, 0, sizeof(bmi));
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = TEX_W;
        bmi.bmiHeader.biHeight = -TEX_H;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        StretchDIBits(hdc, 14, 54, TEX_W * 2, TEX_H * 2,
                      0, 0, TEX_W, TEX_H, g_frame1, &bmi,
                      DIB_RGB_COLORS, SRCCOPY);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_TIMER:
        KillTimer(hwnd, 1);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

static void show_window(int hold_seconds)
{
    WNDCLASSA wc;
    RECT wr;
    HWND hwnd;
    MSG msg;

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "XpNeptuneTriClass";
    RegisterClassA(&wc);

    wr.left = 0; wr.top = 0; wr.right = 540; wr.bottom = 580;
    AdjustWindowRect(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);

    hwnd = CreateWindowA("XpNeptuneTriClass",
                         "XP Neptune -> DXMT -> Metal Triangle",
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE,
                         40, 20, wr.right - wr.left, wr.bottom - wr.top,
                         NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) return;
    if (hold_seconds > 0)
        SetTimer(hwnd, 1, (UINT)hold_seconds * 1000U, NULL);
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

int main(int argc, char **argv)
{
    CLIENT c;
    ULONG fl = 0, p1 = 0, m1 = 0, p2 = 0, m2 = 0;
    unsigned char frame2[TEX_W * TEX_H * 4];
    int hold_sec = 0;
    const char *dump_path = NULL;
    int i, ok_f1 = 0, ok_f2 = 0;
    int r, g, b;
    int f2_bg_r, f2_bg_g, f2_bg_b, f2_y_r, f2_y_g, f2_y_b;
    int f1_bg_r, f1_bg_g, f1_bg_b;
    int f1_t_r, f1_t_g, f1_t_b;
    int f1_br_r, f1_br_g, f1_br_b;
    int f1_bl_r, f1_bl_g, f1_bl_b;
    int f1_c_r, f1_c_g, f1_c_b;
    static const float clear2[4] = { 0.05f, 0.25f, 0.10f, 1.0f };
    static const VTX4 verts2[3] = {
        {  0.00f, -0.78f, 0.0f, 0.5f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f }, /* bottom Yellow */
        { -0.78f,  0.75f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f }, /* top-left Cyan */
        {  0.78f,  0.75f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f }  /* top-right Magenta */
    };
    static const float clear1[4] = { 0.08f, 0.14f, 0.28f, 1.0f };
    static const VTX4 verts1[3] = {
        {  0.00f,  0.78f, 0.0f, 0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f }, /* top Red */
        {  0.78f, -0.75f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f }, /* bottom-right Green */
        { -0.78f, -0.75f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f }  /* bottom-left Blue */
    };

    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--hold") && i + 1 < argc) {
            hold_sec = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--dump") && i + 1 < argc) {
            dump_path = argv[++i];
        }
    }

    if (!setup_client(&c)) {
        teardown_client(&c, FALSE);
        return 2;
    }
    if (!create_d3d11_pipeline(&c, &fl)) {
        teardown_client(&c, FALSE);
        return 3;
    }

    /* Frame 2: dynamic inverted CMY triangle on dark green */
    if (!render_and_readback(&c, clear2, verts2, frame2, &p2, &m2, "MAP(Frame2)")) {
        teardown_client(&c, FALSE);
        return 4;
    }
    get_rgb(frame2, 8, 8, &f2_bg_r, &f2_bg_g, &f2_bg_b);
    get_rgb(frame2, 128, 196, &f2_y_r, &f2_y_g, &f2_y_b);
    ok_f2 = (f2_bg_g > f2_bg_r + 20 && f2_bg_g > f2_bg_b + 15) &&
            (f2_y_r > 160 && f2_y_g > 160 && f2_y_b < 90);
    printf("Frame2 pitch=%lu mapped=%lu bg=(%d,%d,%d) botY=(%d,%d,%d) %s\n",
           p2, m2, f2_bg_r, f2_bg_g, f2_bg_b, f2_y_r, f2_y_g, f2_y_b,
           ok_f2 ? "PASS" : "FAIL");

    /* Frame 1: display upright RGB triangle on deep navy */
    if (!render_and_readback(&c, clear1, verts1, g_frame1, &p1, &m1, "MAP(Frame1)")) {
        teardown_client(&c, FALSE);
        return 5;
    }
    get_rgb(g_frame1, 8, 8, &f1_bg_r, &f1_bg_g, &f1_bg_b);
    get_rgb(g_frame1, 128, 60, &f1_t_r, &f1_t_g, &f1_t_b);
    get_rgb(g_frame1, 190, 200, &f1_br_r, &f1_br_g, &f1_br_b);
    get_rgb(g_frame1, 66, 200, &f1_bl_r, &f1_bl_g, &f1_bl_b);
    get_rgb(g_frame1, 128, 148, &f1_c_r, &f1_c_g, &f1_c_b);
    get_rgb(frame2, 128, 148, &r, &g, &b);

    ok_f1 = (f1_bg_b > f1_bg_r + 30 && f1_bg_b > 50) &&
            (f1_t_r > 160 && f1_t_r > f1_t_g + 80 && f1_t_r > f1_t_b + 80) &&
            (f1_br_g > 160 && f1_br_g > f1_br_r + 80 && f1_br_g > f1_br_b + 80) &&
            (f1_bl_b > 160 && f1_bl_b > f1_bl_r + 80 && f1_bl_b > f1_bl_g + 80) &&
            (abs(f1_c_r - f1_bg_r) + abs(f1_c_g - f1_bg_g) + abs(f1_c_b - f1_bg_b) > 60) &&
            (abs(f1_c_r - r) + abs(f1_c_g - g) + abs(f1_c_b - b) > 30);

    printf("Frame1 pitch=%lu mapped=%lu\n", p1, m1);
    printf("  bg(8,8)=(%d,%d,%d) top(128,60)=(%d,%d,%d) br(190,200)=(%d,%d,%d)\n",
           f1_bg_r, f1_bg_g, f1_bg_b, f1_t_r, f1_t_g, f1_t_b, f1_br_r, f1_br_g, f1_br_b);
    printf("  bl(66,200)=(%d,%d,%d) center(128,148)=(%d,%d,%d) %s\n",
           f1_bl_r, f1_bl_g, f1_bl_b, f1_c_r, f1_c_g, f1_c_b,
           ok_f1 ? "PASS" : "FAIL");

    if (dump_path) save_bmp(dump_path, g_frame1);

    wsprintfA(g_status_line, "FL=0x%04lx pitch=%lu F1=%s F2=%s center=(%d,%d,%d)",
              fl, p1, ok_f1 ? "PASS" : "FAIL", ok_f2 ? "PASS" : "FAIL",
              f1_c_r, f1_c_g, f1_c_b);

    teardown_client(&c, TRUE);

    if (hold_sec >= 0) show_window(hold_sec);
    return (ok_f1 && ok_f2) ? 0 : 6;
}
