/* SPDX-License-Identifier: MIT
 * Zero-CRT, zero-float kernel-mode Neptune v2 ring client & D3D11 encoder
 * for vagdisp.dll (win32k.sys). Strict C89, WDK 7.1 compatible.
 */
#include <windows.h>
#include <winddi.h>
#include <ntddvdeo.h>
#include "vagkernelnpt.h"
#include "vagnptring.h"
#include "vagshaders.h"


/* Wait loop limit (avoid hanging win32k if host dies; DXMT first init takes ~0.5s) */
#define VAG_RING_MAX_WAIT_LOOPS 150000000UL
#define VAG_RING_NOTIFY_EVERY   64UL

VAG_PERF g_perf;
VAG_PERF2 g_perf2;
VAG_WAIT_STATS g_waits[VAG_WAIT_COUNT];
VAG_CACHE_STATS g_cacheStats;
#ifdef VAG_XP_LAB_ESCAPES
ULONG g_optFlags = VAG_OPT_DEFAULT;
BOOL g_timeTransfers = FALSE;
#endif

VOID VagNptRecordWait(ULONG tag, LONGLONG start)
{
    VAG_WAIT_STATS *w;
    if (tag >= VAG_WAIT_COUNT) return;
    w = &g_waits[tag];
    if (g_timeTransfers && start != 0) {
        LONGLONG end;
        EngQueryPerformanceCounter(&end);
        if (end > start) w->ticks += (ULONGLONG)(end - start);
    }
    ++w->count;
}

VOID VagPerfFirstFail(ULONG code, ULONG arg, ULONG ringStatus)
{
    if (!g_perf.firstFailCode) {
        g_perf.firstFailCode = code;
        g_perf.firstFailArg = arg;
        g_perf.firstFailRingStatus = ringStatus;
        g_perf.firstFailAtDraw = g_perf.cachedDraw + g_perf.cachedIndexed +
                                 g_perf.streamDraw + g_perf.swvpDraw;
        g_perf.firstFailAtFlip = g_perf.flipSameRt + g_perf.flipDiffRt;
    }
}

static VOID RingZero(PVOID dst, ULONG len)
{
    if (!len) return;
    __asm {
        mov edi, dst
        xor eax, eax
        mov ecx, len
        cld
        mov edx, ecx
        shr ecx, 2
        rep stosd
        mov ecx, edx
        and ecx, 3
        rep stosb
    }
}

static VOID RingCopy(PVOID dst, const VOID *src, ULONG len)
{
    if (!len) return;
    if (len <= 64UL) {
        UCHAR *d = (UCHAR *)dst;
        const UCHAR *s = (const UCHAR *)src;
        while (len >= 4UL) {
            *(ULONG *)d = *(const ULONG *)s;
            d += 4;
            s += 4;
            len -= 4UL;
        }
        while (len--) *d++ = *s++;
        return;
    }
    __asm {
        mov edi, dst
        mov esi, src
        mov ecx, len
        cld
        mov eax, ecx
        shr ecx, 2
        rep movsd
        mov ecx, eax
        and ecx, 3
        rep movsb
    }
}

static VOID RingCopyDwordsOrBytes(PUCHAR dst, const UCHAR *src, ULONG bytes)
{
    RingCopy(dst, src, bytes);
}

static VOID RingBarrier(VOID)
{
    __asm {
        lock or dword ptr [esp], 0
    }
}

static VOID RingYield(VOID)
{
    __asm {
        pause
    }
}

/* ---- Zero-float IEEE-754 bit encoders ---- */

ULONG VagByteToFloatBits(ULONG b)
{
    ULONG k, e, num, mant;
    if (b == 0) return 0x00000000UL;
    if (b >= 255UL) return 0x3F800000UL;
    k = 0;
    while ((b >> (k + 1)) != 0) ++k;
    e = k + 127UL - 8UL;
    num = (b << (8UL - k)) - 255UL;
    mant = ((num << 23) + 127UL) / 255UL;
    return (e << 23) | (mant & 0x007FFFFFUL);
}

ULONG VagUIntToFloatBits(ULONG v)
{
    ULONG k, e;
    if (v == 0) return 0;
    k = 0;
    while ((v >> (k + 1)) != 0) ++k;
    e = k + 127UL;
    if (k <= 23UL) return (e << 23) | ((v << (23UL - k)) & 0x007FFFFFUL);
    return (e << 23) | ((v >> (k - 23UL)) & 0x007FFFFFUL);
}

/* ---- Little-endian byte writer (fixed 256B stack buffer) ---- */

typedef struct _VAG_NPT_WRITER {
    UCHAR *buf;
    ULONG  cap;
    ULONG  pos;
    BOOL   oom;
} VAG_NPT_WRITER;

static __inline VOID WBytes(VAG_NPT_WRITER *w, const VOID *src, ULONG len)
{
    if (w->oom) return;
    if (w->pos + len > w->cap) {
        w->oom = TRUE;
        return;
    }
    RingCopy(w->buf + w->pos, src, len);
    w->pos += len;
}

static __inline VOID WU32(VAG_NPT_WRITER *w, ULONG v)
{
    if (w->oom || w->pos + 4UL > w->cap) {
        w->oom = TRUE;
        return;
    }
    *(ULONG *)(w->buf + w->pos) = v;
    w->pos += 4UL;
}

static __inline VOID WU64(VAG_NPT_WRITER *w, ULONGLONG v)
{
    if (w->oom || w->pos + 8UL > w->cap) {
        w->oom = TRUE;
        return;
    }
    *(ULONG *)(w->buf + w->pos) = ((const ULONG *)&v)[0];
    *(ULONG *)(w->buf + w->pos + 4UL) = ((const ULONG *)&v)[1];
    w->pos += 8UL;
}

static __inline VOID WPtr(VAG_NPT_WRITER *w, int nonNull)
{
    if (w->oom || w->pos + 8UL > w->cap) {
        w->oom = TRUE;
        return;
    }
    *(ULONG *)(w->buf + w->pos) = nonNull ? 1UL : 0UL;
    *(ULONG *)(w->buf + w->pos + 4UL) = 0UL;
    w->pos += 8UL;
}

static __inline VOID WCount(VAG_NPT_WRITER *w, ULONG n)
{
    if (w->oom || w->pos + 8UL > w->cap) {
        w->oom = TRUE;
        return;
    }
    *(ULONG *)(w->buf + w->pos) = n;
    *(ULONG *)(w->buf + w->pos + 4UL) = 0UL;
    w->pos += 8UL;
}

static VOID WBlob(VAG_NPT_WRITER *w, const VOID *src, ULONG len)
{
    static const UCHAR zeros[4] = { 0, 0, 0, 0 };
    ULONG padded = (len + 3UL) & ~3UL;
    WBytes(w, src, len);
    if (padded > len) WBytes(w, zeros, padded - len);
}

static __inline VOID WriteU32LE(UCHAR *p, ULONG v)
{
    *(ULONG *)p = v;
}

static __inline VOID WInit(VAG_NPT_WRITER *w, UCHAR *buf, ULONG cap,
                           ULONG cmdType, ULONG cmdFlags, ULONGLONG objectId)
{
    w->buf = buf;
    w->cap = cap;
    w->pos = 0;
    w->oom = (buf == NULL || cap < 24UL);
    if (w->oom) return;
    *(ULONG *)(buf + 0) = cmdType;
    *(ULONG *)(buf + 4) = cmdFlags;
    *(ULONG *)(buf + 8) = ((const ULONG *)&objectId)[0];
    *(ULONG *)(buf + 12) = ((const ULONG *)&objectId)[1];
    *(ULONG *)(buf + 16) = 0UL; /* cmd_size patched in WFinish */
    *(ULONG *)(buf + 20) = 0UL; /* reserved */
    w->pos = 24UL;
}

static __inline VOID WFinish(VAG_NPT_WRITER *w)
{
    if (w->oom || !w->buf || w->pos < 24UL) return;
    *(ULONG *)(w->buf + 16) = w->pos;
}

static __inline ULONG ReadU32LE(const UCHAR *p)
{
    return *(const ULONG *)p;
}

/* ---- Miniport IOCTL wrappers ---- */

BOOL VagNptRingBlobCreate(HANDLE mp, ULONG ctxId, ULONG size, ULONG *outResId, PUCHAR *outKva)
{
    VAG_NPT_REQ req;
    DWORD ret = 0;
    if (!mp || !ctxId || !size || !outResId || !outKva) return FALSE;
    RingZero(&req, sizeof(req));
    req.op = VAG_NPT_OP_KBLOB_CREATE;
    req.ctxId = ctxId;
    req.size = size;
    if (EngDeviceIoControl(mp, VAG_NPT_VIDEO_IOCTL,
                           &req, sizeof(req), &req, sizeof(req), &ret) != 0) {
        return FALSE;
    }
    if (!req.resId || !req.kvaLo || req.kvaHi != 0) return FALSE;
    *outResId = req.resId;
    *outKva = (PUCHAR)(ULONG_PTR)req.kvaLo;
    return TRUE;
}

BOOL VagNptRingBlobDestroy(HANDLE mp, ULONG resId)
{
    VAG_NPT_REQ req;
    DWORD ret = 0;
    if (!mp || !resId) return FALSE;
    RingZero(&req, sizeof(req));
    req.op = VAG_NPT_OP_KBLOB_DESTROY;
    req.resId = resId;
    return EngDeviceIoControl(mp, VAG_NPT_VIDEO_IOCTL,
                              &req, sizeof(req), &req, sizeof(req), &ret) == 0;
}

BOOL VagNptRingSubmitCtl(HANDLE mp, ULONG ctxId, const UCHAR *data, ULONG len)
{
    VAG_NPT_SUBMIT_RING req;
    DWORD ret = 0;
    ULONG total;
    if (!mp || !ctxId || !data || len < 4UL || len > VAG_NPT_RING_CTL_MAX || (len & 3UL) != 0)
        return FALSE;
    RingZero(&req, 16UL);
    req.op = VAG_NPT_OP_SUBMIT_3D;
    req.ctxId = ctxId;
    req.bytes = len;
    RingCopy(req.data, data, len);
    total = 16UL + len;
    return EngDeviceIoControl(mp, VAG_NPT_VIDEO_IOCTL,
                              &req, total, &req, total, &ret) == 0;
}

/* ---- Ring transport ---- */

static BOOL RingNotify(VAG_NPT_RING *r)
{
    UCHAR buf[32];
    VAG_NPT_WRITER w;
    LONGLONG start = 0;
    BOOL ok;
    WInit(&w, buf, sizeof(buf), VAG_NPT_CMD_RING_NOTIFY, 0, 0);
    WU64(&w, (ULONGLONG)VAG_NPT_RING_ID);
    WFinish(&w);
    if (w.oom) return FALSE;
    if (g_timeTransfers) EngQueryPerformanceCounter(&start);
    ok = VagNptRingSubmitCtl(r->miniport, r->ctxId, buf, w.pos);
    VagNptRecordWait(VAG_WAIT_NOTIFY, start);
    return ok;
}

static BOOL RingPublishAndWake(VAG_NPT_RING *r)
{
    if (r->curTail == r->lastPubTail) {
        if (*r->status & VAG_NPT_RING_STATUS_IDLE_BIT) {
            ++g_cacheStats.pubNotify;
            return RingNotify(r);
        }
        return TRUE;
    }
    RingBarrier();
    *r->tail = r->curTail;
    r->lastPubTail = r->curTail;
    RingBarrier();
    if (*r->status & VAG_NPT_RING_STATUS_IDLE_BIT) {
        ++g_cacheStats.pubNotify;
        return RingNotify(r);
    }
    ++g_cacheStats.pubCount;
    ++g_waits[VAG_WAIT_PUBLISH_ONLY].count;
    return TRUE;
}

BOOL VagNptRingPublish(VAG_NPT_RING *r)
{
    if (!r || !r->open) return FALSE;
    return RingPublishAndWake(r);
}

