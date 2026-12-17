"""Automated Objective-C unit & integration tests for VIMD3DMetalManager.

Compiles a pure-arm64 Objective-C harness directly against
Source/VirtualIntelMac/VIMD3DMetalManager.m and verifies:
  1. Version gate (>= 4.0b4 / 4.0 GM / 4.0.x / > 4.0 vs < 4.0 and 4.0b1-b3).
  2. Direct Mach-O fat/thin header validation across all 5 required binaries
     (D3DMetal + 4 shader/DXC dylibs), LC_SOURCE_VERSION, and dynamic
     LC_BUILD_VERSION minos checks.
  3. Acceptance of real ARM64 D3DMetal 4.0b4 (CrossOver Preview apple_gptk)
     and rejection of x86_64-only 3.0 copies (UTM, CrossOver apple_gptk3).
  4. Synthetic Info.plist (4.0b3 rejected; 4.0 GM / 4.0.1 / 4.1 accepted),
     partial-arm64 (4/5), and missing-dylib rejection tests.
  5. Read-only DMG import of Apple's 4.0 beta 4 DMG into a temp directory
     with verified zero leftover hdiutil mounts.
  6. Isolated out-of-process live self-test (dlopen + ABI v1 + D3D11CreateDevice)
     when libd3dmetal-native.dylib is present.
"""

from pathlib import Path
import json
import os
import platform
import plistlib
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1]
APP_SRC = SOURCE / "VirtualIntelMac"

CROSSOVER_4B4 = Path(
    "/Applications/CrossOver Preview.app/Contents/SharedSupport/CrossOver/lib/apple_gptk/external/D3DMetal.framework"
)
CROSSOVER_3X = Path(
    "/Applications/CrossOver Preview.app/Contents/SharedSupport/CrossOver/lib/apple_gptk3/external/D3DMetal.framework"
)
UTM_3X = Path("/Applications/UTM.app/Contents/Frameworks/D3DMetal.framework")
_ENV_D3DMETAL_DMG = (
    os.environ.get("VAG_D3DMETAL_DMG")
    or os.environ.get("VAG_D3DMETAL_TEST_DMG")
    or ""
).strip()
APPLE_4B4_DMG = Path(_ENV_D3DMETAL_DMG).expanduser() if _ENV_D3DMETAL_DMG else None

LIB_CANDIDATES = [
    SOURCE / "Build/GPU-arm64/lib/libd3dmetal-native.dylib",
]

