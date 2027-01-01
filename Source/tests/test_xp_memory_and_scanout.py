"""Host unit tests for XP VRAM accounting, owned surface lifecycle, and scanout invalidation."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1]


def definition(source, name):
    match = re.search(rf"(?m)^(?:static )?[^\n]+\b{re.escape(name)}\(", source)
    if match is None:
        raise AssertionError(f"Missing production function: {name}")
    end = source.index("\n}", source.index("{", match.start()))
    return source[match.start():end + 2] + "\n"


class XpMemoryAndScanoutTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.vagdd = (SOURCE / "drivers/xp-vbe/vagdd.c").read_text()
        cls.vagdisp = (SOURCE / "drivers/xp-vbe/vagdisp.c").read_text()
        cls.vagvbe = (SOURCE / "drivers/xp-vbe/vagvbe.c").read_text()
        cls.guard = (SOURCE / "drivers/xp-vbe/vagkernelnpt-miniport.c").read_text()
        cls.mode_hdr = (SOURCE / "drivers/xp-vbe/vagdisplaymode.h").read_text()
        cls.inf = (SOURCE / "drivers/xp-neptune/xpnpt.inf").read_text()
        cls.rc = (SOURCE / "drivers/xp-vbe/vagxp-version.rc").read_text()

    def test_version_and_revision_consistent(self):
        self.assertIn("DriverVer=01/01/2027,0.6.0.18", self.inf)
        self.assertIn("FILEVERSION 0,6,0,18", self.rc)
        self.assertIn("PRODUCTVERSION 0,6,0,18", self.rc)
        self.assertIn('"0.6.0.18"', self.rc)
        self.assertIn("static VAG_DETAIL g_detail = { 0x1145AUL };", self.vagdd)

    def test_aperture_ioctl_is_defined_guarded_and_bounds_checked(self):
        self.assertIn(
            "#define VAG_QUERY_APERTURE_IOCTL CTL_CODE(FILE_DEVICE_VIDEO, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)",
            self.mode_hdr,
        )
        self.assertIn("code == VAG_QUERY_APERTURE_IOCTL", self.guard)
        self.assertIn("irp->RequestorMode != KernelMode", self.guard)
        case_body = self.vagvbe.split("case VAG_QUERY_APERTURE_IOCTL:", 1)[1].split("break;", 1)[0]
        self.assertIn("!RequestPacket->OutputBuffer", case_body)
        self.assertIn("RequestPacket->OutputBufferLength < sizeof(ULONG)", case_body)
        self.assertIn("Ext->SharedApertureSize", case_body)

    def test_shutdown_skips_scanout_and_foreign_process_readback(self):
        shutdown = definition(self.vagdd, "VagMetalShutdown")
        self.assertIn("if (EngGetCurrentProcessId() == ctx->ownerProcess)", shutdown)
        self.assertGreaterEqual(shutdown.count("fpVidMem >= 0x10000UL"), 2)

    def test_disable_and_assert_mode_invalidate_scanouts_before_unmap_or_reset(self):
        disable = self.vagdisp.split("DisableSurface(DHPDEV handle)", 1)[1].split("\n}", 1)[0]
        self.assertLess(
            disable.index("VagDD_InvalidatePdevScanouts(handle)"),
            disable.index("IOCTL_VIDEO_UNMAP_VIDEO_MEMORY"),
        )
        assert_mode = self.vagdisp.split("AssertMode(DHPDEV handle, BOOL enable)", 1)[1].split("\n}", 1)[0]
        self.assertLess(
            assert_mode.index("VagDD_InvalidatePdevScanouts(handle)"),
            assert_mode.index("IOCTL_VIDEO_RESET_DEVICE"),
        )
        disable_dd = definition(self.vagdd, "VagDisableDirectDraw")
        self.assertLess(disable_dd.index("se->scanout = NULL;"), disable_dd.index("VagMetalShutdown(ctx);"))

    def test_d3d_buffer_callback_stays_on_runtime_usermem(self):
        create_buf = definition(self.vagdd, "VagDD_CreateD3DBuffer")
        self.assertIn("DDHAL_PLEASEALLOC_USERMEM", create_buf)
        self.assertNotIn("EngAllocPrivateUserMem", create_buf)

    def test_compiled_driver_memory_and_owned_surface_accounting(self):
        cc = shutil.which("clang") or shutil.which("cc")
        if cc is None:
            self.skipTest("A host C compiler is required for the C lifecycle fixture")
        fixture = r"""