static BOOL RingWaitSpace(VAG_NPT_RING *r, ULONG needed)
{
    ULONG spins = 0;
    LONGLONG start = 0;
    if (g_timeTransfers) EngQueryPerformanceCounter(&start);
    if (!RingPublishAndWake(r)) {
        VagNptRecordWait(VAG_WAIT_SPACE, start);
        return FALSE;
    }
    for (;;) {
        ULONG head = *r->head;
        ULONG st = *r->status;
        if (r->curTail + needed - head <= VAG_NPT_RING_BUF_SIZE) {
            g_perf2.waitSpaceLoopsK += (spins >> 10);
            VagNptRecordWait(VAG_WAIT_SPACE, start);
            return TRUE;
        }
        if (st & VAG_NPT_RING_STATUS_FATAL_BIT) {
            g_perf2.waitSpaceLoopsK += (spins >> 10);
            VagPerfFirstFail(0x204UL, 0xBADFUL, st);
            VagNptRecordWait(VAG_WAIT_SPACE, start);
            return FALSE;
        }
        if (spins >= VAG_RING_MAX_WAIT_LOOPS) {
            ++g_perf2.waitSpaceTimeout;
            g_perf2.waitSpaceLoopsK += (spins >> 10);
            VagPerfFirstFail(0x204UL, VAG_RING_MAX_WAIT_LOOPS, st);
            VagNptRecordWait(VAG_WAIT_SPACE, start);
            return FALSE;
        }
        if (((st & VAG_NPT_RING_STATUS_IDLE_BIT) &&
             (spins == VAG_RING_NOTIFY_EVERY ||
              (spins > VAG_RING_NOTIFY_EVERY && (spins & 0xFFFFUL) == 0))) ||
            (spins > 0 && (spins & 0x3FFFFUL) == 0)) {
            if (!RingNotify(r)) {
                VagNptRecordWait(VAG_WAIT_SPACE, start);
                return FALSE;
            }
        }
        RingYield();
        ++spins;
        ++r->ringWaitLoops;
    }
}

static BOOL RingReserve(VAG_NPT_RING *r, ULONG needed)
{
    if (needed > VAG_NPT_RING_BUF_SIZE) return FALSE;
    if (r->curTail + needed - *r->head <= VAG_NPT_RING_BUF_SIZE) return TRUE;
    if (*r->status & VAG_NPT_RING_STATUS_FATAL_BIT) return FALSE;
    return RingWaitSpace(r, needed);
}

static BOOL RingWrite(VAG_NPT_RING *r, const VOID *data, ULONG len)
{
    const UCHAR *src = (const UCHAR *)data;
    ULONG off, first;
    if (len > VAG_NPT_RING_BUF_SIZE) return FALSE;
    if (r->curTail + len - *r->head > VAG_NPT_RING_BUF_SIZE) {
        if (!RingReserve(r, len)) return FALSE;
    }
    off = r->curTail & VAG_NPT_RING_BUF_MASK;
    if (off + len <= VAG_NPT_RING_BUF_SIZE) {
        RingCopy(r->ringBuf + off, src, len);
    } else {
        first = VAG_NPT_RING_BUF_SIZE - off;
        RingCopy(r->ringBuf + off, src, first);
        RingCopy(r->ringBuf, src + first, len - first);
    }
    r->curTail += len;
    return TRUE;
}

static BOOL VagNptRingFlushWaitEx(VAG_NPT_RING *r, ULONG maxLoops, BOOL teardown)
{
    ULONG target;
    ULONG spins = 0;
    if (!r || !r->open) return FALSE;
    if (!maxLoops) maxLoops = VAG_RING_MAX_WAIT_LOOPS;
    target = r->curTail;
    if (!RingPublishAndWake(r)) return FALSE;
    for (;;) {
        ULONG head = *r->head;
        ULONG st = *r->status;
        if ((ULONG)(head - target) < 0x80000000UL) {
            RingBarrier();
            ++g_perf.ringWaitOk;
            g_perf.ringWaitLoopsK += (spins >> 10);
            return TRUE;
        }
        if (st & VAG_NPT_RING_STATUS_FATAL_BIT) {
            if (!teardown) VagPerfFirstFail(0x203UL, 0xBADFUL, st);
            return FALSE;
        }
        if (spins >= maxLoops) {
            if (teardown) {
                ++g_perf2.teardownTimeout;
            } else {
                ++g_perf.flushWaitTimeout;
                ++g_perf2.flushWaitTimeout;
                VagPerfFirstFail(0x203UL, maxLoops, st);
            }
            g_perf.ringWaitLoopsK += (spins >> 10);
            return FALSE;
        }
        if ((st & VAG_NPT_RING_STATUS_IDLE_BIT) && (spins & 0x3FFFUL) == 0 && spins > 0) {
            if (!RingNotify(r)) return FALSE;
        }
        RingYield();
        ++spins;
        ++r->ringWaitLoops;
    }
}

BOOL VagNptRingFlushWait(VAG_NPT_RING *r, ULONG maxLoops)
{
    return VagNptRingFlushWaitEx(r, maxLoops, FALSE);
}

static BOOL RingSync(VAG_NPT_RING *r, const UCHAR *cmd, ULONG cmdLen,
                     UCHAR *reply, ULONG replyLen)
{
    UCHAR setBuf[40];
    VAG_NPT_WRITER w;
    ULONG expectedType, repType, repRet;

    if (!r || !r->open) return FALSE;
    if (replyLen > VAG_NPT_RING_REPLY_SIZE || replyLen < 8UL) return FALSE;
    if (40UL + cmdLen > VAG_NPT_RING_BUF_SIZE) return FALSE;
    if (!RingReserve(r, 40UL + cmdLen)) return FALSE;

    RingZero(r->replyBuf, replyLen);
    RingBarrier();

    WInit(&w, setBuf, sizeof(setBuf), VAG_NPT_CMD_SET_REPLY_STREAM, 0, 0);
    WU32(&w, r->ringResId);
    WU32(&w, VAG_NPT_RING_REPLY_OFF);
    WU32(&w, replyLen);
    WU32(&w, 0UL);
    WFinish(&w);
    if (w.oom || w.pos != 40UL) return FALSE;

    if (!RingWrite(r, setBuf, 40UL)) return FALSE;
    if (!RingWrite(r, cmd, cmdLen)) return FALSE;
    {
        LONGLONG syncStart = 0;
        ULONG tag = r->curSyncTag;
        r->curSyncTag = VAG_WAIT_OTHER;
        if (g_timeTransfers) EngQueryPerformanceCounter(&syncStart);
        if (!VagNptRingFlushWait(r, VAG_RING_MAX_WAIT_LOOPS)) {
            VagNptRecordWait(tag, syncStart);
            return FALSE;
        }
        VagNptRecordWait(tag, syncStart);
    }

    RingCopy(reply, r->replyBuf, replyLen);
    expectedType = ReadU32LE(cmd);
    repType = ReadU32LE(reply);
    repRet = ReadU32LE(reply + 4);
    if (repType != expectedType) {
        VagPerfFirstFail(0x205UL, (expectedType & 0xFFFFUL) | ((repType & 0xFFFFUL) << 16),
                         r->status ? *r->status : 0UL);
        return FALSE;
    }
    if ((LONG)repRet < 0) {
        VagPerfFirstFail(0x206UL, repRet, r->status ? *r->status : 0UL);
        return FALSE;
    }
    return TRUE;
}

static BOOL RingSyncHr(VAG_NPT_RING *r, VAG_NPT_WRITER *w)
{
    UCHAR rep[8];
    if (w->oom) return FALSE;
    WFinish(w);
    return RingSync(r, w->buf, w->pos, rep, sizeof(rep));
}

static BOOL RingAsync(VAG_NPT_RING *r, VAG_NPT_WRITER *w)
{
    if (!r || !r->open || w->oom) return FALSE;
    WFinish(w);
    if (!RingReserve(r, w->pos)) return FALSE;
    if (!RingWrite(r, w->buf, w->pos)) return FALSE;
    return TRUE;
}

static ULONGLONG AllocObjId(VAG_NPT_RING *r)
{
    ULONGLONG id = r->nextObjId;
    r->nextObjId = id + 1;
    return id;
}

/* ---- Ring lifecycle ---- */

BOOL VagNptRingOpen(VAG_NPT_RING *r, HANDLE mp, ULONG ctxId, ULONG readBytes)
{
    UCHAR crBuf[88];
    VAG_NPT_WRITER w;
    ULONG rawWa;

    if (!r || !mp || !ctxId || !readBytes || readBytes > VAG_NPT_MAX_BLOB_BYTES)
        return FALSE;

    r->miniport = mp;
    r->ctxId = ctxId;
    r->ringSize = VAG_NPT_RING_BLOB_SIZE;
    r->readSize = readBytes;

    if (!VagNptRingBlobCreate(mp, ctxId, VAG_NPT_RING_BLOB_SIZE,
                              &r->ringResId, &r->ringKva)) {
        VagNptRingClose(r);
        return FALSE;
    }
    if (!VagNptRingBlobCreate(mp, ctxId, readBytes,
                              &r->readResId, &r->readKva)) {
        VagNptRingClose(r);
        return FALSE;
    }

    r->head     = (volatile ULONG *)(r->ringKva + VAG_NPT_RING_HEAD_OFF);
    r->tail     = (volatile ULONG *)(r->ringKva + VAG_NPT_RING_TAIL_OFF);
    r->status   = (volatile ULONG *)(r->ringKva + VAG_NPT_RING_STATUS_OFF);
    r->ringBuf  = r->ringKva + VAG_NPT_RING_BUF_OFF;
    r->replyBuf = r->ringKva + VAG_NPT_RING_REPLY_OFF;
    r->curTail  = 0;
    r->lastPubTail = 0;

    *r->head = 0;
    *r->tail = 0;
    *r->status = 0;
    *(volatile ULONG *)(r->ringKva + VAG_NPT_RING_WA_OFF) = 0;
    RingBarrier();

    WInit(&w, crBuf, sizeof(crBuf), VAG_NPT_CMD_RING_CREATE, 0, 0);
    WU64(&w, (ULONGLONG)VAG_NPT_RING_ID);
    WU32(&w, r->ringResId);
    WU32(&w, VAG_NPT_RING_HEAD_OFF);
    WU32(&w, VAG_NPT_RING_TAIL_OFF);
    WU32(&w, VAG_NPT_RING_STATUS_OFF);
    WU32(&w, VAG_NPT_RING_BUF_OFF);
    WU32(&w, VAG_NPT_RING_BUF_SIZE);
    WU32(&w, VAG_NPT_RING_EXTRA_OFF);
    WU32(&w, VAG_NPT_RING_EXTRA_SIZE);
    WU64(&w, 50000000UL); /* idle_timeout */
    WU32(&w, 0UL);        /* monitor_report_period_us */
    WU32(&w, 0UL);        /* priority_valid */
    WU32(&w, 0UL);        /* priority */
    WU32(&w, VAG_NPT_RING_WA_OFF);
    WFinish(&w);
    if (w.oom || w.pos != 88UL ||
        !VagNptRingSubmitCtl(mp, ctxId, crBuf, w.pos)) {
        VagNptRingClose(r);
        return FALSE;
    }

    RingBarrier();
    rawWa = *(volatile ULONG *)(r->ringKva + VAG_NPT_RING_WA_OFF);
    r->workaroundFlags = (rawWa & VAG_NPT_WA_FLAGS_PRESENT)
        ? (rawWa & ~VAG_NPT_WA_FLAGS_PRESENT) : 0UL;

    r->open = TRUE;
    r->devId = 1;
    r->ctxObjId = 2;
    r->nextObjId = 3;
    return TRUE;
}

static VOID RingResetBoundState(VAG_NPT_RING *r);

