"""Exercise XP readback failure reporting without loading the kernel display DLL."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1]


def definition(source, name):
    match = re.search(rf"(?m)^static [^\n]+\b{re.escape(name)}\(", source)
    if match is None:
        raise AssertionError(f"Missing production helper: {name}")
    end = source.index("\n}", source.index("{", match.start()))
    return source[match.start():end + 2] + "\n"


class XpReadbackErrorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = (SOURCE / "drivers/xp-vbe/vagdd.c").read_text()

    def test_lock_rejects_failed_sync_before_exposing_or_dirtying_cpu_backing(self):
        lock = definition(self.source, "VagDD_LockScoped")
        guard = (
            r"if \(ctx->nptRing.rtValid && ctx->nptRing.rtDirty &&\s+"
            r"!VagMetalSyncToPtr\(ctx, \(PUCHAR\)base, gbl->lPitch, VAG_READ_LOCK\)\) \{"
            r"\s*/\*.*?\*/\s*d->lpSurfData = NULL;"
            r"\s*d->ddRVal = DDERR_SURFACELOST;"
            r"\s*return DDHAL_DRIVER_HANDLED;\s*\}\s*"
            r"if \(!\(d->dwFlags & DDLOCK_READONLY\)\)"
        )
        self.assertEqual(len(re.findall(guard, lock, re.S)), 2)
        self.assertNotIn("(VOID)VagMetalSyncToPtr", lock)

    def test_dp2_reports_failed_blit_at_actual_command_offset(self):
        parser = definition(self.source, "VagD3D_DrawPrimitives2Impl")
        cases = parser.split("case VAG_DP2OP_BLT:", 1)[1].split("case VAG_DP2OP_COLORFILL:", 1)[0]
        self.assertIn("case VAG_DP2OP_SURFACEBLT:", cases)
        self.assertRegex(
            cases,
            r"hr = VagDp2Blt\(ctx, b\);\s*if \(hr != DD_OK\) \{\s*"
            r"d->dwErrorOffset = cmdOff;\s*d->ddrval = hr;\s*"
            r"return DDHAL_DRIVER_HANDLED;\s*\}\s*"
            r"if \(dst && dst->version != before\) VagDropMipChain\(dst\);",
        )

    def test_compiled_dp2_blit_failed_readback_does_not_copy(self):
        cc = shutil.which("clang") or shutil.which("cc")
        if cc is None:
            self.skipTest("A host C compiler is required for the blit fixture")
        fixture = r"""
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t ULONG, DWORD;
typedef int32_t LONG, HRESULT;
typedef uint64_t ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef unsigned char UCHAR, *PUCHAR;
typedef int BOOL;
typedef struct { LONG left, top, right, bottom; } RECT;
#define TRUE 1
#define FALSE 0
#define DD_OK 0
#define VAG_NPT_RT_POOL 2
#define DDSCAPS2_CUBEMAP 1
#define DDSCAPS2_VOLUME 2
#define VAG_READ_BLT 0
typedef struct { BOOL rtValid, rtDirty; } Slot;
typedef struct {
    BOOL open, devReady, rtValid, rtDirty;
    Slot rtPool[VAG_NPT_RT_POOL];
} Ring;
typedef struct { Ring nptRing; int ownerProcess, ddlcl; } VAG_D3D_CTX;
typedef struct {
    ULONG width, height, bc, dxgiFmt, bpp, caps2, version, mipCount;
    LONG pitch;
    ULONG_PTR fpVidMem;
    void *mipData;
    UCHAR pixels[16];
} VAG_SURF_ENTRY;
static VAG_SURF_ENTRY source, target;
static VAG_SURF_ENTRY *failed;
static unsigned syncCalls;
static ULONG g_bltDiag[16];
static struct { ULONGLONG count; } g_transfers[1];
static VAG_SURF_ENTRY *FindSurfaceOwnedScoped(int process, int ddlcl, DWORD handle) {
    (void)process; (void)ddlcl;
    return handle == 1 ? &source : handle == 2 ? &target : NULL;
}
static PUCHAR VagRtCpuPtr(VAG_SURF_ENTRY *s) { return s->pixels; }
static BOOL VagSyncRtForCpu(VAG_D3D_CTX *ctx, VAG_SURF_ENTRY *s, BOOL write, int kind) {
    (void)ctx; (void)write; (void)kind;
    ++syncCalls;
    return s != failed;
}
#define CopyBytesDD(dst, src, bytes) memcpy(dst, src, bytes)
/* Stub out unrelated GPU and compressed paths: this fixture forces the
 * exact production CPU-backed blit path with controllable sync results. */
