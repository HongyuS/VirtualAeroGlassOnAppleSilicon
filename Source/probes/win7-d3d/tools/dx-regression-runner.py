#!/usr/bin/env python3
"""Layer 3 DirectX (DX8-DX11/DXGI) Conformance & Regression Runner.

Orchestrates all three conformance layers:
  - Layer 0 (Host):  Source/Build/Win7-Tests/host/npt_backend_test (normal + MTL_DEBUG_LAYER=1)
  - Layer 1 (Guest): Wine-11.0 DX8/DX9/DX10core/DX10_1/DX11/DXGI test EXEs (+ optional --warp)
  - Layer 2 (Guest): vag_dxtest_{x64,x86}.exe pixel-differential HAL vs WARP/REF/Golden suite

Enforces the mandatory Health Gate (host session.log crashes & Metal validation,
com1.log TR_STUB, guest EventID 4101 TDR & EventID 1000 App Crash / WER dumps),
emits report.json + report.md, and supports baseline capture & regression diffing.
"""
from __future__ import annotations

import argparse
from collections import OrderedDict
from dataclasses import dataclass
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time
import uuid
from typing import Any


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[3]
WIN7_CTL = SCRIPT_DIR / "win7-ctl.py"

DEFAULT_DIAG_DIR = Path("/tmp/vag-diag")
DEFAULT_RELAY_DIR = Path("/tmp/vag-relay")
DEFAULT_SHARE_DIR = Path("/tmp/vagfiles")
DEFAULT_HOST_BIN = REPO_ROOT / "Source/Build/Win7-Tests/host/npt_backend_test"
DEFAULT_D3DMETAL_HOST_LIB = REPO_ROOT / "Source/Build/GPU-arm64/lib/libd3dmetal-native.dylib"
DEFAULT_DXMT_HOST_LIB = REPO_ROOT / "Source/Build/GPU-arm64/lib/libdxmt-native.dylib"
DEFAULT_WINE_DIR = REPO_ROOT / "Source/Build/Win7-Tests/wine"
DEFAULT_PIXEL_DIR = REPO_ROOT / "Source/Build/Win7-Tests/dxtest"
DEFAULT_GUEST_DIR = r"C:\vag-tests"

SCHEMA_VERSION = 1


@dataclass(frozen=True)
class WineSuiteSpec:
    suite: str
    modules: tuple[str, ...]
    pe_arches: tuple[str, ...]  # ("x86",) or ("x86", "x64")
    supports_warp: bool
    supports_single: bool

    def exe_name(self, pe_arch: str) -> str:
        return f"{self.suite}_test_{pe_arch}.exe"


WINE_SUITE_MATRIX: tuple[WineSuiteSpec, ...] = (
    WineSuiteSpec("d3d8", ("device", "stateblock", "visual"), ("x86",), False, False),
    WineSuiteSpec("d3d9", ("d3d9ex", "device", "stateblock", "visual"), ("x86", "x64"), False, False),
    WineSuiteSpec("d3d10core", ("d3d10core",), ("x86", "x64"), True, True),
    WineSuiteSpec("d3d10_1", ("d3d10_1", "reflection"), ("x86", "x64"), False, False),
    WineSuiteSpec("d3d11", ("d3d11",), ("x86", "x64"), True, True),
    WineSuiteSpec("dxgi", ("dxgi",), ("x86", "x64"), True, True),
)
WINE_SUITE_BY_NAME: dict[str, WineSuiteSpec] = {s.suite: s for s in WINE_SUITE_MATRIX}


def logical_to_pe_arch(logical_arch: str) -> str:
    if logical_arch == "x64":
        return "x64"
    if logical_arch in ("wow64", "x86"):
        return "x86"
    raise ValueError(f"Unsupported arch: {logical_arch!r} (expected x64, wow64, or x86)")


def utc_now_iso() -> str:
    return dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


# ---------------------------------------------------------------------------
# Wine-11.0 Output Parser & WARP Classifier
# ---------------------------------------------------------------------------

RE_WINE_SUMMARY = re.compile(
    r"^(?P<pid>[0-9a-fA-F]{4,}):(?P<module>[^:]+):(?P<elapsed>[0-9.]*)\s+"
    r"(?P<executed>\d+)\s+tests?\s+executed\s+\("
    r"(?P<todo>\d+)\s+marked\s+as\s+todo,\s+"
    r"(?P<flaky>\d+)\s+as\s+flaky,\s+"
    r"(?P<failed>\d+)\s+failures?\),\s+"
    r"(?P<skipped>\d+)\s+skipped\.\s*$"
)

RE_WINE_SILENCED = re.compile(
    r"^(?P<pid>[0-9a-fA-F]{4,}):(?P<module>[^:]+):(?P<elapsed>[0-9.]*)\s+"
    r"Silenced\s+(?P<todos>\d+)\s+todos,\s+(?P<skips>\d+)\s+skips\s+and\s+(?P<traces>\d+)\s+traces\.\s*$"
)

RE_WINE_FAIL = re.compile(
    r"^(?P<file>[^:\r\n]+):(?P<line>\d+):(?P<elapsed>[0-9.]*)\s+Test failed:\s*(?P<msg>.*)$"
)

RE_WINE_TODO_FAIL = re.compile(
    r"^(?P<file>[^:\r\n]+):(?P<line>\d+):(?P<elapsed>[0-9.]*)\s+"
    r"Test succeeded inside (?P<flaky>flaky )?todo block:\s*(?P<msg>.*)$"
)

RE_WINE_FLAKY = re.compile(
    r"^(?P<file>[^:\r\n]+):(?P<line>\d+):(?P<elapsed>[0-9.]*)\s+Test marked flaky:\s*(?P<msg>.*)$"
)

RE_WINE_SKIP = re.compile(
    r"^(?P<file>[^:\r\n]+):(?P<line>\d+):(?P<elapsed>[0-9.]*)\s+Tests? skipped:\s*(?P<msg>.*)$"
)

RE_WINE_LAST_BEFORE_EXC = re.compile(
    r"^(?P<file>[^:\r\n]+):(?P<line>\d+):(?P<elapsed>[0-9.]*)\s+this is the last test seen before the exception\s*$"
)

RE_WINE_EXCEPTION = re.compile(
    r"^(?P<pid>[0-9a-fA-F]{4,}):(?P<module>[^:]+):(?P<elapsed>[0-9.]*)\s+"
    r"unhandled exception\s+(?P<code>0x[0-9a-fA-F]+|[0-9a-fA-F]+)\s+at\s+(?P<addr>\S+)"
)

RE_WINE_FATAL = re.compile(r"^Fatal:\s*(?P<msg>.*)$")


def _normalize_wine_file(raw_file: str) -> str:
    s = raw_file.strip().replace("\\", "/")
    if "/" in s:
        s = s.rsplit("/", 1)[-1]
    return s


def _add_failure_entry(
    failures: dict[str, dict[str, Any]],
    raw_file: str,
    line_num: int,
    kind: str,
    msg: str,
    max_samples: int = 3,
) -> None:
    norm_file = _normalize_wine_file(raw_file)
    key = f"{norm_file}:{line_num}" if kind == "failed" else f"{norm_file}:{line_num}[todo]"
    entry = failures.get(key)
    msg_clean = msg.strip()[:240]
    if entry is None:
        failures[key] = {
            "file": norm_file,
            "line": line_num,
            "kind": kind,
            "count": 1,
            "samples": [msg_clean] if msg_clean else [],
            "warp_tag": "UNCLASSIFIED",
        }
    else:
        entry["count"] += 1
        if msg_clean and msg_clean not in entry["samples"] and len(entry["samples"]) < max_samples:
            entry["samples"].append(msg_clean)


def parse_wine_output(
    stdout_text: str,
    stderr_text: str = "",
    *,
    expected_module: str = "",
    exit_code: int = 0,
    timed_out: bool = False,
    duration_ms: int = 0,
    launch_error: str | None = None,
) -> dict[str, Any]:
    """Parse Wine winetest stdout/stderr into structured assertions, summaries, and crashes."""
    failures: dict[str, dict[str, Any]] = {}
    flaky_lines = 0
    skip_lines = 0
    summaries: list[dict[str, Any]] = []
    silenced_totals = {"todos": 0, "skips": 0, "traces": 0}
    last_before_exc: dict[str, Any] | None = None
    crashes: list[dict[str, Any]] = []
    fatal_messages: list[str] = []

    for raw_line in stdout_text.splitlines():
        line = raw_line.rstrip("\r")
        if not line:
            continue

        m = RE_WINE_SUMMARY.match(line)
        if m:
            summaries.append(
                {
                    "pid": m.group("pid").lower(),
                    "module": m.group("module"),
                    "executed": int(m.group("executed")),
                    "todo": int(m.group("todo")),
                    "flaky": int(m.group("flaky")),
                    "failed": int(m.group("failed")),
                    "skipped": int(m.group("skipped")),
                }
            )
            continue

        m = RE_WINE_SILENCED.match(line)
        if m:
            silenced_totals["todos"] += int(m.group("todos"))
            silenced_totals["skips"] += int(m.group("skips"))
            silenced_totals["traces"] += int(m.group("traces"))
            continue

        m = RE_WINE_FAIL.match(line)
        if m:
            _add_failure_entry(failures, m.group("file"), int(m.group("line")), "failed", m.group("msg"))
            continue

        m = RE_WINE_TODO_FAIL.match(line)
        if m:
            _add_failure_entry(failures, m.group("file"), int(m.group("line")), "todo_failure", m.group("msg"))
            continue

        m = RE_WINE_FLAKY.match(line)
        if m:
            flaky_lines += 1
            continue

        m = RE_WINE_SKIP.match(line)
        if m:
            skip_lines += 1
            continue

        m = RE_WINE_LAST_BEFORE_EXC.match(line)
        if m:
            last_before_exc = {
                "file": _normalize_wine_file(m.group("file")),
                "line": int(m.group("line")),
            }
            continue

        m = RE_WINE_EXCEPTION.match(line)
        if m:
            code_raw = m.group("code").lower()
            if code_raw.startswith("0x"):
                code_raw = code_raw[2:]
            crashes.append(
                {
                    "pid": m.group("pid").lower(),
                    "module": m.group("module"),
                    "code": code_raw.zfill(8),
                    "address": m.group("addr"),
                    "last_test": last_before_exc,
                }
            )
            last_before_exc = None
            continue

        m = RE_WINE_FATAL.match(line)
        if m:
            fatal_messages.append(m.group("msg").strip())

    # Also scan stderr for fatal or unhandled exception lines if stdout missed them.
    for raw_line in stderr_text.splitlines():
        line = raw_line.rstrip("\r")
        if not line:
            continue
        m = RE_WINE_EXCEPTION.match(line)
        if m:
            code_raw = m.group("code").lower()
            if code_raw.startswith("0x"):
                code_raw = code_raw[2:]
            entry = {
                "pid": m.group("pid").lower(),
                "module": m.group("module"),
                "code": code_raw.zfill(8),
                "address": m.group("addr"),
                "last_test": last_before_exc,
            }
            if entry not in crashes:
                crashes.append(entry)
        else:
            m = RE_WINE_FATAL.match(line)
            if m:
                msg = m.group("msg").strip()
                if msg not in fatal_messages:
                    fatal_messages.append(msg)

    # Select the primary summary line: Wine's d3d11 spawns child processes
    # (e.g. test_create_device_child) that emit their own summary lines BEFORE
    # the parent process prints its final summary line at exit.
    # If the parent timed out or crashed, it NEVER printed its own final summary,
    # so any summary line present came from an earlier child process!
    primary_summary: dict[str, Any] | None = None
    child_summaries: list[dict[str, Any]] = []
    parsed_fail_instances = sum(f["count"] for f in failures.values())
    if summaries:
        if timed_out or crashes:
            child_summaries = list(summaries)
        else:
            matching_idx = [
                idx
                for idx, s in enumerate(summaries)
                if not expected_module or s["module"] == expected_module
            ]
            prim_idx = matching_idx[-1] if matching_idx else len(summaries) - 1
            cand = summaries[prim_idx]
            if cand["failed"] < parsed_fail_instances and len(summaries) >= 1 and cand["executed"] < 50:
                # Guard against an early child summary surviving an abnormal exit without SEH output.
                child_summaries = list(summaries)
            else:
                primary_summary = cand
                child_summaries = [s for idx, s in enumerate(summaries) if idx != prim_idx]

    if primary_summary is not None:
        executed = primary_summary["executed"]
        todo = primary_summary["todo"]
        flaky = primary_summary["flaky"]
        failed = primary_summary["failed"]
        skipped = primary_summary["skipped"]
        summary_found = True
    else:
        executed = 0
        todo = 0
        flaky = flaky_lines
        failed = parsed_fail_instances
        skipped = skip_lines
        summary_found = False

    crashed = bool(crashes)
    # Detect abnormal Windows NTSTATUS crash exit code (e.g. 0xC0000005 / -1073741819)
    # when SEH filter didn't print a line.
    if not crashed and not timed_out and not launch_error:
        u32 = exit_code & 0xFFFFFFFF
        if (u32 & 0xF0000000) == 0xC0000000:
            crashed = True
            crashes.append(
                {
                    "pid": "unknown",
                    "module": expected_module or "unknown",
                    "code": f"{u32:08x}",
                    "address": "unknown",
                    "last_test": last_before_exc,
                }
            )

    # Sort failures deterministically by (file, line, kind).
    ordered_failures: dict[str, dict[str, Any]] = OrderedDict(
        sorted(failures.items(), key=lambda kv: (kv[1]["file"], kv[1]["line"], kv[1]["kind"]))
    )

    return {
        "exit_code": exit_code,
        "exit_code_saturated": exit_code == 255 and failed > 255,
        "timed_out": timed_out,
        "duration_ms": duration_ms,
        "launch_error": launch_error,
        "summary_found": summary_found,
        "executed": executed,
        "todo": todo,
        "flaky": flaky,
        "failed": failed,
        "parsed_failure_instances": parsed_fail_instances,
        "unique_failure_locations": len(ordered_failures),
        "skipped": skipped,
        "silenced": silenced_totals,
        "crashed": crashed,
        "crashes": crashes,
        "fatal_messages": fatal_messages,
        "child_summaries": child_summaries,
        "failures": ordered_failures,
    }


def classify_hal_vs_warp(
    hal_result: dict[str, Any],
    warp_result: dict[str, Any] | None,
) -> dict[str, Any]:
    """Tag HAL failure locations as WIN7_OS_EXPECTED vs HAL_ONLY_FAIL using a WARP run."""
    hal_failures: dict[str, dict[str, Any]] = hal_result.get("failures", {})

    if warp_result is None:
        unclassified_assertions = 0
        for entry in hal_failures.values():
            entry["warp_tag"] = "UNCLASSIFIED"
            unclassified_assertions += int(entry.get("count", 1))
        return {
            "has_warp_oracle": False,
            "hal_only_locations": 0,
            "hal_only_assertions": 0,
            "win7_os_expected_locations": 0,
            "win7_os_expected_assertions": 0,
            "warp_only_locations": 0,
            "warp_only_assertions": 0,
            "unclassified_locations": len(hal_failures),
            "unclassified_assertions": unclassified_assertions,
        }

    warp_failures: dict[str, dict[str, Any]] = warp_result.get("failures", {})
    warp_keys = set(warp_failures.keys())
    hal_keys = set(hal_failures.keys())

    hal_only_locs = 0
    hal_only_cnt = 0
    win7_locs = 0
    win7_cnt = 0

    for key, entry in hal_failures.items():
        cnt = int(entry.get("count", 1))
        if key in warp_keys:
            entry["warp_tag"] = "WIN7_OS_EXPECTED"
            win7_locs += 1
            win7_cnt += cnt
        else:
            entry["warp_tag"] = "HAL_ONLY_FAIL"
            hal_only_locs += 1
            hal_only_cnt += cnt

    warp_only_locs = 0
    warp_only_cnt = 0
    for key, entry in warp_failures.items():
        cnt = int(entry.get("count", 1))
        if key in hal_keys:
            entry["warp_tag"] = "WIN7_OS_EXPECTED"
        else:
            entry["warp_tag"] = "WARP_ONLY_FAIL"
            warp_only_locs += 1
            warp_only_cnt += cnt

    return {
        "has_warp_oracle": True,
        "hal_only_locations": hal_only_locs,
        "hal_only_assertions": hal_only_cnt,
        "win7_os_expected_locations": win7_locs,
        "win7_os_expected_assertions": win7_cnt,
        "warp_only_locations": warp_only_locs,
        "warp_only_assertions": warp_only_cnt,
        "unclassified_locations": 0,
        "unclassified_assertions": 0,
    }