VOID VagNptRingClose(VAG_NPT_RING *r)
{
    if (!r) return;
    ++g_perf.ringCloseCount;
    g_perf.lastCloseReason = g_perf.firstFailCode;
    if (r->open && r->miniport && r->ctxId) {
        UCHAR drBuf[32];
        VAG_NPT_WRITER w;
        ULONG i;
        if (!r->rtIsCubeView) {
            if (r->rtvId)    VagNptCmdRelease(r, r->rtvId);
            if (r->rtSrvId)  VagNptCmdRelease(r, r->rtSrvId);
            if (r->rtTexId)  VagNptCmdRelease(r, r->rtTexId);
        }
        if (r->stgTexId) VagNptCmdRelease(r, r->stgTexId);
        for (i = 0; i < VAG_NPT_RT_POOL; ++i) {
            if (!r->rtPool[i].rtIsCubeView) {
                if (r->rtPool[i].rtvId)    VagNptCmdRelease(r, r->rtPool[i].rtvId);
                if (r->rtPool[i].rtSrvId)  VagNptCmdRelease(r, r->rtPool[i].rtSrvId);
                if (r->rtPool[i].rtTexId)  VagNptCmdRelease(r, r->rtPool[i].rtTexId);
            }
            if (r->rtPool[i].stgTexId) VagNptCmdRelease(r, r->rtPool[i].stgTexId);
        }
        if (r->vbId)     VagNptCmdRelease(r, r->vbId);
        if (r->vsId)     VagNptCmdRelease(r, r->vsId);
        if (r->psId)     VagNptCmdRelease(r, r->psId);
        if (r->ilId)     VagNptCmdRelease(r, r->ilId);
        if (r->rsId)     VagNptCmdRelease(r, r->rsId);
        for (i = 0; i < VAG_NPT_BLEND_CACHE; ++i) {
            if (r->blendId[i]) VagNptCmdRelease(r, r->blendId[i]);
            r->blendId[i] = 0;
        }
        for (i = 0; i < 4UL; ++i) {
            if (r->rsStateId[i]) VagNptCmdRelease(r, r->rsStateId[i]);
            r->rsStateId[i] = 0;
        }
        for (i = 0; i < 24UL; ++i) {
            if (r->psVarId[i]) VagNptCmdRelease(r, r->psVarId[i]);
            r->psVarId[i] = 0;
        }
        if (r->psCbId) { VagNptCmdRelease(r, r->psCbId); r->psCbId = 0; }
        for (i = 0; i < VAG_NPT_TEX_CACHE; ++i) {
            if (r->texCache[i].srvId) VagNptCmdRelease(r, r->texCache[i].srvId);
            if (r->texCache[i].texId) VagNptCmdRelease(r, r->texCache[i].texId);
            r->texCache[i].srvId = 0;
            r->texCache[i].texId = 0;
        }
        for (i = 0; i < VAG_NPT_BUF_CACHE; ++i) {
            if (r->bufCache[i].bufId) VagNptCmdRelease(r, r->bufCache[i].bufId);
            r->bufCache[i].bufId = 0;
        }
        for (i = 0; i < VAG_NPT_DS_CACHE; ++i) {
            if (r->dsCache[i].dsvId) VagNptCmdRelease(r, r->dsCache[i].dsvId);
            if (r->dsCache[i].texId) VagNptCmdRelease(r, r->dsCache[i].texId);
            r->dsCache[i].dsvId = 0;
            r->dsCache[i].texId = 0;
        }
        for (i = 0; i < VAG_NPT_DS_STATE_CACHE; ++i) {
            if (r->dsStateId[i]) VagNptCmdRelease(r, r->dsStateId[i]);
            r->dsStateId[i] = 0;
        }
        for (i = 0; i < 16UL; ++i) {
            if (r->sampId[i]) VagNptCmdRelease(r, r->sampId[i]);
            r->sampId[i] = 0;
        }
        if (r->syncDstId) { VagNptCmdRelease(r, r->syncDstId); r->syncDstId = 0; }
        if (r->syncSrcId) { VagNptCmdRelease(r, r->syncSrcId); r->syncSrcId = 0; }
        if (r->stretchVbId) { VagNptCmdRelease(r, r->stretchVbId); r->stretchVbId = 0; }
        if (r->stretchSampId) { VagNptCmdRelease(r, r->stretchSampId); r->stretchSampId = 0; }
        r->stretchLastValid = FALSE;
        for (i = 0; i < VAG_FLIP_SLOTS; ++i) {
            if (r->flipSlots[i].stgTexId) {
                VagNptCmdRelease(r, r->flipSlots[i].stgTexId);
                r->flipSlots[i].stgTexId = 0;
            }
            r->flipSlots[i].inFlight = FALSE;
        }
        if (r->devReady) {
            VagNptCmdRelease(r, r->ctxObjId);
            VagNptCmdRelease(r, r->devId);
        }
        (VOID)VagNptRingFlushWaitEx(r, r->devReady ? 10000000UL : 500000UL, TRUE);

        WInit(&w, drBuf, sizeof(drBuf), VAG_NPT_CMD_RING_DESTROY, 0, 0);
        WU64(&w, (ULONGLONG)VAG_NPT_RING_ID);
        WFinish(&w);
        if (!w.oom) {
            (VOID)VagNptRingSubmitCtl(r->miniport, r->ctxId, drBuf, w.pos);
        }
    }
    if (r->readResId && r->miniport) {
        (VOID)VagNptRingBlobDestroy(r->miniport, r->readResId);
    }
    {
        ULONG fi;
        for (fi = 0; fi < VAG_FLIP_SLOTS; ++fi) {
            if (r->flipSlots[fi].readResId && r->miniport) {
                (VOID)VagNptRingBlobDestroy(r->miniport, r->flipSlots[fi].readResId);
            }
            RingZero(&r->flipSlots[fi], sizeof(r->flipSlots[fi]));
        }
        r->flipSlotNext = 0;
    }
    if (r->ringResId && r->miniport) {
        (VOID)VagNptRingBlobDestroy(r->miniport, r->ringResId);
    }
    r->open = FALSE;
    r->devReady = FALSE;
    r->ringResId = 0;
    r->ringSize = 0;
    r->ringKva = NULL;
    r->head = NULL;
    r->tail = NULL;
    r->status = NULL;
    r->ringBuf = NULL;
    r->replyBuf = NULL;
    r->curTail = 0;
    r->lastPubTail = 0;
    r->readResId = 0;
    r->readSize = 0;
    r->readKva = NULL;
    r->rtHandle = 0;
    r->rtGen = 0;
    r->rtW = 0;
    r->rtH = 0;
    r->rtBpp = 0;
    r->rtDxgiFmt = 0;
    r->rtTexId = 0;
    r->rtvId = 0;
    r->rtSrvId = 0;
    r->stgTexId = 0;
    r->rtLastUse = 0;
    r->rtUseSeq = 0;
    r->stretchVbId = 0;
    r->stretchSampId = 0;
    r->stretchLastValid = FALSE;
    RingZero(r->rtPool, sizeof(r->rtPool));
    RingZero(r->blendKey, sizeof(r->blendKey));
    RingZero(r->blendKey1, sizeof(r->blendKey1));
    r->pipelineReady = FALSE;
    r->rtValid = FALSE;
    r->rtDirty = FALSE;
    r->rtFpVidMem = 0;
    RingZero(r->rtPool, sizeof(r->rtPool));
    r->vbId = 0;
    r->vsId = 0;
    r->psId = 0;
    r->ilId = 0;
    r->rsId = 0;
    r->blendNext = 0;
    r->blendCount = 0;
    r->rsNext = 0;
    r->rsCount = 0;
    r->psCbRef = 0;
    r->psCbValid = FALSE;
    r->texNext = 0;
    r->bufNext = 0;
    r->dsNext = 0;
    r->dsStateNext = 0;
    r->lastSrvId = 0;
    r->lastSampId = 0;
    r->pendingDraws = 0;
    r->pendingSwvpDraws = 0;
    r->pendingFfDraws = 0;
    r->pendingBytes = 0;
    RingResetBoundState(r);
    r->sampNext = 0;
    r->syncSrcId = 0;
    r->syncDstId = 0;
    RingZero(r->texCache, sizeof(r->texCache));
    RingZero(r->bufCache, sizeof(r->bufCache));
    RingZero(r->dsCache, sizeof(r->dsCache));
    RingZero(r->dsStateId, sizeof(r->dsStateId));
    RingZero(r->dsStateKey0, sizeof(r->dsStateKey0));
    RingZero(r->dsStateKey1, sizeof(r->dsStateKey1));
    RingZero(r->sampId, sizeof(r->sampId));
    RingZero(r->sampKey, sizeof(r->sampKey));
    RingZero(r->psVarId, sizeof(r->psVarId));
    r->dead = TRUE;
}

/* ---- D3D11 backend commands ---- */

static VOID RingResetBoundState(VAG_NPT_RING *r)
{
    ULONG i;
    r->boundRtvValid = FALSE; r->boundRtvId = 0; r->boundDsvId = 0;
    r->boundBlendValid = FALSE; r->boundBlendId = 0; r->boundBlendFactor = 0xFFFFFFFFUL; r->boundBlendMask = 0;
    r->boundDsValid = FALSE; r->boundDsId = 0; r->boundStencilRef = 0;
    r->boundRsValid = FALSE; r->boundRsId = 0;
    r->boundScissorValid = FALSE;
    r->boundVpValid = FALSE;
    r->boundIlValid = FALSE; r->boundIlId = 0;
    r->boundTopoValid = FALSE; r->boundTopo = 0;
    r->boundVsValid = FALSE; r->boundVsId = 0;
    r->boundPsValid = FALSE; r->boundPsId = 0;
    for (i = 0; i < 3UL; ++i) {
        r->boundVsCbValid[i] = FALSE; r->boundVsCb[i] = 0;
        r->boundPsCbValid[i] = FALSE; r->boundPsCb[i] = 0;
    }
    for (i = 0; i < 16UL; ++i) {
        r->boundSrvValid[i] = FALSE; r->boundSrv[i] = 0;
        r->boundSampValid[i] = FALSE; r->boundSamp[i] = 0;
        r->boundVbValid[i] = FALSE; r->boundVbId[i] = 0;
        r->boundVbStride[i] = 0; r->boundVbOffset[i] = 0;
    }
    for (i = 0; i < 4UL; ++i) {
        r->boundVsSrvValid[i] = FALSE; r->boundVsSrv[i] = 0;
        r->boundVsSampValid[i] = FALSE; r->boundVsSamp[i] = 0;
    }
    r->boundIbValid = FALSE; r->boundIbId = 0; r->boundIbFmt = 0; r->boundIbOffset = 0;
    r->appliedRsValid = FALSE;
    r->appliedRsGen = 0;
}

static VOID RingInvalidateBoundObj(VAG_NPT_RING *r, ULONGLONG objId)
{
    ULONG i;
    if (!objId) return;
    if (r->boundRtvValid && (r->boundRtvId == objId || r->boundDsvId == objId)) {
        r->boundRtvValid = FALSE; r->boundRtvId = 0; r->boundDsvId = 0;
    }
    if (r->boundBlendValid && r->boundBlendId == objId) {
        r->boundBlendValid = FALSE; r->boundBlendId = 0;
        r->appliedRsValid = FALSE;
    }
    if (r->boundDsValid && r->boundDsId == objId) {
        r->boundDsValid = FALSE; r->boundDsId = 0;
        r->appliedRsValid = FALSE;
    }
    if (r->boundRsValid && r->boundRsId == objId) {
        r->boundRsValid = FALSE; r->boundRsId = 0;
        r->appliedRsValid = FALSE;
    }
    if (r->boundIlValid && r->boundIlId == objId) {
        r->boundIlValid = FALSE; r->boundIlId = 0;
    }
    if (r->boundVsValid && r->boundVsId == objId) {
        r->boundVsValid = FALSE; r->boundVsId = 0;
    }
    if (r->boundPsValid && r->boundPsId == objId) {
        r->boundPsValid = FALSE; r->boundPsId = 0;
    }
    for (i = 0; i < 3UL; ++i) {
        if (r->boundVsCbValid[i] && r->boundVsCb[i] == objId) {
            r->boundVsCbValid[i] = FALSE; r->boundVsCb[i] = 0;
        }
        if (r->boundPsCbValid[i] && r->boundPsCb[i] == objId) {
            r->boundPsCbValid[i] = FALSE; r->boundPsCb[i] = 0;
        }
    }
    for (i = 0; i < 16UL; ++i) {
        if (r->boundSrvValid[i] && r->boundSrv[i] == objId) {
            r->boundSrvValid[i] = FALSE; r->boundSrv[i] = 0;
        }
        if (r->boundSampValid[i] && r->boundSamp[i] == objId) {
            r->boundSampValid[i] = FALSE; r->boundSamp[i] = 0;
        }
        if (r->boundVbValid[i] && r->boundVbId[i] == objId) {
            r->boundVbValid[i] = FALSE; r->boundVbId[i] = 0;
        }
    }
    for (i = 0; i < 4UL; ++i) {
        if (r->boundVsSrvValid[i] && r->boundVsSrv[i] == objId) {
            r->boundVsSrvValid[i] = FALSE; r->boundVsSrv[i] = 0;
        }
        if (r->boundVsSampValid[i] && r->boundVsSamp[i] == objId) {
            r->boundVsSampValid[i] = FALSE; r->boundVsSamp[i] = 0;
        }
    }
    if (r->boundIbValid && r->boundIbId == objId) {
        r->boundIbValid = FALSE; r->boundIbId = 0;
    }
}

