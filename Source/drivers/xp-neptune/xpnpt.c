// SPDX-License-Identifier: MIT
// XP x86 WDM VirtIO-GPU/Neptune transport driver (v0.5).
// Binds to VirtIO-GPU (1af4:1050, cc 0380 virtio-gpu-gl-pci or cc 0300 virtio-vga-gl)
// and exposes versioned IOCTLs on \\.\XpNeptune0 for lab user-mode clients.
#include <ntifs.h>
#include <wdmsec.h>
#include "xpnpt_ioctl.h"
#include "vagcursor.h"
#include "vagkernelnpt.h"

#define GPU_FEATURES       0x19UL /* VIRGL | RESOURCE_BLOB | CONTEXT_INIT */
#define NEPTUNE_ID         7UL
#define WIRE_VERSION       2UL
#define QUEUE_SIZE         16
#define DMA_SIZE           16384UL
#define REQ_DATA_DWORDS    1024
#define REPLY_DATA_DWORDS  64

#define CMD_RES_UNREF        0x102UL
#define CMD_RES_CREATE_2D    0x101UL
#define CMD_SET_SCANOUT      0x103UL
#define CMD_RES_FLUSH        0x104UL
#define CMD_TRANSFER_2D      0x105UL
#define CMD_ATTACH_BACKING   0x106UL
#define CMD_GET_CAPSETINFO   0x108UL
#define CMD_GET_CAPSET       0x109UL
#define CMD_RES_CREATEBLOB   0x10cUL
#define CMD_SET_SCANOUT_BLOB 0x10dUL
#define CMD_CTX_CREATE     0x200UL
#define CMD_CTX_DESTROY    0x201UL
#define CMD_SUBMIT_3D      0x207UL
#define CMD_RES_MAPBLOB    0x208UL
#define CMD_RES_UNMAPBLOB  0x209UL
#define CMD_UPDATE_CURSOR  0x300UL
#define CMD_MOVE_CURSOR    0x301UL
#define CURSOR_RESOURCE_ID 0xffffffffUL

#define RESP_OK            0x1100UL
#define RESP_INFO          0x1102UL
#define RESP_CAPSET        0x1103UL
#define RESP_MAP_INFO      0x1106UL

#define XPNPT_MAX_SESSIONS   32UL
#define XPNPT_MAX_KCONTEXTS  64UL
#define XPNPT_MAX_SCANOUT_BYTES (64UL * 1024UL * 1024UL)
#define XPNPT_QEXT_SIZE      0x600UL
#define XPNPT_QEXT_SCANOUT   0x610UL
#define XPNPT_SCANOUT_DETACH 0x58505344UL /* XPSD: detach without queue reset */
#define XPNPT_SESSION_TAG    'sNpX'

#define BAR2_SIZE          16384UL
#define EXPECTED_BAR4_SIZE 0x4000000UL

typedef struct _DESCRIPTOR {
    ULONGLONG address;
    ULONG length;
    USHORT flags, next;
} DESCRIPTOR;

typedef struct _REQ_PACKET {
    ULONG type, flags;
    ULONGLONG fence;
    ULONG context, padding;
    ULONG data[REQ_DATA_DWORDS];
} REQ_PACKET;

typedef struct _REPLY_PACKET {
    ULONG type, flags;
    ULONGLONG fence;
    ULONG context, padding;
    ULONG data[REPLY_DATA_DWORDS];
} REPLY_PACKET;

typedef struct _QUEUE {
    DESCRIPTOR desc[QUEUE_SIZE];
    USHORT flags, avail, ring[QUEUE_SIZE];
    volatile USHORT usedFlags, used;
    volatile struct { ULONG id, bytes; } result[QUEUE_SIZE];
    REQ_PACKET request;
    REPLY_PACKET reply;
} QUEUE;

typedef struct {
    ULONG type, flags;
    ULONGLONG fence;
    ULONG context, padding;
    ULONG scanout, x, y, posPadding;
    ULONG resource, hotX, hotY, cursorPadding;
} CURSOR_PACKET;

typedef struct {
    DESCRIPTOR desc[QUEUE_SIZE];
    USHORT flags, avail, ring[QUEUE_SIZE];
    volatile USHORT usedFlags, used;
    volatile struct { ULONG id, bytes; } result[QUEUE_SIZE];
    CURSOR_PACKET packet[QUEUE_SIZE];
} CURSOR_QUEUE;

typedef struct {
    CURSOR_QUEUE queue;
    ULONG pixels[VAG_CURSOR_SIZE][VAG_CURSOR_SIZE];
} CURSOR_DMA;

C_ASSERT(FIELD_OFFSET(REQ_PACKET, data) == 24);
C_ASSERT(FIELD_OFFSET(REPLY_PACKET, data) == 24);
C_ASSERT(sizeof(DESCRIPTOR) == 16);
C_ASSERT(FIELD_OFFSET(QUEUE, usedFlags) % 4 == 0);
C_ASSERT(sizeof(QUEUE) <= DMA_SIZE);
C_ASSERT(sizeof(CURSOR_PACKET) == 56);
C_ASSERT(FIELD_OFFSET(CURSOR_QUEUE, usedFlags) % 4 == 0);
C_ASSERT(XPNPT_MAX_SUBMIT_BYTES + 8 <= REQ_DATA_DWORDS * 4);

typedef struct _BLOB_ENTRY {
    BOOLEAN used;
    ULONG resId;
    ULONG offset;
    ULONG size;
    ULONG alignedSize;
    PUCHAR kva;
    PMDL mdl;
    PVOID uva;
    PEPROCESS ownerProcess;
} BLOB_ENTRY;

typedef struct _SESSION {
    LIST_ENTRY link;
    PFILE_OBJECT file;
    PEPROCESS process;
    ULONG ctxId;
    BLOB_ENTRY blobs[XPNPT_MAX_BLOBS];
} SESSION;

typedef struct _DEVICE {
    BOOLEAN isControl;
    PDEVICE_OBJECT self, lower, pdo;
    PDEVICE_OBJECT ctrlDevice;
    PDRIVER_OBJECT driverObject;
    IO_REMOVE_LOCK removeLock; /* forwarded WDM IRP rundown */
    KMUTEX lock;
    KMUTEX cursorLock;
    BOOLEAN symLinkCreated;
    BOOLEAN ready;
    BOOLEAN queueDead;
    BOOLEAN dmaPinned;
    BOOLEAN scanoutDetach;
    SESSION *scanoutOwner;
    ULONG scanoutResId;
    BOOLEAN cursorResource;
    BOOLEAN cursorDefined;
    BOOLEAN cursorHasShape;
    BOOLEAN cursorVisible;
    ULONG cursorAdapter;
    VAG_CURSOR_COMMAND cursorPosition;

    PUCHAR bar2Base, common, config, notifyBase, notify;
    ULONG barMapLen;
    ULONG multiplier, notifyLength;
    PHYSICAL_ADDRESS hostmem;
    ULONG hostmemSize;

    PDMA_ADAPTER adapter;
    QUEUE *queue;
    PHYSICAL_ADDRESS dma;
    CURSOR_DMA *cursor;
    PHYSICAL_ADDRESS cursorDma;
    PUCHAR cursorNotify;

    ULONG stage, capsets, wire, caps, lastReply;

    LIST_ENTRY sessions;
    ULONG sessionCount;
    ULONG userContextCount;
    ULONG kernelContextCount;
    ULONG kernelContexts[XPNPT_MAX_KCONTEXTS];
    ULONG nextCtxId;
    ULONG nextResId;
    struct {
        BOOLEAN used;
        ULONG ctxId;
        ULONG resId;
        ULONG offset;
        ULONG size;
        ULONG alignedSize;
        PUCHAR kva;
    } kblobs[VAG_NPT_MAX_KBLOBS];
} DEVICE;

typedef struct _CTRL_DEVICE {
    BOOLEAN isControl;
    PDEVICE_OBJECT self;
    DEVICE *owner;
} CTRL_DEVICE;

/* Lifetime covers every filter instance. Lock order is endpoint, control queue,
 * then cursor queue. Moves use only the endpoint and cursor locks. */
/* Protects the control DO's owner pointer, including PnP detachment.
 * Control requests take this mutex before the device queue mutex. The I/O
 * manager keeps the control DO alive while handles/IRPs still reference it;
 * after detachment they no longer dereference the removed filter extension. */
static KMUTEX userEndpointLock;
static PDEVICE_OBJECT cursorEndpoint;
static DEVICE *cursorOwner;
static KMUTEX cursorEndpointLock;
static PDEVICE_OBJECT nptKernelEndpoint;
static DEVICE *nptKernelOwner;
static KMUTEX nptKernelEndpointLock;

/* Dedicated class override GUIDs, not the display/PCI setup class.
 * The real transport is accessible to local interactive users; privileged
 * cursor/Neptune endpoints have an empty ACL (kernel only). RequestorMode
 * checks remain mandatory even if an administrator overrides a DACL. */
static const GUID XpnptUserAclGuid = {0xcce37f85,0xe758,0x4219,{0x92,0x05,0x7b,0x20,0x2d,0x7c,0x39,0x18}};
static const GUID XpnptKernelAclGuid = {0xd1941b6b,0x866f,0x4d9b,{0x88,0x25,0x44,0x9c,0x12,0x90,0xa6,0x37}};
static const GUID XpnptCursorAclGuid = {0x411eed49,0xc53b,0x42ca,{0xb0,0x93,0x09,0x1b,0x54,0xe4,0x1f,0x75}};

static NTSTATUS CreateNamedEndpoint(PDRIVER_OBJECT driver, ULONG extSize,
                                    PUNICODE_STRING name, BOOLEAN user,
                                    const GUID *guid, PDEVICE_OBJECT *device)
{
    UNICODE_STRING descriptor;
    RtlInitUnicodeString(&descriptor, user
        ? L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)"
        : L"D:P");
    return IoCreateDeviceSecure(driver, extSize, name, FILE_DEVICE_UNKNOWN,
                                FILE_DEVICE_SECURE_OPEN, FALSE,
                                &descriptor, guid, device);
}

#define READ16(p, offset) READ_REGISTER_USHORT((PUSHORT)((p) + (offset)))
#define READ32(p, offset) READ_REGISTER_ULONG((PULONG)((p) + (offset)))
#define WRITE16(p, offset, v) WRITE_REGISTER_USHORT((PUSHORT)((p) + (offset)), (v))
#define WRITE32(p, offset, v) WRITE_REGISTER_ULONG((PULONG)((p) + (offset)), (v))

