#!/usr/bin/env python3
"""Unit tests for Virtual Aero Glass Offline KB & Software Depot."""
from __future__ import annotations

import copy
import hashlib
import http.client
import importlib.util
import io
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import unittest
from contextlib import redirect_stdout


REPO_ROOT = Path(__file__).resolve().parents[2]
DEPOT_SCRIPT = REPO_ROOT / "Source" / "tools" / "vag-depot-sync.py"
DEPOT_MANIFEST_DIR = REPO_ROOT / "Source" / "tools" / "Depot"


def _load_depot():
    spec = importlib.util.spec_from_file_location("vag_depot_sync_test_mod", DEPOT_SCRIPT)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["vag_depot_sync_test_mod"] = mod
    spec.loader.exec_module(mod)
    return mod


depot = _load_depot()


class TestDepotManifestsAndPlanner(unittest.TestCase):
    def test_validate_manifests_and_toposort_dags(self) -> None:
        kb = depot.load_kb_matrix()
        pkg = depot.load_pkg_catalog()
        summary = depot.validate_manifests(kb, pkg)
        self.assertGreaterEqual(summary["os_profiles"], 7)
        self.assertGreaterEqual(summary["packages"], 10)
        self.assertIn("tier1-win10", pkg["profiles"])
        self.assertIn("tier1-xp", pkg["profiles"])
        self.assertIn("lab-freeze", pkg["profiles"])

        # Cycle detection guard
        bad_kb = copy.deepcopy(kb)
        bad_kb["os_profiles"]["win7-sp1"]["packages"][0]["depends_on"] = ["kb4536952"]
        with self.assertRaises(depot.DepotError) as ctx:
            depot.validate_manifests(bad_kb, pkg)
        self.assertIn("cycle", str(ctx.exception).lower())

        # Unknown dependency guard
        bad_pkg = copy.deepcopy(pkg)
        bad_pkg["packages"][0]["depends_on"] = ["does-not-exist"]
        with self.assertRaises(depot.DepotError) as ctx2:
            depot.validate_manifests(kb, bad_pkg)
        self.assertIn("unknown", str(ctx2.exception).lower())

    def test_cross_era_plan_resolution_and_transitive_deps(self) -> None:
        kb = depot.load_kb_matrix()
        pkg = depot.load_pkg_catalog()

        # Win10 22H2 x64 tier1-win10: lab_freeze + BOTH x64 & x86 VC++ 2015-2022 + DX9 + 7-Zip x64
        p_w10 = depot.build_provision_plan(
            kb_matrix=kb,
            pkg_catalog=pkg,
            os_profile_id="win10-22h2",
            arch="x64",
            profiles=["tier1-win10"],
        )
        self.assertTrue(p_w10["apply_lab_freeze"])
        pkg_pairs = [(p["id"], p["variant"]) for p in p_w10["packages"]]
        self.assertIn(("vcredist-2015-2022", "x64"), pkg_pairs)
        self.assertIn(("vcredist-2015-2022", "x86"), pkg_pairs)
        self.assertIn(("dx9-june2010", "any"), pkg_pairs)
        self.assertIn(("7zip", "x64"), pkg_pairs)

        # XP SP3 x86 tier1-xp + kb-core (CHS language binding)
        p_xp = depot.build_provision_plan(
            kb_matrix=kb,
            pkg_catalog=pkg,
            os_profile_id="winxp-sp3",
            arch="x86",
            lang="chs",
            profiles=["tier1-xp"],
            kb_stages=["kb-core"],
        )
        self.assertTrue(p_xp["apply_lab_freeze"])
        xp_kb_rels = [k["relpath"] for k in p_xp["kbs"]]
        self.assertTrue(all("/chs/" in r for r in xp_kb_rels), xp_kb_rels)
        xp_pkgs = [p["id"] for p in p_xp["packages"]]
        self.assertIn("vcredist-xp-2008", xp_pkgs)
        self.assertIn("dx9-june2010", xp_pkgs)
        self.assertNotIn("vcredist-2015-2022", xp_pkgs)

        # Win7 SP1 KB dependency transitive closure: requesting kb4474419 pulls kb3020369 -> kb4490628 -> kb4474419
        p_w7 = depot.build_provision_plan(
            kb_matrix=kb,
            pkg_catalog=pkg,
            os_profile_id="win7-sp1",
            arch="x64",
            extra_kbs=["kb4474419"],
        )
        ids = [k["id"] for k in p_w7["kbs"]]
        self.assertEqual(ids, ["kb3020369", "kb4490628", "kb4474419"])

        # Vista SP2 PU dependency: kb2117917 pulls kb971512 first
        p_vista = depot.build_provision_plan(
            kb_matrix=kb,
            pkg_catalog=pkg,
            os_profile_id="vista-sp2",
            arch="x86",
            extra_kbs=["kb2117917"],
            profiles=["base-runtime"],
        )
        self.assertEqual([k["id"] for k in p_vista["kbs"]], ["kb971512", "kb2117917"])
        vista_pkgs = [p["id"] for p in p_vista["packages"]]
        self.assertIn("vcredist-aio-vista", vista_pkgs)
        self.assertNotIn("vcredist-2015-2022", vista_pkgs)

    def test_lab_freeze_scripts_are_strict_ascii_crlf(self) -> None:
        kb = depot.load_kb_matrix()
        for os_id in kb["os_profiles"]:
            raw = depot.render_lab_freeze_cmd(kb, os_id)
            text = raw.decode("ascii")
            self.assertIn("\r\n", text)
            self.assertEqual(text.replace("\r\n", ""), text.replace("\r\n", "").replace("\n", ""))
            if os_id == "win10-22h2":
                self.assertIn("HiberbootEnabled", text)
                self.assertIn("TargetReleaseVersionInfo", text)
                self.assertIn("Add-MpPreference", text)
            if os_id == "winxp-sp3":
                self.assertNotIn("powershell", text.lower())
                self.assertNotIn("bcdedit", text.lower())

    def test_depot_root_required_without_env_or_flag(self) -> None:
        old = os.environ.pop("VAG_DEPOT_ROOT", None)
        try:
            with self.assertRaises(depot.DepotError):
                depot.resolve_depot_root(None, required=True)
        finally:
            if old is not None:
                os.environ["VAG_DEPOT_ROOT"] = old


