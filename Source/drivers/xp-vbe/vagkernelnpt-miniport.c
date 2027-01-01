/* SPDX-License-Identifier: MIT
 * Miniport forwarding helper: vagvbe.sys -> \Device\VagXpNeptune (xpnpt.sys).
 */
#include <ntifs.h>
#include "vagkernelnpt.h"
#include "vagcursor.h"
#include "vagdisplaymode.h"

/* HwStartIO receives a VIDEO_REQUEST_PACKET with no requestor identity.
 * Authenticate the original IRP before VideoPort lowers it to a VRP. Thread
 * PreviousMode is not equivalent (win32k may be serving a user syscall). */
static PDRIVER_DISPATCH VagVideoPortDeviceControl;

/* Stay in the requestor's address space: do not forward this operation
 * to the VideoPort worker or queue it. Input/output are one I/O-manager
 * SystemBuffer. Save the fixed-size request before replacing it with
 * the read-only snapshot. The user address is never treated as kernel VA. */
static NTSTATUS VagCopyUserMemory(PIRP irp, PIO_STACK_LOCATION stack)
{
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    VAG_USERMEM_COPY_REQ req;
    ULONG bytes = 0;
    PVOID buffer = irp->AssociatedIrp.SystemBuffer;

    if (irp->RequestorMode != KernelMode) {
        status = STATUS_ACCESS_DENIED;
    } else if (KeGetCurrentIrql() == PASSIVE_LEVEL && buffer &&
               IoGetRequestorProcess(irp) == PsGetCurrentProcess() &&
               stack->Parameters.DeviceIoControl.InputBufferLength == sizeof(req)) {
        RtlCopyMemory(&req, buffer, sizeof(req));
        if (req.address >= 0x10000UL && req.bytes &&
            req.bytes <= VAG_USERMEM_COPY_MAX &&
            req.bytes == stack->Parameters.DeviceIoControl.OutputBufferLength &&
            req.bytes <= 0xffffffffUL - req.address) {
            __try {
                ProbeForRead((const VOID *)(ULONG_PTR)req.address, req.bytes, 1);
                RtlCopyMemory(buffer, (const VOID *)(ULONG_PTR)req.address, req.bytes);
                bytes = req.bytes;
                status = STATUS_SUCCESS;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                status = GetExceptionCode();
            }
        }
    }
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = bytes;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS NTAPI VagGuardVideoDeviceControl(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    if (code == VAG_USERMEM_COPY_IOCTL) return VagCopyUserMemory(irp, stack);
    if ((code == VAG_NPT_VIDEO_IOCTL || code == VAG_CURSOR_VIDEO_IOCTL ||
         code == VAG_PRESENT_SYNC_IOCTL || code == VAG_QUERY_APERTURE_IOCTL) &&
        irp->RequestorMode != KernelMode) {
        irp->IoStatus.Status = STATUS_ACCESS_DENIED;
        irp->IoStatus.Information = 0;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_ACCESS_DENIED;
    }
    return VagVideoPortDeviceControl(device, irp);
}

/* DriverEntry installs once, after VideoPortInitialize sets its dispatch
 * table and before the PnP manager starts the adapter. */
VOID VagInstallVideoIoctlGuard(PVOID driverObject)
{
    PDRIVER_OBJECT driver = driverObject;
    VagVideoPortDeviceControl = driver->MajorFunction[IRP_MJ_DEVICE_CONTROL];
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = VagGuardVideoDeviceControl;
}

LONG VagForwardNeptune(PVOID inBuf, ULONG inLen, PVOID outBuf, ULONG outLen, PULONG outInfo)
{
    OBJECT_ATTRIBUTES attributes;
    UNICODE_STRING name;
    IO_STATUS_BLOCK io;
    HANDLE handle;
    NTSTATUS status;

    ULONG op;
    if (outInfo) *outInfo = 0;
    if (!inBuf || inLen < sizeof(ULONG)) return 87; /* ERROR_INVALID_PARAMETER */
    op = *(ULONG *)inBuf;
    if (op == VAG_NPT_OP_SUBMIT_3D) {
        VAG_NPT_SUBMIT_REQ *req = inBuf;
        if (inLen < 16 || req->bytes < 4 || req->bytes > VAG_NPT_MAX_SUBMIT_BYTES ||
            (req->bytes & 3) || req->bytes != inLen - 16 ||
            (outLen != 0 && (outLen != inLen || !outBuf))) return 87;
    } else if (op >= VAG_NPT_OP_PING && op <= VAG_NPT_OP_KBLOB_DESTROY) {
        if (inLen != sizeof(VAG_NPT_REQ) ||
            (outLen != 0 && (outLen != sizeof(VAG_NPT_REQ) || !outBuf))) return 87;
    } else {
        return 87;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return 1;

    RtlInitUnicodeString(&name, VAG_NPT_DEVICE);
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, NULL);
    status = ZwCreateFile(&handle, FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE,
                          &attributes, &io, NULL, 0,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(status)) return 2; /* ERROR_FILE_NOT_FOUND */

    RtlZeroMemory(&io, sizeof(io));
    status = ZwDeviceIoControlFile(handle, NULL, NULL, NULL, &io,
                                   VAG_NPT_KERNEL_IOCTL,
                                   inBuf, inLen, outBuf, outLen);
    ZwClose(handle);
    if (outInfo && NT_SUCCESS(status)) *outInfo = (ULONG)io.Information;
    return NT_SUCCESS(status) ? 0 : 1;
}