VOID VagNptCmdRelease(VAG_NPT_RING *r, ULONGLONG objId)
{
    UCHAR buf[24];
    VAG_NPT_WRITER w;
    if (!r || !r->open || !objId) return;
    RingInvalidateBoundObj(r, objId);
    ++g_perf.comRelease;
    WInit(&w, buf, sizeof(buf), VAG_NPT_CMD_COM_RELEASE, 0, objId);
    WFinish(&w);
    if (!w.oom && RingReserve(r, w.pos)) (VOID)RingWrite(r, buf, w.pos);
}

BOOL VagNptCmdCreateDevice(VAG_NPT_RING *r, ULONG *outFl)
{
    UCHAR buf[128];
    UCHAR rep[20];
    VAG_NPT_WRITER w;
    ULONG fl, rawWa;

    WInit(&w, buf, sizeof(buf), VAG_NPT_CMD_D3D11_CREATE_DEV, VAG_NPT_CMD_FLAG_REPLY, 0);
    WU64(&w, 0);
    WU32(&w, VAG_D3D_DRIVER_TYPE_HARDWARE);
    WU64(&w, 0);
    WU32(&w, 0);
    WCount(&w, 2);
    WU32(&w, VAG_D3D_FEATURE_LEVEL_11_0);
    WU32(&w, VAG_D3D_FEATURE_LEVEL_10_1);
    WU32(&w, 2);
    WU32(&w, VAG_D3D11_SDK_VERSION);
    WU64(&w, r->devId);
    WU64(&w, r->ctxObjId);
    WFinish(&w);
    if (w.oom || !RingSync(r, w.buf, w.pos, rep, sizeof(rep))) return FALSE;
    fl = ReadU32LE(rep + 16);
    r->featureLevel = fl;
    RingBarrier();
    rawWa = *(volatile ULONG *)(r->ringKva + VAG_NPT_RING_WA_OFF);
    r->workaroundFlags = (rawWa & VAG_NPT_WA_FLAGS_PRESENT)
        ? (rawWa & ~VAG_NPT_WA_FLAGS_PRESENT) : 0UL;
    r->devReady = TRUE;
    if (outFl) *outFl = fl;
    return TRUE;
}

BOOL VagNptCmdCreateTex2d(VAG_NPT_RING *r, ULONG w_px, ULONG h_px, ULONG dxgiFmt,
                          ULONG usage, ULONG bindFlags, ULONG cpuAccess, BOOL cube, ULONGLONG *outId)
{
    return VagNptCmdCreateTex2dMips(r, w_px, h_px, 1UL, dxgiFmt, usage, bindFlags, cpuAccess, cube, outId);
}

BOOL VagNptCmdCreateTex2dMips(VAG_NPT_RING *r, ULONG w_px, ULONG h_px, ULONG levels, ULONG dxgiFmt,
                              ULONG usage, ULONG bindFlags, ULONG cpuAccess, BOOL cube, ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 2),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, w_px);
    WU32(&w, h_px);
    WU32(&w, levels);
    WU32(&w, cube ? 6UL : 1UL);
    WU32(&w, dxgiFmt);
    WU32(&w, 1UL);
    WU32(&w, 0UL);
    WU32(&w, usage);
    WU32(&w, bindFlags);
    WU32(&w, cpuAccess);
    WU32(&w, cube ? 4UL : 0UL); /* D3D11_RESOURCE_MISC_TEXTURECUBE */
    WCount(&w, 0UL);
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_TEX;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    ++g_perf.texCreate;
    return TRUE;
}

BOOL VagNptCmdCreateTex3d(VAG_NPT_RING *r, ULONG w_px, ULONG h_px, ULONG d_px,
                          ULONG mips, ULONG dxgiFmt, ULONG usage,
                          ULONG bindFlags, ULONG cpuAccess, ULONG miscFlags,
                          ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 3),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, w_px);
    WU32(&w, h_px);
    WU32(&w, d_px ? d_px : 1UL);
    WU32(&w, mips ? mips : 1UL);
    WU32(&w, dxgiFmt);
    WU32(&w, usage);
    WU32(&w, bindFlags);
    WU32(&w, cpuAccess);
    WU32(&w, miscFlags);
    WCount(&w, 0UL);
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_TEX;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    ++g_perf.texCreate;
    return TRUE;
}

BOOL VagNptCmdCreateRtv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 6),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WU64(&w, texId);
    WPtr(&w, 0);
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_STATE;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdCreateRtvCubeFace(VAG_NPT_RING *r, ULONGLONG texId, ULONG dxgiFmt,
                                ULONG mipSlice, ULONG face, ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    if (!r || !r->open || !r->devReady || !texId || face >= 6UL || !outId) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 6),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WU64(&w, texId);
    WPtr(&w, 1);
    WU32(&w, dxgiFmt);
    WU32(&w, 5UL); /* D3D11_RTV_DIMENSION_TEXTURE2DARRAY */
    WU32(&w, mipSlice);
    WU32(&w, face);
    WU32(&w, 1UL); /* ArraySize */
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_STATE;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdCreateDsv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    if (!r || !r->open || !r->devReady || !texId || !outId) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 7),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WU64(&w, texId);
    WPtr(&w, 0);
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_STATE;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdCreateDsState(VAG_NPT_RING *r, const VAG_NPT_DS_DESC *desc, ULONGLONG *outId)
{
    UCHAR buf[192];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    if (!r || !r->open || !r->devReady || !desc || !outId) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 18),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, desc->depthEnable);
    WU32(&w, desc->depthWriteMask);
    WU32(&w, desc->depthFunc);
    WU32(&w, desc->stencilEnable);
    WU32(&w, desc->stencilReadMask);
    WU32(&w, desc->stencilWriteMask);
    WU32(&w, desc->frontFail);
    WU32(&w, desc->frontDepthFail);
    WU32(&w, desc->frontPass);
    WU32(&w, desc->frontFunc);
    WU32(&w, desc->backFail);
    WU32(&w, desc->backDepthFail);
    WU32(&w, desc->backPass);
    WU32(&w, desc->backFunc);
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_STATE;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdOmSetDs(VAG_NPT_RING *r, ULONGLONG dsId, ULONG stencilRef)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (r->boundDsValid && r->boundDsId == dsId && r->boundStencilRef == stencilRef) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 29),
          0, r->ctxObjId);
    WU64(&w, dsId);
    WU32(&w, stencilRef);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundDsValid = TRUE;
    r->boundDsId = dsId;
    r->boundStencilRef = stencilRef;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdClearDsv(VAG_NPT_RING *r, ULONGLONG dsvId, ULONG flags,
                       ULONG depthBits, ULONG stencil)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    if (!r || !r->open || !dsvId || !flags) return FALSE;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 46),
          0, r->ctxObjId);
    WU64(&w, dsvId);
    WU32(&w, flags);
    WU32(&w, depthBits);
    WU32(&w, stencil & 0xFFUL);
    return RingAsync(r, &w);
}

BOOL VagNptCmdOmSetRt(VAG_NPT_RING *r, ULONGLONG rtvId, ULONGLONG dsvId)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    if (r->boundRtvValid && r->boundRtvId == rtvId && r->boundDsvId == dsvId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 26),
          0, r->ctxObjId);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU64(&w, rtvId);
    WU64(&w, dsvId);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundRtvValid = TRUE;
    r->boundRtvId = rtvId;
    r->boundDsvId = dsvId;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdClearRtv(VAG_NPT_RING *r, ULONGLONG rtvId, const ULONG rgbaBits[4])
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 43),
          0, r->ctxObjId);
    WU64(&w, rtvId);
    WCount(&w, 4UL);
    WU32(&w, rgbaBits[0]);
    WU32(&w, rgbaBits[1]);
    WU32(&w, rgbaBits[2]);
    WU32(&w, rgbaBits[3]);
    return RingAsync(r, &w);
}

BOOL VagNptCmdCopyResource(VAG_NPT_RING *r, ULONGLONG dstId, ULONGLONG srcId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 40),
          0, r->ctxObjId);
    WU64(&w, dstId);
    WU64(&w, srcId);
    return RingAsync(r, &w);
}

BOOL VagNptCmdCopyCubeFace(VAG_NPT_RING *r, ULONGLONG cubeId, ULONG face,
                          ULONGLONG srcId)
{
    UCHAR buf[80];
    VAG_NPT_WRITER w;
    if (!r || !r->open || !cubeId || face >= 6UL || !srcId) return FALSE;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 39),
          0, r->ctxObjId);
    WU64(&w, cubeId);
    WU32(&w, face); /* One mip per array slice. */
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WU64(&w, srcId);
    WU32(&w, 0UL);
    WPtr(&w, 0); /* Copy the entire source subresource. */
    return RingAsync(r, &w);
}

BOOL VagNptCmdCopyCubeFaceToTex2d(VAG_NPT_RING *r, ULONGLONG dstTexId,
                                  ULONGLONG cubeId, ULONG face)
{
    UCHAR buf[80];
    VAG_NPT_WRITER w;
    if (!r || !r->open || !dstTexId || !cubeId || face >= 6UL) return FALSE;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 39),
          0, r->ctxObjId);
    WU64(&w, dstTexId);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WU64(&w, cubeId);
    WU32(&w, face);
    WPtr(&w, 0);
    return RingAsync(r, &w);
}

BOOL VagNptCmdFlush(VAG_NPT_RING *r)
{
    UCHAR buf[32];
    VAG_NPT_WRITER w;
    ++g_perf.flushCalls;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 104),
          0, r->ctxObjId);
    if (!RingAsync(r, &w)) return FALSE;
    if (g_optFlags & VAG_OPT_RING_PUBLISH)
        return RingPublishAndWake(r);
    return TRUE;
}

/* Neptune interface method IDs come from npt_protocol_defs.h, not the
 * COM vtable indices. CreateQuery outputs a guest-allocated object ID. */
BOOL VagNptCmdCreateEventQuery(VAG_NPT_RING *r, ULONGLONG *outId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    if (!r || !r->devReady || !outId) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 21),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, 0UL); /* D3D11_QUERY_EVENT */
    WU32(&w, 0UL); /* MiscFlags */
    WU64(&w, id);
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdEndEventQuery(VAG_NPT_RING *r, ULONGLONG id)
{
    UCHAR buf[40];
    VAG_NPT_WRITER w;
    if (!r || !r->devReady || !id) return FALSE;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 21),
          0, r->ctxObjId);
    WU64(&w, id);
    return RingAsync(r, &w) && RingPublishAndWake(r);
}

