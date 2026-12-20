#!/usr/bin/env python3
"""Tests for Microsoft Update Catalog metadata, VIMWindowsUpdateCatalog.{h,m},
persistent local UpdatesCache, Joliet-safe Express/Repair ISO assembly, and
vag-vm-create.py update staging & redirect security policy.
"""
from __future__ import annotations

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest


REPO_ROOT = Path(__file__).resolve().parents[2]
SOURCE_DIR = REPO_ROOT / "Source"
VIM_DIR = SOURCE_DIR / "VirtualIntelMac"
TOOLS_DIR = SOURCE_DIR / "tools"
CATALOG_JSON = SOURCE_DIR / "support" / "windows-updates-catalog.json"

if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import vag_iso_inspect as iso_inspect  # noqa: E402


def _load_vm_create():
    spec = importlib.util.spec_from_file_location("vag_vm_create_upd_test", TOOLS_DIR / "vag-vm-create.py")
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules["vag_vm_create_upd_test"] = mod
    spec.loader.exec_module(mod)
    return mod


vm_create = _load_vm_create()


OBJC_CATALOG_PROBE = r'''
#import <Foundation/Foundation.h>
#import "VIMWindowsProfiles.h"
#import "VIMWindowsUpdateCatalog.h"

#define EXPECT(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        return 1; \
    } \
} while (0)

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        if (argc < 5) {
            fprintf(stderr, "usage: probe <catalog.json> <synthetic_catalog.json> <seed_dir> <out_dir>\n");
            return 2;
        }
        NSURL *realCatalogURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[1]]];
        NSURL *synthCatalogURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[2]]];
        NSURL *seedDirURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[3]]];
        NSURL *outDirURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[4]]];
        NSURL *cacheDirURL = [outDirURL URLByAppendingPathComponent:@"UpdatesCache" isDirectory:YES];

        // 1. Real catalog filtering across OS eras and build boundaries.
        NSError *err = nil;
        NSArray<VIMWindowsUpdateEntry *> *w7x64 = [VIMWindowsUpdateCatalog entriesForGuest:@"win7" arch:@"x64" build:7601 catalogURL:realCatalogURL error:&err];
        EXPECT(w7x64.count == 3 && !err, "Win7 SP1 x64 returns 3 locked updates");
        EXPECT([w7x64[0].kb isEqualToString:@"KB4490628"], "order 1 is KB4490628");
        EXPECT([w7x64[1].kb isEqualToString:@"KB4474419"], "order 2 is KB4474419");
        EXPECT([w7x64[2].kb isEqualToString:@"KB3140245"], "order 3 is KB3140245");

        NSArray<VIMWindowsUpdateEntry *> *w7x86 = [VIMWindowsUpdateCatalog entriesForGuest:@"win7" arch:@"x86" build:7601 catalogURL:realCatalogURL error:&err];
        EXPECT(w7x86.count == 3 && !err, "Win7 SP1 x86 returns 3 locked updates");

        NSArray<VIMWindowsUpdateEntry *> *w7rtm = [VIMWindowsUpdateCatalog entriesForGuest:@"win7" arch:@"x64" build:7600 catalogURL:realCatalogURL error:&err];
        EXPECT(w7rtm.count == 0 && !err, "Win7 RTM 7600 returns 0 updates (strict SP1 guard)");

        NSArray<VIMWindowsUpdateEntry *> *vista = [VIMWindowsUpdateCatalog entriesForGuest:@"vista" arch:@"x64" build:6002 catalogURL:realCatalogURL error:&err];
        EXPECT(vista.count == 0 && !err, "Vista KB4019276 remains disabled");

        NSArray<VIMWindowsUpdateEntry *> *win10 = [VIMWindowsUpdateCatalog entriesForGuest:@"win10" arch:@"x64" build:19045 catalogURL:realCatalogURL error:&err];
        EXPECT(win10.count == 0 && !err, "Win10 returns 0 updates");

        // 2. Strict HTTPS Microsoft host whitelist.
        EXPECT([VIMWindowsUpdateCatalog isAllowedDownloadURL:[NSURL URLWithString:@"https://catalog.s.download.windowsupdate.com/c/foo.msu"]], "allow catalog.s.download.windowsupdate.com");
        EXPECT([VIMWindowsUpdateCatalog isAllowedDownloadURL:[NSURL URLWithString:@"https://www.catalog.update.microsoft.com/DownloadDialog.aspx"]], "allow www.catalog.update.microsoft.com");
        EXPECT(![VIMWindowsUpdateCatalog isAllowedDownloadURL:[NSURL URLWithString:@"http://catalog.s.download.windowsupdate.com/c/foo.msu"]], "reject plain http");
        EXPECT(![VIMWindowsUpdateCatalog isAllowedDownloadURL:[NSURL URLWithString:@"https://evil.example.com/foo.msu"]], "reject non-microsoft domain");
        EXPECT(![VIMWindowsUpdateCatalog isAllowedDownloadURL:[NSURL URLWithString:@"https://evilwindowsupdate.com/foo.msu"]], "reject suffix spoof");
        EXPECT(![VIMWindowsUpdateCatalog isAllowedDownloadURL:[NSURL URLWithString:@"https://user:pass@catalog.s.download.windowsupdate.com/foo.msu"]], "reject userinfo");

        // 3. DownloadDialog.aspx HTML URL extraction (prefers matching filename when multiple MSUs present).
        NSString *sampleHTML = @"downloadInformation[0].files[0].url = 'https://evil.com/x.msu'; "
                                "downloadInformation[0].files[1].url = 'https:\\/\\/catalog.s.download.windowsupdate.com\\/c\\/msdownload\\/other.msu'; "
                                "downloadInformation[0].files[2].url = 'https:\\/\\/catalog.s.download.windowsupdate.com\\/c\\/msdownload\\/kb4474419.msu';";
        NSURL *parsed = [VIMWindowsUpdateCatalog extractDownloadURLFromCatalogDialogHTML:sampleHTML preferredFilename:@"kb4474419.msu"];
        EXPECT(parsed && [parsed.absoluteString isEqualToString:@"https://catalog.s.download.windowsupdate.com/c/msdownload/kb4474419.msu"],
               "extractDownloadURLFromCatalogDialogHTML prefers matching filename among whitelisted Microsoft HTTPS .msu links");
        NSURL *parsedFirst = [VIMWindowsUpdateCatalog extractDownloadURLFromCatalogDialogHTML:sampleHTML];
        EXPECT(parsedFirst && [parsedFirst.absoluteString isEqualToString:@"https://catalog.s.download.windowsupdate.com/c/msdownload/other.msu"],
               "extractDownloadURLFromCatalogDialogHTML falls back to first whitelisted Microsoft HTTPS .msu");

        // 4. Synthetic seed import (strict bytes + SHA-256 verification; tampered file rejected).
        NSArray<VIMWindowsUpdateEntry *> *synthEntries = [VIMWindowsUpdateCatalog entriesForGuest:@"win7" arch:@"x64" build:7601 catalogURL:synthCatalogURL error:&err];
        EXPECT(synthEntries.count == 2 && !err, "synthetic catalog loads 2 entries");

        NSUInteger imported = [VIMWindowsUpdateCatalog importUpdatesFromDirectory:seedDirURL entries:synthEntries cacheDirectory:cacheDirURL error:&err];
        EXPECT(imported == 1, "only the 1 valid seed file is imported; tampered file is rejected");

        NSString *verifiedPath = nil;
        EXPECT([VIMWindowsUpdateCatalog verifyCachedEntry:synthEntries[0] cacheDirectory:cacheDirURL verifiedPath:&verifiedPath], "valid entry is cached and verified");
        EXPECT(verifiedPath.length > 0, "verifiedPath returned");
        EXPECT(![VIMWindowsUpdateCatalog verifyCachedEntry:synthEntries[1] cacheDirectory:cacheDirURL verifiedPath:nil], "tampered entry was NOT cached");

        // Verify Time Machine backup exclusion attribute on cache directory.
        NSNumber *excluded = nil;
        EXPECT([cacheDirURL getResourceValue:&excluded forKey:NSURLIsExcludedFromBackupKey error:nil] && excluded.boolValue,
               "UpdatesCache has NSURLIsExcludedFromBackupKey = YES");

        // 5. Build transient pure-MSU Path B VAGWindowsUpdates.iso and unified Express ISO.
        NSArray<NSDictionary<NSString *, id> *> *staged = [VIMWindowsUpdateCatalog stagedUpdatesForEntries:@[synthEntries[0]] cacheDirectory:cacheDirURL error:&err];
        EXPECT(staged.count == 1 && !err, "stagedUpdatesForEntries returns verified entry");

        NSURL *repairISO = [outDirURL URLByAppendingPathComponent:@"VAGWindowsUpdates.iso"];
        EXPECT([VIMWindowsUpdateCatalog createTransientUpdatesISOForStagedUpdates:staged guest:@"win7" arch:@"x64" build:7601 outputURL:repairISO error:&err],
               "createTransientUpdatesISOForStagedUpdates succeeds");

        NSURL *expressISO = [outDirURL URLByAppendingPathComponent:@"VAGExpressSetup.iso"];
        NSString *xml = VIMWindowsRenderAutounattendXMLWithOptions(@"win7", @"x64", 7601, 4, @"Ultimate", @"en-US", @"User", @"", NO, NO, YES);
        NSString *tplDir = [NSProcessInfo.processInfo.environment[@"VAG_TEST_EXPRESS_TEMPLATES"] copy];
        EXPECT(VIMWindowsCreateExpressISO(xml, @"win7", @"x64", 7601, @"User", nil, staged, tplDir, expressISO, &err),
               "VIMWindowsCreateExpressISO succeeds with staged updates");

        // Reject overly long Joliet filename (> 60 chars).
        NSDictionary *tooLong = @{
            @"order": @1,
            @"kb": @"KB9999999",
            @"isoFilename": @"windows6.1-kb4474419-v3-x64_b5614c6cea5cb4e198717789633dca16308ef79c.msu",
            @"sha256": synthEntries[0].sha256,
            @"bytes": @(synthEntries[0].bytes),
            @"localPath": verifiedPath,
        };
        NSURL *badISO = [outDirURL URLByAppendingPathComponent:@"Bad.iso"];
        err = nil;
        EXPECT(!VIMWindowsCreateExpressISO(xml, @"win7", @"x64", 7601, @"User", nil, @[tooLong], tplDir, badISO, &err),
               "VIMWindowsCreateExpressISO rejects >60-char Joliet filename");

        // Reject path traversal in isoFilename and missing/corrupt guestToolsISOPath (fail-closed).
        NSDictionary *traversal = @{
            @"order": @1,
            @"kb": @"KB9999999",
            @"isoFilename": @"../escape.msu",
            @"sha256": synthEntries[0].sha256,
            @"bytes": @(synthEntries[0].bytes),
            @"localPath": verifiedPath,
        };
        err = nil;
        EXPECT(!VIMWindowsCreateExpressISO(xml, @"win7", @"x64", 7601, @"User", nil, @[traversal], tplDir, badISO, &err),
               "VIMWindowsCreateExpressISO rejects path traversal isoFilename");

        NSURL *corruptTools = [outDirURL URLByAppendingPathComponent:@"corrupt-tools.iso"];
        [@"not-an-iso" writeToURL:corruptTools atomically:YES encoding:NSUTF8StringEncoding error:nil];
        err = nil;
        EXPECT(!VIMWindowsCreateExpressISO(xml, @"win7", @"x64", 7601, @"User&whoami", corruptTools.path, nil, tplDir, badISO, &err),
               "VIMWindowsCreateExpressISO fails closed when hdiutil attach on guestToolsISOPath fails");

        // 6. Cache sizing & clearCacheAtDirectory.
        NSUInteger fileCount = 0;
        uint64_t totalSize = [VIMWindowsUpdateCatalog totalCacheSizeBytesAtDirectory:cacheDirURL fileCount:&fileCount];
        EXPECT(fileCount == 1 && totalSize == (uint64_t)synthEntries[0].bytes, "totalCacheSizeBytes matches imported file");
        EXPECT([VIMWindowsUpdateCatalog clearCacheAtDirectory:cacheDirURL error:&err], "clearCacheAtDirectory succeeds");
        fileCount = 99;
        totalSize = [VIMWindowsUpdateCatalog totalCacheSizeBytesAtDirectory:cacheDirURL fileCount:&fileCount];
        EXPECT(fileCount == 0 && totalSize == 0, "cache empty after clearCacheAtDirectory");

        return 0;
    }
}
'''


