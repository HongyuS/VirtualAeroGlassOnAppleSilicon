/*
 * vagvbe.c - Clean-room MIT Bochs VBE DISPI XDDM Video Miniport for Windows XP x86
 *
 * Copyright (c) 2026 Virtual Aero Glass Contributors
 * SPDX-License-Identifier: MIT
 *
 * Drives QEMU's standard PCI VGA adapter (-vga std, PCI\VEN_1234&DEV_1111)
 * paired with Windows XP's inbox 2D framebuffer display DLL (framebuf.dll).
 * Uses PCI BAR2 MMIO Bochs DISPI registers (BAR2 + 0x500) with fallback to
 * legacy Bochs DISPI I/O ports (0x01CE / 0x01CF) -- zero real-mode INT 10h calls.
 */

#include "videoprt_min.h"
#include "vagdisplaymode.h"
#ifdef VAG_XP_CURSOR
#define FILE_READ_ACCESS  1U
#define FILE_WRITE_ACCESS 2U
#include "vagcursor.h"
#include "vagkernelnpt.h"
LONG VagForwardCursor(ULONG adapter, PVOID buffer, ULONG bytes);
LONG VagForwardNeptune(PVOID inBuf, ULONG inLen, PVOID outBuf, ULONG outLen, PULONG outInfo);
VOID VagInstallVideoIoctlGuard(PVOID driverObject);
#endif

/* QEMU standard VGA PCI IDs (-vga std) and VirtIO-VGA-GL single-GPU IDs */
#define VAGVBE_PCI_VENDOR_ID            0x1234
#define VAGVBE_PCI_DEVICE_ID            0x1111
#define VAGVBE_VIRTIO_VENDOR_ID         0x1AF4
#define VAGVBE_VIRTIO_DEVICE_ID         0x1050

/* Bochs VBE DISPI registers */
#define VBE_DISPI_IOPORT_INDEX          0x01CE
#define VBE_DISPI_IOPORT_DATA           0x01CF
#define VBE_DISPI_MMIO_OFFSET           0x0500

#define VBE_DISPI_INDEX_ID              0x00
#define VBE_DISPI_INDEX_XRES            0x01
#define VBE_DISPI_INDEX_YRES            0x02
#define VBE_DISPI_INDEX_BPP             0x03
#define VBE_DISPI_INDEX_ENABLE          0x04
#define VBE_DISPI_INDEX_BANK            0x05
#define VBE_DISPI_INDEX_VIRT_WIDTH      0x06
#define VBE_DISPI_INDEX_VIRT_HEIGHT     0x07
#define VBE_DISPI_INDEX_X_OFFSET        0x08
#define VBE_DISPI_INDEX_Y_OFFSET        0x09
#define VBE_DISPI_INDEX_VIDEO_MEMORY_64K 0x0A

#define VBE_DISPI_ID0                   0xB0C0
#define VBE_DISPI_ID5                   0xB0C5

#define VBE_DISPI_DISABLED              0x00
#define VBE_DISPI_ENABLED               0x01
#define VBE_DISPI_8BIT_DAC              0x20
#define VBE_DISPI_LFB_ENABLED           0x40
#define VBE_DISPI_NOCLEARMEM            0x80

/* Private IOCTL allowing vag-agent-x86.exe to register a custom mode before
 * calling ChangeDisplaySettingsExW. Width is rounded down to a multiple of 8
 * to match QEMU hw/display/vga.c (r[VBE_DISPI_INDEX_XRES] &= ~7u). */