BOOL VagNptCmdPollEventQuery(VAG_NPT_RING *r, ULONGLONG id, BOOL *complete)
{
    UCHAR buf[48], reply[16];
    VAG_NPT_WRITER w;
    if (!r || !r->devReady || !id || !complete) return FALSE;
    *complete = FALSE;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 22),
          VAG_NPT_CMD_FLAG_REPLY, r->ctxObjId);
    WU64(&w, id);
    WU32(&w, 0UL); /* GetData(NULL, 0): result availability only */
    WU32(&w, 0UL); /* permit submitting buffered work, never wait for GPU */
    WFinish(&w);
    if (w.oom || !RingSync(r, buf, w.pos, reply, sizeof(reply))) return FALSE;
    *complete = ReadU32LE(reply + 4) == 0UL; /* S_OK, not S_FALSE */
    return TRUE;
}

/* Lightweight GPU completion fence using a 1x1 staging texture readback.
 * Prevents draw-heavy workloads (e.g. 3DMark06 8 Triangles) from flooding
 * the macOS host Metal command queue faster than DXMT can drain it. */
BOOL VagNptCmdSyncGpu(VAG_NPT_RING *r)
{
    UCHAR mapBuf[96], mapRep[24], unmapBuf[80], unmapRep[8];
    VAG_NPT_WRITER w;
    RingZero(mapRep, sizeof(mapRep));
    RingZero(unmapRep, sizeof(unmapRep));
    if (!r || !r->open || !r->devReady || !r->readResId || r->readSize < 256UL) {
        ++g_perf.syncFail;
        VagPerfFirstFail(0x202UL, 1UL, (r && r->status) ? *r->status : 0UL);
        return FALSE;
    }
    if (!r->syncSrcId) {
        if (!VagNptCmdCreateTex2d(r, 1UL, 1UL, VAG_DXGI_FORMAT_B8G8R8A8_UNORM,
                                  VAG_D3D11_USAGE_DEFAULT,
                                  VAG_D3D11_BIND_RENDER_TARGET, 0UL,
                                  FALSE, &r->syncSrcId)) {
            ++g_perf.syncSrcFail;
            ++g_perf.syncFail;
            VagPerfFirstFail(0x202UL, 2UL, r->status ? *r->status : 0UL);
            return FALSE;
        }
    }
    if (!r->syncDstId) {
        if (!VagNptCmdCreateTex2d(r, 1UL, 1UL, VAG_DXGI_FORMAT_B8G8R8A8_UNORM,
                                  VAG_D3D11_USAGE_STAGING, 0UL,
                                  VAG_D3D11_CPU_ACCESS_READ,
                                  FALSE, &r->syncDstId)) {
            ++g_perf.syncDstFail;
            ++g_perf.syncFail;
            VagPerfFirstFail(0x202UL, 3UL, r->status ? *r->status : 0UL);
            return FALSE;
        }
    }
    if (!VagNptCmdCopyResource(r, r->syncDstId, r->syncSrcId) ||
        !VagNptCmdFlush(r)) {
        ++g_perf.syncFail;
        VagPerfFirstFail(0x202UL, 4UL, r->status ? *r->status : 0UL);
        return FALSE;
    }
    WInit(&w, mapBuf, sizeof(mapBuf), VAG_NPT_CMD_RESOURCE_MAP,
          VAG_NPT_CMD_FLAG_REPLY, 0);
    WU64(&w, r->ctxObjId);
    WU64(&w, r->syncDstId);
    WU32(&w, 0UL);
    WU32(&w, VAG_NPT_MAP_ACCESS_READ);
    WU32(&w, 0UL);
    WU32(&w, r->readResId);
    WU64(&w, 0);
    WU64(&w, 0);
    WU64(&w, 256UL);
    WU32(&w, 1UL);
    WU32(&w, 1UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WFinish(&w);
    r->curSyncTag = VAG_WAIT_SYNC_MAP;
    if (w.oom || w.pos != 96UL ||
        !RingSync(r, mapBuf, w.pos, mapRep, sizeof(mapRep))) {
        g_perf.syncRepType = ReadU32LE(mapRep);
        g_perf.syncRepRet = ReadU32LE(mapRep + 4);
        ++g_perf.syncMapFail;
        ++g_perf.syncFail;
        VagPerfFirstFail(0x202UL, g_perf.syncRepRet ? g_perf.syncRepRet : 5UL,
                         r->status ? *r->status : 0UL);
        return FALSE;
    }
    WInit(&w, unmapBuf, sizeof(unmapBuf), VAG_NPT_CMD_RESOURCE_UNMAP,
          VAG_NPT_CMD_FLAG_REPLY, 0);
    WU64(&w, r->ctxObjId);
    WU64(&w, r->syncDstId);
    WU32(&w, 0UL);
    WU32(&w, r->readResId);
    WU64(&w, 0);
    WU64(&w, 0);
    WU64(&w, 0);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WFinish(&w);
    r->curSyncTag = VAG_WAIT_SYNC_UNMAP;
    if (w.oom || w.pos != 80UL ||
        !RingSync(r, unmapBuf, w.pos, unmapRep, sizeof(unmapRep))) {
        ++g_perf.syncUnmapFail;
        ++g_perf.syncFail;
        VagPerfFirstFail(0x202UL, 6UL, r->status ? *r->status : 0UL);
        return FALSE;
    }
    r->pendingDraws = 0;
    r->pendingSwvpDraws = 0;
    r->pendingFfDraws = 0;
    r->pendingBytes = 0;
    ++g_perf.syncOk;
    return TRUE;
}

BOOL VagNptCmdMapReadTex2dEx(VAG_NPT_RING *r, ULONGLONG stgTexId,
                            ULONG readResId, PUCHAR readKva, ULONG readSize,
                            ULONG w_px, ULONG h_px, ULONG bppBytes,
                            PUCHAR dstBase, LONG dstPitch)
{
    UCHAR mapBuf[96];
    UCHAR mapRep[24];
    UCHAR unmapBuf[80];
    UCHAR unmapRep[8];
    VAG_NPT_WRITER w;
    ULONG rowPitch, mappedSize, rowBytes, y;
    LONGLONG copyStart = 0;

    if (!r || !r->open || !stgTexId || !readResId || !readKva || !readSize || !h_px)
        return FALSE;

    WInit(&w, mapBuf, sizeof(mapBuf), VAG_NPT_CMD_RESOURCE_MAP,
          VAG_NPT_CMD_FLAG_REPLY, 0);
    WU64(&w, r->ctxObjId);
    WU64(&w, stgTexId);
    WU32(&w, 0UL);                     /* subresource */
    WU32(&w, VAG_NPT_MAP_ACCESS_READ); /* access_flags */
    WU32(&w, 0UL);                     /* api_map_flags */
    WU32(&w, readResId);               /* shmem_res_id */
    WU64(&w, 0);                       /* read_range_begin */
    WU64(&w, 0);                       /* read_range_end */
    WU64(&w, (ULONGLONG)readSize);     /* byte_size */
    WU32(&w, h_px);                    /* mip_rows */
    WU32(&w, 1UL);                     /* mip_depth */
    WU32(&w, 0UL);                     /* shmem_offset */
    WU32(&w, 0UL);                     /* pad */
    WFinish(&w);
    r->curSyncTag = r->inFlipRead ? VAG_WAIT_FLIP_MAP : VAG_WAIT_OTHER_MAP;
    if (w.oom || w.pos != 96UL ||
        !RingSync(r, mapBuf, w.pos, mapRep, sizeof(mapRep))) {
        return FALSE;
    }

    rowPitch = ReadU32LE(mapRep + 8);
    mappedSize = ReadU32LE(mapRep + 16);
    rowBytes = w_px * bppBytes;
    if (rowPitch < rowBytes ||
        rowPitch > (readSize / h_px) ||
        mappedSize < rowPitch * h_px) {
        WInit(&w, unmapBuf, sizeof(unmapBuf), VAG_NPT_CMD_RESOURCE_UNMAP,
              VAG_NPT_CMD_FLAG_REPLY, 0);
        WU64(&w, r->ctxObjId);
        WU64(&w, stgTexId);
        WU32(&w, 0UL);
        WU32(&w, readResId);
        WU64(&w, 0);
        WU64(&w, 0);
        WU64(&w, 0);
        WU32(&w, 0UL);
        WU32(&w, 0UL);
        WFinish(&w);
        if (!w.oom && w.pos == 80UL) {
            r->curSyncTag = r->inFlipRead ? VAG_WAIT_FLIP_UNMAP : VAG_WAIT_OTHER_UNMAP;
            (VOID)RingSync(r, unmapBuf, w.pos, unmapRep, sizeof(unmapRep));
        }
        return FALSE;
    }

    if (dstBase) {
        if (g_timeTransfers) EngQueryPerformanceCounter(&copyStart);
        for (y = 0; y < h_px; ++y) {
            RingCopyDwordsOrBytes(dstBase + (LONG)y * dstPitch,
                                  readKva + y * rowPitch,
                                  rowBytes);
        }
        VagNptRecordWait(VAG_WAIT_READ_COPY, copyStart);
    }

    WInit(&w, unmapBuf, sizeof(unmapBuf), VAG_NPT_CMD_RESOURCE_UNMAP,
          VAG_NPT_CMD_FLAG_REPLY, 0);
    WU64(&w, r->ctxObjId);
    WU64(&w, stgTexId);
    WU32(&w, 0UL);
    WU32(&w, readResId);
    WU64(&w, 0);
    WU64(&w, 0);
    WU64(&w, 0);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WFinish(&w);
    if (w.oom || w.pos != 80UL) return FALSE;
    r->curSyncTag = r->inFlipRead ? VAG_WAIT_FLIP_UNMAP : VAG_WAIT_OTHER_UNMAP;
    return RingSync(r, unmapBuf, w.pos, unmapRep, sizeof(unmapRep));
}

BOOL VagNptCmdMapReadTex2d(VAG_NPT_RING *r, ULONGLONG stgTexId,
                          ULONG w_px, ULONG h_px, ULONG bppBytes,
                          PUCHAR dstBase, LONG dstPitch)
{
    return VagNptCmdMapReadTex2dEx(r, stgTexId, r->readResId, r->readKva, r->readSize,
                                   w_px, h_px, bppBytes, dstBase, dstPitch);
}

/* ---- Minimal triangle pipeline ---- */

static BOOL VagNptCmdCreateBuffer(VAG_NPT_RING *r, ULONG byteWidth, ULONG usage,
                                  ULONG bindFlags, ULONG cpuAccess, ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 0),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, byteWidth);
    WU32(&w, usage);
    WU32(&w, bindFlags);
    WU32(&w, cpuAccess);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WPtr(&w, 0);
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_BUF;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    ++g_perf.bufCreate;
    return TRUE;
}

static BOOL VagNptCmdCreateShader(VAG_NPT_RING *r, ULONG method,
                                  const UCHAR *dxbc, ULONG len, ULONGLONG *outId)
{
    PUCHAR buf;
    ULONG cap;
    VAG_NPT_WRITER w;
    ULONGLONG id;
    BOOL ok;
    if (!r || !dxbc || !len || !outId) return FALSE;
    cap = len + 256UL;
    if (cap < len || cap > VAG_NPT_MAX_BLOB_BYTES) return FALSE;
    buf = (PUCHAR)EngAllocMem(FL_ZERO_MEMORY, cap, 'sNgV');
    if (!buf) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, cap, VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, method),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WCount(&w, len);
    WBlob(&w, dxbc, len);
    WCount(&w, len);
    WU64(&w, 0);
    WU64(&w, id);
    r->curSyncTag = (method == 9UL) ? VAG_WAIT_CREATE_VS :
                    (method == 12UL) ? VAG_WAIT_CREATE_PS : VAG_WAIT_OTHER;
    ok = RingSyncHr(r, &w);
    EngFreeMem(buf);
    if (!ok) return FALSE;
    *outId = id;
    if (method == 9UL) ++g_perf.vsCreate;
    else if (method == 12UL) ++g_perf.psCreate;
    return TRUE;
}

