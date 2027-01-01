/* SPDX-License-Identifier: MIT
 * Zero-CRT, zero-float kernel-mode Neptune v2 ring client & D3D11 encoder
 * for vagdisp.dll (win32k.sys). Strict C89, WDK 7.1 compatible.
 */
#ifndef VAG_NPT_RING_H
#define VAG_NPT_RING_H

#define VAG_NPT_RING_BLOB_SIZE   2162688UL /* 0x210000 */
#define VAG_NPT_RING_HEAD_OFF    0UL
#define VAG_NPT_RING_TAIL_OFF    64UL
#define VAG_NPT_RING_STATUS_OFF  128UL
#define VAG_NPT_RING_EXTRA_OFF   192UL
#define VAG_NPT_RING_EXTRA_SIZE  4UL
#define VAG_NPT_RING_WA_OFF      196UL
#define VAG_NPT_RING_BUF_OFF     256UL
#define VAG_NPT_RING_BUF_SIZE    2097152UL /* 0x200000 */
#define VAG_NPT_RING_BUF_MASK    (VAG_NPT_RING_BUF_SIZE - 1UL)
#define VAG_NPT_RING_REPLY_OFF   2097408UL /* 0x200100 */
#define VAG_NPT_RING_REPLY_SIZE  32768UL
#define VAG_NPT_RING_ID          1UL
#define VAG_NPT_MAX_BLOB_BYTES   (16UL * 1024UL * 1024UL)

#define VAG_NPT_RING_STATUS_IDLE_BIT  1UL
#define VAG_NPT_RING_STATUS_FATAL_BIT 2UL
#define VAG_NPT_WA_FLAGS_PRESENT      0x80000000UL

#define VAG_NPT_CMD_FLAG_REPLY        1UL
#define VAG_NPT_MAP_ACCESS_READ       1UL

#define VAG_NPT_CMD_SET_REPLY_STREAM  0x00000000UL
#define VAG_NPT_CMD_RING_CREATE       0x00010000UL
#define VAG_NPT_CMD_RING_DESTROY      0x00010001UL
#define VAG_NPT_CMD_RING_NOTIFY       0x00010002UL
#define VAG_NPT_CMD_COM_RELEASE       0x00020000UL
#define VAG_NPT_CMD_RESOURCE_UPDATE   0x00030000UL
#define VAG_NPT_CMD_RESOURCE_MAP      0x00030001UL
#define VAG_NPT_CMD_RESOURCE_UNMAP    0x00030002UL
#define VAG_NPT_CMD_D3D11_CREATE_DEV  0x02000000UL

#define VAG_NPT_IFACE_D3D11_DEV       87UL
#define VAG_NPT_IFACE_D3D11_CTX       76UL
#define VAG_NPT_COM(iface, method)    (0xFF000000UL | ((ULONG)(iface) << 8) | (ULONG)(method))