#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int ULONG, DWORD;
typedef int LONG;
typedef size_t ULONG_PTR, FLATPTR;
typedef void VOID, *PVOID, *HANDLE, *HSEMAPHORE;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define APIENTRY
#define DD_OK 0UL
#define DDHAL_DRIVER_HANDLED 1UL
#define DDHAL_DRIVER_NOTHANDLED 0UL
#define DDSCAPS_NONLOCALVIDMEM 0x00004000UL
#define DDSCAPS_OVERLAY 0x00000080UL
#define DDSCAPS_PRIMARYSURFACE 0x00000200UL
#define DDSCAPS_TEXTURE 0x00001000UL
#define DDSCAPS_LOCALVIDMEM 0x10000000UL
#define VAG_SURFACE_ALLOC_MAX (128UL * 1024UL * 1024UL)
#define VAG_SURFACE_ALLOC_BUDGET (512UL * 1024UL * 1024UL)

typedef struct { DWORD dwCaps; } DDSCAPS;
typedef struct {
    FLATPTR fpVidMem;
    ULONG_PTR dwReserved1;
    DWORD dwUserMemSize;
} DD_SURFACE_GLOBAL;
typedef struct {
    DD_SURFACE_GLOBAL *lpGbl;
    DDSCAPS ddsCaps;
} DD_SURFACE_LOCAL, *PDD_SURFACE_LOCAL;
typedef struct {
    DDSCAPS DDSCaps;
    DWORD dwTotal;
    DWORD dwFree;
    DWORD ddRVal;
} *PDD_GETAVAILDRIVERMEMORYDATA, DD_GETAVAILDRIVERMEMORYDATA;

static HSEMAPHORE g_registryLock = (HSEMAPHORE)1;
static ULONG g_surfaceAllocBytes;
static ULONG g_driverPoolTotal;
static struct { ULONG owned, ownedKiB, peakKiB, allocFail; } g_detail;
static int g_liveAllocs;

static VOID EngAcquireSemaphore(HSEMAPHORE h) { assert(h == g_registryLock); }
static VOID EngReleaseSemaphore(HSEMAPHORE h) { assert(h == g_registryLock); }
static VOID EngFreePrivateUserMem(PDD_SURFACE_LOCAL lcl, PVOID p) {
    assert(lcl != NULL && p != NULL);
    --g_liveAllocs;
    free(p);
}
"""
        for fn in (
            "VagReserveOwnedBytes",
            "VagReleaseOwnedBytes",
            "VagNoteOwnedAlloc",
            "VagNoteOwnedFree",
            "VagFreeOwned",
            "VagDD_GetAvailDriverMemory",
        ):
            fixture += definition(self.vagdd, fn)
        fixture += r"""
