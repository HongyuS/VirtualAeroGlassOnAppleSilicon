#!/usr/bin/env python3
"""
Virtual Aero Glass — Local QA Read-Only Benchmark ISO Toolchain (macOS native UDF 1.02).

IMPORTANT — LOCAL QA / BENCHMARK GATE ONLY (NOT FOR PUBLIC DISTRIBUTION):
  This script builds local-only read-only benchmark ISOs for developer/QA regression
  testing. Built ISOs may contain third-party copyrighted or proprietary software
  (e.g. Sysinternals, CPU-Z, Unigine, Cinebench, 3DMark, PCMark) and MUST NEVER
  be committed to git, attached to GitHub Releases, bundled into the app, or
  publicly redistributed.

Key engineering invariants enforced by this script:
  1. Pure UDF 1.02 mastering via macOS native:
       hdiutil makehybrid -udf -udf-version 1.02 -default-volume-name <VOL> -o <tmp.iso> <src>
     Never uses -iso -joliet (64-char truncation + silent 4 GiB clamp) or mkisofs (CJK garbling).
  2. Atomic ISO & manifest replacement via same-directory temp file + os.replace()
     (never overwrites an ISO in place while running VMs may have it mounted).
  3. Full SHA-256 manifest generation + plist-parsed read-only mount verification with timeouts
     and guaranteed detach/unmount fallback.
  4. Explicit --root / VAG_BENCH_ROOT required (zero hardcoded private host paths).
"""

from __future__ import annotations

import argparse
import datetime
import fnmatch
import glob
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile


ENV_BENCH_ROOT = "VAG_BENCH_ROOT"
SCRIPT_DIR = Path(__file__).resolve().parent
DEFAULT_REPO_ROOT = SCRIPT_DIR.parents[1]
DEFAULT_CATALOG_PATH = SCRIPT_DIR / "BenchISO" / "catalog.json"
DEFAULT_RUNNER_CMD_PATH = SCRIPT_DIR / "BenchISO" / "vag-bench-run.cmd"

OSTA_UDF_MARKER = b"*OSTA UDF Compliant"
MACOS_CLUTTER_EXACT = {".DS_Store", ".localized", "Thumbs.db", "desktop.ini"}
PLACEHOLDER_NAMES = {"README.txt", "README.md", ".gitkeep"}
DEFAULT_UA = "VirtualAeroGlass-BenchISO/2.0 (+https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon)"


def normalize_crlf(text: str) -> bytes:
    """Convert text to pure CRLF UTF-8 bytes without BOM."""
    unified = text.replace("\r\n", "\n").replace("\r", "\n")
    return unified.replace("\n", "\r\n").encode("utf-8")


def write_text_atomic(path: Path, text: str, *, crlf: bool = False) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = normalize_crlf(text) if crlf else text.encode("utf-8")
    tmp = path.parent / f".{path.name}.{os.getpid()}.tmp"
    try:
        tmp.write_bytes(data)
        os.replace(tmp, path)
    finally:
        if tmp.exists():
            tmp.unlink(missing_ok=True)