#define VAG_DXGI_FORMAT_R16G16B16A16_FLOAT 10UL
#define VAG_DXGI_FORMAT_R16G16B16A16_UNORM 11UL
#define VAG_DXGI_FORMAT_R8G8B8A8_SNORM     31UL
#define VAG_DXGI_FORMAT_R16G16_FLOAT       34UL
#define VAG_DXGI_FORMAT_R16G16_UNORM       35UL
#define VAG_DXGI_FORMAT_R32_FLOAT          41UL
#define VAG_DXGI_FORMAT_D24_UNORM_S8_UINT  45UL
#define VAG_DXGI_FORMAT_R8G8_SNORM         51UL
#define VAG_DXGI_FORMAT_R16_FLOAT          54UL
#define VAG_DXGI_FORMAT_D16_UNORM          55UL
#define VAG_DXGI_FORMAT_R16_UNORM          56UL
#define VAG_DXGI_FORMAT_B5G6R5_UNORM       85UL
#define VAG_DXGI_FORMAT_B5G5R5A1_UNORM     86UL
#define VAG_DXGI_FORMAT_B8G8R8A8_UNORM     87UL
#define VAG_DXGI_FORMAT_B4G4R4A4_UNORM     115UL
#define VAG_DXGI_FORMAT_R32G32B32A32_FLOAT 2UL
#define VAG_DXGI_FORMAT_R32G32B32_FLOAT    6UL
#define VAG_DXGI_FORMAT_R32G32_FLOAT       16UL
#define VAG_DXGI_FORMAT_R32_UINT           42UL
#define VAG_DXGI_FORMAT_R16_UINT           57UL
#define VAG_D3D11_USAGE_DEFAULT        0UL
#define VAG_D3D11_USAGE_STAGING        3UL
#define VAG_D3D11_BIND_VERTEX_BUFFER   1UL
#define VAG_D3D11_BIND_INDEX_BUFFER    2UL
#define VAG_D3D11_BIND_CONSTANT_BUFFER 4UL
#define VAG_D3D11_BIND_SHADER_RESOURCE 8UL
#define VAG_D3D11_BIND_RENDER_TARGET   0x20UL
#define VAG_D3D11_BIND_DEPTH_STENCIL   0x40UL
#define VAG_D3D11_CPU_ACCESS_READ      0x20000UL
#define VAG_D3D11_FILL_SOLID           3UL
#define VAG_D3D11_CULL_NONE            1UL
#define VAG_D3D11_PRIMITIVE_TRIANGLELIST 4UL
#define VAG_D3D_DRIVER_TYPE_HARDWARE   1UL
#define VAG_D3D_FEATURE_LEVEL_11_0     0xb000UL
#define VAG_D3D_FEATURE_LEVEL_10_1     0xa100UL
#define VAG_D3D11_SDK_VERSION          7UL

#ifndef VAG_NPT_SUBMIT_RING_DEFINED
#define VAG_NPT_SUBMIT_RING_DEFINED
#define VAG_NPT_RING_CTL_MAX 128UL
typedef struct _VAG_NPT_SUBMIT_RING {
    ULONG op;      /* VAG_NPT_OP_SUBMIT_3D */
    ULONG ctxId;
    ULONG bytes;
    ULONG pad;
    UCHAR data[VAG_NPT_RING_CTL_MAX];
} VAG_NPT_SUBMIT_RING;
#endif

#define VAG_NPT_TEX_CACHE 256 /* bounded FIFO, power of two */
typedef struct _VAG_NPT_TEX_ENTRY {
    ULONG     gen;
    ULONG     handle;
    ULONG     w;
    ULONG     h;
    ULONG     d;
    ULONG     bppBytes;
    ULONG     dxgiFmt;
    ULONG     versions[6];
    ULONG     faceGen[6];
    ULONG     texHash;
    ULONG     mipCount;
    ULONG     mipVersion;
    ULONGLONG texId;
    ULONGLONG srvId;
} VAG_NPT_TEX_ENTRY;

#define VAG_NPT_BUF_CACHE 512 /* bounded FIFO, power of two */
typedef struct _VAG_NPT_BUF_ENTRY {
    ULONG     gen;
    ULONG     version;
    ULONG     size;
    ULONG     bindFlags;
    ULONG     sampleHash;
    ULONGLONG bufId;
} VAG_NPT_BUF_ENTRY;

#define VAG_NPT_DS_CACHE 8 /* bounded FIFO, power of two */
typedef struct _VAG_NPT_DS_ENTRY {
    ULONG     gen;
    ULONG     handle;
    ULONG     w;
    ULONG     h;
    ULONG     dxgiFmt;
    ULONGLONG texId;
    ULONGLONG dsvId;
} VAG_NPT_DS_ENTRY;

#define VAG_NPT_DS_STATE_CACHE 16 /* bounded FIFO, power of two */
typedef struct _VAG_NPT_DS_DESC {
    ULONG depthEnable;
    ULONG depthWriteMask;
    ULONG depthFunc;
    ULONG stencilEnable;
    ULONG stencilReadMask;
    ULONG stencilWriteMask;
    ULONG frontFail;
    ULONG frontDepthFail;
    ULONG frontPass;
    ULONG frontFunc;
    ULONG backFail;
    ULONG backDepthFail;
    ULONG backPass;
    ULONG backFunc;
} VAG_NPT_DS_DESC;

#define VAG_NPT_RT_POOL 47 /* 1 active + 47 pooled = 48 cached RTs */
#define VAG_NPT_BLEND_CACHE 32 /* power of two */