static BOOL VagNptCmdCreateInputLayout(VAG_NPT_RING *r, ULONGLONG *outId)
{
    UCHAR buf[1024];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    static const char namePos[] = "POSITION";
    static const char nameUv[]  = "TEXCOORD";
    static const char nameCol[] = "COLOR";

    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 8),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WCount(&w, 3UL);

    WCount(&w, (ULONG)sizeof(namePos));
    WBlob(&w, namePos, (ULONG)sizeof(namePos));
    WU32(&w, 0UL);
    WU32(&w, VAG_DXGI_FORMAT_R32G32B32_FLOAT);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);

    WCount(&w, (ULONG)sizeof(nameUv));
    WBlob(&w, nameUv, (ULONG)sizeof(nameUv));
    WU32(&w, 0UL);
    WU32(&w, VAG_DXGI_FORMAT_R32G32_FLOAT);
    WU32(&w, 0UL);
    WU32(&w, 12UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);

    WCount(&w, (ULONG)sizeof(nameCol));
    WBlob(&w, nameCol, (ULONG)sizeof(nameCol));
    WU32(&w, 0UL);
    WU32(&w, VAG_DXGI_FORMAT_R32G32B32A32_FLOAT);
    WU32(&w, 0UL);
    WU32(&w, 20UL);
    WU32(&w, 0UL);
    WU32(&w, 0UL);

    WU32(&w, 3UL); /* NumElements */
    WCount(&w, (ULONG)sizeof(kVagVsPosUvCol));
    WBlob(&w, kVagVsPosUvCol, (ULONG)sizeof(kVagVsPosUvCol));
    WCount(&w, (ULONG)sizeof(kVagVsPosUvCol));
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_IL;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

static BOOL VagNptCmdCreateRsState(VAG_NPT_RING *r, ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 19),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, VAG_D3D11_FILL_SOLID);
    WU32(&w, VAG_D3D11_CULL_NONE);
    WU32(&w, 0UL); /* FrontCounterClockwise */
    WU32(&w, 0UL); /* DepthBias */
    WU32(&w, 0UL); /* DepthBiasClamp (0.0f bits) */
    WU32(&w, 0UL); /* SlopeScaledDepthBias (0.0f bits) */
    WU32(&w, 1UL); /* DepthClipEnable */
    WU32(&w, 0UL); /* ScissorEnable */
    WU32(&w, 0UL); /* MultisampleEnable */
    WU32(&w, 0UL); /* AntialiasedLineEnable */
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_STATE;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdCreatePipeline(VAG_NPT_RING *r)
{
    if (!r || !r->open || !r->devReady) return FALSE;
    if (r->pipelineReady) return TRUE;
    if (!VagNptCmdCreateBuffer(r, 65536UL, VAG_D3D11_USAGE_DEFAULT,
                               VAG_D3D11_BIND_VERTEX_BUFFER, 0UL, &r->vbId)) {
        return FALSE;
    }
    if (!VagNptCmdCreateShader(r, 9UL, kVagVsPosUvCol,
                               (ULONG)sizeof(kVagVsPosUvCol), &r->vsId)) {
        return FALSE;
    }
    if (!VagNptCmdCreateShader(r, 12UL, kVagPsBlobs[0][0],
                               kVagPsSizes[0][0], &r->psId)) {
        return FALSE;
    }
    if (!VagNptCmdCreateInputLayout(r, &r->ilId)) return FALSE;
    if (!VagNptCmdCreateRsState(r, &r->rsId)) return FALSE;
    r->pipelineReady = TRUE;
    return TRUE;
}

BOOL VagNptCmdUpdateBuffer(VAG_NPT_RING *r, ULONGLONG resId, ULONG dstOff,
                           const VOID *data, ULONG bytes)
{
    static const UCHAR zeros[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    const UCHAR *src = (const UCHAR *)data;
    ULONG off = 0;
    if (!r || !r->open || !resId || !data || !bytes) return FALSE;
    while (off < bytes) {
        UCHAR hdr[80];
        VAG_NPT_WRITER w;
        ULONG chunk = bytes - off;
        ULONG aligned;
        if (chunk > 32768UL) chunk = 32768UL;
        aligned = (chunk + 7UL) & ~7UL;
        if (!RingReserve(r, 80UL + aligned)) return FALSE;
        WInit(&w, hdr, sizeof(hdr), VAG_NPT_CMD_RESOURCE_UPDATE, 0, resId);
        WU32(&w, 0UL);                      /* subresource */
        WU32(&w, chunk);                    /* row_pitch */
        WU32(&w, 0UL);                      /* depth_pitch */
        WU32(&w, chunk);                    /* byte_size */
        WU32(&w, 1UL);                      /* has_box */
        WU32(&w, dstOff + off);             /* box_left */
        WU32(&w, 0UL);                      /* box_top */
        WU32(&w, 0UL);                      /* box_front */
        WU32(&w, dstOff + off + chunk);     /* box_right */
        WU32(&w, 1UL);                      /* box_bottom */
        WU32(&w, 1UL);                      /* box_back */
        WU32(&w, 0UL);                      /* copy_flags */
        WU64(&w, r->ctxObjId);              /* context_id */
        WFinish(&w);
        if (w.oom || w.pos != 80UL) return FALSE;
        WriteU32LE(hdr + 16, 80UL + aligned);
        if (!RingWrite(r, hdr, 80UL)) return FALSE;
        if (!RingWrite(r, src + off, chunk)) return FALSE;
        if (aligned > chunk) {
            if (!RingWrite(r, zeros, aligned - chunk)) return FALSE;
        }
        off += chunk;
    }
    ++g_perf.bufUpdate;
    g_perf.bufUpdateKiB += (bytes + 1023UL) >> 10;
    r->pendingBytes += (ULONGLONG)bytes;
    return TRUE;
}

BOOL VagNptCmdIaSetIl(VAG_NPT_RING *r, ULONGLONG ilId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (r->boundIlValid && r->boundIlId == ilId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 10),
          0, r->ctxObjId);
    WU64(&w, ilId);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundIlValid = TRUE;
    r->boundIlId = ilId;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdIaSetVb(VAG_NPT_RING *r, ULONG slot, ULONGLONG vbId,
                      ULONG stride, ULONG offset)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    if (slot < 16UL && r->boundVbValid[slot] && r->boundVbId[slot] == vbId &&
        r->boundVbStride[slot] == stride && r->boundVbOffset[slot] == offset) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 11),
          0, r->ctxObjId);
    WU32(&w, slot);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU64(&w, vbId);
    WCount(&w, 1UL);
    WU32(&w, stride);
    WCount(&w, 1UL);
    WU32(&w, offset);
    if (!RingAsync(r, &w)) return FALSE;
    if (slot < 16UL) {
        r->boundVbValid[slot] = TRUE;
        r->boundVbId[slot] = vbId;
        r->boundVbStride[slot] = stride;
        r->boundVbOffset[slot] = offset;
    }
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdIaSetTopology(VAG_NPT_RING *r, ULONG topology)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (r->boundTopoValid && r->boundTopo == topology) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 17),
          0, r->ctxObjId);
    WU32(&w, topology);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundTopoValid = TRUE;
    r->boundTopo = topology;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdVsSetShader(VAG_NPT_RING *r, ULONGLONG vsId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (r->boundVsValid && r->boundVsId == vsId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 4),
          0, r->ctxObjId);
    WU64(&w, vsId);
    WCount(&w, 0UL);
    WU32(&w, 0UL);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundVsValid = TRUE;
    r->boundVsId = vsId;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdPsSetShader(VAG_NPT_RING *r, ULONGLONG psId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (r->boundPsValid && r->boundPsId == psId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 2),
          0, r->ctxObjId);
    WU64(&w, psId);
    WCount(&w, 0UL);
    WU32(&w, 0UL);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundPsValid = TRUE;
    r->boundPsId = psId;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdRsSetState(VAG_NPT_RING *r, ULONGLONG rsId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (r->boundRsValid && r->boundRsId == rsId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 36),
          0, r->ctxObjId);
    WU64(&w, rsId);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundRsValid = TRUE;
    r->boundRsId = rsId;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdRsSetViewport(VAG_NPT_RING *r, ULONG x, ULONG y, ULONG w_px, ULONG h_px)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    if (r->boundVpValid && r->boundVp[0] == x && r->boundVp[1] == y &&
        r->boundVp[2] == w_px && r->boundVp[3] == h_px) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 37),
          0, r->ctxObjId);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU32(&w, VagUIntToFloatBits(x));
    WU32(&w, VagUIntToFloatBits(y));
    WU32(&w, VagUIntToFloatBits(w_px));
    WU32(&w, VagUIntToFloatBits(h_px));
    WU32(&w, 0UL);          /* MinDepth 0.0f */
    WU32(&w, 0x3F800000UL); /* MaxDepth 1.0f */
    if (!RingAsync(r, &w)) return FALSE;
    r->boundVpValid = TRUE;
    r->boundVp[0] = x; r->boundVp[1] = y; r->boundVp[2] = w_px; r->boundVp[3] = h_px;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdDraw(VAG_NPT_RING *r, ULONG vertexCount, ULONG startVertex)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    ++g_perf.drawCmds;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 6),
          0, r->ctxObjId);
    WU32(&w, vertexCount);
    WU32(&w, startVertex);
    return RingAsync(r, &w);
}

BOOL VagNptCmdReadback(VAG_NPT_RING *r, PUCHAR dstBase, LONG dstPitch)
{
    if (!r || !r->open || !r->rtTexId || !r->stgTexId ||
        !dstBase || !r->rtW || !r->rtH) {
        return FALSE;
    }
    if (r->rtIsCubeView) {
        if (!VagNptCmdCopyCubeFaceToTex2d(r, r->stgTexId, r->rtTexId, (ULONG)r->rtCubeFace))
            return FALSE;
    } else {
        if (!VagNptCmdCopyResource(r, r->stgTexId, r->rtTexId)) return FALSE;
    }
    if (!VagNptCmdFlush(r)) return FALSE;
    if (!VagNptCmdMapReadTex2d(r, r->stgTexId, r->rtW, r->rtH, r->rtBpp,
                               dstBase, dstPitch)) return FALSE;
    /* Readback completed a GPU drain for this frame. */
    r->pendingDraws = 0;
    r->pendingSwvpDraws = 0;
    r->pendingFfDraws = 0;
    r->pendingBytes = 0;
    return TRUE;
}