def copy_file_atomic(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp = dst.parent / f".{dst.name}.{os.getpid()}.tmp"
    try:
        shutil.copy2(src, tmp)
        os.replace(tmp, dst)
    finally:
        if tmp.exists():
            tmp.unlink(missing_ok=True)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def load_catalog(catalog_path: Path) -> dict:
    with catalog_path.open("r", encoding="utf-8") as f:
        data = json.load(f)
    if "suites" not in data or "tools" not in data:
        raise ValueError(f"Invalid catalog schema in {catalog_path}")
    return data


def is_macos_clutter(name: str) -> bool:
    return name in MACOS_CLUTTER_EXACT or name.startswith("._")


def validate_volume_name(volume_name: str) -> str:
    if not volume_name or len(volume_name) > 32:
        raise ValueError(f"Invalid UDF volume name length (1..32 chars): {volume_name!r}")
    if any(ord(c) < 32 or ord(c) > 126 or c in '/\\:*?"<>|' for c in volume_name):
        raise ValueError(f"Invalid characters in UDF volume name: {volume_name!r}")
    return volume_name


def clean_macos_clutter(directory: Path) -> list[str]:
    removed: list[str] = []
    if not directory.exists():
        return removed
    for root, dirs, files in os.walk(directory):
        root_path = Path(root)
        for fn in list(files):
            if is_macos_clutter(fn):
                p = root_path / fn
                p.unlink()
                removed.append(p.relative_to(directory).as_posix())
        for dn in list(dirs):
            if dn == "__MACOSX":
                p = root_path / dn
                shutil.rmtree(p)
                dirs.remove(dn)
                removed.append(p.relative_to(directory).as_posix() + "/")
    return removed


def inspect_udf_iso(iso_path: Path) -> dict:
    """
    Inspect raw ISO bytes for ECMA-167 / OSTA UDF Volume Recognition Sequence
    and '*OSTA UDF Compliant' EntityID revision fields.
    """
    size_bytes = iso_path.stat().st_size
    if size_bytes < 2048 * 20:
        raise ValueError(f"ISO too small to be valid UDF image ({size_bytes} bytes): {iso_path}")

    with iso_path.open("rb") as f:
        f.seek(2048 * 16)
        vrs = f.read(2048 * 16)
        f.seek(0)
        head = f.read(min(size_bytes, 2 * 1024 * 1024))
        tail = b""
        if size_bytes > 2 * 1024 * 1024:
            f.seek(max(0, size_bytes - 256 * 1024))
            tail = f.read()

    revisions_set: set[str] = set()
    for blob in (head, tail):
        pos = 0
        while True:
            idx = blob.find(OSTA_UDF_MARKER, pos)
            if idx < 0:
                break
            if idx + 25 <= len(blob):
                rev_bcd = struct.unpack_from("<H", blob, idx + 23)[0]
                major = (rev_bcd >> 8) & 0xFF
                minor = rev_bcd & 0xFF
                revisions_set.add(f"{major:x}.{minor:02x}")
            pos = idx + 1

    bea01 = b"BEA01" in vrs
    nsr02 = b"NSR02" in vrs
    nsr03 = b"NSR03" in vrs
    tea01 = b"TEA01" in vrs
    cd001 = b"CD001" in vrs
    revisions = sorted(revisions_set)
    pure_udf_102 = (revisions == ["1.02"]) and bea01 and nsr02 and tea01 and (not cd001)
    return {
        "size_bytes": size_bytes,
        "revisions": revisions,
        "bea01": bea01,
        "nsr02": nsr02,
        "nsr03": nsr03,
        "tea01": tea01,
        "cd001": cd001,
        "pure_udf_102": pure_udf_102,
    }


def _safe_rel_path(raw: str) -> Path:
    cleaned = raw.replace("\\", "/").lstrip("/")
    p = Path(cleaned)
    if not cleaned or p.is_absolute() or ".." in p.parts:
        raise ValueError(f"Unsafe archive member path rejected: {raw!r}")
    return p


def _ensure_within_dir(out_path: Path, dest_resolved: Path, raw_label: str) -> Path:
    resolved = out_path.resolve()
    if resolved == dest_resolved or not resolved.is_relative_to(dest_resolved):
        raise ValueError(f"Path traversal blocked: {raw_label!r}")
    return resolved


def extract_zip_mapped(
    zip_path: Path,
    dest_dir: Path,
    *,
    extract_map: dict[str, str] | None = None,
    extract_glob_map: dict[str, str] | None = None,
    strip_prefix: str | None = None,
    skip_prefixes: tuple[str, ...] = (),
) -> list[Path]:
    written: list[Path] = []
    dest_dir.mkdir(parents=True, exist_ok=True)
    dest_resolved = dest_dir.resolve()
    with zipfile.ZipFile(zip_path, "r") as zf:
        if extract_map:
            members = {m.filename: m for m in zf.infolist() if not m.is_dir()}
            members_ci = {k.lower(): v for k, v in members.items()}
            for src_name, rel_dst in extract_map.items():
                info = members.get(src_name) or members_ci.get(src_name.lower())
                if info is None:
                    raise FileNotFoundError(
                        f"Expected member {src_name!r} not found in {zip_path.name}"
                    )
                out_path = _ensure_within_dir(dest_dir / _safe_rel_path(rel_dst), dest_resolved, rel_dst)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                tmp = out_path.parent / f".{out_path.name}.{os.getpid()}.tmp"
                try:
                    with zf.open(info, "r") as src_f, tmp.open("wb") as dst_f:
                        shutil.copyfileobj(src_f, dst_f)
                    os.replace(tmp, out_path)
                finally:
                    if tmp.exists():
                        tmp.unlink(missing_ok=True)
                written.append(out_path)
        elif extract_glob_map:
            file_infos = [m for m in zf.infolist() if not m.is_dir()]
            for pattern, rel_dst in extract_glob_map.items():
                matched = [
                    m for m in file_infos
                    if fnmatch.fnmatch(Path(m.filename.replace("\\", "/")).name.lower(), pattern.lower())
                    or fnmatch.fnmatch(m.filename.replace("\\", "/").lower(), pattern.lower())
                ]
                if not matched:
                    raise FileNotFoundError(
                        f"No archive member matching {pattern!r} found in {zip_path.name}"
                    )
                info = matched[0]
                out_path = _ensure_within_dir(dest_dir / _safe_rel_path(rel_dst), dest_resolved, rel_dst)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                tmp = out_path.parent / f".{out_path.name}.{os.getpid()}.tmp"
                try:
                    with zf.open(info, "r") as src_f, tmp.open("wb") as dst_f:
                        shutil.copyfileobj(src_f, dst_f)
                    os.replace(tmp, out_path)
                finally:
                    if tmp.exists():
                        tmp.unlink(missing_ok=True)
                written.append(out_path)
        else:
            for info in zf.infolist():
                if info.is_dir():
                    continue
                rel_name = info.filename.replace("\\", "/")
                if any(rel_name.startswith(p) for p in skip_prefixes):
                    continue
                if strip_prefix:
                    if not rel_name.startswith(strip_prefix):
                        continue
                    rel_name = rel_name[len(strip_prefix):]
                if not rel_name or any(
                    is_macos_clutter(part) or part == "__MACOSX" for part in Path(rel_name).parts
                ):
                    continue
                out_path = _ensure_within_dir(dest_dir / _safe_rel_path(rel_name), dest_resolved, rel_name)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                tmp = out_path.parent / f".{out_path.name}.{os.getpid()}.tmp"
                try:
                    with zf.open(info, "r") as src_f, tmp.open("wb") as dst_f:
                        shutil.copyfileobj(src_f, dst_f)
                    os.replace(tmp, out_path)
                finally:
                    if tmp.exists():
                        tmp.unlink(missing_ok=True)
                written.append(out_path)
    return written


def extract_7z_mapped(
    archive_path: Path,
    dest_dir: Path,
    extract_map: dict[str, str],
) -> list[Path]:
    seven_z = shutil.which("7z") or shutil.which("7zz")
    if not seven_z:
        raise RuntimeError("7z/7zz CLI not found in PATH; install p7zip/7zip to extract .7z archives")
    dest_dir.mkdir(parents=True, exist_ok=True)
    dest_resolved = dest_dir.resolve()
    written: list[Path] = []
    with tempfile.TemporaryDirectory(prefix="vag-bench-7z-") as tmp_dir:
        cmd = [seven_z, "x", "-y", f"-o{tmp_dir}", str(archive_path)] + list(extract_map.keys())
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
        if proc.returncode != 0:
            raise RuntimeError(f"7z extraction failed for {archive_path}: {proc.stderr.strip()}")
        tmp_root = Path(tmp_dir)
        for src_name, rel_dst in extract_map.items():
            src_path = tmp_root / _safe_rel_path(src_name)
            if not src_path.is_file():
                raise FileNotFoundError(
                    f"Expected member {src_name!r} missing after 7z extraction of {archive_path.name}"
                )
            out_path = _ensure_within_dir(dest_dir / _safe_rel_path(rel_dst), dest_resolved, rel_dst)
            copy_file_atomic(src_path, out_path)
            written.append(out_path)
    return written


def download_to_file(
    url: str,
    dst: Path,
    *,
    expected_sha256: str | None = None,
    user_agent: str | None = None,
    timeout: int = 120,
) -> str:
    req = urllib.request.Request(url, headers={"User-Agent": user_agent or DEFAULT_UA})
    h = hashlib.sha256()
    with urllib.request.urlopen(req, timeout=timeout) as resp, dst.open("wb") as out:
        while True:
            chunk = resp.read(256 * 1024)
            if not chunk:
                break
            out.write(chunk)
            h.update(chunk)
    actual = h.hexdigest()
    if expected_sha256 and actual.lower() != expected_sha256.lower():
        raise ValueError(
            f"SHA-256 mismatch for {url}: expected {expected_sha256}, got {actual}"
        )
    return actual


# ---------------------------------------------------------------------------
# Templates for staging area READMEs & Tier D guided silent install scripts
# ---------------------------------------------------------------------------

def render_portable_readme_txt() -> str:
    return (
        "========================================================================\n"
        "Virtual Aero Glass - Local QA Portable Benchmark & Diagnostics ISO\n"
        "LOCAL QA / BENCHMARK GATE ONLY - Do NOT publicly redistribute this ISO.\n"
        "========================================================================\n"
        "\n"
        "Root tag file : VAG_BENCH_PORTABLE.TAG\n"
        "Filesystem    : Pure UDF 1.02 (Win2k/XP SP3 -> Windows 11 native read-only)\n"
        "\n"
        "Directory layout:\n"
        "  cpu\\   - 7-Zip (7za/7z), Coreinfo, CoreMark, Whetstone, SQLite,\n"
        "           LZ4/Zstd, x264, Stockfish, y-cruncher, Super PI,\n"
        "           Cinebench multi-era ladder (2000/r115/r15/r20/r23/2024/2026)\n"
        "  mem\\   - McCalpin STREAM (ST/MT x86+x64)\n"
        "  disk\\  - Microsoft DiskSpd (v2.0.21a + v2.3), SDelete,\n"
        "           CrystalDiskMark (v6 XP-Win11 + v9 Win10/11)\n"
        "  gpu\\   - PresentMon (v1.10.0 + v2.6.1), vag-dxtest, d3dprobe,\n"
        "           vag_microbench, Wine 11.0 DX tests,\n"
        "           Unigine (sanctuary/tropics/heaven4/valley1/superposition1)\n"
        "  diag\\  - CPU-Z, DebugView (+CLI), Process Explorer, GPU-Z drop-in\n"
        "\n"
        "Quick start inside Windows Guest (any drive letter D:-Z:):\n"
        "  <DRV>:\\vag-bench-run.cmd list\n"
        "  <DRV>:\\vag-bench-run.cmd 7za\n"
        "  <DRV>:\\vag-bench-run.cmd coremark\n"
        "  <DRV>:\\vag-bench-run.cmd stream\n"
        "  <DRV>:\\vag-bench-run.cmd diskspd\n"
        "  <DRV>:\\vag-bench-run.cmd crystaldiskmark\n"
        "  <DRV>:\\vag-bench-run.cmd cinebench\n"
        "  <DRV>:\\vag-bench-run.cmd d3dprobe\n"
        "  <DRV>:\\vag-bench-run.cmd vag-dxtest\n"
        "  <DRV>:\\vag-bench-run.cmd wine-dx d3d9\n"
        "\n"
        "All writable logs, workdirs, and receipts go to C:\\vag\\bench-*.\n"
        "See catalog.json for full OS/Arch matrix and official download links.\n"
    )


def render_3dmark_install_cmd() -> str:
    return (
        "@echo off\n"
        "setlocal EnableExtensions\n"
        "\n"
        "rem ============================================================================\n"
        "rem Virtual Aero Glass - VAG-Bench-3DMark.iso Tier D Guided Silent Installer\n"
        "rem LOCAL QA / BENCHMARK GATE ONLY - Do NOT publicly redistribute built ISOs.\n"
        "rem Compatible with: Windows 2000 (5.0) / XP SP3 (5.1) -> Windows 11 (10.0)\n"
        "rem ============================================================================\n"
        "\n"
        "set \"TARGET=%~1\"\n"
        "if \"%TARGET%\"==\"\" goto :usage\n"
        "if /I \"%TARGET%\"==\"list\" goto :list_installers\n"
        "\n"
        "if not defined VAG_BENCH_REC_ROOT set \"VAG_BENCH_REC_ROOT=C:\\vag\\installed\"\n"
        "set \"REC_ROOT=%VAG_BENCH_REC_ROOT%\"\n"
        "if not exist \"%REC_ROOT%\" mkdir \"%REC_ROOT%\"\n"
        "\n"
        "set \"ISO_DRV=%~d0\"\n"
        "if not exist \"%ISO_DRV%\\VAG_BENCH_3DMARK.TAG\" (\n"
        "  set \"ISO_DRV=\"\n"
        "  for %%D in (D E F G H I J K L M N O P Q R S T U V W X Y Z) do (\n"
        "    if not defined ISO_DRV if exist \"%%D:\\VAG_BENCH_3DMARK.TAG\" set \"ISO_DRV=%%D:\"\n"
        "  )\n"
        ")\n"
        "if not defined ISO_DRV (\n"
        "  echo [ERR] VAG_BENCH_3DMARK.TAG not found on D:-Z:.\n"
        "  exit /b 2\n"
        ")\n"
        "\n"
        "if /I \"%TARGET%\"==\"prereqs\" goto :install_prereqs\n"
        "if /I \"%TARGET%\"==\"3dmark2000\" goto :inst_2000\n"
        "if /I \"%TARGET%\"==\"3dmark2001\" goto :inst_2001\n"
        "if /I \"%TARGET%\"==\"3dmark03\" goto :inst_03\n"
        "if /I \"%TARGET%\"==\"3dmark05\" goto :inst_05\n"
        "if /I \"%TARGET%\"==\"3dmark06\" goto :inst_06\n"
        "if /I \"%TARGET%\"==\"3dmark-vantage\" goto :inst_vantage\n"
        "if /I \"%TARGET%\"==\"3dmark11\" goto :inst_11\n"
        "echo [ERR] Unknown 3DMark target: %TARGET%\n"
        "goto :usage\n"
        "\n"
        ":usage\n"
        "echo Usage: install-suite.cmd ^<list^|prereqs^|3dmark2000^|3dmark2001^|3dmark03^|3dmark05^|3dmark06^|3dmark-vantage^|3dmark11^> [--interactive]\n"
        "exit /b 1\n"
        "\n"
        ":list_installers\n"
        "echo [3DMark ISO] Drive=%ISO_DRV%\n"
        "if exist \"%ISO_DRV%\\UL_LEGACY_KEYS.txt\" echo [KEYS] Root summary: %ISO_DRV%\\UL_LEGACY_KEYS.txt ^(also see %ISO_DRV%\\keys\\^)\n"
        "call :show_item \"3dmark2000\"     \"3dmark2000\"     \"3DMark2000*.exe\"\n"
        "call :show_item \"3dmark2001\"     \"3dmark2001\"     \"3DMark2001*.exe\"\n"
        "call :show_item \"3dmark03\"       \"3dmark03\"       \"3DMark03*.exe\"\n"
        "call :show_item \"3dmark05\"       \"3dmark05\"       \"3DMark05*.exe\"\n"
        "call :show_item \"3dmark06\"       \"3dmark06\"       \"3DMark06*.exe\"\n"
        "call :show_item \"3dmark-vantage\" \"3dmark-vantage\" \"3DMark_Vantage*.exe\"\n"
        "call :show_item \"3dmark11\"       \"3dmark11\"       \"3DMark11*.exe\"\n"
        "exit /b 0\n"
        "\n"
        ":find_installer\n"
        "set \"FOUND_INST=\"\n"
        "set \"F_SUB=%~1\"\n"
        "set \"F_GLOB=%~2\"\n"
        "for %%F in (\"%ISO_DRV%\\installers\\%F_SUB%\\*setup*.exe\") do if not defined FOUND_INST if exist \"%%~fF\" set \"FOUND_INST=%%~fF\"\n"
        "for %%F in (\"%ISO_DRV%\\installers\\%F_SUB%\\*.exe\") do if not defined FOUND_INST if exist \"%%~fF\" set \"FOUND_INST=%%~fF\"\n"
        "for %%F in (\"%ISO_DRV%\\installers\\%F_SUB%\\*.msi\") do if not defined FOUND_INST if exist \"%%~fF\" set \"FOUND_INST=%%~fF\"\n"
        "for %%F in (\"%ISO_DRV%\\installers\\%F_GLOB%\") do if not defined FOUND_INST if exist \"%%~fF\" set \"FOUND_INST=%%~fF\"\n"
        "exit /b 0\n"
        "\n"
        ":show_item\n"
        "call :find_installer \"%~2\" \"%~3\"\n"
        "if defined FOUND_INST (\n"
        "  echo   [READY]   %~1 ^(%FOUND_INST%^)\n"
        ") else (\n"
        "  echo   [MISSING] %~1 ^(drop official installer under installers\\%~2\\ or installers\\%~3^)\n"
        ")\n"
        "exit /b 0\n"
        "\n"
        ":install_prereqs\n"
        "echo [3DMark] Checking optional offline prerequisites under %ISO_DRV%\\prereqs ...\n"
        "if exist \"%ISO_DRV%\\prereqs\\dxredist\\DXSETUP.exe\" (\n"
        "  echo   Installing DirectX June 2010 Redist...\n"
        "  \"%ISO_DRV%\\prereqs\\dxredist\\DXSETUP.exe\" /silent\n"
        ")\n"
        "if exist \"%ISO_DRV%\\prereqs\\openal\\oalinst.exe\" (\n"
        "  echo   Installing OpenAL...\n"
        "  \"%ISO_DRV%\\prereqs\\openal\\oalinst.exe\" /s\n"
        ")\n"
        "for %%M in (\"%ISO_DRV%\\prereqs\\physx_legacy\\*.msi\") do (\n"
        "  echo   Installing PhysX Legacy: %%~nxM\n"
        "  msiexec /i \"%%~fM\" /qn /norestart\n"
        ")\n"
        "for %%M in (\"%ISO_DRV%\\prereqs\\systeminfo\\*.msi\") do (\n"
        "  echo   Installing Futuremark SystemInfo: %%~nxM\n"
        "  msiexec /i \"%%~fM\" /qn /norestart\n"
        ")\n"
        "exit /b 0\n"
        "\n"
        ":inst_2000\n"
        "call :run_suite \"3dmark2000\" \"3dmark2000\" \"3DMark2000*.exe\" \"%~2\" \"3DMark2000\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_2001\n"
        "call :run_suite \"3dmark2001\" \"3dmark2001\" \"3DMark2001*.exe\" \"%~2\" \"3DMark2001\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_03\n"
        "call :run_suite \"3dmark03\" \"3dmark03\" \"3DMark03*.exe\" \"%~2\" \"3DMark03\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_05\n"
        "call :run_suite \"3dmark05\" \"3dmark05\" \"3DMark05*.exe\" \"%~2\" \"3DMark05\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_06\n"
        "call :run_suite \"3dmark06\" \"3dmark06\" \"3DMark06*.exe\" \"%~2\" \"3DMark06\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_vantage\n"
        "call :install_prereqs\n"
        "call :run_suite \"3dmark-vantage\" \"3dmark-vantage\" \"3DMark_Vantage*.exe\" \"%~2\" \"3DMarkVantage\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_11\n"
        "call :install_prereqs\n"
        "call :run_suite \"3dmark11\" \"3dmark11\" \"3DMark11*.exe\" \"%~2\" \"3DMark11\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":run_suite\n"
        "set \"S_ID=%~1\"\n"
        "set \"S_SUB=%~2\"\n"
        "set \"S_GLOB=%~3\"\n"
        "set \"MODE=%~4\"\n"
        "set \"KEY_TAG=%~5\"\n"
        "call :find_installer \"%S_SUB%\" \"%S_GLOB%\"\n"
        "if not defined FOUND_INST (\n"
        "  echo [ERR] Installer missing for %S_ID% ^(expected installers\\%S_SUB%\\*.exe or installers\\%S_GLOB%^)\n"
        "  echo       Download officially from https://benchmarks.ul.com/legacy-benchmarks\n"
        "  exit /b 3\n"
        ")\n"
        "echo [3DMark] Launching %FOUND_INST% ...\n"
        "if /I \"%MODE%\"==\"--interactive\" (\n"
        "  \"%FOUND_INST%\"\n"
        ") else (\n"
        "  if /I \"%FOUND_INST:~-4%\"==\".msi\" (\n"
        "    msiexec /i \"%FOUND_INST%\" /qn /norestart\n"
        "  ) else (\n"
        "    \"%FOUND_INST%\" /s /v\"/qn REBOOT=ReallySuppress\"\n"
        "  )\n"
        ")\n"
        "set \"RC=%ERRORLEVEL%\"\n"
        "if not \"%RC%\"==\"0\" (\n"
        "  echo [ERR] Installer exited with code %RC%. Try --interactive if wrapper flags differ.\n"
        "  exit /b %RC%\n"
        ")\n"
        "> \"%REC_ROOT%\\%S_ID%.receipt\" echo suite=%S_ID%\n"
        ">> \"%REC_ROOT%\\%S_ID%.receipt\" echo installer=%FOUND_INST%\n"
        ">> \"%REC_ROOT%\\%S_ID%.receipt\" echo note=Use -nosysteminfo in VM if SystemInfo scan stalls\n"
        "for %%K in (\"%ISO_DRV%\\keys\\%KEY_TAG%*.txt\") do if exist \"%%~fK\" (\n"
        "  echo [INFO] Official UL legacy key file: %%~fK\n"
        ")\n"
        "if exist \"%ISO_DRV%\\UL_LEGACY_KEYS.txt\" echo [INFO] All official UL legacy keys summary: %ISO_DRV%\\UL_LEGACY_KEYS.txt\n"
        "echo [OK] Installed %S_ID%; receipt written to %REC_ROOT%\\%S_ID%.receipt\n"
        "exit /b 0\n"
    )


def render_3dmark_readme_txt() -> str:
    return (
        "========================================================================\n"
        "Virtual Aero Glass - VAG-Bench-3DMark.iso Staging Guide (Tier D)\n"
        "LOCAL QA / BENCHMARK GATE ONLY - Do NOT publicly redistribute this ISO.\n"
        "========================================================================\n"
        "\n"
        "Official UL free legacy product keys on this disc:\n"
        "  - Root summary : UL_LEGACY_KEYS.txt\n"
        "  - Per-edition  : keys\\*_LicenseKey.txt\n"
        "  - Source       : https://benchmarks.ul.com/legacy-benchmarks\n"
        "\n"
        "3DMark suites depend on registry keys, COM registration, PhysX Legacy,\n"
        "and Futuremark SystemInfo, so they MUST be installed into C:\\.\n"
        "\n"
        "Supported installer paths under installers\\ (wildcard or per-suite subdir):\n"
        "  installers\\3DMark2000*.exe     (or installers\\3dmark2000\\*.exe)      Win2k/XP DX7\n"
        "  installers\\3DMark2001*.exe     (or installers\\3dmark2001\\*.exe)      Win2k/XP DX8.1\n"
        "  installers\\3DMark03*.exe       (or installers\\3dmark03\\*.exe)        XP/Vista/Win7 DX9\n"
        "  installers\\3DMark05*.exe       (or installers\\3dmark05\\*.exe)        XP/Vista/Win7 SM2\n"
        "  installers\\3DMark06*.exe       (or installers\\3dmark06\\*.exe)        XP/Vista/Win7 SM3\n"
        "  installers\\3DMark_Vantage*.exe (or installers\\3dmark-vantage\\*.exe)  Vista/Win7-11 DX10\n"
        "  installers\\3dmark11\\*setup*.exe (or installers\\3DMark11*.exe)        Vista PU/Win7-11 DX11\n"
        "\n"
        "Optional folders: prereqs\\, docs\\, keys\\ (preserved across rebuilds).\n"
        "\n"
        "Rebuild command on macOS host:\n"
        "  python3 Source/tools/vag-bench-iso.py --root \"$VAG_BENCH_ROOT\" build 3dmark\n"
    )


def render_pcmark_install_cmd() -> str:
    return (
        "@echo off\n"
        "setlocal EnableExtensions\n"
        "\n"
        "rem ============================================================================\n"
        "rem Virtual Aero Glass - VAG-Bench-PCMark.iso Tier D Guided Silent Installer\n"
        "rem LOCAL QA / BENCHMARK GATE ONLY - Do NOT publicly redistribute built ISOs.\n"
        "rem Compatible with: Windows XP SP3 (5.1) -> Windows 11 (10.0)\n"
        "rem ============================================================================\n"
        "\n"
        "set \"TARGET=%~1\"\n"
        "if \"%TARGET%\"==\"\" goto :usage\n"
        "if /I \"%TARGET%\"==\"list\" goto :list_installers\n"
        "\n"
        "if not defined VAG_BENCH_REC_ROOT set \"VAG_BENCH_REC_ROOT=C:\\vag\\installed\"\n"
        "set \"REC_ROOT=%VAG_BENCH_REC_ROOT%\"\n"
        "if not exist \"%REC_ROOT%\" mkdir \"%REC_ROOT%\"\n"
        "\n"
        "set \"ISO_DRV=%~d0\"\n"
        "if not exist \"%ISO_DRV%\\VAG_BENCH_PCMARK.TAG\" (\n"
        "  set \"ISO_DRV=\"\n"
        "  for %%D in (D E F G H I J K L M N O P Q R S T U V W X Y Z) do (\n"
        "    if not defined ISO_DRV if exist \"%%D:\\VAG_BENCH_PCMARK.TAG\" set \"ISO_DRV=%%D:\"\n"
        "  )\n"
        ")\n"
        "if not defined ISO_DRV (\n"
        "  echo [ERR] VAG_BENCH_PCMARK.TAG not found on D:-Z:.\n"
        "  exit /b 2\n"
        ")\n"
        "\n"
        "if /I \"%TARGET%\"==\"prereqs\" goto :install_prereqs\n"
        "if /I \"%TARGET%\"==\"pcmark2002\" goto :inst_2002\n"
        "if /I \"%TARGET%\"==\"pcmark04\" goto :inst_04\n"
        "if /I \"%TARGET%\"==\"pcmark05\" goto :inst_05\n"
        "if /I \"%TARGET%\"==\"pcmark-vantage\" goto :inst_vantage\n"
        "if /I \"%TARGET%\"==\"pcmark7\" goto :inst_pcmark7\n"
        "if /I \"%TARGET%\"==\"pcmark8\" goto :inst_pcmark8\n"
        "echo [ERR] Unknown PCMark target: %TARGET%\n"
        "goto :usage\n"
        "\n"
        ":usage\n"
        "echo Usage: install-suite.cmd ^<list^|prereqs^|pcmark2002^|pcmark04^|pcmark05^|pcmark-vantage^|pcmark7^|pcmark8^> [--interactive]\n"
        "exit /b 1\n"
        "\n"
        ":list_installers\n"
        "echo [PCMark ISO] Drive=%ISO_DRV%\n"
        "if exist \"%ISO_DRV%\\UL_LEGACY_KEYS.txt\" echo [KEYS] Root summary: %ISO_DRV%\\UL_LEGACY_KEYS.txt ^(also see %ISO_DRV%\\keys\\^)\n"
        "call :show_item \"pcmark2002\"     \"pcmark2002\"     \"PCMark2002*.exe\"\n"
        "call :show_item \"pcmark04\"       \"pcmark04\"       \"PCMark04*.exe\"\n"
        "call :show_item \"pcmark05\"       \"pcmark05\"       \"PCMark05*.exe\"\n"
        "call :show_item \"pcmark-vantage\" \"pcmark-vantage\" \"PCMark_Vantage*.exe\"\n"
        "call :show_item \"pcmark7\"        \"pcmark7\"        \"PCMark*7*.exe\"\n"
        "call :show_item \"pcmark8\"        \"pcmark8\"        \"PCMark*8*.exe\"\n"
        "exit /b 0\n"
        "\n"
        ":find_installer\n"
        "set \"FOUND_INST=\"\n"
        "set \"F_SUB=%~1\"\n"
        "set \"F_GLOB=%~2\"\n"
        "for %%F in (\"%ISO_DRV%\\installers\\%F_SUB%\\*setup*.exe\") do if not defined FOUND_INST if exist \"%%~fF\" set \"FOUND_INST=%%~fF\"\n"
        "for %%F in (\"%ISO_DRV%\\installers\\%F_SUB%\\*.exe\") do if not defined FOUND_INST if exist \"%%~fF\" set \"FOUND_INST=%%~fF\"\n"
        "for %%F in (\"%ISO_DRV%\\installers\\%F_SUB%\\*.msi\") do if not defined FOUND_INST if exist \"%%~fF\" set \"FOUND_INST=%%~fF\"\n"
        "for %%F in (\"%ISO_DRV%\\installers\\%F_GLOB%\") do if not defined FOUND_INST if exist \"%%~fF\" set \"FOUND_INST=%%~fF\"\n"
        "exit /b 0\n"
        "\n"
        ":show_item\n"
        "call :find_installer \"%~2\" \"%~3\"\n"
        "if defined FOUND_INST (\n"
        "  echo   [READY]   %~1 ^(%FOUND_INST%^)\n"
        ") else (\n"
        "  echo   [MISSING] %~1 ^(drop official installer under installers\\%~2\\ or installers\\%~3^)\n"
        ")\n"
        "exit /b 0\n"
        "\n"
        ":install_prereqs\n"
        "for %%M in (\"%ISO_DRV%\\prereqs\\systeminfo\\*.msi\") do (\n"
        "  echo   Installing Futuremark SystemInfo: %%~nxM\n"
        "  msiexec /i \"%%~fM\" /qn /norestart\n"
        ")\n"
        "exit /b 0\n"
        "\n"
        ":inst_2002\n"
        "call :run_suite \"pcmark2002\" \"pcmark2002\" \"PCMark2002*.exe\" \"%~2\" \"PCMark2002\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_04\n"
        "call :run_suite \"pcmark04\" \"pcmark04\" \"PCMark04*.exe\" \"%~2\" \"PCMark04\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_05\n"
        "call :run_suite \"pcmark05\" \"pcmark05\" \"PCMark05*.exe\" \"%~2\" \"PCMark05\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_vantage\n"
        "call :install_prereqs\n"
        "call :run_suite \"pcmark-vantage\" \"pcmark-vantage\" \"PCMark_Vantage*.exe\" \"%~2\" \"PCMarkVantage\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_pcmark7\n"
        "call :install_prereqs\n"
        "call :run_suite \"pcmark7\" \"pcmark7\" \"PCMark*7*.exe\" \"%~2\" \"PCMark7\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":inst_pcmark8\n"
        "call :install_prereqs\n"
        "call :run_suite \"pcmark8\" \"pcmark8\" \"PCMark*8*.exe\" \"%~2\" \"PCMark8\"\n"
        "exit /b %ERRORLEVEL%\n"
        "\n"
        ":run_suite\n"
        "set \"S_ID=%~1\"\n"
        "set \"S_SUB=%~2\"\n"
        "set \"S_GLOB=%~3\"\n"
        "set \"MODE=%~4\"\n"
        "set \"KEY_TAG=%~5\"\n"
        "call :find_installer \"%S_SUB%\" \"%S_GLOB%\"\n"
        "if not defined FOUND_INST (\n"
        "  echo [ERR] Installer missing for %S_ID% ^(expected installers\\%S_SUB%\\*.exe or installers\\%S_GLOB%^)\n"
        "  echo       Download officially from https://benchmarks.ul.com/legacy-benchmarks\n"
        "  exit /b 3\n"
        ")\n"
        "echo [PCMark] Launching %FOUND_INST% ...\n"
        "if /I \"%MODE%\"==\"--interactive\" (\n"
        "  \"%FOUND_INST%\"\n"
        ") else (\n"
        "  if /I \"%FOUND_INST:~-4%\"==\".msi\" (\n"
        "    msiexec /i \"%FOUND_INST%\" /qn /norestart\n"
        "  ) else (\n"
        "    \"%FOUND_INST%\" /s /v\"/qn REBOOT=ReallySuppress\"\n"
        "  )\n"
        ")\n"
        "set \"RC=%ERRORLEVEL%\"\n"
        "if not \"%RC%\"==\"0\" (\n"
        "  echo [ERR] Installer exited with code %RC%. Try --interactive if wrapper flags differ.\n"
        "  exit /b %RC%\n"
        ")\n"
        "> \"%REC_ROOT%\\%S_ID%.receipt\" echo suite=%S_ID%\n"
        ">> \"%REC_ROOT%\\%S_ID%.receipt\" echo installer=%FOUND_INST%\n"
        "for %%K in (\"%ISO_DRV%\\keys\\%KEY_TAG%*.txt\") do if exist \"%%~fK\" (\n"
        "  echo [INFO] Official UL legacy key file: %%~fK\n"
        ")\n"
        "if exist \"%ISO_DRV%\\UL_LEGACY_KEYS.txt\" echo [INFO] All official UL legacy keys summary: %ISO_DRV%\\UL_LEGACY_KEYS.txt\n"
        "echo [OK] Installed %S_ID%; receipt written to %REC_ROOT%\\%S_ID%.receipt\n"
        "exit /b 0\n"
    )


def render_pcmark_readme_txt() -> str:
    return (
        "========================================================================\n"
        "Virtual Aero Glass - VAG-Bench-PCMark.iso Staging Guide (Tier D)\n"
        "LOCAL QA / BENCHMARK GATE ONLY - Do NOT publicly redistribute this ISO.\n"
        "========================================================================\n"
        "\n"
        "Official UL free legacy product keys on this disc:\n"
        "  - Root summary : UL_LEGACY_KEYS.txt\n"
        "  - Per-edition  : keys\\*_LicenseKey.txt\n"
        "  - Source       : https://benchmarks.ul.com/legacy-benchmarks\n"
        "\n"
        "PCMark suites depend on Futuremark SystemInfo, MSI registration, WMP,\n"
        "and writable system disk workloads, so they MUST be installed into C:\\.\n"
        "\n"
        "Supported installer paths under installers\\ (wildcard or per-suite subdir):\n"
        "  installers\\PCMark2002*.exe     (or installers\\pcmark2002\\*.exe)      Win2k/XP\n"
        "  installers\\PCMark04*.exe       (or installers\\pcmark04\\*.exe)        Win2k/XP\n"
        "  installers\\PCMark05*.exe       (or installers\\pcmark05\\*.exe)        XP/Vista\n"
        "  installers\\PCMark_Vantage*.exe (or installers\\pcmark-vantage\\*.exe)  Vista/Win7\n"
        "  installers\\PCMark*7*.exe       (or installers\\pcmark7\\*.exe)         Win7/Win8/Win10/Win11\n"
        "  installers\\pcmark8\\*setup*.exe (or installers\\PCMark*8*.exe)        Win7/Win8/Win8.1/Win10/Win11\n"
        "\n"
        "Optional folders: prereqs\\, docs\\, keys\\ (preserved across rebuilds).\n"
        "\n"
        "Rebuild command on macOS host:\n"
        "  python3 Source/tools/vag-bench-iso.py --root \"$VAG_BENCH_ROOT\" build pcmark\n"
    )


def _tool_is_staged(staging_root: Path, catalog: dict, tool: dict) -> bool:
    s_cfg = catalog["suites"][tool["iso"]]
    base = staging_root / s_cfg["staging_subdir"] / tool["staging_relpath"]
    if not base.is_dir():
        return False

    def match_pattern(pat: str) -> bool:
        if any(ch in pat for ch in "*?[]"):
            return any(
                p.exists() and not is_macos_clutter(p.name)
                for p in base.glob(pat)
            )
        target = base / pat
        return target.exists() and not is_macos_clutter(target.name)

    expected_all = tool.get("expected_files", [])
    expected_any = tool.get("expected_files_any", [])
    if expected_all:
        return all(match_pattern(rel) for rel in expected_all)
    if expected_any:
        return any(match_pattern(rel) for rel in expected_any)

    # Fallback when neither expected_files nor expected_files_any is declared:
    # ignore macOS clutter and placeholder README files.
    for entry in base.iterdir():
        if is_macos_clutter(entry.name) or entry.name in PLACEHOLDER_NAMES or entry.name == "__MACOSX":
            continue
        return True
    return False


def render_top_level_readme_md(catalog: dict, bench_root: Path) -> str:
    staging_root = bench_root / "staging"
    ready_rows = []
    missing_rows = []
    for t in catalog["tools"]:
        staged = _tool_is_staged(staging_root, catalog, t)
        os_span = f"{t['os_min']}–{t['os_max']} ({'/'.join(t['arch'])})"
        row = (
            f"| `{t['id']}` | {t['tier']} 级 | `{t['iso']}` | "
            f"`staging/{t['iso']}/{t['staging_relpath']}/` | "
            f"{os_span} | {t['notes']} |"
        )
        if staged:
            ready_rows.append(row)
        else:
            missing_rows.append(
                f"| `{t['id']}` | {t['tier']} 级 | `{t['iso']}` | "
                f"`staging/{t['iso']}/{t['staging_relpath']}/` | "
                f"{os_span} | {t['official_url']} |"
            )

    iso_rows = []
    for sk, s_cfg in catalog["suites"].items():
        iso_p = bench_root / "isos" / s_cfg["iso_name"]
        man_p = bench_root / "manifests" / f"{iso_p.stem}.manifest.json"
        if iso_p.is_file():
            sz_mb = iso_p.stat().st_size / (1024 * 1024)
            fcount = "-"
            if man_p.is_file():
                try:
                    fcount = str(json.loads(man_p.read_text(encoding="utf-8")).get("file_count", "-"))
                except Exception:
                    fcount = "?"
            iso_rows.append(f"| `{s_cfg['iso_name']}` | 已构建 | {sz_mb:.2f} MiB | {fcount} | `UDF 1.02` |")
        else:
            iso_rows.append(f"| `{s_cfg['iso_name']}` | 未构建 | - | - | `UDF 1.02` |")

    ready_table = (
        "\n".join(ready_rows)
        if ready_rows
        else "| *(暂无已就绪工具，请运行 `vag-bench-iso.py sync` 或放入手工套件)* | - | - | - | - | - |"
    )
    missing_table = (
        "\n".join(missing_rows)
        if missing_rows
        else "| *(全部编目工具均已就绪)* | - | - | - | - | - |"
    )

    return (
        "# Virtual Aero Glass 本地只读跑分与评测 ISO 运维手册\n"
        "\n"
        "> **⚠️ 合规与发行隔离声明（仅限本地质量门禁）**：本目录及生成的 `*.iso` 仅用于本机 QA/回归质量门禁，包含第三方受版权保护或专有软件（Sysinternals / CPU-Z / Cinebench / Unigine / 3DMark / PCMark 等），**严禁提交到 git 仓库、严禁随 App/Release 打包或对外公开发行**。\n"
        f"> **运维根目录**：`{bench_root}`  \n"
        "> **核心制盘标准**：macOS 原生 `hdiutil makehybrid -udf -udf-version 1.02` + 原子 `rename(2)` 替换（兼容 **Win2k / XP SP3 → Win11** 全代原生 `udfs.sys`，支持 >4 GiB 单文件、255 字符长名与 UTF-16 中文名）。\n"
        "\n"
        "---\n"
        "\n"
        "## 1. 当前已构建 ISO 状态\n"
        "\n"
        "| ISO 文件 | 状态 | 体积 | 文件数 | 文件系统 |\n"
        "|---|---|---:|---:|---|\n"
        + "\n".join(iso_rows)
        + "\n\n"
        "---\n"
        "\n"
        "## 2. 日常运维命令（宿主机 macOS）\n"
        "\n"
        "```bash\n"
        f"export VAG_BENCH_ROOT=\"{bench_root}\"\n"
        "\n"
        "# 1. 查看当前已就绪/待放入工具与已构建 ISO 状态\n"
        "python3 Source/tools/vag-bench-iso.py status\n"
        "\n"
        "# 2. 同步仓库 Source/Build 最新产物 + 官方无 CAPTCHA 直链工具\n"
        "python3 Source/tools/vag-bench-iso.py sync\n"
        "\n"
        "# 3. 一键重制只读 UDF 1.02 ISO（原子替换，不中断运行中的 VM）\n"
        "python3 Source/tools/vag-bench-iso.py build portable\n"
        "python3 Source/tools/vag-bench-iso.py build 3dmark\n"
        "python3 Source/tools/vag-bench-iso.py build pcmark\n"
        "\n"
        "# 4. 挂载校验 UDF 1.02 规范与全部文件 SHA-256\n"
        "python3 Source/tools/vag-bench-iso.py verify all\n"
        "```\n"
        "\n"
        "---\n"
        "\n"
        "## 3. 挂载到 Windows 虚拟机（支持多台 VM 并发只读挂载）\n"
        "\n"
        "- **GUI 方式**：在 Virtual Aero Glass 菜单栏点击 **Devices → Connect Image…**，选择 `isos/VAG-Bench-*.iso`（支持一次多选挂入 Slot 0–3）。\n"
        "- **跨代 CLI / 自动化方式**：\n"
        "  ```bash\n"
        "  python3 Source/tools/vag-ctl.py --vm <vm-name> insert-disc \\\n"
        f"    \"{bench_root}/isos/VAG-Bench-Portable.iso\" --slot 1\n"
        "  ```\n"
        "- **多机并发安全**：QEMU 默认共享读锁（`readonly=on`）原生支持多台 VM 同时挂同一张 ISO，**切勿配置 `file.locking=off`**。\n"
        "\n"
        "---\n"
        "\n"
        "## 4. 在 Windows 虚拟机内调用（Win2k/XP SP3 → Win11 自动选代）\n"
        "\n"
        "```cmd\n"
        "rem 查看本机 NT 版本、架构、mklink 能力与按 OS 过滤后的工具状态\n"
        "E:\\vag-bench-run.cmd list\n"
        "\n"
        "rem 跨代自动路由示例（自动按 NT Build 与 x86/x64 选兼容版，不兼容返回 rc=4）\n"
        "E:\\vag-bench-run.cmd 7za\n"
        "E:\\vag-bench-run.cmd coremark\n"
        "E:\\vag-bench-run.cmd stream\n"
        "E:\\vag-bench-run.cmd diskspd\n"
        "E:\\vag-bench-run.cmd crystaldiskmark\n"
        "E:\\vag-bench-run.cmd cinebench\n"
        "E:\\vag-bench-run.cmd unigine\n"
        "E:\\vag-bench-run.cmd d3dprobe --json -\n"
        "E:\\vag-bench-run.cmd vag-dxtest\n"
        "E:\\vag-bench-run.cmd wine-dx d3d9\n"
        "\n"
        "rem D 级从 VAG-Bench-3DMark.iso / VAG-Bench-PCMark.iso 引导静默安装\n"
        "E:\\vag-bench-run.cmd 3dmark06\n"
        "E:\\vag-bench-run.cmd 3dmark11\n"
        "E:\\vag-bench-run.cmd pcmark7\n"
        "```\n"
        "\n"
        "---\n"
        "\n"
        "## 5. 工具清单状态\n"
        "\n"
        "### 5.1 已就绪入盘工具（READY）\n"
        "\n"
        "| 工具 ID | 分级 | 目标 ISO | Staging 相对路径 | OS/架构范围 | 说明 |\n"
        "|---|---|---|---|---|---|\n"
        + ready_table
        + "\n\n"
        "### 5.2 未入盘 / 需官网手工下载或按需跳过清单（MISSING / SKIPPED）\n"
        "\n"
        "> 说明：商业付费新版 **Steam 3DMark / PCMark 10** 已按要求跳过；受 Cloudflare/防机器人保护站点（如 TechPowerUp GPU-Z、Geeks3D FurMark/GpuTest）或已下架官方直链的历史版（Cinebench R11.5/R20/2024）需按需经浏览器手动下载后放入对应路径再执行 `build`。\n"
        "\n"
        "| 工具 ID | 分级 | 目标 ISO | 待放入路径 | OS/架构范围 | 官方页面 |\n"
        "|---|---|---|---|---|---|\n"
        + missing_table
        + "\n"
    )


def _refresh_suite_templates(
    root: Path,
    catalog: dict,
    suite_key: str,
    *,
    runner_cmd_path: Path,
    catalog_path: Path,
    force: bool,
) -> None:
    s_cfg = catalog["suites"][suite_key]
    s_dir = root / "staging" / s_cfg["staging_subdir"]
    s_dir.mkdir(parents=True, exist_ok=True)
    for cat in s_cfg.get("categories", []):
        (s_dir / cat).mkdir(parents=True, exist_ok=True)

    if suite_key == "portable":
        if runner_cmd_path.is_file() and (force or not (s_dir / "vag-bench-run.cmd").exists()):
            write_text_atomic(s_dir / "vag-bench-run.cmd", runner_cmd_path.read_text(encoding="utf-8"), crlf=True)
        if catalog_path.is_file() and (force or not (s_dir / "catalog.json").exists()):
            copy_file_atomic(catalog_path, s_dir / "catalog.json")
        if force or not (s_dir / "README.txt").exists():
            write_text_atomic(s_dir / "README.txt", render_portable_readme_txt(), crlf=True)
        mem_readme = s_dir / "mem" / "README.txt"
        if force or not mem_readme.exists():
            write_text_atomic(
                mem_readme,
                (
                    "Memory bandwidth benchmark directory.\n"
                    "Expected STREAM binaries:\n"
                    "  mem\\stream\\stream_st_x86.exe / stream_mt_x86.exe (XP+)\n"
                    "  mem\\stream\\stream_st_x64.exe / stream_mt_x64.exe (Win7+ x64)\n"
                ),
                crlf=True,
            )
    elif suite_key == "3dmark":
        for sub in ("prereqs/dxredist", "prereqs/openal", "prereqs/physx_legacy", "prereqs/systeminfo", "installers", "docs", "keys"):
            (s_dir / sub).mkdir(parents=True, exist_ok=True)
        if force or not (s_dir / "install-suite.cmd").exists():
            write_text_atomic(s_dir / "install-suite.cmd", render_3dmark_install_cmd(), crlf=True)
        if force or not (s_dir / "README.txt").exists():
            write_text_atomic(s_dir / "README.txt", render_3dmark_readme_txt(), crlf=True)
    elif suite_key == "pcmark":
        for sub in ("prereqs/systeminfo", "installers", "docs", "keys"):
            (s_dir / sub).mkdir(parents=True, exist_ok=True)
        if force or not (s_dir / "install-suite.cmd").exists():
            write_text_atomic(s_dir / "install-suite.cmd", render_pcmark_install_cmd(), crlf=True)
        if force or not (s_dir / "README.txt").exists():
            write_text_atomic(s_dir / "README.txt", render_pcmark_readme_txt(), crlf=True)


# ---------------------------------------------------------------------------
# Subcommands
# ---------------------------------------------------------------------------

def cmd_init(args: argparse.Namespace, catalog: dict) -> int:
    root = Path(args.root).expanduser()
    (root / "isos").mkdir(parents=True, exist_ok=True)
    (root / "manifests").mkdir(parents=True, exist_ok=True)

    force = not args.no_refresh_scripts
    for suite_key, s_cfg in catalog["suites"].items():
        s_dir = root / "staging" / s_cfg["staging_subdir"]
        _refresh_suite_templates(
            root,
            catalog,
            suite_key,
            runner_cmd_path=Path(args.runner_cmd),
            catalog_path=Path(args.catalog),
            force=force,
        )
        tag_path = s_dir / s_cfg["tag_file"]
        if force or not tag_path.exists():
            tag_text = (
                f"suite={suite_key}\n"
                f"volume={s_cfg['volume_name']}\n"
                f"udf_version={catalog.get('udf_version', '1.02')}\n"
                f"schema_version={catalog.get('schema_version', 2)}\n"
            )
            write_text_atomic(tag_path, tag_text, crlf=True)

    if force or not (root / "README.md").exists():
        write_text_atomic(root / "README.md", render_top_level_readme_md(catalog, root), crlf=False)

    print(f"[init] Initialized benchmark root: {root}")
    return 0


def cmd_sync(args: argparse.Namespace, catalog: dict) -> int:
    root = Path(args.root).expanduser()
    staging_root = root / "staging"
    if not staging_root.exists():
        init_ns = argparse.Namespace(
            root=str(root),
            catalog=args.catalog,
            runner_cmd=args.runner_cmd,
            no_refresh_scripts=False,
        )
        cmd_init(init_ns, catalog)

    only_ids = set(x.strip() for x in args.only.split(",") if x.strip()) if args.only else None
    repo_root = Path(args.repo_root).expanduser()

    synced: list[str] = []
    skipped_present: list[str] = []
    skipped_missing_local: list[str] = []
    manual: list[str] = []
    errors: list[str] = []

    for tool in catalog["tools"]:
        tid = tool["id"]
        if only_ids is not None and tid not in only_ids:
            continue
        acq = tool["acquisition"]
        s_cfg = catalog["suites"][tool["iso"]]
        dest_dir = staging_root / s_cfg["staging_subdir"] / tool["staging_relpath"]

        if acq == "manual_download":
            if _tool_is_staged(staging_root, catalog, tool):
                skipped_present.append(tid)
            else:
                manual.append(tid)
            continue

        if not args.force and _tool_is_staged(staging_root, catalog, tool):
            skipped_present.append(tid)
            continue

        if acq == "local_build":
            if args.skip_local:
                continue
            try:
                copied_any = False
                for src_spec in tool.get("local_sources", []):
                    stype = src_spec["source"]
                    if stype == "repo":
                        candidates = src_spec.get("paths") or [src_spec["path"]]
                        chosen: Path | None = None
                        for rel in candidates:
                            cand = repo_root / rel
                            if cand.is_file():
                                chosen = cand
                                break
                        if chosen is None:
                            print(f"  [WARN] {tid}: local build artifact missing: {candidates}")
                            continue
                        copy_file_atomic(chosen, dest_dir / _safe_rel_path(src_spec["copy_to"]))
                        copied_any = True
                    elif stype == "repo_glob":
                        matches = sorted(glob.glob(str(repo_root / src_spec["glob"])))
                        if not matches:
                            print(f"  [WARN] {tid}: no files matching {src_spec['glob']}")
                            continue
                        sub_dst = dest_dir / _safe_rel_path(src_spec.get("copy_dir", ".")) if src_spec.get("copy_dir", ".") != "." else dest_dir
                        for m in matches:
                            mp = Path(m)
                            if mp.is_file():
                                copy_file_atomic(mp, sub_dst / mp.name)
                                copied_any = True
                if copied_any and _tool_is_staged(staging_root, catalog, tool):
                    synced.append(tid)
                    print(f"  [SYNC-LOCAL] {tid} -> {dest_dir}")
                else:
                    skipped_missing_local.append(tid)
            except Exception as exc:
                errors.append(f"{tid}: {exc}")
                print(f"  [ERR] {tid}: {exc}", file=sys.stderr)

        elif acq == "official_direct":
            if args.skip_network:
                continue
            try:
                with tempfile.TemporaryDirectory(prefix="vag-bench-dl-") as tmp_dir:
                    tmp_root = Path(tmp_dir)
                    for asset in tool.get("assets", []):
                        dl_file = tmp_root / asset["filename"]
                        print(f"  [FETCH] {tid}: {asset['url']}")
                        digest = download_to_file(
                            asset["url"],
                            dl_file,
                            expected_sha256=asset.get("sha256"),
                            user_agent=asset.get("user_agent"),
                        )
                        print(f"          sha256={digest} ({dl_file.stat().st_size} B)")
                        target_base = dest_dir / _safe_rel_path(asset["extract_subdir"]) if asset.get("extract_subdir") else dest_dir
                        atype = asset.get("archive_type", "raw")
                        if atype == "raw":
                            copy_file_atomic(dl_file, target_base / _safe_rel_path(asset["target"]))
                        elif atype == "zip":
                            extract_zip_mapped(
                                dl_file,
                                target_base,
                                extract_map=asset.get("extract_map"),
                                extract_glob_map=asset.get("extract_glob_map"),
                                strip_prefix=asset.get("strip_prefix"),
                                skip_prefixes=tuple(asset.get("skip_prefixes", ())),
                            )
                        elif atype == "7z":
                            extract_7z_mapped(dl_file, target_base, asset["extract_map"])
                        else:
                            raise ValueError(f"Unsupported archive_type: {atype}")
                synced.append(tid)
                print(f"  [SYNC-NET]   {tid} -> {dest_dir}")
            except Exception as exc:
                errors.append(f"{tid}: {exc}")
                print(f"  [ERR] {tid}: {exc}", file=sys.stderr)

    print(
        f"[sync] Summary: synced={len(synced)}, already_staged={len(skipped_present)}, "
        f"missing_local={len(skipped_missing_local)}, manual_dropin={len(manual)}, errors={len(errors)}"
    )
    return 1 if errors else 0


def _collect_staging_files(staging_dir: Path, *, exclude: set[str] | None = None) -> list[dict]:
    entries: list[dict] = []
    exclude = exclude or set()
    for root, dirs, files in os.walk(staging_dir):
        dirs.sort()
        files.sort()
        root_path = Path(root)
        for dn in dirs:
            dp = root_path / dn
            if dp.is_symlink():
                raise ValueError(f"Symlink directory not allowed in ISO staging tree: {dp}")
        for fn in files:
            if is_macos_clutter(fn):
                continue
            full = root_path / fn
            if full.is_symlink():
                raise ValueError(f"Symlink file not allowed in ISO staging tree: {full}")
            rel = full.relative_to(staging_dir).as_posix()
            if rel in exclude:
                continue
            entries.append(
                {
                    "path": rel,
                    "size": full.stat().st_size,
                    "sha256": sha256_file(full),
                }
            )
    entries.sort(key=lambda item: item["path"])
    return entries


def build_single_suite(
    root: Path,
    catalog: dict,
    suite_key: str,
    *,
    runner_cmd_path: Path,
    catalog_path: Path,
    refresh_scripts: bool = True,
    volume_name_override: str | None = None,
    output_override: Path | None = None,
) -> dict:
    if suite_key not in catalog["suites"]:
        raise ValueError(f"Unknown suite {suite_key!r}; valid: {sorted(catalog['suites'].keys())}")
    s_cfg = catalog["suites"][suite_key]
    staging_dir = root / "staging" / s_cfg["staging_subdir"]
    if not staging_dir.is_dir():
        raise FileNotFoundError(
            f"Staging directory does not exist: {staging_dir} (run 'init' first)"
        )

    volume_name = validate_volume_name(volume_name_override or s_cfg["volume_name"])
    iso_path = output_override or (root / "isos" / s_cfg["iso_name"])
    manifest_path = root / "manifests" / f"{iso_path.stem}.manifest.json"
    iso_path.parent.mkdir(parents=True, exist_ok=True)
    manifest_path.parent.mkdir(parents=True, exist_ok=True)

    # Refresh tag & suite templates (including 3dmark/pcmark install-suite.cmd!)
    built_utc = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    tag_text = (
        f"suite={suite_key}\n"
        f"volume={volume_name}\n"
        f"udf_version=1.02\n"
        f"built_utc={built_utc}\n"
    )
    write_text_atomic(staging_dir / s_cfg["tag_file"], tag_text, crlf=True)

    if refresh_scripts:
        _refresh_suite_templates(
            root,
            catalog,
            suite_key,
            runner_cmd_path=runner_cmd_path,
            catalog_path=catalog_path,
            force=True,
        )

    removed_clutter = clean_macos_clutter(staging_dir)
    if removed_clutter:
        print(f"[build:{suite_key}] Cleaned {len(removed_clutter)} macOS clutter entries")

    payload_entries = _collect_staging_files(staging_dir, exclude={"SHA256SUMS.txt"})
    if not payload_entries:
        raise RuntimeError(f"Staging directory is empty: {staging_dir}")
    sums_lines = [f"{e['sha256']}  {e['path']}" for e in payload_entries]
    write_text_atomic(staging_dir / "SHA256SUMS.txt", "\n".join(sums_lines) + "\n", crlf=True)

    all_entries = _collect_staging_files(staging_dir)

    tmp_iso = iso_path.parent / f".{iso_path.stem}.{os.getpid()}.tmp.iso"
    if tmp_iso.exists():
        tmp_iso.unlink()

    cmd = [
        "hdiutil",
        "makehybrid",
        "-udf",
        "-udf-version",
        "1.02",
        "-default-volume-name",
        volume_name,
        "-o",
        str(tmp_iso),
        str(staging_dir),
    ]
    print(f"[build:{suite_key}] Mastering UDF 1.02 ISO -> {iso_path}")
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
        if proc.returncode != 0:
            raise RuntimeError(f"hdiutil makehybrid failed (rc={proc.returncode}): {proc.stderr.strip()}")
        if not tmp_iso.is_file():
            raise RuntimeError(f"hdiutil completed but expected output missing: {tmp_iso}")

        udf_info = inspect_udf_iso(tmp_iso)
        if not udf_info["pure_udf_102"]:
            raise RuntimeError(f"Built ISO failed pure UDF 1.02 check: {udf_info}")

        iso_sha = sha256_file(tmp_iso)
        iso_size = tmp_iso.stat().st_size
        os.replace(tmp_iso, iso_path)
    finally:
        if tmp_iso.exists():
            tmp_iso.unlink(missing_ok=True)

    manifest = {
        "schema_version": 2,
        "suite": suite_key,
        "iso_name": iso_path.name,
        "iso_path": str(iso_path),
        "volume_name": volume_name,
        "tag_file": s_cfg["tag_file"],
        "udf_version": "1.02",
        "udf_check": udf_info,
        "built_utc": built_utc,
        "iso_size_bytes": iso_size,
        "iso_sha256": iso_sha,
        "file_count": len(all_entries),
        "payload_total_bytes": sum(e["size"] for e in all_entries),
        "files": all_entries,
    }
    write_text_atomic(manifest_path, json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")

    if refresh_scripts:
        write_text_atomic(root / "README.md", render_top_level_readme_md(catalog, root), crlf=False)

    print(
        f"[build:{suite_key}] OK: {iso_path.name} ({iso_size / (1024 * 1024):.2f} MiB, "
        f"{len(all_entries)} files, UDF {udf_info['revisions'][0]}, sha256={iso_sha[:16]}...)"
    )
    print(f"[build:{suite_key}] Manifest: {manifest_path}")
    return manifest


def cmd_build(args: argparse.Namespace, catalog: dict) -> int:
    root = Path(args.root).expanduser()
    targets = list(catalog["suites"].keys()) if args.suite == "all" else [args.suite]
    if len(targets) > 1 and (args.output or args.volume_name):
        raise ValueError("--output and --volume-name cannot be used with suite='all'")
    for suite_key in targets:
        build_single_suite(
            root,
            catalog,
            suite_key,
            runner_cmd_path=Path(args.runner_cmd),
            catalog_path=Path(args.catalog),
            refresh_scripts=not args.no_refresh_scripts,
            volume_name_override=args.volume_name,
            output_override=Path(args.output).expanduser() if args.output else None,
        )
    return 0


def _extract_device_from_plist(raw_stdout: bytes) -> str | None:
    if not raw_stdout:
        return None
    try:
        doc = plistlib.loads(raw_stdout)
    except Exception:
        return None
    if isinstance(doc, dict):
        entities = doc.get("system-entities")
        if isinstance(entities, list):
            for ent in entities:
                if isinstance(ent, dict) and ent.get("dev-entry"):
                    return str(ent["dev-entry"])
        for key in ("WholeDisk", "DeviceNode", "dev-entry"):
            if doc.get(key):
                val = str(doc[key])
                return val if val.startswith("/dev/") else f"/dev/{val}"
    return None


def attach_iso_readonly(iso_path: Path, mountpoint: Path) -> tuple[str | None, str]:
    """
    Attach an ISO read-only to mountpoint without Finder browsing.
    Uses structured plist output (--plist / -plist) with explicit timeouts.
    """
    mountpoint.mkdir(parents=True, exist_ok=True)
    diskutil_cmd = [
        "diskutil",
        "image",
        "attach",
        "--plist",
        "--readOnly",
        "--mountOptions",
        "nobrowse",
        "--mountPoint",
        str(mountpoint),
        str(iso_path),
    ]
    proc = subprocess.run(diskutil_cmd, capture_output=True, timeout=60)
    if proc.returncode == 0:
        dev = _extract_device_from_plist(proc.stdout)
        if not dev:
            text = proc.stdout.decode("utf-8", errors="replace")
            m = re.search(r"(/dev/disk\d+)|\b(disk\d+)\b", text)
            if m:
                dev = m.group(1) or f"/dev/{m.group(2)}"
        return (dev, "diskutil")

    hdi_cmd = [
        "hdiutil",
        "attach",
        "-plist",
        "-readonly",
        "-nobrowse",
        "-noverify",
        "-mountpoint",
        str(mountpoint),
        str(iso_path),
    ]
    proc2 = subprocess.run(hdi_cmd, capture_output=True, timeout=60)
    if proc2.returncode != 0:
        raise RuntimeError(
            f"Failed to attach ISO {iso_path}: "
            f"diskutil={proc.stderr.decode('utf-8', errors='replace').strip()} | "
            f"hdiutil={proc2.stderr.decode('utf-8', errors='replace').strip()}"
        )
    dev = _extract_device_from_plist(proc2.stdout)
    if not dev:
        text = proc2.stdout.decode("utf-8", errors="replace")
        m = re.search(r"(/dev/disk\d+)|\b(disk\d+)\b", text)
        if m:
            dev = m.group(1) or f"/dev/{m.group(2)}"
    return (dev, "hdiutil")


def detach_iso(device: str | None, mountpoint: Path) -> None:
    targets = [t for t in (device, str(mountpoint)) if t]
    for tgt in targets:
        try:
            r = subprocess.run(["diskutil", "eject", tgt], capture_output=True, timeout=30)
            if r.returncode == 0:
                return
        except subprocess.TimeoutExpired:
            pass
    for tgt in targets:
        try:
            r = subprocess.run(["diskutil", "unmount", "force", tgt], capture_output=True, timeout=30)
            if r.returncode == 0:
                break
        except subprocess.TimeoutExpired:
            pass
    for tgt in targets:
        try:
            r = subprocess.run(["hdiutil", "detach", tgt, "-force"], capture_output=True, timeout=30)
            if r.returncode == 0:
                return
        except subprocess.TimeoutExpired:
            pass


def verify_iso(
    iso_path: Path,
    *,
    manifest_path: Path | None = None,
    expected_tag_file: str | None = None,
) -> dict:
    if not iso_path.is_file():
        raise FileNotFoundError(f"ISO not found: {iso_path}")

    udf_info = inspect_udf_iso(iso_path)
    if not udf_info["pure_udf_102"]:
        raise AssertionError(f"ISO is not pure UDF 1.02: {udf_info}")

    manifest = None
    if manifest_path and manifest_path.is_file():
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        actual_size = iso_path.stat().st_size
        if actual_size != manifest["iso_size_bytes"]:
            raise AssertionError(
                f"ISO size mismatch: actual={actual_size}, manifest={manifest['iso_size_bytes']}"
            )
        actual_iso_sha = sha256_file(iso_path)
        if actual_iso_sha != manifest["iso_sha256"]:
            raise AssertionError(
                f"ISO SHA-256 mismatch: actual={actual_iso_sha}, manifest={manifest['iso_sha256']}"
            )
        if not expected_tag_file:
            expected_tag_file = manifest.get("tag_file")

    verified_files = 0
    with tempfile.TemporaryDirectory(prefix="vag-bench-mnt-", dir="/tmp") as tmp_dir:
        mnt = Path(tmp_dir) / "vol"
        device: str | None = None
        try:
            device, _ = attach_iso_readonly(iso_path, mnt)
            if expected_tag_file and not (mnt / expected_tag_file).is_file():
                raise AssertionError(f"Missing expected root tag file on mounted ISO: {expected_tag_file}")

            mounted_map: dict[str, tuple[int, str]] = {}
            for cur, dirs, files in os.walk(mnt):
                dirs.sort()
                files.sort()
                cur_p = Path(cur)
                for fn in files:
                    fp = cur_p / fn
                    rel = fp.relative_to(mnt).as_posix()
                    mounted_map[rel] = (fp.stat().st_size, sha256_file(fp))

            sums_file = mnt / "SHA256SUMS.txt"
            if sums_file.is_file():
                for line in sums_file.read_text(encoding="utf-8").splitlines():
                    line = line.strip()
                    if not line:
                        continue
                    exp_sha, rel_path = line.split("  ", 1)
                    if rel_path not in mounted_map:
                        raise AssertionError(f"SHA256SUMS.txt lists missing file: {rel_path}")
                    if mounted_map[rel_path][1] != exp_sha:
                        raise AssertionError(
                            f"SHA256SUMS.txt mismatch for {rel_path}: "
                            f"actual={mounted_map[rel_path][1]} expected={exp_sha}"
                        )

            if manifest is not None:
                expected_map = {e["path"]: (e["size"], e["sha256"]) for e in manifest["files"]}
                missing = sorted(set(expected_map) - set(mounted_map))
                extra = sorted(set(mounted_map) - set(expected_map))
                if missing or extra:
                    raise AssertionError(f"Manifest file set mismatch: missing={missing}, extra={extra}")
                for rel, (exp_size, exp_sha) in expected_map.items():
                    act_size, act_sha = mounted_map[rel]
                    if act_size != exp_size or act_sha != exp_sha:
                        raise AssertionError(
                            f"File integrity mismatch for {rel}: "
                            f"actual=({act_size}, {act_sha}) expected=({exp_size}, {exp_sha})"
                        )
            verified_files = len(mounted_map)
        finally:
            detach_iso(device, mnt)

    return {
        "iso_path": str(iso_path),
        "udf_version": udf_info["revisions"][0],
        "pure_udf_102": udf_info["pure_udf_102"],
        "verified_files": verified_files,
        "manifest_verified": manifest is not None,
    }


def cmd_verify(args: argparse.Namespace, catalog: dict) -> int:
    root = Path(args.root).expanduser() if args.root else None
    target = args.target

    items: list[tuple[Path, Path | None, str | None]] = []
    if target == "all":
        assert root is not None
        for s_cfg in catalog["suites"].values():
            iso_p = root / "isos" / s_cfg["iso_name"]
            if iso_p.is_file():
                items.append((iso_p, root / "manifests" / f"{iso_p.stem}.manifest.json", s_cfg["tag_file"]))
        if not items:
            print(f"[verify] No built ISOs found under {root / 'isos'}", file=sys.stderr)
            return 1
    elif target in catalog["suites"]:
        assert root is not None
        s_cfg = catalog["suites"][target]
        iso_p = root / "isos" / s_cfg["iso_name"]
        m_p = Path(args.manifest).expanduser() if args.manifest else (root / "manifests" / f"{iso_p.stem}.manifest.json")
        items.append((iso_p, m_p, s_cfg["tag_file"]))
    else:
        iso_p = Path(target).expanduser()
        m_p = Path(args.manifest).expanduser() if args.manifest else None
        items.append((iso_p, m_p, None))

    for iso_p, m_p, tag_f in items:
        res = verify_iso(iso_p, manifest_path=m_p, expected_tag_file=tag_f)
        print(
            f"[verify] PASS: {iso_p.name} | UDF={res['udf_version']} (pure={res['pure_udf_102']}) | "
            f"files={res['verified_files']} | manifest={res['manifest_verified']}"
        )
    return 0


def cmd_status(args: argparse.Namespace, catalog: dict) -> int:
    root = Path(args.root).expanduser()
    staging_root = root / "staging"
    print(f"Benchmark Root: {root}")
    print("\n=== Suites / Built ISOs ===")
    for suite_key, s_cfg in catalog["suites"].items():
        iso_p = root / "isos" / s_cfg["iso_name"]
        man_p = root / "manifests" / f"{iso_p.stem}.manifest.json"
        if iso_p.is_file():
            udf = inspect_udf_iso(iso_p)
            sz_mb = iso_p.stat().st_size / (1024 * 1024)
            print(
                f"  [{suite_key:8s}] BUILT   {iso_p.name:24s} {sz_mb:7.2f} MiB  "
                f"UDF={','.join(udf['revisions'])}  manifest={'OK' if man_p.is_file() else 'MISSING'}"
            )
        else:
            print(f"  [{suite_key:8s}] NOT_BUILT ({s_cfg['iso_name']})")

    print("\n=== Catalog Tools ===")
    ready = 0
    total = len(catalog["tools"])
    for t in catalog["tools"]:
        staged = _tool_is_staged(staging_root, catalog, t)
        if staged:
            ready += 1
        mark = "READY  " if staged else "MISSING"
        print(
            f"  [{mark}] {t['id']:22s} Tier={t['tier']} ISO={t['iso']:8s} "
            f"acq={t['acquisition']:15s} -> staging/{t['iso']}/{t['staging_relpath']}"
        )
    print(f"\nTotal tools staged: {ready}/{total}")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="vag-bench-iso.py",
        description=(
            "Virtual Aero Glass Local QA Read-Only Benchmark ISO Toolchain (UDF 1.02). "
            "LOCAL QA GATE ONLY — generated ISOs may include third-party copyrighted software "
            "and must never be committed or publicly distributed."
        ),
    )
    parser.add_argument(
        "--root",
        default=os.environ.get(ENV_BENCH_ROOT),
        help=f"Local Benchmarks root directory (required unless {ENV_BENCH_ROOT} is set)",
    )
    parser.add_argument("--catalog", default=str(DEFAULT_CATALOG_PATH), help="Path to BenchISO catalog.json")
    parser.add_argument("--runner-cmd", default=str(DEFAULT_RUNNER_CMD_PATH), help="Path to vag-bench-run.cmd")
    parser.add_argument("--repo-root", default=str(DEFAULT_REPO_ROOT), help="Repository root for local Build artifacts")

    sub = parser.add_subparsers(dest="command", required=True)

    p_init = sub.add_parser("init", help="Initialize staging/, isos/, manifests/ and README.md")
    p_init.add_argument("--no-refresh-scripts", action="store_true", help="Do not overwrite existing scripts/READMEs")

    p_sync = sub.add_parser("sync", help="Sync local Source/Build artifacts and official direct-link tools")
    p_sync.add_argument("--only", default="", help="Comma-separated tool IDs to sync")
    p_sync.add_argument("--skip-network", action="store_true", help="Skip official direct-link downloads")
    p_sync.add_argument("--skip-local", action="store_true", help="Skip local Source/Build sync")
    p_sync.add_argument("--force", action="store_true", help="Re-sync tools even if expected files already exist")

    p_build = sub.add_parser("build", help="Master pure UDF 1.02 ISO atomically and generate SHA-256 manifest")
    p_build.add_argument("suite", choices=["portable", "3dmark", "pcmark", "all"], help="Target ISO suite")
    p_build.add_argument("--no-refresh-scripts", action="store_true", help="Skip syncing runner/installer scripts")
    p_build.add_argument("--volume-name", default=None, help="Override UDF volume label")
    p_build.add_argument("--output", default=None, help="Override output ISO path")

    p_verify = sub.add_parser("verify", help="Verify UDF 1.02 header, mount read-only, and check all SHA-256")
    p_verify.add_argument("target", help="Suite name (portable|3dmark|pcmark|all) or path to .iso")
    p_verify.add_argument("--manifest", default=None, help="Optional explicit manifest JSON path")

    sub.add_parser("status", help="Show staged tools and built ISO status")
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if not args.root:
        if not (args.command == "verify" and Path(args.target).expanduser().is_file()):
            parser.error(f"--root is required (or set environment variable {ENV_BENCH_ROOT})")
    catalog = load_catalog(Path(args.catalog))

    if args.command == "init":
        return cmd_init(args, catalog)
    if args.command == "sync":
        return cmd_sync(args, catalog)
    if args.command == "build":
        return cmd_build(args, catalog)
    if args.command == "verify":
        return cmd_verify(args, catalog)
    if args.command == "status":
        return cmd_status(args, catalog)
    parser.error(f"Unknown command: {args.command}")
    return 2


if __name__ == "__main__":
    sys.exit(main())