HARNESS_OBJC = r"""
#import <Foundation/Foundation.h>
#import "VIMD3DMetalManager.h"

static NSDictionary *SerializeValidation(VIMD3DMetalValidationResult *v) {
    return @{
        @"valid": @(v.valid),
        @"frameworkPath": v.frameworkPath ?: @"",
        @"bundleVersion": v.bundleVersion ?: @"",
        @"shortVersion": v.shortVersion ?: @"",
        @"displayVersion": v.displayVersion ?: @"",
        @"bundleIdentifier": v.bundleIdentifier ?: @"",
        @"sourceVersionDecimal": @(v.sourceVersionDecimal),
        @"sourceVersionDisplay": v.sourceVersionDisplay ?: @"",
        @"arm64SliceCount": @(v.arm64SliceCount),
        @"expectedBinaryCount": @(v.expectedBinaryCount),
        @"allARM64Present": @(v.allARM64Present),
        @"x86_64Only": @(v.x86_64Only),
        @"versionSupported": @(v.versionSupported),
        @"sourceVersionSupported": @(v.sourceVersionSupported),
        @"hasMinOS": @(v.hasMinOS),
        @"requiredMinOSString": v.requiredMinOSString ?: @"",
        @"hostOSString": v.hostOSString ?: @"",
        @"hostOSCompatible": @(v.hostOSCompatible),
        @"failureReason": v.failureReason ?: @"",
    };
}

static void EmitJSON(id obj) {
    NSData *data = [NSJSONSerialization dataWithJSONObject:obj options:0 error:nil];
    if (data) {
        fwrite(data.bytes, 1, data.length, stdout);
        fputc('\n', stdout);
        fflush(stdout);
    }
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        if (argc < 2) {
            fprintf(stderr, "Usage: harness <cmd> [args...]\n");
            return 64;
        }
        NSString *cmd = @(argv[1]);

        if ([cmd isEqualToString:@"--d3dmetal-self-test"] && (argc == 3 || argc == 4)) {
            NSString *fwPath = @(argv[2]);
            NSString *libPath = argc == 4 ? @(argv[3]) : nil;
            VIMD3DMetalSelfTestResult *res = [VIMD3DMetalManager runInProcessSelfTestForFrameworkAtPath:fwPath libraryPath:libPath];
            NSDictionary *payload = [VIMD3DMetalManager dictionaryForSelfTestResult:res];
            NSData *json = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
            NSString *jsonStr = json ? [[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding] : @"{}";
            fprintf(stdout, "\nVIM_D3DMETAL_SELFTEST_JSON:%s\n", jsonStr.UTF8String);
            fflush(stdout);
            return res.passed ? 0 : 1;
        }

        if ([cmd isEqualToString:@"check-version"] && argc == 3) {
            BOOL ok = [VIMD3DMetalManager isSupportedVersionString:@(argv[2])];
            EmitJSON(@{@"supported": @(ok)});
            return 0;
        }

        if ([cmd isEqualToString:@"validate"] && (argc == 3 || argc == 6)) {
            NSString *path = @(argv[2]);
            VIMD3DMetalValidationResult *v = nil;
            if (argc == 6) {
                NSOperatingSystemVersion host = {
                    (NSInteger)strtol(argv[3], NULL, 10),
                    (NSInteger)strtol(argv[4], NULL, 10),
                    (NSInteger)strtol(argv[5], NULL, 10),
                };
                v = [VIMD3DMetalManager validateFrameworkAtPath:path hostOSVersion:host];
            } else {
                v = [VIMD3DMetalManager validateFrameworkAtPath:path];
            }
            EmitJSON(SerializeValidation(v));
            return 0;
        }

        if ([cmd isEqualToString:@"detect"]) {
            NSArray<VIMD3DMetalDetectedCandidate *> *cands = [VIMD3DMetalManager detectLocalInstallations];
            NSMutableArray *arr = [NSMutableArray new];
            for (VIMD3DMetalDetectedCandidate *c in cands) {
                [arr addObject:@{
                    @"sourceLabel": c.sourceLabel ?: @"",
                    @"frameworkPath": c.frameworkPath ?: @"",
                    @"validation": SerializeValidation(c.validation),
                }];
            }
            EmitJSON(arr);
            return 0;
        }

        if ([cmd isEqualToString:@"import-dmg"] && argc == 4) {
            NSURL *dmgURL = [NSURL fileURLWithPath:@(argv[2])];
            NSURL *destDir = [NSURL fileURLWithPath:@(argv[3]) isDirectory:YES];
            NSError *err = nil;
            VIMD3DMetalValidationResult *v = [VIMD3DMetalManager importFrameworkFromDMGAtURL:dmgURL toDirectoryURL:destDir error:&err];
            if (v) {
                EmitJSON(@{@"ok": @YES, @"validation": SerializeValidation(v)});
            } else {
                EmitJSON(@{@"ok": @NO, @"error": err.localizedDescription ?: @"unknown error"});
            }
            return 0;
        }

        if ([cmd isEqualToString:@"remove-managed"] && argc == 3) {
            NSURL *runtimeDir = [NSURL fileURLWithPath:@(argv[2]) isDirectory:YES];
            NSError *err = nil;
            BOOL ok = [VIMD3DMetalManager removeManagedCopyInDirectory:runtimeDir clearDefaults:NO error:&err];
            EmitJSON(@{@"ok": @(ok), @"error": err.localizedDescription ?: @""});
            return 0;
        }

        if ([cmd isEqualToString:@"isolated-selftest"] && argc == 5) {
            NSString *fwPath = @(argv[2]);
            NSString *libPath = @(argv[3]);
            NSString *helperPath = @(argv[4]);
            VIMD3DMetalSelfTestResult *res = [VIMD3DMetalManager runIsolatedSelfTestForFrameworkAtPath:fwPath
                                                                                           libraryPath:libPath
                                                                                  helperExecutablePath:helperPath];
            EmitJSON([VIMD3DMetalManager dictionaryForSelfTestResult:res]);
            return 0;
        }

        fprintf(stderr, "Unknown command: %s\n", cmd.UTF8String);
        return 64;
    }
}
"""


def hdiutil_attached_images() -> set[str]:
    proc = subprocess.run(["hdiutil", "info", "-plist"], capture_output=True, check=True)
    info = plistlib.loads(proc.stdout)
    return {img.get("image-path", "") for img in info.get("images", [])}


