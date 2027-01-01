/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <winddi.h>
#include <ntddvdeo.h>
#include "vagcursor.h"
#include "vagdisplaymode.h"
#define IOCTL_VIDEO_VAGVBE_SET_CUSTOM_MODE CTL_CODE(FILE_DEVICE_VIDEO, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define VAG_TAG 'DgaV'
#define VAG_MAX_MODES 40

#ifndef QUERYESCSUPPORT
#define QUERYESCSUPPORT 8
#endif
#ifndef OPENGL_CMD
#define OPENGL_CMD 4352
#endif
#ifndef OPENGL_GETINFO
#define OPENGL_GETINFO 4353
#endif
#ifndef OPENGL_GETINFO_DRVNAME
#define OPENGL_GETINFO_DRVNAME 0
#endif

typedef struct {
    ULONG ulVersion;
    ULONG ulDriverVersion;
    WCHAR awch[MAX_PATH + 1];
} VAG_OPENGL_INFO;

typedef struct {
    HANDLE miniport;
    HDEV device;
    VIDEO_MODE_INFORMATION mode;
    HPALETTE palette;
    HSURF surface;
    VIDEO_MEMORY_INFORMATION memory;
    BOOL hardwarePointer;
    BOOL presentSync;
} VAG_PDEV;

/* The win32k-loaded DLL has no C runtime. */
static VOID ClearMemory(PVOID storage, SIZE_T bytes)
{
    volatile UCHAR *p = storage;
    while (bytes--) *p++ = 0;
}

static VOID CopyBytes(PVOID destination, const VOID *source, SIZE_T bytes)
{
    volatile UCHAR *out = destination;
    const UCHAR *in = source;
    while (bytes--) *out++ = *in++;
}

static BOOL VideoIo(HANDLE miniport, DWORD code, PVOID in, DWORD inBytes,
                    PVOID out, DWORD outBytes)
{
    DWORD returned;
    return EngDeviceIoControl(miniport, code, in, inBytes, out, outBytes,
                              &returned) == 0 && returned == outBytes;
}

static BOOL CursorIo(VAG_PDEV *pdev, VAG_CURSOR_COMMAND *command, DWORD bytes)
{
    return VideoIo(pdev->miniport, VAG_CURSOR_VIDEO_IOCTL, command, bytes, NULL, 0);
}

static VOID ClearPointer(VAG_PDEV *pdev)
{
    VAG_CURSOR_COMMAND command = { VAG_CURSOR_CLEAR, 0, 0, 0, 0, 0 };
    if (pdev->hardwarePointer) {
        CursorIo(pdev, &command, sizeof(command));
        pdev->hardwarePointer = FALSE;
    }
}

static BOOL ConvertPointer(VAG_CURSOR_SHAPE_DATA *shape, SURFOBJ *mask, SURFOBJ *color,
                           LONG hotX, LONG hotY, FLONG flags)
{
    LONG width, height, x, y;

    if (flags & SPS_ALPHA) {
        if (!color || color->iBitmapFormat != BMF_32BPP || !color->pvScan0) return FALSE;
        width = color->sizlBitmap.cx;
        height = color->sizlBitmap.cy;
    } else {
        if (color || !mask || mask->iBitmapFormat != BMF_1BPP || !mask->pvScan0 ||
            (mask->sizlBitmap.cy & 1)) return FALSE;
        width = mask->sizlBitmap.cx;
        height = mask->sizlBitmap.cy / 2;
    }
    if (width <= 0 || width > VAG_CURSOR_SIZE || height <= 0 || height > VAG_CURSOR_SIZE ||
        hotX < 0 || hotX >= width || hotY < 0 || hotY >= height) return FALSE;

    for (y = 0; y < height; ++y) {
        if (flags & SPS_ALPHA) {
            CopyBytes(shape->pixels[y], (const UCHAR *)color->pvScan0 + y * color->lDelta,
                      width * sizeof(ULONG));
        } else {
            const UCHAR *andRow = (const UCHAR *)mask->pvScan0 + y * mask->lDelta;
            const UCHAR *xorRow = andRow + height * mask->lDelta;
            for (x = 0; x < width; ++x) {
                UCHAR bit = (UCHAR)(0x80 >> (x & 7));
                BOOL keep = (andRow[x / 8] & bit) != 0;
                BOOL invert = (xorRow[x / 8] & bit) != 0;
                if (keep && invert) return FALSE;
                if (!keep) shape->pixels[y][x] = invert ? 0xffffffffUL : 0xff000000UL;
            }
        }
    }
    return TRUE;
}

