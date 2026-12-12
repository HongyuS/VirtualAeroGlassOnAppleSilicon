#!/usr/bin/env python3
"""Build VirtualAeroGlassTools.iso from pre-signed Win7 WDDM drivers and Guest Agent."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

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


def extract_cert_from_cat(cat_path: Path, cert_out: Path) -> None:
    pkcs7 = subprocess.run(
        ['openssl', 'pkcs7', '-inform', 'DER', '-in', str(cat_path), '-print_certs'],
        capture_output=True,
        check=True,
    )
    subprocess.run(
        ['openssl', 'x509', '-outform', 'DER', '-out', str(cert_out)],
        input=pkcs7.stdout,
        check=True,
    )
    if not cert_out.is_file() or cert_out.stat().st_size < 128:
        raise RuntimeError(f'Failed to extract valid X.509 certificate from {cat_path}')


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
    return '1.1'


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
    parser.add_argument('--agent-version', default=detect_default_agent_version(source),
                        help='Agent semantic version recorded in VERSION.txt')
    parser.add_argument('--version-json-out', type=Path,
                        help='Optional path to write GuestToolsVersion.json metadata alongside the ISO')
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

    tools_src = source / 'tools/WinGuestTools'
    install_bat = tools_src / 'InstallTools.bat'
    readme_txt = tools_src / 'README.txt'
    if not install_bat.is_file() or not readme_txt.is_file():
        raise FileNotFoundError(f'Missing installer scripts in {tools_src}')

    output_iso = args.output.resolve()
    output_iso.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix='vag-tools-iso-') as tmp:
        stage = Path(tmp) / 'VAG_TOOLS'
        (stage / 'drivers/viogpu3d').mkdir(parents=True)
        if driver_dir_x86 is not None:
            (stage / 'drivers/viogpu3d-x86').mkdir(parents=True)
        (stage / 'agent').mkdir(parents=True)
        (stage / 'cert').mkdir(parents=True)

        for name in REQUIRED_DRIVER_FILES:
            shutil.copy2(driver_dir / name, stage / 'drivers/viogpu3d' / name)

        if driver_dir_x86 is not None:
            for name in REQUIRED_DRIVER_FILES_X86:
                shutil.copy2(driver_dir_x86 / name, stage / 'drivers/viogpu3d-x86' / name)

        shutil.copy2(agent_exe, stage / 'agent/vag-agent.exe')
        if agent_exe_x86 is not None:
            shutil.copy2(agent_exe_x86, stage / 'agent/vag-agent-x86.exe')
        write_crlf_file(install_bat, stage / 'InstallTools.bat')
        write_crlf_file(readme_txt, stage / 'README.txt')

        extract_cert_from_cat(driver_dir / 'viogpu3d.cat', stage / 'cert/WDKTestCert.cer')

        driver_ver = parse_driver_version(driver_dir / 'viogpu3d.inf')
        driver_dotted = driver_ver.split(',', 1)[1].strip() if ',' in driver_ver else driver_ver
        version_lines = [
            'Product=Virtual Aero Glass Guest Tools',
            f'DriverPackage={driver_dir.name}',
            f'DriverVer={driver_ver}',
            'Agent=vag-agent.exe',
            f'AgentVersion={args.agent_version}',
        ]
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
            'agent_version': args.agent_version,
        }
        vjson = args.version_json_out.resolve()
        vjson.parent.mkdir(parents=True, exist_ok=True)
        vjson.write_text(json.dumps(meta, indent=2) + '\n', encoding='utf-8')

    print(f'Built Guest Tools ISO ({driver_dir.name}): {output_iso} ({output_iso.stat().st_size} bytes)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
