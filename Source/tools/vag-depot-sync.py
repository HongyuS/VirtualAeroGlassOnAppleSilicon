#!/usr/bin/env python3
"""Virtual Aero Glass Offline KB & Software Depot CLI and Local HTTP Server.

Manages declarative cross-era Windows KBs, runtimes, debugging utilities, and
deterministic lab-freeze scripts for Windows XP SP3 through Windows 10 22H2 / 11.

Strict OSS hygiene:
  - Zero hardcoded user or host paths (requires --root or $VAG_DEPOT_ROOT for
    depot state commands: status, sync, verify, serve).
  - Read-only local HTTP server binds to 127.0.0.1 by default (reachable from
    QEMU user-mode guests via http://10.0.2.2:<port>/...) with strict path
    confinement, symlink-escape rejection, and SHA-256 verification.
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import sys
import threading
import urllib.error
import urllib.parse
import urllib.request
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple


TOOLS_DIR = Path(__file__).resolve().parent
DEPOT_MANIFEST_DIR = TOOLS_DIR / "Depot"
KB_MATRIX_PATH = DEPOT_MANIFEST_DIR / "kb-matrix.json"
PKG_CATALOG_PATH = DEPOT_MANIFEST_DIR / "pkg-catalog.json"
LOCK_FILENAME = "depot-lock.json"

ALLOWED_ARCHES = ("x86", "x64")
SAFE_SEGMENT_RE = re.compile(r"^[A-Za-z0-9._+-]+$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")


class DepotError(RuntimeError):
    """Raised on depot schema, resolution, integrity, or HTTP security errors."""


def load_json_file(path: Path) -> Dict[str, Any]:
    if not path.is_file():
        raise DepotError(f"Manifest file not found: {path}")
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise DepotError(f"Failed to parse manifest {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise DepotError(f"Manifest root must be a JSON object: {path}")
    return data


def load_kb_matrix(path: Path = KB_MATRIX_PATH) -> Dict[str, Any]:
    data = load_json_file(path)
    if data.get("schema_version") != 1 or not isinstance(data.get("os_profiles"), dict):
        raise DepotError(f"Invalid kb-matrix.json schema in {path}")
    return data


def load_pkg_catalog(path: Path = PKG_CATALOG_PATH) -> Dict[str, Any]:
    data = load_json_file(path)
    if (
        data.get("schema_version") != 1
        or not isinstance(data.get("profiles"), dict)
        or not isinstance(data.get("packages"), list)
    ):
        raise DepotError(f"Invalid pkg-catalog.json schema in {path}")
    return data


def _toposort_items(items: Sequence[Dict[str, Any]], label: str) -> List[Dict[str, Any]]:
    """Deterministic Kahn's topological sort over dicts with 'id' and 'depends_on'."""
    by_id: Dict[str, Dict[str, Any]] = {}
    order: List[str] = []
    for item in items:
        item_id = str(item.get("id", "")).strip()
        if not item_id:
            raise DepotError(f"Missing id in {label}")
        if item_id in by_id:
            raise DepotError(f"Duplicate id '{item_id}' in {label}")
        by_id[item_id] = item
        order.append(item_id)

    in_deg: Dict[str, int] = {k: 0 for k in order}
    dependents: Dict[str, List[str]] = {k: [] for k in order}
    for item_id in order:
        deps = by_id[item_id].get("depends_on") or []
        if not isinstance(deps, list):
            raise DepotError(f"Invalid depends_on for '{item_id}' in {label}")
        for dep in deps:
            dep_id = str(dep).strip()
            if dep_id not in by_id:
                raise DepotError(f"Item '{item_id}' in {label} depends on unknown '{dep_id}'")
            in_deg[item_id] += 1
            dependents[dep_id].append(item_id)

    ready = [k for k in order if in_deg[k] == 0]
    result: List[Dict[str, Any]] = []
    while ready:
        cur = ready.pop(0)
        result.append(by_id[cur])
        for nxt in dependents[cur]:
            in_deg[nxt] -= 1
            if in_deg[nxt] == 0:
                ready.append(nxt)
    if len(result) != len(order):
        cycle_nodes = [k for k in order if in_deg[k] > 0]
        raise DepotError(f"Dependency cycle detected in {label}: {cycle_nodes}")
    return result


def validate_manifests(
    kb_matrix: Optional[Dict[str, Any]] = None,
    pkg_catalog: Optional[Dict[str, Any]] = None,
) -> Dict[str, Any]:
    """Validate both depot manifests, including dependency DAGs and safe filenames."""
    kb = kb_matrix if kb_matrix is not None else load_kb_matrix()
    pkg = pkg_catalog if pkg_catalog is not None else load_pkg_catalog()

    kb_count = 0
    for os_id, prof in kb["os_profiles"].items():
        if not SAFE_SEGMENT_RE.match(os_id):
            raise DepotError(f"Unsafe os_profile id: {os_id!r}")
        for req_key in ("display_name", "nt_major", "nt_minor", "build_min", "build_max", "arches", "packages"):
            if req_key not in prof:
                raise DepotError(f"os_profile '{os_id}' missing required key '{req_key}'")
        if not isinstance(prof["arches"], list) or not all(a in ALLOWED_ARCHES for a in prof["arches"]):
            raise DepotError(f"os_profile '{os_id}' has invalid arches: {prof['arches']!r}")
        sorted_kbs = _toposort_items(prof["packages"], f"kb-matrix:{os_id}")
        kb_count += len(sorted_kbs)
        for item in sorted_kbs:
            files = item.get("files") or {}
            if not isinstance(files, dict) or not files:
                raise DepotError(f"KB '{item['id']}' in '{os_id}' must define 'files'")
            is_lang = bool(item.get("language_specific"))
            for arch, spec in files.items():
                if arch not in ALLOWED_ARCHES:
                    raise DepotError(f"KB '{item['id']}' in '{os_id}' has invalid arch '{arch}'")
                entries = spec.values() if is_lang else [spec]
                for entry in entries:
                    if not isinstance(entry, dict) or not entry.get("filename"):
                        raise DepotError(f"KB '{item['id']}' in '{os_id}' missing filename")
                    fname = str(entry["filename"])
                    if not SAFE_SEGMENT_RE.match(fname) or "/" in fname or "\\" in fname:
                        raise DepotError(f"Unsafe filename '{fname}' in KB '{item['id']}'")
                    sha = str(entry.get("sha256", "")).strip().lower()
                    if sha and not SHA256_RE.match(sha):
                        raise DepotError(f"Invalid sha256 '{sha}' in KB '{item['id']}'")

    sorted_pkgs = _toposort_items(pkg["packages"], "pkg-catalog")
    pkg_ids = {p["id"] for p in sorted_pkgs}
    for item in sorted_pkgs:
        for req_key in ("desc", "min_build", "max_build", "arches", "install_type", "variants"):
            if req_key not in item:
                raise DepotError(f"Package '{item['id']}' missing required key '{req_key}'")
        if not isinstance(item["variants"], dict) or not item["variants"]:
            raise DepotError(f"Package '{item['id']}' must define non-empty 'variants'")
        for var_name, var in item["variants"].items():
            if var_name not in ("x86", "x64", "any"):
                raise DepotError(f"Package '{item['id']}' has invalid variant '{var_name}'")
            fname = str(var.get("filename", ""))
            if not fname or not SAFE_SEGMENT_RE.match(fname):
                raise DepotError(f"Unsafe filename '{fname}' in package '{item['id']}'")
            sha = str(var.get("sha256", "")).strip().lower()
            if sha and not SHA256_RE.match(sha):
                raise DepotError(f"Invalid sha256 '{sha}' in package '{item['id']}'")

    for prof_id, prof in pkg["profiles"].items():
        if not SAFE_SEGMENT_RE.match(prof_id):
            raise DepotError(f"Unsafe profile id: {prof_id!r}")
        for pid in prof.get("packages") or []:
            if pid not in pkg_ids:
                raise DepotError(f"Profile '{prof_id}' references unknown package '{pid}'")

    return {
        "os_profiles": len(kb["os_profiles"]),
        "kb_entries": kb_count,
        "packages": len(sorted_pkgs),
        "profiles": len(pkg["profiles"]),
    }