typedef struct _VAG_NPT_RT_SLOT {
    ULONG     rtHandle;
    ULONG     rtGen;
    ULONG     rtW;
    ULONG     rtH;
    ULONG     rtBpp;
    ULONG     rtDxgiFmt;
    ULONGLONG rtTexId;
    ULONGLONG rtvId;
    ULONGLONG rtSrvId;
    ULONGLONG stgTexId;
    BOOL      rtValid;
    BOOL      rtDirty;
    ULONG     rtFpVidMem;
    ULONG     rtLastUse;
    BOOL      rtIsCubeView;
    UCHAR     rtCubeFace;
} VAG_NPT_RT_SLOT;

typedef struct _VAG_FLIP_SLOT {
    ULONGLONG stgTexId;
    ULONG     w;
    ULONG     h;
    ULONG     bpp;
    ULONG     dxgiFmt;
    ULONG     readResId;
    PUCHAR    readKva;
    ULONG     readSize;
    BOOL      inFlight;
    PUCHAR    dstFb;
    LONG      dstPitch;
} VAG_FLIP_SLOT;

#define VAG_FLIP_SLOTS 2UL

typedef struct _VAG_NPT_RING {
    BOOL      open;
    BOOL      devReady;
    BOOL      dead;
    ULONG     ctxId;
    HANDLE    miniport;

    ULONG     ringResId;
    ULONG     ringSize;
    PUCHAR    ringKva;
    volatile ULONG *head;
    volatile ULONG *tail;
    volatile ULONG *status;
    PUCHAR    ringBuf;
    PUCHAR    replyBuf;
    ULONG     curTail;

    ULONG     readResId;
    ULONG     readSize;
    PUCHAR    readKva;

    ULONGLONG devId;
    ULONGLONG ctxObjId;
    ULONGLONG nextObjId;
    ULONG     featureLevel;
    ULONG     workaroundFlags;

    ULONG     rtHandle;
    ULONG     rtGen;
    ULONG     rtW;
    ULONG     rtH;
    ULONG     rtBpp;            /* bytes per pixel: 2, 4, or 8 */
    ULONG     rtDxgiFmt;
    ULONGLONG rtTexId;
    ULONGLONG rtvId;
    ULONGLONG rtSrvId;          /* non-zero for zero-copy 2D RTT textures */
    ULONGLONG stgTexId;
    BOOL      rtIsCubeView;     /* owned by ctx->cubeRts; do not release in ring */
    UCHAR     rtCubeFace;       /* 0..5 slice when rtIsCubeView */

    /* Minimal triangle pipeline (fixed DXBC + dynamic VB) */
    BOOL      pipelineReady;
    BOOL      rtValid;          /* Metal RT texture is authoritative */
    BOOL      rtDirty;          /* fpVidMem stale; sync before CPU access */
    ULONG     rtFpVidMem;       /* backing surface pointer for sync lookup */
    ULONG     rtLastUse;
    ULONG     rtUseSeq;
    VAG_NPT_RT_SLOT rtPool[VAG_NPT_RT_POOL]; /* pooled inactive RTs */
    ULONGLONG vbId;
    ULONGLONG vsId;
    ULONGLONG psId;
    ULONGLONG ilId;
    ULONGLONG rsId;

    /* Cached D3D11 state objects keyed by packed D3D9 state tuple */
    ULONG     blendNext;
    ULONG     blendCount;
    ULONGLONG blendId[VAG_NPT_BLEND_CACHE];
    ULONG     blendKey[VAG_NPT_BLEND_CACHE];
    ULONG     blendKey1[VAG_NPT_BLEND_CACHE];
    ULONG     rsNext;
    ULONG     rsCount;
    ULONGLONG rsStateId[4];
    ULONG     rsKey[4];
    LONG      rsBias[4];
    ULONG     rsSlope[4];

    /* Textured / alpha-tested pixel shader pipeline */
    ULONGLONG psVarId[24];      /* [mode * 8 + alphaFunc] */
    ULONGLONG psCbId;
    ULONG     psCbRef;
    BOOL      psCbValid;
    VAG_NPT_TEX_ENTRY texCache[VAG_NPT_TEX_CACHE];
    ULONG     texNext;
    VAG_NPT_BUF_ENTRY bufCache[VAG_NPT_BUF_CACHE];
    ULONG     bufNext;
    VAG_NPT_DS_ENTRY dsCache[VAG_NPT_DS_CACHE];
    ULONG     dsNext;
    ULONGLONG dsStateId[VAG_NPT_DS_STATE_CACHE];
    ULONG     dsStateKey0[VAG_NPT_DS_STATE_CACHE];
    ULONG     dsStateKey1[VAG_NPT_DS_STATE_CACHE];
    ULONG     dsStateNext;
    ULONGLONG lastSrvId;
    ULONGLONG lastSampId;
    ULONGLONG sampId[16];
    ULONG     sampKey[16];
    ULONG     sampNext;
    ULONGLONG syncSrcId;
    ULONGLONG syncDstId;
    ULONGLONG stretchVbId;
    ULONGLONG stretchSampId;
    ULONG     stretchLastRect[6];
    BOOL      stretchLastValid;
    ULONG     pendingDraws;
    ULONG     pendingSwvpDraws;
    ULONG     pendingFfDraws;
    ULONGLONG pendingBytes;
    ULONG     lastPubTail;
    ULONG     curSyncTag;
    BOOL      inFlipRead;
    VAG_FLIP_SLOT flipSlots[VAG_FLIP_SLOTS];
    ULONG     flipSlotNext;

    /* Per-context D3D11 bound state cache (dedup redundant ring commands). */
    BOOL      boundRtvValid;
    ULONGLONG boundRtvId;
    ULONGLONG boundDsvId;
    BOOL      boundBlendValid;
    ULONGLONG boundBlendId;
    ULONG     boundBlendFactor;
    ULONG     boundBlendMask;
    BOOL      boundDsValid;
    ULONGLONG boundDsId;
    ULONG     boundStencilRef;
    BOOL      boundRsValid;
    ULONGLONG boundRsId;
    BOOL      boundScissorValid;
    LONG      boundScissor[4];
    BOOL      boundVpValid;
    ULONG     boundVp[4];
    BOOL      boundIlValid;
    ULONGLONG boundIlId;
    BOOL      boundTopoValid;
    ULONG     boundTopo;
    BOOL      boundVsValid;
    ULONGLONG boundVsId;
    BOOL      boundPsValid;
    ULONGLONG boundPsId;
    ULONGLONG boundVsCb[3];
    ULONGLONG boundPsCb[3];
    BOOL      boundVsCbValid[3];
    BOOL      boundPsCbValid[3];
    ULONGLONG boundSrv[16];
    BOOL      boundSrvValid[16];
    ULONGLONG boundSamp[16];
    BOOL      boundSampValid[16];
    ULONGLONG boundVsSrv[4];
    BOOL      boundVsSrvValid[4];
    ULONGLONG boundVsSamp[4];
    BOOL      boundVsSampValid[4];
    BOOL      boundVbValid[16];
    ULONGLONG boundVbId[16];
    ULONG     boundVbStride[16];
    ULONG     boundVbOffset[16];
    BOOL      boundIbValid;
    ULONGLONG boundIbId;
    ULONG     boundIbFmt;
    ULONG     boundIbOffset;
    BOOL      appliedRsValid;
    ULONG     appliedRsGen;
    ULONG     appliedDsvFmt;
    ULONG     appliedScissorOn;
    ULONG     appliedRtW;
    ULONG     appliedRtH;

    ULONG     metalClearOk;
    ULONG     metalFallback;
    ULONG     metalTriOk;
    ULONG     metalTriFallback;
    ULONG     ringWaitLoops;
} VAG_NPT_RING;