#define IOCTL_VIDEO_VAGVBE_SET_CUSTOM_MODE \
    CTL_CODE(FILE_DEVICE_VIDEO, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _VAGVBE_CUSTOM_MODE_REQ {
    ULONG Width;
    ULONG Height;
    ULONG BitsPerPel;
    ULONG RefreshHz; /* present only for the extended request */
} VAGVBE_CUSTOM_MODE_REQ, *PVAGVBE_CUSTOM_MODE_REQ;

typedef struct _VAGVBE_MODE_ENTRY {
    USHORT Width;
    USHORT Height;
    USHORT Bpp;
    USHORT Frequency; /* nominal mode metadata; DISPI has no Hz register */
} VAGVBE_MODE_ENTRY;

#define VAGVBE_MAX_ACCESS_RANGES        6
#define VAGVBE_MAX_MODES                40

typedef struct _VAGVBE_DEVICE_EXTENSION {
    PHYSICAL_ADDRESS FbPhysAddr;
    ULONG FbBarLength;
    ULONG VramSize;           /* actual VGA LFB, never the shared aperture */
    ULONG SharedApertureSize; /* reported adapter memory only */

    PVOID MmioBase;          /* Mapped PCI BAR2 (4 KiB), or NULL if I/O fallback */
    PVOID IoBase;            /* Mapped I/O port 0x01CE (2 ports), or NULL */
    BOOLEAN UseMmio;
    BOOLEAN PresentSync;
    PVOID SyncMmioBase; /* optional QEXT in actual BAR2, separate from DISPI fallback */

    ULONG ModeCount;
    ULONG DefaultModeCount;
    VAGVBE_MODE_ENTRY Modes[VAGVBE_MAX_MODES];

    ULONG CurrentModeIndex;
    BOOLEAN ModeSet;
    /* Separate from the mutable custom-mode slots and ModeSet. RESET
     * disables scanout without changing the layout of the BAR0 bytes. */
    USHORT LastWidth, LastHeight, LastBpp;
} VAGVBE_DEVICE_EXTENSION, *PVAGVBE_DEVICE_EXTENSION;

/* All widths are multiples of 8 (QEMU Bochs VBE DISPI requirement). */
static const VAGVBE_MODE_ENTRY g_DefaultModes[] = {
    /* 32-bit true color (BGRA8888) */
    {  640,  480, 32 },
    {  800,  600, 32 },
    { 1024,  768, 32 },
    { 1152,  864, 32 },
    { 1280,  720, 32 },
    { 1280,  800, 32 },
    { 1280,  960, 32 },
    { 1280, 1024, 32 },
    { 1360,  768, 32 },
    { 1368,  768, 32 },
    { 1440,  900, 32 },
    { 1512,  945, 32 },
    { 1512,  982, 32 },
    { 1600,  900, 32 },
    { 1600, 1200, 32 },
    { 1680, 1050, 32 },
    { 1728, 1080, 32 },
    { 1728, 1117, 32 },
    { 1920, 1080, 32 },
    { 1920, 1200, 32 },
    { 2048, 1152, 32 },
    { 2560, 1440, 32 },
    { 2560, 1600, 32 },
    /* 16-bit high color (RGB565) for legacy apps */
    {  640,  480, 16 },
    {  800,  600, 16 },
    { 1024,  768, 16 },
    { 1280,  800, 16 },
    { 1440,  900, 16 },
    { 1920, 1080, 16 },
};

static USHORT VagVbeReadReg(PVAGVBE_DEVICE_EXTENSION Ext, USHORT Index)
{
    if (Ext->UseMmio && Ext->MmioBase != NULL) {
        PUSHORT reg = (PUSHORT)((PUCHAR)Ext->MmioBase + VBE_DISPI_MMIO_OFFSET + ((ULONG)Index * 2));
        return VideoPortReadRegisterUshort(reg);
    }
    if (Ext->IoBase != NULL) {
        PUSHORT portIdx = (PUSHORT)Ext->IoBase;
        PUSHORT portDat = (PUSHORT)((PUCHAR)Ext->IoBase + 1);
        VideoPortWritePortUshort(portIdx, Index);
        return VideoPortReadPortUshort(portDat);
    }
    return 0;
}

static VOID VagVbeWriteReg(PVAGVBE_DEVICE_EXTENSION Ext, USHORT Index, USHORT Value)
{
    if (Ext->UseMmio && Ext->MmioBase != NULL) {
        PUSHORT reg = (PUSHORT)((PUCHAR)Ext->MmioBase + VBE_DISPI_MMIO_OFFSET + ((ULONG)Index * 2));
        VideoPortWriteRegisterUshort(reg, Value);
        return;
    }
    if (Ext->IoBase != NULL) {
        PUSHORT portIdx = (PUSHORT)Ext->IoBase;
        PUSHORT portDat = (PUSHORT)((PUCHAR)Ext->IoBase + 1);
        VideoPortWritePortUshort(portIdx, Index);
        VideoPortWritePortUshort(portDat, Value);
    }
}

static ULONG VagVbeModeBytes(USHORT Width, USHORT Height, USHORT Bpp)
{
    ULONG stride = (ULONG)Width * ((ULONG)Bpp / 8U);
    return stride * (ULONG)Height;
}

static VOID VagVbeBuildModeList(PVAGVBE_DEVICE_EXTENSION Ext)
{
    ULONG i;
    ULONG count = (ULONG)(sizeof(g_DefaultModes) / sizeof(g_DefaultModes[0]));
    Ext->ModeCount = 0;
    Ext->DefaultModeCount = 0;

    for (i = 0; i < count && Ext->ModeCount < (VAGVBE_MAX_MODES - 2); i++) {
        ULONG bytes = VagVbeModeBytes(g_DefaultModes[i].Width,
                                      g_DefaultModes[i].Height,
                                      g_DefaultModes[i].Bpp);
        if (bytes > 0 && bytes <= Ext->VramSize) {
            ULONG dst = Ext->ModeCount++;
            Ext->Modes[dst].Width = g_DefaultModes[i].Width;
            Ext->Modes[dst].Height = g_DefaultModes[i].Height;
            Ext->Modes[dst].Bpp = g_DefaultModes[i].Bpp;
            Ext->Modes[dst].Frequency = 60;
        }
    }
    Ext->DefaultModeCount = Ext->ModeCount;
}

static VOID VagVbeFillModeInfo(const VAGVBE_DEVICE_EXTENSION *Ext,
                               ULONG ModeIndex,
                               PVIDEO_MODE_INFORMATION Info)
{
    const VAGVBE_MODE_ENTRY *m = &Ext->Modes[ModeIndex];
    ULONG bpp = (ULONG)m->Bpp;
    ULONG stride = (ULONG)m->Width * (bpp / 8U);

    VideoPortZeroMemory(Info, sizeof(VIDEO_MODE_INFORMATION));
    Info->Length = sizeof(VIDEO_MODE_INFORMATION);
    Info->ModeIndex = ModeIndex;
    Info->VisScreenWidth = (ULONG)m->Width;
    Info->VisScreenHeight = (ULONG)m->Height;
    Info->ScreenStride = stride;
    Info->NumberOfPlanes = 1;
    Info->BitsPerPlane = bpp;
    Info->Frequency = m->Frequency ? m->Frequency : 60;
    /* Nominal 96 DPI physical dimensions in mm */
    Info->XMillimeter = ((ULONG)m->Width * 254U) / 960U;
    Info->YMillimeter = ((ULONG)m->Height * 254U) / 960U;

    if (bpp == 32) {
        Info->NumberRedBits = 8;
        Info->NumberGreenBits = 8;
        Info->NumberBlueBits = 8;
        Info->RedMask = 0x00FF0000U;
        Info->GreenMask = 0x0000FF00U;
        Info->BlueMask = 0x000000FFU;
    } else {
        Info->NumberRedBits = 5;
        Info->NumberGreenBits = 6;
        Info->NumberBlueBits = 5;
        Info->RedMask = 0x0000F800U;
        Info->GreenMask = 0x000007E0U;
        Info->BlueMask = 0x0000001FU;
    }

    Info->AttributeFlags = VIDEO_MODE_COLOR | VIDEO_MODE_GRAPHICS | VIDEO_MODE_LINEAR;
    Info->VideoMemoryBitmapWidth = (ULONG)m->Width;
    Info->VideoMemoryBitmapHeight = (ULONG)m->Height;
    Info->DriverSpecificAttributeFlags = 0;
}

static VOID VagVbeProgramMode(PVAGVBE_DEVICE_EXTENSION Ext,
                              const VAGVBE_MODE_ENTRY *Mode,
                              BOOLEAN NoClearMem)
{
    USHORT enableFlags = VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED | VBE_DISPI_8BIT_DAC;
    /* AssertMode(TRUE) requests preservation on ordinary reasserts, but
     * bytes written by a fullscreen 3D mode cannot be reinterpreted at
     * a different desktop pitch or pixel format after mode restore. In
     * that case DISPI clears the new visible extent before scanout. */
    if (NoClearMem && Ext->LastWidth == Mode->Width &&
        Ext->LastHeight == Mode->Height && Ext->LastBpp == Mode->Bpp) {
        enableFlags |= VBE_DISPI_NOCLEARMEM;
    }

    VagVbeWriteReg(Ext, VBE_DISPI_INDEX_ENABLE, VBE_DISPI_DISABLED);
    VagVbeWriteReg(Ext, VBE_DISPI_INDEX_XRES, Mode->Width);
    VagVbeWriteReg(Ext, VBE_DISPI_INDEX_YRES, Mode->Height);
    VagVbeWriteReg(Ext, VBE_DISPI_INDEX_BPP, Mode->Bpp);
    VagVbeWriteReg(Ext, VBE_DISPI_INDEX_VIRT_WIDTH, Mode->Width);
    VagVbeWriteReg(Ext, VBE_DISPI_INDEX_X_OFFSET, 0);
    VagVbeWriteReg(Ext, VBE_DISPI_INDEX_Y_OFFSET, 0);
    VagVbeWriteReg(Ext, VBE_DISPI_INDEX_ENABLE, enableFlags);
    Ext->LastWidth = Mode->Width;
    Ext->LastHeight = Mode->Height;
    Ext->LastBpp = Mode->Bpp;
}

static VOID VagVbeFreeMappedBases(PVAGVBE_DEVICE_EXTENSION Ext)
{
    if (Ext->SyncMmioBase && Ext->SyncMmioBase != Ext->MmioBase) VideoPortFreeDeviceBase(Ext,Ext->SyncMmioBase);
    Ext->SyncMmioBase=NULL; Ext->PresentSync=FALSE;
    if (Ext->MmioBase != NULL) {
        VideoPortFreeDeviceBase(Ext, Ext->MmioBase);
        Ext->MmioBase = NULL;
    }
    if (Ext->IoBase != NULL) {
        VideoPortFreeDeviceBase(Ext, Ext->IoBase);
        Ext->IoBase = NULL;
    }
    Ext->UseMmio = FALSE;
}

static VP_STATUS VAG_STDCALL VagVbeFindAdapter(
    PVOID HwDeviceExtension,
    PVOID HwContext,
    PWSTR ArgumentString,
    PVIDEO_PORT_CONFIG_INFO ConfigInfo,
    PUCHAR Again)
{
    PVAGVBE_DEVICE_EXTENSION Ext = (PVAGVBE_DEVICE_EXTENSION)HwDeviceExtension;
    VIDEO_ACCESS_RANGE AccessRanges[VAGVBE_MAX_ACCESS_RANGES];
    ULONG VendorId = VAGVBE_PCI_VENDOR_ID;
    ULONG DeviceId = VAGVBE_PCI_DEVICE_ID;
    ULONG Slot = 0;
    VP_STATUS Status;
    ULONG i;
    BOOLEAN FoundFb = FALSE;
    BOOLEAN FoundMmio = FALSE;
    BOOLEAN IsVirtioVga = FALSE;
    PHYSICAL_ADDRESS MmioPhys, SyncPhys;
    ULONG MmioLen = 0, SyncMatches=0;
    USHORT DispiId;
    ULONG Vram64k;

    (void)HwContext;
    (void)ArgumentString;

    if (ConfigInfo == NULL || ConfigInfo->Length < sizeof(VIDEO_PORT_CONFIG_INFO)) {
        return ERROR_INVALID_PARAMETER;
    }

    VideoPortZeroMemory(Ext, sizeof(VAGVBE_DEVICE_EXTENSION));
    VideoPortZeroMemory(AccessRanges, sizeof(AccessRanges));
    MmioPhys.QuadPart = 0;
    SyncPhys.QuadPart=0;

    Status = VideoPortGetAccessRanges(
        Ext,
        0,
        NULL,
        VAGVBE_MAX_ACCESS_RANGES,
        AccessRanges,
        &VendorId,
        &DeviceId,
        &Slot);
    if (Status != NO_ERROR) {
        VideoPortZeroMemory(AccessRanges, sizeof(AccessRanges));
        VendorId = VAGVBE_VIRTIO_VENDOR_ID;
        DeviceId = VAGVBE_VIRTIO_DEVICE_ID;
        Slot = 0;
        Status = VideoPortGetAccessRanges(
            Ext,
            0,
            NULL,
            VAGVBE_MAX_ACCESS_RANGES,
            AccessRanges,
            &VendorId,
            &DeviceId,
            &Slot);
        if (Status == NO_ERROR) {
            IsVirtioVga = TRUE;
        }
    }
    if (Status != NO_ERROR) {
        VideoPortDebugPrint(Error, "vagvbe: VideoPortGetAccessRanges failed (%u)\n", Status);
        return Status;
    }

    /* On XP PnP, VideoPortGetAccessRanges ignores VendorId/DeviceId and returns
     * the PDO's BARs on the first call. Detect virtio-vga-gl by counting large
     * (>= 1 MiB) memory BARs: -vga std has 1 (BAR0 LFB), whereas virtio-vga-gl
     * has >= 2 (BAR0 LFB + BAR4 VirtIO hostmem). */
    {
        ULONG LargeMemBars = 0;
        for (i = 0; i < VAGVBE_MAX_ACCESS_RANGES; i++) {
            if (!AccessRanges[i].RangeInIoSpace &&
                AccessRanges[i].RangeLength >= 0x100000U) {
                LargeMemBars++;
            }
        }
        if (LargeMemBars >= 2) {
            IsVirtioVga = TRUE;
        }
    }

    Ext->SharedApertureSize = 0;
    if (IsVirtioVga) {
        ULONG candidate = 0;
        ULONG matches = 0;
        for (i = 0; i < VAGVBE_MAX_ACCESS_RANGES; i++) {
            ULONG size = AccessRanges[i].RangeLength;
            if (!AccessRanges[i].RangeInIoSpace &&
                (size == 0x04000000UL || size == 0x08000000UL || size == 0x10000000UL ||
                 size == 0x20000000UL || size == 0x40000000UL)) {
                candidate = size;
                matches++;
            }
        }
        if (matches == 1) Ext->SharedApertureSize = candidate;
    }
    for (i = 0; i < VAGVBE_MAX_ACCESS_RANGES; i++) {
        if (AccessRanges[i].RangeLength == 0 || AccessRanges[i].RangeInIoSpace) {
            continue;
        }
        if (IsVirtioVga) {
            if(AccessRanges[i].RangeLength == 0x4000UL){SyncPhys=AccessRanges[i].RangeStart;++SyncMatches;}
            /* Single-GPU virtio-vga-gl: BAR0 is 1..32 MiB VGA LFB (8 MiB),
             * BAR1 is 4 KiB Bochs VGA MMIO (+0x500 DISPI), BAR2 is 16 KiB
             * VirtIO PCI caps (skip!), BAR4 is 64 MiB+ VirtIO hostmem (skip!). */
            if (!FoundFb &&
                AccessRanges[i].RangeLength >= 0x100000U &&
                AccessRanges[i].RangeLength <= 0x2000000U) {
                Ext->FbPhysAddr = AccessRanges[i].RangeStart;
                Ext->FbBarLength = AccessRanges[i].RangeLength;
                FoundFb = TRUE;
            } else if (!FoundMmio &&
                       AccessRanges[i].RangeLength == 0x1000U) {
                MmioPhys = AccessRanges[i].RangeStart;
                MmioLen = AccessRanges[i].RangeLength;
                FoundMmio = TRUE;
            }
        } else if (AccessRanges[i].RangeLength >= 0x100000U) {
            /* BAR0: Linear framebuffer (>= 1 MiB); pick the largest memory BAR. */
            if (!FoundFb || AccessRanges[i].RangeLength > Ext->FbBarLength) {
                Ext->FbPhysAddr = AccessRanges[i].RangeStart;
                Ext->FbBarLength = AccessRanges[i].RangeLength;
                FoundFb = TRUE;
            }
        } else if (AccessRanges[i].RangeLength >= 0x1000U && AccessRanges[i].RangeLength <= 0x10000U) {
            /* BAR2: QEMU standard VGA 4 KiB MMIO register region */
            if (!FoundMmio) {
                MmioPhys = AccessRanges[i].RangeStart;
                MmioLen = AccessRanges[i].RangeLength;
                FoundMmio = TRUE;
            }
        }
    }

    if (!FoundFb) {
        VideoPortDebugPrint(Error, "vagvbe: linear framebuffer BAR0 not found\n");
        return ERROR_DEV_NOT_EXIST;
    }

    if (FoundMmio) {
        Ext->MmioBase = VideoPortGetDeviceBase(
            Ext,
            MmioPhys,
            MmioLen,
            VIDEO_MEMORY_SPACE_MEMORY);
        if (Ext->MmioBase != NULL) {
            Ext->UseMmio = TRUE;
        }
    }

    if (!Ext->UseMmio) {
        PHYSICAL_ADDRESS ioAddr;
        ioAddr.QuadPart = VBE_DISPI_IOPORT_INDEX;
        Ext->IoBase = VideoPortGetDeviceBase(
            Ext,
            ioAddr,
            4,
            VIDEO_MEMORY_SPACE_IO);
        if (Ext->IoBase == NULL) {
            VideoPortDebugPrint(Error, "vagvbe: failed to map BAR2 MMIO or DISPI I/O ports\n");
            return ERROR_DEV_NOT_EXIST;
        }
    }

    DispiId = VagVbeReadReg(Ext, VBE_DISPI_INDEX_ID);
    if (DispiId < VBE_DISPI_ID0 || DispiId > VBE_DISPI_ID5) {
        /* Try enabling ID5 negotiation on older Bochs BIOSes */
        VagVbeWriteReg(Ext, VBE_DISPI_INDEX_ID, VBE_DISPI_ID5);
        DispiId = VagVbeReadReg(Ext, VBE_DISPI_INDEX_ID);
    }
    if ((DispiId < VBE_DISPI_ID0 || DispiId > VBE_DISPI_ID5) && Ext->UseMmio) {
        PHYSICAL_ADDRESS ioAddr;
        /* Defense-in-depth: if BAR2 was not Bochs MMIO, fall back to DISPI I/O ports. */
        if (Ext->MmioBase != NULL) {
            VideoPortFreeDeviceBase(Ext, Ext->MmioBase);
            Ext->MmioBase = NULL;
        }
        Ext->UseMmio = FALSE;
        ioAddr.QuadPart = VBE_DISPI_IOPORT_INDEX;
        Ext->IoBase = VideoPortGetDeviceBase(
            Ext,
            ioAddr,
            4,
            VIDEO_MEMORY_SPACE_IO);
        if (Ext->IoBase != NULL) {
            DispiId = VagVbeReadReg(Ext, VBE_DISPI_INDEX_ID);
            if (DispiId < VBE_DISPI_ID0 || DispiId > VBE_DISPI_ID5) {
                VagVbeWriteReg(Ext, VBE_DISPI_INDEX_ID, VBE_DISPI_ID5);
                DispiId = VagVbeReadReg(Ext, VBE_DISPI_INDEX_ID);
            }
        }
    }
    if (DispiId < VBE_DISPI_ID0 || DispiId > VBE_DISPI_ID5) {
        VideoPortDebugPrint(Error, "vagvbe: unexpected Bochs DISPI ID 0x%04x\n", (ULONG)DispiId);
        VagVbeFreeMappedBases(Ext);
        return ERROR_DEV_NOT_EXIST;
    }

    /* Virtio-vga's 4KiB BAR1 is MSI-X, and old DISPI fallback may use ports.
     * Its 16KiB modern BAR2 includes QEXT at +0x600; map only the first page,
     * accept only the explicit negotiated magic, otherwise keep old behavior. */
    if(IsVirtioVga && SyncMatches==1UL){
        Ext->SyncMmioBase=VideoPortGetDeviceBase(Ext,SyncPhys,0x1000UL,VIDEO_MEMORY_SPACE_MEMORY);
        if(Ext->SyncMmioBase && VideoPortReadRegisterUlong((PULONG)((PUCHAR)Ext->SyncMmioBase+0x608))!=VAG_PRESENT_SYNC_MAGIC){
            VideoPortFreeDeviceBase(Ext,Ext->SyncMmioBase);Ext->SyncMmioBase=NULL;
        }
    } else if(!IsVirtioVga && Ext->UseMmio) Ext->SyncMmioBase=Ext->MmioBase;

    Vram64k = (ULONG)VagVbeReadReg(Ext, VBE_DISPI_INDEX_VIDEO_MEMORY_64K);
    if (Vram64k > 0) {
        ULONG reported = Vram64k * 65536U;
        Ext->VramSize = (reported < Ext->FbBarLength) ? reported : Ext->FbBarLength;
    } else {
        Ext->VramSize = Ext->FbBarLength;
    }

    VagVbeBuildModeList(Ext);
    if (Ext->ModeCount == 0) {
        VideoPortDebugPrint(Error, "vagvbe: VRAM too small (%u bytes)\n", Ext->VramSize);
        VagVbeFreeMappedBases(Ext);
        return ERROR_DEV_NOT_EXIST;
    }

    ConfigInfo->NumEmulatorAccessEntries = 0;
    ConfigInfo->EmulatorAccessEntries = NULL;
    ConfigInfo->EmulatorAccessEntriesContext = 0;
    ConfigInfo->VdmPhysicalVideoMemoryAddress.QuadPart = 0;
    ConfigInfo->VdmPhysicalVideoMemoryLength = 0;
    ConfigInfo->HardwareStateSize = 0;

    /* Populate Display Properties -> Advanced -> Adapter hardware strings */
    {
        static WCHAR AdapterStr[] = L"Virtual Aero Glass Bochs VBE Display";
        static WCHAR ChipStr[] = L"QEMU Bochs VBE DISPI";
        static WCHAR DacStr[] = L"Internal 32-bit DAC";
        static WCHAR BiosStr[] = L"SeaBIOS VBE";
        /* DxDiag adapter memory is the configured Neptune shared-memory aperture,
         * not the physical VGA scanout LFB. Do not use this for allocation, mode
         * limits or VIDEOMEMORY heap bounds. */
        ULONG memBytes = Ext->SharedApertureSize ? Ext->SharedApertureSize : Ext->VramSize;

        VideoPortSetRegistryParameters(Ext, L"HardwareInformation.AdapterString",
                                       AdapterStr, sizeof(AdapterStr));
        VideoPortSetRegistryParameters(Ext, L"HardwareInformation.ChipType",
                                       ChipStr, sizeof(ChipStr));
        VideoPortSetRegistryParameters(Ext, L"HardwareInformation.DacType",
                                       DacStr, sizeof(DacStr));
        VideoPortSetRegistryParameters(Ext, L"HardwareInformation.BiosString",
                                       BiosStr, sizeof(BiosStr));
        VideoPortSetRegistryParameters(Ext, L"HardwareInformation.MemorySize",
                                       &memBytes, sizeof(memBytes));
    }

    if (Again != NULL) {
        *Again = 0;
    }

    VideoPortDebugPrint(Info, "vagvbe: ready (ID=0x%04x, MMIO=%u, VRAM=%u bytes, modes=%u)\n",
                        (ULONG)DispiId, (ULONG)Ext->UseMmio, Ext->VramSize, Ext->ModeCount);
    return NO_ERROR;
}

static BOOLEAN VAG_STDCALL VagVbeInitialize(PVOID HwDeviceExtension)
{
    (void)HwDeviceExtension;
    return TRUE;
}

static BOOLEAN VAG_STDCALL VagVbeStartIO(
    PVOID HwDeviceExtension,
    PVIDEO_REQUEST_PACKET RequestPacket)
{
    PVAGVBE_DEVICE_EXTENSION Ext = (PVAGVBE_DEVICE_EXTENSION)HwDeviceExtension;
    VP_STATUS Status = ERROR_INVALID_FUNCTION;
    ULONG_PTR Info = 0;

    switch (RequestPacket->IoControlCode) {
#ifdef VAG_XP_CURSOR
    case VAG_CURSOR_VIDEO_IOCTL:
        if (!Ext->FbPhysAddr.u.HighPart && Ext->FbPhysAddr.u.LowPart) {
            Status = VagForwardCursor(Ext->FbPhysAddr.u.LowPart, RequestPacket->InputBuffer,
                                      RequestPacket->InputBufferLength);
        }
        break;
    case VAG_NPT_VIDEO_IOCTL: {
        ULONG outInfo = 0;
        Status = VagForwardNeptune(RequestPacket->InputBuffer, RequestPacket->InputBufferLength,
                                    RequestPacket->OutputBuffer, RequestPacket->OutputBufferLength,
                                    &outInfo);
        Info = outInfo;
        break;
    }
#endif
    case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
        if (RequestPacket->OutputBufferLength < sizeof(VIDEO_NUM_MODES)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVIDEO_NUM_MODES num = (PVIDEO_NUM_MODES)RequestPacket->OutputBuffer;
            num->NumModes = Ext->ModeCount;
            num->ModeInformationLength = sizeof(VIDEO_MODE_INFORMATION);
            Info = sizeof(VIDEO_NUM_MODES);
            Status = NO_ERROR;
        }
        break;

    case IOCTL_VIDEO_QUERY_AVAIL_MODES:
        if (RequestPacket->OutputBufferLength < Ext->ModeCount * sizeof(VIDEO_MODE_INFORMATION)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVIDEO_MODE_INFORMATION modes = (PVIDEO_MODE_INFORMATION)RequestPacket->OutputBuffer;
            ULONG i;
            for (i = 0; i < Ext->ModeCount; i++) {
                VagVbeFillModeInfo(Ext, i, &modes[i]);
            }
            Info = Ext->ModeCount * sizeof(VIDEO_MODE_INFORMATION);
            Status = NO_ERROR;
        }
        break;

    case IOCTL_VIDEO_QUERY_CURRENT_MODE:
        if (RequestPacket->OutputBufferLength < sizeof(VIDEO_MODE_INFORMATION)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            ULONG idx = (Ext->CurrentModeIndex < Ext->ModeCount) ? Ext->CurrentModeIndex : 0;
            VagVbeFillModeInfo(Ext, idx, (PVIDEO_MODE_INFORMATION)RequestPacket->OutputBuffer);
            Info = sizeof(VIDEO_MODE_INFORMATION);
            Status = NO_ERROR;
        }
        break;

    case IOCTL_VIDEO_SET_CURRENT_MODE:
        if (RequestPacket->InputBufferLength < sizeof(VIDEO_MODE)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVIDEO_MODE req = (PVIDEO_MODE)RequestPacket->InputBuffer;
            ULONG modeIdx = req->RequestedMode & ~(VIDEO_MODE_NO_ZERO_MEMORY | VIDEO_MODE_MAP_MEM_LINEAR);
            BOOLEAN noZero = (req->RequestedMode & VIDEO_MODE_NO_ZERO_MEMORY) != 0;
            if (modeIdx >= Ext->ModeCount) {
                Status = ERROR_INVALID_PARAMETER;
            } else {
                VagVbeProgramMode(Ext, &Ext->Modes[modeIdx], noZero);
                Ext->CurrentModeIndex = modeIdx;
                Ext->ModeSet = TRUE;
                Status = NO_ERROR;
            }
        }
        break;

    case IOCTL_VIDEO_MAP_VIDEO_MEMORY:
        if (RequestPacket->InputBufferLength < sizeof(VIDEO_MEMORY) ||
            RequestPacket->OutputBufferLength < sizeof(VIDEO_MEMORY_INFORMATION)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVIDEO_MEMORY memReq = (PVIDEO_MEMORY)RequestPacket->InputBuffer;
            PVIDEO_MEMORY_INFORMATION memInfo = (PVIDEO_MEMORY_INFORMATION)RequestPacket->OutputBuffer;
            ULONG mapLen = Ext->VramSize;
            ULONG inIoSpace = VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_P6CACHE;
            PVOID virtAddr = memReq->RequestedVirtualAddress;

            Status = VideoPortMapMemory(Ext, Ext->FbPhysAddr, &mapLen, &inIoSpace, &virtAddr);
            if (Status != NO_ERROR) {
                mapLen = Ext->VramSize;
                inIoSpace = VIDEO_MEMORY_SPACE_MEMORY;
                virtAddr = memReq->RequestedVirtualAddress;
                Status = VideoPortMapMemory(Ext, Ext->FbPhysAddr, &mapLen, &inIoSpace, &virtAddr);
            }
            if (Status == NO_ERROR) {
                memInfo->VideoRamBase = virtAddr;
                memInfo->VideoRamLength = mapLen;
                memInfo->FrameBufferBase = virtAddr;
                memInfo->FrameBufferLength = mapLen;
                Info = sizeof(VIDEO_MEMORY_INFORMATION);
            }
        }
        break;

    case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY:
        if (RequestPacket->InputBufferLength < sizeof(VIDEO_MEMORY)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVIDEO_MEMORY memReq = (PVIDEO_MEMORY)RequestPacket->InputBuffer;
            Status = VideoPortUnmapMemory(Ext, memReq->RequestedVirtualAddress, NULL);
        }
        break;

    case IOCTL_VIDEO_SHARE_VIDEO_MEMORY:
        if (RequestPacket->InputBufferLength < sizeof(VIDEO_SHARE_MEMORY) ||
            RequestPacket->OutputBufferLength < sizeof(VIDEO_SHARE_MEMORY_INFORMATION)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVIDEO_SHARE_MEMORY vsm = (PVIDEO_SHARE_MEMORY)RequestPacket->InputBuffer;
            PVIDEO_SHARE_MEMORY_INFORMATION vsmi = (PVIDEO_SHARE_MEMORY_INFORMATION)RequestPacket->OutputBuffer;
            if (vsm->ViewOffset >= Ext->VramSize) {
                Status = ERROR_INVALID_PARAMETER;
            } else {
                ULONG maxLen = Ext->VramSize - vsm->ViewOffset;
                ULONG mapLen = vsm->ViewSize ? vsm->ViewSize : maxLen;
                if (mapLen > maxLen) {
                    Status = ERROR_INVALID_PARAMETER;
                } else {
                    PHYSICAL_ADDRESS phys = Ext->FbPhysAddr;
                    ULONG inIoSpace = VIDEO_MEMORY_SPACE_MEMORY |
                                      VIDEO_MEMORY_SPACE_USER_MODE |
                                      VIDEO_MEMORY_SPACE_P6CACHE;
                    /* VideoPortMapMemory reads the target process handle from *VirtualAddress. */
                    PVOID virtAddr = vsm->ProcessHandle;
                    phys.QuadPart += (LONGLONG)vsm->ViewOffset;
                    Status = VideoPortMapMemory(Ext, phys, &mapLen, &inIoSpace, &virtAddr);
                    if (Status != NO_ERROR) {
                        mapLen = vsm->ViewSize ? vsm->ViewSize : maxLen;
                        inIoSpace = VIDEO_MEMORY_SPACE_MEMORY |
                                    VIDEO_MEMORY_SPACE_USER_MODE;
                        virtAddr = vsm->ProcessHandle;
                        Status = VideoPortMapMemory(Ext, phys, &mapLen, &inIoSpace, &virtAddr);
                    }
                    if (Status == NO_ERROR) {
                        vsmi->SharedViewOffset = vsm->ViewOffset;
                        vsmi->SharedViewSize = mapLen;
                        vsmi->VirtualAddress = virtAddr;
                        Info = sizeof(VIDEO_SHARE_MEMORY_INFORMATION);
                    }
                }
            }
        }
        break;

    case IOCTL_VIDEO_UNSHARE_VIDEO_MEMORY:
        if (RequestPacket->InputBufferLength < sizeof(VIDEO_SHARE_MEMORY)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVIDEO_SHARE_MEMORY vsm = (PVIDEO_SHARE_MEMORY)RequestPacket->InputBuffer;
            Status = VideoPortUnmapMemory(Ext, vsm->RequestedVirtualAddress, vsm->ProcessHandle);
        }
        break;

    case IOCTL_VIDEO_RESET_DEVICE:
        VagVbeWriteReg(Ext, VBE_DISPI_INDEX_ENABLE, VBE_DISPI_DISABLED);
        Ext->ModeSet = FALSE;
        Status = NO_ERROR;
        break;

    case IOCTL_VIDEO_QUERY_COLOR_CAPABILITIES:
        if (RequestPacket->OutputBufferLength < sizeof(VIDEO_COLOR_CAPABILITIES)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVIDEO_COLOR_CAPABILITIES caps = (PVIDEO_COLOR_CAPABILITIES)RequestPacket->OutputBuffer;
            VideoPortZeroMemory(caps, sizeof(VIDEO_COLOR_CAPABILITIES));
            caps->Length = sizeof(VIDEO_COLOR_CAPABILITIES);
            caps->AttributeFlags = VIDEO_DEVICE_COLOR;
            caps->RedPhosphoreDecay = 0;
            caps->GreenPhosphoreDecay = 0;
            caps->BluePhosphoreDecay = 0;
            caps->WhiteChromaticity_x = 3127;
            caps->WhiteChromaticity_y = 3290;
            caps->WhiteChromaticity_Y = 0;
            caps->RedChromaticity_x = 6400;
            caps->RedChromaticity_y = 3300;
            caps->GreenChromaticity_x = 3000;
            caps->GreenChromaticity_y = 6000;
            caps->BlueChromaticity_x = 1500;
            caps->BlueChromaticity_y = 600;
            caps->WhiteGamma = 20000;
            caps->RedGamma = 20000;
            caps->GreenGamma = 20000;
            caps->BlueGamma = 20000;
            Info = sizeof(VIDEO_COLOR_CAPABILITIES);
            Status = NO_ERROR;
        }
        break;

    case IOCTL_VIDEO_SET_COLOR_REGISTERS:
        /* True-color / high-color direct RGB modes need no palette updates */
        Status = NO_ERROR;
        break;

    case VAG_PRESENT_SYNC_IOCTL:
        if (RequestPacket->InputBufferLength < sizeof(ULONG) || !Ext->SyncMmioBase) {
            Status = ERROR_INVALID_PARAMETER;
        } else {
            ULONG op = *(PULONG)RequestPacket->InputBuffer;
            PULONG cap = (PULONG)((PUCHAR)Ext->SyncMmioBase + 0x608);
            if (!op) Ext->PresentSync = VideoPortReadRegisterUlong(cap) == VAG_PRESENT_SYNC_MAGIC;
            if (!Ext->PresentSync || op > 5UL) {
                Status = ERROR_INVALID_PARAMETER;
            } else if (!op) {
                if (RequestPacket->OutputBufferLength < sizeof(ULONG)) Status = ERROR_INSUFFICIENT_BUFFER;
                else { *(PULONG)RequestPacket->OutputBuffer = VAG_PRESENT_SYNC_MAGIC; Info=sizeof(ULONG); Status=NO_ERROR; }
            } else {
                VideoPortWriteRegisterUlong((PULONG)((PUCHAR)Ext->SyncMmioBase + 0x60c),op);
                Status=NO_ERROR;
            }
        }
        break;

    case VAG_QUERY_APERTURE_IOCTL:
        if (!RequestPacket->OutputBuffer || RequestPacket->OutputBufferLength < sizeof(ULONG)) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            *(PULONG)RequestPacket->OutputBuffer = Ext->SharedApertureSize;
            Info = sizeof(ULONG);
            Status = NO_ERROR;
        }
        break;

    case IOCTL_VIDEO_VAGVBE_SET_CUSTOM_MODE:
        if (RequestPacket->InputBufferLength < sizeof(ULONG)*3) {
            Status = ERROR_INSUFFICIENT_BUFFER;
        } else {
            PVAGVBE_CUSTOM_MODE_REQ custom = (PVAGVBE_CUSTOM_MODE_REQ)RequestPacket->InputBuffer;
            ULONG w = custom->Width & ~7U;
            ULONG h = custom->Height;
            ULONG bpp = custom->BitsPerPel;
            ULONG hz = RequestPacket->InputBufferLength >= sizeof(*custom) ? custom->RefreshHz : 60;
            if (w < 640 || h < 480 || w > 4096 || h > 2160 ||
                (bpp != 16 && bpp != 32) || hz < 24 || hz > 240) {
                Status = ERROR_INVALID_PARAMETER;
            } else if (VagVbeModeBytes((USHORT)w, (USHORT)h, (USHORT)bpp) > Ext->VramSize) {
                Status = ERROR_NOT_ENOUGH_MEMORY;
            } else {
                ULONG slot, i;
                /* Return an existing mode without replacing the active mode. */
                slot = Ext->ModeCount;
                for (i = 0; i < Ext->ModeCount; ++i) {
                    if (Ext->Modes[i].Width == w && Ext->Modes[i].Height == h &&
                        Ext->Modes[i].Bpp == bpp && Ext->Modes[i].Frequency == hz) {
                        slot = i;
                        break;
                    }
                }
                if (slot == Ext->ModeCount) {
                    if (Ext->ModeCount < Ext->DefaultModeCount + 2 &&
                        Ext->ModeCount < VAGVBE_MAX_MODES) {
                        slot = Ext->ModeCount++;
                    } else {
                        /* Two reserved slots. Never overwrite the current mode,
                         * even if the requested new mode subsequently fails. */
                        slot = Ext->DefaultModeCount;
                        if (slot == Ext->CurrentModeIndex) ++slot;
                    }
                    Ext->Modes[slot].Width = (USHORT)w;
                    Ext->Modes[slot].Height = (USHORT)h;
                    Ext->Modes[slot].Bpp = (USHORT)bpp;
                    Ext->Modes[slot].Frequency = (USHORT)hz;
                }
                Status = NO_ERROR;
            }
        }
        break;

    default:
        Status = ERROR_INVALID_FUNCTION;
        break;
    }

    RequestPacket->StatusBlock->u.Status = Status;
    RequestPacket->StatusBlock->Information = Info;
    return TRUE;
}