static ULONG APIENTRY SetPointerShape(SURFOBJ *surface, SURFOBJ *mask, SURFOBJ *color,
                                     XLATEOBJ *xlate, LONG hotX, LONG hotY, LONG x,
                                     LONG y, RECTL *exclude, FLONG flags)
{
    VAG_PDEV *pdev = (VAG_PDEV *)surface->dhpdev;
    VAG_CURSOR_SHAPE_DATA *shape;
    BOOL accepted;

    UNREFERENCED_PARAMETER(xlate);
    UNREFERENCED_PARAMETER(exclude);
    if (!pdev) return SPS_DECLINE;
    if ((!mask && !color) ||
        (flags & ~(SPS_CHANGE | SPS_ANIMATESTART | SPS_ANIMATEUPDATE | SPS_ALPHA))) {
        ClearPointer(pdev);
        return SPS_DECLINE;
    }

    shape = EngAllocMem(FL_ZERO_MEMORY, sizeof(*shape), VAG_TAG);
    if (!shape) {
        ClearPointer(pdev);
        return SPS_DECLINE;
    }
    shape->command.operation = VAG_CURSOR_SHAPE;
    shape->command.x = x;
    shape->command.y = y;
    shape->command.hotX = hotX;
    shape->command.hotY = hotY;
    accepted = ConvertPointer(shape, mask, color, hotX, hotY, flags) &&
               CursorIo(pdev, &shape->command, sizeof(*shape));
    EngFreeMem(shape);
    if (!accepted) {
        ClearPointer(pdev);
        return SPS_DECLINE;
    }
    pdev->hardwarePointer = TRUE;
    return SPS_ACCEPT_NOEXCLUDE;
}

static VOID APIENTRY MovePointer(SURFOBJ *surface, LONG x, LONG y, RECTL *exclude)
{
    VAG_PDEV *pdev = (VAG_PDEV *)surface->dhpdev;
    VAG_CURSOR_COMMAND command = { VAG_CURSOR_MOVE, 0, 0, 0, 0, 0 };
    UNREFERENCED_PARAMETER(exclude);
    if (!pdev || !pdev->hardwarePointer) return;
    if (x == -1) command.operation = VAG_CURSOR_HIDE;
    command.x = x;
    command.y = y;
    CursorIo(pdev, &command, sizeof(command));
}

static BOOL IsDisplayMode(const VIDEO_MODE_INFORMATION *m)
{
    return m->Length == sizeof(*m) && m->VisScreenWidth && m->VisScreenHeight &&
           m->ScreenStride > 0 && m->NumberOfPlanes == 1 &&
           (m->BitsPerPlane == 16 || m->BitsPerPlane == 32) &&
           (m->AttributeFlags & (VIDEO_MODE_GRAPHICS | VIDEO_MODE_LINEAR)) ==
               (VIDEO_MODE_GRAPHICS | VIDEO_MODE_LINEAR) &&
           m->VisScreenWidth <= (ULONG)m->ScreenStride / (m->BitsPerPlane / 8);
}

static ULONG QueryModes(HANDLE miniport, VIDEO_MODE_INFORMATION *modes)
{
    VIDEO_NUM_MODES count;
    DWORD bytes;
    const DWORD capacity = VAG_MAX_MODES * sizeof(*modes);

    if (!VideoIo(miniport, IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES, NULL, 0,
                 &count, sizeof(count)) || count.NumModes > VAG_MAX_MODES ||
        count.ModeInformationLength != sizeof(*modes)) {
        return 0;
    }
    /* The custom-mode IOCTL may add a mode between the two queries. */
    if (EngDeviceIoControl(miniport, IOCTL_VIDEO_QUERY_AVAIL_MODES, NULL, 0,
                           modes, capacity, &bytes) != 0 ||
        bytes > capacity || bytes % sizeof(*modes) != 0) {
        return 0;
    }
    return bytes / sizeof(*modes);
}