typedef struct _VAG_PERF {
    /* 0..15: geometry cache & rejection */
    ULONG cachedDraw, cachedIndexed, streamDraw, swvpDraw, ffDraw;
    ULONG rejNotListStrip, rejNoVb, rejNoBufBytes, rejNoFp, rejVbRange;
    ULONG rejNoIb, rejIbRange, rejBase, rejEnsureVb, rejEnsureIb;
    ULONG drawCmds;
    /* 16..27: upload traffic */
    ULONG bufCreate, bufUpdate, bufUpdateKiB;
    ULONG cbUpdate, cbUpdateKiB;
    ULONG texCreate, texUpdate, texUpdateKiB;
    ULONG streamUpload, streamUploadKiB;
    ULONG flushCalls, ringWaitOk;
    /* 28..35: sync & wait */
    ULONG syncOk, syncFail, flushWaitTimeout, ringWaitLoopsK;
    ULONG ringCloseCount, lastCloseReason, firstFailCode, firstFailArg;
    /* 36..47: lifecycle */
    ULONG rtCreate, rtRelease, rtSameHit;
    ULONG vsCreate, psCreate, ilCreate, blendCreate, rsCreate, sampCreate;
    ULONG comRelease, flipSameRt, flipDiffRt;
    /* 48..55: first failure context & state snapshot */
    ULONG firstFailRingStatus, firstFailAtDraw, firstFailAtFlip, flipReadFail;
    ULONG lightingRs, scEnRs, psCodeBytes, psTok0;
    /* 56..63: sync detail & buffer sizes */
    ULONG syncSrcFail, syncDstFail, syncMapFail, syncUnmapFail;
    ULONG syncRepType, syncRepRet, vbBufBytesSample, ibBufBytesSample;
} VAG_PERF;

