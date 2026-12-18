#!/usr/bin/env python3
"""Virtual Aero Glass Cross-OS Conformance, Mandatory WinSAT Gate & Benchmark Runner.

Orchestrates automated graphics verification over Channel A (Source/tools/vag-ctl.py)
against any running Windows VM (XP SP3 -> Windows 11, x86 & x64):
  1. Mandatory WinSAT Formal Gate (Vista..Win11): runs `winsat formal`, fetches and
     parses `%WinDir%\\Performance\\WinSAT\\DataStore\\*Formal.Assessment*.xml`,
     verifies real hardware GraphicsScore / GamingScore (> 1.0, zero WARP/software
     fallback, zero crashes).
  2. d3dprobe Gate: runs `d3dprobe.exe` / `d3dprobe_x86.exe --json-only -` and verifies
     genuine Neptune UMD, expected WDDM level, DWM composition, and DirectX API steps.
  3. vag_dxtest Gate: runs `vag_dxtest_x64.exe` and `vag_dxtest_x86.exe --suite all`
     (native + WoW64) and requires zero failures.
  4. Host Metal Validation Gate: inspects `<vm-bundle>/State/{session,com1}.log` and
     `<diag-dir>/app.stdout.log` to confirm `MTL_DEBUG_LAYER=1` ran with zero errors,
     zero QEMU aborts, and zero BSODs.
  5. Optional Bench ISO extra suites and multi-OS Markdown/JSON comparison reports.

Strict OSS hygiene: contains zero private host paths, usernames, or signing keys.
"""

from __future__ import annotations

import argparse
import base64
import datetime
import importlib.util
import json
import os
from pathlib import Path
import re
import sys
import time
from typing import Any, Dict, List, Optional, Sequence, Tuple
import xml.etree.ElementTree as ET
import xml.sax.saxutils as xml_escape


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
VAG_CTL_PATH = SCRIPT_DIR / "vag-ctl.py"

SOFTWARE_ADAPTER_PATTERNS = (
    "microsoft basic",
    "basic render",
    "standard vga",
    "warp",
    "bochs",
    "qemu",
)

METAL_ERROR_RE = re.compile(
    r"failed assertion|MTLDebug.*error|validation error|Metal.*Validation.*Error|"
    r"qemu:\s*fatal|invalid tss|BUGCHECK|BSOD",
    re.IGNORECASE,
)

METAL_ENABLED_RE = re.compile(r"Metal API Validation Enabled", re.IGNORECASE)

DXTEST_LINE_RE = re.compile(
    r"^\[(PASS|FAIL|SKIP)\]\s+([^\s]+)\s+\[ORACLE=([^\]]+)\]\s*(.*)$"
)
DXTEST_SUMMARY_RE = re.compile(
    r"^\[SUMMARY\]\s+total=(\d+)\s+passed=(\d+)\s+failed=(\d+)\s+skipped=(\d+)"
)
DXTEST_SUITE_RE = re.compile(r"^(all|dx8|dx9|dx9ex|dx10|dx11)$")

WINE_DX_BINARIES: Tuple[Tuple[str, str, str], ...] = (
    ("d3d8", "x86", "d3d8_test_x86.exe"),
    ("d3d9", "x64", "d3d9_test_x64.exe"),
    ("d3d9", "x86", "d3d9_test_x86.exe"),
    ("d3d10core", "x64", "d3d10core_test_x64.exe"),
    ("d3d10core", "x86", "d3d10core_test_x86.exe"),
    ("d3d10_1", "x64", "d3d10_1_test_x64.exe"),
    ("d3d10_1", "x86", "d3d10_1_test_x86.exe"),
    ("d3d11", "x64", "d3d11_test_x64.exe"),
    ("d3d11", "x86", "d3d11_test_x86.exe"),
    ("dxgi", "x64", "dxgi_test_x64.exe"),
    ("dxgi", "x86", "dxgi_test_x86.exe"),
)

WINE_SUBTEST_NAME_RE = re.compile(r"^[A-Za-z0-9_.-]{1,64}$")
WINE_SUMMARY_RE = re.compile(
    r"^(?:[0-9a-fA-F]+:)?([A-Za-z0-9_.-]+):\s+(\d+)\s+tests executed\s+\("
    r"(\d+)\s+marked as todo(?:,\s*(\d+)\s+as flaky)?,\s*(\d+)\s+failures?\),\s*(\d+)\s+skipped\."
)
WINE_FAIL_LINE_RE = re.compile(
    r"(?:^|\s|:)[A-Za-z0-9_./\\-]+\.c:\d+:\s*"
    r"(?:Test failed|Test succeeded inside todo block|Unexpected|Assertion|Unhandled exception)",
    re.IGNORECASE,
)
WINE_SRC_LINE_RE = re.compile(r"[A-Za-z0-9_./\\-]+\.c:\d+:")

PREFERRED_TOOL_VOLUME_LABELS: Tuple[str, ...] = (
    "VAG_BENCH",
    "VAGBENCH",
    "VAG_TOOLS",
    "VAGTOOLS",
    "VIRTUALAERO",
)
DEFAULT_FALLBACK_DRIVES: Tuple[str, ...] = ("D", "E", "F", "G", "H", "I", "J", "C")


class BenchRunnerError(RuntimeError):
    """Raised on configuration or orchestration errors."""


