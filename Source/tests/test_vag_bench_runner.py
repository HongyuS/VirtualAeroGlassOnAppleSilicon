#!/usr/bin/env python3
"""Unit tests for Source/tools/vag-bench-runner.py (WinSAT gate, d3dprobe, dxtest, Metal check, privacy)."""
from __future__ import annotations

import base64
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
RUNNER_PATH = REPO_ROOT / "Source" / "tools" / "vag-bench-runner.py"
VAG_CTL_TEST_PATH = REPO_ROOT / "Source" / "tests" / "test_vag_ctl.py"


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


runner = _load_module("vag_bench_runner_test_mod", RUNNER_PATH)
ctl_test_mod = _load_module("vag_ctl_test_helper_mod", VAG_CTL_TEST_PATH)

SAMPLE_WINSAT_HW_XML = """<?xml version="1.0" encoding="UTF-16"?>
<WinSAT>
  <WinSPR>
    <SystemScore>7.9</SystemScore>
    <MemoryScore>8.4</MemoryScore>
    <CpuScore>8.2</CpuScore>
    <GraphicsScore>7.9</GraphicsScore>
    <GamingScore>8.1</GamingScore>
    <DiskScore>8.5</DiskScore>
    <Dx9SubScore>8.1</Dx9SubScore>
    <Dx10SubScore>8.1</Dx10SubScore>
  </WinSPR>
  <SystemConfig>
    <Graphics>
      <AdapterDescription>Red Hat VirtIO GPU 3D controller (WDDM 2.x)</AdapterDescription>
      <DriverVersionString>100.6.101.58163</DriverVersionString>
    </Graphics>
  </SystemConfig>
</WinSAT>
"""

SAMPLE_WINSAT_WARP_XML = """<?xml version="1.0" encoding="UTF-8"?>
<WinSAT>
  <WinSPR>
    <SystemScore>1.0</SystemScore>
    <MemoryScore>8.0</MemoryScore>
    <CpuScore>8.0</CpuScore>
    <GraphicsScore>4.2</GraphicsScore>
    <GamingScore>4.2</GamingScore>
    <DiskScore>8.0</DiskScore>
  </WinSPR>
  <SystemConfig>
    <Graphics>
      <AdapterDescription>Microsoft Basic Render Driver</AdapterDescription>
    </Graphics>
  </SystemConfig>
</WinSAT>
"""