typedef struct _VAG_PERF2 {
    ULONG rejLocked;
    ULONG rejNeverUnlocked;
    ULONG rejBadAddress;
    ULONG d3dBufLock;
    ULONG d3dBufUnlock;
    ULONG d3dBufDestroy;
    ULONG ffGpuCached;
    ULONG ffGpuStream;
    ULONG ffFallbackCpu;
    ULONG ffBatches;
    ULONG swvpBatches;
    ULONG streamBatches;
    ULONG bufCacheEvict;
    ULONG bufCacheReupload;
    ULONG stateSent;
    ULONG stateSkipped;
    ULONG syncFf;
    ULONG syncSwvp;
    ULONG syncStream;
    ULONG syncCached;
    ULONG waitSpaceLoopsK;
    ULONG waitSpaceTimeout;
    ULONG flushWaitTimeout;
    ULONG teardownTimeout;
    ULONGLONG ffBytes;
    ULONGLONG swvpBytes;
    ULONGLONG streamBytes;
    ULONGLONG cacheUploadBytes;
} VAG_PERF2;

typedef enum _VAG_WAIT_KIND {
    VAG_WAIT_OTHER = 0,
    VAG_WAIT_CREATE_VS,
    VAG_WAIT_CREATE_PS,
    VAG_WAIT_CREATE_IL,
    VAG_WAIT_CREATE_BUF,
    VAG_WAIT_CREATE_TEX,
    VAG_WAIT_CREATE_STATE,
    VAG_WAIT_SYNC_MAP,
    VAG_WAIT_SYNC_UNMAP,
    VAG_WAIT_FLIP_MAP,
    VAG_WAIT_FLIP_UNMAP,
    VAG_WAIT_OTHER_MAP,
    VAG_WAIT_OTHER_UNMAP,
    VAG_WAIT_SPACE,
    VAG_WAIT_NOTIFY,
    VAG_WAIT_COMPILE_PS,
    VAG_WAIT_COMPILE_VS,
    VAG_WAIT_IL_PREP,
    VAG_WAIT_PUBLISH_ONLY,
    VAG_WAIT_READ_COPY,
    VAG_WAIT_COUNT
} VAG_WAIT_KIND;

typedef struct _VAG_WAIT_STATS {
    ULONGLONG count;
    ULONGLONG ticks;
} VAG_WAIT_STATS;

typedef struct _VAG_CACHE_STATS {
    ULONG psHit;
    ULONG psMiss;
    ULONG psEvict;
    ULONG vsHit;
    ULONG vsMiss;
    ULONG vsEvict;
    ULONG vsReuseSig;
    ULONG ilHit;
    ULONG ilMiss;
    ULONG ilEvict;
    ULONG ffSyncOwn;
    ULONG ffSyncGlobal;
    ULONG ffSyncBytes;
    ULONG pubCount;
    ULONG pubNotify;
    ULONG surfHashHit;
} VAG_CACHE_STATS;