def load_vag_ctl() -> Any:
    """Dynamically load sibling Source/tools/vag-ctl.py without mutating sys.path."""
    mod_name = "_vag_ctl_for_bench_runner"
    if mod_name in sys.modules:
        return sys.modules[mod_name]
    spec = importlib.util.spec_from_file_location(mod_name, VAG_CTL_PATH)
    if spec is None or spec.loader is None:
        raise BenchRunnerError(f"Could not load vag-ctl.py from {VAG_CTL_PATH}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[mod_name] = mod
    spec.loader.exec_module(mod)
    return mod


def decode_winsat_xml_bytes(raw: bytes) -> str:
    """Decode WinSAT DataStore XML bytes (UTF-16LE with/without BOM, or UTF-8)."""
    if not raw:
        raise BenchRunnerError("Empty WinSAT XML payload")
    if raw.startswith(b"\xff\xfe"):
        text = raw[2:].decode("utf-16-le", errors="replace")
    elif raw.startswith(b"\xfe\xff"):
        text = raw[2:].decode("utf-16-be", errors="replace")
    elif raw.startswith(b"\xef\xbb\xbf"):
        text = raw[3:].decode("utf-8", errors="replace")
    elif len(raw) >= 4 and raw[1] == 0 and raw[3] == 0 and raw[0] != 0:
        text = raw.decode("utf-16-le", errors="replace")
    else:
        text = raw.decode("utf-8", errors="replace")
    # Strip any trailing NUL padding and normalize XML encoding declaration so ET parses UTF-8 str cleanly.
    text = text.replace("\x00", "").strip()
    text = re.sub(
        r'(<\?xml\b[^>]*?\bencoding\s*=\s*["\'])[^"\']+(["\'])',
        r"\1utf-8\2",
        text,
        count=1,
        flags=re.IGNORECASE,
    )
    return text


def _find_xml_text_ci(root: ET.Element, *tag_names: str) -> str:
    want = {t.lower() for t in tag_names}
    for elem in root.iter():
        local = elem.tag.split("}", 1)[-1].lower()
        if local in want and elem.text and elem.text.strip():
            return elem.text.strip()
    return ""


def _parse_float(raw: str) -> Optional[float]:
    if not raw:
        return None
    try:
        val = float(raw.strip())
    except ValueError:
        return None
    if val != val:  # NaN
        return None
    return val


def is_software_adapter_name(name: str) -> bool:
    low = (name or "").strip().lower()
    if not low:
        return False
    return any(pat in low for pat in SOFTWARE_ADAPTER_PATTERNS)


def parse_winsat_formal_xml(raw: bytes, filename: str = "") -> Dict[str, Any]:
    """Parse a Microsoft WinSAT Formal Assessment XML into structured scores & adapter metadata."""
    text = decode_winsat_xml_bytes(raw)
    try:
        root = ET.fromstring(text)
    except ET.ParseError as exc:
        raise BenchRunnerError(f"Malformed WinSAT XML ({filename or '<inline>'}): {exc}") from exc

    winspr = None
    graphics_el = None
    for elem in root.iter():
        local = elem.tag.split("}", 1)[-1].lower()
        if local == "winspr" and winspr is None:
            winspr = elem
        elif local == "graphics" and graphics_el is None:
            graphics_el = elem

    score_root = winspr if winspr is not None else root
    gfx_root = graphics_el if graphics_el is not None else root

    scores = {
        "system": _parse_float(_find_xml_text_ci(score_root, "SystemScore")),
        "cpu": _parse_float(_find_xml_text_ci(score_root, "CpuScore")),
        "memory": _parse_float(_find_xml_text_ci(score_root, "MemoryScore")),
        "graphics": _parse_float(_find_xml_text_ci(score_root, "GraphicsScore")),
        "gaming": _parse_float(_find_xml_text_ci(score_root, "GamingScore", "D3DScore")),
        "disk": _parse_float(_find_xml_text_ci(score_root, "DiskScore")),
        "dx9_sub": _parse_float(_find_xml_text_ci(score_root, "Dx9SubScore")),
        "dx10_sub": _parse_float(_find_xml_text_ci(score_root, "Dx10SubScore")),
    }

    limits: List[str] = []
    for elem in score_root.iter():
        local = elem.tag.split("}", 1)[-1].lower()
        if local == "limitapplied":
            friendly = elem.attrib.get("Friendly") or (elem.text or "").strip()
            if friendly:
                limits.append(friendly)

    adapter_desc = (
        _find_xml_text_ci(gfx_root, "AdapterDescription", "AdapterName", "PrimaryAdapterString")
        or _find_xml_text_ci(root, "PrimaryAdapterString", "AdapterDescription")
    )
    driver_ver = _find_xml_text_ci(gfx_root, "DriverVersionString")
    winsat_state = _find_xml_text_ci(root, "WinSATState", "AssessmentState")

    return {
        "xml_file": filename,
        "winsat_state": winsat_state,
        "adapter": adapter_desc,
        "driver_version": driver_ver,
        "software_adapter": is_software_adapter_name(adapter_desc),
        "scores": scores,
        "limits_applied": limits,
    }


def evaluate_winsat_gate(
    parsed: Optional[Dict[str, Any]],
    *,
    run_exit_code: Optional[int] = 0,
    run_timed_out: bool = False,
    run_error: str = "",
    run_output: str = "",
    min_graphics_score: float = 1.0,
    min_gaming_score: float = 1.0,
) -> Dict[str, Any]:
    """Apply the strict hardware WinSAT Formal pass gate (zero WARP/zero-score masking)."""
    reasons: List[str] = []
    if run_timed_out:
        reasons.append("winsat formal timed out")
    if run_error:
        reasons.append(f"winsat exec error: {run_error}")
    if run_exit_code is not None and run_exit_code != 0:
        reasons.append(f"winsat formal exited with code {run_exit_code}")
    if "cannot run on battery" in (run_output or "").lower():
        reasons.append("winsat refused to run on battery power")

    if parsed is None:
        reasons.append("no Formal.Assessment XML found in %WinDir%\\Performance\\WinSAT\\DataStore")
        return {
            "ok": False,
            "status": "fail",
            "reasons": reasons,
            "run_exit_code": run_exit_code,
            "parsed": None,
        }

    scores = parsed.get("scores") or {}
    gfx = scores.get("graphics")
    gam = scores.get("gaming")
    cpu = scores.get("cpu")
    mem = scores.get("memory")
    disk = scores.get("disk")

    if parsed.get("software_adapter"):
        reasons.append(f"software/WARP adapter detected: {parsed.get('adapter')!r}")
    if gfx is None or gfx <= min_graphics_score:
        reasons.append(f"GraphicsScore={gfx} (must be > {min_graphics_score})")
    if gam is None or gam <= min_gaming_score:
        reasons.append(f"GamingScore={gam} (must be > {min_gaming_score})")
    for label, val in (("CpuScore", cpu), ("MemoryScore", mem), ("DiskScore", disk)):
        if val is None or val <= 0.0:
            reasons.append(f"{label}={val} (missing or zero)")

    ok = len(reasons) == 0
    return {
        "ok": ok,
        "status": "pass" if ok else "fail",
        "reasons": reasons,
        "run_exit_code": run_exit_code,
        "parsed": parsed,
    }


def validate_dxtest_suite(suite: str) -> str:
    """Strictly validate --dxtest-suite against the supported allowlist (no shell injection)."""
    s = (suite or "").strip()
    if not DXTEST_SUITE_RE.match(s):
        raise BenchRunnerError(
            f"Invalid --dxtest-suite {suite!r}; expected one of: all, dx8, dx9, dx9ex, dx10, dx11"
        )
    return s


def parse_wine_test_list(stdout_text: str) -> List[str]:
    """Parse `<wine_test>.exe --list` output into a safe ordered list of subtest names."""
    subtests: List[str] = []
    in_list = False
    for raw in (stdout_text or "").splitlines():
        line = raw.strip()
        if not line:
            continue
        if line.lower().startswith("valid test names"):
            in_list = True
            continue
        if in_list:
            if line.lower().startswith("usage:") or " " in line:
                continue
            if WINE_SUBTEST_NAME_RE.match(line) and line not in subtests:
                subtests.append(line)
    return subtests


def parse_wine_test_output(
    stdout_text: str,
    *,
    subtest: str,
    exit_code: Optional[int],
    timed_out: bool = False,
    rpc_error: str = "",
    max_sample_failures: int = 25,
) -> Dict[str, Any]:
    """Parse Wine conformance test stdout/stderr into structured counters, failures, and status."""
    executed = 0
    todo = 0
    flaky = 0
    failures = 0
    skipped = 0
    summary_found = False
    sample_failures: List[str] = []
    last_src_line = ""
    non_empty_lines: List[str] = []

    for raw in (stdout_text or "").splitlines():
        line = raw.strip()
        if not line:
            continue
        non_empty_lines.append(line)
        sm = WINE_SUMMARY_RE.match(line)
        if sm:
            summary_found = True
            executed += int(sm.group(2))
            todo += int(sm.group(3))
            flaky += int(sm.group(4) or 0)
            failures += int(sm.group(5))
            skipped += int(sm.group(6))
            continue
        if WINE_SRC_LINE_RE.search(line):
            last_src_line = line[:240]
        if WINE_FAIL_LINE_RE.search(line):
            if len(sample_failures) < max_sample_failures:
                sample_failures.append(line[:240])

    ec = int(exit_code) if isinstance(exit_code, int) else -1
    is_ntstatus_crash = (ec < 0) or (ec >= 0x80000000) or (ec in (3, 128 + 11, 255) and not summary_found)
    # Classification precedence: timed_out MUST be checked before rpc_error/rpc_not_ok because
    # vag-agent reports guest command timeouts with OK=False, TimedOut=True, Error="Guest command timed out".
    if timed_out:
        status = "hang"
    elif rpc_error:
        status = "agent_disconnect"
    elif is_ntstatus_crash or (ec != 0 and not summary_found):
        status = "crash"
    elif not summary_found:
        status = "error"
    elif failures > 0 or ec != 0:
        status = "fail"
    else:
        status = "pass"

    return {
        "subtest": subtest,
        "status": status,
        "ok": status == "pass",
        "exit_code": ec,
        "exit_code_hex": f"0x{(ec & 0xFFFFFFFF):08X}" if ec != 0 else "0x00000000",
        "timed_out": bool(timed_out),
        "rpc_error": rpc_error,
        "summary_found": summary_found,
        "executed": executed,
        "todo": todo,
        "flaky": flaky,
        "failures": failures,
        "skipped": skipped,
        "sample_failures": sample_failures,
        "last_src_line": last_src_line,
        "tail_lines": non_empty_lines[-15:],
    }


def parse_dxtest_output(stdout_text: str) -> Dict[str, Any]:
    """Parse `vag_dxtest_*.exe --suite all` stdout into structured per-test and summary dicts."""
    tests: List[Dict[str, Any]] = []
    summary: Optional[Dict[str, int]] = None
    for raw_line in (stdout_text or "").splitlines():
        line = raw_line.strip()
        m = DXTEST_LINE_RE.match(line)
        if m:
            tests.append({
                "status": m.group(1),
                "name": m.group(2),
                "oracle": m.group(3),
                "detail": m.group(4).strip(),
            })
            continue
        sm = DXTEST_SUMMARY_RE.match(line)
        if sm:
            summary = {
                "total": int(sm.group(1)),
                "passed": int(sm.group(2)),
                "failed": int(sm.group(3)),
                "skipped": int(sm.group(4)),
            }

    if summary is None:
        passed = sum(1 for t in tests if t["status"] == "PASS")
        failed = sum(1 for t in tests if t["status"] == "FAIL")
        skipped = sum(1 for t in tests if t["status"] == "SKIP")
        summary = {"total": len(tests), "passed": passed, "failed": failed, "skipped": skipped}

    failed_tests = [t for t in tests if t["status"] == "FAIL"]
    return {
        "summary": summary,
        "failed_tests": failed_tests,
        "tests": tests,
    }


def extract_json_object(text: str) -> Dict[str, Any]:
    """Extract the top-level JSON object emitted by `d3dprobe --json-only -` (ignoring stderr noise)."""
    s = (text or "").strip()
    start = s.find("{")
    if start < 0:
        raise BenchRunnerError("No JSON object found in d3dprobe output")
    dec = json.JSONDecoder()
    obj, _end = dec.raw_decode(s, start)
    if not isinstance(obj, dict):
        raise BenchRunnerError("d3dprobe JSON root is not an object")
    return obj


def expected_wddm_range_for_build(guest_build: int) -> Tuple[int, int, str]:
    """Return (min_raw, max_raw, label) for expected D3DKMT WDDM level by Windows NT build."""
    if guest_build < 6000:
        return (0, 0, "XDDM")
    if guest_build < 7000:
        return (1000, 1100, "WDDM 1.0/1.1 (Vista)")
    if guest_build < 8000:
        return (1100, 1199, "WDDM 1.1 (Win7)")
    if guest_build <= 9200:
        return (1200, 1299, "WDDM 1.2 (Win8.0)")
    if guest_build <= 9600:
        return (1300, 1399, "WDDM 1.3 (Win8.1)")
    return (2000, 3999, "WDDM 2.x/3.x (Win10+)")


def evaluate_d3dprobe_result(
    probe_json: Dict[str, Any],
    *,
    guest_build: int,
    expect_neptune: bool = True,
    expect_winsat_ok: bool = True,
) -> Dict[str, Any]:
    """Evaluate a parsed `d3dprobe --json-only -` result against OS-era expectations."""
    reasons: List[str] = []
    steps = probe_json.get("steps") or {}
    umd = str(probe_json.get("umdRegistryName") or "")
    wddm_raw = int((probe_json.get("wddm") or {}).get("raw") or 0)
    wddm_ver = str((probe_json.get("wddm") or {}).get("version") or "")
    dwm_enabled = bool((probe_json.get("dwm") or {}).get("enabled"))

    if guest_build >= 6000 and expect_neptune:
        if "neptune_umd" not in umd.lower():
            reasons.append(f"unexpected UMD {umd!r} (expected neptune_umd*.dll)")
        min_w, max_w, wlabel = expected_wddm_range_for_build(guest_build)
        if not (min_w <= wddm_raw <= max_w):
            reasons.append(f"WDDM raw={wddm_raw} ({wddm_ver}) outside expected {wlabel} [{min_w}..{max_w}]")
        if not dwm_enabled:
            reasons.append("DWM composition is disabled")

        required_steps = ["dxgi", "wddm", "dx9", "d10", "d11", "dwm"]
        if guest_build >= 9200:
            required_steps.extend(["dxgi12", "dcomp"])
        if expect_winsat_ok:
            required_steps.append("winsat")

        for step_name in required_steps:
            st = steps.get(step_name)
            if not isinstance(st, dict) or not st.get("ok"):
                detail = (st or {}).get("detail", "missing") if isinstance(st, dict) else "missing"
                reasons.append(f"d3dprobe step {step_name!r} failed: {detail}")

    ok = len(reasons) == 0
    return {
        "ok": ok,
        "status": "pass" if ok else "fail",
        "reasons": reasons,
        "arch": probe_json.get("arch", ""),
        "umd": umd,
        "wddm_raw": wddm_raw,
        "wddm_version": wddm_ver,
        "dwm_enabled": dwm_enabled,
        "dwm_refresh_hz": (probe_json.get("dwm") or {}).get("refreshHz", 0),
        "winsat": probe_json.get("winsat"),
        "steps": steps,
    }


def check_host_metal_validation(
    log_paths: Sequence[Path],
    *,
    require_enabled: bool = True,
) -> Dict[str, Any]:
    """Scan host session/app/com1 logs for MTL_DEBUG_LAYER=1 activation and zero errors."""
    enabled_count = 0
    error_lines: List[str] = []
    scanned: List[str] = []

    for fp in log_paths:
        if not fp.is_file():
            continue
        scanned.append(fp.name)
        text = fp.read_text(encoding="utf-8", errors="replace")
        for line in text.splitlines():
            if METAL_ENABLED_RE.search(line):
                enabled_count += 1
                continue
            if METAL_ERROR_RE.search(line):
                # Ignore benign non-error probe lines if any; record exact line verbatim.
                error_lines.append(f"{fp.name}: {line.strip()[:240]}")

    reasons: List[str] = []
    if require_enabled and enabled_count == 0:
        reasons.append("MTL_DEBUG_LAYER=1 banner ('Metal API Validation Enabled') not observed in logs")
    if error_lines:
        reasons.append(f"found {len(error_lines)} Metal validation / fatal error line(s)")

    ok = len(reasons) == 0
    return {
        "ok": ok,
        "status": "pass" if ok else "fail",
        "metal_validation_enabled_count": enabled_count,
        "error_count": len(error_lines),
        "sample_errors": error_lines[:20],
        "scanned_files": scanned,
        "reasons": reasons,
    }


def _decode_certutil_base64(text: str) -> bytes:
    """Decode `certutil -encode` PEM-framed base64 output (stripping BEGIN/END lines)."""
    lines = [
        ln.strip()
        for ln in (text or "").splitlines()
        if ln.strip() and not ln.strip().startswith("-----")
    ]
    if not lines:
        return b""
    return base64.b64decode("".join(lines))


def _guest_exec(
    vag_ctl: Any,
    diag_dir: Path,
    command: str,
    *,
    elevated: bool = False,
    timeout_s: float = 60.0,
) -> Dict[str, Any]:
    req: Dict[str, Any] = {
        "Action": "windows-exec",
        "Command": command,
        "Shell": True,
        "Elevated": bool(elevated),
        "TimeoutMs": max(1000, int(timeout_s * 1000)),
    }
    return vag_ctl.send_diag_request(diag_dir, req, timeout=timeout_s + 15.0)


def _is_timeout_response(res: Dict[str, Any]) -> bool:
    """Return True when a guest-exec RPC result represents a guest or host-side timeout."""
    if res.get("TimedOut"):
        return True
    if not res.get("OK", True):
        err = str(res.get("Error") or "").lower()
        if "timed out" in err or "timeout" in err:
            return True
    return False


def _safe_guest_exec(
    vag_ctl: Any,
    diag_dir: Path,
    command: str,
    *,
    elevated: bool = False,
    timeout_s: float = 60.0,
) -> Dict[str, Any]:
    """Execute a guest command, normalizing host-side RPC exceptions instead of aborting."""
    try:
        return _guest_exec(vag_ctl, diag_dir, command, elevated=elevated, timeout_s=timeout_s)
    except Exception as exc:
        err_str = str(exc)
        err_low = err_str.lower()
        return {
            "OK": False,
            "TimedOut": ("timed out" in err_low) or ("timeout" in err_low),
            "ExitCode": -1,
            "Stdout": "",
            "Stderr": "",
            "Error": err_str,
        }


def parse_guest_drive_inventory(text: str) -> List[Dict[str, str]]:
    """Parse guest drive listings from WMIC CSV or PowerShell [IO.DriveInfo] pipe output."""
    drives: List[Dict[str, str]] = []
    seen = set()
    wmic_type_map = {
        "2": "removable",
        "3": "fixed",
        "4": "network",
        "5": "cdrom",
        "6": "ram",
    }
    col_idx: Optional[Dict[str, int]] = None

    for raw in (text or "").splitlines():
        line = raw.lstrip("\ufeff").strip()
        if not line:
            continue
        # PowerShell [IO.DriveInfo] format: "F|CDRom|VAG_BENCH_PORTABLE"
        if "|" in line and "," not in line:
            parts = line.split("|", 2)
            if len(parts) >= 2 and len(parts[0].strip()) >= 1 and parts[0].strip()[0].isalpha():
                letter = parts[0].strip()[0].upper()
                dtype = parts[1].strip().lower()
                label = parts[2].strip() if len(parts) >= 3 else ""
                if letter not in seen:
                    seen.add(letter)
                    drives.append({"letter": letter, "type": dtype, "label": label})
            continue

        # WMIC CSV format: "Node,DeviceID,DriveType,VolumeName"
        if "," in line:
            cols = [c.strip() for c in line.split(",")]
            low_cols = [c.lower() for c in cols]
            if "deviceid" in low_cols and "drivetype" in low_cols:
                col_idx = {name: i for i, name in enumerate(low_cols)}
                continue
            if col_idx is not None:
                di = col_idx.get("deviceid", -1)
                ti = col_idx.get("drivetype", -1)
                vi = col_idx.get("volumename", -1)
                if 0 <= di < len(cols) and 0 <= ti < len(cols):
                    dev = cols[di]
                    if len(dev) >= 1 and dev[0].isalpha():
                        letter = dev[0].upper()
                        dtype = wmic_type_map.get(cols[ti], cols[ti].lower())
                        if 0 <= vi < len(cols):
                            label = ",".join(cols[vi:]).strip() if vi == max(col_idx.values()) else cols[vi]
                        else:
                            label = ""
                        if letter not in seen:
                            seen.add(letter)
                            drives.append({"letter": letter, "type": dtype, "label": label})
    return drives


def rank_guest_tool_drives(
    drives: Sequence[Dict[str, str]],
    preferred_labels: Sequence[str] = PREFERRED_TOOL_VOLUME_LABELS,
) -> List[str]:
    """Rank discovered guest drive letters, prioritizing matching-label CD-ROMs over fixed drives."""
    pref_upper = [p.upper() for p in preferred_labels if p]

    def _matches_label(lbl: str) -> bool:
        up = (lbl or "").upper()
        return bool(up) and any(p in up for p in pref_upper)

    scored: List[Tuple[int, str]] = []
    seen = set()
    for d in drives:
        letter = str(d.get("letter") or "").strip()[:1].upper()
        if not letter or not letter.isalpha() or letter in seen:
            continue
        seen.add(letter)
        dtype = str(d.get("type") or "").lower()
        is_cd = ("cdrom" in dtype) or (dtype == "5")
        label_match = _matches_label(str(d.get("label") or ""))
        if is_cd and label_match:
            tier = 0
        elif is_cd:
            tier = 1
        elif label_match:
            tier = 2
        elif letter != "C":
            tier = 3
        else:
            tier = 4
        scored.append((tier, letter))

    scored.sort(key=lambda item: (item[0], item[1]))
    return [letter for _, letter in scored]


def _discover_guest_drives(vag_ctl: Any, diag_dir: Path) -> List[str]:
    """Dynamically enumerate guest CD-ROM and volume-labeled drives across XP..Win11."""
    cmd = (
        "wmic logicaldisk get DeviceID,DriveType,VolumeName /format:csv 2>nul || "
        'powershell -NoProfile -Command "'
        "[IO.DriveInfo]::GetDrives() | ForEach-Object { "
        "$l=''; try { $l=$_.VolumeLabel } catch {}; "
        "[Console]::Out.WriteLine(($_.Name.Substring(0,1)+'|'+$_.DriveType+'|'+$l)) "
        '}" 2>nul'
    )
    res = _safe_guest_exec(vag_ctl, diag_dir, cmd, elevated=False, timeout_s=15.0)
    if res.get("OK"):
        inv = parse_guest_drive_inventory(str(res.get("Stdout") or ""))
        ranked = rank_guest_tool_drives(inv)
        if ranked:
            return ranked
    return list(DEFAULT_FALLBACK_DRIVES)


def _find_guest_tool_dir(
    vag_ctl: Any,
    diag_dir: Path,
    explicit_dir: Optional[str],
    rel_probe_file: str,
) -> Optional[str]:
    if explicit_dir:
        cand = explicit_dir.rstrip("\\")
        res = _safe_guest_exec(
            vag_ctl,
            diag_dir,
            f'if exist "{cand}\\{rel_probe_file}" (echo FOUND) else (exit /b 1)',
            elevated=False,
            timeout_s=15.0,
        )
        if res.get("OK") and res.get("ExitCode") == 0 and "FOUND" in str(res.get("Stdout") or ""):
            return cand

    ranked_drives = _discover_guest_drives(vag_ctl, diag_dir)
    for drv in ranked_drives:
        for cand in (f"{drv}:\\gpu", f"{drv}:\\vag-bench\\gpu"):
            res = _safe_guest_exec(
                vag_ctl,
                diag_dir,
                f'if exist "{cand}\\{rel_probe_file}" (echo FOUND) else (exit /b 1)',
                elevated=False,
                timeout_s=15.0,
            )
            if res.get("OK") and res.get("ExitCode") == 0 and "FOUND" in str(res.get("Stdout") or ""):
                return cand
    return None


def build_interactive_winsat_task_xml(guest_user: str, cmd_script: str) -> bytes:
    """Build a UTF-16LE Task Scheduler XML running `winsat formal` elevated in Session 1.

    Running WinSAT from Session 0 (LocalSystem service) fails under Vista..Win11 Session 0
    Isolation (`DWM not running` / D3D9 `0x8876086c` / exit 24). An InteractiveToken +
    HighestAvailable task executes with full Admin privileges inside the active desktop
    session without requiring any password.
    """
    user_esc = xml_escape.escape((guest_user or "").strip() or "Administrators")
    arg_esc = xml_escape.escape(f'/c "{cmd_script}"')
    xml_text = f"""<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <Principals>
    <Principal id="Author">
      <UserId>{user_esc}</UserId>
      <LogonType>InteractiveToken</LogonType>
      <RunLevel>HighestAvailable</RunLevel>
    </Principal>
  </Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <ExecutionTimeLimit>PT30M</ExecutionTimeLimit>
    <Priority>5</Priority>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>C:\\Windows\\System32\\cmd.exe</Command>
      <Arguments>{arg_esc}</Arguments>
    </Exec>
  </Actions>
</Task>
"""
    return b"\xff\xfe" + xml_text.replace("\n", "\r\n").encode("utf-16-le")


def _stage_bytes_via_certutil(
    vag_ctl: Any,
    diag_dir: Path,
    dest_path: str,
    payload: bytes,
) -> bool:
    """Write a small binary/UTF-16 file inside the guest via built-in `certutil -decode`."""
    b64 = base64.b64encode(payload).decode("ascii")
    tmp_b64 = f"{dest_path}.b64"
    # Split into safe cmd.exe echo chunks (< 700 chars each)
    chunks = [b64[i : i + 600] for i in range(0, len(b64), 600)]
    echo_parts = [f'del /f /q "{tmp_b64}" "{dest_path}" >nul 2>&1']
    for ch in chunks:
        echo_parts.append(f'echo {ch}>>"{tmp_b64}"')
    echo_parts.append(f'certutil -f -decode "{tmp_b64}" "{dest_path}" >nul')
    echo_parts.append(f'del /f /q "{tmp_b64}" >nul 2>&1')
    ex = _guest_exec(vag_ctl, diag_dir, " & ".join(echo_parts), elevated=True, timeout_s=30.0)
    return bool(ex.get("OK")) and ex.get("ExitCode") == 0


def run_winsat_gate_live(
    vag_ctl: Any,
    diag_dir: Path,
    *,
    guest_build: int,
    guest_user: str = "",
    skip_run: bool = False,
    timeout_s: float = 600.0,
    min_graphics_score: float = 1.0,
    min_gaming_score: float = 1.0,
) -> Dict[str, Any]:
    """Execute mandatory `winsat formal` (in interactive Session 1) and parse DataStore Formal XML."""
    if guest_build < 6000:
        return {
            "ok": True,
            "status": "skipped",
            "reasons": ["Pre-Vista guest (NT < 6.0 has no WinSAT)"],
            "run_exit_code": None,
            "parsed": None,
        }

    run_exit_code: Optional[int] = 0
    run_timed_out = False
    run_error = ""
    run_output = ""

    if not skip_run:
        # Resolve full DOMAIN\User of active interactive desktop user for Task Scheduler InteractiveToken.
        target_user = (guest_user or "").strip()
        if not target_user or target_user.upper() == "SYSTEM":
            wex = _guest_exec(vag_ctl, diag_dir, "whoami", elevated=False, timeout_s=15.0)
            cand = str(wex.get("Stdout") or "").strip().splitlines()
            if cand:
                target_user = cand[-1].strip()

        task_name = "VAGBenchWinSAT"
        work_dir = r"C:\Windows\Temp"
        cmd_file = f"{work_dir}\\vag_winsat_run.cmd"
        xml_file = f"{work_dir}\\vag_winsat_task.xml"
        out_file = f"{work_dir}\\vag_winsat.out"
        rc_file = f"{work_dir}\\vag_winsat.rc"

        run_cmd_bytes = (
            "@echo off\r\n"
            f'del /f /q "{out_file}" "{rc_file}" >nul 2>&1\r\n'
            f'winsat formal > "{out_file}" 2>&1\r\n'
            f'echo %ERRORLEVEL% > "{rc_file}"\r\n'
        ).encode("ascii")
        task_xml_bytes = build_interactive_winsat_task_xml(target_user, cmd_file)

        staged_cmd = _stage_bytes_via_certutil(vag_ctl, diag_dir, cmd_file, run_cmd_bytes)
        staged_xml = _stage_bytes_via_certutil(vag_ctl, diag_dir, xml_file, task_xml_bytes)
        if not (staged_cmd and staged_xml):
            run_exit_code = -1
            run_error = "Failed to stage interactive WinSAT task files"
        else:
            launch_ex = _guest_exec(
                vag_ctl,
                diag_dir,
                f'del /f /q "{rc_file}" "{out_file}" >nul 2>&1 & '
                f'schtasks /Create /F /TN "{task_name}" /XML "{xml_file}" && '
                f'schtasks /Run /TN "{task_name}"',
                elevated=True,
                timeout_s=30.0,
            )
            if not launch_ex.get("OK") or launch_ex.get("ExitCode") != 0:
                run_exit_code = launch_ex.get("ExitCode") if isinstance(launch_ex.get("ExitCode"), int) else -1
                run_error = (
                    str(launch_ex.get("Error") or "")
                    or str(launch_ex.get("Stderr") or "").strip()
                    or str(launch_ex.get("Stdout") or "").strip()
                    or "schtasks launch failed"
                )
            else:
                deadline = time.monotonic() + float(timeout_s)
                finished = False
                while time.monotonic() < deadline:
                    time.sleep(3.0)
                    chk = _guest_exec(
                        vag_ctl,
                        diag_dir,
                        f'if exist "{rc_file}" (type "{rc_file}") else (echo RUNNING)',
                        elevated=True,
                        timeout_s=15.0,
                    )
                    out_s = str(chk.get("Stdout") or "").strip()
                    if chk.get("OK") and out_s and out_s != "RUNNING":
                        try:
                            run_exit_code = int(out_s.splitlines()[0].strip())
                        except ValueError:
                            run_exit_code = -1
                        finished = True
                        break
                if not finished:
                    run_timed_out = True
                    run_exit_code = 124
                    _guest_exec(
                        vag_ctl,
                        diag_dir,
                        f'schtasks /End /TN "{task_name}" >nul 2>&1 & taskkill /F /IM winsat.exe >nul 2>&1',
                        elevated=True,
                        timeout_s=15.0,
                    )
                oex = _guest_exec(
                    vag_ctl,
                    diag_dir,
                    f'if exist "{out_file}" type "{out_file}"',
                    elevated=True,
                    timeout_s=15.0,
                )
                run_output = str(oex.get("Stdout") or "").strip()
                _guest_exec(
                    vag_ctl,
                    diag_dir,
                    f'schtasks /Delete /F /TN "{task_name}" >nul 2>&1 & '
                    f'del /f /q "{cmd_file}" "{xml_file}" "{out_file}" "{rc_file}" >nul 2>&1',
                    elevated=True,
                    timeout_s=15.0,
                )

    # Locate newest Formal.Assessment XML in %WinDir%\Performance\WinSAT\DataStore and
    # transfer losslessly (compact UTF-8 <WinSPR>+<Graphics> via PowerShell when present,
    # falling back to certutil -encode via a real .cmd file so `%f` expands at runtime).
    fetch_cmd_path = r"C:\Windows\Temp\vag_fetch_ws.cmd"
    fetch_cmd_body = (
        "@echo off\r\n"
        "setlocal enabledelayedexpansion\r\n"
        'set "_dir=%WinDir%\\Performance\\WinSAT\\DataStore"\r\n'
        'set "_f="\r\n'
        'for /f "delims=" %%i in (\'dir /b /o-d "%_dir%\\*Formal.Assessment*.xml" 2^>nul\') do (\r\n'
        '  if not defined _f set "_f=%%i"\r\n'
        ")\r\n"
        'if not defined _f exit /b 2\r\n'
        "echo VAG_XML_NAME=!_f!\r\n"
        'set "_full=%_dir%\\!_f!"\r\n'
        'powershell -NoProfile -NonInteractive -Command "'
        "$x=[xml](Get-Content -LiteralPath $env:_full); "
        "$out='<WinSAT>'+$x.WinSAT.WinSPR.OuterXml+'<SystemConfig>'+$x.WinSAT.SystemConfig.Graphics.OuterXml+'</SystemConfig></WinSAT>'; "
        "[Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($out))"
        '" 2>nul && exit /b 0\r\n'
        'del /f /q "%TEMP%\\vag_ws.b64" >nul 2>&1\r\n'
        'certutil -f -encode "!_full!" "%TEMP%\\vag_ws.b64" >nul || exit /b 3\r\n'
        'type "%TEMP%\\vag_ws.b64"\r\n'
        'del /f /q "%TEMP%\\vag_ws.b64" >nul 2>&1\r\n'
    ).encode("ascii")

    parsed: Optional[Dict[str, Any]] = None
    if _stage_bytes_via_certutil(vag_ctl, diag_dir, fetch_cmd_path, fetch_cmd_body):
        fex = _guest_exec(
            vag_ctl,
            diag_dir,
            f'call "{fetch_cmd_path}" & del /f /q "{fetch_cmd_path}" >nul 2>&1',
            elevated=True,
            timeout_s=30.0,
        )
        if fex.get("OK") and fex.get("ExitCode") == 0:
            stdout = str(fex.get("Stdout") or "")
            xml_name = ""
            b64_lines: List[str] = []
            for ln in stdout.splitlines():
                if ln.startswith("VAG_XML_NAME="):
                    xml_name = ln.split("=", 1)[1].strip()
                else:
                    b64_lines.append(ln)
            raw_xml = _decode_certutil_base64("\n".join(b64_lines))
            if raw_xml:
                parsed = parse_winsat_formal_xml(raw_xml, filename=xml_name)

    res = evaluate_winsat_gate(
        parsed,
        run_exit_code=run_exit_code,
        run_timed_out=run_timed_out,
        run_error=run_error,
        run_output=run_output,
        min_graphics_score=min_graphics_score,
        min_gaming_score=min_gaming_score,
    )
    if run_output:
        res["winsat_output_tail"] = "\n".join(run_output.splitlines()[-25:])
    return res


def _count_metal_log_stats(log_paths: Sequence[Path]) -> Tuple[int, int]:
    """Quickly count (enabled_banners, error_lines) across host log files."""
    enabled = 0
    errors = 0
    for fp in log_paths:
        if not fp.is_file():
            continue
        text = fp.read_text(encoding="utf-8", errors="replace")
        for line in text.splitlines():
            if METAL_ENABLED_RE.search(line):
                enabled += 1
            elif METAL_ERROR_RE.search(line):
                errors += 1
    return enabled, errors


def _build_wine_reader_ps1() -> bytes:
    """PowerShell 2.0+ (Win7..Win11) nowrap streaming reader avoiding 80-col wrapping & COM2 overflow."""
    script = (
        "param([string]$Path, [string]$Mode = 'summary')\r\n"
        "if (-not (Test-Path -LiteralPath $Path)) { exit 2 }\r\n"
        "if ($Mode -eq 'tail') {\r\n"
        "  $fs = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)\r\n"
        "  try {\r\n"
        "    $n = [int][Math]::Min($fs.Length, 65536)\r\n"
        "    $fs.Position = $fs.Length - $n\r\n"
        "    $buf = New-Object byte[] $n\r\n"
        "    $rd = $fs.Read($buf, 0, $n)\r\n"
        "    $txt = [Text.Encoding]::UTF8.GetString($buf, 0, $rd)\r\n"
        "    $all = @($txt -split \"`r?`n\" | ForEach-Object { $_.Trim() } | Where-Object { $_.Length -gt 0 })\r\n"
        "    $clean = @($all | Where-Object { $_ -notmatch '^neptune:' })\r\n"
        "    $lines = if ($clean.Count -gt 0) { $clean } else { $all }\r\n"
        "    $start = [Math]::Max(0, $lines.Count - 40)\r\n"
        "    for ($i = $start; $i -lt $lines.Count; $i++) { [Console]::Out.WriteLine($lines[$i]) }\r\n"
        "  } finally { $fs.Close() }\r\n"
        "  exit 0\r\n"
        "}\r\n"
        "$fs = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)\r\n"
        "$sr = New-Object IO.StreamReader($fs, [Text.Encoding]::UTF8)\r\n"
        "$fails = New-Object System.Collections.Generic.List[string]\r\n"
        "$sums = New-Object System.Collections.Generic.List[string]\r\n"
        "$tail = New-Object System.Collections.Generic.Queue[string]\r\n"
        "$failRe = [regex]'(?i)\\.c:\\d+:\\s*(Test failed|Test succeeded inside todo block|Unexpected|Assertion|Unhandled exception)'\r\n"
        "$sumRe = [regex]'tests executed \\('\r\n"
        "try {\r\n"
        "  while (($ln = $sr.ReadLine()) -ne $null) {\r\n"
        "    $t = $ln.Trim()\r\n"
        "    if ($t.Length -eq 0) { continue }\r\n"
        "    if ($sumRe.IsMatch($t)) { $sums.Add($t); continue }\r\n"
        "    if ($fails.Count -lt 40 -and $failRe.IsMatch($t)) { $fails.Add($t) }\r\n"
        "    if ($t -notmatch '^neptune:') {\r\n"
        "      $tail.Enqueue($t)\r\n"
        "      if ($tail.Count -gt 20) { [void]$tail.Dequeue() }\r\n"
        "    }\r\n"
        "  }\r\n"
        "} finally { $sr.Close(); $fs.Close() }\r\n"
        "foreach ($s in $fails) { [Console]::Out.WriteLine($s) }\r\n"
        "foreach ($s in $sums) { [Console]::Out.WriteLine($s) }\r\n"
        "foreach ($s in $tail) { [Console]::Out.WriteLine($s) }\r\n"
    )
    return script.encode("ascii")


def run_wine_dx_suite(
    vag_ctl: Any,
    diag_dir: Path,
    *,
    guest_arch: str,
    wine_dx_dir: str,
    filter_tokens: Optional[Sequence[str]] = None,
    subtest_timeout_s: float = 120.0,
    trace_hangs: bool = True,
    hang_trace_timeout_s: float = 25.0,
    log_paths: Sequence[Path] = (),
    host_log_dir: Optional[Path] = None,
) -> Dict[str, Any]:
    """Run Wine 11.0 DirectX conformance binaries in Session 1 with per-subtest hard timeouts."""
    filters = [t.strip().lower() for t in (filter_tokens or []) if t.strip()]
    reader_ps1 = r"C:\Windows\Temp\vag_read_wine.ps1"
    out_file = r"C:\Windows\Temp\vag_winedx.out"
    trace_file = r"C:\Windows\Temp\vag_winedx_trace.out"
    reader_staged = _stage_bytes_via_certutil(vag_ctl, diag_dir, reader_ps1, _build_wine_reader_ps1())

    if host_log_dir is not None:
        host_log_dir.mkdir(parents=True, exist_ok=True)

    selected: List[Tuple[str, str, str]] = []
    for api, arch, exe_name in WINE_DX_BINARIES:
        if guest_arch == "x86" and arch == "x64":
            continue
        key = f"{api}_{arch}"
        if filters and not any(
            (f in api.lower() or f in key.lower() or f in exe_name.lower()) for f in filters
        ):
            continue
        selected.append((api, arch, exe_name))

    binaries_report: List[Dict[str, Any]] = []
    totals = {
        "binaries": 0,
        "subtests": 0,
        "executed": 0,
        "todo": 0,
        "flaky": 0,
        "failures": 0,
        "skipped": 0,
        "crashes": 0,
        "hangs": 0,
        "errors": 0,
    }

    for api, arch, exe_name in selected:
        exe_path = f"{wine_dx_dir.rstrip(chr(92))}\\{exe_name}"
        _, mtl_err_before = _count_metal_log_stats(log_paths)

        # Enumerate subtests via --list in Session 1
        list_ex = _safe_guest_exec(
            vag_ctl,
            diag_dir,
            f'"{exe_path}" --list',
            elevated=False,
            timeout_s=20.0,
        )
        list_text = str(list_ex.get("Stdout") or "") + "\n" + str(list_ex.get("Stderr") or "")
        subtests = parse_wine_test_list(list_text)
        if not subtests:
            # Binary missing or failed to list
            _, mtl_err_after = _count_metal_log_stats(log_paths)
            totals["binaries"] += 1
            totals["errors"] += 1
            binaries_report.append({
                "api": api,
                "arch": arch,
                "exe": exe_name,
                "status": "error",
                "ok": False,
                "error": f"--list returned no subtests (exit={list_ex.get('ExitCode')}, err={list_ex.get('Error')})",
                "subtests": [],
                "executed": 0,
                "todo": 0,
                "flaky": 0,
                "failures": 0,
                "skipped": 0,
                "crashes": 0,
                "hangs": 0,
                "errors": 1,
                "metal_error_delta": max(0, mtl_err_after - mtl_err_before),
            })
            continue

        bin_subtests: List[Dict[str, Any]] = []
        bin_exec = bin_todo = bin_flaky = bin_fail = bin_skip = 0
        bin_crashes = bin_hangs = bin_errs = 0

        for sub in subtests:
            t0 = time.monotonic()
            if reader_staged:
                run_cmd = f'del /f /q "{out_file}" >nul 2>&1 & "{exe_path}" {sub} > "{out_file}" 2>&1'
            else:
                run_cmd = f'"{exe_path}" {sub}'
            run_ex = _safe_guest_exec(
                vag_ctl,
                diag_dir,
                run_cmd,
                elevated=False,
                timeout_s=float(subtest_timeout_s),
            )
            elapsed_s = round(time.monotonic() - t0, 2)
            # Classification precedence: timed_out MUST be evaluated before rpc_not_ok because
            # guest timeouts return OK=False with TimedOut=True and Error="Guest command timed out".
            timed_out = _is_timeout_response(run_ex)
            rpc_not_ok = (not timed_out) and (not bool(run_ex.get("OK", True)))
            rpc_err = str(run_ex.get("Error") or "")
            if rpc_not_ok and not rpc_err:
                rpc_err = "RPC OK=False (agent disconnect)"

            if timed_out:
                _safe_guest_exec(
                    vag_ctl,
                    diag_dir,
                    f'taskkill /F /T /IM "{exe_name}" >nul 2>&1',
                    elevated=False,
                    timeout_s=15.0,
                )

            raw_output = str(run_ex.get("Stdout") or "")
            if reader_staged and not rpc_not_ok:
                rd_ex = _safe_guest_exec(
                    vag_ctl,
                    diag_dir,
                    f'powershell -NoProfile -ExecutionPolicy Bypass -File "{reader_ps1}" "{out_file}" summary',
                    elevated=False,
                    timeout_s=30.0,
                )
                rd_out = str(rd_ex.get("Stdout") or "")
                if rd_out.strip():
                    raw_output = rd_out

            parsed = parse_wine_test_output(
                raw_output,
                subtest=sub,
                exit_code=run_ex.get("ExitCode") if isinstance(run_ex.get("ExitCode"), int) else -1,
                timed_out=timed_out,
                rpc_error=rpc_err if rpc_not_ok else "",
            )
            parsed["elapsed_s"] = elapsed_s

            if host_log_dir is not None and raw_output:
                (host_log_dir / f"{api}_{arch}__{sub}.log").write_text(raw_output, encoding="utf-8")

            # Targeted short WINETEST_REPORT_SUCCESS=1 rerun on hang to capture exact last file.c:line
            if timed_out and trace_hangs:
                if reader_staged:
                    tr_cmd = (
                        f'set "WINETEST_REPORT_SUCCESS=1"& del /f /q "{trace_file}" >nul 2>&1 & '
                        f'"{exe_path}" {sub} > "{trace_file}" 2>&1'
                    )
                else:
                    tr_cmd = f'set "WINETEST_REPORT_SUCCESS=1"& "{exe_path}" {sub}'
                tr_ex = _safe_guest_exec(
                    vag_ctl,
                    diag_dir,
                    tr_cmd,
                    elevated=False,
                    timeout_s=float(hang_trace_timeout_s),
                )
                if _is_timeout_response(tr_ex):
                    _safe_guest_exec(
                        vag_ctl,
                        diag_dir,
                        f'taskkill /F /T /IM "{exe_name}" >nul 2>&1',
                        elevated=False,
                        timeout_s=15.0,
                    )
                tr_text = str(tr_ex.get("Stdout") or "")
                if reader_staged:
                    tr_rd = _safe_guest_exec(
                        vag_ctl,
                        diag_dir,
                        f'powershell -NoProfile -ExecutionPolicy Bypass -File "{reader_ps1}" "{trace_file}" tail',
                        elevated=False,
                        timeout_s=20.0,
                    )
                    if str(tr_rd.get("Stdout") or "").strip():
                        tr_text = str(tr_rd.get("Stdout") or "")
                tr_lines = [ln.strip() for ln in tr_text.splitlines() if ln.strip()]
                parsed["hang_trace_last_lines"] = tr_lines[-20:]
                last_src = ""
                for ln in reversed(tr_lines):
                    if WINE_SRC_LINE_RE.search(ln):
                        last_src = ln[:240]
                        break
                parsed["hang_last_src_line"] = last_src
                if host_log_dir is not None and tr_text:
                    (host_log_dir / f"{api}_{arch}__{sub}.hang_trace.log").write_text(tr_text, encoding="utf-8")

            bin_subtests.append(parsed)
            bin_exec += parsed["executed"]
            bin_todo += parsed["todo"]
            bin_flaky += parsed["flaky"]
            bin_fail += parsed["failures"]
            bin_skip += parsed["skipped"]
            if parsed["status"] == "crash":
                bin_crashes += 1
            elif parsed["status"] == "hang":
                bin_hangs += 1
            elif parsed["status"] in ("error", "agent_disconnect"):
                bin_errs += 1

        _, mtl_err_after = _count_metal_log_stats(log_paths)
        bin_ok = (bin_fail == 0 and bin_crashes == 0 and bin_hangs == 0 and bin_errs == 0 and bin_exec > 0)
        if bin_hangs > 0:
            bin_status = "hang"
        elif bin_crashes > 0:
            bin_status = "crash"
        elif bin_errs > 0:
            bin_status = "error"
        elif bin_fail > 0:
            bin_status = "fail"
        elif bin_exec > 0:
            bin_status = "pass"
        else:
            bin_status = "error"

        binaries_report.append({
            "api": api,
            "arch": arch,
            "exe": exe_name,
            "status": bin_status,
            "ok": bin_ok,
            "subtests": bin_subtests,
            "executed": bin_exec,
            "todo": bin_todo,
            "flaky": bin_flaky,
            "failures": bin_fail,
            "skipped": bin_skip,
            "crashes": bin_crashes,
            "hangs": bin_hangs,
            "errors": bin_errs,
            "metal_error_delta": max(0, mtl_err_after - mtl_err_before),
        })
        totals["binaries"] += 1
        totals["subtests"] += len(bin_subtests)
        totals["executed"] += bin_exec
        totals["todo"] += bin_todo
        totals["flaky"] += bin_flaky
        totals["failures"] += bin_fail
        totals["skipped"] += bin_skip
        totals["crashes"] += bin_crashes
        totals["hangs"] += bin_hangs
        totals["errors"] += bin_errs

    # Cleanup temp files on guest
    _safe_guest_exec(
        vag_ctl,
        diag_dir,
        f'del /f /q "{reader_ps1}" "{out_file}" "{trace_file}" >nul 2>&1',
        elevated=False,
        timeout_s=15.0,
    )

    overall_ok = (
        totals["binaries"] > 0
        and totals["failures"] == 0
        and totals["crashes"] == 0
        and totals["hangs"] == 0
        and totals["errors"] == 0
    )
    return {
        "ok": overall_ok,
        "status": "pass" if overall_ok else "fail",
        "wine_dx_dir": wine_dx_dir,
        "totals": totals,
        "binaries": binaries_report,
    }


def run_benchmark_suite(args: argparse.Namespace) -> Dict[str, Any]:
    """Run the full conformance + mandatory WinSAT + Metal validation suite against a live VM."""
    vag_ctl = load_vag_ctl()
    diag_dir = vag_ctl.resolve_vm_diag_dir(
        Path(args.diag_dir) if args.diag_dir else None,
        Path(args.diag_root),
        args.vm,
    )

    state = vag_ctl.send_diag_request(diag_dir, {"Action": "windows-agent-state"}, timeout=20.0)
    if not state.get("Connected"):
        raise BenchRunnerError("Windows Guest Agent is not connected")

    guest_build = int(state.get("GuestOSBuild") or 0)
    guest_os = str(state.get("GuestOS") or "")
    guest_ver = str(state.get("GuestOSVersion") or "")
    driver_ver = str(state.get("DriverVersion") or "")

    # Detect guest architecture reliably (PROCESSOR_ARCHITEW6432 / PROCESSOR_ARCHITECTURE).
    arch_ex = _guest_exec(
        vag_ctl,
        diag_dir,
        'if "%PROCESSOR_ARCHITECTURE%"=="AMD64" (echo x64) else if "%PROCESSOR_ARCHITEW6432%"=="AMD64" (echo x64) else (echo x86)',
        elevated=False,
        timeout_s=15.0,
    )
    guest_arch = "x64" if "x64" in str(arch_ex.get("Stdout") or "").lower() else "x86"

    # Optionally mount Bench ISO on Slot 0 if requested and not already found
    if args.bench_iso:
        iso_path = Path(args.bench_iso).expanduser().resolve()
        if not iso_path.is_file():
            raise BenchRunnerError(f"Bench ISO not found: {iso_path}")
        vag_ctl.send_diag_request(
            diag_dir,
            {"Action": "insert-disc", "Path": str(iso_path), "Slot": int(args.bench_slot)},
            timeout=20.0,
        )

    report: Dict[str, Any] = {
        "schema_version": 1,
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "guest": {
            "os": guest_os,
            "version": guest_ver,
            "build": guest_build,
            "arch": guest_arch,
            "hostname": str(state.get("GuestHostname") or ""),
            "user": str(state.get("GuestUser") or ""),
            "driver_version": driver_ver,
            "dpi": int(state.get("GuestDPI") or 0),
            "active_dpi": int(state.get("GuestActiveDPI") or 0),
        },
        "gates": {},
    }

    overall_ok = True

    # 1. Mandatory WinSAT Formal Gate (runs BEFORE d3dprobe so d3dprobe also observes fresh DataStore XML!)
    if not args.no_winsat:
        ws_res = run_winsat_gate_live(
            vag_ctl,
            diag_dir,
            guest_build=guest_build,
            guest_user=str(state.get("GuestUser") or ""),
            skip_run=bool(args.skip_winsat_run),
            timeout_s=float(args.winsat_timeout),
            min_graphics_score=float(args.min_graphics_score),
            min_gaming_score=float(args.min_gaming_score),
        )
        report["gates"]["winsat"] = ws_res
        if not ws_res.get("ok"):
            overall_ok = False

    # Validate CLI suite argument upfront before touching the guest
    dxtest_suite = validate_dxtest_suite(args.dxtest_suite)

    # Locate GPU tools directory (d3dprobe / vag_dxtest)
    gpu_dir = _find_guest_tool_dir(vag_ctl, diag_dir, args.gpu_tools_dir, "vag_dxtest\\vag_dxtest_x86.exe")

    # 2. d3dprobe Gate (native + WoW64 on x64)
    if not args.no_d3dprobe:
        probe_results: Dict[str, Any] = {}
        if not gpu_dir:
            probe_results["error"] = "Could not locate gpu/d3dprobe directory in guest (pass --bench-iso or --gpu-tools-dir)"
            report["gates"]["d3dprobe"] = {"ok": False, "status": "fail", "details": probe_results}
            overall_ok = False
        else:
            targets = [("x64", f"{gpu_dir}\\d3dprobe\\d3dprobe.exe"), ("x86", f"{gpu_dir}\\d3dprobe\\d3dprobe_x86.exe")] if guest_arch == "x64" else [("x86", f"{gpu_dir}\\d3dprobe\\d3dprobe_x86.exe")]
            all_probes_ok = True
            for arch_key, exe in targets:
                pex = _guest_exec(vag_ctl, diag_dir, f'"{exe}" --json-only -', elevated=False, timeout_s=60.0)
                try:
                    pj = extract_json_object(str(pex.get("Stdout") or ""))
                    ev = evaluate_d3dprobe_result(
                        pj,
                        guest_build=guest_build,
                        expect_neptune=not bool(args.allow_non_neptune),
                        expect_winsat_ok=(not args.no_winsat) and (guest_build >= 6000),
                    )
                except BenchRunnerError as exc:
                    ev = {"ok": False, "status": "fail", "reasons": [str(exc)]}
                probe_results[arch_key] = ev
                if not ev.get("ok"):
                    all_probes_ok = False
            report["gates"]["d3dprobe"] = {
                "ok": all_probes_ok,
                "status": "pass" if all_probes_ok else "fail",
                "results": probe_results,
            }
            if not all_probes_ok:
                overall_ok = False

    # 3. vag_dxtest Gate (native + WoW64 on x64)
    if not args.no_dxtest:
        dx_results: Dict[str, Any] = {}
        if not gpu_dir:
            report["gates"]["vag_dxtest"] = {
                "ok": False,
                "status": "fail",
                "error": "Could not locate gpu/vag_dxtest directory in guest",
            }
            overall_ok = False
        else:
            targets = [("x64", f"{gpu_dir}\\vag_dxtest\\vag_dxtest_x64.exe"), ("x86", f"{gpu_dir}\\vag_dxtest\\vag_dxtest_x86.exe")] if guest_arch == "x64" else [("x86", f"{gpu_dir}\\vag_dxtest\\vag_dxtest_x86.exe")]
            all_dx_ok = True
            for arch_key, exe in targets:
                dex = _guest_exec(
                    vag_ctl,
                    diag_dir,
                    f'"{exe}" --suite {dxtest_suite}',
                    elevated=False,
                    timeout_s=180.0,
                )
                parsed_dx = parse_dxtest_output(str(dex.get("Stdout") or ""))
                ec = dex.get("ExitCode") if isinstance(dex.get("ExitCode"), int) else -1
                sm = parsed_dx["summary"]
                ok_one = (
                    bool(dex.get("OK"))
                    and not dex.get("TimedOut")
                    and ec == 0
                    and sm["failed"] == 0
                    and sm["passed"] > 0
                )
                dx_results[arch_key] = {
                    "ok": ok_one,
                    "status": "pass" if ok_one else "fail",
                    "exit_code": ec,
                    "summary": sm,
                    "failed_tests": parsed_dx["failed_tests"],
                }
                if not ok_one:
                    all_dx_ok = False
            report["gates"]["vag_dxtest"] = {
                "ok": all_dx_ok,
                "status": "pass" if all_dx_ok else "fail",
                "results": dx_results,
            }
            if not all_dx_ok:
                overall_ok = False

    # Build host log paths upfront so both --wine-dx (per-binary deltas) and Metal gate use them
    log_paths: List[Path] = []
    if args.vm_bundle:
        bundle = Path(args.vm_bundle).expanduser().resolve()
        log_paths.append(bundle / "State" / "session.log")
        log_paths.append(bundle / "State" / "com1.log")
    app_log = diag_dir / "app.stdout.log"
    if app_log.is_file():
        log_paths.append(app_log)

    # 3b. Optional Wine 11.0 DirectX Conformance Gate (11 binaries in Session 1)
    if getattr(args, "wine_dx", False):
        wine_dir: Optional[str] = getattr(args, "wine_dx_dir", None)
        if not wine_dir:
            if gpu_dir:
                cand = f"{gpu_dir.rstrip(chr(92))}\\wine_dx"
                chk = _safe_guest_exec(
                    vag_ctl,
                    diag_dir,
                    f'if exist "{cand}\\d3d9_test_x86.exe" (echo FOUND) else (exit /b 1)',
                    elevated=False,
                    timeout_s=15.0,
                )
                if chk.get("OK") and chk.get("ExitCode") == 0 and "FOUND" in str(chk.get("Stdout") or ""):
                    wine_dir = cand
            if not wine_dir:
                found_gpu = _find_guest_tool_dir(vag_ctl, diag_dir, None, "wine_dx\\d3d9_test_x86.exe")
                if found_gpu:
                    wine_dir = f"{found_gpu.rstrip(chr(92))}\\wine_dx"
        if not wine_dir:
            report["gates"]["wine_dx"] = {
                "ok": False,
                "status": "fail",
                "error": "Could not locate gpu/wine_dx directory in guest (pass --bench-iso or --wine-dx-dir)",
                "totals": {},
                "binaries": [],
            }
            overall_ok = False
        else:
            filt = [t for t in str(getattr(args, "wine_dx_filter", "") or "").split(",") if t.strip()]
            h_log_dir = Path(args.wine_dx_log_dir).expanduser().resolve() if getattr(args, "wine_dx_log_dir", None) else None
            wine_res = run_wine_dx_suite(
                vag_ctl,
                diag_dir,
                guest_arch=guest_arch,
                wine_dx_dir=wine_dir,
                filter_tokens=filt,
                subtest_timeout_s=float(getattr(args, "wine_dx_timeout", 120.0)),
                trace_hangs=not bool(getattr(args, "no_wine_dx_trace_hangs", False)),
                hang_trace_timeout_s=float(getattr(args, "wine_dx_hang_trace_timeout", 25.0)),
                log_paths=log_paths,
                host_log_dir=h_log_dir,
            )
            report["gates"]["wine_dx"] = wine_res
            if not wine_res.get("ok"):
                overall_ok = False

    # 4. Host Metal Validation & Fatal Error Check
    if log_paths:
        mtl_res = check_host_metal_validation(
            log_paths,
            require_enabled=not bool(args.no_require_metal_validation),
        )
        report["gates"]["metal_validation"] = mtl_res
        if not mtl_res.get("ok"):
            overall_ok = False

    # Optional screenshot capture
    if args.screenshot:
        shot_path = Path(args.screenshot).expanduser().resolve()
        shot_path.parent.mkdir(parents=True, exist_ok=True)
        cap_res = vag_ctl.send_diag_request(diag_dir, {"Action": "capture"}, timeout=20.0)
        frame_fp = diag_dir / "Frame.png"
        if (cap_res.get("Captured") or cap_res.get("OK")) and frame_fp.is_file():
            shot_path.write_bytes(frame_fp.read_bytes())
            report["screenshot_captured"] = True
        else:
            report["screenshot_captured"] = False

    report["ok"] = overall_ok
    report["status"] = "pass" if overall_ok else "fail"
    return report


def render_markdown_report(report: Dict[str, Any]) -> str:
    """Render a single run report dict as concise Markdown."""
    g = report.get("guest") or {}
    gates = report.get("gates") or {}
    lines = [
        f"# Virtual Aero Glass Verification Report — {g.get('os', 'Windows')} ({g.get('arch', '')}, Build {g.get('build', '')})",
        "",
        f"- **Overall**: `{'PASS' if report.get('ok') else 'FAIL'}`",
        f"- **Timestamp (UTC)**: `{report.get('timestamp_utc', '')}`",
        f"- **Guest**: `{g.get('os', '')}` `{g.get('version', '')}` (Build `{g.get('build', '')}`, `{g.get('arch', '')}`)",
        f"- **Driver**: `{g.get('driver_version', '')}` | **DPI**: `{g.get('dpi', 0)}` (active `{g.get('active_dpi', 0)}`)",
        "",
        "## Gate Summary",
        "",
        "| Gate | Status | Details |",
        "| --- | --- | --- |",
    ]

    ws = gates.get("winsat")
    if isinstance(ws, dict):
        parsed = ws.get("parsed") or {}
        sc = parsed.get("scores") or {}
        if ws.get("status") == "skipped":
            det = "; ".join(ws.get("reasons") or [])
        else:
            det = (
                f"Sys={sc.get('system')} CPU={sc.get('cpu')} Mem={sc.get('memory')} "
                f"Gfx={sc.get('graphics')} Gaming={sc.get('gaming')} Disk={sc.get('disk')} "
                f"Adapter={parsed.get('adapter', '')}"
            )
            if ws.get("reasons"):
                det += f" | Reasons: {'; '.join(ws['reasons'])}"
        lines.append(f"| WinSAT Formal | `{str(ws.get('status', '')).upper()}` | {det} |")

    dp = gates.get("d3dprobe")
    if isinstance(dp, dict):
        parts = []
        for ak, rv in (dp.get("results") or {}).items():
            parts.append(f"{ak}: WDDM={rv.get('wddm_version')} UMD={rv.get('umd')} DWM={rv.get('dwm_enabled')} ({rv.get('status')})")
        lines.append(f"| d3dprobe | `{str(dp.get('status', '')).upper()}` | {'; '.join(parts) or dp.get('error', '')} |")

    dx = gates.get("vag_dxtest")
    if isinstance(dx, dict):
        parts = []
        for ak, rv in (dx.get("results") or {}).items():
            sm = rv.get("summary") or {}
            parts.append(f"{ak}: {sm.get('passed', 0)}/{sm.get('total', 0)} (fail={sm.get('failed', 0)})")
        lines.append(f"| vag_dxtest | `{str(dx.get('status', '')).upper()}` | {'; '.join(parts) or dx.get('error', '')} |")

    wdx = gates.get("wine_dx")
    if isinstance(wdx, dict):
        t = wdx.get("totals") or {}
        det = (
            f"bins={t.get('binaries', 0)} subtests={t.get('subtests', 0)} "
            f"exec={t.get('executed', 0)} fail={t.get('failures', 0)} "
            f"crash={t.get('crashes', 0)} hang={t.get('hangs', 0)} skip={t.get('skipped', 0)}"
        )
        if wdx.get("error"):
            det = str(wdx["error"])
        lines.append(f"| Wine 11.0 DX Conformance | `{str(wdx.get('status', '')).upper()}` | {det} |")

    mtl = gates.get("metal_validation")
    if isinstance(mtl, dict):
        det = f"enabled={mtl.get('metal_validation_enabled_count', 0)}, errors={mtl.get('error_count', 0)}"
        if mtl.get("reasons"):
            det += f" ({'; '.join(mtl['reasons'])})"
        lines.append(f"| Metal Validation (`MTL_DEBUG_LAYER=1`) | `{str(mtl.get('status', '')).upper()}` | {det} |")

    if isinstance(wdx, dict) and wdx.get("binaries"):
        lines.extend([
            "",
            "## Wine 11.0 DX Conformance Breakdown",
            "",
            "| Binary | Status | Executed | Todo | Flaky | Failures | Skipped | Crashes | Hangs | Metal Err Δ |",
            "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
        ])
        for b in wdx["binaries"]:
            lines.append(
                f"| `{b.get('exe', '')}` | `{str(b.get('status', '')).upper()}` | "
                f"{b.get('executed', 0)} | {b.get('todo', 0)} | {b.get('flaky', 0)} | "
                f"{b.get('failures', 0)} | {b.get('skipped', 0)} | {b.get('crashes', 0)} | "
                f"{b.get('hangs', 0)} | {b.get('metal_error_delta', 0)} |"
            )
        anomalies: List[str] = []
        for b in wdx["binaries"]:
            for st in b.get("subtests") or []:
                status = str(st.get("status") or "")
                if status in ("hang", "crash", "agent_disconnect", "error"):
                    detail = st.get("hang_last_src_line") or st.get("rpc_error") or st.get("last_src_line") or ""
                    anomalies.append(
                        f"- `{b.get('exe', '')} {st.get('subtest', '')}` (`{status}`, "
                        f"exit=`{st.get('exit_code_hex', '')}`, {st.get('elapsed_s', 0)}s)"
                        + (f": `{detail}`" if detail else "")
                    )
        if anomalies:
            lines.extend(["", "### Wine DX Anomalies (Hangs / Crashes / Disconnects)", ""])
            lines.extend(anomalies)

    lines.append("")
    return "\n".join(lines)


def render_comparison_markdown(reports: Sequence[Dict[str, Any]]) -> str:
    """Render a cross-OS comparison Markdown matrix from multiple JSON reports."""
    has_wine = any(isinstance((r.get("gates") or {}).get("wine_dx"), dict) for r in reports)
    hdr = "| OS / Build | Arch | Driver | WDDM | WinSAT Gfx / Gaming (Sys) | vag_dxtest |"
    sep = "| --- | --- | --- | --- | --- | --- |"
    if has_wine:
        hdr += " Wine DX (fail/crash/hang) |"
        sep += " --- |"
    hdr += " Metal Errors | Overall |"
    sep += " --- | --- |"
    lines = [
        "# Cross-OS Verification & WinSAT Matrix",
        "",
        hdr,
        sep,
    ]
    for rep in reports:
        g = rep.get("guest") or {}
        gates = rep.get("gates") or {}
        ws = (gates.get("winsat") or {})
        sc = ((ws.get("parsed") or {}).get("scores") or {})
        if ws.get("status") == "skipped":
            ws_cell = "skipped"
        elif sc:
            ws_cell = f"{sc.get('graphics', '-')}/{sc.get('gaming', '-')} ({sc.get('system', '-')})"
        else:
            ws_cell = str(ws.get("status", "-"))

        dp_res = (gates.get("d3dprobe") or {}).get("results") or {}
        first_dp = next(iter(dp_res.values()), {})
        wddm_cell = first_dp.get("wddm_version") or "-"

        dx_res = (gates.get("vag_dxtest") or {}).get("results") or {}
        dx_parts = [f"{ak}:{rv.get('summary', {}).get('passed', 0)}/{rv.get('summary', {}).get('total', 0)}" for ak, rv in dx_res.items()]
        dx_cell = ", ".join(dx_parts) or "-"

        mtl = gates.get("metal_validation") or {}
        mtl_cell = str(mtl.get("error_count", "-"))
        overall = "PASS" if rep.get("ok") else "FAIL"
        row = (
            f"| {g.get('os', '')} ({g.get('build', '')}) | {g.get('arch', '')} | "
            f"{g.get('driver_version', '')} | {wddm_cell} | {ws_cell} | {dx_cell} |"
        )
        if has_wine:
            wt = ((gates.get("wine_dx") or {}).get("totals") or {})
            if wt:
                w_cell = f"{wt.get('executed', 0)} exec ({wt.get('failures', 0)}/{wt.get('crashes', 0)}/{wt.get('hangs', 0)})"
            else:
                w_cell = "-"
            row += f" {w_cell} |"
        row += f" {mtl_cell} | **{overall}** |"
        lines.append(row)
    lines.append("")
    return "\n".join(lines)


def build_arg_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="vag-bench-runner.py",
        description="Virtual Aero Glass cross-OS conformance, mandatory WinSAT gate & benchmark runner.",
    )
    sub = p.add_subparsers(dest="command", required=True)

    run_p = sub.add_parser("run", help="Run mandatory WinSAT + d3dprobe + vag_dxtest + Metal validation gates on a live VM")
    run_p.add_argument("--diag-root", default="/tmp/vag-diag-root", help="Host --guest-diagnostics-root directory")
    run_p.add_argument("--diag-dir", default=None, help="Explicit single-VM diagnostics directory")
    run_p.add_argument("--vm", default=None, help="Target VM selector under --diag-root")
    run_p.add_argument("--vm-bundle", default=None, help="Path to .vintelmac bundle for State/{session,com1}.log checks")
    run_p.add_argument("--bench-iso", default=None, help="Optional Bench ISO to mount before running probes")
    run_p.add_argument("--bench-slot", type=int, default=0, help="Optical slot for --bench-iso (default: 0)")
    run_p.add_argument("--gpu-tools-dir", default=None, help="Explicit guest path containing d3dprobe/ and vag_dxtest/")
    run_p.add_argument("--dxtest-suite", default="all", help="vag_dxtest --suite argument (default: all)")
    run_p.add_argument("--winsat-timeout", type=float, default=600.0, help="Timeout seconds for `winsat formal`")
    run_p.add_argument("--min-graphics-score", type=float, default=1.0, help="Minimum required WinSAT GraphicsScore (exclusive)")
    run_p.add_argument("--min-gaming-score", type=float, default=1.0, help="Minimum required WinSAT GamingScore (exclusive)")
    run_p.add_argument("--skip-winsat-run", action="store_true", help="Inspect existing DataStore XML without invoking `winsat formal`")
    run_p.add_argument("--no-winsat", action="store_true", help="Skip WinSAT gate")
    run_p.add_argument("--no-d3dprobe", action="store_true", help="Skip d3dprobe gate")
    run_p.add_argument("--no-dxtest", action="store_true", help="Skip vag_dxtest gate")
    run_p.add_argument("--wine-dx", action="store_true", help="Run Wine 11.0 DirectX conformance suite (11 binaries in Session 1)")
    run_p.add_argument("--wine-dx-dir", default=None, help="Explicit guest path containing Wine DX test EXEs (default: <gpu-tools-dir>\\wine_dx)")
    run_p.add_argument("--wine-dx-filter", default=None, help="Comma-separated binary filters (e.g. dxgi,d3d11_x64)")
    run_p.add_argument("--wine-dx-timeout", type=float, default=120.0, help="Per-subtest hard timeout seconds for Wine DX (default: 120)")
    run_p.add_argument("--no-wine-dx-trace-hangs", action="store_true", help="Disable WINETEST_REPORT_SUCCESS=1 rerun on hanging subtests")
    run_p.add_argument("--wine-dx-hang-trace-timeout", type=float, default=25.0, help="Timeout seconds for hang-line trace rerun (default: 25)")
    run_p.add_argument("--wine-dx-log-dir", default=None, help="Optional host directory to save per-subtest captured logs")
    run_p.add_argument("--allow-non-neptune", action="store_true", help="Allow non-Neptune UMD (e.g., XP XDDM)")
    run_p.add_argument("--no-require-metal-validation", action="store_true", help="Do not fail if MTL_DEBUG_LAYER=1 banner is absent")
    run_p.add_argument("--screenshot", default=None, help="Optional output PNG path for desktop screenshot capture")
    run_p.add_argument("--out-json", default=None, help="Write structured JSON report to this path")
    run_p.add_argument("--out-md", default=None, help="Write Markdown summary report to this path")

    cmp_p = sub.add_parser("compare", help="Generate cross-OS Markdown comparison table from multiple report.json files")
    cmp_p.add_argument("reports", nargs="+", help="Paths to JSON reports produced by `run --out-json`")
    cmp_p.add_argument("--out-md", default=None, help="Write comparison Markdown to this path")

    return p


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    try:
        if args.command == "run":
            report = run_benchmark_suite(args)
            md = render_markdown_report(report)
            if args.out_json:
                out_j = Path(args.out_json).expanduser().resolve()
                out_j.parent.mkdir(parents=True, exist_ok=True)
                out_j.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
            if args.out_md:
                out_m = Path(args.out_md).expanduser().resolve()
                out_m.parent.mkdir(parents=True, exist_ok=True)
                out_m.write_text(md, encoding="utf-8")
            print(json.dumps(report, indent=2, ensure_ascii=False))
            return 0 if report.get("ok") else 1

        if args.command == "compare":
            loaded = [json.loads(Path(fp).read_text(encoding="utf-8")) for fp in args.reports]
            md = render_comparison_markdown(loaded)
            if args.out_md:
                out_m = Path(args.out_md).expanduser().resolve()
                out_m.parent.mkdir(parents=True, exist_ok=True)
                out_m.write_text(md, encoding="utf-8")
            print(md)
            return 0
    except BenchRunnerError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