static ULONG APIENTRY GetModes(HANDLE miniport, ULONG bytes, DEVMODEW *out)
{
    VIDEO_MODE_INFORMATION *modes;
    static const WCHAR name[] = L"vagdisp";
    ULONG count, i, written = 0;

    modes = EngAllocMem(0, VAG_MAX_MODES * sizeof(*modes), VAG_TAG);
    if (!modes) return 0;
    count = QueryModes(miniport, modes);
    for (i = 0; i < count; ++i) {
        const VIDEO_MODE_INFORMATION *m = &modes[i];
        if (!IsDisplayMode(m)) continue;
        if (out) {
            if (bytes - written < sizeof(*out)) break;
            ClearMemory(out, sizeof(*out));
            CopyMemory(out->dmDeviceName, name, sizeof(name));
            out->dmSpecVersion = DM_SPECVERSION;
            out->dmDriverVersion = 0x0100;
            out->dmSize = sizeof(*out);
            out->dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT |
                            DM_DISPLAYFLAGS | DM_DISPLAYFREQUENCY;
            out->dmBitsPerPel = m->BitsPerPlane;
            out->dmPelsWidth = m->VisScreenWidth;
            out->dmPelsHeight = m->VisScreenHeight;
            out->dmDisplayFrequency = m->Frequency;
            ++out;
        }
        written += sizeof(*out);
    }
    EngFreeMem(modes);
    return written;
}

static DHPDEV APIENTRY EnablePDEV(DEVMODEW *requested, LPWSTR logAddress,
                                ULONG patternCount, HSURF *patterns,
                                ULONG capsBytes, ULONG *caps, ULONG infoBytes,
                                DEVINFO *info, HDEV device, LPWSTR deviceName,
                                HANDLE miniport)
{
    VIDEO_MODE_INFORMATION *modes;
    const VIDEO_MODE_INFORMATION *m;
    GDIINFO gdi;
    DEVINFO dev;
    VAG_PDEV *pdev;
    ULONG i, count, dpi;

    UNREFERENCED_PARAMETER(logAddress);
    UNREFERENCED_PARAMETER(patternCount);
    UNREFERENCED_PARAMETER(patterns);
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(deviceName);

    modes = EngAllocMem(0, VAG_MAX_MODES * sizeof(*modes), VAG_TAG);
    if (!modes) return NULL;
    count = QueryModes(miniport, modes);
    for (i = 0; i < count; ++i) {
        m = &modes[i];
        if (IsDisplayMode(m) &&
            (!requested->dmBitsPerPel || requested->dmBitsPerPel == m->BitsPerPlane) &&
            (!requested->dmPelsWidth || requested->dmPelsWidth == m->VisScreenWidth) &&
            (!requested->dmPelsHeight || requested->dmPelsHeight == m->VisScreenHeight) &&
            (requested->dmDisplayFrequency <= 1 ||
             requested->dmDisplayFrequency == m->Frequency)) {
            break;
        }
    }
    if (i == count) {
        EngFreeMem(modes);
        return NULL;
    }
    pdev = EngAllocMem(FL_ZERO_MEMORY, sizeof(*pdev), VAG_TAG);
    if (pdev) pdev->mode = modes[i];
    EngFreeMem(modes);
    if (!pdev) return NULL;
    pdev->miniport = miniport;
    m = &pdev->mode;
    pdev->palette = EngCreatePalette(PAL_BITFIELDS, 0, NULL,
                                     m->RedMask, m->GreenMask, m->BlueMask);
    if (!pdev->palette) {
        EngFreeMem(pdev);
        return NULL;
    }

    ClearMemory(&gdi, sizeof(gdi));
    dpi = requested->dmLogPixels ? requested->dmLogPixels : 96;
    gdi.ulVersion = GDI_DRIVER_VERSION;
    gdi.ulTechnology = DT_RASDISPLAY;
    gdi.ulHorzSize = m->XMillimeter;
    gdi.ulVertSize = m->YMillimeter;
    gdi.ulHorzRes = m->VisScreenWidth;
    gdi.ulVertRes = m->VisScreenHeight;
    gdi.ulPanningHorzRes = m->VisScreenWidth;
    gdi.ulPanningVertRes = m->VisScreenHeight;
    gdi.cBitsPixel = m->BitsPerPlane;
    gdi.cPlanes = 1;
    gdi.ulNumColors = (ULONG)-1;
    gdi.ulLogPixelsX = dpi;
    gdi.ulLogPixelsY = dpi;
    gdi.ulDACRed = m->NumberRedBits;
    gdi.ulDACGreen = m->NumberGreenBits;
    gdi.ulDACBlue = m->NumberBlueBits;
    gdi.ulAspectX = 1;
    gdi.ulAspectY = 1;
    gdi.ulAspectXY = 1;
    gdi.xStyleStep = 1;
    gdi.yStyleStep = 1;
    gdi.denStyleStep = 3;
    gdi.ulVRefresh = m->Frequency;
    gdi.ulBltAlignment = 4;
    gdi.ulPrimaryOrder = PRIMARY_ORDER_CBA;
    gdi.ulHTPatternSize = HT_PATSIZE_4x4_M;
    gdi.ulHTOutputFormat = HT_FORMAT_32BPP;
    gdi.flHTFlags = HT_FLAG_ADDITIVE_PRIMS;
    gdi.ulPhysicalPixelCharacteristics = PPC_DEFAULT;
    gdi.ulPhysicalPixelGamma = 2200;
    CopyBytes(caps, &gdi, min(capsBytes, sizeof(gdi)));

    ClearMemory(&dev, sizeof(dev));
    dev.flGraphicsCaps = GCAPS_ASYNCMOVE;
    dev.flGraphicsCaps2 = GCAPS2_ALPHACURSOR;
    dev.iDitherFormat = m->BitsPerPlane == 16 ? BMF_16BPP : BMF_32BPP;
    dev.hpalDefault = pdev->palette;
    CopyBytes(info, &dev, min(infoBytes, sizeof(dev)));
    return (DHPDEV)pdev;
}