static BOOL RingUpdateTexRegion(VAG_NPT_RING *r, ULONGLONG texId, ULONG subres,
                                ULONG w_px, ULONG h_px, ULONG zSlice, BOOL is3d,
                                ULONG bppBytes, const UCHAR *src, LONG pitch,
                                ULONG encoding)
{
    static const UCHAR zeros[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    /* VAG_UPLOAD_BC denotes 4x4 BC blocks (8 or 16 bytes/block). Payloads use
     * block rows, while the D3D11 destination box is always in texels. */
    ULONG unit = (encoding == VAG_UPLOAD_BC) ? 4UL : 1UL;
    ULONG y = 0, rowPitch, maxRows, rows;
    BOOL lum = (encoding == VAG_UPLOAD_LUMINANCE);
    BOOL l16 = (encoding == VAG_UPLOAD_L16);
    if (!r || !r->open || !texId || !w_px || !h_px || !src ||
        w_px > 8192UL || h_px > 8192UL ||
        (lum ? (bppBytes != 1UL && bppBytes != 2UL) :
         (l16 ? (bppBytes != 2UL) :
          (unit == 4UL ? (bppBytes != 8UL && bppBytes != 16UL) :
           (bppBytes != 1UL && bppBytes != 2UL && bppBytes != 4UL &&
            bppBytes != 8UL && bppBytes != 16UL)))) ||
        pitch < (LONG)(((w_px + unit - 1UL) / unit) * bppBytes)) {
        return FALSE;
    }
    rows = (h_px + unit - 1UL) / unit;
    if ((ULONG)pitch > 0x7fffffffUL / rows || (!is3d && subres >= 14UL)) return FALSE;
    rowPitch = lum ? w_px * 4UL : (l16 ? w_px * 8UL : (ULONG)pitch);
    if (rowPitch > 0x7fffffffUL / rows) return FALSE;
    maxRows = 32768UL / rowPitch;
    if (!maxRows) maxRows = 1UL;
    while (y < rows) {
        UCHAR hdr[80];
        VAG_NPT_WRITER wr;
        ULONG yEnd = y + maxRows;
        ULONG strip, aligned;
        if (yEnd > rows) yEnd = rows;
        strip = (yEnd - y) * rowPitch;
        aligned = (strip + 7UL) & ~7UL;
        if (!RingReserve(r, 80UL + aligned)) return FALSE;
        WInit(&wr, hdr, sizeof(hdr), VAG_NPT_CMD_RESOURCE_UPDATE, 0, texId);
        WU32(&wr, subres);              /* array slice for 2D/cube, mip for 3D */
        WU32(&wr, rowPitch);            /* row_pitch */
        WU32(&wr, strip);               /* depth_pitch */
        WU32(&wr, strip);               /* byte_size */
        WU32(&wr, (is3d || y || yEnd < rows) ? 1UL : 0UL); /* has_box */
        WU32(&wr, 0UL);                 /* box_left */
        WU32(&wr, y * unit);            /* box_top */
        WU32(&wr, is3d ? zSlice : 0UL); /* box_front */
        WU32(&wr, w_px);                /* box_right */
        WU32(&wr, yEnd == rows ? h_px : yEnd * unit); /* box_bottom */
        WU32(&wr, is3d ? (zSlice + 1UL) : 1UL); /* box_back */
        WU32(&wr, 0UL);                 /* copy_flags */
        WU64(&wr, r->ctxObjId);         /* context_id */
        WFinish(&wr);
        if (wr.oom || wr.pos != 80UL) return FALSE;
        WriteU32LE(hdr + 16, 80UL + aligned);
        if (!RingWrite(r, hdr, 80UL)) return FALSE;
        if (lum) {
            /* Expand L8/A8L8 directly into the reserved BGRA payload. */
            ULONG row, x, off = r->curTail;
            for (row = y; row < yEnd; ++row) {
                const UCHAR *p = src + row * (ULONG)pitch;
                for (x = 0; x < w_px; ++x, p += bppBytes) {
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = p[0];
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = p[0];
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = p[0];
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = bppBytes == 2 ? p[1] : 255;
                }
            }
            r->curTail = off;
        } else if (l16) {
            /* Expand L16 directly into R16G16B16A16_UNORM (L,L,L,65535). */
            ULONG row, x, off = r->curTail;
            for (row = y; row < yEnd; ++row) {
                const UCHAR *p = src + row * (ULONG)pitch;
                for (x = 0; x < w_px; ++x, p += 2) {
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = p[0];
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = p[1];
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = p[0];
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = p[1];
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = p[0];
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = p[1];
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = 255;
                    r->ringBuf[off++ & VAG_NPT_RING_BUF_MASK] = 255;
                }
            }
            r->curTail = off;
        } else if (!RingWrite(r, src + y * rowPitch, strip)) return FALSE;
        /* X8R8G8B8 samples return alpha=1. Fix the private BGRA upload
         * before publishing the tail, leaving CPU texels and padding intact. */
        if (encoding == VAG_UPLOAD_XRGB && bppBytes == 4UL) {
            ULONG row, x;
            for (row = r->curTail - strip; row != r->curTail; row += rowPitch)
                for (x = 3; x < w_px * 4UL; x += 4)
                    r->ringBuf[(row + x) & VAG_NPT_RING_BUF_MASK] = 255;
        } else if (encoding == VAG_UPLOAD_XRGB && bppBytes == 2UL) {
            /* X1R5G5B5 uses B5G5R5A1 with alpha bit forced to 1. */
            ULONG row, x;
            for (row = r->curTail - strip; row != r->curTail; row += rowPitch)
                for (x = 1; x < w_px * 2UL; x += 2)
                    r->ringBuf[(row + x) & VAG_NPT_RING_BUF_MASK] |= 0x80;
        }
        if (aligned > strip) {
            if (!RingWrite(r, zeros, aligned - strip)) return FALSE;
        }
        y = yEnd;
    }
    ++g_perf.texUpdate;
    g_perf.texUpdateKiB += ((rows * rowPitch) + 1023UL) >> 10;
    return TRUE;
}

BOOL VagNptCmdUpdateTex2d(VAG_NPT_RING *r, ULONGLONG texId, ULONG w_px, ULONG h_px,
                          ULONG bppBytes, const UCHAR *src, LONG pitch,
                          ULONG slice, ULONG encoding)
{
    return RingUpdateTexRegion(r, texId, slice, w_px, h_px, 0UL, FALSE,
                               bppBytes, src, pitch, encoding);
}

BOOL VagNptCmdUpdateTex3dSlice(VAG_NPT_RING *r, ULONGLONG texId, ULONG subres,
                                ULONG w_px, ULONG h_px, ULONG zSlice, ULONG bppBytes,
                                const UCHAR *src, LONG pitch, ULONG encoding)
{
    return RingUpdateTexRegion(r, texId, subres, w_px, h_px, zSlice, TRUE,
                               bppBytes, src, pitch, encoding);
}

BOOL VagNptCmdCreateBlendState(VAG_NPT_RING *r, ULONG enable, ULONG srcBlend,
                               ULONG destBlend, ULONG blendOp,
                               ULONG srcBlendAlpha, ULONG destBlendAlpha,
                               ULONG blendOpAlpha, ULONG writeMask,
                               ULONGLONG *outId)
{
    UCHAR buf[384];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    ULONG i;
    if (!r || !r->open || !r->devReady) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 17),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, 0UL); /* AlphaToCoverageEnable */
    WU32(&w, 0UL); /* IndependentBlendEnable */
    WCount(&w, 8UL);
    for (i = 0; i < 8UL; ++i) {
        WU32(&w, enable);
        WU32(&w, srcBlend);
        WU32(&w, destBlend);
        WU32(&w, blendOp);
        WU32(&w, srcBlendAlpha);
        WU32(&w, destBlendAlpha);
        WU32(&w, blendOpAlpha);
        WU32(&w, writeMask);
    }
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_STATE;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    ++g_perf.blendCreate;
    return TRUE;
}

BOOL VagNptCmdOmSetBlend(VAG_NPT_RING *r, ULONGLONG blendId,
                         ULONG blendFactorArgb, ULONG sampleMask)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    if (r->boundBlendValid && r->boundBlendId == blendId &&
        r->boundBlendFactor == blendFactorArgb &&
        r->boundBlendMask == sampleMask) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 28),
          0, r->ctxObjId);
    WU64(&w, blendId);
    WCount(&w, 4UL);
    WU32(&w, VagByteToFloatBits((blendFactorArgb >> 16) & 0xFFUL)); /* R */
    WU32(&w, VagByteToFloatBits((blendFactorArgb >> 8)  & 0xFFUL)); /* G */
    WU32(&w, VagByteToFloatBits( blendFactorArgb        & 0xFFUL)); /* B */
    WU32(&w, VagByteToFloatBits((blendFactorArgb >> 24) & 0xFFUL)); /* A */
    WU32(&w, sampleMask);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundBlendValid = TRUE;
    r->boundBlendId = blendId;
    r->boundBlendFactor = blendFactorArgb;
    r->boundBlendMask = sampleMask;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdCreateRasterizerState(VAG_NPT_RING *r, ULONG fillMode, ULONG cullMode,
                                    ULONG scissorEnable, LONG depthBias, ULONG slopeBits, ULONGLONG *outId)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    if (!r || !r->open || !r->devReady) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 19),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, fillMode);
    WU32(&w, cullMode);
    WU32(&w, 0UL); /* FrontCounterClockwise */
    WU32(&w, (ULONG)depthBias); /* signed D3D11 DepthBias */
    WU32(&w, 0UL); /* DepthBiasClamp (0.0f bits) */
    WU32(&w, slopeBits); /* IEEE-754 D3D11 SlopeScaledDepthBias */
    WU32(&w, 1UL); /* DepthClipEnable */
    WU32(&w, scissorEnable ? 1UL : 0UL);
    WU32(&w, 0UL); /* MultisampleEnable */
    WU32(&w, 0UL); /* AntialiasedLineEnable */
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_STATE;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    ++g_perf.rsCreate;
    return TRUE;
}

BOOL VagNptCmdRsSetScissor(VAG_NPT_RING *r, LONG left, LONG top,
                           LONG right, LONG bottom)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    if (r->boundScissorValid && r->boundScissor[0] == left &&
        r->boundScissor[1] == top && r->boundScissor[2] == right &&
        r->boundScissor[3] == bottom) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 38),
          0, r->ctxObjId);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU32(&w, (ULONG)left);
    WU32(&w, (ULONG)top);
    WU32(&w, (ULONG)right);
    WU32(&w, (ULONG)bottom);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundScissorValid = TRUE;
    r->boundScissor[0] = left; r->boundScissor[1] = top;
    r->boundScissor[2] = right; r->boundScissor[3] = bottom;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdCreateSrv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    if (!r || !r->open || !r->devReady || !texId || !outId) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 4),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WU64(&w, texId);
    WPtr(&w, 0);
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_STATE;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    return TRUE;
}

BOOL VagNptCmdCreateSampler(VAG_NPT_RING *r, ULONG filter, ULONG addrU,
                            ULONG addrV, ULONG maxAniso, ULONG borderColor, BOOL noMip,
                            ULONGLONG *outId)
{
    UCHAR buf[256];
    VAG_NPT_WRITER w;
    ULONGLONG id;
    ULONG br, bg, bb, ba;
    if (!r || !r->open || !r->devReady || !outId) return FALSE;
    id = AllocObjId(r);
    br = VagByteToFloatBits((borderColor >> 16) & 0xFFUL);
    bg = VagByteToFloatBits((borderColor >> 8) & 0xFFUL);
    bb = VagByteToFloatBits(borderColor & 0xFFUL);
    ba = VagByteToFloatBits((borderColor >> 24) & 0xFFUL);
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 20),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WPtr(&w, 1);
    WU32(&w, filter);
    WU32(&w, addrU);
    WU32(&w, addrV);
    WU32(&w, addrV); /* addr_w */
    WU32(&w, 0UL);   /* mip_lod_bias 0.0f */
    WU32(&w, maxAniso);
    WU32(&w, 1UL);   /* comparison func NEVER */
    WCount(&w, 4UL);
    WU32(&w, br);
    WU32(&w, bg);
    WU32(&w, bb);
    WU32(&w, ba);
    WU32(&w, 0UL);          /* min_lod */
    WU32(&w, noMip ? 0UL : 0x7F7FFFFFUL); /* max_lod */
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_STATE;
    if (!RingSyncHr(r, &w)) return FALSE;
    *outId = id;
    ++g_perf.sampCreate;
    return TRUE;
}

static BOOL PsSetSlot(VAG_NPT_RING *r, ULONG method, ULONG startSlot,
                      ULONG count, ULONGLONG id)
{
    UCHAR buf[96];
    VAG_NPT_WRITER w;
    if (!r || !r->open || count != 1UL) return FALSE;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, method),
          0, r->ctxObjId);
    WU32(&w, startSlot);
    WU32(&w, count);
    WCount(&w, count);
    WU64(&w, id);
    return RingAsync(r, &w);
}