static VOID DelayOneMs(VOID)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -10000;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

static BOOLEAN ResetDevice(PUCHAR common)
{
    ULONG i;
    if (!common) return TRUE;
    WRITE_REGISTER_UCHAR(common + 20, 0);
    for (i = 0; i < 1000; ++i) {
        if (READ_REGISTER_UCHAR(common + 20) == 0) return TRUE;
        DelayOneMs();
    }
    return FALSE;
}

static PUCHAR ConfigureSplitQueue(DEVICE *dev, USHORT queueIndex,
                                  ULONG dma, ULONG available, ULONG used)
{
    PUCHAR c = dev->common;
    ULONG index;

    WRITE16(c, 22, queueIndex);
    if (READ16(c, 24) < QUEUE_SIZE || READ16(c, 28)) return NULL;
    index = READ16(c, 30);
    if ((ULONGLONG)index * dev->multiplier > dev->notifyLength - 2) return NULL;
    WRITE16(c, 24, QUEUE_SIZE);
    WRITE32(c, 32, dma);
    WRITE32(c, 36, 0);
    WRITE32(c, 40, dma + available);
    WRITE32(c, 44, 0);
    WRITE32(c, 48, dma + used);
    WRITE32(c, 52, 0);
    WRITE16(c, 28, 1);
    return dev->notifyBase + index * dev->multiplier;
}

static BOOLEAN ConfigureQueue(DEVICE *dev)
{
    PUCHAR c = dev->common;
    ULONG high, low;
    dev->cursorNotify = NULL;
    if (!ResetDevice(c)) return FALSE;
    if (dev->queue) {
        RtlZeroMemory(dev->queue, DMA_SIZE);
        dev->queue->flags = 1; /* poll, suppress completion interrupts */
    }
    dev->queueDead = FALSE;
    dev->scanoutOwner = NULL;
    dev->scanoutResId = 0;
    dev->cursorResource = FALSE;
    dev->cursorDefined = FALSE;
    WRITE_REGISTER_UCHAR(c + 20, 1);
    WRITE_REGISTER_UCHAR(c + 20, 3);
    WRITE32(c, 0, 0);
    low = READ32(c, 4);
    WRITE32(c, 0, 1);
    high = READ32(c, 4);
    if (!(high & 1) || (low & GPU_FEATURES) != GPU_FEATURES) return FALSE;
    WRITE32(c, 8, 0);
    WRITE32(c, 12, GPU_FEATURES);
    WRITE32(c, 8, 1);
    WRITE32(c, 12, 1); /* VIRTIO_F_VERSION_1 */
    WRITE_REGISTER_UCHAR(c + 20, 11);
    if (!(READ_REGISTER_UCHAR(c + 20) & 8)) return FALSE;

    dev->stage = 4;
    dev->notify = ConfigureSplitQueue(dev, 0, dev->dma.LowPart,
                                      FIELD_OFFSET(QUEUE, flags), FIELD_OFFSET(QUEUE, usedFlags));
    if (!dev->notify) return FALSE;
    if (dev->cursor && READ16(c, 18) >= 2) {
        RtlZeroMemory(&dev->cursor->queue, sizeof(CURSOR_QUEUE));
        dev->cursor->queue.flags = 1;
        dev->cursorNotify = ConfigureSplitQueue(dev, 1, dev->cursorDma.LowPart,
            FIELD_OFFSET(CURSOR_QUEUE, flags), FIELD_OFFSET(CURSOR_QUEUE, usedFlags));
    }
    WRITE_REGISTER_UCHAR(c + 20, 15);
    return TRUE;
}

static BOOLEAN InitVirtioDeviceLocked(DEVICE *dev)
{
    return ConfigureQueue(dev);
}

// Single outstanding descriptor chain. Never recycle after a timeout.
static BOOLEAN SendCmd(DEVICE *dev, ULONG type, ULONG context,
                       ULONG size, ULONG expected, ULONG minimum)
{
    QUEUE *q = dev->queue;
    USHORT slot;
    ULONG i;
    if (!q || dev->queueDead) return FALSE;
    slot = (USHORT)(q->avail % QUEUE_SIZE);
    q->request.type = type;
    q->request.flags = 0;
    q->request.fence = 0;
    q->request.context = context;
    q->request.padding = 0;
    RtlZeroMemory(&q->reply, sizeof(REPLY_PACKET));
    q->desc[0].address = dev->dma.QuadPart + FIELD_OFFSET(QUEUE, request);
    q->desc[0].length = size;
    q->desc[0].flags = 1;
    q->desc[0].next = 1;
    q->desc[1].address = dev->dma.QuadPart + FIELD_OFFSET(QUEUE, reply);
    q->desc[1].length = sizeof(REPLY_PACKET);
    q->desc[1].flags = 2;
    q->desc[1].next = 0;
    q->ring[slot] = 0;
    KeMemoryBarrier();
    ++q->avail;
    KeMemoryBarrier();
    WRITE16(dev->notify, 0, 0);
    /* A normal SET_SCANOUT_BLOB reply often arrives within a few dozen
     * microseconds. Avoid paying an XP timer tick for that fast case.
     * Only this per-frame ioctl gets a bounded 100-us early check;
     * all commands retain the original sleep, validation and timeout. */
    if (type == CMD_SET_SCANOUT_BLOB && q->used != q->avail) {
        LARGE_INTEGER start, freq, now;
        ULONG poll;
        start = KeQueryPerformanceCounter(&freq);
        if (freq.QuadPart > 0) {
            for (poll = 0; poll < 20 && q->used != q->avail; ++poll) {
                now = KeQueryPerformanceCounter(NULL);
                if (now.QuadPart - start.QuadPart >= freq.QuadPart / 10000) break;
                KeStallExecutionProcessor(5);
            }
        }
    }
    for (i = 0; i < 3000; ++i) {
        if (q->used == q->avail) {
            KeMemoryBarrier();
            dev->lastReply = q->reply.type;
            return q->result[slot].id == 0 &&
                   q->result[slot].bytes >= minimum &&
                   q->result[slot].bytes <= sizeof(REPLY_PACKET) &&
                   q->reply.type == expected;
        }
        DelayOneMs();
    }
    dev->queueDead = TRUE;
    return FALSE;
}

static BOOLEAN WaitCursorSpace(DEVICE *dev, USHORT limit)
{
    CURSOR_QUEUE *q = &dev->cursor->queue;
    ULONG i;
    for (i = 0; i < 8; ++i) {
        if ((USHORT)(q->avail - q->used) <= limit) {
            KeMemoryBarrier();
            return TRUE;
        }
        DelayOneMs();
    }
    return FALSE;
}

static BOOLEAN SendCursor(DEVICE *dev, BOOLEAN define)
{
    CURSOR_QUEUE *q;
    CURSOR_PACKET *packet;
    USHORT slot;

    if (!dev->cursorNotify || !WaitCursorSpace(dev, QUEUE_SIZE - 1)) return FALSE;
    q = &dev->cursor->queue;
    slot = q->avail % QUEUE_SIZE;
    packet = &q->packet[slot];
    RtlZeroMemory(packet, sizeof(*packet));
    packet->type = define ? CMD_UPDATE_CURSOR : CMD_MOVE_CURSOR;
    packet->resource = dev->cursorVisible ? CURSOR_RESOURCE_ID : 0;
    packet->x = dev->cursorPosition.x;
    packet->y = dev->cursorPosition.y;
    packet->hotX = dev->cursorPosition.hotX;
    packet->hotY = dev->cursorPosition.hotY;
    q->desc[slot].address = dev->cursorDma.QuadPart + FIELD_OFFSET(CURSOR_DMA, queue.packet)
                           + slot * sizeof(*packet);
    q->desc[slot].length = sizeof(*packet);
    q->ring[slot] = slot;
    KeMemoryBarrier();
    ++q->avail;
    KeMemoryBarrier();
    WRITE16(dev->cursorNotify, 0, 1);
    if (define) dev->cursorDefined = TRUE;
    return TRUE;
}

static BOOLEAN UploadCursor(DEVICE *dev)
{
    ULONG *data = dev->queue->request.data;
    ULONGLONG pixels = dev->cursorDma.QuadPart + FIELD_OFFSET(CURSOR_DMA, pixels);

    if (!dev->cursorNotify || !WaitCursorSpace(dev, 0)) return FALSE;
    if (!dev->cursorResource) {
        data[0] = CURSOR_RESOURCE_ID;
        data[1] = 1; /* VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM */
        data[2] = VAG_CURSOR_SIZE;
        data[3] = VAG_CURSOR_SIZE;
        if (!SendCmd(dev, CMD_RES_CREATE_2D, 0, 40, RESP_OK, 24)) return FALSE;
        data[0] = CURSOR_RESOURCE_ID;
        data[1] = 1;
        data[2] = (ULONG)pixels;
        data[3] = (ULONG)(pixels >> 32);
        data[4] = sizeof(dev->cursor->pixels);
        data[5] = 0;
        if (!SendCmd(dev, CMD_ATTACH_BACKING, 0, 48, RESP_OK, 24)) {
            data[0] = CURSOR_RESOURCE_ID;
            data[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNREF, 0, 32, RESP_OK, 24);
            return FALSE;
        }
        dev->cursorResource = TRUE;
    }
    data[0] = data[1] = 0;
    data[2] = data[3] = VAG_CURSOR_SIZE;
    data[4] = data[5] = 0;
    data[6] = CURSOR_RESOURCE_ID;
    data[7] = 0;
    return SendCmd(dev, CMD_TRANSFER_2D, 0, 56, RESP_OK, 24);
}