def resolve_depot_root(root_arg: Optional[Path], *, required: bool = True) -> Optional[Path]:
    raw = str(root_arg).strip() if root_arg is not None else os.environ.get("VAG_DEPOT_ROOT", "").strip()
    if not raw:
        if required:
            raise DepotError(
                "Depot root directory is required. Pass --root <dir> or set VAG_DEPOT_ROOT."
            )
        return None
    return Path(raw).expanduser().resolve()


def resolve_os_profile(
    kb_matrix: Dict[str, Any],
    *,
    os_profile: Optional[str] = None,
    nt_major: Optional[int] = None,
    nt_minor: Optional[int] = None,
    build: Optional[int] = None,
) -> str:
    profiles = kb_matrix["os_profiles"]
    if os_profile:
        key = os_profile.strip().lower()
        if key in profiles:
            return key
        raise DepotError(f"Unknown OS profile '{os_profile}'. Valid: {', '.join(sorted(profiles))}")

    if build is None:
        raise DepotError("Provide --os <profile> or --build <nt_build>")

    matches: List[str] = []
    for pid, prof in profiles.items():
        if int(prof["build_min"]) <= build <= int(prof["build_max"]):
            if nt_major is not None and int(prof["nt_major"]) != nt_major:
                continue
            if nt_minor is not None and int(prof["nt_minor"]) != nt_minor:
                continue
            matches.append(pid)
    if len(matches) == 1:
        return matches[0]
    if not matches:
        # Fallback for future Win10/11 builds >= 19045 -> use win10-22h2 profile rules cleanly
        if build >= 19041 and (nt_major is None or nt_major >= 10):
            return "win10-22h2"
        raise DepotError(f"No KB OS profile matches NT build={build} (major={nt_major}, minor={nt_minor})")
    raise DepotError(f"Ambiguous OS profile match for build={build}: {matches}")