# ---------------------------------------------------------------------------
# Health Gate Scanners
# ---------------------------------------------------------------------------

SESSION_CRASH_PATTERNS: tuple[re.Pattern[str], ...] = (
    re.compile(r"DIED on signal", re.IGNORECASE),
    re.compile(r"\b(SIGSEGV|SIGABRT|SIGBUS|SIGILL|SIGFPE|SIGTRAP)\b"),
    re.compile(r"virgl_render_server.*(crashed|terminated abnormally|died)", re.IGNORECASE),
    re.compile(r"Assertion failed:", re.IGNORECASE),
    re.compile(r"libc\+\+abi:\s*terminating", re.IGNORECASE),
)

METAL_VALIDATION_ERROR_PATTERNS: tuple[re.Pattern[str], ...] = (
    re.compile(r"MTLDebug[^\r\n]*(?:failed assertion|Validation Failure|error|invalid)", re.IGNORECASE),
    re.compile(r"-\[MTLDebug[^\]]+\]:", re.IGNORECASE),
    re.compile(r"failed assertion\s+`", re.IGNORECASE),
    re.compile(r"Metal API Validation[^\r\n]*(?:error|failure|failed)", re.IGNORECASE),
    re.compile(r"Execution of the command buffer was aborted due to an error", re.IGNORECASE),
    re.compile(r"MTLCommandBufferStatusError", re.IGNORECASE),
    re.compile(r"IOGPUMetalCommandBuffer.*error", re.IGNORECASE),
)

# Informational Metal debug layer lines that are NOT validation errors.
METAL_VALIDATION_BENIGN_PATTERNS: tuple[re.Pattern[str], ...] = (
    re.compile(r"Metal API Validation Enabled", re.IGNORECASE),
    re.compile(r"Metal GPU Frame Capture Enabled", re.IGNORECASE),
)

RE_TR_STUB = re.compile(r"\bTR_STUB\b")
RE_KMD_FATAL = re.compile(r"(\*\*\*\s*Fatal System Error|BugCheck|KMODE_EXCEPTION_NOT_HANDLED)", re.IGNORECASE)


def scan_metal_validation_text(text: str) -> list[str]:
    """Return all Metal validation error lines from log/stderr text."""
    hits: list[str] = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if any(p.search(line) for p in METAL_VALIDATION_BENIGN_PATTERNS):
            continue
        if any(p.search(line) for p in METAL_VALIDATION_ERROR_PATTERNS):
            hits.append(line[:300])
    return hits


def scan_session_log(text: str) -> dict[str, list[str]]:
    crashes: list[str] = []
    metal_errors: list[str] = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if any(p.search(line) for p in SESSION_CRASH_PATTERNS):
            crashes.append(line[:300])
        if not any(p.search(line) for p in METAL_VALIDATION_BENIGN_PATTERNS):
            if any(p.search(line) for p in METAL_VALIDATION_ERROR_PATTERNS):
                metal_errors.append(line[:300])
    return {"crashes": crashes, "metal_validation_errors": metal_errors}


def scan_com1_log(text: str, allow_tr_stub_patterns: list[str] | None = None) -> dict[str, Any]:
    allow_res = [re.compile(pat) for pat in (allow_tr_stub_patterns or [])]
    tr_stubs: list[str] = []
    stub_counts: dict[str, int] = {}
    kmd_fatals: list[str] = []

    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if RE_TR_STUB.search(line):
            if not any(ar.search(line) for ar in allow_res):
                tr_stubs.append(line[:300])
                # Normalize leading timestamp/prefix if present to summarize unique stub names.
                norm = re.sub(r"^\[?[0-9:. -]+\]?\s*", "", line)[:180]
                stub_counts[norm] = stub_counts.get(norm, 0) + 1
        if RE_KMD_FATAL.search(line):
            kmd_fatals.append(line[:300])

    return {
        "tr_stubs": tr_stubs,
        "tr_stub_unique_counts": stub_counts,
        "kmd_fatals": kmd_fatals,
    }


def evaluate_health_gate(
    *,
    session_log_text: str = "",
    com1_log_text: str = "",
    layer0_mtl_debug_text: str = "",
    eventlog_tdr_4101: list[dict[str, Any]] | None = None,
    eventlog_app_crash_1000: list[dict[str, Any]] | None = None,
    new_wer_dumps: list[str] | None = None,
    allow_tr_stub_patterns: list[str] | None = None,
) -> dict[str, Any]:
    """Combine all host & guest health signals into a single gate verdict."""
    sess = scan_session_log(session_log_text)
    com1 = scan_com1_log(com1_log_text, allow_tr_stub_patterns=allow_tr_stub_patterns)
    l0_mtl = scan_metal_validation_text(layer0_mtl_debug_text)
    tdr_events = list(eventlog_tdr_4101 or [])
    app_crashes = list(eventlog_app_crash_1000 or [])
    wer_dumps = list(new_wer_dumps or [])

    violations: list[dict[str, Any]] = []

    if sess["crashes"]:
        violations.append(
            {
                "category": "session_crash",
                "message": f"Detected {len(sess['crashes'])} render-server / host crash signal(s) in session.log",
                "count": len(sess["crashes"]),
                "samples": sess["crashes"][:10],
            }
        )

    all_metal_errs = sess["metal_validation_errors"] + l0_mtl
    if all_metal_errs:
        violations.append(
            {
                "category": "metal_validation",
                "message": f"Detected {len(all_metal_errs)} Metal validation error(s)",
                "count": len(all_metal_errs),
                "samples": all_metal_errs[:10],
            }
        )

    if com1["kmd_fatals"]:
        violations.append(
            {
                "category": "com1_kmd_fatal",
                "message": f"Detected {len(com1['kmd_fatals'])} KMD fatal/bugcheck line(s) in com1.log",
                "count": len(com1["kmd_fatals"]),
                "samples": com1["kmd_fatals"][:10],
            }
        )

    if com1["tr_stubs"]:
        violations.append(
            {
                "category": "com1_tr_stub",
                "message": (
                    f"Detected {len(com1['tr_stubs'])} unexpected TR_STUB event(s) "
                    f"({len(com1['tr_stub_unique_counts'])} unique) in com1.log"
                ),
                "count": len(com1["tr_stubs"]),
                "samples": list(com1["tr_stub_unique_counts"].keys())[:10],
                "unique_counts": com1["tr_stub_unique_counts"],
            }
        )

    if tdr_events:
        violations.append(
            {
                "category": "eventlog_tdr_4101",
                "message": f"Detected {len(tdr_events)} Win7 Display TDR (EventID 4101) event(s)",
                "count": len(tdr_events),
                "samples": [
                    f"[{e.get('time', '?')}] idx={e.get('index', '?')} {str(e.get('message', ''))[:200]}"
                    for e in tdr_events[:10]
                ],
            }
        )

    if app_crashes:
        violations.append(
            {
                "category": "eventlog_app_crash_1000",
                "message": f"Detected {len(app_crashes)} Win7 Application Error (EventID 1000) event(s)",
                "count": len(app_crashes),
                "samples": [
                    f"[{e.get('time', '?')}] idx={e.get('index', '?')} {str(e.get('message', ''))[:200]}"
                    for e in app_crashes[:10]
                ],
            }
        )

    if wer_dumps:
        violations.append(
            {
                "category": "wer_dump",
                "message": f"Detected {len(wer_dumps)} new WER report/crash dump(s) on guest",
                "count": len(wer_dumps),
                "samples": wer_dumps[:10],
            }
        )

    return {
        "passed": len(violations) == 0,
        "violations": violations,
        "counts": {
            "session_crashes": len(sess["crashes"]),
            "metal_validation_errors": len(all_metal_errs),
            "kmd_fatals": len(com1["kmd_fatals"]),
            "tr_stub_events": len(com1["tr_stubs"]),
            "tdr_4101_events": len(tdr_events),
            "app_crash_1000_events": len(app_crashes),
            "new_wer_dumps": len(wer_dumps),
        },
        "details": {
            "tdr_4101_events": tdr_events,
            "app_crash_1000_events": app_crashes,
            "new_wer_dumps": wer_dumps,
            "tr_stub_unique_counts": com1["tr_stub_unique_counts"],
        },
    }


# ---------------------------------------------------------------------------
# Layer 0 & Layer 2 Parsers (Schema-Flexible)
# ---------------------------------------------------------------------------

RE_L0_LINE = re.compile(r"^\[(PASS|FAIL|SKIP|CRC|INFO)\]\s*(.*)$")


def parse_layer0_result(
    json_path: Path | None,
    stdout_text: str,
    stderr_text: str,
    exit_code: int,
    duration_ms: int,
) -> dict[str, Any]:
    """Normalize Layer 0 npt_backend_test output from JSON (preferred) or stdout lines."""
    passed = 0
    failed = 0
    skipped = 0
    crcs: dict[str, str] = {}
    tests: list[dict[str, Any]] = []
    failing_tests: list[str] = []
    raw_json: dict[str, Any] | None = None

    if json_path is not None and json_path.is_file():
        try:
            raw_json = json.loads(json_path.read_text(encoding="utf-8", errors="replace"))
        except Exception:
            raw_json = None

    if isinstance(raw_json, dict):
        # Support multiple plausible summary shapes from npt_backend_test.
        summary = raw_json.get("summary") if isinstance(raw_json.get("summary"), dict) else raw_json
        if isinstance(summary.get("passed"), int):
            passed = summary["passed"]
        if isinstance(summary.get("failed"), int):
            failed = summary["failed"]
        if isinstance(summary.get("skipped"), int):
            skipped = summary["skipped"]

        if isinstance(raw_json.get("crcs"), dict):
            crcs = {str(k): str(v) for k, v in raw_json["crcs"].items()}

        raw_list = raw_json.get("tests") or raw_json.get("results") or raw_json.get("checks") or []
        if isinstance(raw_list, list):
            calc_p = calc_f = calc_s = 0
            for idx, item in enumerate(raw_list):
                if not isinstance(item, dict):
                    continue
                name = str(item.get("name") or item.get("test") or item.get("id") or f"test_{idx}")
                detail = str(item.get("detail") or item.get("message") or "")[:240]
                status_raw = str(item.get("status") or "").upper()
                if not status_raw:
                    if item.get("skipped"):
                        status_raw = "SKIP"
                    elif item.get("passed") is True:
                        status_raw = "PASS"
                    elif item.get("passed") is False:
                        status_raw = "FAIL"
                if status_raw.startswith("PASS"):
                    status = "PASS"
                    calc_p += 1
                elif status_raw.startswith("SKIP"):
                    status = "SKIP"
                    calc_s += 1
                else:
                    status = "FAIL"
                    calc_f += 1
                    fail_id = f"{name}:{detail[:80]}" if detail else name
                    failing_tests.append(fail_id)
                if item.get("crc") is not None:
                    crcs[name] = str(item["crc"])
                tests.append(
                    {
                        "name": name,
                        "status": status,
                        "detail": detail,
                    }
                )
            if passed == 0 and failed == 0 and skipped == 0 and (calc_p or calc_f or calc_s):
                passed, failed, skipped = calc_p, calc_f, calc_s
        if isinstance(raw_json.get("failures"), list) and not failing_tests:
            for fitem in raw_json["failures"]:
                if isinstance(fitem, dict):
                    failing_tests.append(str(fitem.get("name") or fitem.get("message") or fitem))
                else:
                    failing_tests.append(str(fitem))

    # Fallback / supplement from stdout lines ([PASS]/[FAIL]/[SKIP]/[CRC]).
    if not tests and stdout_text:
        for raw_line in stdout_text.splitlines():
            m = RE_L0_LINE.match(raw_line.strip())
            if not m:
                continue
            tag, rest = m.group(1), m.group(2).strip()
            if tag == "PASS":
                passed += 1
                tests.append({"name": rest.split()[0] if rest else f"pass_{passed}", "status": "PASS", "detail": rest[:240]})
            elif tag == "FAIL":
                failed += 1
                tname = rest.split(":", 1)[0].strip() or f"fail_{failed}"
                failing_tests.append(tname)
                tests.append({"name": tname, "status": "FAIL", "detail": rest[:240]})
            elif tag == "SKIP":
                skipped += 1
                tests.append({"name": rest.split(":", 1)[0].strip() or f"skip_{skipped}", "status": "SKIP", "detail": rest[:240]})
            elif tag == "CRC":
                if "=" in rest:
                    k, v = rest.split("=", 1)
                    crcs[k.strip()] = v.strip().split()[0]

    # Also catch any non-zero exit with zero recorded failures.
    if exit_code != 0 and failed == 0:
        failed = 1
        failing_tests.append(f"exit_code_{exit_code}")

    metal_errs = scan_metal_validation_text(stdout_text + "\n" + stderr_text)

    return {
        "exit_code": exit_code,
        "duration_ms": duration_ms,
        "passed": passed,
        "failed": failed,
        "skipped": skipped,
        "embedder_prefix": raw_json.get("embedder_prefix") if isinstance(raw_json, dict) else None,
        "abi_version": raw_json.get("abi_version") if isinstance(raw_json, dict) else None,
        "feature_level": raw_json.get("feature_level") if isinstance(raw_json, dict) else None,
        "crcs": OrderedDict(sorted(crcs.items())),
        "failing_tests": sorted(set(failing_tests)),
        "tests": tests,
        "metal_validation_errors": metal_errs,
        "json_parsed": raw_json is not None,
    }


def parse_pixel_result(
    json_path: Path | None,
    stdout_text: str,
    exit_code: int,
    timed_out: bool,
    duration_ms: int,
    diff_pngs: list[str],
    launch_error: str | None = None,
) -> dict[str, Any]:
    """Normalize Layer 2 vag_dxtest output from JSON (preferred) or stdout lines."""
    tests: list[dict[str, Any]] = []
    passed = failed = skipped = 0
    raw_json: dict[str, Any] | None = None

    if json_path is not None and json_path.is_file():
        try:
            raw_json = json.loads(json_path.read_text(encoding="utf-8", errors="replace"))
        except Exception:
            raw_json = None

    if isinstance(raw_json, dict):
        raw_list = raw_json.get("tests") or raw_json.get("results") or []
        if isinstance(raw_list, list):
            for idx, item in enumerate(raw_list):
                if not isinstance(item, dict):
                    continue
                name = str(item.get("name") or f"test_{idx}")
                suite = str(item.get("suite") or "")
                oracle = str(item.get("oracle") or "UNKNOWN").upper()
                status_raw = str(item.get("status") or "").upper()
                if not status_raw:
                    if item.get("skipped"):
                        status_raw = "SKIP"
                    elif item.get("passed") is True:
                        status_raw = "PASS"
                    elif item.get("passed") is False:
                        status_raw = "FAIL"
                if status_raw.startswith("PASS"):
                    status = "PASS"
                    passed += 1
                elif status_raw.startswith("SKIP"):
                    status = "SKIP"
                    skipped += 1
                else:
                    status = "FAIL"
                    failed += 1
                tests.append(
                    {
                        "name": name,
                        "suite": suite,
                        "status": status,
                        "oracle": oracle,
                        "duration_ms": item.get("duration_ms"),
                        "max_diff": item.get("max_diff"),
                        "mismatch_pixels": item.get("mismatch_pixels"),
                        "diff_pct": item.get("diff_pct"),
                        "crc": item.get("crc") or item.get("hal_crc"),
                        "ref_crc": item.get("ref_crc"),
                        "diff_png": item.get("diff_png") or "",
                        "detail": str(item.get("detail") or item.get("message") or item.get("reason") or "")[:300],
                    }
                )
        summary = raw_json.get("summary") if isinstance(raw_json.get("summary"), dict) else raw_json
        if not tests:
            passed = int(summary.get("passed") or 0)
            failed = int(summary.get("failed") or 0)
            skipped = int(summary.get("skipped") or 0)

    if not tests and stdout_text:
        # Fallback regex for lines like: [PASS] dx9_pixel_align/ff_vs_halfpixel [ORACLE=GOLDEN] ...
        pat = re.compile(r"^\[(PASS|FAIL|SKIP)\]\s+(\S+)(?:\s+\[ORACLE=([A-Z0-9_]+)\])?\s*(.*)$")
        for raw_line in stdout_text.splitlines():
            m = pat.match(raw_line.strip())
            if not m:
                continue
            status, full_name, oracle, detail = m.group(1), m.group(2), m.group(3) or "UNKNOWN", m.group(4)
            if "/" in full_name:
                suite, name = full_name.split("/", 1)
            else:
                suite, name = "", full_name
            if status == "PASS":
                passed += 1
            elif status == "SKIP":
                skipped += 1
            else:
                failed += 1
            tests.append(
                {
                    "name": name,
                    "suite": suite,
                    "status": status,
                    "oracle": oracle,
                    "max_diff": None,
                    "diff_pct": None,
                    "crc": None,
                    "diff_png": "",
                    "detail": detail[:300],
                }
            )

    u32 = exit_code & 0xFFFFFFFF
    crashed = (not timed_out and not launch_error and (u32 & 0xF0000000) == 0xC0000000)
    crash_code = f"{u32:08x}" if crashed else None

    return {
        "exit_code": exit_code,
        "timed_out": timed_out,
        "crashed": crashed,
        "crash_code": crash_code,
        "duration_ms": duration_ms,
        "launch_error": launch_error,
        "json_parsed": raw_json is not None,
        "passed": passed,
        "failed": failed,
        "skipped": skipped,
        "diff_pngs": sorted(diff_pngs),
        "tests": tests,
    }