static VOID APIENTRY CompletePDEV(DHPDEV handle, HDEV device)
{
    ((VAG_PDEV *)handle)->device = device;
}

static VOID APIENTRY DisablePDEV(DHPDEV handle)
{
    VAG_PDEV *pdev = (VAG_PDEV *)handle;
    EngDeletePalette(pdev->palette);
    EngFreeMem(pdev);
}

static BOOL SetMode(VAG_PDEV *pdev, BOOL preserve)
{
    VIDEO_MODE request;
    request.RequestedMode = pdev->mode.ModeIndex;
    if (preserve) request.RequestedMode |= VIDEO_MODE_NO_ZERO_MEMORY;
    return VideoIo(pdev->miniport, IOCTL_VIDEO_SET_CURRENT_MODE, &request,
                   sizeof(request), NULL, 0);
}

/* Negotiated XP-only primary write boundary.  No guest wait or pixel heuristics. */
BOOL VagPresentSync(DHPDEV handle, ULONG op)
{
    VAG_PDEV *p=(VAG_PDEV*)handle;
    DWORD returned=0;
    if(!p || !p->presentSync)return FALSE;
    return EngDeviceIoControl(p->miniport,VAG_PRESENT_SYNC_IOCTL,&op,sizeof(op),NULL,0,&returned)==0;
}
static DHPDEV ScreenWrite(SURFOBJ *d)
{
    VAG_PDEV *p=d ? (VAG_PDEV*)d->dhpdev : NULL;
    if(!p || !p->presentSync || d->pvScan0!=p->memory.FrameBufferBase)return NULL;
    return VagPresentSync(d->dhpdev,3UL)?d->dhpdev:NULL;
}
static BOOL APIENTRY VAGAlpha(SURFOBJ*d,SURFOBJ*s,CLIPOBJ*c,XLATEOBJ*x,RECTL*dr,RECTL*sr,BLENDOBJ*b){DHPDEV p=ScreenWrite(d);BOOL ok=EngAlphaBlend(d,s,c,x,dr,sr,b);if(p)VagPresentSync(p,4UL);return ok;}
static BOOL APIENTRY VAGCopy(SURFOBJ*d,SURFOBJ*s,CLIPOBJ*c,XLATEOBJ*x,RECTL*r,POINTL*q){DHPDEV p=ScreenWrite(d);BOOL ok=EngCopyBits(d,s,c,x,r,q);if(p)VagPresentSync(p,4UL);return ok;}
static BOOL APIENTRY VAGBlt(SURFOBJ*d,SURFOBJ*s,SURFOBJ*m,CLIPOBJ*c,XLATEOBJ*x,RECTL*r,POINTL*q,POINTL*mp,BRUSHOBJ*b,POINTL*bp,ROP4 rop){DHPDEV p=ScreenWrite(d);BOOL ok=EngBitBlt(d,s,m,c,x,r,q,mp,b,bp,rop);if(p)VagPresentSync(p,4UL);return ok;}
extern VOID APIENTRY VagDD_InvalidatePdevScanouts(DHPDEV);