static BOOLEAN VAG_STDCALL VagVbeResetHw(
    PVOID HwDeviceExtension,
    ULONG Columns,
    ULONG Rows)
{
    PVAGVBE_DEVICE_EXTENSION Ext = (PVAGVBE_DEVICE_EXTENSION)HwDeviceExtension;
    (void)Columns;
    (void)Rows;

    VagVbeWriteReg(Ext, VBE_DISPI_INDEX_ENABLE, VBE_DISPI_DISABLED);
    Ext->ModeSet = FALSE;
    /* Return FALSE so HAL resets the VGA controller into standard text mode */
    return FALSE;
}

static VP_STATUS VAG_STDCALL VagVbeGetPowerState(
    PVOID HwDeviceExtension,
    ULONG HwId,
    PVIDEO_POWER_MANAGEMENT VideoPowerControl)
{
    (void)HwDeviceExtension;
    (void)HwId;

    if (VideoPowerControl == NULL || VideoPowerControl->Length < sizeof(VIDEO_POWER_MANAGEMENT)) {
        return ERROR_INVALID_PARAMETER;
    }

    switch (VideoPowerControl->PowerState) {
    case VideoPowerOn:
    case VideoPowerStandBy:
    case VideoPowerSuspend:
    case VideoPowerOff:
    case VideoPowerHibernate:
    case VideoPowerShutdown:
        return NO_ERROR;
    default:
        return ERROR_INVALID_PARAMETER;
    }
}

