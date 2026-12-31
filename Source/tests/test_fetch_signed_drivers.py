#!/usr/bin/env python3
"""Unit tests for Source/scripts/fetch-signed-drivers.py."""
from __future__ import annotations

import hashlib
import importlib.util
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest import mock
import zipfile

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
SCRIPTS_DIR = REPO_ROOT / 'Source/scripts'
TESTS_DIR = REPO_ROOT / 'Source/tests'
for p in (SCRIPTS_DIR, TESTS_DIR):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import win7_cert_validation  # noqa: E402
from test_win7_pe_imports import (  # noqa: E402
    IMAGE_SUBSYSTEM_NATIVE,
    IMAGE_SUBSYSTEM_WINDOWS_CUI,
    build_synthetic_pe,
)


def _load_fetch_module():
    script_path = SCRIPTS_DIR / 'fetch-signed-drivers.py'
    spec = importlib.util.spec_from_file_location('fetch_signed_drivers', script_path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


FETCH_MOD = _load_fetch_module()


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().lower()


def _make_self_signed_catalog(tmp_dir: Path, name: str) -> bytes:
    """Create a real DER PKCS#7 catalog signed by a non-Microsoft self-signed key."""
    key = tmp_dir / f'{name}.key'
    crt = tmp_dir / f'{name}.crt'
    payload = tmp_dir / f'{name}.payload'
    cat = tmp_dir / f'{name}.cat'
    payload.write_bytes(b'synthetic-catalog-payload-' + name.encode('ascii'))
    subprocess.run(
        [
            'openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes',
            '-keyout', str(key), '-out', str(crt),
            '-days', '30', '-subj', '/CN=Synthetic Non-Microsoft Test Signer',
        ],
        check=True,
        capture_output=True,
    )
    subprocess.run(
        [
            'openssl', 'cms', '-sign', '-binary', '-nodetach',
            '-in', str(payload), '-signer', str(crt), '-inkey', str(key),
            '-md', 'sha256', '-outform', 'DER', '-out', str(cat),
        ],
        check=True,
        capture_output=True,
    )
    return cat.read_bytes()


def _fake_whcp_chain(cat_path: Path) -> win7_cert_validation.ValidatedCertChain:
    leaf = mock.MagicMock()
    leaf.sha1_thumbprint = 'A' * 40
    leaf.subject_summary = 'CN=Microsoft Windows Hardware Compatibility Publisher'
    return win7_cert_validation.ValidatedCertChain(
        mode='whcp',
        leaf=leaf,
        catalog_digest_alg='sha256',
    )


def _build_synthetic_signed_packages(tmp_dir: Path) -> tuple[dict[str, bytes], dict[str, bytes], bytes]:
    """Return synthetic (wddm_files, viofs_files, license_bytes) that pass real PE validation."""
    wddm_cat = _make_self_signed_catalog(tmp_dir, 'viogpu3d')
    viofs_cat = _make_self_signed_catalog(tmp_dir, 'viofs')

    wddm_files: dict[str, bytes] = {
        'viogpu3d.sys': build_synthetic_pe(
            arch='x64',
            subsystem=IMAGE_SUBSYSTEM_NATIVE,
            subsystem_version=(10, 0),
            os_version=(10, 0),
            imports={'ntoskrnl.exe': ['DbgPrint']},
            checksum=0x12345678,
        ),
        'neptune_umd.dll': build_synthetic_pe(
            arch='x64',
            subsystem=IMAGE_SUBSYSTEM_WINDOWS_CUI,
            subsystem_version=(10, 0),
            os_version=(10, 0),
            imports={'kernel32.dll': ['GetLastError']},
            exports=['OpenAdapter10_2', 'OpenAdapter12'],
        ),
        'neptune_umd_x86.dll': build_synthetic_pe(
            arch='x86',
            subsystem=IMAGE_SUBSYSTEM_WINDOWS_CUI,
            subsystem_version=(10, 0),
            os_version=(10, 0),
            imports={'kernel32.dll': ['GetLastError']},
            exports=['OpenAdapter10_2', 'OpenAdapter12'],
        ),
        'vulkan_virtio.dll': build_synthetic_pe(
            arch='x64',
            subsystem=IMAGE_SUBSYSTEM_WINDOWS_CUI,
            subsystem_version=(10, 0),
            os_version=(10, 0),
            imports={'kernel32.dll': ['GetLastError']},
            exports=['vk_icdNegotiateLoaderICDInterfaceVersion', 'vk_icdGetInstanceProcAddr'],
        ),
        'vgpusrv.exe': build_synthetic_pe(
            arch='x64',
            subsystem=IMAGE_SUBSYSTEM_WINDOWS_CUI,
            subsystem_version=(10, 0),
            os_version=(10, 0),
            imports={'kernel32.dll': ['ExitProcess']},
        ),
        'viogpuap.exe': build_synthetic_pe(
            arch='x64',
            subsystem=IMAGE_SUBSYSTEM_WINDOWS_CUI,
            subsystem_version=(10, 0),
            os_version=(10, 0),
            imports={'kernel32.dll': ['ExitProcess']},
        ),
        'virtio_icd.json': b'{"file_format_version":"1.0.0","ICD":{"library_path":".\\\\vulkan_virtio.dll","api_version":"1.4.304"}}\n',
        'viogpu3d.inf': b'[Version]\r\nDriverVer=11/17/2026,100.6.101.58000\r\nCatalogFile=viogpu3d.cat\r\n',
        'viogpu3d.cat': wddm_cat,
    }

    viofs_files: dict[str, bytes] = {
        'viofs.sys': build_synthetic_pe(
            arch='x64',
            subsystem=IMAGE_SUBSYSTEM_NATIVE,
            subsystem_version=(10, 0),
            os_version=(10, 0),
            imports={'ntoskrnl.exe': ['DbgPrint']},
            checksum=0x87654321,
        ),
        'viofs.inf': b'[Version]\r\nDriverVer=03/23/2026,100.103.104.30200\r\nCatalogFile=viofs.cat\r\n',
        'viofs.cat': viofs_cat,
    }

    license_bytes = b'Copyright Red Hat, Inc.\nBSD-3-Clause synthetic test license.\n'
    return wddm_files, viofs_files, license_bytes


def _write_zip(zip_path: Path, entries: dict[str, bytes]) -> Path:
    with zipfile.ZipFile(zip_path, 'w', compression=zipfile.ZIP_DEFLATED) as zf:
        for arcname, content in entries.items():
            zf.writestr(arcname, content)
    return zip_path


def _write_viofs_iso_or_zip(tmp_dir: Path, viofs_files: dict[str, bytes], license_bytes: bytes) -> Path:
    """Create a real ISO via hdiutil makehybrid on macOS (or ZIP fallback elsewhere)."""
    if sys.platform == 'darwin' and shutil.which('hdiutil') and shutil.which('bsdtar'):
        iso_src = tmp_dir / 'iso_src'
        sub = iso_src / 'viofs/w11/amd64'
        sub.mkdir(parents=True, exist_ok=True)
        for fname, content in viofs_files.items():
            (sub / fname).write_bytes(content)
        (iso_src / 'virtio-win_license.txt').write_bytes(license_bytes)
        iso_path = tmp_dir / 'virtio-win-synthetic.iso'
        subprocess.run(
            ['hdiutil', 'makehybrid', '-iso', '-joliet', '-o', str(iso_path), str(iso_src)],
            check=True,
            capture_output=True,
        )
        return iso_path

    entries = {f'viofs/w11/amd64/{k}': v for k, v in viofs_files.items()}
    entries['virtio-win_license.txt'] = license_bytes
    return _write_zip(tmp_dir / 'virtio-win-synthetic.zip', entries)


def _write_manifest(
    manifest_path: Path,
    *,
    wddm_files: dict[str, bytes],
    viofs_files: dict[str, bytes],
    wddm_archive_sha256: str,
    viofs_archive_sha256: str = '',
    wddm_version: str = '100.6.101.58000',
    viofs_version: str = '100.103.104.30200',
    wddm_zip_subpath: str = '',
) -> Path:
    doc = {
        'viogpu3d_signed_x64': {
            'url': 'https://example.invalid/viogpu3d-x64-signed.zip',
            'version': wddm_version,
            'archive_sha256': wddm_archive_sha256,
            'files': {k: _sha256_bytes(v) for k, v in wddm_files.items()},
        },
        'viofs_signed_x64': {
            'url': 'https://example.invalid/virtio-win-0.1.302.iso',
            'iso_subpath': 'viofs/w11/amd64',
            'version': viofs_version,
            'files': {k: _sha256_bytes(v) for k, v in viofs_files.items()},
        },
    }
    if wddm_zip_subpath:
        doc['viogpu3d_signed_x64']['zip_subpath'] = wddm_zip_subpath
    if viofs_archive_sha256:
        doc['viofs_signed_x64']['archive_sha256'] = viofs_archive_sha256
    manifest_path.write_text(json.dumps(doc, indent=2), encoding='utf-8')
    return manifest_path


class FetchSignedDriversTests(unittest.TestCase):
    def setUp(self) -> None:
        self.td = Path(tempfile.mkdtemp(prefix='vag-test-fetch-signed-'))
        self.addCleanup(shutil.rmtree, self.td, True)
        self.wddm_files, self.viofs_files, self.license_bytes = _build_synthetic_signed_packages(self.td)
        self.wddm_zip = _write_zip(
            self.td / 'viogpu3d-x64-signed.zip',
            {f'viogpu3d-x64-signed/{k}': v for k, v in self.wddm_files.items()},
        )
        self.viofs_archive = _write_viofs_iso_or_zip(self.td, self.viofs_files, self.license_bytes)
        self.wddm_archive_sha = FETCH_MOD.sha256_file(self.wddm_zip)
        self.viofs_archive_sha = FETCH_MOD.sha256_file(self.viofs_archive)
        self.manifest = _write_manifest(
            self.td / 'upstream-sources.json',
            wddm_files=self.wddm_files,
            viofs_files=self.viofs_files,
            wddm_archive_sha256=self.wddm_archive_sha,
            viofs_archive_sha256=self.viofs_archive_sha,
        )
        self.out_dir = self.td / 'out'

    def _seed_unrelated_sibling(self) -> Path:
        sibling = self.out_dir / 'agent/vag-agent.exe'
        sibling.parent.mkdir(parents=True, exist_ok=True)
        sibling.write_bytes(b'sentinel-agent-binary')
        return sibling

    def test_positive_staging_from_local_archives_and_verify_only(self) -> None:
        sibling = self._seed_unrelated_sibling()
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(self.manifest),
                '--out-dir', str(self.out_dir),
                '--viogpu3d-archive', str(self.wddm_zip),
                '--viofs-archive', str(self.viofs_archive),
            ])
            self.assertEqual(rc, 0)

            # Verify staged files, license, and untouched sibling.
            for fname, content in self.wddm_files.items():
                self.assertEqual((self.out_dir / 'wddm-signed-x64' / fname).read_bytes(), content)
            for fname, content in self.viofs_files.items():
                self.assertEqual((self.out_dir / 'viofs-signed-x64' / fname).read_bytes(), content)
            self.assertEqual((self.out_dir / 'virtio-win_license.txt').read_bytes(), self.license_bytes)
            self.assertEqual(sibling.read_bytes(), b'sentinel-agent-binary')

            # Non-mutating --verify-only must succeed on the staged directory.
            rc_verify = FETCH_MOD.main([
                '--upstream-sources', str(self.manifest),
                '--out-dir', str(self.out_dir),
                '--verify-only',
            ])
            self.assertEqual(rc_verify, 0)

    def test_archive_sha256_mismatch_fails_closed_and_preserves_existing_dir(self) -> None:
        existing_file = self.out_dir / 'wddm-signed-x64/viogpu3d.sys'
        existing_file.parent.mkdir(parents=True, exist_ok=True)
        existing_file.write_bytes(b'previous-good-bytes')

        bad_manifest = _write_manifest(
            self.td / 'bad-archive-sha.json',
            wddm_files=self.wddm_files,
            viofs_files=self.viofs_files,
            wddm_archive_sha256='0' * 64,
        )
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(bad_manifest),
                '--out-dir', str(self.out_dir),
                '--viogpu3d-archive', str(self.wddm_zip),
                '--viofs-archive', str(self.viofs_archive),
            ])
        self.assertEqual(rc, 1)
        self.assertEqual(existing_file.read_bytes(), b'previous-good-bytes')

    def test_per_file_sha256_mismatch_fails_closed(self) -> None:
        tampered_wddm = dict(self.wddm_files)
        tampered_wddm['virtio_icd.json'] = b'{"tampered":true}\n'
        tampered_zip = _write_zip(self.td / 'tampered.zip', tampered_wddm)
        # Archive SHA matches the tampered zip, but per-file hash still expects original bytes.
        manifest = _write_manifest(
            self.td / 'file-mismatch.json',
            wddm_files=self.wddm_files,
            viofs_files=self.viofs_files,
            wddm_archive_sha256=FETCH_MOD.sha256_file(tampered_zip),
        )
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(manifest),
                '--out-dir', str(self.out_dir),
                '--viogpu3d-archive', str(tampered_zip),
                '--viofs-archive', str(self.viofs_archive),
            ])
        self.assertEqual(rc, 1)
        self.assertFalse((self.out_dir / 'wddm-signed-x64').exists())
        self.assertFalse((self.out_dir / 'viofs-signed-x64').exists())

    def test_missing_pinned_file_fails_closed(self) -> None:
        incomplete = dict(self.wddm_files)
        del incomplete['vulkan_virtio.dll']
        incomplete_zip = _write_zip(self.td / 'incomplete.zip', incomplete)
        manifest = _write_manifest(
            self.td / 'missing-file.json',
            wddm_files=self.wddm_files,
            viofs_files=self.viofs_files,
            wddm_archive_sha256=FETCH_MOD.sha256_file(incomplete_zip),
        )
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(manifest),
                '--out-dir', str(self.out_dir),
                '--viogpu3d-archive', str(incomplete_zip),
                '--viofs-archive', str(self.viofs_archive),
            ])
        self.assertEqual(rc, 1)
        self.assertFalse((self.out_dir / 'wddm-signed-x64').exists())

    def test_unpinned_extra_file_fails_closed(self) -> None:
        extra = dict(self.wddm_files)
        extra['unexpected.dll'] = b'extra-unpinned-file'
        extra_zip = _write_zip(self.td / 'extra.zip', extra)
        manifest = _write_manifest(
            self.td / 'extra-file.json',
            wddm_files=self.wddm_files,
            viofs_files=self.viofs_files,
            wddm_archive_sha256=FETCH_MOD.sha256_file(extra_zip),
        )
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(manifest),
                '--out-dir', str(self.out_dir),
                '--viogpu3d-archive', str(extra_zip),
                '--viofs-archive', str(self.viofs_archive),
            ])
        self.assertEqual(rc, 1)
        self.assertFalse((self.out_dir / 'wddm-signed-x64').exists())

    def test_spoofed_non_microsoft_catalog_fails_real_whcp_validation(self) -> None:
        # NO mock on validate_microsoft_whcp_catalog_file: the real OpenSSL-signed
        # self-signed synthetic catalog MUST be rejected cryptographically!
        rc = FETCH_MOD.main([
            '--upstream-sources', str(self.manifest),
            '--out-dir', str(self.out_dir),
            '--viogpu3d-archive', str(self.wddm_zip),
            '--viofs-archive', str(self.viofs_archive),
        ])
        self.assertEqual(rc, 1)
        self.assertFalse((self.out_dir / 'wddm-signed-x64').exists())
        self.assertFalse((self.out_dir / 'viofs-signed-x64').exists())

    def test_inf_driver_ver_mismatch_fails_closed(self) -> None:
        manifest = _write_manifest(
            self.td / 'bad-ver.json',
            wddm_files=self.wddm_files,
            viofs_files=self.viofs_files,
            wddm_archive_sha256=self.wddm_archive_sha,
            wddm_version='100.6.101.99999',
        )
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(manifest),
                '--out-dir', str(self.out_dir),
                '--viogpu3d-archive', str(self.wddm_zip),
                '--viofs-archive', str(self.viofs_archive),
            ])
        self.assertEqual(rc, 1)

    def test_zip_path_traversal_rejected(self) -> None:
        evil_zip = _write_zip(self.td / 'evil.zip', {'../escape.txt': b'pwn'})
        with self.assertRaisesRegex(ValueError, 'traversal'):
            FETCH_MOD.extract_zip_package(evil_zip, self.td / 'extract_out')
        abs_zip = _write_zip(self.td / 'abs.zip', {'/etc/passwd': b'pwn'})
        with self.assertRaisesRegex(ValueError, 'absolute'):
            FETCH_MOD.extract_zip_package(abs_zip, self.td / 'extract_abs')

    def test_nested_multi_segment_zip_and_subpath_guards(self) -> None:
        """Real upstream viogpu3d-x64-signed.zip wraps all 9 files under drivers/viogpu3d/."""
        nested_zip = _write_zip(
            self.td / 'nested-real-layout.zip',
            {f'drivers/viogpu3d/{k}': v for k, v in self.wddm_files.items()},
        )
        nested_sha = FETCH_MOD.sha256_file(nested_zip)

        # 1. Explicit zip_subpath='drivers/viogpu3d' (matching upstream-sources.json) succeeds.
        manifest_sub = _write_manifest(
            self.td / 'manifest-zip-subpath.json',
            wddm_files=self.wddm_files,
            viofs_files=self.viofs_files,
            wddm_archive_sha256=nested_sha,
            viofs_archive_sha256=self.viofs_archive_sha,
            wddm_zip_subpath='drivers/viogpu3d',
        )
        out_sub = self.td / 'out_subpath'
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(manifest_sub),
                '--out-dir', str(out_sub),
                '--viogpu3d-archive', str(nested_zip),
                '--viofs-archive', str(self.viofs_archive),
            ])
        self.assertEqual(rc, 0)
        for fname, content in self.wddm_files.items():
            self.assertEqual((out_sub / 'wddm-signed-x64' / fname).read_bytes(), content)

        # 2. Without zip_subpath, single-leaf multi-segment prefix still strips cleanly.
        manifest_auto = _write_manifest(
            self.td / 'manifest-zip-auto.json',
            wddm_files=self.wddm_files,
            viofs_files=self.viofs_files,
            wddm_archive_sha256=nested_sha,
            viofs_archive_sha256=self.viofs_archive_sha,
        )
        out_auto = self.td / 'out_auto'
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(manifest_auto),
                '--out-dir', str(out_auto),
                '--viogpu3d-archive', str(nested_zip),
                '--viofs-archive', str(self.viofs_archive),
            ])
        self.assertEqual(rc, 0)

        # 3. Mixed / extra nested subdirectories MUST still fail closed!
        mixed_entries = {f'drivers/viogpu3d/{k}': v for k, v in self.wddm_files.items()}
        mixed_entries['drivers/viogpu3d/extra/sneaky.dll'] = b'unexpected'
        mixed_zip = _write_zip(self.td / 'mixed-nested.zip', mixed_entries)
        with self.assertRaisesRegex(ValueError, 'Unexpected nested path'):
            FETCH_MOD.extract_zip_package(mixed_zip, self.td / 'extract_mixed_no_sub')
        with self.assertRaisesRegex(ValueError, 'Unexpected nested path inside subpath'):
            FETCH_MOD.extract_zip_package(
                mixed_zip, self.td / 'extract_mixed_with_sub', subpath='drivers/viogpu3d'
            )

        # 4. Sibling subtree without zip_subpath MUST fail closed!
        sibling_entries = {f'drivers/viogpu3d/{k}': v for k, v in self.wddm_files.items()}
        sibling_entries['drivers/other/extra.dll'] = b'unexpected'
        sibling_zip = _write_zip(self.td / 'sibling-tree.zip', sibling_entries)
        with self.assertRaisesRegex(ValueError, 'Unexpected nested path'):
            FETCH_MOD.extract_zip_package(sibling_zip, self.td / 'extract_sibling')

        # 5. Missing zip_subpath MUST fail closed!
        with self.assertRaisesRegex(FileNotFoundError, 'not found in ZIP archive'):
            FETCH_MOD.extract_zip_package(
                nested_zip, self.td / 'extract_missing_sub', subpath='drivers/nonexistent'
            )

    def test_iso_hardlink_dedup_unpinned_siblings_and_symlink_rejection(self) -> None:
        """Real Fedora virtio-win ISOs have ISO9660 hard-linked extents + unpinned PDB/EXE files."""
        # 1. Real ISO with unpinned sibling files (viofs.pdb, virtiofs.exe, virtiofs.pdb)
        #    matching Fedora virtio-win-0.1.302.iso viofs/w11/amd64/ layout.
        viofs_with_extras = dict(self.viofs_files)
        viofs_with_extras['viofs.pdb'] = b'synthetic-viofs-pdb'
        viofs_with_extras['virtiofs.exe'] = b'synthetic-upstream-virtiofs-exe'
        viofs_with_extras['virtiofs.pdb'] = b'synthetic-virtiofs-pdb'
        iso_with_extras = _write_viofs_iso_or_zip(self.td / 'extras_iso', viofs_with_extras, self.license_bytes)
        manifest_extras = _write_manifest(
            self.td / 'manifest-iso-extras.json',
            wddm_files=self.wddm_files,
            viofs_files=self.viofs_files,
            wddm_archive_sha256=self.wddm_archive_sha,
            viofs_archive_sha256=FETCH_MOD.sha256_file(iso_with_extras),
        )
        out_extras = self.td / 'out_iso_extras'
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(manifest_extras),
                '--out-dir', str(out_extras),
                '--viogpu3d-archive', str(self.wddm_zip),
                '--viofs-archive', str(iso_with_extras),
            ])
        self.assertEqual(rc, 0)
        staged_names = sorted(p.name for p in (out_extras / 'viofs-signed-x64').iterdir())
        self.assertEqual(staged_names, sorted(self.viofs_files.keys()))
        self.assertEqual((out_extras / 'virtio-win_license.txt').read_bytes(), self.license_bytes)

        # Adding an unpinned file to staged viofs-signed-x64/ MUST still fail --verify-only.
        (out_extras / 'viofs-signed-x64/viofs.pdb').write_bytes(b'sneaky')
        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ):
            rc_tampered = FETCH_MOD.main([
                '--upstream-sources', str(manifest_extras),
                '--out-dir', str(out_extras),
                '--verify-only',
            ])
        self.assertEqual(rc_tampered, 1)

        # 2. Real bsdtar archive with hard-link deduplication
        #    (viofs/w11/amd64/* -> viofs/2k25/amd64/*) + unpinned siblings + symlink rejection.
        if shutil.which('bsdtar'):
            hl_archive = self.td / 'virtio-win-hardlinks.tar'
            with tarfile.open(hl_archive, 'w') as tf:
                lic_info = tarfile.TarInfo('virtio-win_license.txt')
                lic_info.size = len(self.license_bytes)
                lic_info.mode = 0o444
                tf.addfile(lic_info, io.BytesIO(self.license_bytes))
                for fname, content in viofs_with_extras.items():
                    base_info = tarfile.TarInfo(f'viofs/2k25/amd64/{fname}')
                    base_info.size = len(content)
                    base_info.mode = 0o555
                    tf.addfile(base_info, io.BytesIO(content))
                    link_info = tarfile.TarInfo(f'viofs/w11/amd64/{fname}')
                    link_info.type = tarfile.LNKTYPE
                    link_info.linkname = f'viofs/2k25/amd64/{fname}'
                    link_info.mode = 0o555
                    tf.addfile(link_info)

            hl_dest = self.td / 'hl_extracted'
            hl_lic = self.td / 'hl_license.txt'
            got_lic = FETCH_MOD._extract_iso_with_bsdtar(
                hl_archive,
                hl_dest,
                'viofs/w11/amd64',
                hl_lic,
                only_files=set(self.viofs_files.keys()),
            )
            self.assertEqual(got_lic, hl_lic)
            self.assertEqual(hl_lic.read_bytes(), self.license_bytes)
            self.assertEqual(sorted(p.name for p in hl_dest.iterdir()), sorted(self.viofs_files.keys()))
            for fname, content in self.viofs_files.items():
                self.assertEqual((hl_dest / fname).read_bytes(), content)

            # Symlink inside subpath MUST fail closed!
            sym_archive = self.td / 'virtio-win-symlink.tar'
            with tarfile.open(sym_archive, 'w') as tf:
                sym_info = tarfile.TarInfo('viofs/w11/amd64/viofs.sys')
                sym_info.type = tarfile.SYMTYPE
                sym_info.linkname = '/etc/passwd'
                tf.addfile(sym_info)
            with self.assertRaisesRegex(ValueError, 'Refusing symlink'):
                FETCH_MOD._extract_iso_with_bsdtar(
                    sym_archive,
                    self.td / 'sym_extracted',
                    'viofs/w11/amd64',
                    None,
                    only_files=set(self.viofs_files.keys()),
                )

    def test_cache_dir_reuses_valid_archives_and_rejects_corrupted_cache(self) -> None:
        cache_dir = self.td / 'cache'
        cache_dir.mkdir()
        shutil.copy2(self.wddm_zip, cache_dir / 'viogpu3d-x64-signed.zip')
        shutil.copy2(self.viofs_archive, cache_dir / 'virtio-win-0.1.302.iso')

        with mock.patch.object(
            win7_cert_validation, 'validate_microsoft_whcp_catalog_file', side_effect=_fake_whcp_chain
        ), mock.patch.object(
            FETCH_MOD, '_download_file', side_effect=AssertionError('network download should not run on cache hit')
        ):
            rc = FETCH_MOD.main([
                '--upstream-sources', str(self.manifest),
                '--out-dir', str(self.out_dir),
                '--cache-dir', str(cache_dir),
            ])
            self.assertEqual(rc, 0)

            # Corrupt cached archive -> must fail closed rather than silently accepting.
            (cache_dir / 'viogpu3d-x64-signed.zip').write_bytes(b'corrupted-cache')
            rc_bad = FETCH_MOD.main([
                '--upstream-sources', str(self.manifest),
                '--out-dir', str(self.out_dir),
                '--cache-dir', str(cache_dir),
            ])
            self.assertEqual(rc_bad, 1)

    def test_verify_only_live_staged_signed_drivers_when_present(self) -> None:
        live_dir = REPO_ROOT / 'Source/Build/Signed-Drivers'
        if not ((live_dir / 'wddm-signed-x64/viogpu3d.cat').is_file()
                and (live_dir / 'viofs-signed-x64/viofs.cat').is_file()):
            self.skipTest('Local staged Source/Build/Signed-Drivers not present')
        proc = subprocess.run(
            [sys.executable, str(SCRIPTS_DIR / 'fetch-signed-drivers.py'), '--verify-only'],
            capture_output=True,
            text=True,
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stderr + proc.stdout)
        self.assertIn('wddm-signed-x64 v100.6.101.58000', proc.stdout)
        self.assertIn('viofs-signed-x64 v100.103.104.30200', proc.stdout)

        # Also verify under bare macOS system PATH (/usr/bin:/bin -> LibreSSL 3.3.6).
        if sys.platform == 'darwin' and Path('/usr/bin/openssl').is_file():
            bare_env = {'PATH': '/usr/bin:/bin'}
            proc_bare = subprocess.run(
                [sys.executable, str(SCRIPTS_DIR / 'fetch-signed-drivers.py'), '--verify-only'],
                capture_output=True,
                text=True,
                env=bare_env,
            )
            self.assertEqual(proc_bare.returncode, 0, msg=proc_bare.stderr + proc_bare.stdout)
            self.assertIn('wddm-signed-x64 v100.6.101.58000', proc_bare.stdout)
            self.assertIn('viofs-signed-x64 v100.103.104.30200', proc_bare.stdout)


if __name__ == '__main__':
    unittest.main()