#define VAG_OPT_SHADER_CACHE 0x01UL
#define VAG_OPT_RING_PUBLISH 0x02UL
#define VAG_OPT_DECOUPLE_FF  0x04UL
#define VAG_OPT_SURF_HASH    0x08UL
#define VAG_OPT_PUBLISH_AGGR 0x10UL
#define VAG_OPT_DIRECT_FLIP  0x20UL
#define VAG_OPT_BIG_SYNC_CAP 0x40UL
#define VAG_OPT_ASYNC_FLIP   0x80UL
#define VAG_OPT_CUBE_RT      0x100UL
#define VAG_OPT_LEGACY_STREAM 0x200UL
#define VAG_OPT_OWNER_HASH   0x400UL
#define VAG_OPT_DEFAULT      0x7FFUL

extern VAG_PERF g_perf;
extern VAG_PERF2 g_perf2;
extern VAG_WAIT_STATS g_waits[VAG_WAIT_COUNT];
extern VAG_CACHE_STATS g_cacheStats;
/* Release packages have no writable optimization/timing switch. The
 * identical lab binary can still compare locked and owner-pinned lookups. */
#ifdef VAG_XP_LAB_ESCAPES
extern ULONG g_optFlags;
extern BOOL g_timeTransfers;
#else
static const ULONG g_optFlags = VAG_OPT_DEFAULT;
static const BOOL g_timeTransfers = FALSE;
#endif
VOID VagPerfFirstFail(ULONG code, ULONG arg, ULONG ringStatus);
VOID VagNptRecordWait(ULONG tag, LONGLONG start);

/* Zero-float IEEE-754 bit encoders */
ULONG VagByteToFloatBits(ULONG b);
ULONG VagUIntToFloatBits(ULONG v);

/* Low-level transport helpers (implemented in vagnptring.c) */
BOOL VagNptRingBlobCreate(HANDLE mp, ULONG ctxId, ULONG size, ULONG *outResId, PUCHAR *outKva);
BOOL VagNptRingBlobDestroy(HANDLE mp, ULONG resId);
BOOL VagNptRingSubmitCtl(HANDLE mp, ULONG ctxId, const UCHAR *data, ULONG len);

/* Ring lifecycle */
BOOL VagNptRingOpen(VAG_NPT_RING *r, HANDLE mp, ULONG ctxId, ULONG readBytes);
VOID VagNptRingClose(VAG_NPT_RING *r);
BOOL VagNptRingPublish(VAG_NPT_RING *r);
BOOL VagNptRingFlushWait(VAG_NPT_RING *r, ULONG maxLoops);

/* D3D11 backend commands over Neptune v2 ring */
VOID VagNptCmdRelease(VAG_NPT_RING *r, ULONGLONG objId);
BOOL VagNptCmdCreateDevice(VAG_NPT_RING *r, ULONG *outFl);
BOOL VagNptCmdCreateTex2d(VAG_NPT_RING *r, ULONG w, ULONG h, ULONG dxgiFmt,
                          ULONG usage, ULONG bindFlags, ULONG cpuAccess, BOOL cube, ULONGLONG *outId);
BOOL VagNptCmdCreateTex2dMips(VAG_NPT_RING *r, ULONG w, ULONG h, ULONG levels, ULONG dxgiFmt,
                              ULONG usage, ULONG bindFlags, ULONG cpuAccess, BOOL cube, ULONGLONG *outId);
BOOL VagNptCmdCreateTex3d(VAG_NPT_RING *r, ULONG w, ULONG h, ULONG d,
                          ULONG mips, ULONG dxgiFmt, ULONG usage,
                          ULONG bindFlags, ULONG cpuAccess, ULONG miscFlags,
                          ULONGLONG *outId);
BOOL VagNptCmdCreateRtv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId);
BOOL VagNptCmdCreateRtvCubeFace(VAG_NPT_RING *r, ULONGLONG texId, ULONG dxgiFmt,
                                ULONG mipSlice, ULONG face, ULONGLONG *outId);
BOOL VagNptCmdCreateDsv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId);
BOOL VagNptCmdCreateDsState(VAG_NPT_RING *r, const VAG_NPT_DS_DESC *desc, ULONGLONG *outId);
BOOL VagNptCmdOmSetDs(VAG_NPT_RING *r, ULONGLONG dsId, ULONG stencilRef);
BOOL VagNptCmdClearDsv(VAG_NPT_RING *r, ULONGLONG dsvId, ULONG flags,
                       ULONG depthBits, ULONG stencil);