BOOL VagNptCmdPsSetSrv(VAG_NPT_RING *r, ULONG startSlot, ULONG count, ULONGLONG srvId)
{
    if (count == 1UL && startSlot < 16UL &&
        r->boundSrvValid[startSlot] && r->boundSrv[startSlot] == srvId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    if (!PsSetSlot(r, 1UL, startSlot, count, srvId)) return FALSE;
    if (count == 1UL && startSlot < 16UL) {
        r->boundSrvValid[startSlot] = TRUE;
        r->boundSrv[startSlot] = srvId;
    }
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdPsSetSampler(VAG_NPT_RING *r, ULONG startSlot, ULONG count,
                           ULONGLONG sampId)
{
    if (count == 1UL && startSlot < 16UL &&
        r->boundSampValid[startSlot] && r->boundSamp[startSlot] == sampId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    if (!PsSetSlot(r, 3UL, startSlot, count, sampId)) return FALSE;
    if (count == 1UL && startSlot < 16UL) {
        r->boundSampValid[startSlot] = TRUE;
        r->boundSamp[startSlot] = sampId;
    }
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdVsSetSrv(VAG_NPT_RING *r, ULONG startSlot, ULONG count, ULONGLONG srvId)
{
    if (count == 1UL && startSlot < 4UL &&
        r->boundVsSrvValid[startSlot] && r->boundVsSrv[startSlot] == srvId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    if (!PsSetSlot(r, 18UL, startSlot, count, srvId)) return FALSE;
    if (count == 1UL && startSlot < 4UL) {
        r->boundVsSrvValid[startSlot] = TRUE;
        r->boundVsSrv[startSlot] = srvId;
    }
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdVsSetSampler(VAG_NPT_RING *r, ULONG startSlot, ULONG count,
                           ULONGLONG sampId)
{
    if (count == 1UL && startSlot < 4UL &&
        r->boundVsSampValid[startSlot] && r->boundVsSamp[startSlot] == sampId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    if (!PsSetSlot(r, 19UL, startSlot, count, sampId)) return FALSE;
    if (count == 1UL && startSlot < 4UL) {
        r->boundVsSampValid[startSlot] = TRUE;
        r->boundVsSamp[startSlot] = sampId;
    }
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdCopyTex2dRegion(VAG_NPT_RING *r, ULONGLONG dstId, ULONG dstSub,
                              ULONG dstX, ULONG dstY,
                              ULONGLONG srcId, ULONG srcSub, const RECT *box)
{
    UCHAR buf[128];
    VAG_NPT_WRITER w;
    if (!r || !r->open || !dstId || !srcId) return FALSE;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 39),
          0, r->ctxObjId);
    WU64(&w, dstId);
    WU32(&w, dstSub);
    WU32(&w, dstX);
    WU32(&w, dstY);
    WU32(&w, 0UL);
    WU64(&w, srcId);
    WU32(&w, srcSub);
    WPtr(&w, box != NULL);
    if (box) {
        WU32(&w, (ULONG)box->left);
        WU32(&w, (ULONG)box->top);
        WU32(&w, 0UL);
        WU32(&w, (ULONG)box->right);
        WU32(&w, (ULONG)box->bottom);
        WU32(&w, 1UL);
    }
    return RingAsync(r, &w);
}

BOOL VagNptCmdPsSetCb(VAG_NPT_RING *r, ULONG slot, ULONGLONG cbId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (!r || !r->open) return FALSE;
    if (slot < 3UL && r->boundPsCbValid[slot] && r->boundPsCb[slot] == cbId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 9),
          0, r->ctxObjId);
    WU32(&w, slot);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU64(&w, cbId);
    if (!RingAsync(r, &w)) return FALSE;
    if (slot < 3UL) {
        r->boundPsCbValid[slot] = TRUE;
        r->boundPsCb[slot] = cbId;
    }
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdUpdateCb(VAG_NPT_RING *r, ULONGLONG cbId, const VOID *data, ULONG bytes)
{
    static const UCHAR zeros[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    ULONG aligned, total, off;
    ULONG *h;
    if (!r || !r->open || !cbId || !data || !bytes || bytes > 32768UL) return FALSE;
    aligned = (bytes + 7UL) & ~7UL;
    total = 80UL + aligned;
    if (!RingReserve(r, total)) return FALSE;
    off = r->curTail & VAG_NPT_RING_BUF_MASK;
    if (off + total <= VAG_NPT_RING_BUF_SIZE) {
        h = (ULONG *)(r->ringBuf + off);
        h[0]  = VAG_NPT_CMD_RESOURCE_UPDATE;
        h[1]  = 0UL;
        h[2]  = ((const ULONG *)&cbId)[0];
        h[3]  = ((const ULONG *)&cbId)[1];
        h[4]  = total;
        h[5]  = 0UL;
        h[6]  = 0UL;   /* subresource */
        h[7]  = bytes; /* row_pitch */
        h[8]  = 0UL;   /* depth_pitch */
        h[9]  = bytes; /* byte_size */
        h[10] = 0UL;   /* has_box */
        h[11] = 0UL;   /* box_left */
        h[12] = 0UL;   /* box_top */
        h[13] = 0UL;   /* box_front */
        h[14] = 0UL;   /* box_right */
        h[15] = 0UL;   /* box_bottom */
        h[16] = 0UL;   /* box_back */
        h[17] = 0UL;   /* copy_flags */
        h[18] = ((const ULONG *)&r->ctxObjId)[0];
        h[19] = ((const ULONG *)&r->ctxObjId)[1];
        RingCopy(r->ringBuf + off + 80UL, data, bytes);
        if (aligned > bytes) {
            RingCopy(r->ringBuf + off + 80UL + bytes, zeros, aligned - bytes);
        }
        r->curTail += total;
    } else {
        UCHAR hdr[80];
        h = (ULONG *)hdr;
        h[0]  = VAG_NPT_CMD_RESOURCE_UPDATE;
        h[1]  = 0UL;
        h[2]  = ((const ULONG *)&cbId)[0];
        h[3]  = ((const ULONG *)&cbId)[1];
        h[4]  = total;
        h[5]  = 0UL;
        h[6]  = 0UL;
        h[7]  = bytes;
        h[8]  = 0UL;
        h[9]  = bytes;
        h[10] = 0UL;
        h[11] = 0UL;
        h[12] = 0UL;
        h[13] = 0UL;
        h[14] = 0UL;
        h[15] = 0UL;
        h[16] = 0UL;
        h[17] = 0UL;
        h[18] = ((const ULONG *)&r->ctxObjId)[0];
        h[19] = ((const ULONG *)&r->ctxObjId)[1];
        if (!RingWrite(r, hdr, 80UL)) return FALSE;
        if (!RingWrite(r, data, bytes)) return FALSE;
        if (aligned > bytes) {
            if (!RingWrite(r, zeros, aligned - bytes)) return FALSE;
        }
    }
    ++g_perf.cbUpdate;
    g_perf.cbUpdateKiB += (bytes + 1023UL) >> 10;
    r->pendingBytes += (ULONGLONG)bytes;
    return TRUE;
}

BOOL VagNptCmdCreatePs(VAG_NPT_RING *r, const UCHAR *dxbc, ULONG len, ULONGLONG *outId)
{
    return VagNptCmdCreateShader(r, 12UL, dxbc, len, outId);
}

BOOL VagNptCmdCreateCbBuffer(VAG_NPT_RING *r, ULONG bytes, ULONGLONG *outId)
{
    return VagNptCmdCreateBuffer(r, bytes, VAG_D3D11_USAGE_DEFAULT,
                                 VAG_D3D11_BIND_CONSTANT_BUFFER, 0UL, outId);
}

BOOL VagNptCmdCreatePsVariant(VAG_NPT_RING *r, ULONG mode, ULONG func, ULONGLONG *outId)
{
    if (!r || !outId || mode > 2UL || func > 7UL) return FALSE;
    return VagNptCmdCreateShader(r, 12UL, kVagPsBlobs[mode][func],
                                 kVagPsSizes[mode][func], outId);
}

BOOL VagNptCmdCreateBufferPublic(VAG_NPT_RING *r, ULONG bytes, ULONG usage,
                                 ULONG bindFlags, ULONG cpuAccess, ULONGLONG *outId)
{
    return VagNptCmdCreateBuffer(r, bytes, usage, bindFlags, cpuAccess, outId);
}

BOOL VagNptCmdCreateVs(VAG_NPT_RING *r, const UCHAR *dxbc, ULONG len, ULONGLONG *outId)
{
    return VagNptCmdCreateShader(r, 9UL, dxbc, len, outId);
}

BOOL VagNptCmdCreateIl(VAG_NPT_RING *r, const VAG_NPT_INPUT_ELEM *elems,
                       ULONG count, const VOID *sigDxbc, ULONG sigLen,
                       ULONGLONG *outId)
{
    PUCHAR buf;
    ULONG cap, i;
    VAG_NPT_WRITER w;
    ULONGLONG id;
    BOOL ok;
    if (!r || !r->open || !r->devReady || !elems || !count || !sigDxbc || !sigLen || !outId)
        return FALSE;
    cap = sigLen + 256UL + count * 128UL;
    buf = (PUCHAR)EngAllocMem(FL_ZERO_MEMORY, cap, 'pNgV');
    if (!buf) return FALSE;
    id = AllocObjId(r);
    WInit(&w, buf, cap, VAG_NPT_COM(VAG_NPT_IFACE_D3D11_DEV, 8),
          VAG_NPT_CMD_FLAG_REPLY, r->devId);
    WCount(&w, count);
    for (i = 0; i < count; ++i) {
        ULONG slen = 0;
        const char *sn = elems[i].semanticName ? elems[i].semanticName : "";
        while (sn[slen]) ++slen;
        slen += 1UL;
        WCount(&w, slen);
        WBlob(&w, sn, slen);
        WU32(&w, elems[i].semanticIndex);
        WU32(&w, elems[i].format);
        WU32(&w, elems[i].inputSlot);
        WU32(&w, elems[i].alignedByteOffset);
        WU32(&w, elems[i].inputSlotClass);
        WU32(&w, elems[i].instanceDataStepRate);
    }
    WU32(&w, count);
    WCount(&w, sigLen);
    WBlob(&w, sigDxbc, sigLen);
    WCount(&w, sigLen);
    WU64(&w, id);
    r->curSyncTag = VAG_WAIT_CREATE_IL;
    ok = RingSyncHr(r, &w);
    EngFreeMem(buf);
    if (!ok) return FALSE;
    *outId = id;
    ++g_perf.ilCreate;
    return TRUE;
}

BOOL VagNptCmdVsSetCb(VAG_NPT_RING *r, ULONG slot, ULONGLONG cbId)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (!r || !r->open) return FALSE;
    if (slot < 3UL && r->boundVsCbValid[slot] && r->boundVsCb[slot] == cbId) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 0),
          0, r->ctxObjId);
    WU32(&w, slot);
    WU32(&w, 1UL);
    WCount(&w, 1UL);
    WU64(&w, cbId);
    if (!RingAsync(r, &w)) return FALSE;
    if (slot < 3UL) {
        r->boundVsCbValid[slot] = TRUE;
        r->boundVsCb[slot] = cbId;
    }
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdIaSetIb(VAG_NPT_RING *r, ULONGLONG ibId, ULONG dxgiFmt, ULONG offset)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (!r || !r->open) return FALSE;
    if (r->boundIbValid && r->boundIbId == ibId &&
        r->boundIbFmt == dxgiFmt && r->boundIbOffset == offset) {
        ++g_perf2.stateSkipped;
        return TRUE;
    }
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 12),
          0, r->ctxObjId);
    WU64(&w, ibId);
    WU32(&w, dxgiFmt);
    WU32(&w, offset);
    if (!RingAsync(r, &w)) return FALSE;
    r->boundIbValid = TRUE;
    r->boundIbId = ibId;
    r->boundIbFmt = dxgiFmt;
    r->boundIbOffset = offset;
    ++g_perf2.stateSent;
    return TRUE;
}

BOOL VagNptCmdDrawIndexed(VAG_NPT_RING *r, ULONG indexCount,
                          ULONG startIndex, LONG baseVertex)
{
    UCHAR buf[64];
    VAG_NPT_WRITER w;
    if (!r || !r->open) return FALSE;
    ++g_perf.drawCmds;
    WInit(&w, buf, sizeof(buf), VAG_NPT_COM(VAG_NPT_IFACE_D3D11_CTX, 5),
          0, r->ctxObjId);
    WU32(&w, indexCount);
    WU32(&w, startIndex);
    WU32(&w, (ULONG)baseVertex);
    return RingAsync(r, &w);
}