static VOID APIENTRY DisableSurface(DHPDEV handle)
{
    VAG_PDEV *pdev = (VAG_PDEV *)handle;
    VIDEO_MEMORY request;

    ClearPointer(pdev);
    VagDD_InvalidatePdevScanouts(handle);
    if(pdev->presentSync){VagPresentSync(handle,5UL);pdev->presentSync=FALSE;}
    if (pdev->surface) {
        EngDeleteSurface(pdev->surface);
        pdev->surface = NULL;
    }
    if (pdev->memory.VideoRamBase) {
        request.RequestedVirtualAddress = pdev->memory.VideoRamBase;
        VideoIo(pdev->miniport, IOCTL_VIDEO_UNMAP_VIDEO_MEMORY,
                &request, sizeof(request), NULL, 0);
        ClearMemory(&pdev->memory, sizeof(pdev->memory));
    }
}

static HSURF APIENTRY EnableSurface(DHPDEV handle)
{
    VAG_PDEV *pdev = (VAG_PDEV *)handle;
    const VIDEO_MODE_INFORMATION *m = &pdev->mode;
    VIDEO_MEMORY request;
    SIZEL size;

    request.RequestedVirtualAddress = NULL;
    if (!SetMode(pdev, FALSE) ||
        !VideoIo(pdev->miniport, IOCTL_VIDEO_MAP_VIDEO_MEMORY, &request,
                 sizeof(request), &pdev->memory, sizeof(pdev->memory))) {
        return NULL;
    }

    size.cx = m->VisScreenWidth;
    size.cy = m->VisScreenHeight;
    if (pdev->memory.FrameBufferBase &&
        m->VisScreenHeight <= pdev->memory.FrameBufferLength / (ULONG)m->ScreenStride) {
        ULONG format = m->BitsPerPlane == 16 ? BMF_16BPP : BMF_32BPP;
        pdev->surface = (HSURF)EngCreateBitmap(size, m->ScreenStride, format,
                                               BMF_TOPDOWN | BMF_NOZEROINIT,
                                               pdev->memory.FrameBufferBase);
        { ULONG op=0,cap=0;
          pdev->presentSync=VideoIo(pdev->miniport,VAG_PRESENT_SYNC_IOCTL,&op,sizeof(op),&cap,sizeof(cap)) && cap==VAG_PRESENT_SYNC_MAGIC;
        }
        if (pdev->surface && EngAssociateSurface(pdev->surface, pdev->device,
              pdev->presentSync ? (HOOK_ALPHABLEND | HOOK_COPYBITS | HOOK_BITBLT) : 0)) {
            return pdev->surface;
        }
    }
    DisableSurface(handle);
    return NULL;
}

static BOOL APIENTRY AssertMode(DHPDEV handle, BOOL enable)
{
    VAG_PDEV *pdev = (VAG_PDEV *)handle;
    if (enable) return SetMode(pdev, TRUE);
    ClearPointer(pdev);
    VagDD_InvalidatePdevScanouts(handle);
    return VideoIo(pdev->miniport, IOCTL_VIDEO_RESET_DEVICE, NULL, 0, NULL, 0);
}