BOOL VagNptCmdOmSetRt(VAG_NPT_RING *r, ULONGLONG rtvId, ULONGLONG dsvId);
BOOL VagNptCmdClearRtv(VAG_NPT_RING *r, ULONGLONG rtvId, const ULONG rgbaBits[4]);
BOOL VagNptCmdCopyResource(VAG_NPT_RING *r, ULONGLONG dstId, ULONGLONG srcId);
BOOL VagNptCmdCopyCubeFace(VAG_NPT_RING *r, ULONGLONG cubeId, ULONG face, ULONGLONG srcId);
BOOL VagNptCmdCopyCubeFaceToTex2d(VAG_NPT_RING *r, ULONGLONG dstTexId, ULONGLONG cubeId, ULONG face);
BOOL VagNptCmdFlush(VAG_NPT_RING *r);
BOOL VagNptCmdSyncGpu(VAG_NPT_RING *r);
/* D3D11 event fences: the ring reply for GetData reports GPU completion,
 * not merely that the host consumed the End command. */
BOOL VagNptCmdCreateEventQuery(VAG_NPT_RING *r, ULONGLONG *outId);
BOOL VagNptCmdEndEventQuery(VAG_NPT_RING *r, ULONGLONG id);
BOOL VagNptCmdPollEventQuery(VAG_NPT_RING *r, ULONGLONG id, BOOL *complete);

BOOL VagNptCmdMapReadTex2d(VAG_NPT_RING *r, ULONGLONG stgTexId,
                          ULONG w, ULONG h, ULONG bppBytes,
                          PUCHAR dstBase, LONG dstPitch);
BOOL VagNptCmdMapReadTex2dEx(VAG_NPT_RING *r, ULONGLONG stgTexId,
                            ULONG readResId, PUCHAR readKva, ULONG readSize,
                            ULONG w, ULONG h, ULONG bppBytes,
                            PUCHAR dstBase, LONG dstPitch);
BOOL VagNptCmdReadback(VAG_NPT_RING *r, PUCHAR dstBase, LONG dstPitch);
#define VAG_UPLOAD_RAW 0UL
#define VAG_UPLOAD_XRGB 1UL
#define VAG_UPLOAD_LUMINANCE 2UL
#define VAG_UPLOAD_BC 3UL
#define VAG_UPLOAD_L16 4UL
BOOL VagNptCmdUpdateTex2d(VAG_NPT_RING *r, ULONGLONG texId, ULONG w, ULONG h,
                          ULONG bppBytes, const UCHAR *src, LONG pitch,
                          ULONG slice, ULONG encoding);
BOOL VagNptCmdUpdateTex3dSlice(VAG_NPT_RING *r, ULONGLONG texId, ULONG subres,
                                ULONG w, ULONG h, ULONG zSlice, ULONG bppBytes,
                                const UCHAR *src, LONG pitch, ULONG encoding);
BOOL VagNptCmdCreateSrv(VAG_NPT_RING *r, ULONGLONG texId, ULONGLONG *outId);
BOOL VagNptCmdCreateSampler(VAG_NPT_RING *r, ULONG filter, ULONG addrU,
                            ULONG addrV, ULONG maxAniso, ULONG borderColor, BOOL noMip,
                            ULONGLONG *outId);
BOOL VagNptCmdPsSetSrv(VAG_NPT_RING *r, ULONG startSlot, ULONG count, ULONGLONG srvId);
BOOL VagNptCmdPsSetSampler(VAG_NPT_RING *r, ULONG startSlot, ULONG count,
                           ULONGLONG sampId);
BOOL VagNptCmdVsSetSrv(VAG_NPT_RING *r, ULONG startSlot, ULONG count, ULONGLONG srvId);
BOOL VagNptCmdVsSetSampler(VAG_NPT_RING *r, ULONG startSlot, ULONG count,
                           ULONGLONG sampId);
BOOL VagNptCmdCopyTex2dRegion(VAG_NPT_RING *r, ULONGLONG dstId, ULONG dstSub,
                              ULONG dstX, ULONG dstY,
                              ULONGLONG srcId, ULONG srcSub, const RECT *box);