def compute_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def load_lockfile(depot_root: Path) -> Dict[str, Any]:
    fp = depot_root / LOCK_FILENAME
    if not fp.is_file():
        return {"schema_version": 1, "files": {}}
    try:
        data = json.loads(fp.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise DepotError(f"Corrupt depot lockfile {fp}: {exc}") from exc
    if not isinstance(data, dict) or not isinstance(data.get("files"), dict):
        raise DepotError(f"Invalid depot lockfile structure in {fp}")
    return data


def save_lockfile(depot_root: Path, lock_data: Dict[str, Any]) -> None:
    depot_root.mkdir(parents=True, exist_ok=True)
    fp = depot_root / LOCK_FILENAME
    tmp = depot_root / f".{LOCK_FILENAME}.{os.getpid()}.tmp"
    payload = json.dumps(lock_data, indent=2, sort_keys=True) + "\n"
    tmp.write_text(payload, encoding="utf-8")
    os.replace(tmp, fp)


def kb_artifact_relpath(os_profile: str, arch: str, filename: str, lang: Optional[str] = None) -> str:
    if lang:
        return f"kb/{os_profile}/{arch}/{lang.lower()}/{filename}"
    return f"kb/{os_profile}/{arch}/{filename}"


def pkg_artifact_relpath(pkg_id: str, variant: str, filename: str) -> str:
    return f"pkgs/{pkg_id}/{variant}/{filename}"


def render_lab_freeze_cmd(kb_matrix: Dict[str, Any], os_profile_id: str) -> bytes:
    """Render a deterministic, pure-ASCII CRLF lab-freeze .cmd script for an OS profile."""
    if os_profile_id not in kb_matrix["os_profiles"]:
        raise DepotError(f"Unknown OS profile '{os_profile_id}'")
    prof = kb_matrix["os_profiles"][os_profile_id]
    freeze = prof.get("lab_freeze") or {}
    cmds = freeze.get("commands") or []
    lines = [
        "@echo off",
        "setlocal EnableExtensions",
        f"rem Virtual Aero Glass Lab-Freeze Script ({os_profile_id})",
        "set \"LOG_DIR=%SystemDrive%\\vag\\logs\"",
        "if not exist \"%LOG_DIR%\" mkdir \"%LOG_DIR%\" >nul 2>&1",
        f"set \"LOG=%LOG_DIR%\\lab-freeze-{os_profile_id}.log\"",
        f"echo === Lab-Freeze started ({os_profile_id}) === >>\"%LOG%\"",
    ]
    for cmd in cmds:
        # Ensure strict ASCII
        cmd.encode("ascii")
        lines.append(f"echo [RUN] {cmd} >>\"%LOG%\"")
        lines.append(f"{cmd} >>\"%LOG%\" 2>&1")
    lines.extend([
        f"echo === Lab-Freeze finished ({os_profile_id}) === >>\"%LOG%\"",
        "exit /b 0",
        "",
    ])
    return ("\r\n".join(lines)).encode("ascii")


def build_provision_plan(
    *,
    kb_matrix: Dict[str, Any],
    pkg_catalog: Dict[str, Any],
    os_profile_id: str,
    arch: str,
    lang: str = "chs",
    profiles: Sequence[str] = (),
    kb_stages: Sequence[str] = (),
    extra_kbs: Sequence[str] = (),
    extra_pkgs: Sequence[str] = (),
    build_override: Optional[int] = None,
) -> Dict[str, Any]:
    """Resolve DAG-ordered KBs, software packages, and lab-freeze flags for target OS/arch."""
    arch_l = arch.strip().lower()
    if arch_l not in ALLOWED_ARCHES:
        raise DepotError(f"Invalid arch '{arch}' (expected x86 or x64)")
    lang_l = lang.strip().lower() or "enu"

    prof_meta = kb_matrix["os_profiles"][os_profile_id]
    if arch_l not in prof_meta["arches"]:
        raise DepotError(f"OS profile '{os_profile_id}' does not support arch '{arch_l}'")
    effective_build = int(build_override) if build_override is not None else int(prof_meta["build_max"])

    apply_lab_freeze = False
    wanted_kb_stages = set(s.strip() for s in kb_stages if s.strip())
    wanted_kb_ids = set(k.strip() for k in extra_kbs if k.strip())
    wanted_pkg_ids: List[str] = []

    for pname in profiles:
        p = pname.strip()
        if not p:
            continue
        if p not in pkg_catalog["profiles"]:
            raise DepotError(
                f"Unknown provision profile '{p}'. Valid: {', '.join(sorted(pkg_catalog['profiles']))}"
            )
        pdef = pkg_catalog["profiles"][p]
        if pdef.get("apply_lab_freeze"):
            apply_lab_freeze = True
        for st in pdef.get("kb_stages") or []:
            wanted_kb_stages.add(str(st))
        for pid in pdef.get("packages") or []:
            if pid not in wanted_pkg_ids:
                wanted_pkg_ids.append(pid)

    for pid in extra_pkgs:
        p = pid.strip()
        if p and p not in wanted_pkg_ids:
            wanted_pkg_ids.append(p)

    # 1. Resolve KBs + transitive depends_on closure
    all_kbs = _toposort_items(prof_meta["packages"], f"kb-matrix:{os_profile_id}")
    kb_by_id = {k["id"]: k for k in all_kbs}
    selected_kb_set = set()
    for item in all_kbs:
        if item.get("stage") in wanted_kb_stages or item["id"] in wanted_kb_ids:
            selected_kb_set.add(item["id"])
    for req_id in wanted_kb_ids:
        if req_id not in kb_by_id:
            raise DepotError(f"KB '{req_id}' is not defined for OS profile '{os_profile_id}'")

    # Transitive closure of KB dependencies
    changed = True
    while changed:
        changed = False
        for kid in list(selected_kb_set):
            for dep in kb_by_id[kid].get("depends_on") or []:
                if dep not in selected_kb_set:
                    selected_kb_set.add(dep)
                    changed = True

    resolved_kbs: List[Dict[str, Any]] = []
    for item in all_kbs:
        if item["id"] not in selected_kb_set:
            continue
        files_map = item["files"].get(arch_l)
        if not files_map:
            continue
        if item.get("language_specific"):
            lang_key = lang_l if lang_l in files_map else ("enu" if "enu" in files_map else next(iter(files_map)))
            fspec = files_map[lang_key]
            rel = kb_artifact_relpath(os_profile_id, arch_l, fspec["filename"], lang=lang_key)
        else:
            lang_key = None
            fspec = files_map
            rel = kb_artifact_relpath(os_profile_id, arch_l, fspec["filename"])
        resolved_kbs.append({
            "kind": "kb",
            "id": item["id"],
            "stage": item.get("stage", ""),
            "desc": item.get("desc", ""),
            "install_mode": item.get("install_mode", "dism_cab"),
            "install_args": item.get("install_args", ""),
            "success_codes": list(item.get("success_codes") or [0, 3010]),
            "reboot": bool(item.get("reboot", False)),
            "detect": dict(item.get("detect") or {}),
            "lang": lang_key,
            "filename": fspec["filename"],
            "relpath": rel,
            "url": fspec.get("url", ""),
            "ms_catalog_query": fspec.get("ms_catalog_query", ""),
            "sha256": str(fspec.get("sha256", "")).strip().lower(),
            "manual_drop": bool(fspec.get("manual_drop", False)),
        })

    # 2. Resolve software packages filtered by (effective_build, arch) + depends_on closure
    all_pkgs = _toposort_items(pkg_catalog["packages"], "pkg-catalog")
    pkg_by_id = {p["id"]: p for p in all_pkgs}
    for pid in wanted_pkg_ids:
        if pid not in pkg_by_id:
            raise DepotError(f"Unknown package '{pid}' in pkg-catalog.json")

    selected_pkg_set: set[str] = set()
    skipped_pkgs: List[Dict[str, str]] = []
    for pid in wanted_pkg_ids:
        p = pkg_by_id[pid]
        if effective_build < int(p["min_build"]) or effective_build > int(p["max_build"]):
            skipped_pkgs.append({
                "id": pid,
                "reason": f"build {effective_build} outside [{p['min_build']}..{p['max_build']}]",
            })
            continue
        if arch_l not in p["arches"]:
            skipped_pkgs.append({"id": pid, "reason": f"arch {arch_l} not in {p['arches']}"})
            continue
        selected_pkg_set.add(pid)

    changed = True
    while changed:
        changed = False
        for pid in list(selected_pkg_set):
            for dep in pkg_by_id[pid].get("depends_on") or []:
                if dep not in selected_pkg_set:
                    selected_pkg_set.add(dep)
                    changed = True

    resolved_pkgs: List[Dict[str, Any]] = []
    for item in all_pkgs:
        if item["id"] not in selected_pkg_set:
            continue
        variants = item["variants"]
        # For VC++ 2015-2022 on x64 guests, install BOTH x64 and x86 so WoW64 32-bit workloads work.
        if item["id"] == "vcredist-2015-2022" and arch_l == "x64":
            chosen_vars = [("x64", variants["x64"]), ("x86", variants["x86"])]
        elif arch_l in variants:
            chosen_vars = [(arch_l, variants[arch_l])]
        elif "any" in variants:
            chosen_vars = [("any", variants["any"])]
        else:
            continue

        for var_key, vspec in chosen_vars:
            rel = pkg_artifact_relpath(item["id"], var_key, vspec["filename"])
            resolved_pkgs.append({
                "kind": "pkg",
                "id": item["id"],
                "variant": var_key,
                "desc": item.get("desc", ""),
                "install_type": item["install_type"],
                "install_cmd": item.get("install_cmd", ""),
                "install_dir": item.get("install_dir", ""),
                "inner_exe": item.get("inner_exe", ""),
                "post_cmds": list(item.get("post_cmds") or []),
                "success_codes": list(item.get("success_codes") or [0, 3010]),
                "detect": dict(item.get("detect") or {}),
                "filename": vspec["filename"],
                "relpath": rel,
                "url": vspec.get("url", ""),
                "sha256": str(vspec.get("sha256", "")).strip().lower(),
                "manual_drop": bool(vspec.get("manual_drop", False)),
            })

    return {
        "os_profile": os_profile_id,
        "display_name": prof_meta["display_name"],
        "arch": arch_l,
        "build": effective_build,
        "lang": lang_l,
        "apply_lab_freeze": apply_lab_freeze,
        "lab_freeze_script_url_path": f"/scripts/lab-freeze-{os_profile_id}.cmd",
        "kbs": resolved_kbs,
        "packages": resolved_pkgs,
        "skipped_packages": skipped_pkgs,
    }


def _iter_all_catalog_artifacts(
    kb_matrix: Dict[str, Any],
    pkg_catalog: Dict[str, Any],
) -> List[Dict[str, Any]]:
    artifacts: List[Dict[str, Any]] = []
    for os_id, prof in kb_matrix["os_profiles"].items():
        for kb in prof["packages"]:
            is_lang = bool(kb.get("language_specific"))
            for arch, spec in kb["files"].items():
                if is_lang:
                    for lang, fspec in spec.items():
                        artifacts.append({
                            "kind": "kb",
                            "os_profile": os_id,
                            "id": kb["id"],
                            "arch": arch,
                            "lang": lang,
                            "filename": fspec["filename"],
                            "relpath": kb_artifact_relpath(os_id, arch, fspec["filename"], lang=lang),
                            "url": fspec.get("url", ""),
                            "ms_catalog_query": fspec.get("ms_catalog_query", ""),
                            "sha256": str(fspec.get("sha256", "")).strip().lower(),
                            "manual_drop": bool(fspec.get("manual_drop", False)),
                        })
                else:
                    artifacts.append({
                        "kind": "kb",
                        "os_profile": os_id,
                        "id": kb["id"],
                        "arch": arch,
                        "lang": None,
                        "filename": spec["filename"],
                        "relpath": kb_artifact_relpath(os_id, arch, spec["filename"]),
                        "url": spec.get("url", ""),
                        "ms_catalog_query": spec.get("ms_catalog_query", ""),
                        "sha256": str(spec.get("sha256", "")).strip().lower(),
                        "manual_drop": bool(spec.get("manual_drop", False)),
                    })
    for pkg in pkg_catalog["packages"]:
        for var_key, vspec in pkg["variants"].items():
            artifacts.append({
                "kind": "pkg",
                "os_profile": "all",
                "id": pkg["id"],
                "variant": var_key,
                "filename": vspec["filename"],
                "relpath": pkg_artifact_relpath(pkg["id"], var_key, vspec["filename"]),
                "url": vspec.get("url", ""),
                "ms_catalog_query": "",
                "sha256": str(vspec.get("sha256", "")).strip().lower(),
                "manual_drop": bool(vspec.get("manual_drop", False)),
            })
    return artifacts


def check_artifact_status(
    depot_root: Path,
    artifact: Dict[str, Any],
    lock_files: Dict[str, Any],
    *,
    rehash: bool = False,
) -> Dict[str, Any]:
    rel = artifact["relpath"]
    fp = depot_root / rel
    pinned = str(artifact.get("sha256", "")).strip().lower()
    locked_entry = lock_files.get(rel) if isinstance(lock_files, dict) else None
    locked_sha = str(locked_entry.get("sha256", "")).strip().lower() if isinstance(locked_entry, dict) else ""

    if not fp.is_file():
        status = "MANUAL_DROP_MISSING" if artifact.get("manual_drop") else "MISSING"
        return {**artifact, "status": status, "cached_size": 0, "actual_sha256": ""}

    size = fp.stat().st_size
    actual_sha = compute_sha256(fp) if rehash else (locked_sha or compute_sha256(fp))
    expected = pinned or locked_sha
    if expected and actual_sha != expected:
        return {**artifact, "status": "HASH_MISMATCH", "cached_size": size, "actual_sha256": actual_sha}
    return {**artifact, "status": "CACHED", "cached_size": size, "actual_sha256": actual_sha}


def _resolve_ms_catalog_download_url(query: str, target_filename: str, timeout: float = 20.0) -> Optional[str]:
    """Query Microsoft Update Catalog Search.aspx + DownloadDialog.aspx for a direct download URL."""
    search_url = "https://www.catalog.update.microsoft.com/Search.aspx?q=" + urllib.parse.quote(query)
    req = urllib.request.Request(search_url, headers={"User-Agent": "VirtualAeroGlass-Depot/1.0"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            html = resp.read().decode("utf-8", errors="replace")
    except (OSError, urllib.error.URLError):
        return None

    uids = re.findall(r'id="([0-9a-fA-F-]{36})_link"', html)
    if not uids:
        uids = re.findall(r"goToDetails\('([0-9a-fA-F-]{36})'\)", html)
    if not uids:
        return None

    fname_low = target_filename.lower()
    kb_match = re.search(r"kb\d+", fname_low)
    kb_tok = kb_match.group(0) if kb_match else ""

    for uid in uids[:8]:
        payload = urllib.parse.urlencode({
            "updateIDs": json.dumps([{"size": 0, "languages": "", "uidInfo": uid, "updateID": uid}])
        }).encode("utf-8")
        dreq = urllib.request.Request(
            "https://www.catalog.update.microsoft.com/DownloadDialog.aspx",
            data=payload,
            headers={
                "User-Agent": "VirtualAeroGlass-Depot/1.0",
                "Content-Type": "application/x-www-form-urlencoded",
            },
        )
        try:
            with urllib.request.urlopen(dreq, timeout=timeout) as dresp:
                dhtml = dresp.read().decode("utf-8", errors="replace")
        except (OSError, urllib.error.URLError):
            continue
        urls = re.findall(r"https?://catalog\.s\.download\.windowsupdate\.com/[^\s'\"<>]+", dhtml)
        for u in urls:
            ul = u.lower()
            if kb_tok and kb_tok not in ul:
                continue
            if fname_low.endswith(".msu") and not ul.endswith(".msu"):
                continue
            if fname_low.endswith(".exe") and not ul.endswith(".exe"):
                continue
            return u
        if urls:
            return urls[0]
    return None


class _HttpOnlyRedirectHandler(urllib.request.HTTPRedirectHandler):
    """Reject HTTP redirects to non-http(s) URL schemes (e.g. file://, ftp://)."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        parsed = urllib.parse.urlparse(newurl)
        if parsed.scheme.lower() not in ("http", "https") or not parsed.netloc:
            raise DepotError(f"Refusing redirect to disallowed URL scheme: {newurl}")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def _validate_http_url(url: str) -> str:
    parsed = urllib.parse.urlparse(url)
    if parsed.scheme.lower() not in ("http", "https") or not parsed.netloc:
        raise DepotError(f"Unsupported download URL scheme (expected http/https): {url}")
    return url


def _download_to_file_atomic(url: str, dest: Path, expected_sha256: str, timeout: float = 120.0) -> Tuple[int, str]:
    _validate_http_url(url)
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.parent / f".{dest.name}.{os.getpid()}.part"
    h = hashlib.sha256()
    total = 0
    opener = urllib.request.build_opener(_HttpOnlyRedirectHandler)
    try:
        req = urllib.request.Request(url, headers={"User-Agent": "VirtualAeroGlass-Depot/1.0"})
        with opener.open(req, timeout=timeout) as resp, tmp.open("wb") as out:
            while True:
                chunk = resp.read(256 * 1024)
                if not chunk:
                    break
                out.write(chunk)
                h.update(chunk)
                total += len(chunk)
        actual = h.hexdigest()
        if expected_sha256 and actual != expected_sha256.lower():
            raise DepotError(
                f"SHA-256 mismatch for {dest.name}: expected {expected_sha256.lower()}, got {actual}"
            )
        if total == 0:
            raise DepotError(f"Downloaded empty file from {url}")
        os.replace(tmp, dest)
        return total, actual
    except Exception:
        tmp.unlink(missing_ok=True)
        raise


def sync_artifacts(
    depot_root: Path,
    artifacts: Sequence[Dict[str, Any]],
    *,
    dry_run: bool = False,
    from_local_dir: Optional[Path] = None,
    force: bool = False,
) -> Dict[str, Any]:
    lock = load_lockfile(depot_root)
    lock_files = lock.setdefault("files", {})
    local_index: Dict[str, Path] = {}
    if from_local_dir is not None:
        src_dir = from_local_dir.expanduser().resolve()
        if not src_dir.is_dir():
            raise DepotError(f"--from-local-dir not found: {src_dir}")
        for fp in src_dir.rglob("*"):
            if fp.is_file():
                local_index.setdefault(fp.name.lower(), fp)

    results: List[Dict[str, Any]] = []
    synced = 0
    skipped = 0
    failed = 0

    for art in artifacts:
        rel = art["relpath"]
        dest = depot_root / rel
        pinned = str(art.get("sha256", "")).strip().lower()
        cur = check_artifact_status(depot_root, art, lock_files, rehash=force)
        if cur["status"] == "CACHED" and not force:
            if rel not in lock_files:
                lock_files[rel] = {
                    "sha256": cur["actual_sha256"],
                    "size": cur["cached_size"],
                    "source_url": art.get("url") or "local",
                    "synced_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                }
            results.append({"relpath": rel, "action": "already_cached", "sha256": cur["actual_sha256"]})
            skipped += 1
            continue

        # 1. Try offline local import first
        local_match = local_index.get(art["filename"].lower())
        if local_match is not None:
            if dry_run:
                results.append({"relpath": rel, "action": "would_import_local", "source": str(local_match.name)})
                continue
            dest.parent.mkdir(parents=True, exist_ok=True)
            tmp = dest.parent / f".{dest.name}.{os.getpid()}.part"
            try:
                shutil.copy2(local_match, tmp)
                actual = compute_sha256(tmp)
                if pinned and actual != pinned:
                    raise DepotError(f"Local file {local_match.name} SHA-256 mismatch: expected {pinned}, got {actual}")
                size = tmp.stat().st_size
                os.replace(tmp, dest)
            except Exception as exc:
                tmp.unlink(missing_ok=True)
                results.append({"relpath": rel, "action": "error", "error": str(exc)})
                failed += 1
                continue
            lock_files[rel] = {
                "sha256": actual,
                "size": size,
                "source_url": "local-import",
                "synced_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            }
            results.append({"relpath": rel, "action": "imported_local", "size": size, "sha256": actual})
            synced += 1
            continue

        if art.get("manual_drop"):
            results.append({"relpath": rel, "action": "manual_drop_required"})
            skipped += 1
            continue

        url = str(art.get("url", "")).strip()
        if not url and art.get("ms_catalog_query"):
            if dry_run:
                results.append({
                    "relpath": rel,
                    "action": "would_query_ms_catalog",
                    "query": art["ms_catalog_query"],
                })
                continue
            url = _resolve_ms_catalog_download_url(str(art["ms_catalog_query"]), art["filename"]) or ""

        if not url:
            results.append({"relpath": rel, "action": "error", "error": "No download URL resolved"})
            failed += 1
            continue

        if dry_run:
            results.append({"relpath": rel, "action": "would_download", "url": url})
            continue

        try:
            size, actual = _download_to_file_atomic(url, dest, pinned)
        except Exception as exc:
            results.append({"relpath": rel, "action": "error", "url": url, "error": str(exc)})
            failed += 1
            continue

        lock_files[rel] = {
            "sha256": actual,
            "size": size,
            "source_url": url,
            "synced_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        }
        results.append({"relpath": rel, "action": "downloaded", "size": size, "sha256": actual, "url": url})
        synced += 1

    if not dry_run:
        save_lockfile(depot_root, lock)

    return {
        "dry_run": dry_run,
        "synced": synced,
        "skipped": skipped,
        "failed": failed,
        "results": results,
    }


def verify_depot(
    depot_root: Path,
    kb_matrix: Dict[str, Any],
    pkg_catalog: Dict[str, Any],
) -> Dict[str, Any]:
    """Strictly verify SHA-256 of every cached & locked artifact under depot_root."""
    lock = load_lockfile(depot_root)
    lock_files = lock.get("files", {})
    catalog_by_rel = {a["relpath"]: a for a in _iter_all_catalog_artifacts(kb_matrix, pkg_catalog)}

    checked = 0
    mismatches: List[Dict[str, Any]] = []
    missing_locked: List[str] = []

    # 1. Verify every locked entry exists and matches both lock & manifest pinned hash
    for rel, meta in sorted(lock_files.items()):
        fp = depot_root / rel
        if not fp.is_file():
            missing_locked.append(rel)
            continue
        actual = compute_sha256(fp)
        checked += 1
        exp_lock = str(meta.get("sha256", "")).strip().lower()
        exp_pin = str(catalog_by_rel.get(rel, {}).get("sha256", "")).strip().lower()
        if (exp_lock and actual != exp_lock) or (exp_pin and actual != exp_pin):
            mismatches.append({
                "relpath": rel,
                "expected_lock": exp_lock,
                "expected_manifest": exp_pin,
                "actual": actual,
            })

    # 2. Also verify any cached catalog file not yet in lockfile against manifest pinned hash
    for rel, art in sorted(catalog_by_rel.items()):
        if rel in lock_files:
            continue
        fp = depot_root / rel
        if not fp.is_file():
            continue
        actual = compute_sha256(fp)
        checked += 1
        exp_pin = str(art.get("sha256", "")).strip().lower()
        if exp_pin and actual != exp_pin:
            mismatches.append({
                "relpath": rel,
                "expected_lock": "",
                "expected_manifest": exp_pin,
                "actual": actual,
            })

    ok = (not mismatches) and (not missing_locked)
    return {
        "ok": ok,
        "checked": checked,
        "mismatches": mismatches,
        "missing_locked": missing_locked,
    }


def resolve_safe_depot_file(depot_root: Path, url_path: str) -> Optional[Path]:
    """Resolve an HTTP URL path to a strictly confined regular file inside depot_root.

    Rejects path traversal ('..'), URL-encoded traversal, backslashes, null bytes,
    dotfiles, symlinks escaping depot_root, and access outside kb/ or pkgs/.
    """
    raw = urllib.parse.unquote(url_path)
    if "\x00" in raw or "\\" in raw:
        return None
    stripped = raw.lstrip("/")
    if not stripped:
        return None
    parts = stripped.split("/")
    if parts[0] not in ("kb", "pkgs"):
        return None
    for seg in parts:
        if not seg or seg in (".", "..") or seg.startswith("."):
            return None
        if not SAFE_SEGMENT_RE.match(seg):
            return None

    root_resolved = depot_root.resolve()
    candidate = root_resolved.joinpath(*parts)
    # Check symlink escape before and after resolve
    try:
        resolved = candidate.resolve(strict=True)
    except OSError:
        return None
    try:
        resolved.relative_to(root_resolved)
    except ValueError:
        return None
    if not resolved.is_file():
        return None
    return resolved


class DepotHTTPServer(ThreadingHTTPServer):
    allow_reuse_address = True

    def __init__(
        self,
        server_address: Tuple[str, int],
        depot_root: Path,
        kb_matrix: Dict[str, Any],
        pkg_catalog: Dict[str, Any],
        quiet: bool = False,
    ) -> None:
        self.depot_root = depot_root.resolve()
        self.kb_matrix = kb_matrix
        self.pkg_catalog = pkg_catalog
        self.quiet = quiet
        super().__init__(server_address, DepotHTTPRequestHandler)


class DepotHTTPRequestHandler(BaseHTTPRequestHandler):
    server: DepotHTTPServer  # type: ignore[assignment]

    def log_message(self, fmt: str, *args: Any) -> None:
        if not self.server.quiet:
            sys.stderr.write(f"[vag-depot-httpd] {self.address_string()} - {fmt % args}\n")

    def _send_bytes(self, status: int, content_type: str, body: bytes, extra_headers: Optional[Dict[str, str]] = None, head_only: bool = False) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        if not head_only and body:
            self.wfile.write(body)

    def _handle(self, head_only: bool) -> None:
        parsed = urllib.parse.urlsplit(self.path)
        raw_path = parsed.path

        # Reject any raw traversal tokens even before unquoting
        if ".." in raw_path or "%2e" in raw_path.lower() or "\\" in raw_path or "%5c" in raw_path.lower():
            self._send_bytes(HTTPStatus.FORBIDDEN, "application/json", b'{"error":"forbidden"}\n', head_only=head_only)
            return

        if raw_path == "/health":
            payload = json.dumps({"ok": True, "depot_ready": True}).encode("utf-8")
            self._send_bytes(HTTPStatus.OK, "application/json", payload, head_only=head_only)
            return

        if raw_path == "/manifest.json":
            lock = load_lockfile(self.server.depot_root)
            # Sanitized manifest summary (strictly zero host paths!)
            summary = {
                "schema_version": 1,
                "os_profiles": sorted(self.server.kb_matrix["os_profiles"].keys()),
                "profiles": sorted(self.server.pkg_catalog["profiles"].keys()),
                "cached_files": {
                    rel: {"sha256": m.get("sha256", ""), "size": m.get("size", 0)}
                    for rel, m in sorted(lock.get("files", {}).items())
                },
            }
            payload = (json.dumps(summary, indent=2) + "\n").encode("utf-8")
            self._send_bytes(HTTPStatus.OK, "application/json", payload, head_only=head_only)
            return

        m = re.fullmatch(r"/scripts/lab-freeze-([A-Za-z0-9._-]+)\.cmd", raw_path)
        if m:
            os_id = m.group(1)
            if os_id not in self.server.kb_matrix["os_profiles"]:
                self._send_bytes(HTTPStatus.NOT_FOUND, "text/plain", b"Unknown OS profile\n", head_only=head_only)
                return
            script = render_lab_freeze_cmd(self.server.kb_matrix, os_id)
            sha = hashlib.sha256(script).hexdigest()
            self._send_bytes(
                HTTPStatus.OK,
                "text/plain; charset=ascii",
                script,
                extra_headers={"X-VAG-SHA256": sha},
                head_only=head_only,
            )
            return

        target = resolve_safe_depot_file(self.server.depot_root, raw_path)
        if target is None:
            # Distinguish forbidden paths outside kb/pkgs from missing files inside kb/pkgs
            norm = urllib.parse.unquote(raw_path).lstrip("/")
            top = norm.split("/", 1)[0] if norm else ""
            if top not in ("kb", "pkgs"):
                self._send_bytes(HTTPStatus.FORBIDDEN, "application/json", b'{"error":"forbidden"}\n', head_only=head_only)
            else:
                self._send_bytes(HTTPStatus.NOT_FOUND, "application/json", b'{"error":"not_found"}\n', head_only=head_only)
            return

        rel = PurePosixPath(*target.relative_to(self.server.depot_root).parts).as_posix()
        lock = load_lockfile(self.server.depot_root)
        sha = str((lock.get("files", {}).get(rel) or {}).get("sha256", ""))
        if not sha:
            sha = compute_sha256(target)
        size = target.stat().st_size

        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(size))
        self.send_header("X-VAG-SHA256", sha)
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        if not head_only:
            with target.open("rb") as fh:
                while True:
                    chunk = fh.read(256 * 1024)
                    if not chunk:
                        break
                    self.wfile.write(chunk)

    def do_GET(self) -> None:
        self._handle(head_only=False)

    def do_HEAD(self) -> None:
        self._handle(head_only=True)

    def do_POST(self) -> None:
        self._send_bytes(HTTPStatus.METHOD_NOT_ALLOWED, "application/json", b'{"error":"method_not_allowed"}\n')

    def do_PUT(self) -> None:
        self._send_bytes(HTTPStatus.METHOD_NOT_ALLOWED, "application/json", b'{"error":"method_not_allowed"}\n')

    def do_DELETE(self) -> None:
        self._send_bytes(HTTPStatus.METHOD_NOT_ALLOWED, "application/json", b'{"error":"method_not_allowed"}\n')


def start_depot_server(
    depot_root: Path,
    *,
    bind: str = "127.0.0.1",
    port: int = 0,
    kb_matrix: Optional[Dict[str, Any]] = None,
    pkg_catalog: Optional[Dict[str, Any]] = None,
    quiet: bool = False,
) -> Tuple[DepotHTTPServer, threading.Thread]:
    kb = kb_matrix if kb_matrix is not None else load_kb_matrix()
    pkg = pkg_catalog if pkg_catalog is not None else load_pkg_catalog()
    depot_root.mkdir(parents=True, exist_ok=True)
    httpd = DepotHTTPServer((bind, port), depot_root, kb, pkg, quiet=quiet)
    t = threading.Thread(target=httpd.serve_forever, daemon=True)
    t.start()
    return httpd, t


# ---------------- CLI Subcommands ----------------

def _split_csv(val: Optional[str]) -> List[str]:
    if not val:
        return []
    return [x.strip() for x in val.split(",") if x.strip()]


def cmd_validate(args: argparse.Namespace) -> int:
    kb = load_kb_matrix()
    pkg = load_pkg_catalog()
    summary = validate_manifests(kb, pkg)
    if args.json:
        print(json.dumps({"ok": True, **summary}, indent=2))
    else:
        print(
            f"[OK] Depot manifests valid: {summary['os_profiles']} OS profiles, "
            f"{summary['kb_entries']} KB entries, {summary['packages']} packages, "
            f"{summary['profiles']} named profiles."
        )
    return 0


def cmd_plan(args: argparse.Namespace) -> int:
    kb = load_kb_matrix()
    pkg = load_pkg_catalog()
    validate_manifests(kb, pkg)
    os_id = resolve_os_profile(kb, os_profile=args.os, build=args.build)
    plan = build_provision_plan(
        kb_matrix=kb,
        pkg_catalog=pkg,
        os_profile_id=os_id,
        arch=args.arch,
        lang=args.lang,
        profiles=_split_csv(args.profile),
        kb_stages=_split_csv(args.kb_stages),
        extra_kbs=_split_csv(args.kbs),
        extra_pkgs=_split_csv(args.pkgs),
        build_override=args.build,
    )
    if args.json:
        print(json.dumps(plan, indent=2))
    else:
        print(f"Provision Plan: {plan['display_name']} ({plan['os_profile']}, arch={plan['arch']}, build={plan['build']}, lang={plan['lang']})")
        print(f"  Lab Freeze: {'YES' if plan['apply_lab_freeze'] else 'no'} ({plan['lab_freeze_script_url_path']})")
        print(f"  KBs ({len(plan['kbs'])}):")
        for k in plan["kbs"]:
            print(f"    - {k['id']} [{k['install_mode']}] -> {k['relpath']}")
        print(f"  Packages ({len(plan['packages'])}):")
        for p in plan["packages"]:
            print(f"    - {p['id']}:{p['variant']} [{p['install_type']}] -> {p['relpath']}")
        if plan["skipped_packages"]:
            print(f"  Skipped ({len(plan['skipped_packages'])}):")
            for s in plan["skipped_packages"]:
                print(f"    - {s['id']}: {s['reason']}")
    return 0


def cmd_status(args: argparse.Namespace) -> int:
    depot_root = resolve_depot_root(args.root, required=True)
    assert depot_root is not None
    kb = load_kb_matrix()
    pkg = load_pkg_catalog()
    validate_manifests(kb, pkg)
    lock = load_lockfile(depot_root)
    lock_files = lock.get("files", {})

    if args.os or args.build is not None:
        os_id = resolve_os_profile(kb, os_profile=args.os, build=args.build)
        plan = build_provision_plan(
            kb_matrix=kb,
            pkg_catalog=pkg,
            os_profile_id=os_id,
            arch=args.arch,
            lang=args.lang,
            profiles=_split_csv(args.profile),
            kb_stages=_split_csv(args.kb_stages),
            extra_kbs=_split_csv(args.kbs),
            extra_pkgs=_split_csv(args.pkgs),
            build_override=args.build,
        )
        artifacts = list(plan["kbs"]) + list(plan["packages"])
    else:
        artifacts = _iter_all_catalog_artifacts(kb, pkg)

    rows = [check_artifact_status(depot_root, a, lock_files, rehash=args.rehash) for a in artifacts]
    counts: Dict[str, int] = {}
    for r in rows:
        counts[r["status"]] = counts.get(r["status"], 0) + 1

    if args.json:
        print(json.dumps({"counts": counts, "artifacts": rows}, indent=2))
    else:
        print(f"Depot status: {counts}")
        for r in rows:
            print(f"  [{r['status']:19s}] {r['relpath']} ({r['cached_size']} B)")
    return 1 if counts.get("HASH_MISMATCH", 0) > 0 else 0


def cmd_sync(args: argparse.Namespace) -> int:
    depot_root = resolve_depot_root(args.root, required=True)
    assert depot_root is not None
    kb = load_kb_matrix()
    pkg = load_pkg_catalog()
    validate_manifests(kb, pkg)

    if args.os or args.build is not None:
        os_id = resolve_os_profile(kb, os_profile=args.os, build=args.build)
        plan = build_provision_plan(
            kb_matrix=kb,
            pkg_catalog=pkg,
            os_profile_id=os_id,
            arch=args.arch,
            lang=args.lang,
            profiles=_split_csv(args.profile),
            kb_stages=_split_csv(args.kb_stages),
            extra_kbs=_split_csv(args.kbs),
            extra_pkgs=_split_csv(args.pkgs),
            build_override=args.build,
        )
        artifacts = list(plan["kbs"]) + list(plan["packages"])
    else:
        artifacts = _iter_all_catalog_artifacts(kb, pkg)

    res = sync_artifacts(
        depot_root,
        artifacts,
        dry_run=args.dry_run,
        from_local_dir=args.from_local_dir,
        force=args.force,
    )
    if args.json:
        print(json.dumps(res, indent=2))
    else:
        print(f"Sync complete: synced={res['synced']} skipped={res['skipped']} failed={res['failed']} dry_run={res['dry_run']}")
        for item in res["results"]:
            extra = item.get("error") or item.get("sha256") or item.get("url") or ""
            print(f"  [{item['action']:20s}] {item['relpath']} {extra}")
    return 0 if res["failed"] == 0 else 1


def cmd_verify(args: argparse.Namespace) -> int:
    depot_root = resolve_depot_root(args.root, required=True)
    assert depot_root is not None
    kb = load_kb_matrix()
    pkg = load_pkg_catalog()
    validate_manifests(kb, pkg)
    res = verify_depot(depot_root, kb, pkg)
    if args.json:
        print(json.dumps(res, indent=2))
    else:
        status = "PASS" if res["ok"] else "FAIL"
        print(
            f"[VERIFY {status}] checked={res['checked']} "
            f"mismatches={len(res['mismatches'])} missing_locked={len(res['missing_locked'])}"
        )
        for m in res["mismatches"]:
            print(f"  MISMATCH: {m['relpath']} actual={m['actual']}")
        for m in res["missing_locked"]:
            print(f"  MISSING:  {m}")
    return 0 if res["ok"] else 1


def cmd_emit_script(args: argparse.Namespace) -> int:
    kb = load_kb_matrix()
    os_id = resolve_os_profile(kb, os_profile=args.os, build=args.build)
    raw = render_lab_freeze_cmd(kb, os_id)
    if args.out:
        out_fp = Path(args.out).expanduser().resolve()
        out_fp.parent.mkdir(parents=True, exist_ok=True)
        out_fp.write_bytes(raw)
        print(f"Wrote {len(raw)} bytes (CRLF ASCII) to {out_fp}")
    else:
        sys.stdout.buffer.write(raw)
    return 0


def cmd_serve(args: argparse.Namespace) -> int:
    depot_root = resolve_depot_root(args.root, required=True)
    assert depot_root is not None
    kb = load_kb_matrix()
    pkg = load_pkg_catalog()
    validate_manifests(kb, pkg)
    httpd = DepotHTTPServer((args.bind, args.port), depot_root, kb, pkg, quiet=args.quiet)
    host, actual_port = httpd.server_address[0], httpd.server_address[1]
    print(
        json.dumps({
            "listening": f"http://{host}:{actual_port}",
            "guest_url": f"http://10.0.2.2:{actual_port}",
            "port": actual_port,
        }),
        flush=True,
    )
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="vag-depot-sync.py",
        description="Virtual Aero Glass Offline KB & Software Depot manager and local HTTP server.",
    )
    p.add_argument("--root", type=Path, default=None, help="Local depot root directory (or set VAG_DEPOT_ROOT)")
    p.add_argument("--json", action="store_true", help="Emit JSON output")
    sub = p.add_subparsers(dest="command", required=True)

    sp = sub.add_parser("validate", help="Validate kb-matrix.json and pkg-catalog.json schemas & DAGs")
    sp.set_defaults(func=cmd_validate)

    for name, help_text, func in (
        ("plan", "Resolve DAG-ordered KBs/packages/lab-freeze plan for an OS profile", cmd_plan),
        ("status", "Check cached/missing/mismatched status of depot artifacts", cmd_status),
        ("sync", "Download or locally import depot artifacts with SHA-256 lock pinning", cmd_sync),
    ):
        sp = sub.add_parser(name, help=help_text)
        sp.add_argument("--os", default=None, help="OS profile id (e.g. win10-22h2, win10-1507, winxp-sp3, vista-sp2, win7-sp1)")
        sp.add_argument("--build", type=int, default=None, help="NT build number (alternative to --os)")
        sp.add_argument("--arch", choices=ALLOWED_ARCHES, default="x64", help="Target guest arch (default: x64)")
        sp.add_argument("--lang", default="chs", help="Language code for language-specific XP hotfixes (default: chs)")
        sp.add_argument("--profile", default="", help="Comma-separated profile names (e.g. tier1-win10,driver-debug)")
        sp.add_argument("--kb-stages", default="", help="Comma-separated KB stages (kb-core,kb-pu,kb-rollup,kb-sha2-backport)")
        sp.add_argument("--kbs", default="", help="Comma-separated explicit KB ids")
        sp.add_argument("--pkgs", default="", help="Comma-separated explicit package ids")
        if name == "status":
            sp.add_argument("--rehash", action="store_true", help="Recompute SHA-256 of every cached file")
        if name == "sync":
            sp.add_argument("--dry-run", action="store_true", help="Plan sync without downloading or modifying files")
            sp.add_argument("--from-local-dir", type=Path, default=None, help="Import matching filenames from a local directory")
            sp.add_argument("--force", action="store_true", help="Re-verify / re-fetch existing files")
        sp.set_defaults(func=func)

    sp = sub.add_parser("verify", help="Verify SHA-256 of all cached and locked depot files")
    sp.set_defaults(func=cmd_verify)

    sp = sub.add_parser("emit-script", help="Emit pure-ASCII CRLF lab-freeze .cmd script for an OS profile")
    sp.add_argument("--os", default=None, help="OS profile id")
    sp.add_argument("--build", type=int, default=None, help="NT build number")
    sp.add_argument("--out", default=None, help="Output .cmd file path (default: stdout)")
    sp.set_defaults(func=cmd_emit_script)

    sp = sub.add_parser("serve", help="Run read-only local HTTP server for guest provisioning")
    sp.add_argument("--bind", default="127.0.0.1", help="Bind address (default: 127.0.0.1; QEMU guest reaches via 10.0.2.2)")
    sp.add_argument("--port", type=int, default=18765, help="Listen port (0 for ephemeral, default: 18765)")
    sp.add_argument("--quiet", action="store_true", help="Suppress per-request access logs")
    sp.set_defaults(func=cmd_serve)

    return p


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except DepotError as exc:
        sys.stderr.write(f"ERROR: {exc}\n")
        return 2


if __name__ == "__main__":
    sys.exit(main())