static VP_STATUS VAG_STDCALL VagVbeSetPowerState(
    PVOID HwDeviceExtension,
    ULONG HwId,
    PVIDEO_POWER_MANAGEMENT VideoPowerControl)
{
    PVAGVBE_DEVICE_EXTENSION Ext = (PVAGVBE_DEVICE_EXTENSION)HwDeviceExtension;
    (void)HwId;

    if (VideoPowerControl == NULL || VideoPowerControl->Length < sizeof(VIDEO_POWER_MANAGEMENT)) {
        return ERROR_INVALID_PARAMETER;
    }

    if (VideoPowerControl->PowerState == VideoPowerOn) {
        if (Ext->ModeSet && Ext->CurrentModeIndex < Ext->ModeCount) {
            VagVbeProgramMode(Ext, &Ext->Modes[Ext->CurrentModeIndex], TRUE);
        }
    } else if (VideoPowerControl->PowerState == VideoPowerOff ||
               VideoPowerControl->PowerState == VideoPowerShutdown) {
        VagVbeWriteReg(Ext, VBE_DISPI_INDEX_ENABLE, VBE_DISPI_DISABLED);
    }

    return NO_ERROR;
}

static VP_STATUS VAG_STDCALL VagVbeGetVideoChildDescriptor(
    PVOID HwDeviceExtension,
    PVIDEO_CHILD_ENUM_INFO ChildEnumInfo,
    PVIDEO_CHILD_TYPE VideoChildType,
    PUCHAR pChildDescriptor,
    PULONG UId,
    PULONG pUnused)
{
    (void)HwDeviceExtension;
    (void)ChildEnumInfo;
    (void)VideoChildType;
    (void)pChildDescriptor;
    (void)UId;
    (void)pUnused;
    /* No fixed EDID monitor child so XP allows all modes without monitor clamping */
    return VIDEO_ENUM_NO_MORE_DEVICES;
}