static BOOLEAN HandleCursorLocked(DEVICE *dev, VAG_CURSOR_COMMAND *command, ULONG bytes)
{
    if (!dev->ready || !dev->cursorNotify || bytes < sizeof(*command) ||
        !dev->cursorAdapter || dev->cursorAdapter != command->adapter) return FALSE;

    switch (command->operation) {
    case VAG_CURSOR_SHAPE:
        if (bytes != sizeof(VAG_CURSOR_SHAPE_DATA) ||
            command->hotX >= VAG_CURSOR_SIZE || command->hotY >= VAG_CURSOR_SIZE) return FALSE;
        RtlCopyMemory(dev->cursor->pixels, ((VAG_CURSOR_SHAPE_DATA *)command)->pixels,
                      sizeof(dev->cursor->pixels));
        if (!UploadCursor(dev)) return FALSE;
        dev->cursorPosition = *command;
        dev->cursorHasShape = TRUE;
        dev->cursorDefined = FALSE;
        dev->cursorVisible = command->x >= 0 && command->y >= 0;
        return SendCursor(dev, dev->cursorVisible);
    case VAG_CURSOR_MOVE:
        if (!dev->cursorHasShape || !dev->cursorResource) return FALSE;
        dev->cursorPosition.x = command->x;
        dev->cursorPosition.y = command->y;
        dev->cursorVisible = command->x >= 0 && command->y >= 0;
        return SendCursor(dev, dev->cursorVisible && !dev->cursorDefined);
    case VAG_CURSOR_CLEAR:
        dev->cursorHasShape = FALSE;
        dev->cursorDefined = FALSE;
        dev->cursorVisible = FALSE;
        return SendCursor(dev, TRUE);
    case VAG_CURSOR_HIDE:
        dev->cursorVisible = FALSE;
        return SendCursor(dev, FALSE);
    default:
        return FALSE;
    }
}

static VOID DestroyBlobEntry(DEVICE *dev, SESSION *session, BLOB_ENTRY *b)
{
    KAPC_STATE apc;
    ULONG *d;
    ULONG resId;
    BOOLEAN attached = FALSE;
    BOOLEAN wasMapped;

    if (!b->used) return;
    resId = b->resId;
    wasMapped = (b->uva != NULL || b->kva != NULL || b->mdl != NULL);

    // Always unmap user VA before freeing MDL, kernel VA, or VirtIO blob.
    if (b->uva && b->mdl) {
        if (b->ownerProcess && PsGetCurrentProcess() != b->ownerProcess) {
            KeStackAttachProcess(b->ownerProcess, &apc);
            attached = TRUE;
        }
        MmUnmapLockedPages(b->uva, b->mdl);
        if (attached) KeUnstackDetachProcess(&apc);
        b->uva = NULL;
    }
    if (b->ownerProcess) {
        ObDereferenceObject(b->ownerProcess);
        b->ownerProcess = NULL;
    }
    if (b->mdl) {
        IoFreeMdl(b->mdl);
        b->mdl = NULL;
    }
    if (b->kva) {
        MmUnmapIoSpace(b->kva, b->size);
        b->kva = NULL;
    }

    if (dev->queue && !dev->queueDead && session->ctxId) {
        d = dev->queue->request.data;
        if (wasMapped) {
            d[0] = resId;
            d[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNMAPBLOB, session->ctxId, 32, RESP_OK, 24);
        }
        d[0] = resId;
        d[1] = 0;
        (VOID)SendCmd(dev, CMD_RES_UNREF, session->ctxId, 32, RESP_OK, 24);
    }

    RtlZeroMemory(b, sizeof(*b));
}

/* New XP hosts switch back to the VGA framebuffer on SET_SCANOUT(0)
 * without resetting the shared device or invalidating anyone else's ring. */
static BOOLEAN DetachScanoutLocked(DEVICE *dev, SESSION *session)
{
    ULONG *d;
    if (dev->scanoutOwner != session) return TRUE;
    if (!dev->scanoutDetach || !dev->queue || dev->queueDead) return FALSE;
    d = dev->queue->request.data;
    RtlZeroMemory(d, 24);
    if (!SendCmd(dev, CMD_SET_SCANOUT, 0, 48, RESP_OK, 24)) return FALSE;
    dev->scanoutOwner = NULL;
    dev->scanoutResId = 0;
    return TRUE;
}

static VOID DestroySessionContextLocked(DEVICE *dev, SESSION *session)
{
    ULONG i;
    BOOLEAN hadScanout = dev->scanoutOwner == session;
    BOOLEAN detached = hadScanout && DetachScanoutLocked(dev, session);

    for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
        if (session->blobs[i].used)
            DestroyBlobEntry(dev, session, &session->blobs[i]);
    }
    if (session->ctxId) {
        if (dev->queue && !dev->queueDead)
            (VOID)SendCmd(dev, CMD_CTX_DESTROY, session->ctxId, 24, RESP_OK, 24);
        session->ctxId = 0;
        --dev->userContextCount;
    }
    if (hadScanout && !detached) {
        dev->scanoutOwner = NULL;
        dev->scanoutResId = 0;
        /* Old hosts lack targeted detach. Only reset when there are no
         * live rings; old-host scanout is granted only under this invariant. */
        if (!dev->userContextCount && !dev->kernelContextCount &&
            dev->ready && dev->common && dev->queue) {
            KeWaitForSingleObject(&dev->cursorLock, Executive, KernelMode, FALSE, NULL);
            if (!InitVirtioDeviceLocked(dev)) {
                dev->queueDead = TRUE;
            } else if (dev->cursorHasShape && UploadCursor(dev) && dev->cursorVisible) {
                (VOID)SendCursor(dev, TRUE);
            }
            KeReleaseMutex(&dev->cursorLock, FALSE);
        }
    }
}

static VOID DestroySessionLocked(DEVICE *dev, SESSION *session)
{
    DestroySessionContextLocked(dev, session);
    session->file->FsContext = NULL;
    RemoveEntryList(&session->link);
    --dev->sessionCount;
    ObDereferenceObject(session->process);
    ExFreePoolWithTag(session, XPNPT_SESSION_TAG);
}

static BLOB_ENTRY *FindSessionBlob(SESSION *session, ULONG resId)
{
    ULONG i;
    for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
        BLOB_ENTRY *b = &session->blobs[i];
        if (b->used && b->resId == resId) return b;
    }
    return NULL;
}

static BOOLEAN AllocBar4Offset(DEVICE *dev, ULONG alignedSize, ULONG *outOffset)
{
    ULONG cand;
    ULONG i;
    BOOLEAN overlap;
    PLIST_ENTRY entry;

    if (!alignedSize || alignedSize > dev->hostmemSize) return FALSE;
    for (cand = 0; cand <= dev->hostmemSize - alignedSize; cand += XPNPT_BLOB_ALIGN) {
        overlap = FALSE;
        for (entry = dev->sessions.Flink; entry != &dev->sessions && !overlap;
             entry = entry->Flink) {
            SESSION *session = CONTAINING_RECORD(entry, SESSION, link);
            for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
                BLOB_ENTRY *b = &session->blobs[i];
                if (!b->used || !b->alignedSize) continue;
                if (cand < b->offset + b->alignedSize && cand + alignedSize > b->offset) {
                    overlap = TRUE;
                    break;
                }
            }
        }
        if (!overlap) {
            for (i = 0; i < VAG_NPT_MAX_KBLOBS; ++i) {
                if (!dev->kblobs[i].used || !dev->kblobs[i].alignedSize) continue;
                if (cand < dev->kblobs[i].offset + dev->kblobs[i].alignedSize &&
                    cand + alignedSize > dev->kblobs[i].offset) {
                    overlap = TRUE;
                    break;
                }
            }
        }
        if (!overlap) {
            *outOffset = cand;
            return TRUE;
        }
    }
    return FALSE;
}

static VOID ReportRegistry(DEVICE *dev)
{
    HANDLE key;
    UNICODE_STRING name;
    ULONG values[5];
    values[0] = dev->stage;
    values[1] = dev->capsets;
    values[2] = dev->wire;
    values[3] = dev->caps;
    values[4] = dev->lastReply;
    if (NT_SUCCESS(IoOpenDeviceRegistryKey(dev->pdo, PLUGPLAY_REGKEY_DEVICE,
                                           KEY_SET_VALUE, &key))) {
        RtlInitUnicodeString(&name, L"XpNptResult");
        ZwSetValueKey(key, &name, 0, REG_BINARY, values, sizeof(values));
        ZwClose(key);
    }
}