class TestVagBenchRunner(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="vag-test-bench-runner-", dir="/tmp"))

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_parse_winsat_utf16le_and_strict_hardware_gate(self) -> None:
        # Authentic Windows WinSAT DataStore XML is UTF-16LE with BOM
        utf16_bytes = b"\xff\xfe" + SAMPLE_WINSAT_HW_XML.encode("utf-16-le")
        parsed = runner.parse_winsat_formal_xml(utf16_bytes, filename="2026-12-18 Formal.Assessment (Initial).WinSAT.xml")
        self.assertFalse(parsed["software_adapter"])
        self.assertEqual(parsed["adapter"], "Red Hat VirtIO GPU 3D controller (WDDM 2.x)")
        self.assertAlmostEqual(parsed["scores"]["graphics"], 7.9)
        self.assertAlmostEqual(parsed["scores"]["gaming"], 8.1)
        self.assertAlmostEqual(parsed["scores"]["cpu"], 8.2)

        gate_ok = runner.evaluate_winsat_gate(parsed, run_exit_code=0)
        self.assertTrue(gate_ok["ok"])
        self.assertEqual(gate_ok["status"], "pass")

        # WARP / Microsoft Basic Render Driver MUST fail even with >1.0 scores!
        warp_parsed = runner.parse_winsat_formal_xml(SAMPLE_WINSAT_WARP_XML.encode("utf-8"))
        self.assertTrue(warp_parsed["software_adapter"])
        gate_warp = runner.evaluate_winsat_gate(warp_parsed, run_exit_code=0)
        self.assertFalse(gate_warp["ok"])
        self.assertTrue(any("software/WARP" in r for r in gate_warp["reasons"]))

        # Low 1.0 GraphicsScore on hardware adapter MUST fail!
        low_parsed = json.loads(json.dumps(parsed))
        low_parsed["scores"]["graphics"] = 1.0
        gate_low = runner.evaluate_winsat_gate(low_parsed, run_exit_code=0)
        self.assertFalse(gate_low["ok"])

        # Non-zero exit code / battery refusal MUST fail!
        gate_bat = runner.evaluate_winsat_gate(
            parsed, run_exit_code=1, run_output="Error: WinSAT cannot run on battery power"
        )
        self.assertFalse(gate_bat["ok"])
        self.assertTrue(any("battery" in r for r in gate_bat["reasons"]))

    def test_parse_dxtest_and_d3dprobe_and_metal_validation_logs(self) -> None:
        dx_out = (
            "[INFO] vag-dxtest (x64) suite=all tol=2 selected=2\n"
            "[PASS] dx9ex.presentex_and_state [ORACLE=NONE] PresentEx=0x00000000 CheckDeviceState=0x00000000 (120 ms)\n"
            "[FAIL] dx11.compute_uav_atomic [ORACLE=WARP] mismatch (55 ms)\n"
            "[SUMMARY] total=2 passed=1 failed=1 skipped=0\n"
        )
        parsed_dx = runner.parse_dxtest_output(dx_out)
        self.assertEqual(parsed_dx["summary"], {"total": 2, "passed": 1, "failed": 1, "skipped": 0})
        self.assertEqual(len(parsed_dx["failed_tests"]), 1)
        self.assertEqual(parsed_dx["failed_tests"][0]["name"], "dx11.compute_uav_atomic")

        # d3dprobe WDDM 1.3 (Win8.1) check
        probe_win81 = {
            "arch": "x64",
            "umdRegistryName": "neptune_umd.dll",
            "wddm": {"raw": 1300, "version": "1.3"},
            "dwm": {"enabled": True, "refreshHz": 60},
            "steps": {
                k: {"ran": True, "ok": True, "status": "ok", "detail": "ok"}
                for k in ("dxgi", "dxgi12", "wddm", "dx9", "d10", "d11", "dcomp", "winsat", "dwm")
            },
        }
        ev_ok = runner.evaluate_d3dprobe_result(probe_win81, guest_build=9600)
        self.assertTrue(ev_ok["ok"])

        # Wrong WDDM level (e.g. 1.1 on Win8.1) MUST fail honestly
        probe_wrong = json.loads(json.dumps(probe_win81))
        probe_wrong["wddm"] = {"raw": 1100, "version": "1.1"}
        ev_bad = runner.evaluate_d3dprobe_result(probe_wrong, guest_build=9600)
        self.assertFalse(ev_bad["ok"])

        # Metal validation log checks
        session_log = self.tmp / "session.log"
        session_log.write_text(
            "2026-12-18 virgl_render_server[123] Metal API Validation Enabled\n"
            "2026-12-18 virgl_render_server[124] Metal API Validation Enabled\n",
            encoding="utf-8",
        )
        mtl_ok = runner.check_host_metal_validation([session_log], require_enabled=True)
        self.assertTrue(mtl_ok["ok"])
        self.assertEqual(mtl_ok["metal_validation_enabled_count"], 2)
        self.assertEqual(mtl_ok["error_count"], 0)

        # Missing MTL_DEBUG_LAYER=1 banner fails when required
        no_banner = self.tmp / "nobanner.log"
        no_banner.write_text("normal boot line\n", encoding="utf-8")
        mtl_missing = runner.check_host_metal_validation([no_banner], require_enabled=True)
        self.assertFalse(mtl_missing["ok"])

        # Metal assertion error fails immediately
        bad_log = self.tmp / "bad.log"
        bad_log.write_text(
            "Metal API Validation Enabled\n"
            "-[MTLDebugRenderCommandEncoder validate]: failed assertion `Texture usage'\n",
            encoding="utf-8",
        )
        mtl_err = runner.check_host_metal_validation([bad_log], require_enabled=True)
        self.assertFalse(mtl_err["ok"])
        self.assertEqual(mtl_err["error_count"], 1)

    def test_end_to_end_mock_vm_run_and_compare_markdown(self) -> None:
        diag_dir = self.tmp / "diag"
        diag_dir.mkdir()
        (diag_dir / "Session.json").write_text(
            json.dumps({"Session": "sess-bench-1", "MachineIdentifier": "vm-w10", "Name": "Win10", "Guest": "win10"}),
            encoding="utf-8",
        )
        bundle = self.tmp / "Win10.vintelmac"
        (bundle / "State").mkdir(parents=True)
        (bundle / "State" / "session.log").write_text("Metal API Validation Enabled\n", encoding="utf-8")
        (bundle / "State" / "com1.log").write_text("[viogpu3d] StartDevice SUCCESS\n", encoding="utf-8")

        utf16_xml = b"\xff\xfe" + SAMPLE_WINSAT_HW_XML.encode("utf-16-le")
        b64_xml = base64.b64encode(utf16_xml).decode("ascii")

        def handle(req: dict) -> dict:
            act = req.get("Action")
            if act == "windows-agent-state":
                return {
                    "Connected": True,
                    "GuestOS": "Windows 10",
                    "GuestOSVersion": "10.0",
                    "GuestOSBuild": 19045,
                    "GuestHostname": "VAG-WIN10",
                    "GuestUser": "Appleseed",
                    "DriverVersion": "100.6.101.58163",
                    "GuestDPI": 192,
                    "GuestActiveDPI": 192,
                }
            if act == "windows-exec":
                cmd = str(req.get("Command") or "")
                if "PROCESSOR_ARCHITECTURE" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "x64\n", "Stderr": "", "Error": ""}
                if "certutil -f -decode" in cmd or "schtasks /Create" in cmd or "schtasks /Delete" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "SUCCESS\n", "Stderr": "", "Error": ""}
                if "vag_winsat.rc" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "0\n", "Stderr": "", "Error": ""}
                if "vag_winsat.out" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "Windows System Assessment Tool\n", "Stderr": "", "Error": ""}
                if "vag_fetch_ws.cmd" in cmd and "call" in cmd:
                    return {
                        "OK": True,
                        "ExitCode": 0,
                        "Stdout": f"VAG_XML_NAME=2026-12-18 Formal.Assessment (Initial).WinSAT.xml\n{b64_xml}\n",
                        "Stderr": "",
                        "Error": "",
                    }
                if "vag_dxtest_x86.exe" in cmd and "if exist" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "FOUND\n", "Stderr": "", "Error": ""}
                if "d3dprobe" in cmd:
                    arch = "x86" if "d3dprobe_x86" in cmd else "x64"
                    pj = {
                        "arch": arch,
                        "umdRegistryName": "neptune_umd_x86.dll" if arch == "x86" else "neptune_umd.dll",
                        "wddm": {"raw": 2200, "version": "2.2"},
                        "dwm": {"enabled": True, "refreshHz": 120},
                        "winsat": {"assessed": True, "graphics": 7.9, "gaming": 8.1},
                        "steps": {
                            k: {"ran": True, "ok": True, "status": "ok", "detail": "ok"}
                            for k in ("dxgi", "dxgi12", "wddm", "dx9", "d10", "d11", "dcomp", "winsat", "dwm")
                        },
                    }
                    return {"OK": True, "ExitCode": 0, "Stdout": json.dumps(pj) + "\nneptune: ready\n", "Stderr": "", "Error": ""}
                if "vag_dxtest_x64.exe" in cmd:
                    return {
                        "OK": True,
                        "ExitCode": 0,
                        "Stdout": "[PASS] dx9ex.presentex_and_state [ORACLE=NONE] ok\n[SUMMARY] total=18 passed=18 failed=0 skipped=0\n",
                        "Stderr": "",
                        "Error": "",
                    }
                if "vag_dxtest_x86.exe" in cmd:
                    return {
                        "OK": True,
                        "ExitCode": 0,
                        "Stdout": "[PASS] dx9ex.presentex_and_state [ORACLE=NONE] ok\n[SUMMARY] total=21 passed=21 failed=0 skipped=0\n",
                        "Stderr": "",
                        "Error": "",
                    }
            return {"Error": f"unexpected {req}"}

        responder = ctl_test_mod.MockAppResponder(diag_dir, "sess-bench-1", handle)
        responder.start()
        try:
            out_json = self.tmp / "rep.json"
            out_md = self.tmp / "rep.md"
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = runner.main([
                    "run",
                    "--diag-dir", str(diag_dir),
                    "--vm-bundle", str(bundle),
                    "--out-json", str(out_json),
                    "--out-md", str(out_md),
                ])
            self.assertEqual(rc, 0)
            rep = json.loads(out_json.read_text(encoding="utf-8"))
            self.assertTrue(rep["ok"])
            self.assertTrue(rep["gates"]["winsat"]["ok"])
            self.assertTrue(rep["gates"]["d3dprobe"]["ok"])
            self.assertTrue(rep["gates"]["vag_dxtest"]["ok"])
            self.assertTrue(rep["gates"]["metal_validation"]["ok"])
            self.assertIn("7.9", out_md.read_text(encoding="utf-8"))

            cmp_buf = io.StringIO()
            with redirect_stdout(cmp_buf):
                rc_cmp = runner.main(["compare", str(out_json)])
            self.assertEqual(rc_cmp, 0)
            self.assertIn("7.9/8.1", cmp_buf.getvalue())
            self.assertIn("**PASS**", cmp_buf.getvalue())
        finally:
            responder.stop()

    def test_dxtest_suite_validation_and_wine_dx_parsers(self) -> None:
        for ok_s in ("all", "dx8", "dx9", "dx9ex", "dx10", "dx11"):
            self.assertEqual(runner.validate_dxtest_suite(ok_s), ok_s)
        for bad_s in ("all & calc.exe", "dx9;dir", "../dx9", "unknown", ""):
            with self.assertRaises(runner.BenchRunnerError):
                runner.validate_dxtest_suite(bad_s)

        list_out = (
            "Usage: d3d9_test.exe [test]\n"
            "Valid test names:\n"
            "    d3d9ex\n"
            "    device\n"
            "    stateblock\n"
            "    bad name with spaces\n"
            "    inject&whoami\n"
        )
        self.assertEqual(runner.parse_wine_test_list(list_out), ["d3d9ex", "device", "stateblock"])

        # Wine 11.0 summary WITH flaky counter + failing lines
        out_fail = (
            "00a4:device.c:1234: Test failed: Got 0x80070057, expected 0x00000000.\n"
            "00a4:device.c:1500: Test succeeded inside todo block: ok\n"
            "device: 450 tests executed (3 marked as todo, 1 as flaky, 2 failures), 5 skipped.\n"
        )
        pf = runner.parse_wine_test_output(out_fail, subtest="device", exit_code=2, timed_out=False)
        self.assertEqual(pf["status"], "fail")
        self.assertFalse(pf["ok"])
        self.assertEqual((pf["executed"], pf["todo"], pf["flaky"], pf["failures"], pf["skipped"]), (450, 3, 1, 2, 5))
        self.assertEqual(len(pf["sample_failures"]), 2)

        # Wine summary WITHOUT flaky counter -> pass
        out_pass = "d3d9ex: 120 tests executed (0 marked as todo, 0 failures), 0 skipped.\n"
        pp = runner.parse_wine_test_output(out_pass, subtest="d3d9ex", exit_code=0, timed_out=False)
        self.assertEqual(pp["status"], "pass")
        self.assertTrue(pp["ok"])
        self.assertEqual((pp["executed"], pp["flaky"], pp["failures"]), (120, 0, 0))

        # Crash (0xC0000005) without summary line
        pc = runner.parse_wine_test_output("d3d11.c:999: Test failed: boom\n", subtest="d3d11", exit_code=0xC0000005, timed_out=False)
        self.assertEqual(pc["status"], "crash")
        self.assertEqual(pc["exit_code_hex"], "0xC0000005")
        self.assertFalse(pc["ok"])

        # Hang
        ph = runner.parse_wine_test_output("dxgi.c:412: ok\n", subtest="dxgi", exit_code=-1, timed_out=True)
        self.assertEqual(ph["status"], "hang")
        self.assertTrue(ph["timed_out"])
        self.assertFalse(ph["ok"])

    def test_mock_wine_dx_suite_with_hang_trace_and_metal_delta(self) -> None:
        diag_dir = self.tmp / "diag_wine"
        diag_dir.mkdir()
        (diag_dir / "Session.json").write_text(
            json.dumps({"Session": "sess-wine-1", "MachineIdentifier": "vm-w10", "Name": "Win10", "Guest": "win10"}),
            encoding="utf-8",
        )
        bundle = self.tmp / "Win10Wine.vintelmac"
        (bundle / "State").mkdir(parents=True)
        sess_log = bundle / "State" / "session.log"
        sess_log.write_text("Metal API Validation Enabled\n", encoding="utf-8")

        killed_bins = []
        trace_seen = []

        def handle(req: dict) -> dict:
            act = req.get("Action")
            if act == "windows-agent-state":
                return {
                    "Connected": True,
                    "GuestOS": "Windows 10",
                    "GuestOSVersion": "10.0",
                    "GuestOSBuild": 19045,
                    "GuestHostname": "VAG-WIN10",
                    "GuestUser": "User",
                    "DriverVersion": "100.6.101.58168",
                    "GuestDPI": 192,
                    "GuestActiveDPI": 192,
                }
            if act == "windows-exec":
                cmd = str(req.get("Command") or "")
                if "PROCESSOR_ARCHITECTURE" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "x64\n", "Stderr": "", "Error": ""}
                if "certutil -f -decode" in cmd:
                    return {"OK": False, "ExitCode": 1, "Stdout": "", "Stderr": "", "Error": "skip staging in mock"}
                if "if exist" in cmd and "d3d9_test_x86.exe" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "FOUND\n", "Stderr": "", "Error": ""}
                if "--list" in cmd and "dxgi_test_x64.exe" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "Valid test names:\n    dxgi\n", "Stderr": "", "Error": ""}
                if "--list" in cmd and "d3d10_1_test_x64.exe" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "Valid test names:\n    d3d10_1\n", "Stderr": "", "Error": ""}
                if "taskkill" in cmd:
                    killed_bins.append(cmd)
                    return {"OK": True, "ExitCode": 0, "Stdout": "", "Stderr": "", "Error": ""}
                if "del /f /q" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "", "Stderr": "", "Error": ""}
                if "WINETEST_REPORT_SUCCESS=1" in cmd and "dxgi_test_x64.exe" in cmd:
                    trace_seen.append(cmd)
                    return {
                        "OK": True,
                        "TimedOut": True,
                        "ExitCode": -1,
                        "Stdout": "dxgi.c:1200: Test succeeded\ndxgi.c:1205: Test succeeded\n",
                        "Stderr": "",
                        "Error": "timeout",
                    }
                if "dxgi_test_x64.exe" in cmd:
                    return {"OK": True, "TimedOut": True, "ExitCode": -1, "Stdout": "", "Stderr": "", "Error": "timeout"}
                if "d3d10_1_test_x64.exe" in cmd:
                    return {
                        "OK": True,
                        "TimedOut": False,
                        "ExitCode": 0,
                        "Stdout": "d3d10_1: 50 tests executed (0 marked as todo, 0 as flaky, 0 failures), 0 skipped.\n",
                        "Stderr": "",
                        "Error": "",
                    }
            return {"Error": f"unexpected {req}"}

        responder = ctl_test_mod.MockAppResponder(diag_dir, "sess-wine-1", handle)
        responder.start()
        try:
            out_json = self.tmp / "wine_rep.json"
            out_md = self.tmp / "wine_rep.md"
            log_dir = self.tmp / "wine_logs"
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = runner.main([
                    "run",
                    "--diag-dir", str(diag_dir),
                    "--vm-bundle", str(bundle),
                    "--no-winsat",
                    "--no-d3dprobe",
                    "--no-dxtest",
                    "--wine-dx",
                    "--wine-dx-filter", "d3d10_1_x64,dxgi_x64",
                    "--wine-dx-timeout", "5",
                    "--wine-dx-hang-trace-timeout", "3",
                    "--wine-dx-log-dir", str(log_dir),
                    "--out-json", str(out_json),
                    "--out-md", str(out_md),
                ])
            # dxgi hung so overall must be FAIL (rc=1), zero fake green lights!
            self.assertEqual(rc, 1)
            rep = json.loads(out_json.read_text(encoding="utf-8"))
            self.assertFalse(rep["ok"])
            wdx = rep["gates"]["wine_dx"]
            self.assertEqual(wdx["totals"]["binaries"], 2)
            self.assertEqual(wdx["totals"]["executed"], 50)
            self.assertEqual(wdx["totals"]["hangs"], 1)
            self.assertTrue(len(killed_bins) >= 2)
            self.assertEqual(len(trace_seen), 1)
            dxgi_bin = [b for b in wdx["binaries"] if b["exe"] == "dxgi_test_x64.exe"][0]
            self.assertEqual(dxgi_bin["subtests"][0]["hang_last_src_line"], "dxgi.c:1205: Test succeeded")
            self.assertIn("Wine 11.0 DX Conformance Breakdown", out_md.read_text(encoding="utf-8"))
            self.assertTrue((log_dir / "dxgi_x64__dxgi.hang_trace.log").is_file())
        finally:
            responder.stop()

    def test_wine11_pid_prefixed_summary_and_nowrap_ps1_reader(self) -> None:
        # Wine 11.0 4-hex PID-prefixed summary lines (both pass and fail, with & without flaky)
        out_pid_pass = (
            "0908:stateblock: 14738 tests executed (0 marked as todo, 0 as flaky, 0 failures), 0 skipped.\n"
        )
        pp = runner.parse_wine_test_output(out_pid_pass, subtest="stateblock", exit_code=0, timed_out=False)
        self.assertEqual(pp["status"], "pass")
        self.assertTrue(pp["ok"])
        self.assertTrue(pp["summary_found"])
        self.assertEqual((pp["executed"], pp["todo"], pp["flaky"], pp["failures"], pp["skipped"]), (14738, 0, 0, 0, 0))

        out_pid_fail = (
            "00a4:visual.c:1336: Test failed: Untransformed vertex with linear vertex fog has color 00ff0000\n"
            "00a4:visual: 142234 tests executed (0 marked as todo, 2 as flaky, 658 failures), 16 skipped.\n"
        )
        pf = runner.parse_wine_test_output(out_pid_fail, subtest="visual", exit_code=255, timed_out=False)
        self.assertEqual(pf["status"], "fail")
        self.assertFalse(pf["ok"])
        self.assertEqual((pf["executed"], pf["todo"], pf["flaky"], pf["failures"], pf["skipped"]), (142234, 0, 2, 658, 16))
        self.assertEqual(len(pf["sample_failures"]), 1)

        # 8-hex PID prefix without flaky field, and hex-looking subtest name without PID prefix
        out_8hex = "00001a2b:d3d10_1: 580 tests executed (0 marked as todo, 0 failures), 5 skipped.\n"
        p8 = runner.parse_wine_test_output(out_8hex, subtest="d3d10_1", exit_code=0, timed_out=False)
        self.assertEqual(p8["status"], "pass")
        self.assertEqual((p8["executed"], p8["skipped"]), (580, 5))

        out_hex_name = "cafe: 10 tests executed (0 marked as todo, 0 failures), 0 skipped.\n"
        phn = runner.parse_wine_test_output(out_hex_name, subtest="cafe", exit_code=0, timed_out=False)
        self.assertEqual(phn["status"], "pass")
        self.assertEqual(phn["executed"], 10)

        # Nowrap PowerShell reader MUST use [Console]::Out.WriteLine and NEVER Write-Output (avoids 80-col wrap)
        ps1_text = runner._build_wine_reader_ps1().decode("ascii")
        self.assertNotIn("Write-Output", ps1_text)
        self.assertNotIn("Select-Object -Last", ps1_text)
        self.assertGreaterEqual(ps1_text.count("[Console]::Out.WriteLine("), 4)
        self.assertIn("^neptune:", ps1_text)

    def test_status_precedence_timed_out_before_rpc_not_ok_and_disconnect(self) -> None:
        # Unit-level precedence: timed_out=True wins over rpc_error="Guest command timed out"
        pt = runner.parse_wine_test_output(
            "",
            subtest="visual",
            exit_code=-1,
            timed_out=True,
            rpc_error="Guest command timed out",
        )
        self.assertEqual(pt["status"], "hang")
        self.assertTrue(pt["timed_out"])

        # Non-timeout RPC error classifies honestly as agent_disconnect (e.g., BSOD / COM2 drop)
        pd = runner.parse_wine_test_output(
            "",
            subtest="dxgi",
            exit_code=-1,
            timed_out=False,
            rpc_error="Windows Guest Agent disconnected",
        )
        self.assertEqual(pd["status"], "agent_disconnect")
        self.assertEqual(pd["rpc_error"], "Windows Guest Agent disconnected")
        self.assertFalse(pd["ok"])

        # End-to-end mock Wine DX suite exercising:
        #   1) Real vag-agent timeout (OK=False, TimedOut=True, Error="Guest command timed out") -> hang + trace
        #   2) Non-timeout disconnect (OK=False, TimedOut=False, Error="Agent disconnected") -> agent_disconnect, NO trace
        #   3) Passing Wine 11.0 4-hex PID-prefixed subtest -> pass
        #   4) Host-side VagCtlError timeout -> hang without crashing the suite
        diag_dir = self.tmp / "diag_prec"
        diag_dir.mkdir()
        (diag_dir / "Session.json").write_text(
            json.dumps({"Session": "sess-prec-1", "MachineIdentifier": "vm-prec", "Name": "Win10", "Guest": "win10"}),
            encoding="utf-8",
        )
        bundle = self.tmp / "Win10Prec.vintelmac"
        (bundle / "State").mkdir(parents=True)
        (bundle / "State" / "session.log").write_text("Metal API Validation Enabled\n", encoding="utf-8")

        trace_cmds = []
        kill_cmds = []

        def handle(req: dict) -> dict:
            act = req.get("Action")
            if act == "windows-agent-state":
                return {
                    "Connected": True,
                    "GuestOS": "Windows 10",
                    "GuestOSVersion": "10.0",
                    "GuestOSBuild": 19045,
                    "GuestHostname": "VAG-WIN10",
                    "GuestUser": "User",
                    "DriverVersion": "100.6.101.58202",
                    "GuestDPI": 96,
                    "GuestActiveDPI": 96,
                }
            if act == "windows-exec":
                cmd = str(req.get("Command") or "")
                if "PROCESSOR_ARCHITECTURE" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "x64\n", "Stderr": "", "Error": ""}
                if "wmic logicaldisk" in cmd:
                    return {
                        "OK": True,
                        "ExitCode": 0,
                        "Stdout": "Node,DeviceID,DriveType,VolumeName\nWIN10,C:,3,Windows\nWIN10,F:,5,VAG_BENCH_PORTABLE\n",
                        "Stderr": "",
                        "Error": "",
                    }
                if "certutil -f -decode" in cmd:
                    return {"OK": False, "ExitCode": 1, "Stdout": "", "Stderr": "", "Error": "skip staging"}
                if "if exist" in cmd and "F:\\gpu\\wine_dx\\d3d9_test_x86.exe" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "FOUND\n", "Stderr": "", "Error": ""}
                if "--list" in cmd and "d3d9_test_x64.exe" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "Valid test names:\n    visual\n", "Stderr": "", "Error": ""}
                if "--list" in cmd and "d3d10_1_test_x64.exe" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "Valid test names:\n    d3d10_1\n", "Stderr": "", "Error": ""}
                if "--list" in cmd and "dxgi_test_x64.exe" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "Valid test names:\n    dxgi\n", "Stderr": "", "Error": ""}
                if "taskkill" in cmd:
                    kill_cmds.append(cmd)
                    return {"OK": True, "ExitCode": 0, "Stdout": "", "Stderr": "", "Error": ""}
                if "del /f /q" in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "", "Stderr": "", "Error": ""}
                if "WINETEST_REPORT_SUCCESS=1" in cmd:
                    trace_cmds.append(cmd)
                    return {
                        "OK": False,
                        "TimedOut": True,
                        "ExitCode": -1,
                        "Stdout": "0908:visual.c:2970: Test succeeded\n0908:visual.c:2977: Test succeeded\n",
                        "Stderr": "",
                        "Error": "Guest command timed out",
                    }
                if "d3d9_test_x64.exe" in cmd:
                    # Authentic vag-agent timeout payload: OK=False AND TimedOut=True!
                    return {
                        "OK": False,
                        "TimedOut": True,
                        "ExitCode": -1,
                        "Stdout": "",
                        "Stderr": "",
                        "Error": "Guest command timed out",
                    }
                if "d3d10_1_test_x64.exe" in cmd:
                    return {
                        "OK": True,
                        "TimedOut": False,
                        "ExitCode": 0,
                        "Stdout": "0908:d3d10_1: 580 tests executed (0 marked as todo, 0 as flaky, 0 failures), 5 skipped.\n",
                        "Stderr": "",
                        "Error": "",
                    }
                if "dxgi_test_x64.exe" in cmd:
                    return {
                        "OK": False,
                        "TimedOut": False,
                        "ExitCode": -1,
                        "Stdout": "",
                        "Stderr": "",
                        "Error": "Windows Guest Agent disconnected",
                    }
            return {"Error": f"unexpected {req}"}

        responder = ctl_test_mod.MockAppResponder(diag_dir, "sess-prec-1", handle)
        responder.start()
        try:
            out_json = self.tmp / "prec_rep.json"
            out_md = self.tmp / "prec_rep.md"
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = runner.main([
                    "run",
                    "--diag-dir", str(diag_dir),
                    "--vm-bundle", str(bundle),
                    "--no-winsat",
                    "--no-d3dprobe",
                    "--no-dxtest",
                    "--wine-dx",
                    "--wine-dx-filter", "d3d9_x64,d3d10_1_x64,dxgi_x64",
                    "--wine-dx-timeout", "5",
                    "--wine-dx-hang-trace-timeout", "3",
                    "--out-json", str(out_json),
                    "--out-md", str(out_md),
                ])
            self.assertEqual(rc, 1)
            rep = json.loads(out_json.read_text(encoding="utf-8"))
            wdx = rep["gates"]["wine_dx"]
            self.assertEqual(wdx["wine_dx_dir"], "F:\\gpu\\wine_dx")
            by_exe = {b["exe"]: b for b in wdx["binaries"]}

            # 1) d3d9_test_x64.exe visual MUST be hang (NOT agent_disconnect) and trace MUST run!
            d9_st = by_exe["d3d9_test_x64.exe"]["subtests"][0]
            self.assertEqual(d9_st["status"], "hang")
            self.assertEqual(d9_st["hang_last_src_line"], "0908:visual.c:2977: Test succeeded")
            self.assertEqual(by_exe["d3d9_test_x64.exe"]["hangs"], 1)
            self.assertEqual(len(trace_cmds), 1)
            self.assertIn("d3d9_test_x64.exe", trace_cmds[0])
            self.assertGreaterEqual(len(kill_cmds), 2)

            # 2) d3d10_1_test_x64.exe 4-hex PID-prefixed summary MUST parse cleanly as pass!
            d10_bin = by_exe["d3d10_1_test_x64.exe"]
            self.assertEqual(d10_bin["status"], "pass")
            self.assertEqual(d10_bin["executed"], 580)
            self.assertEqual(d10_bin["skipped"], 5)

            # 3) dxgi_test_x64.exe disconnect MUST be agent_disconnect, NOT hang, and NOT trigger trace!
            dxgi_st = by_exe["dxgi_test_x64.exe"]["subtests"][0]
            self.assertEqual(dxgi_st["status"], "agent_disconnect")
            self.assertIn("disconnected", dxgi_st["rpc_error"])
            self.assertEqual(by_exe["dxgi_test_x64.exe"]["hangs"], 0)
            self.assertEqual(by_exe["dxgi_test_x64.exe"]["errors"], 1)

            md_text = out_md.read_text(encoding="utf-8")
            self.assertIn("0908:visual.c:2977: Test succeeded", md_text)
            self.assertIn("agent_disconnect", md_text)
        finally:
            responder.stop()

        # Verify _safe_guest_exec converts host-side VagCtlError timeout cleanly without raising
        class _RaisingVagCtl:
            def send_diag_request(self, *_a, **_kw):
                raise RuntimeError("Timed out after 15.0s waiting for Result.json")

        safe_res = runner._safe_guest_exec(_RaisingVagCtl(), diag_dir, "echo hi", timeout_s=5.0)
        self.assertFalse(safe_res["OK"])
        self.assertTrue(safe_res["TimedOut"])
        self.assertTrue(runner._is_timeout_response(safe_res))

    def test_dynamic_cdrom_and_volume_label_drive_discovery(self) -> None:
        # WMIC CSV output: C: fixed OS, D: fixed Recovery, E: empty CD-ROM, F: VAG_BENCH_PORTABLE CD-ROM
        wmic_csv = (
            "\ufeffNode,DeviceID,DriveType,VolumeName\r\n"
            "VAG-WIN10-X64,C:,3,Windows\r\n"
            "VAG-WIN10-X64,D:,3,Recovery\r\n"
            "VAG-WIN10-X64,E:,5,\r\n"
            "VAG-WIN10-X64,F:,5,VAG_BENCH_PORTABLE\r\n"
            "VAG-WIN10-X64,G:,3,Data\r\n"
        )
        inv = runner.parse_guest_drive_inventory(wmic_csv)
        ranked = runner.rank_guest_tool_drives(inv)
        self.assertEqual(ranked[0], "F")  # Matching-label CD-ROM MUST rank #1!
        self.assertEqual(ranked[1], "E")  # Other CD-ROM ranks #2 before fixed drives
        self.assertEqual(ranked[-1], "C")  # System C: ranks last

        # PowerShell [IO.DriveInfo] pipe output (Win11 24H2 without wmic): H: is VAG_TOOLS CD-ROM
        ps_out = "C|Fixed|OS\nD|Fixed|Apps\nH|CDRom|VAG_TOOLS\n"
        inv_ps = runner.parse_guest_drive_inventory(ps_out)
        ranked_ps = runner.rank_guest_tool_drives(inv_ps)
        self.assertEqual(ranked_ps, ["H", "D", "C"])

        # End-to-end _find_guest_tool_dir probes G:\gpu FIRST when G: is VAG_BENCH CD-ROM (zero D: probe!)
        probed_cmds = []

        class _FakeVagCtl:
            def send_diag_request(self, _diag_dir, req, timeout=30.0):
                cmd = str(req.get("Command") or "")
                probed_cmds.append(cmd)
                if "wmic logicaldisk" in cmd:
                    return {
                        "OK": True,
                        "ExitCode": 0,
                        "Stdout": "C|Fixed|Windows\nD|Fixed|DataDisk\nG|CDRom|VAG_BENCH\n",
                        "Stderr": "",
                        "Error": "",
                    }
                if 'if exist "G:\\gpu\\vag_dxtest\\vag_dxtest_x86.exe"' in cmd:
                    return {"OK": True, "ExitCode": 0, "Stdout": "FOUND\n", "Stderr": "", "Error": ""}
                return {"OK": True, "ExitCode": 1, "Stdout": "", "Stderr": "", "Error": ""}

        found = runner._find_guest_tool_dir(_FakeVagCtl(), self.tmp, None, r"vag_dxtest\vag_dxtest_x86.exe")
        self.assertEqual(found, "G:\\gpu")
        # Exactly 2 RPCs total: 1 drive discovery + 1 direct hit on G:\gpu (never probed D:!)
        self.assertEqual(len(probed_cmds), 2)
        self.assertNotIn("D:\\gpu", probed_cmds[1])

    def test_oss_privacy_gate(self) -> None:
        forbidden = re.compile(r"/Users/[A-Za-z0-9._-]+/|C:\\\\?Dev\\|~/(?:Downloads|Data)/|\.vmpal\b")
        text = RUNNER_PATH.read_text(encoding="utf-8")
        m = forbidden.search(text)
        self.assertIsNone(m, f"Forbidden private token found in vag-bench-runner.py: {m.group(0) if m else ''}")


if __name__ == "__main__":
    unittest.main()
