#!/usr/bin/env python3
"""Fetch, verify, and atomically stage Microsoft WHCP-signed Windows 11 x64 drivers.

Reads pinned upstream URLs, versions, optional archive hashes, and per-file
SHA-256 digests from Source/vendor/upstream-sources.json, verifies every file,
validates both Microsoft Windows Hardware Compatibility Publisher (WHCP)
catalogs via win7_cert_validation.py and every PE binary via
win7_pe_validation.py, and atomically stages:

  <out-dir>/wddm-signed-x64/
  <out-dir>/viofs-signed-x64/
  <out-dir>/virtio-win_license.txt  (when present in the virtio-win ISO)

Supports offline/CI archives (--viogpu3d-archive, --viofs-archive), download
caching (--cache-dir), and non-mutating verification (--verify-only).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import urllib.parse
import urllib.request
import zipfile

SCRIPTS_DIR = Path(__file__).resolve().parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import win7_cert_validation  # noqa: E402
import win7_pe_validation  # noqa: E402

CHUNK_SIZE = 1024 * 1024
PE_EXTENSIONS = {'.sys', '.dll', '.exe'}
HEX64_RE = re.compile(r'^[0-9a-f]{64}$')


def _default_repo_root() -> Path:
    return SCRIPTS_DIR.parent.parent


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as fh:
        while True:
            chunk = fh.read(CHUNK_SIZE)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


def _parse_driver_ver_dotted(inf_path: Path) -> str:
    text = inf_path.read_text(encoding='ascii', errors='replace')
    m = re.search(r'^DriverVer\s*=\s*(.+)$', text, re.MULTILINE | re.IGNORECASE)
    if not m:
        return ''
    raw = m.group(1).strip()
    return raw.split(',', 1)[1].strip() if ',' in raw else raw


def load_signed_package_spec(upstream_path: Path, key: str) -> dict[str, object]:
    """Load and validate a signed driver package entry from upstream-sources.json."""
    if not upstream_path.is_file():
        raise FileNotFoundError(f'Missing upstream sources manifest: {upstream_path}')
    data = json.loads(upstream_path.read_text(encoding='utf-8'))
    spec = data.get(key)
    if not isinstance(spec, dict):
        raise ValueError(f'Missing {key!r} entry in {upstream_path}')

    url = str(spec.get('url') or '').strip()
    version = str(spec.get('version') or '').strip()
    iso_subpath = str(spec.get('iso_subpath') or '').strip().strip('/')
    zip_subpath = str(spec.get('zip_subpath') or '').strip().strip('/')
    for sp_name, sp_val in (('iso_subpath', iso_subpath), ('zip_subpath', zip_subpath)):
        if sp_val and any(seg in ('.', '..') for seg in sp_val.replace('\\', '/').split('/')):
            raise ValueError(f'Invalid {key}.{sp_name} in {upstream_path}: {sp_val!r}')
    archive_sha256 = str(spec.get('archive_sha256') or '').strip().lower()
    if archive_sha256 and not HEX64_RE.match(archive_sha256):
        raise ValueError(f'Invalid {key}.archive_sha256 in {upstream_path}: {archive_sha256!r}')

    files_raw = spec.get('files')
    if not isinstance(files_raw, dict) or not files_raw:
        raise ValueError(f'Invalid or empty {key}.files map in {upstream_path}')
    files: dict[str, str] = {}
    for fname, digest in files_raw.items():
        name = str(fname).strip()
        sha = str(digest).strip().lower()
        if not name or '/' in name or '\\' in name or name in ('.', '..'):
            raise ValueError(f'Invalid filename in {key}.files: {fname!r}')
        if not HEX64_RE.match(sha):
            raise ValueError(f'Invalid SHA-256 for {key}.files[{name!r}]: {digest!r}')
        files[name] = sha

    return {
        'key': key,
        'url': url,
        'version': version,
        'iso_subpath': iso_subpath,
        'zip_subpath': zip_subpath,
        'archive_sha256': archive_sha256,
        'files': files,
    }


def _verify_archive_sha256(archive_path: Path, expected_sha256: str, label: str) -> str:
    actual = sha256_file(archive_path)
    if expected_sha256 and actual != expected_sha256:
        raise ValueError(
            f'{label} archive SHA-256 mismatch for {archive_path}: '
            f'expected {expected_sha256}, got {actual}'
        )
    return actual


def _download_file(url: str, dest: Path, expected_sha256: str, label: str) -> Path:
    if not url:
        raise ValueError(f'Missing download URL for {label}')
    dest.parent.mkdir(parents=True, exist_ok=True)
    part_path = dest.parent / f'.{dest.name}.part.{os.getpid()}'
    req = urllib.request.Request(
        url,
        headers={'User-Agent': 'VirtualAeroGlass-FetchSignedDrivers/1.0'},
    )
    h = hashlib.sha256()
    try:
        with urllib.request.urlopen(req, timeout=120) as resp, part_path.open('wb') as out:
            while True:
                chunk = resp.read(CHUNK_SIZE)
                if not chunk:
                    break
                h.update(chunk)
                out.write(chunk)
        actual = h.hexdigest().lower()
        if expected_sha256 and actual != expected_sha256:
            raise ValueError(
                f'{label} downloaded archive SHA-256 mismatch from {url}: '
                f'expected {expected_sha256}, got {actual}'
            )
        os.replace(part_path, dest)
        return dest
    finally:
        if part_path.exists():
            part_path.unlink(missing_ok=True)


def resolve_archive(
    spec: dict[str, object],
    explicit_path: Path | None,
    cache_dir: Path | None,
    temp_dir: Path,
    label: str,
) -> Path:
    """Resolve an archive from an explicit path, cache directory, or pinned URL."""
    expected_sha = str(spec['archive_sha256'])
    if explicit_path is not None:
        resolved = explicit_path.resolve()
        if not resolved.is_file():
            raise FileNotFoundError(f'Specified {label} archive does not exist: {resolved}')
        _verify_archive_sha256(resolved, expected_sha, label)
        return resolved

    url = str(spec['url'])
    parsed_name = Path(urllib.parse.urlparse(url).path).name or f'{spec["key"]}.bin'
    if cache_dir is not None:
        cache_dir.mkdir(parents=True, exist_ok=True)
        cached = cache_dir / parsed_name
        if cached.is_file():
            _verify_archive_sha256(cached, expected_sha, label)
            return cached
        print(f'Downloading {label} -> {cached}')
        return _download_file(url, cached, expected_sha, label)

    dest = temp_dir / parsed_name
    print(f'Downloading {label} -> {dest}')
    return _download_file(url, dest, expected_sha, label)


def _normalize_member_parts(raw_name: str) -> list[str]:
    if raw_name.startswith('/') or raw_name.startswith('\\') or re.match(r'^[A-Za-z]:', raw_name):
        raise ValueError(f'Unsafe absolute archive member path: {raw_name!r}')
    norm = raw_name.replace('\\', '/')
    while norm.startswith('./'):
        norm = norm[2:]
    parts = [p for p in norm.split('/') if p and p != '.']
    if any(p == '..' for p in parts):
        raise ValueError(f'Unsafe archive member path traversal: {raw_name!r}')
    return parts


def extract_zip_package(
    zip_path: Path,
    dest_dir: Path,
    *,
    subpath: str = '',
    only_files: set[str] | None = None,
    license_dest: Path | None = None,
) -> Path | None:
    """Extract a driver package from a ZIP archive safely into dest_dir."""
    dest_dir.mkdir(parents=True, exist_ok=True)
    sub_parts = [p.lower() for p in subpath.strip('/').split('/') if p] if subpath else []
    allowed_map = {name.lower(): name for name in only_files} if only_files is not None else None
    extracted_license: Path | None = None

    with zipfile.ZipFile(zip_path, 'r') as zf:
        file_infos: list[tuple[zipfile.ZipInfo, list[str]]] = []
        for info in zf.infolist():
            if info.is_dir():
                continue
            mode = (info.external_attr >> 16) & 0o170000
            if mode == stat.S_IFLNK:
                raise ValueError(f'Refusing symlink in ZIP archive {zip_path}: {info.filename!r}')
            parts = _normalize_member_parts(info.filename)
            if not parts:
                continue
            file_infos.append((info, parts))

        if not file_infos:
            raise ValueError(f'Archive {zip_path} contains no files')

        # Partition optional top-level license file from driver package members.
        pkg_infos: list[tuple[zipfile.ZipInfo, list[str]]] = []
        for info, parts in file_infos:
            lower_parts = [p.lower() for p in parts]
            if license_dest is not None and len(parts) == 1 and lower_parts[0] == 'virtio-win_license.txt':
                license_dest.write_bytes(zf.read(info))
                extracted_license = license_dest
                continue
            pkg_infos.append((info, parts))

        if not pkg_infos:
            raise ValueError(f'Archive {zip_path} contains no driver package files')

        # Without an explicit subpath, allow flat files or any single common leaf
        # directory prefix (e.g. `viogpu3d-x64-signed/` or `drivers/viogpu3d/`),
        # failing closed if files span multiple directories or nested subtrees.
        common_parent: tuple[str, ...] | None = None
        if not sub_parts:
            parent_dirs = {tuple(p.lower() for p in parts[:-1]) for _, parts in pkg_infos}
            if len(parent_dirs) == 1:
                common_parent = next(iter(parent_dirs))

        seen_names: set[str] = set()
        for info, parts in pkg_infos:
            lower_parts = [p.lower() for p in parts]
            if sub_parts:
                if lower_parts[:len(sub_parts)] != sub_parts:
                    continue
                if len(parts) != len(sub_parts) + 1:
                    raise ValueError(
                        f'Unexpected nested path inside subpath {subpath!r} in archive {zip_path}: '
                        f'{info.filename!r}'
                    )
                rel_name = parts[-1]
            else:
                if common_parent is None:
                    raise ValueError(
                        f'Unexpected nested path in archive {zip_path}: {info.filename!r}'
                    )
                rel_name = parts[-1]

            if allowed_map is not None:
                canonical = allowed_map.get(rel_name.lower())
                if canonical is None:
                    continue
                rel_name = canonical

            if rel_name.lower() in seen_names:
                raise ValueError(f'Duplicate file {rel_name!r} in archive {zip_path}')
            seen_names.add(rel_name.lower())
            (dest_dir / rel_name).write_bytes(zf.read(info))

        if sub_parts and not seen_names:
            raise FileNotFoundError(f'Subpath {subpath!r} not found in ZIP archive {zip_path}')

    return extracted_license


def _resolve_hardlink_target(
    member: str,
    hardlink_targets: dict[str, str],
    symlinks: set[str],
    iso_path: Path,
) -> str:
    resolved = member
    seen: set[str] = {resolved}
    while resolved in hardlink_targets:
        nxt = hardlink_targets[resolved]
        if nxt in seen:
            raise ValueError(f'Hard-link cycle in ISO archive {iso_path}: {member!r}')
        seen.add(nxt)
        resolved = nxt
    if resolved in symlinks:
        raise ValueError(f'Refusing symlink in ISO archive {iso_path}: {member!r}')
    return resolved


def _extract_iso_with_bsdtar(
    iso_path: Path,
    dest_dir: Path,
    subpath: str,
    license_dest: Path | None,
    *,
    only_files: set[str] | None = None,
) -> Path | None:
    bsdtar = shutil.which('bsdtar')
    if not bsdtar:
        raise FileNotFoundError('bsdtar not found')

    listing = subprocess.run(
        [bsdtar, '-tf', str(iso_path)],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.splitlines()
    verbose_listing = subprocess.run(
        [bsdtar, '-tvf', str(iso_path)],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.splitlines()
    if len(listing) != len(verbose_listing):
        raise RuntimeError(
            f'bsdtar -tf ({len(listing)}) and -tvf ({len(verbose_listing)}) line count mismatch '
            f'for {iso_path}'
        )

    # Fedora virtio-win ISOs deduplicate identical ISO9660 extents across OS
    # directories (e.g. viofs/w11/amd64/* -> viofs/2k25/amd64/*). libarchive
    # exposes those duplicate extents as tar hard-links, so extracting only the
    # link path fails unless we resolve and extract the canonical target extent.
    hardlink_targets: dict[str, str] = {}
    symlinks: set[str] = set()
    directories: set[str] = set()
    for raw, vline in zip(listing, verbose_listing):
        entry = raw.strip()
        if not entry:
            continue
        if vline.startswith('d'):
            directories.add(entry)
            continue
        if vline.startswith('l'):
            symlinks.add(entry)
            continue
        marker = f' {entry} link to '
        idx = vline.find(marker)
        if idx != -1:
            target = vline[idx + len(marker):].strip()
            _normalize_member_parts(target)
            hardlink_targets[entry] = target

    sub_parts = [p.lower() for p in subpath.strip('/').split('/') if p]
    allowed_map = {name.lower(): name for name in only_files} if only_files is not None else None
    pkg_members: list[tuple[str, str]] = []
    seen_names: set[str] = set()
    license_member: str | None = None

    for raw in listing:
        entry = raw.strip()
        if not entry or entry.endswith('/') or entry in directories:
            continue
        parts = _normalize_member_parts(entry)
        if not parts:
            continue
        lower_parts = [p.lower() for p in parts]
        if license_dest is not None and len(parts) == 1 and lower_parts[0] == 'virtio-win_license.txt':
            if entry in symlinks:
                raise ValueError(f'Refusing symlink in ISO archive {iso_path}: {entry!r}')
            license_member = _resolve_hardlink_target(entry, hardlink_targets, symlinks, iso_path)
        elif len(parts) == len(sub_parts) + 1 and lower_parts[:len(sub_parts)] == sub_parts:
            out_name = parts[-1]
            if allowed_map is not None:
                canonical = allowed_map.get(out_name.lower())
                if canonical is None:
                    continue
                out_name = canonical
            if entry in symlinks:
                raise ValueError(f'Refusing symlink in ISO archive {iso_path}: {entry!r}')
            if out_name.lower() in seen_names:
                raise ValueError(f'Duplicate file {out_name!r} in ISO archive {iso_path}')
            seen_names.add(out_name.lower())
            resolved_member = _resolve_hardlink_target(entry, hardlink_targets, symlinks, iso_path)
            pkg_members.append((resolved_member, out_name))

    if not pkg_members:
        raise FileNotFoundError(f'Subpath {subpath!r} not found in ISO {iso_path}')

    members_to_extract: list[str] = []
    seen_extract: set[str] = set()
    for member, _ in pkg_members:
        if member not in seen_extract:
            seen_extract.add(member)
            members_to_extract.append(member)
    if license_member and license_member not in seen_extract:
        seen_extract.add(license_member)
        members_to_extract.append(license_member)

    with tempfile.TemporaryDirectory(prefix='vag-iso-extract-') as raw_dir:
        raw_root = Path(raw_dir)
        subprocess.run(
            [
                bsdtar, '-xf', str(iso_path), '--no-same-permissions',
                '-C', str(raw_root), '--', *members_to_extract,
            ],
            check=True,
            capture_output=True,
            text=True,
        )
        dest_dir.mkdir(parents=True, exist_ok=True)
        for member, basename in pkg_members:
            src = raw_root / Path(*_normalize_member_parts(member))
            if not src.is_file() or src.is_symlink():
                raise FileNotFoundError(f'Failed to extract {member!r} from {iso_path}')
            shutil.copyfile(src, dest_dir / basename)

        if license_member and license_dest is not None:
            lic_src = raw_root / Path(*_normalize_member_parts(license_member))
            if lic_src.is_file() and not lic_src.is_symlink():
                shutil.copyfile(lic_src, license_dest)
                return license_dest
    return None


def _copy_extracted_subpath(
    root: Path,
    dest_dir: Path,
    subpath: str,
    license_dest: Path | None,
    *,
    only_files: set[str] | None = None,
) -> Path | None:
    cur = root
    for seg in [p for p in subpath.strip('/').split('/') if p]:
        matches = [p for p in cur.iterdir() if p.is_dir() and p.name.lower() == seg.lower()]
        if not matches:
            raise FileNotFoundError(f'Subpath {subpath!r} not found under {root}')
        cur = matches[0]
    allowed_map = {name.lower(): name for name in only_files} if only_files is not None else None
    dest_dir.mkdir(parents=True, exist_ok=True)
    for child in sorted(cur.iterdir()):
        if not child.is_file() or child.is_symlink():
            continue
        out_name = child.name
        if allowed_map is not None:
            canonical = allowed_map.get(out_name.lower())
            if canonical is None:
                continue
            out_name = canonical
        shutil.copyfile(child, dest_dir / out_name)
    if license_dest is not None:
        for child in root.iterdir():
            if child.is_file() and not child.is_symlink() and child.name.lower() == 'virtio-win_license.txt':
                shutil.copyfile(child, license_dest)
                return license_dest
    return None


def extract_iso_package(
    iso_path: Path,
    dest_dir: Path,
    *,
    subpath: str,
    only_files: set[str] | None = None,
    license_dest: Path | None = None,
) -> Path | None:
    """Extract subpath (and optional virtio-win_license.txt) from an ISO without root."""
    if shutil.which('bsdtar'):
        return _extract_iso_with_bsdtar(
            iso_path, dest_dir, subpath, license_dest, only_files=only_files
        )

    sevenz = shutil.which('7z')
    if sevenz:
        with tempfile.TemporaryDirectory(prefix='vag-iso-7z-') as raw_dir:
            raw_root = Path(raw_dir)
            targets = [f'{subpath}/*']
            if license_dest is not None:
                targets.append('virtio-win_license.txt')
            subprocess.run(
                [sevenz, 'x', '-y', f'-o{raw_root}', str(iso_path), *targets],
                check=True,
                capture_output=True,
                text=True,
            )
            return _copy_extracted_subpath(
                raw_root, dest_dir, subpath, license_dest, only_files=only_files
            )

    xorriso = shutil.which('xorriso')
    if xorriso:
        with tempfile.TemporaryDirectory(prefix='vag-iso-xorriso-') as raw_dir:
            raw_root = Path(raw_dir)
            sub_out = raw_root / subpath
            sub_out.parent.mkdir(parents=True, exist_ok=True)
            subprocess.run(
                [xorriso, '-osirrox', 'on', '-indev', str(iso_path), '-extract', f'/{subpath}', str(sub_out)],
                check=True,
                capture_output=True,
                text=True,
            )
            if license_dest is not None:
                subprocess.run(
                    [xorriso, '-osirrox', 'on', '-indev', str(iso_path), '-extract',
                     '/virtio-win_license.txt', str(raw_root / 'virtio-win_license.txt')],
                    check=False,
                    capture_output=True,
                    text=True,
                )
            return _copy_extracted_subpath(
                raw_root, dest_dir, subpath, license_dest, only_files=only_files
            )

    hdiutil = shutil.which('hdiutil')
    if hdiutil and sys.platform == 'darwin':
        with tempfile.TemporaryDirectory(prefix='vag-iso-mnt-') as mnt_dir:
            subprocess.run(
                [hdiutil, 'attach', '-nobrowse', '-readonly', '-mountpoint', mnt_dir, str(iso_path)],
                check=True,
                capture_output=True,
                text=True,
            )
            try:
                return _copy_extracted_subpath(
                    Path(mnt_dir), dest_dir, subpath, license_dest, only_files=only_files
                )
            finally:
                subprocess.run(
                    [hdiutil, 'detach', '-force', mnt_dir],
                    check=False,
                    capture_output=True,
                    text=True,
                )

    raise RuntimeError(
        'No ISO extraction tool available (tried bsdtar, 7z, xorriso, hdiutil)'
    )


def extract_package_archive(
    archive_path: Path,
    dest_dir: Path,
    *,
    subpath: str = '',
    only_files: set[str] | None = None,
    license_dest: Path | None = None,
) -> Path | None:
    """Dispatch archive extraction by file signature / extension (.zip vs .iso)."""
    if zipfile.is_zipfile(archive_path):
        return extract_zip_package(
            archive_path, dest_dir, subpath=subpath, only_files=only_files, license_dest=license_dest
        )
    if archive_path.suffix.lower() == '.iso' or subpath:
        return extract_iso_package(
            archive_path, dest_dir, subpath=subpath, only_files=only_files, license_dest=license_dest
        )
    raise ValueError(f'Unsupported archive format for {archive_path}')


def verify_signed_package_dir(
    pkg_dir: Path,
    spec: dict[str, object],
    *,
    iso_subdir: str,
    cat_filename: str,
    inf_filename: str,
    label: str,
) -> dict[str, object]:
    """Fail-closed verification of hashes, extra files, INF version, WHCP catalog, and PE binaries."""
    if not pkg_dir.is_dir():
        raise FileNotFoundError(f'Missing {label} package directory: {pkg_dir}')

    expected_files: dict[str, str] = spec['files']  # type: ignore[assignment]
    for fname, expected_sha in sorted(expected_files.items()):
        fpath = pkg_dir / fname
        if not fpath.is_file() or fpath.is_symlink():
            raise FileNotFoundError(f'Missing pinned {label} file: {fpath}')
        actual_sha = sha256_file(fpath)
        if actual_sha != expected_sha:
            raise ValueError(
                f'{label} SHA-256 mismatch for {fpath}: '
                f'expected {expected_sha}, got {actual_sha}'
            )

    extra_entries = sorted(
        p.name for p in pkg_dir.iterdir()
        if p.name not in expected_files or p.is_dir()
    )
    if extra_entries:
        raise ValueError(
            f'Unpinned extra entry/entries in {label} directory {pkg_dir}: '
            f'{", ".join(extra_entries)}'
        )

    expected_ver = str(spec['version'])
    actual_ver = _parse_driver_ver_dotted(pkg_dir / inf_filename)
    if expected_ver and actual_ver != expected_ver:
        raise ValueError(
            f'{label} INF DriverVer mismatch in {pkg_dir / inf_filename}: '
            f'expected {expected_ver!r}, got {actual_ver!r}'
        )

    cert_chain = win7_cert_validation.validate_microsoft_whcp_catalog_file(pkg_dir / cat_filename)

    pe_checked = 0
    for fname in sorted(expected_files):
        fpath = pkg_dir / fname
        if fpath.suffix.lower() not in PE_EXTENSIONS:
            continue
        stage_key = f'drivers/{iso_subdir}/{fname}'
        mapping = win7_pe_validation.ISO_STAGING_PE_MAP.get(stage_key)
        if mapping is None:
            raise ValueError(
                f'No PE validation role registered in win7_pe_validation.ISO_STAGING_PE_MAP '
                f'for {stage_key!r}'
            )
        role, expected_arch = mapping
        win7_pe_validation.validate_pe_file(
            fpath,
            role=role,
            arch=expected_arch,
            strict_os_version=True,
        )
        pe_checked += 1

    return {
        'label': label,
        'version': actual_ver,
        'files_verified': len(expected_files),
        'pe_verified': pe_checked,
        'catalog_sha1': cert_chain.leaf.sha1_thumbprint,
        'catalog_subject': cert_chain.leaf.subject_summary,
    }


def _atomic_replace_dir(staging_dir: Path, target_dir: Path) -> None:
    backup_dir: Path | None = None
    if target_dir.exists():
        backup_dir = target_dir.parent / f'.backup-{target_dir.name}.{os.getpid()}'
        if backup_dir.exists():
            shutil.rmtree(backup_dir)
        os.replace(target_dir, backup_dir)
    try:
        os.replace(staging_dir, target_dir)
    except Exception:
        if backup_dir is not None and backup_dir.exists() and not target_dir.exists():
            os.replace(backup_dir, target_dir)
        raise
    else:
        if backup_dir is not None and backup_dir.exists():
            shutil.rmtree(backup_dir)


def run_fetch_or_verify(args: argparse.Namespace) -> dict[str, dict[str, object]]:
    upstream_path = args.upstream_sources.resolve()
    out_dir = args.out_dir.resolve()

    wddm_spec = load_signed_package_spec(upstream_path, 'viogpu3d_signed_x64')
    viofs_spec = load_signed_package_spec(upstream_path, 'viofs_signed_x64')

    if args.verify_only:
        wddm_res = verify_signed_package_dir(
            out_dir / 'wddm-signed-x64',
            wddm_spec,
            iso_subdir='wddm-signed-x64',
            cat_filename='viogpu3d.cat',
            inf_filename='viogpu3d.inf',
            label='viogpu3d_signed_x64',
        )
        viofs_res = verify_signed_package_dir(
            out_dir / 'viofs-signed-x64',
            viofs_spec,
            iso_subdir='viofs-signed-x64',
            cat_filename='viofs.cat',
            inf_filename='viofs.inf',
            label='viofs_signed_x64',
        )
        return {'wddm-signed-x64': wddm_res, 'viofs-signed-x64': viofs_res}

    out_dir.mkdir(parents=True, exist_ok=True)
    cache_dir = args.cache_dir.resolve() if args.cache_dir else None

    staging_root = Path(tempfile.mkdtemp(prefix='.staging-signed-drivers-', dir=out_dir))
    dl_tmp = Path(tempfile.mkdtemp(prefix='vag-signed-dl-'))
    try:
        wddm_archive = resolve_archive(
            wddm_spec, args.viogpu3d_archive, cache_dir, dl_tmp, 'viogpu3d_signed_x64'
        )
        viofs_archive = resolve_archive(
            viofs_spec, args.viofs_archive, cache_dir, dl_tmp, 'viofs_signed_x64'
        )

        wddm_stage = staging_root / 'wddm-signed-x64'
        viofs_stage = staging_root / 'viofs-signed-x64'
        license_stage = staging_root / 'virtio-win_license.txt'

        extract_package_archive(
            wddm_archive,
            wddm_stage,
            subpath=str(wddm_spec['zip_subpath']),
        )
        extracted_license = extract_package_archive(
            viofs_archive,
            viofs_stage,
            subpath=str(viofs_spec['iso_subpath']),
            only_files=set(viofs_spec['files'].keys()),  # type: ignore[union-attr]
            license_dest=license_stage,
        )

        # Verify BOTH packages completely before mutating any destination directory.
        wddm_res = verify_signed_package_dir(
            wddm_stage,
            wddm_spec,
            iso_subdir='wddm-signed-x64',
            cat_filename='viogpu3d.cat',
            inf_filename='viogpu3d.inf',
            label='viogpu3d_signed_x64',
        )
        viofs_res = verify_signed_package_dir(
            viofs_stage,
            viofs_spec,
            iso_subdir='viofs-signed-x64',
            cat_filename='viofs.cat',
            inf_filename='viofs.inf',
            label='viofs_signed_x64',
        )

        _atomic_replace_dir(wddm_stage, out_dir / 'wddm-signed-x64')
        _atomic_replace_dir(viofs_stage, out_dir / 'viofs-signed-x64')
        if extracted_license is not None and extracted_license.is_file():
            os.replace(extracted_license, out_dir / 'virtio-win_license.txt')

        return {'wddm-signed-x64': wddm_res, 'viofs-signed-x64': viofs_res}
    finally:
        shutil.rmtree(staging_root, ignore_errors=True)
        shutil.rmtree(dl_tmp, ignore_errors=True)


def build_arg_parser() -> argparse.ArgumentParser:
    repo_root = _default_repo_root()
    p = argparse.ArgumentParser(
        description=(
            'Fetch, verify, and atomically stage Microsoft WHCP-signed Windows 11 x64 '
            'viogpu3d and viofs driver packages pinned in Source/vendor/upstream-sources.json.'
        )
    )
    p.add_argument(
        '--upstream-sources',
        type=Path,
        default=repo_root / 'Source/vendor/upstream-sources.json',
        help='Path to upstream-sources.json manifest',
    )
    p.add_argument(
        '--out-dir',
        type=Path,
        default=repo_root / 'Source/Build/Signed-Drivers',
        help='Target directory for staged wddm-signed-x64/ and viofs-signed-x64/',
    )
    p.add_argument(
        '--viogpu3d-archive',
        type=Path,
        default=None,
        help='Optional local viogpu3d-x64-signed.zip archive (skips download)',
    )
    p.add_argument(
        '--viofs-archive',
        type=Path,
        default=None,
        help='Optional local virtio-win ISO or ZIP archive (skips download)',
    )
    p.add_argument(
        '--cache-dir',
        type=Path,
        default=None,
        help='Optional directory to cache downloaded upstream archives',
    )
    p.add_argument(
        '--verify-only',
        action='store_true',
        help='Verify an already-staged --out-dir without downloading or modifying files',
    )
    return p


def main(argv: list[str] | None = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    try:
        results = run_fetch_or_verify(args)
    except (
        FileNotFoundError,
        ValueError,
        RuntimeError,
        subprocess.CalledProcessError,
        zipfile.BadZipFile,
        win7_cert_validation.CertValidationError,
        win7_pe_validation.Win7PEValidationError,
    ) as exc:
        print(f'FAIL: {exc}', file=sys.stderr)
        return 1

    mode = 'Verified' if args.verify_only else 'Staged and verified'
    for pkg_name, info in results.items():
        print(
            f'OK: {mode} {pkg_name} v{info["version"]} '
            f'({info["files_verified"]} files, {info["pe_verified"]} PEs, '
            f'WHCP leaf sha1={info["catalog_sha1"]})'
        )
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