static NTSTATUS Complete(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(irp);
    KeSetEvent((PKEVENT)context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS WaitLower(DEVICE *dev, PIRP irp)
{
    KEVENT event;
    NTSTATUS status;
    KeInitializeEvent(&event, NotificationEvent, FALSE);
    IoSetCompletionRoutine(irp, Complete, &event, TRUE, TRUE, TRUE);
    status = IoCallDriver(dev->lower, irp);
    if (status == STATUS_PENDING)
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
    return irp->IoStatus.Status;
}

static BOOLEAN ReadPci(DEVICE *dev, PUCHAR pci)
{
    PIRP irp = IoAllocateIrp(dev->lower->StackSize, FALSE);
    PIO_STACK_LOCATION stack;
    BOOLEAN ok;
    if (!irp) return FALSE;
    stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_PNP;
    stack->MinorFunction = IRP_MN_READ_CONFIG;
    stack->Parameters.ReadWriteConfig.WhichSpace = PCI_WHICHSPACE_CONFIG;
    stack->Parameters.ReadWriteConfig.Buffer = pci;
    stack->Parameters.ReadWriteConfig.Offset = 0;
    stack->Parameters.ReadWriteConfig.Length = 256;
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    ok = NT_SUCCESS(WaitLower(dev, irp)) && irp->IoStatus.Information == 256;
    IoFreeIrp(irp);
    return ok;
}

static BOOLEAN MapPciBars(DEVICE *dev, PUCHAR pci,
                          PCM_RESOURCE_LIST raw,
                          PCM_RESOURCE_LIST translated)
{
    ULONG i, pos, steps, offset, span;
    UCHAR capBar = 0xFF, shmBar = 0xFF;
    ULONG capBarBase = 0, shmBarBase = 0, vgaBarBase = 0;
    ULONG capBarLen = 0, shmBarLen = 0;
    PHYSICAL_ADDRESS capBarTrans, shmBarTrans;
    PCM_PARTIAL_RESOURCE_LIST a, b;

    if (!raw || !translated || raw->Count != 1 || translated->Count != 1) return FALSE;
    if (*(PULONG)pci != 0x10501af4 || pci[11] != 3 ||
        (pci[10] != 0x80 && pci[10] != 0x00)) return FALSE;

    capBarTrans.QuadPart = 0;
    shmBarTrans.QuadPart = 0;
    if (pci[10] == 0 && !(*(PULONG)(pci + 0x10) & 7))
        vgaBarBase = *(PULONG)(pci + 0x10) & ~15UL;
    dev->cursorAdapter = 0;

    /* Pass 1: discover VirtIO PCI capability BAR index and shared-memory BAR index */
    pos = pci[0x34];
    for (steps = 0; steps < 48 && pos >= 64 && pos <= 240 && !(pos & 3);
         ++steps, pos = pci[pos + 1]) {
        UCHAR cfgType, barIdx;
        if (pci[pos] != 9 || pci[pos + 2] < 16) continue;
        cfgType = pci[pos + 3];
        barIdx = pci[pos + 4];
        if (barIdx >= 6) continue;
        if (cfgType == 1 || cfgType == 2 || cfgType == 4) {
            if (capBar == 0xFF) capBar = barIdx;
        } else if (cfgType == 8) {
            if (shmBar == 0xFF) shmBar = barIdx;
        }
    }
    if (capBar == 0xFF) capBar = 2;
    if (shmBar == 0xFF) shmBar = 4;

    {
        ULONG rawCap = *(PULONG)(pci + 0x10 + (ULONG)capBar * 4UL);
        ULONG rawShm = *(PULONG)(pci + 0x10 + (ULONG)shmBar * 4UL);
        if ((rawCap & 6UL) == 4UL && capBar < 5 &&
            *(PULONG)(pci + 0x14 + (ULONG)capBar * 4UL) != 0)
            return FALSE;
        if ((rawShm & 6UL) == 4UL && shmBar < 5 &&
            *(PULONG)(pci + 0x14 + (ULONG)shmBar * 4UL) != 0)
            return FALSE;
        capBarBase = rawCap & ~15UL;
        shmBarBase = rawShm & ~15UL;
    }

    a = &raw->List[0].PartialResourceList;
    b = &translated->List[0].PartialResourceList;
    if (a->Count != b->Count) return FALSE;

    for (i = 0; i < a->Count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = a->PartialDescriptors + i;
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = b->PartialDescriptors + i;
        if (r->Type != CmResourceTypeMemory || t->Type != CmResourceTypeMemory) continue;
        if (vgaBarBase && r->u.Memory.Start.QuadPart == vgaBarBase &&
            !t->u.Memory.Start.HighPart) dev->cursorAdapter = t->u.Memory.Start.LowPart;
        if (shmBarBase && r->u.Memory.Start.QuadPart == shmBarBase &&
            t->u.Memory.Length >= 0x100000UL) {
            shmBarTrans = t->u.Memory.Start;
            shmBarLen = t->u.Memory.Length;
        }
        if (capBarBase && r->u.Memory.Start.QuadPart == capBarBase &&
            t->u.Memory.Length >= 4096UL) {
            capBarTrans = t->u.Memory.Start;
            capBarLen = t->u.Memory.Length;
        }
    }
    if (!capBarLen || !shmBarLen) return FALSE;

    dev->bar2Base = MmMapIoSpace(capBarTrans, capBarLen, MmNonCached);
    if (!dev->bar2Base) return FALSE;
    dev->barMapLen = capBarLen;
    dev->hostmem = shmBarTrans;
    dev->hostmemSize = shmBarLen;

    pos = pci[0x34];
    for (steps = 0; steps < 48 && pos >= 64 && pos <= 240 && !(pos & 3);
         ++steps, pos = pci[pos + 1]) {
        if (pci[pos] != 9 || pci[pos + 2] < 16 || pci[pos + 4] != capBar) continue;
        offset = *(PULONG)(pci + pos + 8);
        span = *(PULONG)(pci + pos + 12);
        if (offset >= capBarLen || span > capBarLen - offset || (offset & 3)) continue;
        switch (pci[pos + 3]) {
        case 1:
            if (span >= 56) dev->common = dev->bar2Base + offset;
            break;
        case 2:
            if (span >= 2 && pos <= 236 && pci[pos + 2] >= 20) {
                dev->notifyBase = dev->bar2Base + offset;
                dev->notify = dev->notifyBase;
                dev->notifyLength = span;
                dev->multiplier = *(PULONG)(pci + pos + 16);
            }
            break;
        case 4:
            if (span >= 16) dev->config = dev->bar2Base + offset;
            break;
        }
    }
    return dev->common && dev->config && dev->notify && dev->hostmem.QuadPart != 0;
}

static VOID DestroyKBlobAt(DEVICE *dev, ULONG idx);

static VOID TeardownHardwareLocked(DEVICE *dev)
{
    UNICODE_STRING symLink;

    dev->ready = FALSE;
    dev->cursorHasShape = FALSE;
    dev->cursorVisible = FALSE;
    while (!IsListEmpty(&dev->sessions)) {
        SESSION *session = CONTAINING_RECORD(dev->sessions.Flink, SESSION, link);
        DestroySessionLocked(dev, session);
    }
    {
        ULONG ki;
        for (ki = 0; ki < VAG_NPT_MAX_KBLOBS; ++ki) {
            if (dev->kblobs[ki].used) DestroyKBlobAt(dev, ki);
        }
    }
    if (dev->queue && !dev->queueDead) {
        ULONG ki;
        for (ki = 0; ki < XPNPT_MAX_KCONTEXTS; ++ki) {
            if (dev->kernelContexts[ki])
                (VOID)SendCmd(dev, CMD_CTX_DESTROY, dev->kernelContexts[ki], 24, RESP_OK, 24);
        }
    }
    RtlZeroMemory(dev->kernelContexts, sizeof(dev->kernelContexts));
    dev->kernelContextCount = 0;

    if (dev->symLinkCreated) {
        RtlInitUnicodeString(&symLink, XPNPT_SYMLINK_NAME_W);
        IoDeleteSymbolicLink(&symLink);
        dev->symLinkCreated = FALSE;
    }
    if (dev->ctrlDevice) {
        CTRL_DEVICE *ctrl = dev->ctrlDevice->DeviceExtension;
        ctrl->owner = NULL;
        IoDeleteDevice(dev->ctrlDevice);
        dev->ctrlDevice = NULL;
    }

    if (dev->common) {
        if (!ResetDevice(dev->common)) {
            // Keep the DMA buffer pinned if the device failed to stop.
            dev->dmaPinned = TRUE;
            dev->stage = 10;
            ReportRegistry(dev);
        }
    }

    if (dev->queue && dev->adapter && !dev->dmaPinned) {
        dev->adapter->DmaOperations->FreeCommonBuffer(
            dev->adapter, DMA_SIZE, dev->dma, dev->queue, FALSE);
        dev->queue = NULL;
    }
    if (dev->cursor && dev->adapter && !dev->dmaPinned) {
        dev->adapter->DmaOperations->FreeCommonBuffer(
            dev->adapter, sizeof(*dev->cursor), dev->cursorDma, dev->cursor, FALSE);
        dev->cursor = NULL;
    }
    if (dev->adapter && !dev->dmaPinned) {
        dev->adapter->DmaOperations->PutDmaAdapter(dev->adapter);
        dev->adapter = NULL;
    }
    if (dev->bar2Base) {
        MmUnmapIoSpace(dev->bar2Base, dev->barMapLen ? dev->barMapLen : BAR2_SIZE);
        dev->bar2Base = NULL;
        dev->barMapLen = 0;
    }
    dev->common = NULL;
    dev->config = NULL;
    dev->notifyBase = NULL;
    dev->notify = NULL;
    dev->cursorNotify = NULL;
    dev->cursorAdapter = 0;
    dev->hostmem.QuadPart = 0;
    dev->hostmemSize = 0;
    dev->scanoutDetach = FALSE;
    dev->scanoutOwner = NULL;
    dev->scanoutResId = 0;
}

static NTSTATUS StartHardware(DEVICE *dev, PIO_STACK_LOCATION stack)
{
    UCHAR pci[256];
    DEVICE_DESCRIPTION desc;
    UNICODE_STRING devName, symLink;
    ULONG registers, i;
    NTSTATUS status = STATUS_UNSUCCESSFUL;

    KeWaitForSingleObject(&userEndpointLock, Executive, KernelMode, FALSE, NULL);
    KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);

    if (dev->ready) {
        KeReleaseMutex(&dev->lock, FALSE);
        KeReleaseMutex(&userEndpointLock, FALSE);
        return STATUS_SUCCESS;
    }

    if (dev->dmaPinned) {
        KeReleaseMutex(&dev->lock, FALSE);
        KeReleaseMutex(&userEndpointLock, FALSE);
        return STATUS_DEVICE_NOT_READY;
    }
    dev->queueDead = FALSE;
    dev->stage = 1;
    if (!ReadPci(dev, pci)) goto fail;

    dev->stage = 2;
    if (!MapPciBars(dev, pci,
                    stack->Parameters.StartDevice.AllocatedResources,
                    stack->Parameters.StartDevice.AllocatedResourcesTranslated))
        goto fail;

    if ((pci[4] & 6) != 6) goto fail;
    /* Older hosts need the exclusive legacy reset on scanout teardown. */
    if (pci[10] == 0 && dev->barMapLen >= XPNPT_QEXT_SCANOUT + sizeof(ULONG) &&
        READ32(dev->bar2Base, XPNPT_QEXT_SIZE) >= 20UL)
        dev->scanoutDetach = READ32(dev->bar2Base, XPNPT_QEXT_SCANOUT) == XPNPT_SCANOUT_DETACH;

    RtlZeroMemory(&desc, sizeof(desc));
    desc.Version = DEVICE_DESCRIPTION_VERSION;
    desc.Master = TRUE;
    desc.Dma32BitAddresses = TRUE;
    desc.InterfaceType = PCIBus;
    desc.MaximumLength = sizeof(CURSOR_DMA);
    dev->adapter = IoGetDmaAdapter(dev->pdo, &desc, &registers);
    if (!dev->adapter) goto fail;

    dev->queue = dev->adapter->DmaOperations->AllocateCommonBuffer(
        dev->adapter, DMA_SIZE, &dev->dma, FALSE);
    if (!dev->queue) goto fail;
    RtlZeroMemory(dev->queue, DMA_SIZE);
    if (dev->dma.HighPart || dev->dma.LowPart > MAXULONG - sizeof(QUEUE))
        goto fail;

    if (cursorEndpoint && dev->cursorAdapter) {
        dev->cursor = dev->adapter->DmaOperations->AllocateCommonBuffer(
            dev->adapter, sizeof(*dev->cursor), &dev->cursorDma, FALSE);
        if (dev->cursor && (dev->cursorDma.HighPart ||
            dev->cursorDma.LowPart > MAXULONG - sizeof(*dev->cursor))) {
            dev->adapter->DmaOperations->FreeCommonBuffer(dev->adapter, sizeof(*dev->cursor),
                                                          dev->cursorDma, dev->cursor, FALSE);
            dev->cursor = NULL;
        }
    }

    dev->stage = 3;
    if (!InitVirtioDeviceLocked(dev)) goto fail;

    dev->stage = 5;
    dev->capsets = READ32(dev->config, 12);
    if (dev->capsets > 32) goto fail;
    for (i = 0; i < dev->capsets; ++i) {
        dev->queue->request.data[0] = i;
        if (!SendCmd(dev, CMD_GET_CAPSETINFO, 0, 32, RESP_INFO, 40)) goto fail;
        if (dev->queue->reply.data[0] == NEPTUNE_ID) break;
    }
    if (i == dev->capsets || dev->queue->reply.data[2] > sizeof(dev->queue->reply.data))
        goto fail;

    dev->stage = 6;
    dev->queue->request.data[0] = NEPTUNE_ID;
    if (!SendCmd(dev, CMD_GET_CAPSET, 0, 32, RESP_CAPSET, 32)) goto fail;
    dev->wire = dev->queue->reply.data[0];
    dev->caps = dev->queue->reply.data[1];
    if (dev->wire != WIRE_VERSION) goto fail;

    RtlInitUnicodeString(&devName, XPNPT_DEVICE_NAME_W);
    RtlInitUnicodeString(&symLink, XPNPT_SYMLINK_NAME_W);
    status = CreateNamedEndpoint(dev->driverObject, sizeof(CTRL_DEVICE),
        &devName, TRUE, &XpnptUserAclGuid, &dev->ctrlDevice);
    if (!NT_SUCCESS(status)) goto fail;
    {
        CTRL_DEVICE *ctrl = dev->ctrlDevice->DeviceExtension;
        RtlZeroMemory(ctrl, sizeof(*ctrl));
        ctrl->isControl = TRUE;
        ctrl->self = dev->ctrlDevice;
        ctrl->owner = dev;
        dev->ctrlDevice->Flags |= DO_BUFFERED_IO;
        dev->ctrlDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    status = IoCreateSymbolicLink(&symLink, &devName);
    if (!NT_SUCCESS(status)) goto fail;
    dev->symLinkCreated = TRUE;

    dev->nextCtxId = 1;
    dev->nextResId = 1;
    dev->ready = TRUE;
    dev->stage = 20;
    ReportRegistry(dev);
    KeReleaseMutex(&dev->lock, FALSE);
    KeReleaseMutex(&userEndpointLock, FALSE);
    if (dev->cursorNotify) {
        KeWaitForSingleObject(&cursorEndpointLock, Executive, KernelMode, FALSE, NULL);
        if (!cursorOwner) cursorOwner = dev;
        KeReleaseMutex(&cursorEndpointLock, FALSE);
    }
    if (nptKernelEndpoint) {
        KeWaitForSingleObject(&nptKernelEndpointLock, Executive, KernelMode, FALSE, NULL);
        if (!nptKernelOwner) nptKernelOwner = dev;
        KeReleaseMutex(&nptKernelEndpointLock, FALSE);
    }
    return STATUS_SUCCESS;

fail:
    ReportRegistry(dev);
    TeardownHardwareLocked(dev);
    KeReleaseMutex(&dev->lock, FALSE);
    KeReleaseMutex(&userEndpointLock, FALSE);
    return NT_SUCCESS(status) ? STATUS_UNSUCCESSFUL : status;
}

/* Lower-stack asynchronous IRPs may still be running when the PnP
 * manager requests removal. Keep the filter extension alive until all
 * completions have released their remove locks. Control endpoint requests
 * have separate endpoint-rundown locks and never call this helper. */
static NTSTATUS ReleaseForwardedIrp(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    DEVICE *dev = context;
    UNREFERENCED_PARAMETER(device);
    if (irp->PendingReturned) IoMarkIrpPending(irp);
    IoReleaseRemoveLock(&dev->removeLock, irp);
    return STATUS_CONTINUE_COMPLETION;
}

static NTSTATUS ForwardLocked(DEVICE *dev, PIRP irp)
{
    IoCopyCurrentIrpStackLocationToNext(irp);
    IoSetCompletionRoutine(irp, ReleaseForwardedIrp, dev, TRUE, TRUE, TRUE);
    return IoCallDriver(dev->lower, irp);
}

static NTSTATUS Forward(PDEVICE_OBJECT device, PIRP irp)
{
    DEVICE *dev = device->DeviceExtension;
    NTSTATUS status = IoAcquireRemoveLock(&dev->removeLock, irp);
    if (!NT_SUCCESS(status)) {
        irp->IoStatus.Status = status;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return status;
    }
    return ForwardLocked(dev, irp);
}

static NTSTATUS DispatchPassThrough(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    if (*isCtrl) {
        irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    return Forward(device, irp);
}

static NTSTATUS FinishCursorRequest(PIRP irp, NTSTATUS status)
{
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS DispatchCursor(PIRP irp, PIO_STACK_LOCATION stack)
{
    DEVICE *dev;
    VAG_CURSOR_COMMAND *command = irp->AssociatedIrp.SystemBuffer;
    ULONG bytes = stack->Parameters.DeviceIoControl.InputBufferLength;
    BOOLEAN shape;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    if (irp->RequestorMode != KernelMode) return FinishCursorRequest(irp, STATUS_ACCESS_DENIED);
    if (stack->Parameters.DeviceIoControl.IoControlCode != VAG_CURSOR_KERNEL_IOCTL)
        return FinishCursorRequest(irp, STATUS_INVALID_DEVICE_REQUEST);
    if (!command || bytes < sizeof(*command))
        return FinishCursorRequest(irp, STATUS_BUFFER_TOO_SMALL);
    shape = command->operation == VAG_CURSOR_SHAPE;

    KeWaitForSingleObject(&cursorEndpointLock, Executive, KernelMode, FALSE, NULL);
    dev = cursorOwner;
    if (dev) {
        if (shape) KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
        KeWaitForSingleObject(&dev->cursorLock, Executive, KernelMode, FALSE, NULL);
        if (HandleCursorLocked(dev, command, bytes)) {
            status = STATUS_SUCCESS;
        }
        KeReleaseMutex(&dev->cursorLock, FALSE);
        if (shape) KeReleaseMutex(&dev->lock, FALSE);
    }
    KeReleaseMutex(&cursorEndpointLock, FALSE);
    return FinishCursorRequest(irp, status);
}

static VOID DisconnectCursor(DEVICE *dev)
{
    KeWaitForSingleObject(&cursorEndpointLock, Executive, KernelMode, FALSE, NULL);
    if (cursorOwner == dev) cursorOwner = NULL;
    KeReleaseMutex(&cursorEndpointLock, FALSE);
    KeWaitForSingleObject(&nptKernelEndpointLock, Executive, KernelMode, FALSE, NULL);
    if (nptKernelOwner == dev) nptKernelOwner = NULL;
    KeReleaseMutex(&nptKernelEndpointLock, FALSE);
}

static VOID DestroyKBlobAt(DEVICE *dev, ULONG idx)
{
    ULONG resId, ctxId;
    ULONG *d;
    if (!dev->kblobs[idx].used) return;
    resId = dev->kblobs[idx].resId;
    ctxId = dev->kblobs[idx].ctxId;
    if (dev->kblobs[idx].kva) {
        MmUnmapIoSpace(dev->kblobs[idx].kva, dev->kblobs[idx].size);
        dev->kblobs[idx].kva = NULL;
    }
    if (dev->queue && !dev->queueDead && ctxId) {
        d = dev->queue->request.data;
        d[0] = resId;
        d[1] = 0;
        (VOID)SendCmd(dev, CMD_RES_UNMAPBLOB, ctxId, 32, RESP_OK, 24);
        d[0] = resId;
        d[1] = 0;
        (VOID)SendCmd(dev, CMD_RES_UNREF, ctxId, 32, RESP_OK, 24);
    }
    RtlZeroMemory(&dev->kblobs[idx], sizeof(dev->kblobs[idx]));
}

static ULONG FindKernelContext(DEVICE *dev, ULONG ctxId)
{
    ULONG i;
    if (ctxId) {
        for (i = 0; i < XPNPT_MAX_KCONTEXTS; ++i) {
            if (dev->kernelContexts[i] == ctxId) return i;
        }
    }
    return XPNPT_MAX_KCONTEXTS;
}

static NTSTATUS DispatchKernelNpt(PIRP irp, PIO_STACK_LOCATION stack)
{
    DEVICE *dev;
    PVOID buf = irp->AssociatedIrp.SystemBuffer;
    ULONG inLen = stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = stack->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG_PTR info = 0;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    ULONG op;

    if (irp->RequestorMode != KernelMode) {
        irp->IoStatus.Status = STATUS_ACCESS_DENIED;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_ACCESS_DENIED;
    }
    if (stack->Parameters.DeviceIoControl.IoControlCode != VAG_NPT_KERNEL_IOCTL ||
        !buf || inLen < sizeof(ULONG)) {
        irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_INVALID_PARAMETER;
    }

    op = *(ULONG *)buf;
    KeWaitForSingleObject(&nptKernelEndpointLock, Executive, KernelMode, FALSE, NULL);
    dev = nptKernelOwner;
    if (!dev) {
        KeReleaseMutex(&nptKernelEndpointLock, FALSE);
        irp->IoStatus.Status = STATUS_DEVICE_NOT_READY;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_READY;
    }
    KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
    if (!dev->ready || dev->queueDead) {
        status = STATUS_DEVICE_NOT_READY;
        goto out;
    }

    switch (op) {
    case VAG_NPT_OP_PING: {
        VAG_NPT_REQ *req = (VAG_NPT_REQ *)buf;
        if (inLen < sizeof(VAG_NPT_REQ) || outLen < sizeof(VAG_NPT_REQ)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        req->wire = dev->wire;
        req->caps = dev->caps;
        req->hostmemSize = dev->hostmemSize;
        req->status = 0;
        info = sizeof(VAG_NPT_REQ);
        status = STATUS_SUCCESS;
        break;
    }
    case VAG_NPT_OP_CTX_CREATE: {
        VAG_NPT_REQ *req = (VAG_NPT_REQ *)buf;
        char nameCopy[32];
        ULONG nameLen = 0, ctxId, slot;
        ULONG *d;
        if (inLen < sizeof(VAG_NPT_REQ) || outLen < sizeof(VAG_NPT_REQ)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (dev->scanoutOwner && !dev->scanoutDetach) {
            status = STATUS_DEVICE_BUSY;
            break;
        }
        for (slot = 0; slot < XPNPT_MAX_KCONTEXTS; ++slot) {
            if (!dev->kernelContexts[slot]) break;
        }
        if (slot == XPNPT_MAX_KCONTEXTS) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        RtlCopyMemory(nameCopy, req->name, sizeof(nameCopy));
        nameCopy[31] = '\0';
        while (nameLen < 31 && nameCopy[nameLen]) ++nameLen;
        if (!nameLen) {
            RtlCopyMemory(nameCopy, "vagdd", 5);
            nameLen = 5;
        }
        if (!dev->nextCtxId) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        ctxId = dev->nextCtxId++;
        d = dev->queue->request.data;
        RtlZeroMemory(d, 72);
        d[0] = nameLen;
        d[1] = NEPTUNE_ID;
        RtlCopyMemory(&d[2], nameCopy, nameLen);
        if (!SendCmd(dev, CMD_CTX_CREATE, ctxId, 96, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        dev->kernelContexts[slot] = ctxId;
        ++dev->kernelContextCount;
        req->ctxId = ctxId;
        req->status = 0;
        info = sizeof(VAG_NPT_REQ);
        status = STATUS_SUCCESS;
        break;
    }
    case VAG_NPT_OP_CTX_DESTROY: {
        VAG_NPT_REQ *req = (VAG_NPT_REQ *)buf;
        ULONG i, slot;
        if (inLen < sizeof(VAG_NPT_REQ)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        slot = FindKernelContext(dev, req->ctxId);
        if (slot == XPNPT_MAX_KCONTEXTS) {
            status = STATUS_NOT_FOUND;
            break;
        }
        for (i = 0; i < VAG_NPT_MAX_KBLOBS; ++i) {
            if (dev->kblobs[i].used && dev->kblobs[i].ctxId == req->ctxId)
                DestroyKBlobAt(dev, i);
        }
        if (dev->queue && !dev->queueDead)
            (VOID)SendCmd(dev, CMD_CTX_DESTROY, req->ctxId, 24, RESP_OK, 24);
        dev->kernelContexts[slot] = 0;
        --dev->kernelContextCount;
        status = STATUS_SUCCESS;
        break;
    }
    case VAG_NPT_OP_SUBMIT_3D: {
        VAG_NPT_SUBMIT_REQ *req = (VAG_NPT_SUBMIT_REQ *)buf;
        ULONG *d;
        if (inLen < 16 || req->bytes < 4 || req->bytes > VAG_NPT_MAX_SUBMIT_BYTES ||
            (req->bytes & 3) || req->bytes > inLen - 16 ||
            FindKernelContext(dev, req->ctxId) == XPNPT_MAX_KCONTEXTS) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        d = dev->queue->request.data;
        d[0] = req->bytes;
        d[1] = 0;
        RtlCopyMemory(d + 2, req->data, req->bytes);
        if (!SendCmd(dev, CMD_SUBMIT_3D, req->ctxId, 32 + req->bytes, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        status = STATUS_SUCCESS;
        break;
    }
    case VAG_NPT_OP_KBLOB_CREATE: {
        VAG_NPT_REQ *req = (VAG_NPT_REQ *)buf;
        ULONG i, slot = VAG_NPT_MAX_KBLOBS, alignedSize, offset, resId;
        ULONG *d;
        PHYSICAL_ADDRESS phys;
        PUCHAR kva;
        if (inLen < sizeof(VAG_NPT_REQ) || outLen < sizeof(VAG_NPT_REQ)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (FindKernelContext(dev, req->ctxId) == XPNPT_MAX_KCONTEXTS ||
            !req->size || req->size > XPNPT_MAX_BLOB_BYTES ||
            (req->size & (XPNPT_PAGE_SIZE - 1))) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        for (i = 0; i < VAG_NPT_MAX_KBLOBS; ++i) {
            if (!dev->kblobs[i].used) { slot = i; break; }
        }
        if (slot == VAG_NPT_MAX_KBLOBS) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        alignedSize = (req->size + XPNPT_BLOB_ALIGN - 1UL) & ~(XPNPT_BLOB_ALIGN - 1UL);
        if (alignedSize < req->size || !AllocBar4Offset(dev, alignedSize, &offset)) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        if (!dev->nextResId || dev->nextResId == CURSOR_RESOURCE_ID) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        resId = dev->nextResId++;
        d = dev->queue->request.data;
        RtlZeroMemory(d, 64);
        d[0] = resId;
        d[1] = 2; /* VIRTIO_GPU_BLOB_MEM_HOST3D */
        d[2] = 1; /* VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE */
        d[6] = req->size;
        if (!SendCmd(dev, CMD_RES_CREATEBLOB, req->ctxId, 56, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        RtlZeroMemory(d, 64);
        d[0] = resId;
        d[1] = 0;
        d[2] = offset;
        d[3] = 0;
        if (!SendCmd(dev, CMD_RES_MAPBLOB, req->ctxId, 40, RESP_MAP_INFO, 32)) {
            d[0] = resId;
            d[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNREF, req->ctxId, 32, RESP_OK, 24);
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        phys.QuadPart = dev->hostmem.QuadPart + offset;
        kva = MmMapIoSpace(phys, req->size, MmNonCached);
        if (!kva) {
            d[0] = resId; d[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNMAPBLOB, req->ctxId, 32, RESP_OK, 24);
            d[0] = resId; d[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNREF, req->ctxId, 32, RESP_OK, 24);
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        dev->kblobs[slot].used = TRUE;
        dev->kblobs[slot].ctxId = req->ctxId;
        dev->kblobs[slot].resId = resId;
        dev->kblobs[slot].offset = offset;
        dev->kblobs[slot].size = req->size;
        dev->kblobs[slot].alignedSize = alignedSize;
        dev->kblobs[slot].kva = kva;
        req->resId = resId;
        req->kvaLo = (ULONG)(ULONG_PTR)kva;
        req->kvaHi = 0;
        req->status = 0;
        info = sizeof(VAG_NPT_REQ);
        status = STATUS_SUCCESS;
        break;
    }
    case VAG_NPT_OP_KBLOB_DESTROY: {
        VAG_NPT_REQ *req = (VAG_NPT_REQ *)buf;
        ULONG i;
        if (inLen < sizeof(VAG_NPT_REQ)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = STATUS_NOT_FOUND;
        for (i = 0; i < VAG_NPT_MAX_KBLOBS; ++i) {
            if (dev->kblobs[i].used && dev->kblobs[i].resId == req->resId) {
                DestroyKBlobAt(dev, i);
                status = STATUS_SUCCESS;
                break;
            }
        }
        break;
    }
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

out:
    KeReleaseMutex(&dev->lock, FALSE);
    KeReleaseMutex(&nptKernelEndpointLock, FALSE);
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS HandleCreate(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;

    if (device == cursorEndpoint || device == nptKernelEndpoint) {
        return FinishCursorRequest(irp, irp->RequestorMode == KernelMode ?
                                   STATUS_SUCCESS : STATUS_ACCESS_DENIED);
    }
    if (!*isCtrl) return Forward(device, irp);
    if (!file) return FinishCursorRequest(irp, STATUS_INVALID_PARAMETER);

    KeWaitForSingleObject(&userEndpointLock, Executive, KernelMode, FALSE, NULL);
    dev = ((CTRL_DEVICE *)device->DeviceExtension)->owner;
    if (dev) {
        KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
        if (dev->ready && !dev->queueDead) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            if (dev->sessionCount < XPNPT_MAX_SESSIONS && !file->FsContext) {
                SESSION *session = ExAllocatePoolWithTag(NonPagedPool, sizeof(*session),
                                                         XPNPT_SESSION_TAG);
                if (session) {
                    RtlZeroMemory(session, sizeof(*session));
                    session->file = file;
                    session->process = PsGetCurrentProcess();
                    ObReferenceObject(session->process);
                    file->FsContext = session;
                    InsertTailList(&dev->sessions, &session->link);
                    ++dev->sessionCount;
                    status = STATUS_SUCCESS;
                }
            }
        }
        KeReleaseMutex(&dev->lock, FALSE);
    }
    KeReleaseMutex(&userEndpointLock, FALSE);
    return FinishCursorRequest(irp, status);
}

static NTSTATUS HandleCleanup(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;

    if (device == cursorEndpoint || device == nptKernelEndpoint)
        return FinishCursorRequest(irp, STATUS_SUCCESS);
    if (!*isCtrl) return Forward(device, irp);
    KeWaitForSingleObject(&userEndpointLock, Executive, KernelMode, FALSE, NULL);
    dev = ((CTRL_DEVICE *)device->DeviceExtension)->owner;
    if (dev && file) {
        KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
        if (file->FsContext)
            DestroySessionLocked(dev, (SESSION *)file->FsContext);
        KeReleaseMutex(&dev->lock, FALSE);
    }
    KeReleaseMutex(&userEndpointLock, FALSE);
    return FinishCursorRequest(irp, STATUS_SUCCESS);
}

static NTSTATUS HandleClose(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    /* Cleanup normally owns teardown; make Close idempotent as a fallback. */
    return *isCtrl ? HandleCleanup(device, irp) : Forward(device, irp);
}

static NTSTATUS IoctlBlobCreate(DEVICE *dev, SESSION *session, ULONG size, XPNPT_BLOB_CREATE_OUT *out)
{
    ULONG i, slot = XPNPT_MAX_BLOBS, alignedSize, offset, resId;
    BLOB_ENTRY *b;
    ULONG *d;
    PHYSICAL_ADDRESS phys;
    PUCHAR kva = NULL;
    PMDL mdl = NULL;
    PVOID uva = NULL;
    PEPROCESS proc = NULL;
    BOOLEAN created = FALSE, mapped = FALSE;

    if (!session->ctxId) return STATUS_INVALID_DEVICE_STATE;
    if (!size || size > XPNPT_MAX_BLOB_BYTES || (size & (XPNPT_PAGE_SIZE - 1)))
        return STATUS_INVALID_PARAMETER;

    for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
        if (!session->blobs[i].used) { slot = i; break; }
    }
    if (slot == XPNPT_MAX_BLOBS) return STATUS_INSUFFICIENT_RESOURCES;

    alignedSize = (size + XPNPT_BLOB_ALIGN - 1UL) & ~(XPNPT_BLOB_ALIGN - 1UL);
    if (alignedSize < size) return STATUS_INVALID_PARAMETER;
    if (!AllocBar4Offset(dev, alignedSize, &offset))
        return STATUS_INSUFFICIENT_RESOURCES;

    if (!dev->nextResId || dev->nextResId == CURSOR_RESOURCE_ID)
        return STATUS_INSUFFICIENT_RESOURCES;
    resId = dev->nextResId++;

    d = dev->queue->request.data;
    RtlZeroMemory(d, 64);
    d[0] = resId;
    d[1] = 2; /* VIRTIO_GPU_BLOB_MEM_HOST3D */
    d[2] = 1; /* VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE */
    d[6] = size;
    if (!SendCmd(dev, CMD_RES_CREATEBLOB, session->ctxId, 56, RESP_OK, 24))
        return STATUS_UNSUCCESSFUL;
    created = TRUE;

    RtlZeroMemory(d, 64);
    d[0] = resId;
    d[1] = 0;
    d[2] = offset;
    d[3] = 0;
    if (!SendCmd(dev, CMD_RES_MAPBLOB, session->ctxId, 40, RESP_MAP_INFO, 32))
        goto fail;
    mapped = TRUE;

    phys.QuadPart = dev->hostmem.QuadPart + offset;
    kva = MmMapIoSpace(phys, size, MmNonCached);
    if (!kva) goto fail;

    mdl = IoAllocateMdl(kva, size, FALSE, FALSE, NULL);
    if (!mdl) goto fail;
    MmBuildMdlForNonPagedPool(mdl);

    __try {
        uva = MmMapLockedPagesSpecifyCache(
            mdl, UserMode, MmNonCached, NULL, FALSE, NormalPagePriority);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        uva = NULL;
    }
    if (!uva) goto fail;

    proc = PsGetCurrentProcess();
    ObReferenceObject(proc);

    b = &session->blobs[slot];
    b->used = TRUE;
    b->resId = resId;
    b->offset = offset;
    b->size = size;
    b->alignedSize = alignedSize;
    b->kva = kva;
    b->mdl = mdl;
    b->uva = uva;
    b->ownerProcess = proc;

    out->res_id = resId;
    out->size = size;
    out->user_va = (ULONGLONG)(ULONG_PTR)uva;
    return STATUS_SUCCESS;

fail:
    if (uva && mdl) MmUnmapLockedPages(uva, mdl);
    if (mdl) IoFreeMdl(mdl);
    if (kva) MmUnmapIoSpace(kva, size);
    if (!dev->queueDead) {
        if (mapped) {
            d[0] = resId;
            d[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNMAPBLOB, session->ctxId, 32, RESP_OK, 24);
        }
        if (created) {
            d[0] = resId;
            d[1] = 0;
            (VOID)SendCmd(dev, CMD_RES_UNREF, session->ctxId, 32, RESP_OK, 24);
        }
    }
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS HandleDeviceControl(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    SESSION *session;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf = irp->AssociatedIrp.SystemBuffer;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (device == cursorEndpoint) return DispatchCursor(irp, stack);
    if (device == nptKernelEndpoint) return DispatchKernelNpt(irp, stack);
    if (!*isCtrl) return Forward(device, irp);
    KeWaitForSingleObject(&userEndpointLock, Executive, KernelMode, FALSE, NULL);
    dev = ((CTRL_DEVICE *)device->DeviceExtension)->owner;
    if (!dev) {
        KeReleaseMutex(&userEndpointLock, FALSE);
        return FinishCursorRequest(irp, STATUS_DEVICE_NOT_READY);
    }
    KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);

    if (!dev->ready || dev->queueDead) {
        status = STATUS_DEVICE_NOT_READY;
        goto done;
    }
    session = stack->FileObject ? (SESSION *)stack->FileObject->FsContext : NULL;
    if (!session || session->file != stack->FileObject ||
        session->process != PsGetCurrentProcess()) {
        status = STATUS_ACCESS_DENIED;
        goto done;
    }

    if ((inLen || outLen) && !buf) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }

    switch (code) {
    case IOCTL_XPNPT_GET_CURSOR_STATUS:
        if (outLen < sizeof(ULONG)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        KeWaitForSingleObject(&dev->cursorLock, Executive, KernelMode, FALSE, NULL);
        *(PULONG)buf = dev->cursorHasShape && dev->cursorResource && dev->cursorNotify;
        KeReleaseMutex(&dev->cursorLock, FALSE);
        info = sizeof(ULONG);
        status = STATUS_SUCCESS;
        break;
    case IOCTL_XPNPT_GET_INFO: {
        XPNPT_INFO *out = (XPNPT_INFO *)buf;
        if (outLen < sizeof(XPNPT_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        RtlZeroMemory(out, sizeof(*out));
        out->abi_version = XPNPT_ABI_VERSION;
        out->wire_version = dev->wire;
        out->caps_flags = dev->caps;
        out->capset_count = dev->capsets;
        out->hostmem_size = dev->hostmemSize;
        out->max_submit_bytes = XPNPT_MAX_SUBMIT_BYTES;
        out->bar4_lo = dev->hostmem.LowPart;
        out->bar4_hi = dev->hostmem.HighPart;
        info = sizeof(XPNPT_INFO);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_CTX_CREATE: {
        XPNPT_CTX_CREATE_IN *in = (XPNPT_CTX_CREATE_IN *)buf;
        XPNPT_CTX_CREATE_OUT *out = (XPNPT_CTX_CREATE_OUT *)buf;
        char nameCopy[64];
        ULONG nameLen = 0, ctxId;
        ULONG *d;
        if (inLen < sizeof(XPNPT_CTX_CREATE_IN) || outLen < sizeof(XPNPT_CTX_CREATE_OUT)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (session->ctxId || (dev->scanoutOwner && !dev->scanoutDetach)) {
            status = STATUS_DEVICE_BUSY;
            break;
        }
        RtlCopyMemory(nameCopy, in->name, sizeof(nameCopy));
        nameCopy[63] = '\0';
        while (nameLen < 63 && nameCopy[nameLen]) ++nameLen;
        if (!nameLen) {
            RtlCopyMemory(nameCopy, "xpnpt", 5);
            nameLen = 5;
        }
        if (!dev->nextCtxId) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        ctxId = dev->nextCtxId++;
        d = dev->queue->request.data;
        RtlZeroMemory(d, 72);
        d[0] = nameLen;
        d[1] = NEPTUNE_ID;
        RtlCopyMemory(&d[2], nameCopy, nameLen);
        if (!SendCmd(dev, CMD_CTX_CREATE, ctxId, 96, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        session->ctxId = ctxId;
        ++dev->userContextCount;
        out->ctx_id = ctxId;
        info = sizeof(XPNPT_CTX_CREATE_OUT);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_CTX_DESTROY: {
        DestroySessionContextLocked(dev, session);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_BLOB_CREATE: {
        XPNPT_BLOB_CREATE_IN *in = (XPNPT_BLOB_CREATE_IN *)buf;
        XPNPT_BLOB_CREATE_OUT out;
        if (inLen < sizeof(XPNPT_BLOB_CREATE_IN) || outLen < sizeof(XPNPT_BLOB_CREATE_OUT)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        RtlZeroMemory(&out, sizeof(out));
        status = IoctlBlobCreate(dev, session, in->size, &out);
        if (NT_SUCCESS(status)) {
            RtlCopyMemory(buf, &out, sizeof(out));
            info = sizeof(out);
        }
        break;
    }
    case IOCTL_XPNPT_BLOB_DESTROY: {
        XPNPT_BLOB_DESTROY_IN *in = (XPNPT_BLOB_DESTROY_IN *)buf;
        BLOB_ENTRY *b;
        if (inLen < sizeof(XPNPT_BLOB_DESTROY_IN)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        b = FindSessionBlob(session, in->res_id);
        if (!b) {
            status = STATUS_NOT_FOUND;
            break;
        }
        if (dev->scanoutOwner == session && dev->scanoutResId == b->resId &&
            dev->scanoutDetach && !DetachScanoutLocked(dev, session)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        DestroyBlobEntry(dev, session, b);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_SUBMIT_3D: {
        ULONG *d;
        if (!session->ctxId) {
            status = STATUS_INVALID_DEVICE_STATE;
            break;
        }
        if (inLen < 4 || inLen > XPNPT_MAX_SUBMIT_BYTES || (inLen & 3)) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        d = dev->queue->request.data;
        d[0] = inLen;
        d[1] = 0;
        RtlCopyMemory(d + 2, buf, inLen);
        if (!SendCmd(dev, CMD_SUBMIT_3D, session->ctxId, 32 + inLen, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_SCANOUT_BLOB_CREATE: {
        XPNPT_SCANOUT_BLOB_CREATE_IN *in = (XPNPT_SCANOUT_BLOB_CREATE_IN *)buf;
        XPNPT_SCANOUT_BLOB_CREATE_OUT *out = (XPNPT_SCANOUT_BLOB_CREATE_OUT *)buf;
        ULONG i, slot = XPNPT_MAX_BLOBS, resId;
        ULONG *d;
        BLOB_ENTRY *b;
        if (inLen < sizeof(XPNPT_SCANOUT_BLOB_CREATE_IN) ||
            outLen < sizeof(XPNPT_SCANOUT_BLOB_CREATE_OUT)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (!session->ctxId) {
            status = STATUS_INVALID_DEVICE_STATE;
            break;
        }
        if (!in->size || in->size > XPNPT_MAX_SCANOUT_BYTES || !in->blob_id) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        for (i = 0; i < XPNPT_MAX_BLOBS; ++i) {
            if (!session->blobs[i].used) { slot = i; break; }
        }
        if (slot == XPNPT_MAX_BLOBS) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        if (!dev->nextResId || dev->nextResId == CURSOR_RESOURCE_ID) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        resId = dev->nextResId++;
        d = dev->queue->request.data;
        RtlZeroMemory(d, 32);
        d[0] = resId;
        d[1] = 2; /* VIRTIO_GPU_BLOB_MEM_HOST3D */
        d[2] = 0; /* blob_flags: unmapped scanout blob */
        d[3] = 0;
        d[4] = (ULONG)(in->blob_id & 0xFFFFFFFFULL);
        d[5] = (ULONG)(in->blob_id >> 32);
        d[6] = in->size;
        d[7] = 0;
        if (!SendCmd(dev, CMD_RES_CREATEBLOB, session->ctxId, 56, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        b = &session->blobs[slot];
        RtlZeroMemory(b, sizeof(*b));
        b->used = TRUE;
        b->resId = resId;
        b->size = in->size;
        out->res_id = resId;
        info = sizeof(XPNPT_SCANOUT_BLOB_CREATE_OUT);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_SET_SCANOUT_BLOB: {
        XPNPT_SET_SCANOUT_BLOB_IN *in = (XPNPT_SET_SCANOUT_BLOB_IN *)buf;
        BLOB_ENTRY *b;
        ULONG *d;
        if (inLen < sizeof(XPNPT_SET_SCANOUT_BLOB_IN)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        b = FindSessionBlob(session, in->res_id);
        if (!b || b->alignedSize || !session->ctxId || in->scanout_id ||
            in->x || in->y || in->width < 16 || in->height < 16 ||
            in->width > MAXULONG / 4UL || in->stride < in->width * 4UL ||
            in->offset > b->size || in->height > (b->size - in->offset) / in->stride ||
            (in->format != 1 && in->format != 2)) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        if ((dev->scanoutOwner && dev->scanoutOwner != session) ||
            (!dev->scanoutDetach &&
             (dev->userContextCount != 1 || dev->kernelContextCount != 0))) {
            status = STATUS_DEVICE_BUSY;
            break;
        }
        d = dev->queue->request.data;
        RtlZeroMemory(d, 72);
        d[0] = in->x;
        d[1] = in->y;
        d[2] = in->width;
        d[3] = in->height;
        d[4] = in->scanout_id;
        d[5] = in->res_id;
        d[6] = in->width;
        d[7] = in->height;
        d[8] = in->format;
        d[9] = 0;
        d[10] = in->stride;
        d[14] = in->offset;
        if (!SendCmd(dev, CMD_SET_SCANOUT_BLOB, 0, 96, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        dev->scanoutOwner = session;
        dev->scanoutResId = in->res_id;
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_XPNPT_FLUSH_SCANOUT: {
        XPNPT_FLUSH_SCANOUT_IN *in = (XPNPT_FLUSH_SCANOUT_IN *)buf;
        ULONG *d;
        if (inLen < sizeof(XPNPT_FLUSH_SCANOUT_IN)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (dev->scanoutOwner != session || dev->scanoutResId != in->res_id ||
            !in->width || !in->height) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        d = dev->queue->request.data;
        RtlZeroMemory(d, 24);
        d[0] = in->x;
        d[1] = in->y;
        d[2] = in->width;
        d[3] = in->height;
        d[4] = in->res_id;
        d[5] = 0;
        if (!SendCmd(dev, CMD_RES_FLUSH, 0, 48, RESP_OK, 24)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        status = STATUS_SUCCESS;
        break;
    }
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

done:
    KeReleaseMutex(&dev->lock, FALSE);
    KeReleaseMutex(&userEndpointLock, FALSE);
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS Power(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    NTSTATUS status;
    if (*isCtrl) {
        PoStartNextPowerIrp(irp);
        return FinishCursorRequest(irp, STATUS_INVALID_DEVICE_REQUEST);
    }
    dev = device->DeviceExtension;
    status = IoAcquireRemoveLock(&dev->removeLock, irp);
    PoStartNextPowerIrp(irp);
    if (!NT_SUCCESS(status)) return FinishCursorRequest(irp, status);
    IoCopyCurrentIrpStackLocationToNext(irp);
    IoSetCompletionRoutine(irp, ReleaseForwardedIrp, dev, TRUE, TRUE, TRUE);
    return PoCallDriver(dev->lower, irp);
}

static VOID StopHardware(DEVICE *dev, BOOLEAN surprise)
{
    DisconnectCursor(dev);
    KeWaitForSingleObject(&userEndpointLock, Executive, KernelMode, FALSE, NULL);
    KeWaitForSingleObject(&dev->lock, Executive, KernelMode, FALSE, NULL);
    if (surprise) {
        /* Bus reports device gone: do not issue host commands or touch MMIO
         * after surprise removal. Existing pinned-DMA fail-safe is preserved. */
        dev->queueDead = TRUE;
        dev->common = NULL;
    }
    TeardownHardwareLocked(dev);
    KeReleaseMutex(&dev->lock, FALSE);
    KeReleaseMutex(&userEndpointLock, FALSE);
}

static NTSTATUS Pnp(PDEVICE_OBJECT device, PIRP irp)
{
    BOOLEAN *isCtrl = (BOOLEAN *)device->DeviceExtension;
    DEVICE *dev;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status;

    if (*isCtrl) return FinishCursorRequest(irp, STATUS_INVALID_DEVICE_REQUEST);
    dev = device->DeviceExtension;
    status = IoAcquireRemoveLock(&dev->removeLock, irp);
    if (!NT_SUCCESS(status)) return FinishCursorRequest(irp, status);

    switch (stack->MinorFunction) {
    case IRP_MN_START_DEVICE:
        IoCopyCurrentIrpStackLocationToNext(irp);
        status = WaitLower(dev, irp);
        if (NT_SUCCESS(status)) {
            /* Never block vagvbe.sys 2D display startup if Neptune transport init fails. */
            (VOID)StartHardware(dev, stack);
        }
        IoReleaseRemoveLock(&dev->removeLock, irp);
        return FinishCursorRequest(irp, status);
    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        irp->IoStatus.Status = STATUS_SUCCESS;
        return ForwardLocked(dev, irp);
    case IRP_MN_STOP_DEVICE:
        StopHardware(dev, FALSE);
        irp->IoStatus.Status = STATUS_SUCCESS;
        return ForwardLocked(dev, irp);
    case IRP_MN_SURPRISE_REMOVAL:
        StopHardware(dev, TRUE);
        irp->IoStatus.Status = STATUS_SUCCESS;
        return ForwardLocked(dev, irp);
    case IRP_MN_REMOVE_DEVICE:
        StopHardware(dev, FALSE);
        irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(irp);
        status = IoCallDriver(dev->lower, irp);
        /* No completion routine for this remove IRP. Drain outstanding
         * forwarded completions before detaching and freeing the filter. */
        IoReleaseRemoveLockAndWait(&dev->removeLock, irp);
        IoDetachDevice(dev->lower);
        IoDeleteDevice(device);
        return status;
    default:
        return ForwardLocked(dev, irp);
    }
}

static NTSTATUS AddDevice(PDRIVER_OBJECT driver, PDEVICE_OBJECT pdo)
{
    PDEVICE_OBJECT device;
    DEVICE *dev;
    NTSTATUS status;

    /* Unnamed WDM lower filter DO sitting between pci.sys PDO and vagvbe.sys FDO. */
    status = IoCreateDevice(driver, sizeof(DEVICE), NULL,
        FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &device);
    if (!NT_SUCCESS(status)) return status;

    dev = device->DeviceExtension;
    RtlZeroMemory(dev, sizeof(*dev));
    InitializeListHead(&dev->sessions);
    IoInitializeRemoveLock(&dev->removeLock, 'rNpX', 0, 0);
    KeInitializeMutex(&dev->lock, 0);
    KeInitializeMutex(&dev->cursorLock, 0);
    dev->isControl = FALSE;
    dev->self = device;
    dev->pdo = pdo;
    dev->driverObject = driver;
    dev->lower = IoAttachDeviceToDeviceStack(device, pdo);
    if (!dev->lower) {
        IoDeleteDevice(device);
        return STATUS_NO_SUCH_DEVICE;
    }
    device->Flags |= (dev->lower->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE));
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID Unload(PDRIVER_OBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    if (nptKernelEndpoint) IoDeleteDevice(nptKernelEndpoint);
    if (cursorEndpoint) IoDeleteDevice(cursorEndpoint);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    ULONG i;
    UNICODE_STRING name;
    UNREFERENCED_PARAMETER(path);
    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i)
        driver->MajorFunction[i] = DispatchPassThrough;
    driver->MajorFunction[IRP_MJ_CREATE] = HandleCreate;
    driver->MajorFunction[IRP_MJ_CLEANUP] = HandleCleanup;
    driver->MajorFunction[IRP_MJ_CLOSE] = HandleClose;
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = HandleDeviceControl;
    driver->MajorFunction[IRP_MJ_PNP] = Pnp;
    driver->MajorFunction[IRP_MJ_POWER] = Power;
    driver->DriverExtension->AddDevice = AddDevice;
    driver->DriverUnload = Unload;
    KeInitializeMutex(&userEndpointLock, 0);
    KeInitializeMutex(&cursorEndpointLock, 0);
    KeInitializeMutex(&nptKernelEndpointLock, 0);
    RtlInitUnicodeString(&name, VAG_CURSOR_DEVICE);
    if (NT_SUCCESS(CreateNamedEndpoint(driver, sizeof(BOOLEAN), &name, FALSE,
                                       &XpnptCursorAclGuid, &cursorEndpoint))) {
        *(BOOLEAN *)cursorEndpoint->DeviceExtension = TRUE;
        cursorEndpoint->Flags |= DO_BUFFERED_IO;
        cursorEndpoint->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    RtlInitUnicodeString(&name, VAG_NPT_DEVICE);
    if (NT_SUCCESS(CreateNamedEndpoint(driver, sizeof(BOOLEAN), &name, FALSE,
                                       &XpnptKernelAclGuid, &nptKernelEndpoint))) {
        *(BOOLEAN *)nptKernelEndpoint->DeviceExtension = TRUE;
        nptKernelEndpoint->Flags |= DO_BUFFERED_IO;
        nptKernelEndpoint->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    return STATUS_SUCCESS;
}
