"""Automated tests for Virtual Aero Glass local QA benchmark ISO toolchain.

LOCAL QA / BENCHMARK GATE ONLY:
  Runs cleanly in OSS/CI with zero private host paths. Set VAG_BENCH_ROOT to
  also verify locally built benchmark ISOs and manifests.
"""

from __future__ import annotations

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import time
import unittest
import zipfile


REPO_ROOT = Path(__file__).resolve().parents[2]
TOOL_PATH = REPO_ROOT / "Source" / "tools" / "vag-bench-iso.py"
CATALOG_PATH = REPO_ROOT / "Source" / "tools" / "BenchISO" / "catalog.json"
RUNNER_CMD_PATH = REPO_ROOT / "Source" / "tools" / "BenchISO" / "vag-bench-run.cmd"
QEMU_BIN = REPO_ROOT / "Source" / "Build" / "QEMU-arm64" / "qemu-system-x86_64"
ENV_BENCH_ROOT = os.environ.get("VAG_BENCH_ROOT", "").strip()

SPEC = importlib.util.spec_from_file_location("vag_bench_iso", TOOL_PATH)
BENCH = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(BENCH)


def _qmp_query_block(sock_path: Path, timeout: float = 10.0) -> list[dict]:
    deadline = time.monotonic() + timeout
    while not sock_path.exists():
        if time.monotonic() > deadline:
            raise TimeoutError(f"QMP socket did not appear: {sock_path}")
        time.sleep(0.05)

    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.settimeout(timeout)
        s.connect(str(sock_path))
        f = s.makefile("rwb", buffering=0)

        def recv_json() -> dict:
            while True:
                line = f.readline()
                if not line:
                    raise EOFError("QMP closed unexpectedly")
                msg = json.loads(line.decode("utf-8"))
                if "event" in msg:
                    continue
                return msg

        greeting = recv_json()
        assert "QMP" in greeting, f"Unexpected QMP greeting: {greeting}"

        f.write(b'{"execute":"qmp_capabilities"}\n')
        caps = recv_json()
        assert "return" in caps, f"qmp_capabilities failed: {caps}"

        f.write(b'{"execute":"query-block"}\n')
        blk = recv_json()
        assert "return" in blk, f"query-block failed: {blk}"
        return blk["return"]


def _qmp_quit(sock_path: Path, timeout: float = 5.0) -> None:
    if not sock_path.exists():
        return
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout)
            s.connect(str(sock_path))
            f = s.makefile("rwb", buffering=0)
            f.readline()
            f.write(b'{"execute":"qmp_capabilities"}\n')
            f.readline()
            f.write(b'{"execute":"quit"}\n')
            f.readline()
    except OSError:
        pass