static ULONG APIENTRY VagEscape(SURFOBJ *surface, ULONG escape, ULONG inBytes, PVOID in,
                                ULONG outBytes, PVOID out)
{
    if (escape == QUERYESCSUPPORT) {
        if (in && inBytes >= sizeof(ULONG)) {
            ULONG code = *(ULONG *)in;
            if (code == OPENGL_GETINFO || code == OPENGL_CMD || code == VAG_ESCAPE_CUSTOM_MODE || code == VAG_ESCAPE_CUSTOM_MODE_REFRESH) return 1;
        }
        return 0;
    }
    if (escape == VAG_ESCAPE_CUSTOM_MODE || escape == VAG_ESCAPE_CUSTOM_MODE_REFRESH) {
        VAG_PDEV *pdev;
        VAG_DISPLAY_MODE_REQUEST_EX req;
        ULONG expected = (escape == VAG_ESCAPE_CUSTOM_MODE_REFRESH) ? sizeof(req) : sizeof(VAG_DISPLAY_MODE_REQUEST);
        if (!surface || !surface->dhpdev || !in || inBytes != expected) return 0;
        pdev = (VAG_PDEV *)surface->dhpdev;
        ClearMemory(&req, sizeof(req));
        req.RefreshHz = 60;
        CopyBytes(&req, in, expected);
        if (req.Width < 640 || req.Width > 4096 || req.Height < 480 ||
            req.Height > 2160 || (req.BitsPerPel != 16 && req.BitsPerPel != 32) ||
            req.RefreshHz < 24 || req.RefreshHz > 240)
            return 0;
        return VideoIo(pdev->miniport, IOCTL_VIDEO_VAGVBE_SET_CUSTOM_MODE,
                       &req, sizeof(req), NULL, 0) ? 1 : 0;
    }
    if (escape == OPENGL_GETINFO) {
        if (in && inBytes >= sizeof(ULONG) && *(ULONG *)in == OPENGL_GETINFO_DRVNAME &&
            out && outBytes >= sizeof(VAG_OPENGL_INFO)) {
            VAG_OPENGL_INFO *info = (VAG_OPENGL_INFO *)out;
            static const WCHAR icdName[] = L"vaggl";
            ClearMemory(info, sizeof(*info));
            info->ulVersion = 2;
            info->ulDriverVersion = 1;
            CopyBytes(info->awch, icdName, sizeof(icdName));
            return 1;
        }
        return 0;
    }
    /* Production exports only fixed-size, pointer-free cumulative counters.
     * All other internal diagnostics are intentionally lab-only. */
    if (escape == 0x56414703UL && inBytes == 0) {
        extern ULONG VagGetStats(PVOID, ULONG);
        return VagGetStats(out, outBytes);
    }
#ifdef VAG_XP_LAB_ESCAPES
    if (escape == 0x5641471EUL && inBytes == 0) {
        extern ULONG VagGetRegistryDiag(PVOID, ULONG);
        return VagGetRegistryDiag(out, outBytes);
    }
    if (escape == 0x56414707UL) {
        extern ULONG VagGetPerf(PVOID, ULONG, PVOID, ULONG);
        return VagGetPerf(out, outBytes, in, inBytes);
    }
    if (escape == 0x5641470CUL) {
        extern ULONG VagGetTransferStats(PVOID, ULONG);
        return VagGetTransferStats(out, outBytes);
    }
    if (escape == 0x5641470DUL) {
        extern ULONG VagGetWaitStats(PVOID, ULONG);
        return VagGetWaitStats(out, outBytes);
    }
    if (escape == 0x5641470EUL) {
        extern ULONG VagSetOptFlags(PVOID, ULONG, PVOID, ULONG);
        return VagSetOptFlags(out, outBytes, in, inBytes);
    }
    if (escape == 0x56414709UL) {
        extern ULONG VagGetPerf2(PVOID, ULONG);
        return VagGetPerf2(out, outBytes);
    }
    if (escape == 0x5641470AUL && out && outBytes >= 32UL) {
        extern ULONG g_ffSkip[8];
        CopyBytes(out, g_ffSkip, 32UL);
        return 1;
    }
    if (escape == 0x5641470BUL && out && outBytes >= 32UL) {
        extern ULONG g_hudDiag[8];
        CopyBytes(out, g_hudDiag, 32UL);
        return 1;
    }
    if (escape == 0x5641470FUL && out && outBytes >= 64UL) {
        extern ULONG g_bltDiag[16];
        CopyBytes(out, g_bltDiag, 64UL);
        return 1;
    }
    if (escape == 0x56414710UL) {
        extern ULONG VagGetDp2Diag(PVOID, ULONG, PVOID, ULONG);
        return VagGetDp2Diag(out, outBytes, in, inBytes);
    }
    if (escape == 0x56414708UL && out && outBytes >= 128UL) {
        extern ULONG g_snapEx[32];
        CopyBytes(out, g_snapEx, 128UL);
        return 1;
    }
    if (escape == 0x56414706UL && out && outBytes >= 48UL) {
        extern ULONG g_snap2[12];
        CopyBytes(out, g_snap2, 48UL);
        return 1;
    }
    if (escape == 0x56414705UL && out && outBytes >= 32UL) {
        extern ULONG g_batchDiag[8];
        CopyBytes(out, g_batchDiag, 32UL);
        return 1;
    }
    if (escape == 0x56414704UL && out && outBytes >= 32UL) {
        extern ULONG g_bcDiag[8];
        CopyBytes(out, g_bcDiag, 32UL);
        return 1;
    }
    if (escape == 0x56414702UL && out && outBytes >= 32UL) {
        extern ULONG g_sm2Diag[8];
        CopyBytes(out, g_sm2Diag, 32UL);
        return 1;
    }
#endif /* VAG_XP_LAB_ESCAPES */
    if (escape == OPENGL_CMD) {
        return 0;
    }
    return 0;
}