def build_synthetic_framework(
    dest_framework: Path,
    base_4b4: Path,
    *,
    short_version: str | None = "4.0b4",
    bundle_version: str | None = "4.0b4",
    replace_dylibs: dict[str, Path] | None = None,
    omit_files: set[str] | None = None,
) -> Path:
    replace_dylibs = replace_dylibs or {}
    omit_files = omit_files or set()
    versions_a = dest_framework / "Versions/A"
    res_dir = versions_a / "Resources"
    res_dir.mkdir(parents=True, exist_ok=True)
    (dest_framework / "Versions/Current").symlink_to("A")
    (dest_framework / "D3DMetal").symlink_to("Versions/Current/D3DMetal")
    (dest_framework / "Resources").symlink_to("Versions/Current/Resources")

    binaries = [
        ("Versions/A/D3DMetal", base_4b4 / "Versions/A/D3DMetal"),
        ("Versions/A/Resources/libmetalirconverter.dylib", base_4b4 / "Versions/A/Resources/libmetalirconverter.dylib"),
        ("Versions/A/Resources/libdxcompiler.dylib", base_4b4 / "Versions/A/Resources/libdxcompiler.dylib"),
        ("Versions/A/Resources/libdxilconv.dylib", base_4b4 / "Versions/A/Resources/libdxilconv.dylib"),
        ("Versions/A/Resources/libdxccontainer.dylib", base_4b4 / "Versions/A/Resources/libdxccontainer.dylib"),
    ]
    for rel, src in binaries:
        name = Path(rel).name
        if name in omit_files or rel in omit_files:
            continue
        actual_src = replace_dylibs.get(name, src)
        (dest_framework / rel).symlink_to(actual_src)

    plist_dict = {
        "CFBundleExecutable": "D3DMetal",
        "CFBundleIdentifier": "com.apple.D3DMetal",
        "CFBundleName": "D3DMetal",
        "CFBundlePackageType": "FMWK",
    }
    if short_version is not None:
        plist_dict["CFBundleShortVersionString"] = short_version
    if bundle_version is not None:
        plist_dict["CFBundleVersion"] = bundle_version
    with (res_dir / "Info.plist").open("wb") as f:
        plistlib.dump(plist_dict, f)
    return dest_framework