ULONG VAG_STDCALL DriverEntry(PVOID Context1, PVOID Context2)
{
    VIDEO_HW_INITIALIZATION_DATA HwInitData;
    ULONG status;

    VideoPortZeroMemory(&HwInitData, sizeof(HwInitData));
    HwInitData.HwInitDataSize = sizeof(VIDEO_HW_INITIALIZATION_DATA);
    HwInitData.AdapterInterfaceType = PCIBus;
    HwInitData.HwFindAdapter = VagVbeFindAdapter;
    HwInitData.HwInitialize = VagVbeInitialize;
    HwInitData.HwStartIO = VagVbeStartIO;
    HwInitData.HwResetHw = VagVbeResetHw;
    HwInitData.HwGetPowerState = VagVbeGetPowerState;
    HwInitData.HwSetPowerState = VagVbeSetPowerState;
    HwInitData.HwGetVideoChildDescriptor = VagVbeGetVideoChildDescriptor;
    HwInitData.HwDeviceExtensionSize = sizeof(VAGVBE_DEVICE_EXTENSION);

    status = VideoPortInitialize(Context1, Context2, &HwInitData, NULL);
#ifdef VAG_XP_CURSOR
    if (status == NO_ERROR) VagInstallVideoIoctlGuard(Context1);
#endif
    return status;
}