class TestDepotSyncVerifyAndHttpServer(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="vag-test-depot-", dir="/tmp"))
        self.depot_root = self.tmp / "depot"
        self.import_dir = self.tmp / "incoming"
        self.secret_outside = self.tmp / "outside_secret.txt"
        self.depot_root.mkdir(parents=True)
        self.import_dir.mkdir(parents=True)
        self.secret_outside.write_text("TOP_SECRET_OUTSIDE", encoding="utf-8")

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_local_import_verify_and_tamper_detection(self) -> None:
        kb = depot.load_kb_matrix()
        pkg = depot.load_pkg_catalog()

        # Populate fake installer payloads matching tier1-win10 x64 filenames
        payloads = {
            "vc_redist.x64.exe": b"MZ_FAKE_VC_X64_PAYLOAD",
            "vc_redist.x86.exe": b"MZ_FAKE_VC_X86_PAYLOAD",
            "directx_Jun2010_redist.exe": b"MZ_FAKE_DX9_PAYLOAD",
            "7z2409-x64.msi": b"MSI_FAKE_7ZIP_PAYLOAD",
        }
        for name, data in payloads.items():
            (self.import_dir / name).write_bytes(data)

        plan = depot.build_provision_plan(
            kb_matrix=kb,
            pkg_catalog=pkg,
            os_profile_id="win10-22h2",
            arch="x64",
            profiles=["tier1-win10"],
        )
        artifacts = list(plan["kbs"]) + list(plan["packages"])

        # Dry-run writes nothing
        dry = depot.sync_artifacts(self.depot_root, artifacts, dry_run=True, from_local_dir=self.import_dir)
        self.assertEqual(dry["synced"], 0)
        self.assertFalse((self.depot_root / depot.LOCK_FILENAME).exists())

        # Real offline import populates depot + lockfile
        res = depot.sync_artifacts(self.depot_root, artifacts, dry_run=False, from_local_dir=self.import_dir)
        self.assertEqual(res["failed"], 0)
        self.assertEqual(res["synced"], 4)
        self.assertTrue((self.depot_root / depot.LOCK_FILENAME).is_file())

        ver_ok = depot.verify_depot(self.depot_root, kb, pkg)
        self.assertTrue(ver_ok["ok"])
        self.assertEqual(ver_ok["checked"], 4)

        # Tamper with one cached file -> verify MUST fail!
        cached_dx = self.depot_root / "pkgs" / "dx9-june2010" / "any" / "directx_Jun2010_redist.exe"
        cached_dx.write_bytes(b"CORRUPTED_BYTES")
        ver_bad = depot.verify_depot(self.depot_root, kb, pkg)
        self.assertFalse(ver_bad["ok"])
        self.assertEqual(len(ver_bad["mismatches"]), 1)

    def test_http_server_serving_and_traversal_guards(self) -> None:
        kb = depot.load_kb_matrix()
        pkg = depot.load_pkg_catalog()

        # Stage one cached artifact + one malicious symlink escaping depot_root
        pkg_file = self.depot_root / "pkgs" / "7zip" / "x64" / "7z2409-x64.msi"
        pkg_file.parent.mkdir(parents=True, exist_ok=True)
        body = b"FAKE_7ZIP_BINARY_DATA_12345"
        pkg_file.write_bytes(body)
        expected_sha = hashlib.sha256(body).hexdigest()

        evil_link = self.depot_root / "pkgs" / "7zip" / "x64" / "escape.bin"
        os.symlink(self.secret_outside, evil_link)

        httpd, _thread = depot.start_depot_server(
            self.depot_root,
            bind="127.0.0.1",
            port=0,
            kb_matrix=kb,
            pkg_catalog=pkg,
            quiet=True,
        )
        port = httpd.server_address[1]
        try:
            def req(method: str, path: str) -> tuple[int, dict[str, str], bytes]:
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    conn.request(method, path)
                    r = conn.getresponse()
                    data = r.read()
                    hdrs = {k.lower(): v for k, v in r.getheaders()}
                    return r.status, hdrs, data
                finally:
                    conn.close()

            # 1. Health & sanitized manifest (zero host path leaks)
            st, _h, raw = req("GET", "/health")
            self.assertEqual(st, 200)
            self.assertTrue(json.loads(raw)["ok"])

            st, _h, raw = req("GET", "/manifest.json")
            self.assertEqual(st, 200)
            self.assertNotIn(str(self.depot_root), raw.decode("utf-8"))

            # 2. Dynamic lab-freeze script
            st, h, raw = req("GET", "/scripts/lab-freeze-win10-22h2.cmd")
            self.assertEqual(st, 200)
            self.assertEqual(h["x-vag-sha256"], hashlib.sha256(raw).hexdigest())
            self.assertIn(b"HiberbootEnabled", raw)

            # 3. Cached package GET & HEAD
            st, h, raw = req("GET", "/pkgs/7zip/x64/7z2409-x64.msi")
            self.assertEqual(st, 200)
            self.assertEqual(raw, body)
            self.assertEqual(h["x-vag-sha256"], expected_sha)

            st, h, raw = req("HEAD", "/pkgs/7zip/x64/7z2409-x64.msi")
            self.assertEqual(st, 200)
            self.assertEqual(raw, b"")
            self.assertEqual(h["content-length"], str(len(body)))

            # 4. Security guards: traversal, URL-encoded traversal, symlink escape, lockfile, methods
            for bad_path in (
                "/pkgs/../../outside_secret.txt",
                "/pkgs/%2e%2e/%2e%2e/outside_secret.txt",
                "/pkgs/7zip/x64/escape.bin",
                "/depot-lock.json",
                "/../outside_secret.txt",
                "/pkgs/..\\outside_secret.txt",
            ):
                st, _h, raw = req("GET", bad_path)
                self.assertIn(st, (403, 404), f"Expected 403/404 for {bad_path}, got {st}")
                self.assertNotIn(b"TOP_SECRET_OUTSIDE", raw)

            for method in ("POST", "PUT", "DELETE"):
                st, _h, _raw = req(method, "/pkgs/7zip/x64/7z2409-x64.msi")
                self.assertEqual(st, 405)
        finally:
            httpd.shutdown()
            httpd.server_close()

    def test_oss_privacy_gate_on_depot_files(self) -> None:
        files_to_scan = [
            DEPOT_SCRIPT,
            DEPOT_MANIFEST_DIR / "kb-matrix.json",
            DEPOT_MANIFEST_DIR / "pkg-catalog.json",
            REPO_ROOT / "Source" / "tools" / "vag-ctl.py",
        ]
        forbidden = re.compile(r"/Users/[A-Za-z0-9._-]+/|C:\\\\?Dev\\|~/(?:Downloads|Data)/|\.vmpal\b")
        for fp in files_to_scan:
            text = fp.read_text(encoding="utf-8")
            m = forbidden.search(text)
            self.assertIsNone(m, f"Forbidden host/private token {m.group(0) if m else ''} found in {fp}")

    def test_cli_validate_and_plan_json(self) -> None:
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = depot.main(["--json", "validate"])
        self.assertEqual(rc, 0)
        self.assertTrue(json.loads(buf.getvalue())["ok"])

        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = depot.main(["--json", "plan", "--os", "win10-1507", "--arch", "x86", "--profile", "tier1-win10"])
        self.assertEqual(rc, 0)
        out = json.loads(buf.getvalue())
        self.assertEqual(out["os_profile"], "win10-1507")
        self.assertTrue(out["apply_lab_freeze"])

    def test_download_rejects_non_http_url_schemes_and_no_defrag_typo(self) -> None:
        # Reject file://, ftp://, data:, and schemeless URLs before opening any transport
        for bad_url in (
            f"file://{self.secret_outside}",
            "ftp://example.com/file.msu",
            "data:text/plain;base64,SGVsbG8=",
            "/etc/passwd",
            "http:///missing-host.cab",
        ):
            with self.assertRaises(depot.DepotError):
                depot._download_to_file_atomic(bad_url, self.depot_root / "bad.bin", "")
            self.assertFalse((self.depot_root / "bad.bin").exists())

        # Regression guard for kb-matrix.json ScheduledDefrag task name
        kb_text = (DEPOT_MANIFEST_DIR / "kb-matrix.json").read_text(encoding="utf-8")
        self.assertNotIn("ScheduledScheduledDefrag", kb_text)


if __name__ == "__main__":
    unittest.main()