# ---------------------------------------------------------------------------
# Baseline Diff Engine (Scoped to Executed Suites/Modules)
# ---------------------------------------------------------------------------

def _extract_failure_catalog(report: dict[str, Any]) -> tuple[dict[str, set[str]], dict[str, dict[str, Any]]]:
    """Return (scope -> set of failure_ids, failure_id -> metadata) for all executed scopes."""
    scopes: dict[str, set[str]] = {}
    meta: dict[str, dict[str, Any]] = {}

    l0 = report.get("layer0") or {}
    if l0.get("ran"):
        for mode in ("normal", "mtl_debug"):
            sub = l0.get(mode)
            if isinstance(sub, dict):
                scope_id = f"layer0:{mode}"
                fset: set[str] = set()
                for tname in sub.get("failing_tests") or []:
                    fid = f"{scope_id}:{tname}"
                    fset.add(fid)
                    meta[fid] = {"layer": "layer0", "scope": scope_id, "test": tname}
                if sub.get("exit_code", 0) != 0 and not fset:
                    fid = f"{scope_id}:EXIT_{sub.get('exit_code')}"
                    fset.add(fid)
                    meta[fid] = {"layer": "layer0", "scope": scope_id, "test": f"EXIT_{sub.get('exit_code')}"}
                scopes[scope_id] = fset

    wine = report.get("wine") or {}
    if wine.get("ran"):
        for mod_key, mod_data in (wine.get("modules") or {}).items():
            hal = mod_data.get("hal") or {}
            scope_id = f"wine:{mod_key}"
            fset = set()
            for loc_key, fentry in (hal.get("failures") or {}).items():
                fid = f"{scope_id}:{loc_key}"
                fset.add(fid)
                meta[fid] = {
                    "layer": "wine",
                    "scope": scope_id,
                    "location": loc_key,
                    "count": fentry.get("count", 1),
                    "warp_tag": fentry.get("warp_tag", "UNCLASSIFIED"),
                    "sample": (fentry.get("samples") or [""])[0],
                }
            if hal.get("timed_out"):
                fid = f"{scope_id}:TIMEOUT"
                fset.add(fid)
                meta[fid] = {"layer": "wine", "scope": scope_id, "location": "TIMEOUT"}
            if hal.get("launch_error"):
                fid = f"{scope_id}:LAUNCH_ERROR"
                fset.add(fid)
                meta[fid] = {"layer": "wine", "scope": scope_id, "location": "LAUNCH_ERROR", "sample": hal["launch_error"]}
            for cr in hal.get("crashes") or []:
                fid = f"{scope_id}:CRASH:{cr.get('code', 'unknown')}"
                fset.add(fid)
                meta[fid] = {"layer": "wine", "scope": scope_id, "location": f"CRASH:{cr.get('code')}", "crash": cr}
            if (
                not hal.get("summary_found")
                and not hal.get("timed_out")
                and not hal.get("launch_error")
                and not hal.get("crashes")
            ):
                fid = f"{scope_id}:MISSING_SUMMARY"
                fset.add(fid)
                meta[fid] = {"layer": "wine", "scope": scope_id, "location": "MISSING_SUMMARY"}
            scopes[scope_id] = fset

    pixel = report.get("pixel") or {}
    if pixel.get("ran"):
        for arch, pdata in (pixel.get("arches") or {}).items():
            scope_id = f"pixel:{arch}"
            fset = set()
            for t in pdata.get("tests") or []:
                if t.get("status") == "FAIL":
                    tname = f"{t['suite']}/{t['name']}" if t.get("suite") else t["name"]
                    fid = f"{scope_id}:{tname}"
                    fset.add(fid)
                    meta[fid] = {
                        "layer": "pixel",
                        "scope": scope_id,
                        "test": tname,
                        "oracle": t.get("oracle"),
                        "detail": t.get("detail", ""),
                    }
            if pdata.get("timed_out"):
                fid = f"{scope_id}:TIMEOUT"
                fset.add(fid)
                meta[fid] = {"layer": "pixel", "scope": scope_id, "test": "TIMEOUT"}
            if pdata.get("crashed"):
                cc = pdata.get("crash_code") or "unknown"
                fid = f"{scope_id}:CRASH:{cc}"
                fset.add(fid)
                meta[fid] = {"layer": "pixel", "scope": scope_id, "test": f"CRASH:{cc}"}
            if pdata.get("launch_error"):
                fid = f"{scope_id}:LAUNCH_ERROR"
                fset.add(fid)
                meta[fid] = {"layer": "pixel", "scope": scope_id, "test": "LAUNCH_ERROR", "detail": pdata["launch_error"]}
            if not pdata.get("json_parsed") and not pdata.get("crashed") and not (pdata.get("tests") or []) and pdata.get("exit_code", 0) != 0:
                fid = f"{scope_id}:EXEC_ERROR"
                fset.add(fid)
                meta[fid] = {"layer": "pixel", "scope": scope_id, "test": "EXEC_ERROR"}
            scopes[scope_id] = fset

    return scopes, meta


def diff_against_baseline(
    current_report: dict[str, Any],
    baseline_report: dict[str, Any],
    baseline_path: str = "",
) -> dict[str, Any]:
    """Compare current_report vs baseline_report strictly across executed scopes."""
    cur_scopes, cur_meta = _extract_failure_catalog(current_report)
    base_scopes, base_meta = _extract_failure_catalog(baseline_report)

    new_failures: list[dict[str, Any]] = []
    new_passes: list[dict[str, Any]] = []
    unchanged_failures: list[dict[str, Any]] = []
    unbaselined_scopes: list[str] = []

    for scope_id in sorted(cur_scopes.keys()):
        cur_set = cur_scopes[scope_id]
        if scope_id not in base_scopes:
            unbaselined_scopes.append(scope_id)
            for fid in sorted(cur_set):
                new_failures.append({"id": fid, "unbaselined_scope": True, **cur_meta.get(fid, {})})
            continue
        base_set = base_scopes[scope_id]
        for fid in sorted(cur_set - base_set):
            new_failures.append({"id": fid, **cur_meta.get(fid, {})})
        for fid in sorted(base_set - cur_set):
            new_passes.append({"id": fid, **base_meta.get(fid, {})})
        for fid in sorted(cur_set & base_set):
            unchanged_failures.append({"id": fid, **cur_meta.get(fid, {})})

    crc_changes: list[dict[str, Any]] = []
    cur_l0 = current_report.get("layer0") or {}
    base_l0 = baseline_report.get("layer0") or {}
    if cur_l0.get("ran") and base_l0.get("ran"):
        cur_crcs = (cur_l0.get("normal") or {}).get("crcs") or {}
        base_crcs = (base_l0.get("normal") or {}).get("crcs") or {}
        for k in sorted(set(cur_crcs.keys()) & set(base_crcs.keys())):
            if cur_crcs[k] != base_crcs[k]:
                crc_changes.append({"name": k, "baseline": base_crcs[k], "current": cur_crcs[k]})

    return {
        "baseline_path": baseline_path,
        "compared_scopes": sorted(set(cur_scopes.keys()) & set(base_scopes.keys())),
        "unbaselined_scopes": unbaselined_scopes,
        "new_failures": new_failures,
        "new_passes": new_passes,
        "unchanged_failures": unchanged_failures,
        "crc_changes": crc_changes,
        "summary": {
            "new_failures": len(new_failures),
            "new_passes": len(new_passes),
            "unchanged_failures": len(unchanged_failures),
            "crc_changes": len(crc_changes),
        },
    }


# ---------------------------------------------------------------------------
# win7-ctl.py Subprocess Wrapper & Guest PowerShell Helpers
# ---------------------------------------------------------------------------

class Win7Harness:
    def __init__(
        self,
        diag_dir: Path,
        relay_dir: Path,
        share_dir: Path,
        extra_env: dict[str, str] | None = None,
    ) -> None:
        self.diag_dir = diag_dir
        self.relay_dir = relay_dir
        self.share_dir = share_dir
        self.extra_env = dict(extra_env or {})

    def _base_cmd(self) -> list[str]:
        return [
            sys.executable,
            str(WIN7_CTL),
            "--diag-dir",
            str(self.diag_dir),
            "--relay-dir",
            str(self.relay_dir),
            "--share-dir",
            str(self.share_dir),
        ]

    def run_ctl(self, args: list[str], timeout: float = 60.0, check: bool = True) -> subprocess.CompletedProcess[str]:
        env = os.environ.copy()
        env.update(self.extra_env)
        proc = subprocess.run(
            self._base_cmd() + args,
            capture_output=True,
            text=True,
            env=env,
            timeout=timeout,
        )
        if check and proc.returncode != 0:
            raise RuntimeError(
                f"win7-ctl.py {' '.join(args)} failed rc={proc.returncode}: "
                f"{(proc.stderr or proc.stdout).strip()[:600]}"
            )
        return proc

    def status(self) -> dict[str, Any]:
        proc = self.run_ctl(["status"], timeout=20.0)
        return json.loads(proc.stdout)

    def mark_logs(self) -> dict[str, Any]:
        proc = self.run_ctl(["mark-logs"], timeout=20.0)
        return json.loads(proc.stdout)

    def read_logs(self, which: str, since_mark: bool = True) -> str:
        log_fp = self.relay_dir / "logs" / f"{which}.log"
        if since_mark and log_fp.is_file():
            try:
                off = 0
                marks_fp = self.relay_dir / "logs" / ".marks.json"
                if marks_fp.is_file():
                    marks = json.loads(marks_fp.read_text(encoding="utf-8"))
                    off = int(marks.get(which, 0))
                size = log_fp.stat().st_size
                with log_fp.open("rb") as f:
                    if 0 <= off <= size:
                        f.seek(off)
                    data = f.read()
                return data.decode("utf-8", errors="replace")
            except Exception:
                pass
        cmd = ["logs", "--which", which]
        if since_mark:
            cmd.append("--since-mark")
        proc = self.run_ctl(cmd, timeout=30.0, check=False)
        return proc.stdout

    def read_log_tail(self, which: str, max_bytes: int = 262144) -> str:
        """Read up to the last max_bytes of a mirrored log without loading multi-GB history."""
        log_fp = self.relay_dir / "logs" / f"{which}.log"
        if not log_fp.is_file():
            return ""
        try:
            with log_fp.open("rb") as f:
                f.seek(0, os.SEEK_END)
                size = f.tell()
                start = max(0, size - max_bytes)
                f.seek(start)
                data = f.read(max_bytes)
            return data.decode("utf-8", errors="replace")
        except Exception:
            return ""

    def push_file(self, local_path: Path, remote_name: str) -> dict[str, Any]:
        proc = self.run_ctl(["push-file", str(local_path), remote_name], timeout=60.0)
        return json.loads(proc.stdout)

    def wait_online(self, timeout: float = 15.0) -> bool:
        """Wait for guest agent heartbeat to refresh after a long-running job completes."""
        status_fp = self.relay_dir / "status.json"
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if status_fp.is_file():
                try:
                    data = json.loads(status_fp.read_text(encoding="utf-8"))
                    last_poll = float(data.get("last_poll_ts") or 0.0)
                    if last_poll > 0 and (time.time() - last_poll) < 5.5:
                        return True
                except Exception:
                    pass
            time.sleep(0.1)
        return False

    def exec_ps(self, script: str, timeout: float = 60.0) -> dict[str, Any]:
        # Single-threaded win7-agent.ps1 does not poll /cmd while a >6s job runs, so
        # wait briefly for its next /cmd heartbeat right after the previous job's /out.
        self.wait_online(timeout=15.0)
        proc = self.run_ctl(
            ["exec", "--ps", "--json", "--timeout", str(timeout), script],
            timeout=timeout + 30.0,
            check=False,
        )
        if proc.stdout.strip().startswith("{"):
            return json.loads(proc.stdout)
        raise RuntimeError(
            f"win7-ctl.py exec --ps failed rc={proc.returncode}: {(proc.stderr or proc.stdout).strip()[:600]}"
        )


def ps_quote(value: str) -> str:
    return "'" + value.replace("'", "''") + "'"


def probe_guest_environment(harness: Win7Harness) -> tuple[dict[str, Any], dict[str, Any]]:
    """Query Win7 OS/arch/GPU info AND record EventLog + WER high-water marks."""
    ps = r"""
$ErrorActionPreference = 'Continue'
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }
function Emit([string]$s) { [Console]::WriteLine($s) }

$os = Get-WmiObject Win32_OperatingSystem
$gpu = Get-WmiObject Win32_VideoController | Where-Object { $_.PNPDeviceID -match 'VEN_1AF4&DEV_1050' } | Select-Object -First 1
if (-not $gpu) { $gpu = Get-WmiObject Win32_VideoController | Select-Object -First 1 }
$is64 = ($env:PROCESSOR_ARCHITECTURE -eq 'AMD64') -or ($env:PROCESSOR_ARCHITEW6432 -eq 'AMD64') -or ($os.OSArchitecture -match '64')

$appTop = Get-EventLog -LogName Application -Newest 1 -ErrorAction SilentlyContinue
$sysTop = Get-EventLog -LogName System -Newest 1 -ErrorAction SilentlyContinue
$appIdx = if ($appTop) { [int]$appTop.Index } else { 0 }
$sysIdx = if ($sysTop) { [int]$sysTop.Index } else { 0 }

$werDirs = @(
    'C:\ProgramData\Microsoft\Windows\WER\ReportQueue',
    'C:\ProgramData\Microsoft\Windows\WER\ReportArchive',
    (Join-Path $env:LOCALAPPDATA 'CrashDumps')
)
$werItems = @()
foreach ($d in $werDirs) {
    if ($d -and (Test-Path -LiteralPath $d)) {
        Get-ChildItem -LiteralPath $d -ErrorAction SilentlyContinue | Where-Object { $_.Name -notmatch '^NonCritical_' } | ForEach-Object {
            $werItems += $_.FullName
        }
    }
}

Emit ('IS64=' + $is64)
Emit ('CAPTION=' + ($os.Caption -replace '[\r\n]+', ' ').Trim())
Emit ('VERSION=' + $os.Version)
Emit ('SP=' + $os.ServicePackMajorVersion)
Emit ('OS_ARCH=' + $os.OSArchitecture)
Emit ('GPU_NAME=' + $(if ($gpu) { $gpu.Name } else { '' }))
Emit ('GPU_DRIVER=' + $(if ($gpu) { $gpu.DriverVersion } else { '' }))
Emit ('GPU_ERR=' + $(if ($gpu) { $gpu.ConfigManagerErrorCode } else { '' }))
Emit ('UTC_NOW=' + [DateTime]::UtcNow.ToString('o'))
Emit ('APP_MAX_INDEX=' + $appIdx)
Emit ('SYS_MAX_INDEX=' + $sysIdx)
foreach ($w in $werItems) {
    Emit ('WER_EXISTING=' + $w)
}
"""
    res = harness.exec_ps(ps, timeout=45.0)
    kv: dict[str, str] = {}
    wer_existing: list[str] = []
    for raw_line in (res.get("output") or "").splitlines():
        line = raw_line.strip()
        if line.startswith("WER_EXISTING="):
            wer_existing.append(line.split("=", 1)[1])
        elif "=" in line:
            k, v = line.split("=", 1)
            kv[k.strip()] = v.strip()

    guest_info = {
        "is64": kv.get("IS64", "").lower() == "true",
        "caption": kv.get("CAPTION", ""),
        "version": kv.get("VERSION", ""),
        "sp": kv.get("SP", ""),
        "os_arch": kv.get("OS_ARCH", ""),
        "gpu_name": kv.get("GPU_NAME", ""),
        "gpu_driver": kv.get("GPU_DRIVER", ""),
        "gpu_err": kv.get("GPU_ERR", ""),
    }
    hwm = {
        "utc_start": kv.get("UTC_NOW", ""),
        "app_max_index": int(kv.get("APP_MAX_INDEX", "0") or 0),
        "sys_max_index": int(kv.get("SYS_MAX_INDEX", "0") or 0),
        "wer_existing": sorted(set(wer_existing)),
    }
    return guest_info, hwm


