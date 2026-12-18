#!/usr/bin/env python3
"""Unit tests for multi-VM Source/tools/vag-ctl.py."""
from __future__ import annotations

import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import stat
import tempfile
import threading
import time
import unittest
from contextlib import redirect_stdout


REPO_ROOT = Path(__file__).resolve().parents[2]
VAG_CTL_PATH = REPO_ROOT / "Source" / "tools" / "vag-ctl.py"


def load_vag_ctl():
    spec = importlib.util.spec_from_file_location("vag_ctl", VAG_CTL_PATH)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["vag_ctl"] = mod
    spec.loader.exec_module(mod)
    return mod


import sys  # noqa: E402

vag_ctl = load_vag_ctl()


class MockAppResponder:
    """Simulates Virtual Aero Glass.app processing Channel A Request.json files."""

    def __init__(self, diag_dir: Path, session_id: str, handler):
        self.diag_dir = diag_dir
        self.session_id = session_id
        self.handler = handler
        self.received: list[dict] = []
        self.private_inputs: list[bytes] = []
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._loop, daemon=True)

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        self._thread.join(timeout=2.0)

    def _loop(self) -> None:
        req_fp = self.diag_dir / "Request.json"
        res_fp = self.diag_dir / "Result.json"
        in_fp = self.diag_dir / "Input.bin"
        while not self._stop.is_set():
            if req_fp.is_file():
                try:
                    req = json.loads(req_fp.read_text(encoding="utf-8"))
                except Exception:
                    time.sleep(0.01)
                    continue
                req_fp.unlink(missing_ok=True)
                self.received.append(req)
                if req.get("PrivateInput") and in_fp.is_file():
                    self.private_inputs.append(in_fp.read_bytes())
                    in_fp.unlink(missing_ok=True)
                resp = self.handler(req)
                if resp is not None:
                    resp.setdefault("RequestID", req.get("RequestID"))
                    tmp = self.diag_dir / ".Result.tmp"
                    tmp.write_text(json.dumps(resp), encoding="utf-8")
                    os.replace(tmp, res_fp)
            time.sleep(0.01)


