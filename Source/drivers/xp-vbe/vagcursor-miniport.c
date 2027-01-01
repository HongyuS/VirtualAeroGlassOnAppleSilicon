/* SPDX-License-Identifier: MIT */
#include <ntifs.h>
#include "vagcursor.h"

/* The endpoint is independent of the user-mode Neptune device and its owner.
 * Open it only for the duration of the request so the miniport holds nothing
 * across PnP, mode switches, or a failed/missing lower filter. */
LONG VagForwardCursor(ULONG adapter, PVOID buffer, ULONG bytes)
{
    OBJECT_ATTRIBUTES attributes;
    UNICODE_STRING name;
    IO_STATUS_BLOCK io;
    HANDLE handle;
    NTSTATUS status;

    if (bytes < sizeof(VAG_CURSOR_COMMAND) || bytes > sizeof(VAG_CURSOR_SHAPE_DATA))
        return 87; /* ERROR_INVALID_PARAMETER */
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return 1;

    ((VAG_CURSOR_COMMAND *)buffer)->adapter = adapter;
    RtlInitUnicodeString(&name, VAG_CURSOR_DEVICE);
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, NULL);
    status = ZwCreateFile(&handle, FILE_WRITE_DATA | SYNCHRONIZE, &attributes, &io,
                          NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                          FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(status)) return 1;
    status = ZwDeviceIoControlFile(handle, NULL, NULL, NULL, &io, VAG_CURSOR_KERNEL_IOCTL,
                                   buffer, bytes, NULL, 0);
    ZwClose(handle);
    return status == STATUS_SUCCESS ? 0 : 1;
}
