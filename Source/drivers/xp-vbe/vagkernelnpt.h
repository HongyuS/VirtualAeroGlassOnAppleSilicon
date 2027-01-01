/* SPDX-License-Identifier: MIT
 * Kernel-mode Neptune bridge between vagdisp.dll -> vagvbe.sys -> xpnpt.sys.
 * Strict C89, WDK 7.1 compatible.
 */
#ifndef VAG_KERNEL_NPT_H
#define VAG_KERNEL_NPT_H

#define VAG_NPT_DEVICE L"\\Device\\VagXpNeptune"
#define VAG_NPT_VIDEO_IOCTL  CTL_CODE(FILE_DEVICE_VIDEO,   0x803, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define VAG_NPT_KERNEL_IOCTL CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
/* Private synchronous USERMEM snapshot: output is the IRP's buffered
 * bytes, never a pointer supplied by the caller. */
#define VAG_USERMEM_COPY_IOCTL CTL_CODE(FILE_DEVICE_VIDEO, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define VAG_USERMEM_COPY_MAX (256UL * 1024UL)
typedef struct _VAG_USERMEM_COPY_REQ {
    ULONG address;
    ULONG bytes;
} VAG_USERMEM_COPY_REQ;

#define VAG_NPT_MAX_SUBMIT_BYTES 3584UL
#define VAG_NPT_RING_CTL_MAX     128UL
#define VAG_NPT_MAX_KBLOBS       8UL

#define VAG_NPT_OP_PING          1UL
#define VAG_NPT_OP_CTX_CREATE    2UL
#define VAG_NPT_OP_CTX_DESTROY   3UL
#define VAG_NPT_OP_SUBMIT_3D     4UL
#define VAG_NPT_OP_KBLOB_CREATE  5UL
#define VAG_NPT_OP_KBLOB_DESTROY 6UL

typedef struct _VAG_NPT_REQ {
    ULONG op;
    ULONG ctxId;
    ULONG resId;
    ULONG size;
    ULONG wire;
    ULONG caps;
    ULONG hostmemSize;
    ULONG kvaLo;
    ULONG kvaHi;
    ULONG status;
    char  name[32];
} VAG_NPT_REQ;

typedef struct _VAG_NPT_SUBMIT_REQ {
    ULONG op;      /* VAG_NPT_OP_SUBMIT_3D */
    ULONG ctxId;
    ULONG bytes;
    ULONG pad;
    UCHAR data[VAG_NPT_MAX_SUBMIT_BYTES];
} VAG_NPT_SUBMIT_REQ;

#ifndef VAG_NPT_SUBMIT_RING_DEFINED
#define VAG_NPT_SUBMIT_RING_DEFINED
/* First 16 bytes match VAG_NPT_SUBMIT_REQ for small ring control commands. */
typedef struct _VAG_NPT_SUBMIT_RING {
    ULONG op;      /* VAG_NPT_OP_SUBMIT_3D */
    ULONG ctxId;
    ULONG bytes;
    ULONG pad;
    UCHAR data[VAG_NPT_RING_CTL_MAX];
} VAG_NPT_SUBMIT_RING;
#endif

#endif /* VAG_KERNEL_NPT_H */