class TestVagCtl(unittest.TestCase):
    def setUp(self) -> None:
        self.root = Path(tempfile.mkdtemp(prefix="vag-test-harness-test-bench-ctl-", dir="/tmp"))

    def tearDown(self) -> None:
        shutil.rmtree(self.root, ignore_errors=True)

    def _make_vm_session(
        self,
        vm_id: str,
        name: str,
        guest: str,
        session_id: str = "sess-1",
        guest_arch: str = "",
        guest_build: str = "",
    ) -> Path:
        d = self.root / vm_id
        d.mkdir(parents=True, exist_ok=True)
        data = {
            "Session": session_id,
            "MachineIdentifier": vm_id,
            "Name": name,
            "Guest": guest,
        }
        if guest_arch:
            data["GuestArch"] = guest_arch
        if guest_build:
            data["GuestBuild"] = guest_build
        (d / "Session.json").write_text(json.dumps(data), encoding="utf-8")
        return d

    def test_multi_vm_discovery_and_resolution(self) -> None:
        d1 = self._make_vm_session("11111111-aaaa", "WinXP SP3", "winxp", "s-xp")
        d2 = self._make_vm_session("22222222-bbbb", "Win10 22H2 x64", "win10", "s-w10")

        vms = vag_ctl.discover_vms(self.root)
        self.assertEqual(len(vms), 2)
        self.assertEqual([v.identifier for v in vms], ["11111111-aaaa", "22222222-bbbb"])

        # Exact & prefix matching
        self.assertEqual(vag_ctl.resolve_vm_diag_dir(None, self.root, "11111111-aaaa"), d1.resolve())
        self.assertEqual(vag_ctl.resolve_vm_diag_dir(None, self.root, "2222"), d2.resolve())
        self.assertEqual(vag_ctl.resolve_vm_diag_dir(None, self.root, "WinXP SP3"), d1.resolve())
        self.assertEqual(vag_ctl.resolve_vm_diag_dir(None, self.root, "win10"), d2.resolve())

        # Ambiguous selector fails cleanly
        with self.assertRaises(vag_ctl.VagCtlError):
            vag_ctl.resolve_vm_diag_dir(None, self.root, None)
        with self.assertRaises(vag_ctl.VagCtlError):
            vag_ctl.resolve_vm_diag_dir(None, self.root, "win")

        # Explicit --diag-dir overrides --diag-root
        self.assertEqual(vag_ctl.resolve_vm_diag_dir(d2, self.root, None), d2.resolve())

    def test_single_vm_auto_select_and_list_json(self) -> None:
        d1 = self._make_vm_session("aaaa-0001", "Win7 SP1", "win7", "s-w7", guest_arch="x64", guest_build="7601")
        self.assertEqual(vag_ctl.resolve_vm_diag_dir(None, self.root, None), d1.resolve())

        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = vag_ctl.main(["--diag-root", str(self.root), "--json", "list"])
        self.assertEqual(rc, 0)
        parsed = json.loads(buf.getvalue())
        self.assertEqual(len(parsed), 1)
        self.assertEqual(parsed[0]["identifier"], "aaaa-0001")
        self.assertEqual(parsed[0]["guest"], "win7")
        self.assertEqual(parsed[0]["guestArch"], "x64")
        self.assertEqual(parsed[0]["guestBuild"], "7601")

    def test_roundtrip_status_capture_disc_input_and_exec(self) -> None:
        d1 = self._make_vm_session("vm-win7-01", "Win7 Test", "win7", "sess-live-1")
        fake_png = b"\x89PNG\r\n\x1a\nMOCKFRAME"

        def handle(req: dict) -> dict:
            act = req.get("Action")
            if act == "capture":
                (d1 / "Frame.png").write_bytes(fake_png)
                return {"OK": True, "ExitCode": 0}
            if act == "status-probe":
                return {"OK": True, "Guest": "win7", "ExitCode": 0}
            if act == "insert-disc":
                return {"OK": True, "Path": req.get("Path"), "Slot": req.get("Slot"), "ExitCode": 0}
            if act == "input":
                return {"OK": True, "Count": len(req.get("Events", [])), "ExitCode": 0}
            if act == "input-sequence":
                return {"OK": True, "Executed": len(req.get("Steps", [])), "ExitCode": 0}
            if act == "windows-agent-state":
                return {"Connected": True, "AgentVersion": "2.0", "GuestOS": "Windows 10", "ExitCode": 0}
            if "Executable" in req:
                return {"OK": True, "ExitCode": 0, "Stdout": "Microsoft Windows [Version 6.1.7601]\n"}
            return {"Error": f"unexpected {req}"}

        responder = MockAppResponder(d1, "sess-live-1", handle)
        responder.start()
        try:
            # status
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "--vm", "vm-win7", "status"])
            self.assertEqual(rc, 0)
            self.assertEqual(json.loads(buf.getvalue())["Guest"], "win7")

            # capture
            out_png = self.root / "shots" / "out.png"
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "capture", str(out_png)])
            self.assertEqual(rc, 0)
            self.assertEqual(out_png.read_bytes(), fake_png)

            # insert-disc & eject-disc
            dummy_iso = self.root / "bench.iso"
            dummy_iso.write_bytes(b"ISO")
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "insert-disc", str(dummy_iso), "--slot", "2"])
            self.assertEqual(rc, 0)
            res = json.loads(buf.getvalue())
            self.assertEqual(res["Slot"], 2)
            self.assertEqual(res["Path"], str(dummy_iso.resolve()))

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "eject-disc", "--slot", "2"])
            self.assertEqual(rc, 0)
            self.assertEqual(json.loads(buf.getvalue())["Path"], "")

            # click / key / type (uses timed input-sequence) & agent-state
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "agent-state"])
            self.assertEqual(rc, 0)
            self.assertTrue(json.loads(buf.getvalue())["Connected"])

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "click", "0.5", "0.25", "--double"])
            self.assertEqual(rc, 0)
            self.assertEqual(json.loads(buf.getvalue())["Executed"], 5)

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "key", "win+r"])
            self.assertEqual(rc, 0)
            self.assertEqual(json.loads(buf.getvalue())["Executed"], 4)

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "type", "Ab1!", "--enter"])
            self.assertEqual(rc, 0)
            self.assertGreaterEqual(json.loads(buf.getvalue())["Executed"], 12)

            # exec with --private-stdin-file (verifies 0600 staging & consumption)
            secret_fp = self.root / "secret.txt"
            secret_fp.write_bytes(b"top-secret\n")
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main([
                    "--diag-root", str(self.root),
                    "exec", "--private-stdin-file", str(secret_fp),
                    "C:\\Windows\\System32\\cmd.exe", "/c", "ver",
                ])
            self.assertEqual(rc, 0)
            self.assertEqual(responder.private_inputs, [b"top-secret\n"])
            self.assertFalse((d1 / "Input.bin").exists())
        finally:
            responder.stop()

    def test_session_change_aborts_without_replay(self) -> None:
        d1 = self._make_vm_session("vm-reboot", "WinXP", "winxp", "sess-old")

        def trigger_session_change(req: dict):
            # Simulate VM reboot changing Session.json before any result is written
            (d1 / "Session.json").write_text(
                json.dumps({"Session": "sess-new", "MachineIdentifier": "vm-reboot", "Name": "WinXP"}),
                encoding="utf-8",
            )
            return None

        responder = MockAppResponder(d1, "sess-old", trigger_session_change)
        responder.start()
        try:
            with self.assertRaises(vag_ctl.VagCtlError) as ctx:
                vag_ctl.send_diag_request(d1, {"Action": "status-probe"}, timeout=2.0)
            self.assertIn("session changed", str(ctx.exception).lower())
        finally:
            responder.stop()

    def test_pending_request_refusal(self) -> None:
        d1 = self._make_vm_session("vm-busy", "Busy VM", "win10", "sess-busy")
        (d1 / "Running.json").write_text("{}", encoding="utf-8")
        with self.assertRaises(vag_ctl.VagCtlError) as ctx:
            vag_ctl.send_diag_request(d1, {"Action": "status-probe"}, timeout=0.2)
        self.assertIn("pending", str(ctx.exception).lower())

    def test_logs_tail_and_qcode_helpers(self) -> None:
        bundle = self.root / "XP.vintelmac"
        (bundle / "State").mkdir(parents=True)
        (bundle / "State" / "com1.log").write_text("line1\nline2\nline3\n", encoding="utf-8")

        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = vag_ctl.main(["logs", "--vm-bundle", str(bundle), "--which", "com1", "--tail", "2"])
        self.assertEqual(rc, 0)
        self.assertEqual(buf.getvalue(), "line2\nline3\n")

        # Pixel normalization & coordinate disambiguation tests
        ev = vag_ctl.build_click_events(640, 400, pixels="1281x801")
        self.assertEqual(ev[0]["data"]["value"], 16384)
        self.assertEqual(ev[1]["data"]["value"], 16384)
        self.assertEqual(vag_ctl.normalize_coord("1", None), 1)
        self.assertEqual(vag_ctl.normalize_coord("1.0", None), 32767)
        self.assertEqual(vag_ctl.normalize_coord("0.5", None), 16384)
        self.assertEqual(vag_ctl.normalize_coord("0.0", None), 0)
        self.assertEqual(vag_ctl.normalize_coord("16384", None), 16384)

    def test_error_handling_and_private_input_cleanup(self) -> None:
        # Invalid coordinates / pixels / JSON raise VagCtlError (never raw ValueError/JSONDecodeError)
        for bad in ("abc", "nan", "inf", "-inf"):
            with self.assertRaises(vag_ctl.VagCtlError):
                vag_ctl.normalize_coord(bad, None)
        for bad_px in ("1280", "axb", "0x800", "1280x-1"):
            with self.assertRaises(vag_ctl.VagCtlError):
                vag_ctl.build_click_events("10", "10", pixels=bad_px)

        # Corrupt Session.json raises VagCtlError
        d_bad = self.root / "vm-corrupt"
        d_bad.mkdir()
        (d_bad / "Session.json").write_text("{not json", encoding="utf-8")
        with self.assertRaises(vag_ctl.VagCtlError):
            vag_ctl.send_diag_request(d_bad, {"Action": "status-probe"}, timeout=0.5)

        # Missing private stdin file returns rc=1 cleanly via VagCtlError
        d_ok = self._make_vm_session("vm-ok", "Win11", "win11", "s-w11")
        rc = vag_ctl.main([
            "--diag-dir", str(d_ok),
            "exec", "--private-stdin-file", str(self.root / "missing.bin"),
            "C:\\Windows\\System32\\cmd.exe",
        ])
        self.assertEqual(rc, 1)

        # Invalid input-json returns rc=1 cleanly
        rc = vag_ctl.main(["--diag-dir", str(d_ok), "input-json", "{bad"])
        self.assertEqual(rc, 1)

        # If Request.json placement fails, staged 0600 Input.bin is cleaned up
        orig_replace = os.replace
        calls = {"n": 0}

        def fail_second_replace(src, dst):
            calls["n"] += 1
            if calls["n"] == 2:
                raise OSError("simulated Request.json replace failure")
            return orig_replace(src, dst)

        os.replace = fail_second_replace
        try:
            with self.assertRaises(vag_ctl.VagCtlError):
                vag_ctl.send_diag_request(
                    d_ok,
                    {"Executable": "C:\\Windows\\System32\\cmd.exe", "Arguments": []},
                    timeout=0.5,
                    private_stdin_bytes=b"sensitive-secret",
                )
            self.assertFalse((d_ok / "Input.bin").exists())
        finally:
            os.replace = orig_replace

    def test_windows_com2_dev_rpc_exec_stage_events_driver_and_provision(self) -> None:
        import hashlib
        import urllib.request
        from contextlib import redirect_stderr

        d1 = self._make_vm_session("vm-win10-01", "Win10 22H2", "win10", "sess-w10", guest_arch="x64", guest_build="19045")
        staged_files: dict[str, bytes] = {}
        exec_calls: list[dict] = []

        def handle(req: dict) -> dict:
            act = req.get("Action")
            if act == "windows-agent-state":
                return {
                    "Connected": True,
                    "DevRpcAllowed": True,
                    "DevRpcEnabled": True,
                    "AgentVersion": "2.0",
                    "GuestOS": "Windows 10",
                    "GuestOSVersion": "10.0",
                    "GuestOSBuild": 19045,
                    "GuestOSArch": "x64",
                    "GuestUser": "Appleseed",
                }
            if act == "windows-exec":
                exec_calls.append(req)
                cmd = str(req.get("Command") or "")
                if "FAIL_NONZERO" in cmd:
                    return {"OK": True, "ExitCode": 42, "TimedOut": False, "Stdout": "out\n", "Stderr": "bad\n", "Error": ""}
                if "FORCE_TIMEOUT" in cmd:
                    return {"OK": False, "ExitCode": 124, "TimedOut": True, "Stdout": "partial", "Stderr": "", "Error": "Timed out"}
                if "DEV_DISABLED" in cmd:
                    return {"OK": False, "Error": "dev-rpc-disabled"}
                return {"OK": True, "ExitCode": 0, "TimedOut": False, "Stdout": f"RAN:{cmd}\n", "Stderr": "", "Error": ""}
            if act == "windows-stage-http":
                # Simulate guest fetching http://10.0.2.2:<port>/... from host 127.0.0.1:<port>
                host_url = str(req["URL"]).replace("http://10.0.2.2:", "http://127.0.0.1:")
                with urllib.request.urlopen(host_url, timeout=5) as resp:
                    data = resp.read()
                actual = hashlib.sha256(data).hexdigest()
                want = str(req.get("Sha256") or "").lower()
                if want and actual != want:
                    return {"OK": False, "Error": f"sha mismatch {actual} != {want}"}
                staged_files[req["Dest"]] = data
                return {"OK": True, "Bytes": len(data), "Sha256": actual, "Dest": req["Dest"], "Error": ""}
            if act == "windows-query-events":
                return {"OK": True, "Log": req.get("Log"), "Count": 1, "Events": [{"eventId": 1000}], "Error": ""}
            if act == "windows-install-driver":
                return {
                    "OK": True,
                    "ExitCode": 3010,
                    "TimedOut": False,
                    "NeedsReboot": True,
                    "Output": "Driver installed",
                    "Error": "",
                }
            return {"Error": f"unexpected {req}"}

        responder = MockAppResponder(d1, "sess-w10", handle)
        responder.start()
        try:
            # 1. Windows exec (shell + elevated + cwd + timeout)
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main([
                    "--diag-root", str(self.root), "--timeout", "15",
                    "exec", "--elevated", "--cwd", "C:\\vag", "ver",
                ])
            self.assertEqual(rc, 0)
            out = json.loads(buf.getvalue())
            self.assertEqual(out["Stdout"], "RAN:ver\n")
            self.assertTrue(exec_calls[-1]["Elevated"])
            self.assertTrue(exec_calls[-1]["Shell"])
            self.assertEqual(exec_calls[-1]["Cwd"], "C:\\vag")
            self.assertEqual(exec_calls[-1]["TimeoutMs"], 15000)

            # 2. Windows exec --no-shell quoting + --raw stdout/stderr + honest non-zero ExitCode
            buf_out = io.StringIO()
            buf_err = io.StringIO()
            with redirect_stdout(buf_out), redirect_stderr(buf_err):
                rc = vag_ctl.main([
                    "--diag-root", str(self.root),
                    "exec", "--no-shell", "--raw", "C:\\Program Files\\Tool.exe", "FAIL_NONZERO", "arg with space",
                ])
            self.assertEqual(rc, 42)
            self.assertEqual(buf_out.getvalue(), "out\n")
            self.assertEqual(buf_err.getvalue(), "bad\n")
            self.assertFalse(exec_calls[-1]["Shell"])
            self.assertIn('"C:\\Program Files\\Tool.exe"', exec_calls[-1]["Command"])
            self.assertIn('"arg with space"', exec_calls[-1]["Command"])

            # 3. Timeout returns 124 and dev-rpc-disabled returns 1
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "exec", "FORCE_TIMEOUT"])
            self.assertEqual(rc, 124)

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "exec", "DEV_DISABLED"])
            self.assertEqual(rc, 1)

            # 4. events & install-driver
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "events", "--log", "Application", "--max-count", "5"])
            self.assertEqual(rc, 0)
            self.assertEqual(json.loads(buf.getvalue())["Log"], "Application")

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main([
                    "--diag-root", str(self.root),
                    "install-driver", "C:\\vag\\drv\\viogpu3d.inf", "--cert", "C:\\vag\\drv\\test.cer",
                ])
            self.assertEqual(rc, 3010)
            self.assertTrue(json.loads(buf.getvalue())["NeedsReboot"])

            # 5. End-to-end provision --profile lab-freeze over real ephemeral DepotHTTPServer!
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main(["--diag-root", str(self.root), "provision", "--profile", "lab-freeze"])
            self.assertEqual(rc, 0)
            prov = json.loads(buf.getvalue())
            self.assertTrue(prov["ok"])
            self.assertEqual(prov["os_profile"], "win10-22h2")
            self.assertIn("C:\\ProgramData\\VirtualAeroGlass\\cache\\lab-freeze-win10-22h2.cmd", staged_files)
            self.assertIn(b"HiberbootEnabled", staged_files["C:\\ProgramData\\VirtualAeroGlass\\cache\\lab-freeze-win10-22h2.cmd"])

            # 6. provision --profile tier1-win10 --dry-run with empty depot honestly reports missing artifacts (rc=1)
            empty_depot = self.root / "empty-depot"
            empty_depot.mkdir()
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main([
                    "--diag-root", str(self.root),
                    "provision", "--depot-root", str(empty_depot), "--profile", "tier1-win10", "--dry-run",
                ])
            self.assertEqual(rc, 1)
            self.assertFalse(json.loads(buf.getvalue())["ready"])
        finally:
            responder.stop()

    def test_provision_surfaces_mkdir_dism_multicab_and_post_cmd_failures(self) -> None:
        import hashlib
        import urllib.request

        d1 = self._make_vm_session("vm-prov-err", "Win10 1507", "win10", "sess-perr", guest_arch="x64", guest_build="10240")
        depot_dir = self.root / "prov-depot"
        # Populate one KB (win10-1507 x64 kb4019474, dism_cab) and one pkg with post_cmds (sysinternals-dbgview)
        kb_path = depot_dir / "kb" / "win10-1507" / "x64" / "windows10.0-kb4019474-x64.msu"
        kb_path.parent.mkdir(parents=True, exist_ok=True)
        kb_path.write_bytes(b"FAKE_MSU_BYTES")

        dbg_path = depot_dir / "pkgs" / "sysinternals-dbgview" / "any" / "DebugView.zip"
        dbg_path.parent.mkdir(parents=True, exist_ok=True)
        dbg_path.write_bytes(b"FAKE_ZIP_BYTES")

        mode_state = {"case": "mkdir_fail", "receipt_written": False}

        def handle(req: dict) -> dict:
            act = req.get("Action")
            if act == "windows-agent-state":
                return {
                    "Connected": True,
                    "DevRpcAllowed": True,
                    "DevRpcEnabled": True,
                    "AgentVersion": "2.0",
                    "GuestOS": "Windows 10",
                    "GuestOSVersion": "10.0",
                    "GuestOSBuild": 10240,
                    "GuestOSArch": "x64",
                    "GuestUser": "Appleseed",
                }
            if act == "windows-stage-http":
                host_url = str(req["URL"]).replace("http://10.0.2.2:", "http://127.0.0.1:")
                with urllib.request.urlopen(host_url, timeout=5) as resp:
                    data = resp.read()
                return {"OK": True, "Bytes": len(data), "Sha256": hashlib.sha256(data).hexdigest(), "Dest": req["Dest"], "Error": ""}
            if act == "windows-exec":
                cmd = str(req.get("Command") or "")
                case = mode_state["case"]
                if "mkdir" in cmd and "receipts" in cmd:
                    if case == "mkdir_fail":
                        return {"OK": True, "ExitCode": 5, "Stdout": "", "Stderr": "Access denied\n", "Error": ""}
                    return {"OK": True, "ExitCode": 0, "Stdout": "", "Stderr": "", "Error": ""}
                if "if exist" in cmd and ".ok" in cmd:
                    return {"OK": True, "ExitCode": 1, "Stdout": "", "Stderr": "", "Error": ""}
                if " > " in cmd and ".ok" in cmd:
                    mode_state["receipt_written"] = True
                    return {"OK": True, "ExitCode": 0, "Stdout": "", "Stderr": "", "Error": ""}
                if "expand -F:*" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "Windows10.0-KB4019474-part1.cab\nWindows10.0-KB4019474-part2.cab\n", "Stderr": "", "Error": ""}
                if "dism.exe" in cmd:
                    if case == "cab1_fail" and "part1.cab" in cmd:
                        return {"OK": True, "ExitCode": 50, "Stdout": "", "Stderr": "DISM error\n", "Error": ""}
                    return {"OK": True, "ExitCode": 0, "Stdout": "", "Stderr": "", "Error": ""}
                if "EulaAccepted" in cmd:
                    if case == "post_cmd_fail":
                        return {"OK": True, "ExitCode": 1, "Stdout": "", "Stderr": "reg fail\n", "Error": ""}
                return {"OK": True, "ExitCode": 0, "Stdout": "", "Stderr": "", "Error": ""}
            return {"Error": f"unexpected {req}"}

        responder = MockAppResponder(d1, "sess-perr", handle)
        responder.start()
        try:
            # 1. mkdir failure aborts immediately and reports prepare-dirs failure
            mode_state["case"] = "mkdir_fail"
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main([
                    "--diag-root", str(self.root),
                    "provision", "--depot-root", str(depot_dir),
                    "--os", "win10-1507", "--arch", "x64", "--profile", "lab-freeze",
                ])
            self.assertEqual(rc, 1)
            rep = json.loads(buf.getvalue())
            self.assertFalse(rep["ok"])
            self.assertEqual(rep["steps"][0]["step"], "prepare-dirs")
            self.assertEqual(rep["steps"][0]["exitCode"], 5)

            # 2. Multi-CAB DISM failure on CAB #1 is NEVER masked by CAB #2
            mode_state["case"] = "cab1_fail"
            mode_state["receipt_written"] = False
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main([
                    "--diag-root", str(self.root),
                    "provision", "--depot-root", str(depot_dir),
                    "--os", "win10-1507", "--arch", "x64", "--kbs", "kb4019474",
                ])
            self.assertEqual(rc, 1)
            rep = json.loads(buf.getvalue())
            self.assertFalse(rep["ok"])
            self.assertEqual(rep["steps"][0]["exitCode"], 50)
            self.assertIn("part1.cab", rep["steps"][0]["error"])
            self.assertFalse(mode_state["receipt_written"])

            # 3. post_cmds failure marks pkg failed and prevents receipt creation
            mode_state["case"] = "post_cmd_fail"
            mode_state["receipt_written"] = False
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = vag_ctl.main([
                    "--diag-root", str(self.root),
                    "provision", "--depot-root", str(depot_dir),
                    "--os", "win10-1507", "--arch", "x64", "--pkgs", "sysinternals-dbgview",
                ])
            self.assertEqual(rc, 1)
            rep = json.loads(buf.getvalue())
            self.assertFalse(rep["ok"])
            self.assertIn("post_cmd failed", rep["steps"][0]["error"])
            self.assertFalse(mode_state["receipt_written"])
        finally:
            responder.stop()


if __name__ == "__main__":
    unittest.main()