class TestWindowsUpdatesCatalogAndCache(unittest.TestCase):
    def test_real_catalog_json_schema_and_locked_win7_entries(self) -> None:
        self.assertTrue(CATALOG_JSON.is_file(), f"Missing catalog manifest: {CATALOG_JSON}")
        data = vm_create.load_updates_catalog(CATALOG_JSON)
        self.assertEqual(data["schemaVersion"], 1)
        self.assertEqual(data["allowedDownloadHosts"], ["download.windowsupdate.com", "update.microsoft.com"])

        expected = {
            ("x64", "KB4490628"): (
                1,
                "e45cd0f7-e37e-405e-8204-ade6d492b713",
                "01_KB4490628_x64.msu",
                9543846,
                "8075f6d889bcb27be6f52ed47081675e5bb8a5390f2f5bfe4ec27a2bb70cbf5e",
            ),
            ("x86", "KB4490628"): (
                1,
                "71c7172c-f6ea-493d-ab74-65d2548e834b",
                "01_KB4490628_x86.msu",
                4217422,
                "b86849fda570f906012992a033f6342373c00a3b3ec0089780eabb084a9a0182",
            ),
            ("x64", "KB4474419"): (
                2,
                "38222b3b-2bd2-4269-880d-35feddf42984",
                "02_KB4474419_x64.msu",
                55853327,
                "99312df792b376f02e25607d2eb3355725c47d124d8da253193195515fe90213",
            ),
            ("x86", "KB4474419"): (
                2,
                "3589375e-8147-4d21-b3ad-fc27bd126d6c",
                "02_KB4474419_x86.msu",
                35919018,
                "8cf49fc7ac61e0b217859313a96337b149ab41b3307eb0d9529615142ea34c6c",
            ),
            ("x64", "KB3140245"): (
                3,
                "15561620-b712-4a0e-8de8-f0c27b3a007a",
                "03_KB3140245_x64.msu",
                815493,
                "bc35e63a125eb2dce45971bedc7ef8a78706b7e26286aed0cf664999ad833eda",
            ),
            ("x86", "KB3140245"): (
                3,
                "fa9ed8cd-16b9-4d90-af7d-98147a3700c9",
                "03_KB3140245_x86.msu",
                497084,
                "0b08390e2f2b12e4e89af45829c0645081920fb93abe604d6d850a1f0a92be43",
            ),
        }

        enabled_entries = [e for e in data["entries"] if e.get("enabled")]
        self.assertEqual(len(enabled_entries), 6)
        for entry in enabled_entries:
            key = (entry["arch"], entry["kb"])
            self.assertIn(key, expected)
            order, uid, iso_name, nbytes, sha = expected[key]
            self.assertEqual(entry["minBuild"], 7601)
            self.assertEqual(entry["maxBuild"], 7601)
            self.assertEqual(entry["order"], order)
            self.assertEqual(entry["updateId"], uid)
            self.assertEqual(entry["isoFilename"], iso_name)
            self.assertLessEqual(len(entry["isoFilename"]), 60)
            self.assertEqual(entry["bytes"], nbytes)
            self.assertEqual(entry["sha256"], sha)
            self.assertTrue(vm_create.is_allowed_update_url(entry["url"]))

        # Vista entries stay explicitly disabled without fabricated hashes.
        disabled = [e for e in data["entries"] if not e.get("enabled")]
        self.assertEqual(len(disabled), 2)
        for entry in disabled:
            self.assertEqual(entry["guest"], "vista")
            self.assertEqual(entry["kb"], "KB4019276")
            self.assertEqual(entry["sha256"], "")

        # Strict Win7 RTM (7600) vs SP1 (7601) filter parity.
        self.assertEqual(vm_create.matching_updates_for_guest("win7", "x64", 7600, CATALOG_JSON), [])
        self.assertEqual(len(vm_create.matching_updates_for_guest("win7", "x64", 7601, CATALOG_JSON)), 3)
        self.assertEqual(len(vm_create.matching_updates_for_guest("win7", "x86", 7601, CATALOG_JSON)), 3)
        self.assertEqual(vm_create.matching_updates_for_guest("vista", "x64", 6002, CATALOG_JSON), [])
        self.assertEqual(vm_create.matching_updates_for_guest("win10", "x64", 19045, CATALOG_JSON), [])

    def test_objc_update_catalog_cache_seed_and_pure_msu_iso(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vag-test-objc-updates-", dir="/tmp") as td:
            root = Path(td)
            seed_dir = root / "seed"
            out_dir = root / "out"
            seed_dir.mkdir()
            out_dir.mkdir()

            good_bytes = b"MSCF" + b"synthetic-kb4490628-payload-" * 64
            good_sha = hashlib.sha256(good_bytes).hexdigest()
            (seed_dir / "windows6.1-kb4490628-x64_good.msu").write_bytes(good_bytes)

            bad_bytes = b"MSCF" + b"tampered-kb4474419-payload-" * 64
            expected_bad_sha = hashlib.sha256(b"different-content").hexdigest()
            (seed_dir / "windows6.1-kb4474419-v3-x64_bad.msu").write_bytes(bad_bytes)

            synth_catalog = {
                "schemaVersion": 1,
                "allowedDownloadHosts": ["download.windowsupdate.com", "update.microsoft.com"],
                "downloadDialogURL": "https://www.catalog.update.microsoft.com/DownloadDialog.aspx",
                "entries": [
                    {
                        "enabled": True,
                        "guest": "win7",
                        "arch": "x64",
                        "minBuild": 7601,
                        "maxBuild": 7601,
                        "order": 1,
                        "kb": "KB4490628",
                        "title": "Synthetic SSU",
                        "updateId": "00000000-0000-0000-0000-000000000001",
                        "filename": "windows6.1-kb4490628-x64_good.msu",
                        "isoFilename": "01_KB4490628_x64.msu",
                        "bytes": len(good_bytes),
                        "sha256": good_sha,
                        "url": "https://catalog.s.download.windowsupdate.com/c/good.msu",
                        "requiredForVirtioFS": True,
                        "requiredForModernHTTPS": False,
                    },
                    {
                        "enabled": True,
                        "guest": "win7",
                        "arch": "x64",
                        "minBuild": 7601,
                        "maxBuild": 7601,
                        "order": 2,
                        "kb": "KB4474419",
                        "title": "Synthetic SHA-2",
                        "updateId": "00000000-0000-0000-0000-000000000002",
                        "filename": "windows6.1-kb4474419-v3-x64_bad.msu",
                        "isoFilename": "02_KB4474419_x64.msu",
                        "bytes": len(bad_bytes),
                        "sha256": expected_bad_sha,
                        "url": "https://catalog.s.download.windowsupdate.com/c/bad.msu",
                        "requiredForVirtioFS": True,
                        "requiredForModernHTTPS": False,
                    },
                ],
            }
            synth_cat_path = root / "synth-catalog.json"
            synth_cat_path.write_text(json.dumps(synth_catalog), encoding="utf-8")

            src = root / "catalog_probe.m"
            bin_path = root / "catalog_probe"
            src.write_text(OBJC_CATALOG_PROBE, encoding="utf-8")
            subprocess.run(
                (
                    "xcrun", "clang", "-fobjc-arc",
                    "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                    "-I", str(VIM_DIR),
                    str(src),
                    str(VIM_DIR / "VIMWindowsUpdateCatalog.m"),
                    "-framework", "Cocoa",
                    "-o", str(bin_path),
                ),
                check=True,
            )
            env = dict(os.environ)
            env["VAG_TEST_EXPRESS_TEMPLATES"] = str(TOOLS_DIR / "ExpressInstall")
            res = subprocess.run(
                [str(bin_path), str(CATALOG_JSON), str(synth_cat_path), str(seed_dir), str(out_dir)],
                capture_output=True,
                text=True,
                env=env,
            )
            self.assertEqual(res.returncode, 0, msg=f"ObjC update catalog probe failed:\n{res.stderr}")

            # Verify Path B pure-MSU VAGWindowsUpdates.iso contents & WinFsp FLOSS isolation!
            repair_iso = out_dir / "VAGWindowsUpdates.iso"
            self.assertTrue(repair_iso.is_file())
            with iso_inspect.mount_iso_readonly(repair_iso) as mnt:
                self.assertIsNotNone(iso_inspect.find_ci(mnt.mount_point, "VAG_UPDATES.TAG"))
                manifest_p = iso_inspect.find_ci(mnt.mount_point, "updates", "manifest.json")
                self.assertIsNotNone(manifest_p)
                assert manifest_p is not None
                manifest = json.loads(manifest_p.read_text(encoding="utf-8"))
                self.assertEqual(manifest["schemaVersion"], 1)
                self.assertEqual(len(manifest["updates"]), 1)
                self.assertEqual(manifest["updates"][0]["isoFilename"], "01_KB4490628_x64.msu")
                self.assertEqual(manifest["updates"][0]["sha256"], good_sha)
                msu_p = iso_inspect.find_ci(mnt.mount_point, "updates", "01_KB4490628_x64.msu")
                self.assertIsNotNone(msu_p)
                assert msu_p is not None
                self.assertEqual(msu_p.read_bytes(), good_bytes)
                cmd_p = iso_inspect.find_ci(mnt.mount_point, "InstallUpdates.cmd")
                self.assertIsNotNone(cmd_p)
                assert cmd_p is not None
                cmd_raw = cmd_p.read_bytes()
                self.assertIn(b"\r\n", cmd_raw)
                cmd_txt = cmd_raw.decode("ascii")
                self.assertIn("expand.exe", cmd_txt)
                self.assertIn("-F:Windows*.cab", cmd_txt)
                self.assertIn("dism.exe", cmd_txt)
                self.assertIn("Sysnative", cmd_txt)
                self.assertIn("call :install_one", cmd_txt)
                self.assertIn('if defined SUB if exist "%SUB%" rd /s /q "%SUB%"', cmd_txt)
                self.assertNotIn("wusa.exe", cmd_txt.lower())
                # Compliance red line: ZERO WinFsp or Guest Tools binaries in VAGWindowsUpdates.iso!
                all_names = [p.name.lower() for p in mnt.mount_point.rglob("*")]
                for forbidden in ("winfsp", "virtiofs.exe", "setup.exe", "installtools.bat"):
                    self.assertFalse(any(forbidden in n for n in all_names), f"Forbidden {forbidden} found in VAGWindowsUpdates.iso")

            # Verify unified GUI VAGExpressSetup.iso contains Express scripts + Joliet-safe updates/.
            express_iso = out_dir / "VAGExpressSetup.iso"
            self.assertTrue(express_iso.is_file())
            with iso_inspect.mount_iso_readonly(express_iso) as mnt:
                self.assertIsNotNone(iso_inspect.find_ci(mnt.mount_point, "VAG_EXPRESS.TAG"))
                self.assertIsNotNone(iso_inspect.find_ci(mnt.mount_point, "Autounattend.xml"))
                self.assertIsNotNone(iso_inspect.find_ci(mnt.mount_point, "express", "stage-express.cmd"))
                self.assertIsNotNone(iso_inspect.find_ci(mnt.mount_point, "express", "post-install.cmd"))
                cfg_p = iso_inspect.find_ci(mnt.mount_point, "express", "express.cfg")
                assert cfg_p is not None
                self.assertIn("VAG_HAS_UPDATES=1", cfg_p.read_text(encoding="ascii"))
                self.assertIsNotNone(iso_inspect.find_ci(mnt.mount_point, "updates", "01_KB4490628_x64.msu"))
                self.assertIsNotNone(iso_inspect.find_ci(mnt.mount_point, "updates", "manifest.json"))

    def test_python_cli_cache_seed_redirect_whitelist_and_offline_mode(self) -> None:
        # 1. URL whitelist & redirect handler enforcement.
        self.assertTrue(vm_create.is_allowed_update_url("https://catalog.s.download.windowsupdate.com/a.msu"))
        self.assertTrue(vm_create.is_allowed_update_url("https://www.catalog.update.microsoft.com/DownloadDialog.aspx"))
        for bad_url in (
            "http://catalog.s.download.windowsupdate.com/a.msu",
            "https://evil.com/a.msu",
            "https://evilwindowsupdate.com/a.msu",
            "https://user:pass@download.windowsupdate.com/a.msu",
        ):
            self.assertFalse(vm_create.is_allowed_update_url(bad_url), f"Must reject {bad_url}")

        handler = vm_create._StrictMicrosoftRedirectHandler()
        req = vm_create.urllib.request.Request("https://catalog.s.download.windowsupdate.com/a.msu")
        with self.assertRaises(vm_create.UpdateIntegrityError):
            handler.redirect_request(req, None, 302, "Found", {}, "https://evil.example.com/a.msu")
        with self.assertRaises(vm_create.UpdateIntegrityError):
            handler.redirect_request(req, None, 302, "Found", {}, "http://catalog.s.download.windowsupdate.com/a.msu")

        # 1b. Preferred filename match in DownloadDialog.aspx HTML parser.
        html = (
            "downloadInformation[0].files[0].url = 'https://evil.com/target.msu'; "
            "downloadInformation[0].files[1].url = 'https:\\/\\/catalog.s.download.windowsupdate.com\\/c\\/other.msu'; "
            "downloadInformation[0].files[2].url = 'https:\\/\\/catalog.s.download.windowsupdate.com\\/c\\/target.msu';"
        )
        self.assertEqual(
            vm_create.extract_download_url_from_catalog_dialog_html(html, preferred_filename="target.msu"),
            "https://catalog.s.download.windowsupdate.com/c/target.msu",
        )
        self.assertEqual(
            vm_create.extract_download_url_from_catalog_dialog_html(html),
            "https://catalog.s.download.windowsupdate.com/c/other.msu",
        )

        # 2. Seed import, offline strict fail-closed vs offline cache-hit, and Express ISO packaging.
        with tempfile.TemporaryDirectory(prefix="vag-test-py-updates-", dir="/tmp") as td:
            root = Path(td)
            seed_dir = root / "seed"
            cache_dir = root / "cache"
            seed_dir.mkdir()

            payload = b"MSCF" + b"cli-synthetic-update-" * 32
            sha = hashlib.sha256(payload).hexdigest()
            (seed_dir / "windows6.1-kb4490628-x64_cli.msu").write_bytes(payload)

            cat_path = root / "cat.json"
            cat_path.write_text(
                json.dumps(
                    {
                        "schemaVersion": 1,
                        "entries": [
                            {
                                "enabled": True,
                                "guest": "win7",
                                "arch": "x64",
                                "minBuild": 7601,
                                "maxBuild": 7601,
                                "order": 1,
                                "kb": "KB4490628",
                                "title": "CLI SSU",
                                "updateId": "00000000-0000-0000-0000-000000000001",
                                "filename": "windows6.1-kb4490628-x64_cli.msu",
                                "isoFilename": "01_KB4490628_x64.msu",
                                "bytes": len(payload),
                                "sha256": sha,
                                "url": "https://catalog.s.download.windowsupdate.com/c/cli.msu",
                            }
                        ],
                    }
                ),
                encoding="utf-8",
            )

            # Offline mode with empty cache & no seed MUST fail closed.
            with self.assertRaises(vm_create.UpdateNetworkError):
                vm_create.ensure_updates_staged(
                    guest="win7",
                    arch="x64",
                    build=7601,
                    mode="offline",
                    cache_dir=cache_dir,
                    seed_dir=root / "nonexistent-seed",
                    catalog_path=cat_path,
                )

            # Offline mode with valid seed imports to cache and stages cleanly.
            staged, meta = vm_create.ensure_updates_staged(
                guest="win7",
                arch="x64",
                build=7601,
                mode="offline",
                cache_dir=cache_dir,
                seed_dir=seed_dir,
                catalog_path=cat_path,
            )
            self.assertEqual(len(staged), 1)
            self.assertEqual(meta["imported_from_seed"], 1)
            self.assertEqual(meta["status"], "cached")

            # Second offline call without seed reuses persistent cache with 0 imports.
            staged2, meta2 = vm_create.ensure_updates_staged(
                guest="win7",
                arch="x64",
                build=7601,
                mode="offline",
                cache_dir=cache_dir,
                seed_dir=root / "nonexistent-seed",
                catalog_path=cat_path,
            )
            self.assertEqual(len(staged2), 1)
            self.assertEqual(meta2["imported_from_seed"], 0)
            self.assertEqual(meta2["status"], "cached")

            # Build Express ISO via CLI helper and verify Joliet-safe updates/ + VAG_HAS_UPDATES=1.
            out_iso = root / "cli-express.iso"
            info = vm_create.build_express_setup_iso(
                output_iso=out_iso,
                guest="win7",
                arch="x64",
                build="7601",
                installer_kind="wim",
                autounattend_bytes=b"<unattend/>",
                guest_tools_mode="skip",
                guest_tools_source=None,
                with_harness=False,
                harness_dir=None,
                driver_dir=None,
                compact_os="off",
                cleanup_dism=False,
                auto_reboot=True,
                staged_updates=staged2,
            )
            self.assertEqual(info["bundled_updates"], 1)
            with iso_inspect.mount_iso_readonly(out_iso) as mnt:
                cfg_p = iso_inspect.find_ci(mnt.mount_point, "express", "express.cfg")
                assert cfg_p is not None
                self.assertIn("VAG_HAS_UPDATES=1", cfg_p.read_text(encoding="ascii"))
                msu_p = iso_inspect.find_ci(mnt.mount_point, "updates", "01_KB4490628_x64.msu")
                assert msu_p is not None
                self.assertEqual(msu_p.read_bytes(), payload)
                mf_p = iso_inspect.find_ci(mnt.mount_point, "updates", "manifest.json")
                assert mf_p is not None
                self.assertEqual(json.loads(mf_p.read_text(encoding="utf-8"))["updates"][0]["sha256"], sha)

            # Reject >60-char Joliet isoFilename.
            with self.assertRaises(vm_create.UpdateIntegrityError):
                vm_create.build_express_setup_iso(
                    output_iso=root / "bad-joliet.iso",
                    guest="win7",
                    arch="x64",
                    build="7601",
                    installer_kind="wim",
                    autounattend_bytes=b"<unattend/>",
                    guest_tools_mode="skip",
                    guest_tools_source=None,
                    with_harness=False,
                    harness_dir=None,
                    driver_dir=None,
                    compact_os="off",
                    cleanup_dism=False,
                    auto_reboot=True,
                    staged_updates=[
                        {
                            **staged2[0],
                            "isoFilename": "windows6.1-kb4474419-v3-x64_b5614c6cea5cb4e198717789633dca16308ef79c.msu",
                        }
                    ],
                )


if __name__ == "__main__":
    unittest.main()