class BenchIsoStaticContractsTest(unittest.TestCase):
    def test_catalog_schema_and_uniqueness(self) -> None:
        catalog = BENCH.load_catalog(CATALOG_PATH)
        self.assertEqual(catalog["udf_version"], "1.02")
        self.assertGreaterEqual(catalog["schema_version"], 2)
        self.assertEqual(set(catalog["suites"].keys()), {"portable", "3dmark", "pcmark"})

        seen_ids: set[str] = set()
        for tool in catalog["tools"]:
            tid = tool["id"]
            self.assertNotIn(tid, seen_ids, f"Duplicate tool id: {tid}")
            seen_ids.add(tid)
            self.assertIn(tool["tier"], {"A", "B", "C", "D"})
            self.assertIn(tool["iso"], catalog["suites"])
            self.assertIsInstance(tool.get("os_min_build"), int, f"Missing integer os_min_build for {tid}")
            self.assertTrue(tool["official_url"].startswith(("http://", "https://")))
            if tool["acquisition"] == "official_direct":
                self.assertTrue(tool.get("assets"), f"Missing assets for {tid}")
                for asset in tool["assets"]:
                    self.assertTrue(asset["url"].startswith("https://"))

    def test_runner_cmd_iron_rules_and_continuous_nt_versioning(self) -> None:
        raw = RUNNER_CMD_PATH.read_bytes()
        text = raw.decode("ascii")
        # Strict CRLF line endings (XP cmd.exe goto safety)
        self.assertNotIn(b"\n", raw.replace(b"\r\n", b""), "Bare LF found in vag-bench-run.cmd")
        # Iron Rule 4: never place a single backslash immediately before a closing quote
        self.assertNotIn(b'\\"', raw, 'Trailing backslash before quote (\\") found in vag-bench-run.cmd')
        # Iron Rule 1: root tag-file drive discovery across D-Z
        self.assertIn("VAG_BENCH_PORTABLE.TAG", text)
        self.assertIn("VAG_BENCH_3DMARK.TAG", text)
        self.assertIn("VAG_BENCH_PCMARK.TAG", text)
        self.assertIn("for %%D in (D E F G H I J K L M N O P Q R S T U V W X Y Z)", text)
        # Iron Rule 2: language-independent mklink capability probe
        self.assertIn('cmd /c "mklink /?" >nul 2>&1 && set "HAS_MKLINK=1"', text)
        self.assertNotIn("ver | findstr", text.lower())
        # Iron Rule 3: attrib -R after xcopy + checked xcopy error handling
        self.assertIn("attrib -R", text)
        self.assertIn("if errorlevel 1", text)
        # Continuous NT version parsing (XP/Win2k -> Win11) instead of binary IS_WIN10_PLUS
        self.assertNotIn("IS_WIN10_PLUS", text)
        self.assertIn("CurrentMajorVersionNumber", text)
        self.assertIn("CurrentMinorVersionNumber", text)
        self.assertIn("CurrentBuildNumber", text)
        self.assertIn("OS_VER_NUM", text)
        self.assertIn("OS_BUILD_NUM", text)
        # Explicit goto error handling instead of fragile `call ... & exit /b 3`
        self.assertNotIn("call :missing_bin", text)
        self.assertIn("goto :err_missing_bin", text)
        self.assertIn("goto :err_os_too_old", text)
        self.assertIn("goto :err_need_x64", text)
        # Multi-era support (Cinebench 2000..2026, Unigine 5-era, CDM v6/v9, DiskSpd XP/v20/v23, 3DMark 2000..11, PCMark 2002..8)
        for token in ("cb24", "cb2026", "cinebench", "cdm6", "cdm9", "diskspd-xp", "3dmark2000", "3dmark2001", "pcmark2002", "pcmark04", "pcmark05", "pcmark8"):
            self.assertIn(token, text)
        self.assertIn('-data_path "../data/"', text)
        # Real-guest verified CLI flags (vag_dxtest --out-dir, dbgviewcli --accepteula -l, y-cruncher skip-warnings)
        self.assertIn('"%BIN%" --out-dir "%W%" --json "%W%\\dxtest.json"', text)
        self.assertNotIn('"%BIN%" --out "%W%"', text)
        self.assertIn('"%BIN%" --accepteula -l "%OUT_ROOT%\\dbgview.log"', text)
        self.assertNotIn('/accepteula /l ', text)
        self.assertIn('"%BIN%" skip-warnings bench 25m -o "%W%"', text)

    def test_zip_slip_symlink_and_volume_name_guards(self) -> None:
        with tempfile.TemporaryDirectory(prefix="vag-test-benchiso-guards-", dir="/tmp") as td:
            td_p = Path(td)
            evil_zip = td_p / "evil.zip"
            with zipfile.ZipFile(evil_zip, "w") as zf:
                zf.writestr("../../outside.txt", "pwned")
            with self.assertRaises(ValueError):
                BENCH.extract_zip_mapped(evil_zip, td_p / "out")

            stage = td_p / "stage"
            stage.mkdir()
            outside = td_p / "secret.txt"
            outside.write_text("secret", encoding="utf-8")
            (stage / "link.txt").symlink_to(outside)
            with self.assertRaises(ValueError):
                BENCH._collect_staging_files(stage)

        with self.assertRaises(ValueError):
            BENCH.validate_volume_name("")
        with self.assertRaises(ValueError):
            BENCH.validate_volume_name("A" * 33)
        with self.assertRaises(ValueError):
            BENCH.validate_volume_name("BAD/VOL")
        self.assertEqual(BENCH.validate_volume_name("VAG_BENCH_PORT"), "VAG_BENCH_PORT")

    def test_tool_is_staged_ignores_clutter_and_supports_globs(self) -> None:
        catalog = BENCH.load_catalog(CATALOG_PATH)
        with tempfile.TemporaryDirectory(prefix="vag-test-benchiso-staged-", dir="/tmp") as td:
            staging = Path(td) / "staging"
            # Fallback empty-expected tool must ignore .DS_Store & README.txt
            fake_tool = {"id": "fake", "iso": "portable", "staging_relpath": "mem/fake"}
            fake_dir = staging / "portable" / "mem" / "fake"
            fake_dir.mkdir(parents=True)
            (fake_dir / ".DS_Store").write_bytes(b"junk")
            (fake_dir / "._ghost").write_bytes(b"junk")
            (fake_dir / "README.txt").write_text("placeholder", encoding="utf-8")
            self.assertFalse(BENCH._tool_is_staged(staging, catalog, fake_tool))
            (fake_dir / "real_bench.exe").write_bytes(b"MZ")
            self.assertTrue(BENCH._tool_is_staged(staging, catalog, fake_tool))

            # Glob matching for Tier D installers (varying patch filenames & subdirs)
            t_3dm06 = next(t for t in catalog["tools"] if t["id"] == "3dmark06")
            inst_dir = staging / "3dmark" / "installers"
            inst_dir.mkdir(parents=True)
            self.assertFalse(BENCH._tool_is_staged(staging, catalog, t_3dm06))
            (inst_dir / "3DMark06_v121_custom.exe").write_bytes(b"MZ")
            self.assertTrue(BENCH._tool_is_staged(staging, catalog, t_3dm06))

    def test_oss_privacy_and_local_qa_notice_contracts(self) -> None:
        # Ensure zero hardcoded personal host paths, user-folder scans, or
        # real license keys in repo files (matched structurally, never embedding
        # real personal usernames or real product keys in the test itself).
        forbidden_patterns = [
            re.compile(r"/Users/[A-Za-z0-9._-]+/"),
            re.compile(r"~/(?:Downloads|Data)/"),
            re.compile(r"Data/Virtual\x20Aero\x20Glass/Benchmarks"),
            re.compile(r"\b(?:3DM(?:0[356]|V)|3D11|PCM(?:0[45]|V|[78]))-[A-Z0-9]{3,5}-[A-Z0-9]{4,5}\b"),
            re.compile(r"\b[A-Z0-9]{5}-[A-Z0-9]{5}-[A-Z0-9]{5}-[A-Z0-9]{5}\b"),
        ]
        for path in (TOOL_PATH, CATALOG_PATH, RUNNER_CMD_PATH, Path(__file__).resolve()):
            text = path.read_text(encoding="utf-8")
            for pat in forbidden_patterns:
                self.assertIsNone(
                    pat.search(text),
                    f"Forbidden private path or license key pattern {pat.pattern!r} matched in {path}",
                )
        self.assertIn("LOCAL QA", TOOL_PATH.read_text(encoding="utf-8"))
        self.assertIn("LOCAL QA", CATALOG_PATH.read_text(encoding="utf-8"))
        self.assertIn("LOCAL QA", RUNNER_CMD_PATH.read_text(encoding="utf-8"))
        # Generated README must reference cross-gen vag-ctl.py, never legacy win7-ctl.py
        self.assertIn("Source/tools/vag-ctl.py", TOOL_PATH.read_text(encoding="utf-8"))
        self.assertNotIn("win7-ctl.py", TOOL_PATH.read_text(encoding="utf-8"))

        # CLI must reject missing --root when VAG_BENCH_ROOT is unset
        env = dict(os.environ)
        env.pop("VAG_BENCH_ROOT", None)
        proc = subprocess.run(
            ["python3", str(TOOL_PATH), "status"],
            env=env,
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("VAG_BENCH_ROOT", proc.stderr)


class BenchIsoEndToEndTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp_dir = Path(tempfile.mkdtemp(prefix="vag-test-benchiso-e2e-", dir="/tmp"))

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp_dir, ignore_errors=True)

    def test_init_build_verify_udf102_cjk_longname_atomic_and_tamper(self) -> None:
        root = self.tmp_dir / "Benchmarks"
        rc = BENCH.main(["--root", str(root), "init"])
        self.assertEqual(rc, 0)

        # Verify generated Tier D scripts use wildcard :find_installer and ASCII + CRLF + zero \"
        for suite in ("3dmark", "pcmark"):
            cmd_bytes = (root / "staging" / suite / "install-suite.cmd").read_bytes()
            cmd_text = cmd_bytes.decode("ascii")
            self.assertNotIn(b"\n", cmd_bytes.replace(b"\r\n", b""))
            self.assertNotIn(b'\\"', cmd_bytes)
            self.assertIn(":find_installer", cmd_text)
            self.assertIn("LOCAL QA", cmd_text)

        # Verify build 3dmark & pcmark refresh stale install-suite.cmd AND preserve UL_LEGACY_KEYS.txt & keys/*
        for suite, sample_key_file in (
            ("3dmark", "3DMark06_LicenseKey.txt"),
            ("pcmark", "PCMark8_LicenseKey.txt"),
        ):
            s_root = root / "staging" / suite
            s_cmd = s_root / "install-suite.cmd"
            s_cmd.write_text("@echo STALE\r\n", encoding="ascii")
            s_root_keys = s_root / "UL_LEGACY_KEYS.txt"
            s_root_keys.write_bytes(f"SAMPLE-{suite.upper()}-SUMMARY\r\n".encode("ascii"))
            s_per_key = s_root / "keys" / sample_key_file
            s_per_key.write_bytes(f"SAMPLE-{suite.upper()}-KEY\r\n".encode("ascii"))
            self.assertEqual(BENCH.main(["--root", str(root), "build", suite]), 0)
            self.assertIn(":find_installer", s_cmd.read_text(encoding="ascii"))
            self.assertIn("UL_LEGACY_KEYS.txt", (s_root / "README.txt").read_text(encoding="ascii"))
            self.assertEqual(s_root_keys.read_bytes(), f"SAMPLE-{suite.upper()}-SUMMARY\r\n".encode("ascii"))
            self.assertEqual(s_per_key.read_bytes(), f"SAMPLE-{suite.upper()}-KEY\r\n".encode("ascii"))
            self.assertEqual(BENCH.main(["--root", str(root), "verify", suite]), 0)

        # Populate edge-case files: 10-level nesting, 120-char name, CJK UTF-16, macOS clutter
        port = root / "staging" / "portable"
        deep_dir = port / "diag" / "a" / "b" / "c" / "d" / "e" / "f" / "g" / "h" / "i" / "j"
        deep_dir.mkdir(parents=True, exist_ok=True)
        (deep_dir / "deep_payload.txt").write_text("deep-10-level-ok\n", encoding="utf-8")

        long_name = "L" * 116 + ".bin"
        self.assertEqual(len(long_name), 120)
        (port / "cpu" / long_name).write_bytes(os.urandom(4096))

        cjk_name = "中文长文件名测试_3DMark基准套件_虚拟玻璃_αβγ_测试数据.txt"
        (port / "gpu" / cjk_name).write_text("UTF-16 CJK UDF 1.02 payload\n", encoding="utf-8")

        (port / ".DS_Store").write_bytes(b"junk")
        (port / "cpu" / "._ghost").write_bytes(b"junk")

        rc = BENCH.main(["--root", str(root), "build", "portable"])
        self.assertEqual(rc, 0)

        iso_path = root / "isos" / "VAG-Bench-Portable.iso"
        manifest_path = root / "manifests" / "VAG-Bench-Portable.manifest.json"
        self.assertTrue(iso_path.is_file())
        self.assertTrue(manifest_path.is_file())

        udf = BENCH.inspect_udf_iso(iso_path)
        self.assertTrue(udf["pure_udf_102"], f"Expected pure UDF 1.02, got: {udf}")
        self.assertEqual(udf["revisions"], ["1.02"])
        self.assertFalse(udf["cd001"], "ISO9660/Joliet CD001 bridge must NOT be present")

        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        paths_in_manifest = {e["path"] for e in manifest["files"]}
        self.assertIn(f"cpu/{long_name}", paths_in_manifest)
        self.assertIn(f"gpu/{cjk_name}", paths_in_manifest)
        self.assertIn("diag/a/b/c/d/e/f/g/h/i/j/deep_payload.txt", paths_in_manifest)
        self.assertNotIn(".DS_Store", paths_in_manifest)
        self.assertNotIn("cpu/._ghost", paths_in_manifest)

        rc = BENCH.main(["--root", str(root), "verify", "portable"])
        self.assertEqual(rc, 0)

        # Atomic replacement test: hold open FD while rebuilding
        old_stat = iso_path.stat()
        old_sha = BENCH.sha256_file(iso_path)
        with iso_path.open("rb") as open_vm_fd:
            (port / "disk" / "added_after_v1.txt").write_text("v2-atomic-update\n", encoding="utf-8")
            rc = BENCH.main(["--root", str(root), "build", "portable"])
            self.assertEqual(rc, 0)

            new_stat = iso_path.stat()
            self.assertNotEqual(old_stat.st_ino, new_stat.st_ino, "ISO was overwritten in-place instead of atomic rename!")
            open_vm_fd.seek(0)
            h = hashlib.sha256()
            for chunk in iter(lambda: open_vm_fd.read(65536), b""):
                h.update(chunk)
            self.assertEqual(h.hexdigest(), old_sha, "Open FD to old ISO was corrupted during rebuild!")

        rc = BENCH.main(["--root", str(root), "verify", "portable"])
        self.assertEqual(rc, 0)

        # Negative test: 1-byte tamper must fail verify_iso
        tampered = self.tmp_dir / "tampered.iso"
        data = bytearray(iso_path.read_bytes())
        data[-512] ^= 0xFF
        tampered.write_bytes(data)
        with self.assertRaises(AssertionError):
            BENCH.verify_iso(tampered, manifest_path=manifest_path)

        # Build & verify pcmark scaffold ISO as well
        self.assertEqual(BENCH.main(["--root", str(root), "build", "pcmark"]), 0)
        self.assertEqual(BENCH.main(["--root", str(root), "verify", "pcmark"]), 0)

    def test_dual_qemu_concurrent_readonly_default_locking(self) -> None:
        if not QEMU_BIN.is_file():
            self.skipTest(f"QEMU binary not found: {QEMU_BIN}")

        env_iso = (Path(ENV_BENCH_ROOT) / "isos" / "VAG-Bench-Portable.iso") if ENV_BENCH_ROOT else None
        if env_iso and env_iso.is_file():
            iso_to_test = env_iso
            udf = BENCH.inspect_udf_iso(iso_to_test)
            self.assertTrue(udf["pure_udf_102"], f"Local ISO failed pure UDF 1.02 check: {udf}")
        else:
            root = self.tmp_dir / "QemuBench"
            self.assertEqual(BENCH.main(["--root", str(root), "init"]), 0)
            self.assertEqual(BENCH.main(["--root", str(root), "build", "portable"]), 0)
            iso_to_test = root / "isos" / "VAG-Bench-Portable.iso"

        sock1 = self.tmp_dir / "qmp1.sock"
        sock2 = self.tmp_dir / "qmp2.sock"

        def make_cmd(sock: Path, *, use_usb_bot: bool) -> list[str]:
            base = [
                str(QEMU_BIN),
                "-machine",
                "pc",
                "-m",
                "128",
                "-display",
                "none",
                "-S",
                "-nodefaults",
                "-drive",
                f"id=benchcd,if=none,media=cdrom,format=raw,readonly=on,file={iso_to_test}",
            ]
            if use_usb_bot:
                base += [
                    "-device",
                    "qemu-xhci,id=xhci,p2=8,p3=8",
                    "-device",
                    "usb-bot,id=image-usb-1,bus=xhci.0,port=4",
                    "-device",
                    "scsi-cd,id=cdrom0,bus=image-usb-1.0,drive=benchcd",
                ]
            else:
                base += ["-device", "ide-cd,id=cdrom0,drive=benchcd"]
            base += ["-qmp", f"unix:{sock},server=on,wait=off"]
            return base

        cmd1 = make_cmd(sock1, use_usb_bot=False)
        cmd2 = make_cmd(sock2, use_usb_bot=True)
        self.assertNotIn("locking=off", " ".join(cmd1))
        self.assertNotIn("locking=off", " ".join(cmd2))

        p1 = subprocess.Popen(cmd1, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        p2 = subprocess.Popen(cmd2, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        try:
            b1 = _qmp_query_block(sock1)
            b2 = _qmp_query_block(sock2)

            if p1.poll() is not None:
                err1 = p1.stderr.read() if p1.stderr else ""
                self.fail(f"QEMU instance 1 exited early (rc={p1.returncode}): {err1}")
            if p2.poll() is not None:
                err2 = p2.stderr.read() if p2.stderr else ""
                self.fail(f"QEMU instance 2 exited early (rc={p2.returncode}): {err2}")

            for idx, blocks in ((1, b1), (2, b2)):
                matched = [
                    b
                    for b in blocks
                    if b.get("device") == "benchcd"
                    and b.get("inserted", {}).get("ro") is True
                    and b.get("inserted", {}).get("file") == str(iso_to_test)
                ]
                self.assertEqual(
                    len(matched),
                    1,
                    f"QEMU instance {idx} did not report readonly benchcd for {iso_to_test}: {blocks}",
                )
        finally:
            _qmp_quit(sock1)
            _qmp_quit(sock2)
            for p in (p1, p2):
                try:
                    p.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait(timeout=5)
                if p.stderr:
                    p.stderr.close()

    @unittest.skipUnless(ENV_BENCH_ROOT, "Set VAG_BENCH_ROOT to verify locally built benchmark ISOs")
    def test_local_bench_root_all_built_isos_manifest(self) -> None:
        bench_root = Path(ENV_BENCH_ROOT)
        catalog = BENCH.load_catalog(CATALOG_PATH)
        checked = 0
        for suite_key, s_cfg in catalog["suites"].items():
            iso_path = bench_root / "isos" / s_cfg["iso_name"]
            if not iso_path.is_file():
                continue
            manifest_path = bench_root / "manifests" / f"{iso_path.stem}.manifest.json"
            res = BENCH.verify_iso(
                iso_path,
                manifest_path=manifest_path,
                expected_tag_file=s_cfg["tag_file"],
            )
            self.assertTrue(res["pure_udf_102"], f"{suite_key} is not pure UDF 1.02")
            self.assertEqual(res["udf_version"], "1.02")
            self.assertTrue(res["manifest_verified"])
            checked += 1
        self.assertGreaterEqual(checked, 1, "No built ISOs found under VAG_BENCH_ROOT/isos")


if __name__ == "__main__":
    unittest.main()