BOOL VagNptCmdPsSetCb(VAG_NPT_RING *r, ULONG slot, ULONGLONG cbId);
BOOL VagNptCmdUpdateCb(VAG_NPT_RING *r, ULONGLONG cbId, const VOID *data, ULONG bytes);
BOOL VagNptCmdCreatePs(VAG_NPT_RING *r, const UCHAR *dxbc, ULONG len, ULONGLONG *outId);
BOOL VagNptCmdCreatePsVariant(VAG_NPT_RING *r, ULONG mode, ULONG func, ULONGLONG *outId);
BOOL VagNptCmdCreateCbBuffer(VAG_NPT_RING *r, ULONG bytes, ULONGLONG *outId);
BOOL VagNptCmdCreateBlendState(VAG_NPT_RING *r, ULONG enable, ULONG srcBlend,
                               ULONG destBlend, ULONG blendOp,
                               ULONG srcBlendAlpha, ULONG destBlendAlpha,
                               ULONG blendOpAlpha, ULONG writeMask,
                               ULONGLONG *outId);
BOOL VagNptCmdOmSetBlend(VAG_NPT_RING *r, ULONGLONG blendId,
                         ULONG blendFactorArgb, ULONG sampleMask);
BOOL VagNptCmdCreateRasterizerState(VAG_NPT_RING *r, ULONG fillMode, ULONG cullMode,
                                    ULONG scissorEnable, LONG depthBias, ULONG slopeBits, ULONGLONG *outId);
BOOL VagNptCmdRsSetScissor(VAG_NPT_RING *r, LONG left, LONG top,
                           LONG right, LONG bottom);

typedef struct _VAG_NPT_INPUT_ELEM {
    const char *semanticName;
    ULONG       semanticIndex;
    ULONG       format;
    ULONG       inputSlot;
    ULONG       alignedByteOffset;
    ULONG       inputSlotClass;
    ULONG       instanceDataStepRate;
} VAG_NPT_INPUT_ELEM;

/* Minimal triangle pipeline */
BOOL VagNptCmdCreatePipeline(VAG_NPT_RING *r);
BOOL VagNptCmdCreateBufferPublic(VAG_NPT_RING *r, ULONG bytes, ULONG usage,
                                 ULONG bindFlags, ULONG cpuAccess, ULONGLONG *outId);
BOOL VagNptCmdCreateVs(VAG_NPT_RING *r, const UCHAR *dxbc, ULONG len, ULONGLONG *outId);
BOOL VagNptCmdCreateIl(VAG_NPT_RING *r, const VAG_NPT_INPUT_ELEM *elems,
                       ULONG count, const VOID *sigDxbc, ULONG sigLen,
                       ULONGLONG *outId);
BOOL VagNptCmdVsSetCb(VAG_NPT_RING *r, ULONG slot, ULONGLONG cbId);
BOOL VagNptCmdIaSetIb(VAG_NPT_RING *r, ULONGLONG ibId, ULONG dxgiFmt, ULONG offset);
BOOL VagNptCmdDrawIndexed(VAG_NPT_RING *r, ULONG indexCount,
                          ULONG startIndex, LONG baseVertex);
BOOL VagNptCmdUpdateBuffer(VAG_NPT_RING *r, ULONGLONG resId, ULONG dstOff,
                           const VOID *data, ULONG bytes);
BOOL VagNptCmdIaSetIl(VAG_NPT_RING *r, ULONGLONG ilId);
BOOL VagNptCmdIaSetVb(VAG_NPT_RING *r, ULONG slot, ULONGLONG vbId,
                      ULONG stride, ULONG offset);
BOOL VagNptCmdIaSetTopology(VAG_NPT_RING *r, ULONG topology);
BOOL VagNptCmdVsSetShader(VAG_NPT_RING *r, ULONGLONG vsId);
BOOL VagNptCmdPsSetShader(VAG_NPT_RING *r, ULONGLONG psId);
BOOL VagNptCmdRsSetState(VAG_NPT_RING *r, ULONGLONG rsId);
BOOL VagNptCmdRsSetViewport(VAG_NPT_RING *r, ULONG x, ULONG y, ULONG w, ULONG h);
BOOL VagNptCmdDraw(VAG_NPT_RING *r, ULONG vertexCount, ULONG startVertex);

#endif /* VAG_NPT_RING_H */
