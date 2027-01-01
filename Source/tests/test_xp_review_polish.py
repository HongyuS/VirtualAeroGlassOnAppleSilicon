"""Guard upstream XP review contracts; actual guest/hardware behavior uses live tests."""
from pathlib import Path
import re
import unittest

SOURCE = Path(__file__).resolve().parents[1]


class XpReviewPolishTests(unittest.TestCase):
    def test_first_byte_timeout(self):
        s = (SOURCE / "tools/WinGuestAgent/xp-display-agent.c").read_text()
        open_port = s.split("static HANDLE OpenPort(void)", 1)[1].split("int WINAPI wWinMain", 1)[0]
        # COMMTIMEOUTS documented first-byte mode; do not silently ignore the setter.
        self.assertIn("t.ReadIntervalTimeout=MAXDWORD", open_port)
        self.assertIn("t.ReadTotalTimeoutMultiplier=MAXDWORD", open_port)
        self.assertIn("t.ReadTotalTimeoutConstant=100", open_port)
        self.assertIn("!SetCommTimeouts(port,&t)", open_port)

    def test_hidden_guest_cursor_when_ungrabbed(self):
        s = (SOURCE / "VirtualIntelMac/VIMMetalView.m").read_text()
        self.assertIn(
            "if(self.softwareCursor&&!self.displaySleeping&&(!self.guestCursor||!self.guestCursorVisible))",
            s,
        )

    def test_non_xp_never_manipulates_fence_timer(self):
        s = (SOURCE / "vendor/qemu/ui/vim-display.c").read_text()
        self.assertEqual(s.count("s->xp_refresh_host_only ="), 1)
        self.assertRegex(
            s,
            re.compile(r"static bool vim_xp_sync_defer\(VIMDisplay \*s\)\s*\{\s*/\*.*?\*/\s*if \(!s->xp_refresh_host_only\) \{\s*return false;", re.S),
        )

    def test_production_inf_sections_and_registry_flags(self):
        s = (SOURCE / "drivers/xp-neptune/xpnpt.inf").read_text()
        self.assertIn('Vendor="Virtual Aero Glass"', s)
        self.assertNotIn("[Probe", s)
        self.assertIn("[VagXpdm.NTx86.5.1]", s)
        self.assertIn("[VagXpdm_Install]", s)
        self.assertIn("[VagXpdm_Install.HW]", s)
        self.assertIn("[VagXpdm_Install.SoftwareSettings]", s)
        self.assertIn("[VagXpdm_Install.Services]", s)
        self.assertIn("HKR,, LowerFilters, 0x00010008, xpnpt", s)


    def test_neptune_production_sources_and_build_entry_points(self):
        prod = SOURCE / "drivers/xp-neptune"
        probes = SOURCE / "probes/xp-neptune"
        for name in (
            "build-package.cmd", "xpnpt.c", "xpnpt.inf", "xpnpt_ioctl.h",
            "xpnpt_d3d11.c", "xpnpt_d3d11.h", "xpopengl32.cpp", "xpopengl32.def",
            "xpicd.def", "xpgl_icd_table.h", "xpd3d9.cpp", "xpd3d9.def", "xpd3d8.cpp",
            "xpd3d8.def", "xpddraw.cpp", "xpddraw.def", "d3d8_min.h", "ddraw7_min.h",
            "triton9/tritonDxbc.c", "triton9/tritonDDI9_shader.c",
        ):
            with self.subTest(path=name):
                self.assertTrue((prod / name).is_file())
                self.assertFalse((probes / name).exists())
        for name in ("gltest.cpp", "wglgears.cpp", "lifecycleprobe.cpp"):
            self.assertTrue((probes / name).is_file())
        # The independent Win7 -BuildProbe/-BuildDxTest targets intentionally
        # compile from their probe directory; production targets must not.
        win7_dev_probes = {
            r"$ProbeSrc = Join-Path $SourceDir 'probes\win7-d3d\d3dprobe.cpp'",
            r"$ProbeInc = Join-Path $SourceDir 'probes\win7-d3d'",
            r"$DxTestSrcDir = Join-Path $SourceDir 'probes\win7-d3d\dxtest'",
        }
        for name in (
            "scripts/build-win7-drivers.ps1",
            "tools/WinGuestTools/Setup/build-xp-guest-tools.cmd",
            "drivers/xp-neptune/build-package.cmd", "drivers/xp-vbe/build-display.cmd",
        ):
            with self.subTest(path=name):
                for line in (SOURCE / name).read_text().splitlines():
                    if name == "scripts/build-win7-drivers.ps1" and line.strip() in win7_dev_probes:
                        continue
                    self.assertNotRegex(line, r"(?i)\bprobes[/\\]")

    def test_app_local_d3d_wrappers_load_only_bounded_sibling(self):
        for name in ("xpd3d8.cpp", "xpddraw.cpp"):
            with self.subTest(wrapper=name):
                s = (SOURCE / "drivers/xp-neptune" / name).read_text()
                loader = s.split("static HMODULE load_local_d3d9() {", 1)[1].split("\n}", 1)[0]
                self.assertIn('L"d3d9.dll"', loader)
                self.assertIn("GetModuleFileNameW(", loader)
                self.assertLess(loader.index("length >= MAX_PATH"), loader.index("wcsrchr("))
                self.assertLess(loader.index("prefix > MAX_PATH -"), loader.index("memcpy("))
                self.assertEqual(loader.count("LoadLibrary"), 1)
                self.assertIn("LoadLibraryW(path)", loader)
                self.assertNotIn("strcpy(", loader)
                self.assertNotIn("xpnpt", loader)

    def test_scanout_control_ignores_empty_refresh_marker(self):
        qemu = SOURCE / "vendor/qemu/hw/display"
        vga = (qemu / "vga-pci.c").read_text()
        virgl = (qemu / "virtio-gpu-virgl.c").read_text()
        self.assertEqual(vga.count("pci_vga_xp_neptune_scanout_control()"), 3)
        self.assertIn("return marker && *marker;", vga)
        self.assertIn("&& marker && *marker)", virgl)


if __name__ == "__main__":
    unittest.main()