def query_guest_health_events(harness: Win7Harness, hwm: dict[str, Any]) -> dict[str, Any]:
    """Query Win7 System Event 4101 (TDR), Application Event 1000 (AppCrash), and new WER dumps."""
    app_idx = int(hwm.get("app_max_index", 0))
    sys_idx = int(hwm.get("sys_max_index", 0))
    ps = f"""
$ErrorActionPreference = 'Continue'
try {{ [Console]::OutputEncoding = [Text.Encoding]::UTF8 }} catch {{ }}
function Emit([string]$s) {{ [Console]::WriteLine($s) }}
function Emit-Evt([string]$tag, $ev) {{
    $msg = (($ev.Message -replace '[\\r\\n\\t]+', ' ') -replace '\\s+', ' ').Trim()
    if ($msg.Length -gt 320) {{ $msg = $msg.Substring(0, 320) }}
    $ts = $ev.TimeGenerated.ToUniversalTime().ToString('o')
    Emit ($tag + '|' + $ev.Index + '|' + $ts + '|' + $ev.Source + '|' + $ev.EventID + '|' + $msg)
}}

try {{
    $sysEvts = Get-EventLog -LogName System -Newest 200 -ErrorAction SilentlyContinue | Where-Object {{
        $_.Index -gt {sys_idx} -and (($_.EventID -band 0xFFFF) -eq 4101) -and ($_.Source -match 'Display|nvlddmkm|amdkmdag|viogpu')
    }}
    foreach ($e in $sysEvts) {{ Emit-Evt 'EVT_TDR' $e }}
}} catch {{ Emit ('EVT_ERR_SYS=' + $_.Exception.Message) }}

try {{
    $appEvts = Get-EventLog -LogName Application -Newest 200 -ErrorAction SilentlyContinue | Where-Object {{
        $_.Index -gt {app_idx} -and (($_.EventID -band 0xFFFF) -eq 1000) -and ($_.Source -eq 'Application Error')
    }}
    foreach ($e in $appEvts) {{ Emit-Evt 'EVT_APP' $e }}
}} catch {{ Emit ('EVT_ERR_APP=' + $_.Exception.Message) }}

$werDirs = @(
    'C:\\ProgramData\\Microsoft\\Windows\\WER\\ReportQueue',
    'C:\\ProgramData\\Microsoft\\Windows\\WER\\ReportArchive',
    (Join-Path $env:LOCALAPPDATA 'CrashDumps')
)
foreach ($d in $werDirs) {{
    if ($d -and (Test-Path -LiteralPath $d)) {{
        Get-ChildItem -LiteralPath $d -ErrorAction SilentlyContinue | Where-Object {{ $_.Name -notmatch '^NonCritical_' }} | ForEach-Object {{
            Emit ('WER_NOW=' + $_.FullName)
        }}
    }}
}}
"""
    res = harness.exec_ps(ps, timeout=45.0)
    tdr_events: list[dict[str, Any]] = []
    app_crashes: list[dict[str, Any]] = []
    wer_now: set[str] = set()

    for raw_line in (res.get("output") or "").splitlines():
        line = raw_line.strip()
        if line.startswith("EVT_TDR|") or line.startswith("EVT_APP|"):
            parts = line.split("|", 5)
            if len(parts) == 6:
                rec = {
                    "index": int(parts[1]) if parts[1].isdigit() else parts[1],
                    "time": parts[2],
                    "source": parts[3],
                    "event_id": int(parts[4]) if parts[4].isdigit() else parts[4],
                    "message": parts[5],
                }
                if parts[0] == "EVT_TDR":
                    tdr_events.append(rec)
                else:
                    app_crashes.append(rec)
        elif line.startswith("WER_NOW="):
            wer_now.add(line.split("=", 1)[1])

    wer_existing = set(hwm.get("wer_existing") or [])
    new_wer = sorted(wer_now - wer_existing)
    return {
        "tdr_4101_events": tdr_events,
        "app_crash_1000_events": app_crashes,
        "new_wer_dumps": new_wer,
    }


def stage_files_to_guest(
    harness: Win7Harness,
    local_files: list[tuple[Path, str]],
    guest_dir: str,
) -> dict[str, Any]:
    """Push files to relay share dir and pull them into guest_dir (with SHA-256 skip cache)."""
    if " " in guest_dir:
        raise ValueError(f"Guest directory must NOT contain spaces (d3d11.c:2339 unquoted argv[0]): {guest_dir!r}")

    manifest: list[tuple[str, str, int]] = []
    for local_path, name in local_files:
        if not local_path.is_file():
            raise FileNotFoundError(f"Missing binary to stage: {local_path}")
        digest = sha256_file(local_path)
        size = local_path.stat().st_size
        harness.push_file(local_path, name)
        manifest.append((name, digest, size))

    if not manifest:
        return {"staged_count": 0, "downloaded": 0, "cached": 0}

    entries_ps = "\n".join(
        f"    {ps_quote(f'{name}|{digest}|{size}')}" for name, digest, size in manifest
    )
    ps = f"""
$ErrorActionPreference = 'Stop'
try {{ [Console]::OutputEncoding = [Text.Encoding]::UTF8 }} catch {{ }}
function Emit([string]$s) {{ [Console]::WriteLine($s) }}
try {{
    $dstDir = {ps_quote(guest_dir)}
    New-Item -ItemType Directory -Force -Path $dstDir | Out-Null
    $sha = New-Object Security.Cryptography.SHA256Managed
    $files = @(
{entries_ps}
    )
    $downloaded = 0
    $cached = 0
    foreach ($entry in $files) {{
        $toks = $entry.Split('|')
        $name = $toks[0]
        $wantSha = $toks[1].ToLower()
        $wantSz = [int64]$toks[2]
        $dst = Join-Path $dstDir $name
        $match = $false
        if (Test-Path -LiteralPath $dst) {{
            $fi = Get-Item -LiteralPath $dst
            if ($fi.Length -eq $wantSz) {{
                $fs = [IO.File]::OpenRead($dst)
                try {{
                    $got = ([BitConverter]::ToString($sha.ComputeHash($fs)) -replace '-', '').ToLower()
                }} finally {{
                    $fs.Dispose()
                }}
                if ($got -eq $wantSha) {{ $match = $true }}
            }}
        }}
        if ($match) {{
            $cached++
            Emit ('CACHED=' + $name)
        }} else {{
            $wc = New-Object Net.WebClient
            try {{
                $wc.DownloadFile(('http://10.0.2.2:8765/f/' + $name), $dst)
            }} finally {{
                $wc.Dispose()
            }}
            $downloaded++
            Emit ('DOWNLOADED=' + $name)
        }}
    }}
    Emit ('STAGE_SUMMARY=' + $downloaded + ',' + $cached)
    exit 0
}} catch {{
    Emit ('STAGE_ERROR=' + ($_.Exception.Message -replace '[\\r\\n]+', ' '))
    exit 1
}}
"""
    res = harness.exec_ps(ps, timeout=180.0)
    if int(res.get("exit_code") or 0) != 0:
        raise RuntimeError(f"Guest file staging failed rc={res.get('exit_code')}: {res.get('output', '')[:600]}")

    dl = cached = 0
    saw_summary = False
    for line in (res.get("output") or "").splitlines():
        if line.startswith("STAGE_SUMMARY="):
            parts = line.split("=", 1)[1].split(",")
            if len(parts) == 2:
                dl, cached = int(parts[0]), int(parts[1])
                saw_summary = True
    if not saw_summary or (dl + cached) != len(manifest):
        raise RuntimeError(
            f"Guest file staging incomplete (expected {len(manifest)}, got dl={dl} cached={cached}): "
            f"{res.get('output', '')[:600]}"
        )
    return {"staged_count": len(manifest), "downloaded": dl, "cached": cached}


def run_guest_exe_isolated(
    harness: Win7Harness,
    *,
    guest_exe: str,
    arg_list: str,
    work_dir: str,
    env_vars: dict[str, str],
    timeout_sec: float,
    run_tag: str,
    evidence_logs_dir: Path,
    extra_upload_files: list[tuple[str, str]] | None = None,
    upload_png_dir: tuple[str, str] | None = None,
) -> dict[str, Any]:
    """Run a guest EXE with deadlock-free file redirection, strict timeout, and relay log upload."""
    uid = uuid.uuid4().hex[:8]
    out_up_name = f"vag_{uid}_{run_tag}_stdout.log"
    err_up_name = f"vag_{uid}_{run_tag}_stderr.log"

    env_lines = "\n".join(f"$env:{k} = {ps_quote(v)}" for k, v in env_vars.items())
    extra_uploads_ps = ""
    for gpath, upname in (extra_upload_files or []):
        extra_uploads_ps += f"""
if (Test-Path -LiteralPath {ps_quote(gpath)}) {{
    if (Upload-File {ps_quote(gpath)} {ps_quote(upname)}) {{
        Emit ('VAG_EXTRA_UPLOADED=' + {ps_quote(upname)})
    }}
}}
"""
    png_upload_ps = ""
    if upload_png_dir is not None:
        gdir, prefix = upload_png_dir
        png_upload_ps = f"""
if (Test-Path -LiteralPath {ps_quote(gdir)}) {{
    Get-ChildItem -LiteralPath {ps_quote(gdir)} -Filter '*.png' -ErrorAction SilentlyContinue | ForEach-Object {{
        $upn = {ps_quote(prefix)} + $_.Name
        if (Upload-File $_.FullName $upn) {{
            Emit ('VAG_DIFF_PNG=' + $upn + '|' + $_.Name)
        }}
    }}
}}
"""

    timeout_ms = max(1000, int(timeout_sec * 1000))
    ps = f"""
$ErrorActionPreference = 'Stop'
try {{ [Console]::OutputEncoding = [Text.Encoding]::UTF8 }} catch {{ }}
function Emit([string]$s) {{ [Console]::WriteLine($s) }}
$base = 'http://10.0.2.2:8765'
function Upload-File([string]$src, [string]$rname) {{
    try {{
        if (-not (Test-Path -LiteralPath $src)) {{ return $true }}
        $len = (Get-Item -LiteralPath $src).Length
        if ($len -eq 0) {{ return $true }}
        $bytes = [IO.File]::ReadAllBytes($src)
        $wc = New-Object Net.WebClient
        try {{
            $wc.UploadData(($base + '/up?name=' + [Uri]::EscapeDataString($rname)), 'POST', $bytes) | Out-Null
            return $true
        }} finally {{
            $wc.Dispose()
        }}
    }} catch {{
        Emit ('VAG_UPLOAD_ERR=' + $rname + ':' + ($_.Exception.Message -replace '[\\r\\n]+', ' '))
        return $false
    }}
}}

$logDir = Join-Path {ps_quote(work_dir)} 'logs'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$outFile = Join-Path $logDir {ps_quote(run_tag + '_stdout.log')}
$errFile = Join-Path $logDir {ps_quote(run_tag + '_stderr.log')}
if (Test-Path -LiteralPath $outFile) {{ Remove-Item -LiteralPath $outFile -Force -ErrorAction SilentlyContinue }}
if (Test-Path -LiteralPath $errFile) {{ Remove-Item -LiteralPath $errFile -Force -ErrorAction SilentlyContinue }}

{env_lines}

$rc = -1
$timedOut = $false
$launchErr = ''
$sw = [Diagnostics.Stopwatch]::StartNew()
try {{
    $p = Start-Process -FilePath {ps_quote(guest_exe)} -ArgumentList {ps_quote(arg_list)} -WorkingDirectory {ps_quote(work_dir)} -NoNewWindow -PassThru -RedirectStandardOutput $outFile -RedirectStandardError $errFile
    $null = $p.Handle
    $exited = $p.WaitForExit({timeout_ms})
    if (-not $exited) {{
        $timedOut = $true
        try {{ & taskkill.exe /F /T /PID $p.Id 2>&1 | Out-Null }} catch {{ try {{ $p.Kill() }} catch {{}} }}
        try {{ $p.WaitForExit(5000) | Out-Null }} catch {{}}
        $rc = -1
    }} else {{
        $rc = [int]$p.ExitCode
    }}
}} catch {{
    $launchErr = ($_.Exception.Message -replace '[\\r\\n]+', ' ')
}}
$sw.Stop()

$outBytes = if (Test-Path -LiteralPath $outFile) {{ (Get-Item -LiteralPath $outFile).Length }} else {{ 0 }}
$errBytes = if (Test-Path -LiteralPath $errFile) {{ (Get-Item -LiteralPath $errFile).Length }} else {{ 0 }}
$outOk = Upload-File $outFile {ps_quote(out_up_name)}
$errOk = Upload-File $errFile {ps_quote(err_up_name)}
{extra_uploads_ps}
{png_upload_ps}
Emit ('VAG_RUN_RC=' + $rc)
Emit ('VAG_RUN_TIMED_OUT=' + $timedOut)
Emit ('VAG_RUN_DURATION_MS=' + $sw.ElapsedMilliseconds)
Emit ('VAG_RUN_STDOUT_BYTES=' + $outBytes)
Emit ('VAG_RUN_STDERR_BYTES=' + $errBytes)
Emit ('VAG_RUN_STDOUT_OK=' + $outOk)
Emit ('VAG_RUN_STDERR_OK=' + $errOk)
if ($launchErr) {{ Emit ('VAG_RUN_LAUNCH_ERR=' + $launchErr) }}
"""
    res = harness.exec_ps(ps, timeout=timeout_sec + 60.0)
    kv: dict[str, str] = {}
    extra_uploaded: set[str] = set()
    diff_png_pairs: list[tuple[str, str]] = []
    for raw_line in (res.get("output") or "").splitlines():
        line = raw_line.strip()
        if line.startswith("VAG_EXTRA_UPLOADED="):
            extra_uploaded.add(line.split("=", 1)[1])
        elif line.startswith("VAG_DIFF_PNG="):
            val = line.split("=", 1)[1]
            if "|" in val:
                upn, orig = val.split("|", 1)
                diff_png_pairs.append((upn, orig))
        elif line.startswith("VAG_RUN_") and "=" in line:
            k, v = line.split("=", 1)
            kv[k] = v

    up_dir = harness.share_dir / "up"
    evidence_logs_dir.mkdir(parents=True, exist_ok=True)
    stdout_dst = evidence_logs_dir / f"{run_tag}.stdout.log"
    stderr_dst = evidence_logs_dir / f"{run_tag}.stderr.log"

    stdout_text = ""
    stderr_text = ""
    up_out = up_dir / out_up_name
    if up_out.is_file():
        shutil.copyfile(up_out, stdout_dst)
        stdout_text = stdout_dst.read_text(encoding="utf-8", errors="replace")
        up_out.unlink(missing_ok=True)
    up_err = up_dir / err_up_name
    if up_err.is_file():
        shutil.copyfile(up_err, stderr_dst)
        stderr_text = stderr_dst.read_text(encoding="utf-8", errors="replace")
        up_err.unlink(missing_ok=True)

    return {
        "exit_code": int(kv.get("VAG_RUN_RC", "-1")),
        "timed_out": kv.get("VAG_RUN_TIMED_OUT", "false").lower() == "true",
        "duration_ms": int(kv.get("VAG_RUN_DURATION_MS", "0") or 0),
        "launch_error": kv.get("VAG_RUN_LAUNCH_ERR") or None,
        "stdout_text": stdout_text,
        "stderr_text": stderr_text,
        "stdout_log": str(stdout_dst),
        "stderr_log": str(stderr_dst),
        "extra_uploaded": extra_uploaded,
        "diff_png_pairs": diff_png_pairs,
    }


# ---------------------------------------------------------------------------
# Backend Environment & Session Verification Helpers
# ---------------------------------------------------------------------------

def resolve_d3dmetal_framework(explicit: Path | None) -> Path | None:
    """Resolve D3DMetal.framework path from CLI flag or standard env vars."""
    if explicit is not None:
        return explicit
    for var in ("VAG_D3DMETAL_FRAMEWORK_PATH", "D3DMETAL_FRAMEWORK_PATH"):
        val = (os.environ.get(var) or "").strip()
        if val:
            return Path(val)
    return None


def build_vm_backend_env(backend: str, d3dmetal_framework: Path | None) -> dict[str, str]:
    """Build host env vars for VM launch / harness backend selection."""
    env: dict[str, str] = {
        "VIM_NEPTUNE_BACKEND": backend,
        "NPT_BACKEND": backend,
    }
    if backend == "d3dmetal" and d3dmetal_framework is not None:
        fw_str = str(d3dmetal_framework)
        env["VAG_D3DMETAL_FRAMEWORK_PATH"] = fw_str
        env["D3DMETAL_FRAMEWORK_PATH"] = fw_str
    return env