int main(void) {
    const ULONG heapBytes = 3723008UL;
    const ULONG totalVram = 512UL * 1024UL * 1024UL;
    DD_GETAVAILDRIVERMEMORYDATA mem;
    DD_SURFACE_GLOBAL gbl;
    DD_SURFACE_LOCAL lcl;
    void *buf;

    memset(&mem, 0, sizeof(mem));
    memset(&gbl, 0, sizeof(gbl));
    memset(&lcl, 0, sizeof(lcl));
    lcl.lpGbl = &gbl;
    g_driverPoolTotal = totalVram - heapBytes;

    /* Nonlocal/overlay/primary queries must return 0/0 without double-counting. */
    mem.DDSCaps.dwCaps = DDSCAPS_NONLOCALVIDMEM | DDSCAPS_TEXTURE;
    assert(VagDD_GetAvailDriverMemory(&mem) == DDHAL_DRIVER_HANDLED);
    assert(mem.ddRVal == DD_OK && mem.dwTotal == 0 && mem.dwFree == 0);

    mem.DDSCaps.dwCaps = DDSCAPS_OVERLAY;
    assert(VagDD_GetAvailDriverMemory(&mem) == DDHAL_DRIVER_HANDLED);
    assert(mem.ddRVal == DD_OK && mem.dwTotal == 0 && mem.dwFree == 0);

    mem.DDSCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    assert(VagDD_GetAvailDriverMemory(&mem) == DDHAL_DRIVER_HANDLED);
    assert(mem.ddRVal == DD_OK && mem.dwTotal == 0 && mem.dwFree == 0);

    /* Local texture query reports pool total & free cleanly. */
    mem.DDSCaps.dwCaps = DDSCAPS_LOCALVIDMEM | DDSCAPS_TEXTURE;
    assert(VagDD_GetAvailDriverMemory(&mem) == DDHAL_DRIVER_HANDLED);
    assert(mem.ddRVal == DD_OK && mem.dwTotal == totalVram - heapBytes && mem.dwFree == totalVram - heapBytes);

    /* Oversized single allocation is rejected without altering accounting. */
    assert(!VagReserveOwnedBytes(VAG_SURFACE_ALLOC_MAX + 1UL));
    assert(g_surfaceAllocBytes == 0 && g_detail.owned == 0);

    /* Owned surface reservation updates reported free memory and owned counters. */
    assert(VagReserveOwnedBytes(65536UL));
    buf = malloc(65536UL);
    assert(buf != NULL);
    ++g_liveAllocs;
    gbl.fpVidMem = (FLATPTR)buf;
    gbl.dwReserved1 = (ULONG_PTR)buf;
    gbl.dwUserMemSize = 65536UL;
    VagNoteOwnedAlloc(65536UL);
    assert(g_surfaceAllocBytes == 65536UL && g_detail.owned == 1 && g_detail.ownedKiB == 64 && g_detail.peakKiB == 64);

    assert(VagDD_GetAvailDriverMemory(&mem) == DDHAL_DRIVER_HANDLED);
    assert(mem.dwFree == totalVram - heapBytes - 65536UL);

    /* VagFreeOwned releases memory, restores free VRAM, and is idempotent. */
    VagFreeOwned(&lcl);
    VagFreeOwned(&lcl);
    assert(g_liveAllocs == 0 && g_surfaceAllocBytes == 0 && g_detail.owned == 0 && g_detail.ownedKiB == 0);
    assert(gbl.fpVidMem == 0 && gbl.dwReserved1 == 0 && gbl.dwUserMemSize == 0);

    assert(VagDD_GetAvailDriverMemory(&mem) == DDHAL_DRIVER_HANDLED);
    assert(mem.dwFree == totalVram - heapBytes);

    /* Underflow saturation when used exceeds smaller configured pool. */
    g_driverPoolTotal = 1024UL;
    g_surfaceAllocBytes = 4096UL;
    assert(VagDD_GetAvailDriverMemory(&mem) == DDHAL_DRIVER_HANDLED);
    assert(mem.dwTotal == 1024UL && mem.dwFree == 0);
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="vag-xp-mem-") as tmp:
            path = Path(tmp)
            (path / "fixture.c").write_text(fixture)
            subprocess.run(
                [cc, "-std=c89", "-Wall", "-Wextra", "-Werror", "fixture.c", "-o", "fixture"],
                cwd=path,
                check=True,
            )
            subprocess.run([str(path / "fixture")], check=True)


if __name__ == "__main__":
    unittest.main()