@unittest.skipUnless(platform.system() == "Darwin" and platform.machine() == "arm64", "requires Apple Silicon macOS")
class D3DMetalManagerTests(unittest.TestCase):
    _tmpdir: tempfile.TemporaryDirectory
    _harness: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls._tmpdir = tempfile.TemporaryDirectory(prefix="vag-d3dmetal-tests-")
        tmp = Path(cls._tmpdir.name)
        harness_src = tmp / "harness.m"
        harness_src.write_text(HARNESS_OBJC)
        cls._harness = tmp / "d3dmetal-manager-test"
        subprocess.run(
            [
                "xcrun",
                "clang",
                "-arch",
                "arm64",
                "-fobjc-arc",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-Wno-unused-parameter",
                "-I",
                str(APP_SRC),
                str(harness_src),
                str(APP_SRC / "VIMD3DMetalManager.m"),
                "-framework",
                "Foundation",
                "-framework",
                "Cocoa",
                "-framework",
                "Metal",
                "-o",
                str(cls._harness),
            ],
            check=True,
        )

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmpdir.cleanup()

    def run_harness(self, *args: str) -> object:
        proc = subprocess.run([str(self._harness), *args], capture_output=True, text=True, check=True, timeout=120)
        return json.loads(proc.stdout)

    def test_version_string_gate(self) -> None:
        rejected = [
            "",
            "invalid",
            "1.1",
            "2.1",
            "3.0",
            "3.1",
            "3.9.9",
            "4.0a1",
            "4.0alpha2",
            "4.0dp1",
            "4.0b0",
            "4.0b1",
            "4.0b2",
            "4.0b3",
            "4.0 beta 3",
            "4.0-beta.3",
            "4.0beta3",
        ]
        accepted = [
            "4.0b4",
            "4.0b5",
            "4.0b10",
            "4.0 beta 4",
            "4.0-beta.4",
            "4.0",
            "4.0.0",
            "4.0.1",
            "4.1",
            "4.1b1",
            "4.0rc1",
            "4.0gm",
            "5.0",
            "5.0b1",
        ]
        for ver in rejected:
            res = self.run_harness("check-version", ver)
            self.assertFalse(res["supported"], f"Expected {ver!r} to be REJECTED")
        for ver in accepted:
            res = self.run_harness("check-version", ver)
            self.assertTrue(res["supported"], f"Expected {ver!r} to be ACCEPTED")

    @unittest.skipUnless(CROSSOVER_4B4.is_dir(), "CrossOver Preview 4.0b4 D3DMetal.framework not installed")
    def test_real_crossover_4b4_accepted_and_minos_gate(self) -> None:
        res = self.run_harness("validate", str(CROSSOVER_4B4))
        self.assertTrue(res["valid"], f"Expected 4.0b4 ACCEPTED, got: {res}")
        self.assertTrue(res["allARM64Present"])
        self.assertEqual(res["arm64SliceCount"], 5)
        self.assertEqual(res["bundleVersion"], "4.0b4")
        self.assertEqual(res["sourceVersionDecimal"], 44005000000000)
        self.assertTrue(res["hasMinOS"])
        self.assertEqual(res["requiredMinOSString"], "27.0")
        self.assertTrue(res["hostOSCompatible"])

        # Dynamic LC_BUILD_VERSION minos gate must reject older host macOS (e.g. 15.4.0)
        old_host = self.run_harness("validate", str(CROSSOVER_4B4), "15", "4", "0")
        self.assertFalse(old_host["valid"])
        self.assertFalse(old_host["hostOSCompatible"])
        self.assertIn("27.0", old_host["failureReason"])

        # Exact minos match (27.0.0) must be accepted
        exact_host = self.run_harness("validate", str(CROSSOVER_4B4), "27", "0", "0")
        self.assertTrue(exact_host["valid"])
        self.assertTrue(exact_host["hostOSCompatible"])

    @unittest.skipUnless(UTM_3X.is_dir() or CROSSOVER_3X.is_dir(), "No local 3.0 x86_64 D3DMetal.framework present")
    def test_real_3x_x86_only_rejected(self) -> None:
        for path in (UTM_3X, CROSSOVER_3X):
            if not path.is_dir():
                continue
            res = self.run_harness("validate", str(path))
            self.assertFalse(res["valid"], f"Expected 3.0 x86_64 at {path} REJECTED")
            self.assertEqual(res["arm64SliceCount"], 0)
            self.assertTrue(res["x86_64Only"])
            self.assertFalse(res["versionSupported"])
            self.assertEqual(res["sourceVersionDecimal"], 32047000000000)
            self.assertIn("x86_64", res["failureReason"])
            self.assertIn("3.0", res["failureReason"])

    @unittest.skipUnless(CROSSOVER_4B4.is_dir(), "Requires 4.0b4 binaries for synthetic Mach-O fixtures")
    def test_synthetic_versions_and_structural_gates(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vag-d3dm-synth-") as td:
            root = Path(td)

            # 4.0b3 must be rejected even with real ARM64 binaries
            b3 = build_synthetic_framework(root / "b3/D3DMetal.framework", CROSSOVER_4B4, short_version="4.0b3", bundle_version="4.0b3")
            res_b3 = self.run_harness("validate", str(b3))
            self.assertFalse(res_b3["valid"])
            self.assertFalse(res_b3["versionSupported"])
            self.assertIn("4.0b3", res_b3["failureReason"])

            # 4.0 GM, 4.0.1, 4.1 must be accepted
            for ver in ("4.0", "4.0.1", "4.1"):
                fw = build_synthetic_framework(root / f"v_{ver}/D3DMetal.framework", CROSSOVER_4B4, short_version=ver, bundle_version=ver)
                res = self.run_harness("validate", str(fw))
                self.assertTrue(res["valid"], f"Expected synthetic {ver} ACCEPTED, got: {res}")

            # Missing one support dylib must be rejected
            missing = build_synthetic_framework(root / "missing/D3DMetal.framework", CROSSOVER_4B4, omit_files={"libdxilconv.dylib"})
            res_missing = self.run_harness("validate", str(missing))
            self.assertFalse(res_missing["valid"])
            self.assertEqual(res_missing["arm64SliceCount"], 4)
            self.assertIn("libdxilconv.dylib", res_missing["failureReason"])

            # Swapping one dylib to an x86_64-only 3.0 dylib must be rejected (4/5 arm64)
            x86_source = CROSSOVER_3X if CROSSOVER_3X.is_dir() else (UTM_3X if UTM_3X.is_dir() else None)
            if x86_source is not None:
                partial = build_synthetic_framework(
                    root / "partial/D3DMetal.framework",
                    CROSSOVER_4B4,
                    replace_dylibs={"libdxccontainer.dylib": x86_source / "Versions/A/Resources/libdxccontainer.dylib"},
                )
                res_partial = self.run_harness("validate", str(partial))
                self.assertFalse(res_partial["valid"])
                self.assertFalse(res_partial["allARM64Present"])
                self.assertEqual(res_partial["arm64SliceCount"], 4)
                self.assertIn("4 of 5", res_partial["failureReason"])

    @unittest.skipUnless(CROSSOVER_4B4.is_dir(), "Requires local D3DMetal installations for auto-detect")
    def test_auto_detect_flags_valid_and_incompatible(self) -> None:
        detected = self.run_harness("detect")
        valid_paths = [c["frameworkPath"] for c in detected if c["validation"]["valid"]]
        invalid_paths = [c["frameworkPath"] for c in detected if not c["validation"]["valid"]]
        self.assertIn(str(CROSSOVER_4B4), valid_paths)
        if UTM_3X.is_dir():
            self.assertIn(str(UTM_3X), invalid_paths)
        if CROSSOVER_3X.is_dir():
            self.assertIn(str(CROSSOVER_3X), invalid_paths)

    @unittest.skipUnless(
        APPLE_4B4_DMG is not None and APPLE_4B4_DMG.is_file(),
        "Set VAG_D3DMETAL_DMG to a local Apple D3DMetal 4.0b4+ DMG to run DMG import test",
    )
    def test_dmg_readonly_import_and_zero_leftover_mounts(self) -> None:
        assert APPLE_4B4_DMG is not None
        before_mounts = hdiutil_attached_images()
        with tempfile.TemporaryDirectory(prefix="vag-d3dm-dmg-import-") as td:
            dest_dir = Path(td) / "Runtime"
            res = self.run_harness("import-dmg", str(APPLE_4B4_DMG), str(dest_dir))
            self.assertTrue(res["ok"], f"DMG import failed: {res}")
            val = res["validation"]
            self.assertTrue(val["valid"])
            self.assertEqual(val["arm64SliceCount"], 5)
            self.assertEqual(val["bundleVersion"], "4.0b4")
            self.assertEqual(val["requiredMinOSString"], "27.0")

            imported_fw = dest_dir / "D3DMetal.framework"
            self.assertTrue(imported_fw.is_dir())
            self.assertTrue((imported_fw / "D3DMetal").is_symlink())
            self.assertTrue((imported_fw / "Resources").is_symlink())
            self.assertTrue((imported_fw / "Versions/Current").is_symlink())

            recheck = self.run_harness("validate", str(imported_fw))
            self.assertTrue(recheck["valid"])

            # Remove managed copy cleanly
            rm = self.run_harness("remove-managed", str(dest_dir))
            self.assertTrue(rm["ok"])
            self.assertFalse(imported_fw.exists())

            # Bogus DMG fails cleanly without leaving mounts
            bogus = Path(td) / "not-a-dmg.dmg"
            bogus.write_bytes(b"not a real dmg")
            bad_res = self.run_harness("import-dmg", str(bogus), str(dest_dir))
            self.assertFalse(bad_res["ok"])
            self.assertTrue(len(bad_res["error"]) > 0)

        after_mounts = hdiutil_attached_images()
        leftover = after_mounts - before_mounts
        self.assertEqual(leftover, set(), f"Leftover hdiutil mounts after DMG import: {leftover}")

    @unittest.skipUnless(CROSSOVER_4B4.is_dir(), "Requires 4.0b4 framework for live self-test")
    def test_isolated_self_test_live(self) -> None:
        lib_path = next((p for p in LIB_CANDIDATES if p.is_file()), None)
        if lib_path is None:
            self.skipTest("libd3dmetal-native.dylib not built yet")

        res = self.run_harness("isolated-selftest", str(CROSSOVER_4B4), str(lib_path), str(self._harness))
        self.assertTrue(res["passed"], f"Live isolated self-test failed: {res}")
        self.assertEqual(res["abiVersion"], 1)
        self.assertEqual(res["frameworkVersion"], "4.0b4")
        self.assertTrue(len(res.get("gpuName", "")) > 0)
        self.assertIn("Apple", res.get("gpuName", ""))
        self.assertIn(res.get("featureLevel"), ("11.1", "11.0"))

        # Incompatible 3.0 copy must fail cleanly without crashing
        if UTM_3X.is_dir():
            bad = self.run_harness("isolated-selftest", str(UTM_3X), str(lib_path), str(self._harness))
            self.assertFalse(bad["passed"])
            self.assertIn("x86_64", bad.get("errorMessage", ""))


if __name__ == "__main__":
    unittest.main(verbosity=2)
