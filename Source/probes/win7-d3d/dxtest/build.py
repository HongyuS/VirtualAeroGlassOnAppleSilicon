#!/usr/bin/env python3
"""
build.py - Cross-build vag_dxtest_x86.exe and vag_dxtest_x64.exe on macOS
using Homebrew mingw-w64 with zero UCRT, zero MinGW runtime DLLs, and zero
static DirectX/D3DCompiler imports (runs cleanly on bare stock Windows 7 SP1).
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[3]
DEFAULT_OUT_DIR = REPO_ROOT / "Source" / "Build" / "Win7-Tests" / "dxtest"

SOURCES = [
    "main.cpp",
    "suite_dx8.cpp",
    "suite_dx9_align.cpp",
    "suite_dx9ex.cpp",
    "suite_dx10_11.cpp",
]

ALLOWED_DLLS = {
    "kernel32.dll",
    "user32.dll",
    "gdi32.dll",
    "msvcrt.dll",
}

FORBIDDEN_PATTERNS = [
    "api-ms-win-crt",
    "ucrtbase",
    "libgcc",
    "libstdc++",
    "libwinpthread",
    "d3dcompiler",
    "d3d12",
]


def find_tool(name: str) -> str:
    hb = Path("/opt/homebrew/bin") / name
    if hb.exists():
        return str(hb)
    found = shutil.which(name)
    if found:
        return found
    raise FileNotFoundError(f"Required toolchain binary not found: {name}")


def parse_imports(objdump: str, exe_path: Path) -> list[str]:
    proc = subprocess.run(
        [objdump, "-p", str(exe_path)],
        check=True,
        capture_output=True,
        text=True,
    )
    dlls = []
    for line in proc.stdout.splitlines():
        m = re.match(r"^\s*DLL Name:\s*(\S+)\s*$", line)
        if m:
            dlls.append(m.group(1))
    return dlls


def verify_imports(exe_path: Path, dlls: list[str]) -> None:
    bad = []
    for d in dlls:
        dl = d.lower()
        for pat in FORBIDDEN_PATTERNS:
            if pat in dl:
                bad.append(f"{d} (forbidden pattern '{pat}')")
        if dl not in ALLOWED_DLLS:
            bad.append(f"{d} (not in stock Win7 allowlist {sorted(ALLOWED_DLLS)})")
    if bad:
        raise RuntimeError(
            f"Import audit FAILED for {exe_path.name}:\n  " + "\n  ".join(bad)
        )


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            b = f.read(65536)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def build_arch(arch: str, out_dir: Path) -> dict:
    prefix = "x86_64-w64-mingw32" if arch == "x64" else "i686-w64-mingw32"
    cxx = find_tool(f"{prefix}-g++")
    cc = find_tool(f"{prefix}-gcc")
    objdump = find_tool(f"{prefix}-objdump")

    out_exe = out_dir / f"vag_dxtest_{arch}.exe"
    obj_dir = out_dir / f"obj_{arch}"
    obj_dir.mkdir(parents=True, exist_ok=True)

    print(f"[build] {arch}: {out_exe}")
    objs = []
    for s in SOURCES:
        obj = obj_dir / (Path(s).stem + ".o")
        objs.append(str(obj))
        compile_cmd = [
            cxx,
            "-std=c++17",
            "-O2",
            "-fno-exceptions",
            "-fno-rtti",
            "-nostdinc++",
            "-Wall",
            "-Wextra",
            "-Wno-missing-field-initializers",
            "-mcrtdll=msvcrt-os",
            "-DWINVER=0x0601",
            "-D_WIN32_WINNT=0x0601",
            "-I",
            str(SCRIPT_DIR),
            "-c",
            str(SCRIPT_DIR / s),
            "-o",
            str(obj),
        ]
        proc = subprocess.run(compile_cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            sys.stderr.write(proc.stdout)
            sys.stderr.write(proc.stderr)
            raise RuntimeError(f"Compile failed for {arch}/{s} (exit {proc.returncode})")
        if proc.stderr.strip():
            print(proc.stderr.strip())

    subsys = "console:5.01" if arch == "x86" else "console:5.02"
    link_cmd = [
        cc,
        "-mcrtdll=msvcrt-os",
        *objs,
        "-o",
        str(out_exe),
        "-static-libgcc",
        "-Wl,-s",
        f"-Wl,--subsystem,{subsys}",
        "-lgdi32",
        "-luser32",
        "-lkernel32",
    ]
    proc = subprocess.run(link_cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        raise RuntimeError(f"Link failed for {arch} (exit {proc.returncode})")
    if proc.stderr.strip():
        print(proc.stderr.strip())

    dlls = parse_imports(objdump, out_exe)
    verify_imports(out_exe, dlls)
    size = out_exe.stat().st_size
    digest = sha256_file(out_exe)
    print(f"[audit] {out_exe.name}: OK ({size:,} B, imports={dlls})")
    return {
        "file": out_exe.name,
        "arch": arch,
        "size": size,
        "sha256": digest,
        "imports": dlls,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Build vag-dxtest x86 & x64 PE binaries")
    ap.add_argument(
        "--out-dir",
        type=Path,
        default=DEFAULT_OUT_DIR,
        help=f"Output directory (default: {DEFAULT_OUT_DIR})",
    )
    ap.add_argument(
        "--arch",
        choices=["all", "x86", "x64"],
        default="all",
        help="Target architecture(s) to build",
    )
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    arches = ["x86", "x64"] if args.arch == "all" else [args.arch]

    manifest = {"tool": "vag-dxtest", "binaries": []}
    for arch in arches:
        manifest["binaries"].append(build_arch(arch, args.out_dir))

    manifest_path = args.out_dir / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"[done] Wrote {manifest_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