extern BOOL APIENTRY VagGetDirectDrawInfo(DHPDEV, DD_HALINFO *, DWORD *, VIDEOMEMORY *, DWORD *, DWORD *);
extern BOOL APIENTRY VagEnableDirectDraw(DHPDEV, DD_CALLBACKS *, DD_SURFACECALLBACKS *, DD_PALETTECALLBACKS *);
extern VOID APIENTRY VagDisableDirectDraw(DHPDEV);

extern BOOL VagInitRegistry(VOID);
extern VOID VagShutdownRegistry(VOID);
static VOID APIENTRY VagDisableDriver(VOID) { VagShutdownRegistry(); }

static DRVFN functions[] = {
    { INDEX_DrvDisableDriver,       (PFN)VagDisableDriver },
    { INDEX_DrvEnablePDEV,          (PFN)EnablePDEV },
    { INDEX_DrvCompletePDEV,        (PFN)CompletePDEV },
    { INDEX_DrvDisablePDEV,         (PFN)DisablePDEV },
    { INDEX_DrvEnableSurface,       (PFN)EnableSurface },
    { INDEX_DrvDisableSurface,      (PFN)DisableSurface },
    { INDEX_DrvAssertMode,          (PFN)AssertMode },
    { INDEX_DrvGetModes,            (PFN)GetModes },
    { INDEX_DrvSetPointerShape,     (PFN)SetPointerShape },
    { INDEX_DrvMovePointer,         (PFN)MovePointer },
    { INDEX_DrvEscape,              (PFN)VagEscape },
    { INDEX_DrvAlphaBlend,          (PFN)VAGAlpha },
    { INDEX_DrvCopyBits,            (PFN)VAGCopy },
    { INDEX_DrvBitBlt,              (PFN)VAGBlt },
    { INDEX_DrvGetDirectDrawInfo,   (PFN)VagGetDirectDrawInfo },
    { INDEX_DrvEnableDirectDraw,    (PFN)VagEnableDirectDraw },
    { INDEX_DrvDisableDirectDraw,   (PFN)VagDisableDirectDraw }
};

BOOL APIENTRY DrvEnableDriver(ULONG version, ULONG bytes, DRVENABLEDATA *data)
{
    if (version < DDI_DRIVER_VERSION_NT5 || bytes < sizeof(*data) || !VagInitRegistry()) return FALSE;
    data->iDriverVersion = DDI_DRIVER_VERSION_NT5;
    data->c = sizeof(functions) / sizeof(functions[0]);
    data->pdrvfn = functions;
    return TRUE;
}