def build_layer0_command(
    *,
    host_bin: Path,
    backend: str,
    json_out: Path,
    host_lib: Path | None = None,
    d3dmetal_framework: Path | None = None,
    default_d3dmetal_lib: Path = DEFAULT_D3DMETAL_HOST_LIB,
) -> tuple[list[str], dict[str, str]]:
    """Construct Layer 0 npt_backend_test command and backend environment."""
    cmd = [str(host_bin)]
    if host_lib is not None:
        cmd += ["--lib", str(host_lib)]
    elif backend == "d3dmetal" and default_d3dmetal_lib.is_file():
        cmd += ["--lib", str(default_d3dmetal_lib)]
    else:
        cmd += ["--backend", backend]

    if d3dmetal_framework is not None:
        cmd += ["--d3dmetal-framework", str(d3dmetal_framework)]
    cmd += ["--json", str(json_out)]

    extra_env = build_vm_backend_env(backend, d3dmetal_framework)
    return cmd, extra_env


RE_SESSION_BACKEND_D3DMETAL = re.compile(
    r"(?:Neptune backend:\s*d3dmetal\b|NPT_BACKEND_D3DMETAL|libd3dmetal-native\.dylib|\bdmn_[A-Za-z0-9_]+\b)",
    re.IGNORECASE,
)
RE_SESSION_BACKEND_DXMT = re.compile(
    r"(?:Neptune backend:\s*dxmt\b|NPT_BACKEND_DXMT|libdxmt-native\.dylib|\bdxmt_[A-Za-z0-9_]+\b)",
    re.IGNORECASE,
)
RE_SESSION_WA_FLAGS = re.compile(r"workaround_flags\s*[=:]\s*(0x[0-9a-fA-F]+|\d+)", re.IGNORECASE)
RE_SESSION_ABI_VER = re.compile(r"directx-native\s+ABI\s*(?:v(?:ersion)?\s*)?[=:]?\s*(\d+)", re.IGNORECASE)


def detect_session_backend(session_log_text: str) -> dict[str, Any]:
    """Detect which Neptune host backend (dxmt vs d3dmetal) the running VM actually loaded."""
    detected = "unknown"
    matched_tags: list[str] = []
    wa_flags: str | None = None
    abi_version: int | None = None

    for raw_line in session_log_text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        m_wa = RE_SESSION_WA_FLAGS.search(line)
        if m_wa:
            wa_flags = m_wa.group(1)
        m_abi = RE_SESSION_ABI_VER.search(line)
        if m_abi:
            try:
                abi_version = int(m_abi.group(1))
            except ValueError:
                pass
        if RE_SESSION_BACKEND_D3DMETAL.search(line):
            detected = "d3dmetal"
            m = RE_SESSION_BACKEND_D3DMETAL.search(line)
            if m and m.group(0) not in matched_tags:
                matched_tags.append(m.group(0))
        elif RE_SESSION_BACKEND_DXMT.search(line):
            detected = "dxmt"
            m = RE_SESSION_BACKEND_DXMT.search(line)
            if m and m.group(0) not in matched_tags:
                matched_tags.append(m.group(0))

    return {
        "detected": detected,
        "markers": matched_tags[:8],
        "workaround_flags": wa_flags,
        "abi_version": abi_version,
    }


# ---------------------------------------------------------------------------
# Layer 0 Execution
# ---------------------------------------------------------------------------

def run_layer0_suite(
    *,
    host_bin: Path,
    backend: str,
    mtl_debug: bool,
    evidence_dir: Path,
    host_lib: Path | None = None,
    d3dmetal_framework: Path | None = None,
    timeout_sec: float = 120.0,
) -> dict[str, Any]:
    """Execute Layer 0 host native backend gate (normal + optional MTL_DEBUG_LAYER=1)."""
    if not host_bin.is_file():
        raise FileNotFoundError(
            f"Layer 0 binary not found: {host_bin}. Build it with Source/probes/win7-d3d/host-native/build.sh"
        )

    logs_dir = evidence_dir / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)

    def _invoke(mode_name: str, extra_env: dict[str, str], json_out: Path) -> dict[str, Any]:
        cmd, backend_env = build_layer0_command(
            host_bin=host_bin,
            backend=backend,
            json_out=json_out,
            host_lib=host_lib,
            d3dmetal_framework=d3dmetal_framework,
        )

        env = os.environ.copy()
        env.update(backend_env)
        env.update(extra_env)
        t0 = time.monotonic()
        proc = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=timeout_sec)
        dur_ms = int((time.monotonic() - t0) * 1000)
        (logs_dir / f"layer0_{mode_name}.stdout.log").write_text(proc.stdout, encoding="utf-8")
        (logs_dir / f"layer0_{mode_name}.stderr.log").write_text(proc.stderr, encoding="utf-8")
        parsed = parse_layer0_result(json_out, proc.stdout, proc.stderr, proc.returncode, dur_ms)
        parsed["command"] = cmd
        parsed["raw_stdout_stderr"] = proc.stdout + "\n" + proc.stderr
        return parsed

    normal = _invoke("normal", {}, evidence_dir / "layer0.json")
    result: dict[str, Any] = {
        "ran": True,
        "backend": backend,
        "binary": str(host_bin),
        "normal": {k: v for k, v in normal.items() if k != "raw_stdout_stderr"},
        "mtl_debug": None,
        "mtl_debug_raw_log": "",
    }

    if mtl_debug:
        md = _invoke("mtl_debug", {"MTL_DEBUG_LAYER": "1"}, evidence_dir / "layer0_mtl_debug.json")
        crc_mismatches: list[str] = []
        for k, v in normal.get("crcs", {}).items():
            mv = md.get("crcs", {}).get(k)
            if mv is not None and mv != v:
                crc_mismatches.append(f"{k}: normal={v} vs mtl_debug={mv}")
        md_clean = {k: v for k, v in md.items() if k != "raw_stdout_stderr"}
        md_clean["crc_mismatches"] = crc_mismatches
        result["mtl_debug"] = md_clean
        result["mtl_debug_raw_log"] = md["raw_stdout_stderr"]

    return result


# ---------------------------------------------------------------------------
# Wine Filter & Execution Plan Helpers
# ---------------------------------------------------------------------------

def build_wine_execution_plan(
    arches: list[str],
    wine_filter: str | None,
    include_warp: bool,
    single_threaded: bool,
    wine_exclude: str | None = None,
) -> list[dict[str, Any]]:
    """Build ordered list of Wine module runs respecting arch compatibility, --wine-filter, and --exclude-wine."""
    allowed_suites: set[str] | None = None
    allowed_pairs: set[tuple[str, str]] | None = None
    if wine_filter:
        allowed_suites = set()
        allowed_pairs = set()
        for tok in [t.strip().lower() for t in wine_filter.split(",") if t.strip()]:
            if ":" in tok:
                s_name, m_name = tok.split(":", 1)
                allowed_pairs.add((s_name.strip(), m_name.strip()))
            else:
                allowed_suites.add(tok)

    excluded_suites: set[str] = set()
    excluded_pairs: set[tuple[str, str]] = set()
    if wine_exclude:
        for tok in [t.strip().lower() for t in wine_exclude.split(",") if t.strip()]:
            if ":" in tok:
                s_name, m_name = tok.split(":", 1)
                excluded_pairs.add((s_name.strip(), m_name.strip()))
            else:
                excluded_suites.add(tok)

    plan: list[dict[str, Any]] = []
    for arch in arches:
        pe_arch = logical_to_pe_arch(arch)
        for spec in WINE_SUITE_MATRIX:
            if pe_arch not in spec.pe_arches:
                continue
            for mod in spec.modules:
                if allowed_suites is not None:
                    if spec.suite not in allowed_suites and (spec.suite, mod) not in (allowed_pairs or set()):
                        continue
                if spec.suite in excluded_suites or (spec.suite, mod) in excluded_pairs:
                    continue
                plan.append(
                    {
                        "key": f"{arch}/{spec.suite}/{mod}",
                        "arch": arch,
                        "pe_arch": pe_arch,
                        "suite": spec.suite,
                        "module": mod,
                        "exe": spec.exe_name(pe_arch),
                        "run_warp": bool(include_warp and spec.supports_warp),
                        "pass_single_flag": bool(single_threaded and spec.supports_single),
                    }
                )
    return plan


# ---------------------------------------------------------------------------
# Markdown Scorecard Renderer
# ---------------------------------------------------------------------------

def render_report_markdown(report: dict[str, Any]) -> str:
    lines: list[str] = []
    hg = report.get("health_gate") or {}
    diff = report.get("baseline_diff")
    env = report.get("environment") or {}
    guest = env.get("guest") or {}

    overall_ok = bool(hg.get("passed", True))
    l0 = report.get("layer0") or {}
    if l0.get("ran"):
        if (l0.get("normal") or {}).get("failed", 0) > 0:
            overall_ok = False
        if isinstance(l0.get("mtl_debug"), dict) and l0["mtl_debug"].get("failed", 0) > 0:
            overall_ok = False
    if isinstance(diff, dict) and (diff.get("summary") or {}).get("new_failures", 0) > 0:
        overall_ok = False

    lines.append("# DirectX Conformance & Regression Scorecard")
    lines.append("")
    lines.append(f"- **Timestamp**: `{report.get('timestamp')}`")
    lines.append(f"- **Backend**: `{report.get('backend')}`")
    lines.append(f"- **Suites**: `{','.join(report.get('suites_requested') or [])}`")
    lines.append(f"- **Arches**: `{','.join(report.get('arches_requested') or [])}`")
    lines.append(f"- **WARP Reference**: `{report.get('include_warp')}` | **MTL Debug**: `{report.get('mtl_debug')}`")
    if guest:
        lines.append(
            f"- **Guest**: `{guest.get('caption', '?')}` (`{guest.get('version', '?')}` SP{guest.get('sp', '?')}, "
            f"`{guest.get('os_arch', '?')}`), GPU=`{guest.get('gpu_name', '?')}`, Driver=`{guest.get('gpu_driver', '?')}`"
        )
    lines.append(f"- **Evidence Dir**: `{report.get('evidence_dir')}`")
    lines.append(f"- **Gate Verdict**: **{'PASS' if overall_ok else 'FAIL'}**")
    lines.append("")

    # Health Gate
    lines.append("## Mandatory Health Gate")
    lines.append("")
    counts = hg.get("counts") or {}
    lines.append("| Check | Count | Status |")
    lines.append("|---|---:|---|")
    for label, key in (
        ("Host `session.log` crashes / signals", "session_crashes"),
        ("Metal API validation errors", "metal_validation_errors"),
        ("Host `com1.log` KMD fatal/bugcheck", "kmd_fatals"),
        ("Host `com1.log` unexpected `TR_STUB`", "tr_stub_events"),
        ("Win7 Display TDR (`EventID 4101`)", "tdr_4101_events"),
        ("Win7 Application Error (`EventID 1000`)", "app_crash_1000_events"),
        ("New Guest WER Dumps", "new_wer_dumps"),
    ):
        c = int(counts.get(key, 0))
        lines.append(f"| {label} | {c} | {'PASS' if c == 0 else 'FAIL'} |")
    if hg.get("violations"):
        lines.append("")
        lines.append("### Health Gate Violations")
        for v in hg["violations"]:
            lines.append(f"- **{v['category']}**: {v['message']}")
            for s in (v.get("samples") or [])[:5]:
                lines.append(f"  - `{s}`")
    lines.append("")

    # Layer 0
    if l0.get("ran"):
        lines.append("## Layer 0 — Host Native Backend Gate (`npt_backend_test`)")
        lines.append("")
        lines.append("| Mode | Exit | Passed | Failed | Skipped | Metal Validation Errs | Duration |")
        lines.append("|---|---:|---:|---:|---:|---:|---:|")
        for mode in ("normal", "mtl_debug"):
            sub = l0.get(mode)
            if isinstance(sub, dict):
                lines.append(
                    f"| `{mode}` | {sub.get('exit_code')} | {sub.get('passed')} | {sub.get('failed')} | "
                    f"{sub.get('skipped')} | {len(sub.get('metal_validation_errors') or [])} | "
                    f"{sub.get('duration_ms', 0)} ms |"
                )
        crcs = (l0.get("normal") or {}).get("crcs") or {}
        if crcs:
            lines.append("")
            lines.append("CRCs: " + ", ".join(f"`{k}={v}`" for k, v in crcs.items()))
        lines.append("")

    # Layer 1 (Wine)
    wine = report.get("wine") or {}
    if wine.get("ran"):
        lines.append("## Layer 1 — Wine-11.0 DirectX Conformance")
        lines.append("")
        lines.append(
            "| Arch | Suite | Module | Executed | Failed (HAL) | Skipped | Todo | Flaky | "
            "HAL_ONLY (locs/cnt) | WIN7_OS_EXP (locs/cnt) | WARP Fail | Status | Time |"
        )
        lines.append("|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|---:|")
        for mod_key, mod in (wine.get("modules") or {}).items():
            hal = mod.get("hal") or {}
            warp = mod.get("warp")
            cls = mod.get("classification") or {}
            if hal.get("timed_out"):
                status = "TIMEOUT"
            elif hal.get("launch_error"):
                status = "LAUNCH_ERR"
            elif hal.get("crashed"):
                status = f"CRASH({(hal.get('crashes') or [{}])[0].get('code', '?')})"
            elif not hal.get("summary_found"):
                status = "NO_SUMMARY"
            elif hal.get("failed", 0) == 0:
                status = "PASS"
            else:
                status = "FAIL"

            if cls.get("has_warp_oracle"):
                hal_only_str = f"{cls.get('hal_only_locations', 0)} / {cls.get('hal_only_assertions', 0)}"
                win7_str = f"{cls.get('win7_os_expected_locations', 0)} / {cls.get('win7_os_expected_assertions', 0)}"
                warp_str = str(warp.get("failed", 0)) if isinstance(warp, dict) else "-"
            else:
                hal_only_str = f"n/a ({cls.get('unclassified_locations', 0)} locs)"
                win7_str = "n/a"
                warp_str = "n/a"

            lines.append(
                f"| `{mod['arch']}` | `{mod['suite']}` | `{mod['module']}` | "
                f"{hal.get('executed', 0)} | {hal.get('failed', 0)} | {hal.get('skipped', 0)} | "
                f"{hal.get('todo', 0)} | {hal.get('flaky', 0)} | "
                f"{hal_only_str} | {win7_str} | {warp_str} | {status} | "
                f"{hal.get('duration_ms', 0) / 1000.0:.1f}s |"
            )

        totals = wine.get("totals") or {}
        if totals:
            lines.append("")
            lines.append(
                f"**Wine Totals**: executed={totals.get('executed', 0)}, failed={totals.get('failed', 0)}, "
                f"skipped={totals.get('skipped', 0)}, "
                f"HAL_ONLY_FAIL={totals.get('hal_only_locations', 0)} locs ({totals.get('hal_only_assertions', 0)} asserts), "
                f"WIN7_OS_EXPECTED={totals.get('win7_os_expected_locations', 0)} locs "
                f"({totals.get('win7_os_expected_assertions', 0)} asserts), "
                f"crashes={totals.get('crashes', 0)}, timeouts={totals.get('timeouts', 0)}."
            )

        # Top actionable failure hotspots (HAL_ONLY_FAIL or UNCLASSIFIED)
        hotspots: list[tuple[int, str, str, str, str]] = []
        for mod_key, mod in (wine.get("modules") or {}).items():
            hal = mod.get("hal") or {}
            for loc, fentry in (hal.get("failures") or {}).items():
                tag = fentry.get("warp_tag", "UNCLASSIFIED")
                if tag in ("HAL_ONLY_FAIL", "UNCLASSIFIED"):
                    sample = (fentry.get("samples") or [""])[0].replace("|", "\\|")[:120]
                    hotspots.append((int(fentry.get("count", 1)), mod_key, loc, tag, sample))
        if hotspots:
            hotspots.sort(key=lambda x: (-x[0], x[1], x[2]))
            lines.append("")
            lines.append("### Top Actionable Wine Failure Hotspots (`HAL_ONLY_FAIL` / Unclassified)")
            lines.append("")
            lines.append("| Count | Module | Location | Tag | Sample Message |")
            lines.append("|---:|---|---|---|---|")
            for cnt, mk, loc, tag, samp in hotspots[:25]:
                lines.append(f"| {cnt} | `{mk}` | `{loc}` | `{tag}` | `{samp}` |")
        lines.append("")

    # Layer 2 (Pixel)
    pixel = report.get("pixel") or {}
    if pixel.get("ran"):
        lines.append("## Layer 2 — Pixel-Differential Suite (`vag-dxtest`)")
        lines.append("")
        lines.append("| Arch | Suite | Test | Oracle | Status | MaxDiff | MismatchPx | Diff PNG | Detail |")
        lines.append("|---|---|---|---|---|---:|---:|---|---|")
        for arch, pdata in (pixel.get("arches") or {}).items():
            if pdata.get("crashed") or pdata.get("timed_out") or pdata.get("launch_error"):
                lines.append(
                    f"> **WARNING (`{arch}`)**: `vag_dxtest` exited abnormally "
                    f"(rc={pdata.get('exit_code')}, crashed={pdata.get('crashed')}, "
                    f"crash_code={pdata.get('crash_code')}, timed_out={pdata.get('timed_out')}, "
                    f"launch_error={pdata.get('launch_error')})"
                )
                lines.append("")
            for t in pdata.get("tests") or []:
                md = "-" if t.get("max_diff") is None else str(t["max_diff"])
                mm = (
                    str(t["mismatch_pixels"])
                    if t.get("mismatch_pixels") is not None
                    else (f"{t['diff_pct']}%" if t.get("diff_pct") is not None else "-")
                )
                png = f"`{t['diff_png']}`" if t.get("diff_png") else "-"
                detail = str(t.get("detail") or "").replace("|", "\\|")[:100]
                lines.append(
                    f"| `{arch}` | `{t.get('suite', '')}` | `{t.get('name', '')}` | `{t.get('oracle', '')}` | "
                    f"**{t.get('status', '')}** | {md} | {mm} | {png} | {detail} |"
                )
        lines.append("")

    # Baseline Diff
    if isinstance(diff, dict):
        ds = diff.get("summary") or {}
        lines.append("## Baseline Diff")
        lines.append("")
        lines.append(f"- **Baseline**: `{diff.get('baseline_path')}`")
        lines.append(
            f"- **NEW_FAILURES (Regressions)**: **{ds.get('new_failures', 0)}** | "
            f"**NEW_PASSES (Fixes)**: **{ds.get('new_passes', 0)}** | "
            f"**UNCHANGED_FAILURES**: {ds.get('unchanged_failures', 0)}"
        )
        if diff.get("new_failures"):
            lines.append("")
            lines.append("### NEW_FAILURES (Regressions)")
            for item in diff["new_failures"][:50]:
                lines.append(f"- `{item['id']}` — {item.get('sample') or item.get('detail') or ''}")
        if diff.get("new_passes"):
            lines.append("")
            lines.append("### NEW_PASSES (Fixes)")
            for item in diff["new_passes"][:50]:
                lines.append(f"- `{item['id']}`")
        lines.append("")

    return "\n".join(lines).rstrip() + "\n"