static BOOL unused_gpu(int unused, ...) { (void)unused; return FALSE; }
#define VagFindGpuSurfViews(...) unused_gpu(0, __VA_ARGS__)
#define VagMetalEnsureTexture(...) unused_gpu(0, __VA_ARGS__)
#define VagNptCmdCopyResource(...) unused_gpu(0, __VA_ARGS__)
#define VagNptCmdCopyTex2dRegion(...) unused_gpu(0, __VA_ARGS__)
#define VagMetalStretchRect2d(...) unused_gpu(0, __VA_ARGS__)
#define VagCopyBC(...) (void)unused_gpu(0, __VA_ARGS__)
"""
        fixture += definition(self.source, "VagDp2Blt")
        fixture += r"""
int main(void) {
    VAG_D3D_CTX ctx = {0};
    DWORD blt[13] = {1, 0, 0, 2, 2, 0, 2, 0, 0, 2, 2, 0, 0};
    unsigned char sentinel[16];
    source.width = target.width = source.height = target.height = 2;
    source.bpp = target.bpp = 32;
    source.pitch = target.pitch = 8;
    memset(source.pixels, 0x5a, sizeof(source.pixels));
    memset(target.pixels, 0x23, sizeof(target.pixels));
    memcpy(sentinel, target.pixels, sizeof(sentinel));
    target.version = 7;

    /* A failed source readback must not copy or attempt destination sync. */
    failed = &source;
    assert(VagDp2Blt(&ctx, blt) == (HRESULT)0x88760827UL);
    assert(syncCalls == 1 && target.version == 7);
    assert(!memcmp(target.pixels, sentinel, sizeof(sentinel)));

    /* A failed destination readback also leaves CPU destination untouched. */
    failed = &target;
    syncCalls = 0;
    assert(VagDp2Blt(&ctx, blt) == (HRESULT)0x88760827UL);
    assert(syncCalls == 2 && target.version == 7);
    assert(!memcmp(target.pixels, sentinel, sizeof(sentinel)));

    /* Success must still perform the existing copy and version update. */
    failed = NULL;
    syncCalls = 0;
    assert(VagDp2Blt(&ctx, blt) == DD_OK);
    assert(syncCalls == 2 && target.version == 8);
    assert(!memcmp(target.pixels, source.pixels, sizeof(source.pixels)));

    /* Unchanged skip behavior for an unsupported subresource, absent surface,
     * mismatched format and short pitch. None should perform readback. */
    syncCalls = 0;
    blt[5] = 1;
    assert(VagDp2Blt(&ctx, blt) == DD_OK);
    blt[5] = 0;
    blt[0] = 3;
    assert(VagDp2Blt(&ctx, blt) == DD_OK);
    blt[0] = 1;
    target.bpp = 16;
    assert(VagDp2Blt(&ctx, blt) == DD_OK);
    target.bpp = 32;
    target.pitch = 7;
    assert(VagDp2Blt(&ctx, blt) == DD_OK);
    assert(syncCalls == 0 && target.version == 8);
    assert(!memcmp(target.pixels, source.pixels, sizeof(source.pixels)));
    return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="vag-xp-readback-") as tmp:
            path = Path(tmp)
            (path / "fixture.c").write_text(fixture)
            subprocess.run(
                [cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "fixture.c", "-o", "fixture"],
                cwd=path,
                check=True,
            )
            subprocess.run([str(path / "fixture")], check=True)


if __name__ == "__main__":
    unittest.main()
