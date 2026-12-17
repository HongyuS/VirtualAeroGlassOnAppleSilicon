#!/usr/bin/env python3
"""Build VirtualAeroGlassTools.iso from pre-signed Win7 WDDM drivers and Guest Agent."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from win7_cert_validation import CertValidationError, ValidatedCertChain, validate_catalog_file
from win7_pe_validation import validate_iso_staging_dir

REQUIRED_DRIVER_FILES = (
    'viogpu3d.sys',
    'neptune_umd.dll',
    'neptune_umd_x86.dll',
    'viogpu3d.inf',
    'viogpu3d.cat',
    'vgpusrv.exe',
    'viogpuap.exe',
)

REQUIRED_DRIVER_FILES_X86 = (
    'viogpu3d.sys',
    'neptune_umd.dll',
    'viogpu3d.inf',
    'viogpu3d.cat',
    'vgpusrv.exe',
    'viogpuap.exe',
)


def find_latest_driver_pkg(win7_drivers_dir: Path, suffix: str = '', required_files=REQUIRED_DRIVER_FILES) -> Path:
    candidates = []
    pattern = re.compile(rf'pkg(\d+){re.escape(suffix)}$')
    for entry in win7_drivers_dir.iterdir():
        if not entry.is_dir():
            continue
        m = pattern.fullmatch(entry.name)
        if m and all((entry / f).is_file() for f in required_files):
            candidates.append((int(m.group(1)), entry))
    if not candidates:
        raise FileNotFoundError(f'No complete signed pkgNNNNN{suffix} directory found under {win7_drivers_dir}')
    candidates.sort(key=lambda item: item[0])
    return candidates[-1][1]


def _write_der_cert_checked(der: bytes, cert_out: Path) -> None:
    if len(der) < 128 or der[0] != 0x30:
        raise RuntimeError(f'Refusing to write malformed DER certificate to {cert_out}')
    cert_out.parent.mkdir(parents=True, exist_ok=True)
    cert_out.write_bytes(der)


def stage_driver_certs_from_cat(
    cat_path: Path,
    cert_dir: Path,
    x86_cat_path: Path | None = None,
) -> ValidatedCertChain:
    """Validate x64 (and optional x86) catalog signatures and stage cert/ per contract.

    Mode 1 (single self-signed end-entity cert):
      cert/WDKTestCert.cer                -> Root & TrustedPublisher
    Mode 2 (multi-cert chain: Root CA [+ Intermediate CA] + Leaf signer):
      cert/root/VAGTestRoot.cer           -> LocalMachine\\Root ONLY
      cert/ca/VAGTestCA_NN.cer (optional) -> LocalMachine\\CA ONLY
      cert/publisher/VAGTestSigner.cer    -> LocalMachine\\TrustedPublisher ONLY
    """
    validated = validate_catalog_file(cat_path)

    if x86_cat_path is not None:
        validated_x86 = validate_catalog_file(x86_cat_path)
        if validated_x86.leaf.sha256_thumbprint != validated.leaf.sha256_thumbprint:
            raise CertValidationError(
                f'x64 and x86 catalogs are signed with different certificates: '
                f'x64={validated.leaf.sha1_thumbprint} ({validated.leaf.subject_summary}) vs '
                f'x86={validated_x86.leaf.sha1_thumbprint} ({validated_x86.leaf.subject_summary})'
            )
        if (
            validated_x86.mode != validated.mode
            or [c.sha256_thumbprint for c in validated_x86.roots]
            != [c.sha256_thumbprint for c in validated.roots]
            or [c.sha256_thumbprint for c in validated_x86.intermediates]
            != [c.sha256_thumbprint for c in validated.intermediates]
        ):
            raise CertValidationError(
                f'x64 and x86 catalogs have inconsistent certificate chains '
                f'(x64 mode={validated.mode}, x86 mode={validated_x86.mode})'
            )

    for warn in validated.warnings:
        print(f'[WARN] {warn}', file=sys.stderr)

    cert_dir.mkdir(parents=True, exist_ok=True)
    if validated.mode == 'self-signed':
        _write_der_cert_checked(validated.leaf.raw_der, cert_dir / 'WDKTestCert.cer')
    elif validated.mode == 'chain':
        if not validated.roots:
            raise CertValidationError('Validated chain mode missing self-signed Root CA')
        for idx, root in enumerate(validated.roots, start=1):
            name = 'VAGTestRoot.cer' if len(validated.roots) == 1 else f'VAGTestRoot_{idx:02d}.cer'
            _write_der_cert_checked(root.raw_der, cert_dir / 'root' / name)
        for idx, inter in enumerate(validated.intermediates, start=1):
            _write_der_cert_checked(inter.raw_der, cert_dir / 'ca' / f'VAGTestCA_{idx:02d}.cer')
        _write_der_cert_checked(validated.leaf.raw_der, cert_dir / 'publisher' / 'VAGTestSigner.cer')
    else:
        raise CertValidationError(f'Unknown validated certificate mode: {validated.mode!r}')

    return validated


def parse_driver_version(inf_path: Path) -> str:
    text = inf_path.read_text(encoding='ascii', errors='replace')
    m = re.search(r'^DriverVer\s*=\s*(.+)$', text, re.MULTILINE)
    return m.group(1).strip() if m else 'unknown'


def detect_default_agent_version(source: Path) -> str:
    agent_cpp = source / 'tools/WinGuestAgent/vag_agent.cpp'
    if agent_cpp.is_file():
        m = re.search(r'kAgentVersion\s*=\s*"([^"]+)"', agent_cpp.read_text(encoding='utf-8', errors='replace'))
        if m:
            return m.group(1).strip()
    return '1.4'


PEM_CERT_RE = re.compile(
    r'-----BEGIN CERTIFICATE-----\s*([A-Za-z0-9+/=\s]+?)\s*-----END CERTIFICATE-----'
)


def stage_root_certs(cert_source: Path, dest_dir: Path) -> int:
    """Stage Root CA certificates (.sst, .cer, .crt, or multi-cert .pem bundle) into dest_dir."""
    dest_dir.mkdir(parents=True, exist_ok=True)
    count = 0
    seen_hashes: set[str] = set()

    def write_der_cert(der: bytes) -> None:
        nonlocal count
        if len(der) < 128 or der[0] != 0x30:
            return
        digest = hashlib.sha256(der).hexdigest()
        if digest in seen_hashes:
            return
        seen_hashes.add(digest)
        count += 1
        out_name = f'root_{count:03d}_{digest[:10]}.cer'
        (dest_dir / out_name).write_bytes(der)

    if cert_source.is_dir():
        for entry in sorted(cert_source.iterdir()):
            if not entry.is_file():
                continue
            low = entry.suffix.lower()
            if low == '.sst':
                shutil.copy2(entry, dest_dir / 'roots.sst')
                count += 1
            elif low in ('.cer', '.crt'):
                shutil.copy2(entry, dest_dir / entry.name)
                count += 1
            elif low == '.pem':
                text = entry.read_text(encoding='ascii', errors='ignore')
                for match in PEM_CERT_RE.finditer(text):
                    try:
                        der = base64.b64decode(match.group(1))
                    except Exception:
                        continue
                    write_der_cert(der)
    elif cert_source.is_file():
        low = cert_source.suffix.lower()
        if low == '.sst':
            shutil.copy2(cert_source, dest_dir / 'roots.sst')
            count += 1
        elif low in ('.cer', '.crt'):
            shutil.copy2(cert_source, dest_dir / cert_source.name)
            count += 1
        else:
            text = cert_source.read_text(encoding='ascii', errors='ignore')
            for match in PEM_CERT_RE.finditer(text):
                try:
                    der = base64.b64decode(match.group(1))
                except Exception:
                    continue
                write_der_cert(der)

    return count


def compute_root_cert_bundle_version(certs_dir: Path) -> str:
    """Compute deterministic 16-char SHA-256 hex digest over all staged Root CA files."""
    if not certs_dir.is_dir():
        return ''
    cert_files = sorted(
        p for p in certs_dir.iterdir()
        if p.is_file() and p.suffix.lower() in ('.sst', '.cer', '.crt')
    )
    if not cert_files:
        return ''
    h = hashlib.sha256()
    for p in cert_files:
        h.update(p.name.encode('utf-8'))
        h.update(b'\0')
        h.update(p.read_bytes())
        h.update(b'\0')
    return h.hexdigest()[:16]


def write_crlf_file(src: Path | None, dst: Path, text: str | None = None) -> None:
    content = src.read_text(encoding='utf-8') if src is not None else (text or '')
    normalized = content.replace('\r\n', '\n').replace('\r', '\n').replace('\n', '\r\n')
    dst.write_bytes(normalized.encode('utf-8'))


def main() -> int:
    source = Path(__file__).resolve().parents[1]
    win7_dir = source / 'Build/Win7-Drivers'
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--drivers', type=Path, help='Path to signed pkgNNNNN x64 driver directory')
    parser.add_argument('--drivers-x86', type=Path, help='Path to signed pkgNNNNN-x86 x86 driver directory')
    parser.add_argument('--agent', type=Path, default=win7_dir / 'agent/vag-agent.exe',
                        help='Path to x64 vag-agent.exe')
    parser.add_argument('--agent-x86', type=Path, default=win7_dir / 'agent/vag-agent-x86.exe',
                        help='Path to x86 vag-agent-x86.exe')
    parser.add_argument('--setup', type=Path, default=None,
                        help='Path to Setup.exe GUI installer (defaults to Source/Build/Win7-Drivers/agent/Setup.exe if present)')
    parser.add_argument('--agent-version', default=detect_default_agent_version(source),
                        help='Agent semantic version recorded in VERSION.txt')
    parser.add_argument('--version-json-out', type=Path,
                        help='Optional path to write GuestToolsVersion.json metadata alongside the ISO')
    parser.add_argument('--root-certs', type=Path,
                        help='Optional Root CA source (.pem bundle, .sst store, or directory of .cer/.crt/.sst files); defaults to /etc/ssl/cert.pem if present')
    parser.add_argument('--no-root-certs', action='store_true',
                        help='Skip bundling Root CA certificates into certs/')
    parser.add_argument('--output', type=Path, default=win7_dir / 'VirtualAeroGlassTools.iso',
                        help='Output ISO path')
    args = parser.parse_args()

    driver_dir = (args.drivers.resolve() if args.drivers else find_latest_driver_pkg(win7_dir, '', REQUIRED_DRIVER_FILES))
    for name in REQUIRED_DRIVER_FILES:
        p = driver_dir / name
        if not p.is_file():
            raise FileNotFoundError(f'Missing required x64 driver file: {p}')

    driver_dir_x86 = None
    if args.drivers_x86:
        driver_dir_x86 = args.drivers_x86.resolve()
        for name in REQUIRED_DRIVER_FILES_X86:
            p = driver_dir_x86 / name
            if not p.is_file():
                raise FileNotFoundError(f'Missing required x86 driver file: {p}')
    else:
        try:
            driver_dir_x86 = find_latest_driver_pkg(win7_dir, '-x86', REQUIRED_DRIVER_FILES_X86)
        except FileNotFoundError:
            driver_dir_x86 = None

    agent_exe = args.agent.resolve()
    if not agent_exe.is_file():
        raise FileNotFoundError(f'Missing Windows x64 Guest Agent executable: {agent_exe}')

    agent_exe_x86 = args.agent_x86.resolve() if args.agent_x86 else None
    if agent_exe_x86 is not None and not agent_exe_x86.is_file():
        agent_exe_x86 = None

    setup_exe: Path | None = None
    if args.setup is not None:
        setup_exe = args.setup.resolve()
        if not setup_exe.is_file():
            raise FileNotFoundError(f'Missing Windows Guest Tools Setup executable: {setup_exe}')
    else:
        default_setup = (win7_dir / 'agent/Setup.exe').resolve()
        if default_setup.is_file():
            setup_exe = default_setup

    tools_src = source / 'tools/WinGuestTools'
    install_bat = tools_src / 'InstallTools.bat'
    tls_fix_bat = tools_src / 'InstallTLSFix.bat'
    autorun_inf = tools_src / 'autorun.inf'
    readme_txt = tools_src / 'README.txt'
    if not install_bat.is_file() or not readme_txt.is_file():
        raise FileNotFoundError(f'Missing installer scripts in {tools_src}')

    root_cert_source: Path | None = None
    if not args.no_root_certs:
        if args.root_certs:
            root_cert_source = args.root_certs.resolve()
            if not root_cert_source.exists():
                raise FileNotFoundError(f'Root CA source not found: {root_cert_source}')
        elif (tools_src / 'certs').is_dir() and any((tools_src / 'certs').iterdir()):
            root_cert_source = tools_src / 'certs'
        elif Path('/etc/ssl/cert.pem').is_file():
            root_cert_source = Path('/etc/ssl/cert.pem')

    output_iso = args.output.resolve()
    output_iso.parent.mkdir(parents=True, exist_ok=True)

    root_cert_count = 0
    root_cert_bundle_version = ''
    with tempfile.TemporaryDirectory(prefix='vag-tools-iso-') as tmp:
        stage = Path(tmp) / 'VAG_TOOLS'
        (stage / 'drivers/viogpu3d').mkdir(parents=True)
        if driver_dir_x86 is not None:
            (stage / 'drivers/viogpu3d-x86').mkdir(parents=True)
        (stage / 'agent').mkdir(parents=True)
        (stage / 'cert').mkdir(parents=True)
        (stage / 'tools').mkdir(parents=True)

        for name in REQUIRED_DRIVER_FILES:
            shutil.copy2(driver_dir / name, stage / 'drivers/viogpu3d' / name)

        if driver_dir_x86 is not None:
            for name in REQUIRED_DRIVER_FILES_X86:
                shutil.copy2(driver_dir_x86 / name, stage / 'drivers/viogpu3d-x86' / name)

        shutil.copy2(agent_exe, stage / 'agent/vag-agent.exe')
        if agent_exe_x86 is not None:
            shutil.copy2(agent_exe_x86, stage / 'agent/vag-agent-x86.exe')

        if setup_exe is not None:
            shutil.copy2(setup_exe, stage / 'Setup.exe')
            if autorun_inf.is_file():
                write_crlf_file(autorun_inf, stage / 'autorun.inf')

        write_crlf_file(install_bat, stage / 'tools/InstallTools.bat')
        if tls_fix_bat.is_file():
            write_crlf_file(tls_fix_bat, stage / 'tools/InstallTLSFix.bat')
        write_crlf_file(readme_txt, stage / 'README.txt')

        x86_cat = (driver_dir_x86 / 'viogpu3d.cat') if driver_dir_x86 is not None else None
        cert_info = stage_driver_certs_from_cat(
            driver_dir / 'viogpu3d.cat',
            stage / 'cert',
            x86_cat_path=x86_cat,
        )

        # Fail closed on any Win8+ / dynamic CRT / wrong-arch / missing-export PE staged for Win7 SP1.
        pe_results = validate_iso_staging_dir(stage)
        for pe_info in pe_results:
            rel_pe = Path(pe_info['path']).relative_to(stage).as_posix()
            for warn in pe_info.get('warnings', ()):
                print(f'[WARN] {rel_pe}: {warn}', file=sys.stderr)

        if root_cert_source is not None:
            root_cert_count = stage_root_certs(root_cert_source, stage / 'certs')
            if root_cert_count > 0:
                root_cert_bundle_version = compute_root_cert_bundle_version(stage / 'certs')
                if root_cert_bundle_version:
                    write_crlf_file(None, stage / 'certs/BUNDLE_VERSION.txt', root_cert_bundle_version + '\n')

        driver_ver = parse_driver_version(driver_dir / 'viogpu3d.inf')
        driver_dotted = driver_ver.split(',', 1)[1].strip() if ',' in driver_ver else driver_ver
        version_lines = [
            'Product=Virtual Aero Glass Guest Tools',
            f'DriverPackage={driver_dir.name}',
            f'DriverVer={driver_ver}',
            f'DriverCertMode={cert_info.mode}',
            f'DriverCertThumbprint={cert_info.leaf.sha1_thumbprint}',
            'Agent=vag-agent.exe',
            f'AgentVersion={args.agent_version}',
        ]
        if setup_exe is not None:
            version_lines.append('Setup=Setup.exe')
        version_lines.append('Installer=tools/InstallTools.bat')
        if tls_fix_bat.is_file():
            version_lines.append('TLSFix=tools/InstallTLSFix.bat')
        if root_cert_count > 0:
            version_lines.append(f'RootCertCount={root_cert_count}')
        if root_cert_bundle_version:
            version_lines.append(f'RootCertBundleVersion={root_cert_bundle_version}')
        if driver_dir_x86 is not None:
            driver_ver_x86 = parse_driver_version(driver_dir_x86 / 'viogpu3d.inf')
            version_lines.extend([
                f'DriverPackageX86={driver_dir_x86.name}',
                f'DriverVerX86={driver_ver_x86}',
            ])
        if agent_exe_x86 is not None:
            version_lines.append('AgentX86=vag-agent-x86.exe')
        write_crlf_file(None, stage / 'VERSION.txt', '\n'.join(version_lines) + '\n')

        lines = []
        for path in sorted(stage.rglob('*')):
            if path.is_file():
                rel = path.relative_to(stage).as_posix()
                digest = hashlib.sha256(path.read_bytes()).hexdigest()
                lines.append(f'{digest}  {rel}')
        write_crlf_file(None, stage / 'SHA256SUMS.txt', '\n'.join(lines) + '\n')

        tmp_iso = Path(tmp) / 'VirtualAeroGlassTools.iso'
        subprocess.run(
            ['hdiutil', 'makehybrid', '-iso', '-joliet', '-default-volume-name', 'VAG_TOOLS',
             '-o', str(tmp_iso), str(stage)],
            check=True,
        )
        shutil.move(str(tmp_iso), str(output_iso))

    if args.version_json_out:
        meta = {
            'product': 'Virtual Aero Glass Guest Tools',
            'driver_package': driver_dir.name,
            'driver_ver': driver_ver,
            'driver_version': driver_dotted,
            'driver_cert_mode': cert_info.mode,
            'driver_cert_thumbprint': cert_info.leaf.sha1_thumbprint,
            'agent_version': args.agent_version,
            'root_cert_count': root_cert_count,
            'root_cert_bundle_version': root_cert_bundle_version,
        }
        vjson = args.version_json_out.resolve()
        vjson.parent.mkdir(parents=True, exist_ok=True)
        vjson.write_text(json.dumps(meta, indent=2) + '\n', encoding='utf-8')

    print(
        f'Built Guest Tools ISO ({driver_dir.name}, setup={"yes" if setup_exe else "no"}, '
        f'driver_cert={cert_info.mode}:{cert_info.leaf.sha1_thumbprint[:12]}, '
        f'certs={root_cert_count}, bundle={root_cert_bundle_version or "none"}): '
        f'{output_iso} ({output_iso.stat().st_size} bytes)'
    )
    return 0


if __name__ == '__main__':
    sys.exit(main())