# ---------------------------------------------------------------------------
# Built-in Self-Test Suite (--self-test)
# ---------------------------------------------------------------------------

def run_self_test() -> int:
    """Unit-test Wine stdout parser, WARP classifier, health-gate scanner, and baseline differ."""
    failures: list[str] = []

    def check(cond: bool, msg: str) -> None:
        if not cond:
            failures.append(msg)

    # 1. Wine stdout parser: normal + child summary + todo failure + flaky + skip + exit 255 cap
    sample_hal = "\r\n".join(
        [
            "0a10:d3d11: 3 tests executed (0 marked as todo, 0 as flaky, 0 failures), 0 skipped.",
            "d3d11.c:1042: Test failed: Got unexpected hr 0x80070057.",
            "d3d11.c:1042: Test failed: Got unexpected hr 0x80070057.",
            "d3d11.c:2088:0.412 Test failed: texture_test: Got color 0xff0000ff, expected 0xff00ff00.",
            "d3d11.c:3100: Test succeeded inside todo block: expected failure passed",
            "d3d11.c:3200: Test marked flaky: timing sensitive",
            "d3d11.c:3300: Tests skipped: D3D11.1 not supported on Win7.",
            "0b20:d3d11: Silenced 1 todos, 42 skips and 5 traces.",
            "0b20:d3d11: 40000 tests executed (2 marked as todo, 1 as flaky, 310 failures), 12 skipped.",
        ]
    )
    parsed_hal = parse_wine_output(sample_hal, expected_module="d3d11", exit_code=255, duration_ms=5432)
    check(parsed_hal["summary_found"] is True, "summary_found should be True")
    check(parsed_hal["executed"] == 40000, f"expected 40000 executed (parent, not child), got {parsed_hal['executed']}")
    check(parsed_hal["failed"] == 310, f"expected 310 failed (uncapped), got {parsed_hal['failed']}")
    check(parsed_hal["exit_code_saturated"] is True, "exit_code_saturated should be True when rc==255 and failed>255")
    check(parsed_hal["skipped"] == 12, f"expected 12 skipped, got {parsed_hal['skipped']}")
    check(len(parsed_hal["child_summaries"]) == 1, f"expected 1 child summary, got {parsed_hal['child_summaries']}")
    check("d3d11.c:1042" in parsed_hal["failures"], "missing d3d11.c:1042")
    check(parsed_hal["failures"]["d3d11.c:1042"]["count"] == 2, "d3d11.c:1042 count should be 2")
    check("d3d11.c:2088" in parsed_hal["failures"], "missing d3d11.c:2088 with elapsed time")
    check("d3d11.c:3100[todo]" in parsed_hal["failures"], "missing todo failure key")
    check(parsed_hal["silenced"] == {"todos": 1, "skips": 42, "traces": 5}, f"silenced mismatch: {parsed_hal['silenced']}")

    # 1b. SEH crash parsing + relative path normalization (e.g. ../../d3dcompiler_43/tests/reflection.c)
    sample_crash = "\n".join(
        [
            "../../d3dcompiler_43/tests/reflection.c:512: Test failed: bad reflection",
            "../../d3dcompiler_43/tests/reflection.c:515: this is the last test seen before the exception",
            "12ab:reflection: unhandled exception c0000005 at 000007FEF1234560",
        ]
    )
    parsed_crash = parse_wine_output(sample_crash, expected_module="reflection", exit_code=1)
    check(parsed_crash["crashed"] is True, "crashed should be True on SEH unhandled exception")
    check(parsed_crash["crashes"][0]["code"] == "c0000005", f"wrong crash code: {parsed_crash['crashes']}")
    check(
        parsed_crash["crashes"][0]["last_test"] == {"file": "reflection.c", "line": 515},
        f"wrong last_test: {parsed_crash['crashes']}",
    )
    check("reflection.c:512" in parsed_crash["failures"], "relative path should normalize to reflection.c:512")

    # 1c. Singular failure summary line ("1 failure") and 5-hex-digit PID
    sample_single = "1a2b3:dxgi: 100 tests executed (0 marked as todo, 0 as flaky, 1 failure), 0 skipped.\n"
    parsed_single = parse_wine_output(sample_single, expected_module="dxgi", exit_code=1)
    check(parsed_single["summary_found"] and parsed_single["failed"] == 1, "singular '1 failure' + 5-hex PID failed")

    # 2. WARP diff classifier
    sample_warp = "\n".join(
        [
            "d3d11.c:1042: Test failed: Got unexpected hr 0x80070057.",
            "d3d11.c:9999: Test failed: WARP-only quirk.",
            "0c30:d3d11: 40000 tests executed (0 marked as todo, 0 as flaky, 2 failures), 12 skipped.",
        ]
    )
    parsed_warp = parse_wine_output(sample_warp, expected_module="d3d11", exit_code=2)
    cls = classify_hal_vs_warp(parsed_hal, parsed_warp)
    check(cls["has_warp_oracle"] is True, "has_warp_oracle should be True")
    check(parsed_hal["failures"]["d3d11.c:1042"]["warp_tag"] == "WIN7_OS_EXPECTED", "1042 should be WIN7_OS_EXPECTED")
    check(parsed_hal["failures"]["d3d11.c:2088"]["warp_tag"] == "HAL_ONLY_FAIL", "2088 should be HAL_ONLY_FAIL")
    check(parsed_hal["failures"]["d3d11.c:3100[todo]"]["warp_tag"] == "HAL_ONLY_FAIL", "3100[todo] should be HAL_ONLY_FAIL")
    check(parsed_warp["failures"]["d3d11.c:9999"]["warp_tag"] == "WARP_ONLY_FAIL", "9999 should be WARP_ONLY_FAIL")
    check(cls["win7_os_expected_locations"] == 1 and cls["win7_os_expected_assertions"] == 2, f"bad win7 cls: {cls}")
    check(cls["hal_only_locations"] == 2 and cls["hal_only_assertions"] == 2, f"bad hal_only cls: {cls}")
    check(cls["warp_only_locations"] == 1, f"bad warp_only cls: {cls}")

    # 3. Health-gate scanner (clean vs dirty)
    hg_clean = evaluate_health_gate(
        session_log_text="Metal API Validation Enabled\nvirgl_render_server ready\n",
        com1_log_text="DriverEntry ok\nStartDevice ok\n",
        layer0_mtl_debug_text="Metal API Validation Enabled\n[PASS] draw_basic\n",
    )
    check(hg_clean["passed"] is True, f"clean health gate should pass: {hg_clean}")

    hg_dirty = evaluate_health_gate(
        session_log_text=(
            "worker 42 DIED on signal 11 (SIGSEGV)\n"
            "-[MTLDebugRenderCommandEncoder validateCommonDrawErrors:]: failed assertion `Vertex buffer missing`\n"
        ),
        com1_log_text="triton: TR_STUB pfnComposeRects called\ntriton: TR_STUB pfnComposeRects called\n",
        eventlog_tdr_4101=[{"index": 99, "time": "2026-12-15T00:00:00Z", "source": "Display", "event_id": 4101, "message": "Display driver viogpu3d stopped responding"}],
        eventlog_app_crash_1000=[{"index": 100, "time": "2026-12-15T00:00:01Z", "source": "Application Error", "event_id": 1000, "message": "Faulting application name: dwm.exe"}],
        new_wer_dumps=[r"C:\ProgramData\Microsoft\Windows\WER\ReportQueue\AppCrash_dwm.exe_123"],
    )
    check(hg_dirty["passed"] is False, "dirty health gate must fail")
    cats = {v["category"] for v in hg_dirty["violations"]}
    for expected_cat in ("session_crash", "metal_validation", "com1_tr_stub", "eventlog_tdr_4101", "eventlog_app_crash_1000", "wer_dump"):
        check(expected_cat in cats, f"missing health violation category {expected_cat} in {cats}")

    # 4. Baseline differ (scoped diff, regression, fix, unchanged, filtered subset)
    baseline_rep = {
        "layer0": {"ran": True, "normal": {"exit_code": 0, "failing_tests": []}, "mtl_debug": {"exit_code": 0, "failing_tests": []}},
        "wine": {
            "ran": True,
            "modules": {
                "x64/d3d9/visual": {
                    "arch": "x64", "suite": "d3d9", "module": "visual",
                    "hal": {
                        "summary_found": True, "timed_out": False, "crashes": [], "launch_error": None,
                        "failures": {
                            "visual.c:100": {"file": "visual.c", "line": 100, "kind": "failed", "count": 1, "samples": ["old bug"]},
                            "visual.c:200": {"file": "visual.c", "line": 200, "kind": "failed", "count": 1, "samples": ["to fix"]},
                        },
                    },
                },
                "x64/d3d11/d3d11": {
                    "arch": "x64", "suite": "d3d11", "module": "d3d11",
                    "hal": {
                        "summary_found": True, "timed_out": False, "crashes": [], "launch_error": None,
                        "failures": {
                            "d3d11.c:555": {"file": "d3d11.c", "line": 555, "kind": "failed", "count": 1, "samples": ["unrun scope"]},
                        },
                    },
                },
            },
        },
        "pixel": {
            "ran": True,
            "arches": {
                "x64": {
                    "exit_code": 1, "timed_out": False, "launch_error": None, "json_parsed": True,
                    "tests": [
                        {"name": "ff_vs_halfpixel", "suite": "dx9_pixel_align", "status": "FAIL", "oracle": "GOLDEN"},
                        {"name": "vpos_center", "suite": "dx9_pixel_align", "status": "PASS", "oracle": "GOLDEN"},
                    ],
                }
            },
        },
    }

    # Filtered run: only ran d3d9/visual (fixed :200, regressed :300, kept :100) + pixel (fixed ff_vs_halfpixel).
    # Unrun d3d11:555 MUST NOT appear as a false NEW_PASS!
    current_rep = {
        "layer0": {"ran": False},
        "wine": {
            "ran": True,
            "modules": {
                "x64/d3d9/visual": {
                    "arch": "x64", "suite": "d3d9", "module": "visual",
                    "hal": {
                        "summary_found": True, "timed_out": False, "crashes": [], "launch_error": None,
                        "failures": {
                            "visual.c:100": {"file": "visual.c", "line": 100, "kind": "failed", "count": 1, "samples": ["old bug"]},
                            "visual.c:300": {"file": "visual.c", "line": 300, "kind": "failed", "count": 1, "samples": ["new regression"]},
                        },
                    },
                },
            },
        },
        "pixel": {
            "ran": True,
            "arches": {
                "x64": {
                    "exit_code": 0, "timed_out": False, "launch_error": None, "json_parsed": True,
                    "tests": [
                        {"name": "ff_vs_halfpixel", "suite": "dx9_pixel_align", "status": "PASS", "oracle": "GOLDEN"},
                        {"name": "vpos_center", "suite": "dx9_pixel_align", "status": "PASS", "oracle": "GOLDEN"},
                    ],
                }
            },
        },
    }
    diff = diff_against_baseline(current_rep, baseline_rep, "synthetic.json")
    nf_ids = [x["id"] for x in diff["new_failures"]]
    np_ids = [x["id"] for x in diff["new_passes"]]
    uf_ids = [x["id"] for x in diff["unchanged_failures"]]
    check(nf_ids == ["wine:x64/d3d9/visual:visual.c:300"], f"unexpected new_failures: {nf_ids}")
    check(
        set(np_ids) == {"wine:x64/d3d9/visual:visual.c:200", "pixel:x64:dx9_pixel_align/ff_vs_halfpixel"},
        f"unexpected new_passes (must exclude unrun d3d11): {np_ids}",
    )
    check(uf_ids == ["wine:x64/d3d9/visual:visual.c:100"], f"unexpected unchanged_failures: {uf_ids}")

    # 5. Layer 0 JSON + stdout parser & Markdown renderer smoke check
    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / "l0.json"
        p.write_text(
            json.dumps(
                {
                    "passed": 2,
                    "failed": 0,
                    "skipped": 1,
                    "crcs": {"draw_basic.rt": "0x9b5cfd7b"},
                    "tests": [
                        {"name": "draw_basic", "status": "PASS"},
                        {"name": "rgb32_tex2d", "status": "PASS"},
                        {"name": "dynamic_external", "status": "SKIP"},
                    ],
                }
            ),
            encoding="utf-8",
        )
        l0p = parse_layer0_result(p, "", "", 0, 88)
        check(l0p["passed"] == 2 and l0p["failed"] == 0 and l0p["skipped"] == 1, f"bad l0 parse: {l0p}")
        check(l0p["crcs"].get("draw_basic.rt") == "0x9b5cfd7b", f"missing CRC: {l0p}")

    # Render markdown smoke test
    md = render_report_markdown(
        {
            "timestamp": utc_now_iso(),
            "backend": "dxmt",
            "suites_requested": ["host", "wine", "pixel"],
            "arches_requested": ["x64"],
            "include_warp": True,
            "mtl_debug": True,
            "evidence_dir": "/tmp/test",
            "environment": {"guest": {"caption": "Windows 7 SP1", "version": "6.1.7601", "sp": "1", "os_arch": "64-bit"}},
            "layer0": {"ran": True, "normal": l0p, "mtl_debug": l0p},
            "wine": {
                "ran": True,
                "modules": {
                    "x64/d3d11/d3d11": {
                        "arch": "x64",
                        "suite": "d3d11",
                        "module": "d3d11",
                        "hal": parsed_hal,
                        "warp": parsed_warp,
                        "classification": cls,
                    }
                },
                "totals": {"executed": 40000, "failed": 310, "skipped": 12, "hal_only_locations": 2, "hal_only_assertions": 2, "win7_os_expected_locations": 1, "win7_os_expected_assertions": 2, "crashes": 0, "timeouts": 0},
            },
            "pixel": current_rep["pixel"],
            "health_gate": hg_clean,
            "baseline_diff": diff,
        }
    )
    check("DirectX Conformance & Regression Scorecard" in md and "NEW_FAILURES" in md, "markdown render incomplete")

    # 6. D3DMetal backend CLI/env builder & session backend detector checks
    with tempfile.TemporaryDirectory() as td:
        fake_lib = Path(td) / "libd3dmetal-native.dylib"
        fake_lib.write_bytes(b"")
        fake_fw = Path(td) / "D3DMetal.framework"
        cmd_dm, env_dm = build_layer0_command(
            host_bin=Path("/bin/npt_backend_test"),
            backend="d3dmetal",
            json_out=Path(td) / "l0.json",
            d3dmetal_framework=fake_fw,
            default_d3dmetal_lib=fake_lib,
        )
        check("--lib" in cmd_dm and str(fake_lib) in cmd_dm, f"expected --lib in d3dmetal cmd: {cmd_dm}")
        check("--d3dmetal-framework" in cmd_dm and str(fake_fw) in cmd_dm, f"expected --d3dmetal-framework in cmd: {cmd_dm}")
        check(env_dm.get("VIM_NEPTUNE_BACKEND") == "d3dmetal", f"bad VIM_NEPTUNE_BACKEND: {env_dm}")
        check(env_dm.get("VAG_D3DMETAL_FRAMEWORK_PATH") == str(fake_fw), f"bad VAG_D3DMETAL_FRAMEWORK_PATH: {env_dm}")

        cmd_dx, env_dx = build_layer0_command(
            host_bin=Path("/bin/npt_backend_test"),
            backend="dxmt",
            json_out=Path(td) / "l0.json",
            default_d3dmetal_lib=fake_lib,
        )
        check("--backend" in cmd_dx and "dxmt" in cmd_dx, f"expected --backend dxmt in cmd: {cmd_dx}")
        check(env_dx.get("VIM_NEPTUNE_BACKEND") == "dxmt" and "VAG_D3DMETAL_FRAMEWORK_PATH" not in env_dx, f"bad dxmt env: {env_dx}")

    det_dm = detect_session_backend(
        "[Virtual Intel Mac] Neptune backend: d3dmetal (4.0b4)\n"
        "neptune: opened libd3dmetal-native.dylib (directx-native ABI 1, workaround_flags=0x0000001f)\n"
    )
    check(
        det_dm["detected"] == "d3dmetal" and det_dm["abi_version"] == 1 and det_dm["workaround_flags"] == "0x0000001f",
        f"bad d3dmetal session detection: {det_dm}",
    )
    det_dx = detect_session_backend("neptune: opened libdxmt-native.dylib (dxmt_abi=1)\n")
    check(det_dx["detected"] == "dxmt", f"bad dxmt session detection: {det_dx}")
    det_unk = detect_session_backend("booting qemu...\n")
    check(det_unk["detected"] == "unknown", f"expected unknown session detection: {det_unk}")

    if failures:
        print(f"[SELF-TEST FAIL] {len(failures)} check(s) failed:", file=sys.stderr)
        for f in failures:
            print(f"  - {f}", file=sys.stderr)
        return 1

    print("[SELF-TEST PASS] All parser, WARP classifier, health-gate, baseline-differ, and renderer checks passed.")
    return 0


# ---------------------------------------------------------------------------
# Main Orchestration
# ---------------------------------------------------------------------------

def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--suites", default="host,wine,pixel", help="Comma-separated subset of: host,wine,pixel")
    p.add_argument("--backend", choices=("dxmt", "d3dmetal"), default="dxmt")
    p.add_argument("--arch", default=None, help="Comma-separated subset of: x64,wow64,x86 (auto-detected if omitted)")
    p.add_argument("--wine-filter", default=None, help="Comma-list of suite or suite:module (e.g. d3d9,d3d11:d3d11)")
    p.add_argument("--exclude-wine", default=None, help="Comma-list of suite or suite:module to skip (e.g. d3d9:visual)")
    p.add_argument("--pixel-filter", default=None, help="Substring filter passed to vag_dxtest --filter")
    p.add_argument("--pixel-suite", default="all", help="Suite passed to vag_dxtest --suite (default: all)")
    p.add_argument("--include-warp", action="store_true", help="Run --warp reference pass on d3d10core/d3d11/dxgi")
    p.add_argument("--single", action="store_true", help="Pass --single and WINETEST_NO_MT_D3D=1 to Wine tests")
    p.add_argument("--mtl-debug", action="store_true", help="Also run Layer 0 with MTL_DEBUG_LAYER=1")
    p.add_argument("--baseline", type=Path, default=None, help="Baseline JSON to diff against")
    p.add_argument("--save-baseline", type=Path, default=None, help="Save resulting report JSON as baseline")
    p.add_argument("--evidence-dir", type=Path, default=None, help="Output directory for logs, diffs, report.json/md")
    p.add_argument("--per-module-timeout", type=float, default=180.0, help="Per-module guest timeout in seconds")
    p.add_argument("--allow-tr-stub", action="append", default=[], help="Regex allowlist for known com1 TR_STUB lines")
    p.add_argument("--skip-staging", action="store_true", help="Skip pushing/downloading EXEs to guest")
    p.add_argument(
        "--skip-backend-check",
        action="store_true",
        help="Skip verifying live VM session.log backend matches --backend",
    )
    p.add_argument("--dry-run", action="store_true", help="Print resolved execution plan without running tests")
    p.add_argument("--self-test", action="store_true", help="Run built-in unit tests and exit")

    # Harness & binary paths
    p.add_argument("--diag-dir", type=Path, default=DEFAULT_DIAG_DIR)
    p.add_argument("--relay-dir", type=Path, default=DEFAULT_RELAY_DIR)
    p.add_argument("--share-dir", type=Path, default=DEFAULT_SHARE_DIR)
    p.add_argument("--host-bin", type=Path, default=DEFAULT_HOST_BIN)
    p.add_argument("--host-lib", type=Path, default=None, help="Optional explicit backend dylib for Layer 0 --lib")
    p.add_argument(
        "--d3dmetal-framework",
        type=Path,
        default=None,
        help="Path to Apple D3DMetal.framework (4.0b4+ arm64) for Layer 0 and VM backend env/checks",
    )
    p.add_argument("--wine-dir", type=Path, default=DEFAULT_WINE_DIR)
    p.add_argument("--pixel-dir", type=Path, default=DEFAULT_PIXEL_DIR)
    p.add_argument("--guest-dir", default=DEFAULT_GUEST_DIR, help="Guest staging dir (MUST NOT contain spaces)")
    return p.parse_args(argv)


def _sanitize_for_baseline(report: dict[str, Any]) -> dict[str, Any]:
    """Return a clean deep copy of report without ephemeral /tmp evidence paths."""
    doc = json.loads(json.dumps(report))
    doc.pop("evidence_dir", None)
    doc.pop("baseline_diff", None)
    l0 = doc.get("layer0")
    if isinstance(l0, dict):
        l0.pop("binary", None)
        for mode in ("normal", "mtl_debug"):
            sub = l0.get(mode)
            if isinstance(sub, dict):
                sub.pop("command", None)
    wine = doc.get("wine")
    if isinstance(wine, dict):
        for mod in (wine.get("modules") or {}).values():
            for pass_key in ("hal", "warp"):
                p = mod.get(pass_key)
                if isinstance(p, dict):
                    p.pop("stdout_log", None)
                    p.pop("stderr_log", None)
    pixel = doc.get("pixel")
    if isinstance(pixel, dict):
        for pdata in (pixel.get("arches") or {}).values():
            if isinstance(pdata, dict):
                pdata.pop("stdout_log", None)
                pdata.pop("stderr_log", None)
    return doc


def _format_ps_arg_list(args: list[str]) -> str:
    quoted: list[str] = []
    for a in args:
        if any(c in a for c in (' ', '\t', '"')):
            quoted.append('"' + a.replace('"', '\\"') + '"')
        else:
            quoted.append(a)
    return " ".join(quoted)


def _read_wine_manifest_summary(wine_dir: Path) -> dict[str, Any] | None:
    mf = wine_dir / "manifest.json"
    if not mf.is_file():
        return None
    try:
        data = json.loads(mf.read_text(encoding="utf-8"))
        return {
            "wine_tag": data.get("wine_tag"),
            "wine_commit": data.get("wine_commit"),
            "built_at_utc": data.get("built_at_utc"),
            "binary_count": len(data.get("binaries") or []),
        }
    except Exception:
        return None


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)

    if args.self_test:
        return run_self_test()

    suites = [s.strip().lower() for s in args.suites.split(",") if s.strip()]
    invalid_suites = [s for s in suites if s not in ("host", "wine", "pixel")]
    if invalid_suites:
        print(f"ERROR: invalid --suites entries: {invalid_suites}", file=sys.stderr)
        return 1

    if " " in args.guest_dir:
        print(f"ERROR: --guest-dir must not contain spaces: {args.guest_dir!r}", file=sys.stderr)
        return 1

    arches: list[str] | None = None
    if args.arch:
        arches = [a.strip().lower() for a in args.arch.split(",") if a.strip()]
        for a in arches:
            logical_to_pe_arch(a)

    effective_d3dmetal_fw = (
        resolve_d3dmetal_framework(args.d3dmetal_framework)
        if args.backend == "d3dmetal"
        else args.d3dmetal_framework
    )
    vm_backend_env = build_vm_backend_env(args.backend, effective_d3dmetal_fw)
    if args.backend == "d3dmetal" and effective_d3dmetal_fw is not None and not args.dry_run:
        if not effective_d3dmetal_fw.exists():
            print(
                f"ERROR: --d3dmetal-framework path does not exist: {effective_d3dmetal_fw}",
                file=sys.stderr,
            )
            return 1

    ts_slug = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    evidence_dir = args.evidence_dir or Path(f"/tmp/vag-evidence/dx-conformance-{ts_slug}")

    # Dry-run plan preview (no VM / no process execution)
    if args.dry_run:
        preview_arches = arches or ["x64", "wow64"]
        wine_plan = (
            build_wine_execution_plan(preview_arches, args.wine_filter, args.include_warp, args.single, args.exclude_wine)
            if "wine" in suites
            else []
        )
        l0_preview_cmd, l0_preview_env = build_layer0_command(
            host_bin=args.host_bin,
            backend=args.backend,
            json_out=evidence_dir / "layer0.json",
            host_lib=args.host_lib,
            d3dmetal_framework=effective_d3dmetal_fw,
        )
        plan_doc = {
            "dry_run": True,
            "suites": suites,
            "backend": args.backend,
            "d3dmetal_framework": str(effective_d3dmetal_fw) if effective_d3dmetal_fw else None,
            "vm_backend_env": vm_backend_env,
            "arches": preview_arches,
            "arch_autodetect": arches is None,
            "include_warp": args.include_warp,
            "mtl_debug": args.mtl_debug,
            "single": args.single,
            "guest_dir": args.guest_dir,
            "evidence_dir": str(evidence_dir),
            "host_bin": {
                "path": str(args.host_bin),
                "exists": args.host_bin.is_file(),
                "command": l0_preview_cmd,
                "env": l0_preview_env,
            },
            "wine_runs": [
                {
                    **item,
                    "local_exe": str(args.wine_dir / item["exe"]),
                    "exists": (args.wine_dir / item["exe"]).is_file(),
                }
                for item in wine_plan
            ],
            "pixel_runs": [
                {
                    "arch": a,
                    "exe": f"vag_dxtest_{logical_to_pe_arch(a)}.exe",
                    "local_exe": str(args.pixel_dir / f"vag_dxtest_{logical_to_pe_arch(a)}.exe"),
                    "exists": (args.pixel_dir / f"vag_dxtest_{logical_to_pe_arch(a)}.exe").is_file(),
                    "suite": args.pixel_suite,
                    "filter": args.pixel_filter,
                }
                for a in preview_arches
            ]
            if "pixel" in suites
            else [],
            "baseline": str(args.baseline) if args.baseline else None,
            "save_baseline": str(args.save_baseline) if args.save_baseline else None,
        }
        print(json.dumps(plan_doc, indent=2))
        return 0

    evidence_dir.mkdir(parents=True, exist_ok=True)
    logs_dir = evidence_dir / "logs"
    diffs_dir = evidence_dir / "diffs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    diffs_dir.mkdir(parents=True, exist_ok=True)

    needs_guest = ("wine" in suites) or ("pixel" in suites)
    harness = Win7Harness(args.diag_dir, args.relay_dir, args.share_dir, extra_env=vm_backend_env)

    report: dict[str, Any] = {
        "schema_version": SCHEMA_VERSION,
        "timestamp": utc_now_iso(),
        "backend": args.backend,
        "suites_requested": suites,
        "arches_requested": arches or [],
        "include_warp": args.include_warp,
        "mtl_debug": args.mtl_debug,
        "single_threaded": args.single,
        "wine_filter": args.wine_filter,
        "pixel_filter": args.pixel_filter,
        "evidence_dir": str(evidence_dir.resolve()),
        "environment": {
            "host_os": platform.platform(),
            "host_arch": platform.machine(),
            "host_backend_session": None,
            "guest": None,
        },
        "layer0": {"ran": False},
        "wine": {"ran": False, "modules": {}, "totals": {}},
        "pixel": {"ran": False, "arches": {}},
        "health_gate": None,
        "baseline_diff": None,
    }

    # --- Layer 0 (Host) ---
    layer0_mtl_raw = ""
    if "host" in suites:
        print(f"[Layer 0] Running {args.host_bin} --backend {args.backend} (mtl_debug={args.mtl_debug})...", flush=True)
        l0_res = run_layer0_suite(
            host_bin=args.host_bin,
            backend=args.backend,
            mtl_debug=args.mtl_debug,
            evidence_dir=evidence_dir,
            host_lib=args.host_lib,
            d3dmetal_framework=effective_d3dmetal_fw,
        )
        layer0_mtl_raw = l0_res.pop("mtl_debug_raw_log", "")
        report["layer0"] = l0_res
        norm = l0_res["normal"]
        print(
            f"[Layer 0] normal: rc={norm['exit_code']} passed={norm['passed']} "
            f"failed={norm['failed']} skipped={norm['skipped']} ({norm['duration_ms']}ms)",
            flush=True,
        )
        if l0_res.get("mtl_debug"):
            md = l0_res["mtl_debug"]
            print(
                f"[Layer 0] mtl_debug: rc={md['exit_code']} passed={md['passed']} "
                f"failed={md['failed']} skipped={md['skipped']} "
                f"mtl_errs={len(md['metal_validation_errors'])} ({md['duration_ms']}ms)",
                flush=True,
            )

    # --- Guest Preflight, Staging, Layer 1 & Layer 2 ---
    session_log_delta = ""
    com1_log_delta = ""
    guest_health_events: dict[str, Any] = {"tdr_4101_events": [], "app_crash_1000_events": [], "new_wer_dumps": []}

    if needs_guest:
        st = harness.status()
        ch_b = st.get("channel_b") or {}
        if not ch_b.get("online"):
            print(
                f"ERROR: Win7 guest agent is OFFLINE (channel_b={ch_b}). "
                "Start the VM & relay-server.py and verify `win7-ctl.py status` first.",
                file=sys.stderr,
            )
            return 1

        guest_info, hwm = probe_guest_environment(harness)
        guest_info["boot_id"] = ch_b.get("boot_id")
        guest_info["elevated"] = ch_b.get("elevated")
        guest_info["host"] = ch_b.get("host")
        guest_info["user"] = ch_b.get("user")
        report["environment"]["guest"] = guest_info

        if arches is None:
            arches = ["x64", "wow64"] if guest_info["is64"] else ["x86"]
        report["arches_requested"] = arches

        print(
            f"[Guest] Online: {guest_info['caption']} ({guest_info['os_arch']}) "
            f"drv={guest_info['gpu_driver']} arches={arches} hwm=(app={hwm['app_max_index']}, sys={hwm['sys_max_index']})",
            flush=True,
        )

        # Verify live VM session.log matches requested --backend so D3DMetal vs DXMT runs never mix.
        full_session_log = harness.read_log_tail("session", max_bytes=262144)
        session_backend = detect_session_backend(full_session_log)
        report["environment"]["host_backend_session"] = session_backend
        print(
            f"[Host] Session backend check: requested={args.backend} detected={session_backend['detected']} "
            f"abi={session_backend['abi_version']} wa={session_backend['workaround_flags']}",
            flush=True,
        )
        if (
            not args.skip_backend_check
            and session_backend["detected"] != "unknown"
            and session_backend["detected"] != args.backend
        ):
            hint = " ".join(f"{k}={v}" for k, v in vm_backend_env.items())
            print(
                f"ERROR: Requested --backend {args.backend}, but live VM session.log shows "
                f"'{session_backend['detected']}' ({session_backend['markers']}). "
                f"Relaunch the VM with: {hint} (or pass --skip-backend-check to override).",
                file=sys.stderr,
            )
            return 1

        # Mark host logs BEFORE running guest tests.
        harness.mark_logs()

        # Build execution plan & stage all required binaries into C:\vag-tests\.
        wine_plan = (
            build_wine_execution_plan(arches, args.wine_filter, args.include_warp, args.single, args.exclude_wine)
            if "wine" in suites
            else []
        )
        needed_files: dict[str, Path] = {}
        for item in wine_plan:
            needed_files[item["exe"]] = args.wine_dir / item["exe"]
        if "pixel" in suites:
            for a in arches:
                px_exe = f"vag_dxtest_{logical_to_pe_arch(a)}.exe"
                needed_files[px_exe] = args.pixel_dir / px_exe

        if not args.skip_staging and needed_files:
            print(f"[Stage] Staging {len(needed_files)} executable(s) to {args.guest_dir}...", flush=True)
            stage_res = stage_files_to_guest(
                harness,
                [(path, name) for name, path in sorted(needed_files.items())],
                args.guest_dir,
            )
            print(
                f"[Stage] Done: total={stage_res['staged_count']} downloaded={stage_res['downloaded']} cached={stage_res['cached']}",
                flush=True,
            )

        # --- Layer 1: Wine-11.0 DirectX Conformance ---
        guest_aborted = False
        if "wine" in suites:
            report["wine"]["ran"] = True
            mf_summary = _read_wine_manifest_summary(args.wine_dir)
            if mf_summary:
                report["wine"]["manifest"] = mf_summary
            wine_modules: dict[str, Any] = OrderedDict()
            totals = {
                "modules": 0,
                "executed": 0,
                "failed": 0,
                "skipped": 0,
                "todo": 0,
                "flaky": 0,
                "hal_only_locations": 0,
                "hal_only_assertions": 0,
                "win7_os_expected_locations": 0,
                "win7_os_expected_assertions": 0,
                "warp_only_locations": 0,
                "unclassified_locations": 0,
                "crashes": 0,
                "timeouts": 0,
            }

            base_env = {
                "WINETEST_INTERACTIVE": "0",
                "WINETEST_COLOR": "0",
                "WINETEST_DEBUG": "1",
            }
            if args.single:
                base_env["WINETEST_NO_MT_D3D"] = "1"

            for item in wine_plan:
                if guest_aborted:
                    break
                mod_key = item["key"]
                guest_exe = f"{args.guest_dir}\\{item['exe']}"
                hal_args = [item["module"]]
                if item["pass_single_flag"]:
                    hal_args.append("--single")
                hal_tag = f"wine_{item['arch']}_{item['suite']}_{item['module']}_hal"

                print(f"[Wine] {mod_key} (HAL)...", flush=True)
                try:
                    hal_run = run_guest_exe_isolated(
                        harness,
                        guest_exe=guest_exe,
                        arg_list=_format_ps_arg_list(hal_args),
                        work_dir=args.guest_dir,
                        env_vars=base_env,
                        timeout_sec=args.per_module_timeout,
                        run_tag=hal_tag,
                        evidence_logs_dir=logs_dir,
                    )
                except (TimeoutError, RuntimeError) as exc:
                    hal_run = {
                        "exit_code": -1,
                        "timed_out": isinstance(exc, TimeoutError),
                        "duration_ms": int(args.per_module_timeout * 1000) if isinstance(exc, TimeoutError) else 0,
                        "launch_error": str(exc),
                        "stdout_text": "",
                        "stderr_text": "",
                        "stdout_log": "",
                        "stderr_log": "",
                    }
                    try:
                        if not (harness.status().get("channel_b") or {}).get("online"):
                            guest_aborted = True
                            print(f"[ERROR] Guest agent went offline after {mod_key}; aborting remaining guest tests.", file=sys.stderr)
                    except Exception:
                        guest_aborted = True

                hal_parsed = parse_wine_output(
                    hal_run["stdout_text"],
                    hal_run["stderr_text"],
                    expected_module=item["module"],
                    exit_code=hal_run["exit_code"],
                    timed_out=hal_run["timed_out"],
                    duration_ms=hal_run["duration_ms"],
                    launch_error=hal_run["launch_error"],
                )
                hal_parsed["stdout_log"] = hal_run["stdout_log"]
                hal_parsed["stderr_log"] = hal_run["stderr_log"]

                warp_parsed: dict[str, Any] | None = None
                if item["run_warp"] and not guest_aborted:
                    warp_args = [item["module"], "--warp"]
                    if item["pass_single_flag"]:
                        warp_args.append("--single")
                    warp_tag = f"wine_{item['arch']}_{item['suite']}_{item['module']}_warp"
                    print(f"[Wine] {mod_key} (WARP)...", flush=True)
                    try:
                        warp_run = run_guest_exe_isolated(
                            harness,
                            guest_exe=guest_exe,
                            arg_list=_format_ps_arg_list(warp_args),
                            work_dir=args.guest_dir,
                            env_vars=base_env,
                            timeout_sec=args.per_module_timeout,
                            run_tag=warp_tag,
                            evidence_logs_dir=logs_dir,
                        )
                    except (TimeoutError, RuntimeError) as exc:
                        warp_run = {
                            "exit_code": -1,
                            "timed_out": isinstance(exc, TimeoutError),
                            "duration_ms": int(args.per_module_timeout * 1000) if isinstance(exc, TimeoutError) else 0,
                            "launch_error": str(exc),
                            "stdout_text": "",
                            "stderr_text": "",
                            "stdout_log": "",
                            "stderr_log": "",
                        }
                        try:
                            if not (harness.status().get("channel_b") or {}).get("online"):
                                guest_aborted = True
                        except Exception:
                            guest_aborted = True

                    warp_parsed = parse_wine_output(
                        warp_run["stdout_text"],
                        warp_run["stderr_text"],
                        expected_module=item["module"],
                        exit_code=warp_run["exit_code"],
                        timed_out=warp_run["timed_out"],
                        duration_ms=warp_run["duration_ms"],
                        launch_error=warp_run["launch_error"],
                    )
                    warp_parsed["stdout_log"] = warp_run["stdout_log"]
                    warp_parsed["stderr_log"] = warp_run["stderr_log"]

                cls = classify_hal_vs_warp(hal_parsed, warp_parsed)
                wine_modules[mod_key] = {
                    "arch": item["arch"],
                    "pe_arch": item["pe_arch"],
                    "suite": item["suite"],
                    "module": item["module"],
                    "exe": item["exe"],
                    "hal": hal_parsed,
                    "warp": warp_parsed,
                    "classification": cls,
                }

                totals["modules"] += 1
                totals["executed"] += hal_parsed["executed"]
                totals["failed"] += hal_parsed["failed"]
                totals["skipped"] += hal_parsed["skipped"]
                totals["todo"] += hal_parsed["todo"]
                totals["flaky"] += hal_parsed["flaky"]
                totals["hal_only_locations"] += cls["hal_only_locations"]
                totals["hal_only_assertions"] += cls["hal_only_assertions"]
                totals["win7_os_expected_locations"] += cls["win7_os_expected_locations"]
                totals["win7_os_expected_assertions"] += cls["win7_os_expected_assertions"]
                totals["warp_only_locations"] += cls["warp_only_locations"]
                totals["unclassified_locations"] += cls["unclassified_locations"]
                if hal_parsed["crashed"]:
                    totals["crashes"] += 1
                if hal_parsed["timed_out"]:
                    totals["timeouts"] += 1

                warp_note = (
                    f" HAL_ONLY={cls['hal_only_locations']}locs/{cls['hal_only_assertions']} "
                    f"WIN7_EXP={cls['win7_os_expected_locations']}locs/{cls['win7_os_expected_assertions']} "
                    f"WARP_FAIL={warp_parsed['failed']}"
                    if warp_parsed is not None
                    else ""
                )
                print(
                    f"[Wine] {mod_key}: exec={hal_parsed['executed']} fail={hal_parsed['failed']} "
                    f"skip={hal_parsed['skipped']} crash={hal_parsed['crashed']} timeout={hal_parsed['timed_out']}"
                    f"{warp_note} ({hal_parsed['duration_ms'] / 1000.0:.1f}s)",
                    flush=True,
                )

            report["wine"]["modules"] = wine_modules
            report["wine"]["totals"] = totals

        # --- Layer 2: vag-dxtest Pixel-Differential Suite ---
        if "pixel" in suites and not guest_aborted:
            report["pixel"]["ran"] = True
            for a in arches:
                if guest_aborted:
                    break
                pe_arch = logical_to_pe_arch(a)
                px_exe = f"vag_dxtest_{pe_arch}.exe"
                guest_exe = f"{args.guest_dir}\\{px_exe}"
                guest_diff_dir = f"{args.guest_dir}\\diff_{a}"
                guest_json_path = f"{args.guest_dir}\\dxtest_{a}.json"

                # Clean guest diff dir before running so only fresh failure PNGs are collected.
                harness.exec_ps(
                    f"if (Test-Path -LiteralPath {ps_quote(guest_diff_dir)}) {{ Remove-Item -LiteralPath {ps_quote(guest_diff_dir)} -Recurse -Force }}; "
                    f"New-Item -ItemType Directory -Force -Path {ps_quote(guest_diff_dir)} | Out-Null; "
                    f"if (Test-Path -LiteralPath {ps_quote(guest_json_path)}) {{ Remove-Item -LiteralPath {ps_quote(guest_json_path)} -Force }}",
                    timeout=30.0,
                )

                px_args = ["--suite", args.pixel_suite, "--out-dir", guest_diff_dir, "--json", guest_json_path]
                if args.pixel_filter:
                    px_args += ["--filter", args.pixel_filter]

                uid = uuid.uuid4().hex[:8]
                json_up_name = f"vag_{uid}_dxtest_{a}.json"
                png_prefix = f"vag_{uid}_diff_{a}_"

                print(f"[Pixel] Running {px_exe} ({a})...", flush=True)
                try:
                    px_run = run_guest_exe_isolated(
                        harness,
                        guest_exe=guest_exe,
                        arg_list=_format_ps_arg_list(px_args),
                        work_dir=args.guest_dir,
                        env_vars={},
                        timeout_sec=args.per_module_timeout,
                        run_tag=f"pixel_{a}",
                        evidence_logs_dir=logs_dir,
                        extra_upload_files=[(guest_json_path, json_up_name)],
                        upload_png_dir=(guest_diff_dir, png_prefix),
                    )
                except (TimeoutError, RuntimeError) as exc:
                    px_run = {
                        "exit_code": -1,
                        "timed_out": isinstance(exc, TimeoutError),
                        "duration_ms": int(args.per_module_timeout * 1000) if isinstance(exc, TimeoutError) else 0,
                        "launch_error": str(exc),
                        "stdout_text": "",
                        "stderr_text": "",
                        "stdout_log": "",
                        "stderr_log": "",
                        "diff_png_pairs": [],
                    }
                    guest_aborted = True

                local_json = evidence_dir / f"dxtest_{a}.json"
                up_json = harness.share_dir / "up" / json_up_name
                if up_json.is_file():
                    shutil.copyfile(up_json, local_json)
                    up_json.unlink(missing_ok=True)

                arch_diffs_dir = diffs_dir / a
                arch_diffs_dir.mkdir(parents=True, exist_ok=True)
                collected_pngs: list[str] = []
                for upn, orig in px_run["diff_png_pairs"]:
                    up_png = harness.share_dir / "up" / upn
                    if up_png.is_file():
                        dst_png = arch_diffs_dir / orig
                        shutil.copyfile(up_png, dst_png)
                        up_png.unlink(missing_ok=True)
                        collected_pngs.append(f"diffs/{a}/{orig}")

                px_parsed = parse_pixel_result(
                    local_json if local_json.is_file() else None,
                    px_run["stdout_text"],
                    px_run["exit_code"],
                    px_run["timed_out"],
                    px_run["duration_ms"],
                    collected_pngs,
                    launch_error=px_run["launch_error"],
                )
                px_parsed["exe"] = px_exe
                px_parsed["stdout_log"] = px_run["stdout_log"]
                px_parsed["stderr_log"] = px_run["stderr_log"]
                report["pixel"]["arches"][a] = px_parsed
                print(
                    f"[Pixel] {a}: rc={px_parsed['exit_code']} passed={px_parsed['passed']} "
                    f"failed={px_parsed['failed']} skipped={px_parsed['skipped']} diffs={len(collected_pngs)} "
                    f"({px_parsed['duration_ms'] / 1000.0:.1f}s)",
                    flush=True,
                )

        # --- Collect Health Gate Evidence ---
        print("[Health] Collecting host session/com1 logs and Win7 EventLog/WER...", flush=True)
        session_log_delta = harness.read_logs("session", since_mark=True)
        com1_log_delta = harness.read_logs("com1", since_mark=True)
        (logs_dir / "host_session_since_mark.log").write_text(session_log_delta, encoding="utf-8")
        (logs_dir / "host_com1_since_mark.log").write_text(com1_log_delta, encoding="utf-8")
        if not guest_aborted:
            try:
                guest_health_events = query_guest_health_events(harness, hwm)
            except Exception as exc:
                print(f"[WARN] Failed querying guest EventLog/WER: {exc}", file=sys.stderr)

    # Evaluate Health Gate (runs even in host-only mode for Layer 0 Metal validation checks!)
    health_gate = evaluate_health_gate(
        session_log_text=session_log_delta,
        com1_log_text=com1_log_delta,
        layer0_mtl_debug_text=layer0_mtl_raw,
        eventlog_tdr_4101=guest_health_events["tdr_4101_events"],
        eventlog_app_crash_1000=guest_health_events["app_crash_1000_events"],
        new_wer_dumps=guest_health_events["new_wer_dumps"],
        allow_tr_stub_patterns=args.allow_tr_stub,
    )
    report["health_gate"] = health_gate

    # Baseline Diff (if --baseline provided)
    if args.baseline is not None:
        base_doc = json.loads(args.baseline.read_text(encoding="utf-8"))
        report["baseline_diff"] = diff_against_baseline(report, base_doc, str(args.baseline))

    # Write report.json, report.md, and optional --save-baseline BEFORE checking exit code
    report_json_path = evidence_dir / "report.json"
    report_md_path = evidence_dir / "report.md"
    report_json_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    report_md_path.write_text(render_report_markdown(report), encoding="utf-8")

    if args.save_baseline is not None:
        args.save_baseline.parent.mkdir(parents=True, exist_ok=True)
        args.save_baseline.write_text(
            json.dumps(_sanitize_for_baseline(report), indent=2) + "\n",
            encoding="utf-8",
        )
        print(f"[Baseline] Saved baseline to {args.save_baseline}", flush=True)

    print(f"[Report] JSON: {report_json_path}", flush=True)
    print(f"[Report] MD:   {report_md_path}", flush=True)
    print(f"[Health] Passed: {health_gate['passed']} counts={health_gate['counts']}", flush=True)

    # Determine exit code
    exit_rc = 0
    if report["layer0"].get("ran"):
        if (report["layer0"].get("normal") or {}).get("failed", 0) > 0:
            print("[FAIL] Layer 0 normal run had failures.", file=sys.stderr)
            exit_rc = 3
        if isinstance(report["layer0"].get("mtl_debug"), dict):
            if report["layer0"]["mtl_debug"].get("failed", 0) > 0:
                print("[FAIL] Layer 0 MTL_DEBUG_LAYER=1 run had failures.", file=sys.stderr)
                exit_rc = 3
            if report["layer0"]["mtl_debug"].get("crc_mismatches"):
                print("[FAIL] Layer 0 CRC mismatch between normal and MTL_DEBUG_LAYER=1.", file=sys.stderr)
                exit_rc = 3

    if not health_gate["passed"]:
        print(f"[FAIL] Health Gate violated: {len(health_gate['violations'])} violation(s).", file=sys.stderr)
        for v in health_gate["violations"]:
            print(f"  - {v['category']}: {v['message']}", file=sys.stderr)
        exit_rc = 3

    if isinstance(report.get("baseline_diff"), dict):
        ds = report["baseline_diff"]["summary"]
        print(
            f"[Diff] NEW_FAILURES={ds['new_failures']} NEW_PASSES={ds['new_passes']} "
            f"UNCHANGED_FAILURES={ds['unchanged_failures']}",
            flush=True,
        )
        if ds["new_failures"] > 0:
            print(f"[FAIL] {ds['new_failures']} regression(s) vs {args.baseline}.", file=sys.stderr)
            exit_rc = 2

    return exit_rc


if __name__ == "__main__":
    sys.exit(main())
