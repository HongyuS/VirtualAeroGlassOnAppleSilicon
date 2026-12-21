# Building Virtual Aero Glass from Source

This guide covers building the complete **Virtual Aero Glass** stack from source:

1. **Multi-OS Windows Guest Drivers & Guest Agent** (Win7 x64/x86 WDDM 1.1, Win8/8.1 x64/x86 WDDM 1.2/1.3, Win10/11 x64/x86 WDDM 2.x, WinXP x86 XDDM 2D `vagvbe.sys`, plus `vag-agent.exe`, `vag-agent-x86.exe`, and `Setup.exe`) on Windows.
2. **macOS Host Runtime** (`ANGLE`, `libepoxy`, `DXMT`, `d3dmetal-native`, `virglrenderer`, `HybridHypervisor`, `QEMU`, verified `OVMF` firmware) on Apple silicon.
3. **Self-Contained `Virtual Aero Glass.app` + `VirtualAeroGlass.dmg` / `.zip` + `VirtualAeroGlassTools.iso`** release bundle.

> [!NOTE]
> Running `Source/Build.command` or `xcodebuild` alone only builds the Cocoa app wrapper (`Virtual Aero Glass.app`). Hardware-accelerated Windows graphics require both the host GPU runtime (`virglrenderer` + `DXMT` + `ANGLE` + `QEMU`) and the signed multi-OS guest drivers packaged into `VirtualAeroGlassTools.iso`.

---

## 1. Upstream Sources & Canonical Patches

All external GPU and Windows driver components are pinned to exact commits and canonical patches in [`Source/vendor/upstream-sources.json`](../Source/vendor/upstream-sources.json):

| Component | Upstream Repository | Pinned Commit | Branch / Tag | License | Canonical Patch |
|---|---|---|---|---|---|
| **ANGLE** | [utmapp/WebKit](https://github.com/utmapp/WebKit) (`Source/ThirdParty/ANGLE`) | [6a7f464047e](https://github.com/utmapp/WebKit/commit/6a7f464047e2f6f2b65fe315aaad5d1ff3229cb7) | `main` | BSD-3-Clause | — |
| **libepoxy** | [utmapp/libepoxy](https://github.com/utmapp/libepoxy) | [15d904dcb1d](https://github.com/utmapp/libepoxy/commit/15d904dcb1d5a8d626ffe11e8f3339499d6f7b09) | `macos-venus` | MIT | — |
| **DXMT** | [HongyuS/dxmt](https://github.com/HongyuS/dxmt) *(fork of [3Shain/dxmt](https://github.com/3Shain/dxmt) + [utmapp/dxmt](https://github.com/utmapp/dxmt))* | [85bcfb70d23](https://github.com/HongyuS/dxmt/commit/85bcfb70d231c88a43f1cef3aa57166fc7488188) | [neptune](https://github.com/HongyuS/dxmt/tree/neptune) | LGPL-2.1-or-later | — *(maintained in LGPL fork)* |
| **d3dmetal-native** | [utmapp/d3dmetal-native](https://github.com/utmapp/d3dmetal-native) | [af1ee171071](https://github.com/utmapp/d3dmetal-native/commit/af1ee1710711fadff41dead87960d0f1336c1047) | `main` | MIT | [`d3dmetal-native-arm64-d3dm4.patch`](../Source/vendor/patches/d3dmetal-native-arm64-d3dm4.patch) |
| **virglrenderer** | [utmapp/virglrenderer](https://github.com/utmapp/virglrenderer) | [dd0652b13e5](https://github.com/utmapp/virglrenderer/commit/dd0652b13e589c4c124ea79123a3adcd85173f4f) | `macos-next` | MIT | [`virglrenderer-metal-shared-shm.patch`](../Source/vendor/patches/virglrenderer-metal-shared-shm.patch) |
| **WDDM KMD** | [utmapp/viogpu-wddm](https://github.com/utmapp/viogpu-wddm) | [d25bb08c4a9](https://github.com/utmapp/viogpu-wddm/commit/d25bb08c4a9cfb034f4db9ea9e2982a8be02e86b) | `neptune` | BSD-3-Clause | [`viogpu-wddm-win7-wddm11.patch`](../Source/vendor/patches/viogpu-wddm-win7-wddm11.patch) |
| **Triton / Neptune UMD** | [utmapp/mesa](https://github.com/utmapp/mesa) | [68b837cda82](https://github.com/utmapp/mesa/commit/68b837cda82b83e4778f60dc40b471b0545ea9c3) | `neptune` | MIT | [`mesa-triton-win7-ddi.patch`](../Source/vendor/patches/mesa-triton-win7-ddi.patch) |
| **Zydis** | [zyantific/zydis](https://github.com/zyantific/zydis) | [a2278f1d254](https://github.com/zyantific/zydis/commit/a2278f1d254e492f6a6b39f6cb5d1f5d515659dc) | `v4.1.1` | MIT | — |
| **libtpms** | [stefanberger/libtpms](https://github.com/stefanberger/libtpms) | [e09759c53e2](https://github.com/stefanberger/libtpms/commit/e09759c53e2184f5a4865f21aa03ef7036e29bbb) | `v0.10.3` | BSD-2-Clause | — *(statically linked into out-of-process `swtpm`)* |
| **swtpm** | [stefanberger/swtpm](https://github.com/stefanberger/swtpm) | [32b5a057599](https://github.com/stefanberger/swtpm/commit/32b5a0575991a73398de9749d63cafd847008af2) | `v0.10.2` | BSD-3-Clause | — *(bundled out-of-process as `libexec/swtpm`)* |
| **Wine DX Tests *(optional)*** | [wine-mirror/wine](https://github.com/wine-mirror/wine) | [db11d0fe6a1](https://github.com/wine-mirror/wine/commit/db11d0fe6a169c457e23d007e20404643d067aa8) | [wine-11.0](https://github.com/wine-mirror/wine/tree/wine-11.0) | LGPL-2.1-or-later | Fetched on demand by `build-wine-dx-tests.py` (never committed or bundled) |

---

## 2. Step 1 — Build the Multi-OS Windows Drivers & Guest Agent (Windows)

### Prerequisites (Windows x64 or Windows ARM64)
- **Visual Studio 2022** with *Desktop development with C++* (x64 & x86 MSVC build tools)
- **Windows Driver Kit (WDK)** `10.0.26100` (providing `d3d10umddi.h`, `d3dkmthk.h`, `Inf2Cat.exe`, `signtool.exe`)
- **Python 3.12+** with Meson, Ninja, Mako, and PyYAML:
  ```powershell
  python -m pip install meson ninja mako pyyaml
  ```
- **Git for Windows**

### Build Command
From an x64 or ARM64 PowerShell prompt at the repository root:

```powershell
.\Source\scripts\build-win7-drivers.ps1 -Minor 58200 -BuildProbe
```

What this script does automatically:
1. Clones `viogpu-wddm` and `mesa` at their pinned commits and applies the canonical patches.
2. Resolves or automatically downloads and SHA-256 verifies MIT **[YY-Thunks `v1.2.3`](https://github.com/Chuyu-Team/YY-Thunks)** (pass `-YyThunksDir <dir>` or set `YY_THUNKS_DIR` to reuse a pre-cached directory, as CI does with `windows-2022-yy-thunks-v1.2.3`).
3. Compiles **both x64 and x86 (Win32)** `viogpu3d.sys` (WDDM 1.1/1.2/1.3/2.x KMD), `viogpuap.exe`, `vgpusrv.exe`, and Windows XP x86 `vagvbe.sys` (XDDM 2D) via MSBuild (for 32-bit KMD linkage on WDK 26100+, the script automatically resolves or extracts WDK `10.0.22621.0` `km\x86` libraries side-by-side, or accepts `-Wdk22621KmX86`).
4. Compiles x64 `neptune_umd.dll` and x86 `neptune_umd_x86.dll` via Meson + Ninja with static CRT (`-Db_vscrt=mt`), Windows 7 target (`-Dmin-windows-version=7`, disabling Mesa's Windows 8+ `synchronization.lib` / `api-ms-win-core-synch-l1-2-0.dll` futex imports), and WDK headers, and validates every PE binary via [`win7_pe_validation.py`](../Source/scripts/win7_pe_validation.py) against stock Windows 7 SP1 import/export/architecture rules.
5. Compiles `vag-agent.exe` (x64, subsystem `5.02`), `vag-agent-x86.exe` (x86, subsystem `5.01`), `Setup.exe` (x86, subsystem `5.01`), and optional `d3dprobe.exe` / `d3dprobe_x86.exe` (when `-BuildProbe` is passed) with static `/MT` + YY-Thunks XP thunking, validating every binary against both Windows 7 SP1 (`win7_pe_validation.py`) and Windows XP SP3 import gates.
6. Stages and signs **all 7 driver tracks** with the exact same validated certificate (`Win7DriverSigning.ps1`) and writes a deterministic **`build-manifest.json`** (schema v1) consumed by `build-win7-guest-tools-iso.py`:
   - `pkg58200/` & `pkg58200-x86/` — Windows 7 SP1 x64 / x86 (WDDM 1.1, `Inf2Cat /os:7_X64` / `7_X86`, `/fd sha1`)
   - `pkg58200-win8/` & `pkg58200-win8-x86/` — Windows 8.0 / 8.1 x64 / x86 (WDDM 1.2/1.3)
   - `pkg58200-modern/` & `pkg58200-modern-x86/` — Windows 10 / 11 x64 / x86 (WDDM 2.x)
   - `xp-x86/` — Windows XP SP3 x86 (XDDM 2D `vagvbe.sys` + `viogpu_xp.inf` + optional `viogpu_xp.cat`)

Optional signing and caching parameters:
- `-PfxPath C:\path\to\cert.pfx -PfxPassword "..."`: sign with a persistent test-signing `.pfx` (fails closed if invalid or malformed; see [CI-SIGNING.md](./CI-SIGNING.md)).
- `-CertThumbprint <SHA1>`: sign with a validated certificate already in `Cert:\CurrentUser\My`.
- `-YyThunksDir <dir>`: path to cache or reuse `YY-Thunks v1.2.3` (`objs\x86|x64\YY_Thunks_for_WinXP.obj`).
- If signing flags are omitted, the script uses an existing valid `WDKTestCert` in `Cert:\CurrentUser\My` or creates a compliant local `CN=Virtual Aero Glass Test Signing` self-signed end-entity code-signing certificate (`CA:FALSE`, `DigitalSignature`, `Code Signing`, `SHA1`).

Output artifacts (under `Source/Build/Win7-Drivers/` by default, or `-OutDir`):
- Manifest: `build-manifest.json`
- Driver tracks: `pkg58200/`, `pkg58200-x86/`, `pkg58200-win8/`, `pkg58200-win8-x86/`, `pkg58200-modern/`, `pkg58200-modern-x86/`, `xp-x86/`
- Guest tools: `agent/vag-agent.exe`, `agent/vag-agent-x86.exe`, `agent/Setup.exe`
- Diagnostic probes (with `-BuildProbe`): `probe/d3dprobe.exe`, `probe/d3dprobe_x86.exe`

---

## 3. Step 2 — Build the macOS Host Runtime & App (Apple Silicon)

### Prerequisites (macOS on Apple Silicon)
- **macOS 26 Tahoe** or **macOS 27 Golden Gate** with **Xcode 26** or **Xcode 27** (command line tools & macOS SDK; macOS 27 is the primary verified development host and is required for optional Apple D3DMetal 4.0 beta 4+, while built-in DXMT Neptune supports macOS 26+)
- **Homebrew** packages:
  ```bash
  brew install meson ninja pkg-config llvm@15 zstd pixman glib libslirp sdl2 libusb autoconf automake libtool openssl@3 json-glib libtasn1 python@3.13
  ```

### 3.1 Build Host GPU Runtime, HybridHypervisor & QEMU
Run [`Source/scripts/build-host-runtime.py`](../Source/scripts/build-host-runtime.py) from the repository root:

```bash
python3 Source/scripts/build-host-runtime.py
```

This fetches and patches `ANGLE`, `libepoxy`, **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt)), `d3dmetal-native` (MIT bridge shim), `virglrenderer`, and out-of-process vTPM 2.0 (`libtpms` + `swtpm`), builds `Source/HybridHypervisor`, and configures + builds `qemu-system-x86_64` (with `--enable-tpm`) and `qemu-img` in `Source/Build/QEMU-arm64/`.

You can also rebuild a single component via `--component`:
```bash
python3 Source/scripts/build-host-runtime.py --component dxmt --skip-fetch
python3 Source/scripts/build-host-runtime.py --component d3dmetal --skip-fetch
python3 Source/scripts/build-host-runtime.py --component vtpm --skip-fetch
python3 Source/scripts/build-host-runtime.py --component qemu --skip-fetch
```

### 3.2 Build `VirtualAeroGlassTools.iso`
Copy the Windows build output directory (`build-manifest.json`, all `pkg*` & `xp-x86` driver directories, and `agent/`) into `Source/Build/Win7-Drivers/` (if built on a separate Windows machine), then run [`Source/scripts/build-win7-guest-tools-iso.py`](../Source/scripts/build-win7-guest-tools-iso.py) with `--build-manifest` (identical to CI):

```bash
python3 Source/scripts/build-win7-guest-tools-iso.py \
  --build-manifest Source/Build/Win7-Drivers/build-manifest.json \
  --version-json-out Source/Build/Win7-Drivers/VirtualAeroGlassTools.version.json \
  --output Source/Build/Win7-Drivers/VirtualAeroGlassTools.iso
```

*(Explicit `--drivers` / `--drivers-x86` / `--drivers-win8-*` / `--drivers-modern-*` / `--drivers-xp-x86` flags are also supported when overriding individual tracks.)*

The script automatically validates the X.509 certificate chain embedded across all staged `.cat` files via [`win7_cert_validation.py`](../Source/scripts/win7_cert_validation.py) (failing closed on malformed `CA:TRUE` leaf certs or signer mismatch across tracks), validates every staged Windows PE binary (`.dll`, `.exe`, `.sys`) against Windows 7 SP1 import/export/architecture rules via [`win7_pe_validation.py`](../Source/scripts/win7_pe_validation.py) (failing closed on any `api-ms-win-*` / dynamic CRT / Win8+ imports before generating the ISO), stages the public driver certificate(s) (`cert/WDKTestCert.cer` for self-signed certs, or `cert/root/` + `cert/publisher/` for multi-cert chains), bundles `Setup.exe`, `InstallTools.bat`, `InstallTLSFix.bat`, and trusted Root CA certificates (`certs/root_*.cer`, sourced from `--root-certs` or macOS `/etc/ssl/cert.pem`, or omitted with `--no-root-certs`), and writes `GuestToolsVersion.json` metadata when `--version-json-out` is passed.

### 3.3 Build & Package `Virtual Aero Glass.app`
```bash
python3 Source/scripts/build-app --fresh-release \
  --guest-tools-iso Source/Build/Win7-Drivers/VirtualAeroGlassTools.iso \
  --tools-version-json Source/Build/Win7-Drivers/VirtualAeroGlassTools.version.json
```

This produces `Virtual Aero Glass.app`, `VirtualAeroGlass.zip`, `VirtualAeroGlass.dmg` (via [`build-dmg.py`](../Source/scripts/build-dmg.py), or skip with `--skip-dmg`), `release-manifest.json`, and `SHA256SUMS`. Pass `--marketing-version`, `--build-number`, and `--release-tag` to inject release version metadata, `--build-manifest` to rebuild `VirtualAeroGlassTools.iso` from a Windows manifest inline, and `--update-signing-key` / `--update-public-key-spki` to sign update manifests (see [CI-SIGNING.md](./CI-SIGNING.md)).

Or build an unsigned/ad-hoc `.app` directly into `Source/Build/Products/Virtual Aero Glass.app`:
```bash
python3 Source/scripts/build-app --configuration Release \
  --guest-tools-iso Source/Build/Win7-Drivers/VirtualAeroGlassTools.iso
```

`package-vag-runtime.py` relocates all Homebrew/local dylibs into `Contents/Resources/Runtime/lib/`, bundles only open-source runtime libraries (`libdxmt-native.dylib`, MIT `libd3dmetal-native.dylib`, `libvirglrenderer.1.dylib`, ANGLE, libepoxy), verifies bundled UEFI `OVMF_CODE.fd` + `OVMF_VARS.fd` against `BuildReceipt.plist` SHA-256 checksums (fail-closed), enforces a hard portability & compliance check rejecting any external `/opt/homebrew` / `/Users/` references or proprietary Apple `D3DMetal.framework` binaries, signs nested helpers and binaries inside-out (with `com.apple.security.hypervisor` + `com.apple.security.cs.allow-jit` entitlements on `qemu-system-x86_64`), and runs a clean-environment smoke check.

### 3.4 Run Automated Host Tests (CI Parity)
After building the host runtime, run the same Python unit suites and HybridHypervisor C regression tests executed by GitHub Actions:

```bash
python3 -m unittest -v \
  Source/tests/test_win_guest_tools_installer.py \
  Source/tests/test_win7_driver_signing.py \
  Source/tests/test_win7_pe_imports.py \
  Source/tests/test_windows_profiles.py \
  Source/tests/test_vag_vm_create.py \
  Source/tests/test_vag_ctl.py
```

---

## 4. Troubleshooting Notes

- **Missing UCRT on Windows 7 SP1**: Stock Windows 7 lacks Windows 10 Universal CRT (`api-ms-win-crt-*.dll`). Every Windows guest binary (`neptune_umd.dll`, `neptune_umd_x86.dll`, `vag-agent.exe`, `vag-agent-x86.exe`, `Setup.exe`, `d3dprobe.exe`) **must** be linked with `/MT` (`-Db_vscrt=mt` in Meson).
- **Missing `WakeByAddressAll` / `api-ms-win-core-synch-l1-2-0.dll` on Windows 7 SP1**: Upstream Mesa defaults `min-windows-version` to `8`, which links `synchronization.lib` (`WaitOnAddress` / `WakeByAddressSingle` / `WakeByAddressAll`, Windows 8+). Any Meson configuration for Windows 7 SP1 **must** pass `-Dmin-windows-version=7` (enforced by `build-win7-drivers.ps1` and guarded fail-closed by `win7_pe_validation.py` in `build-win7-drivers.ps1`, `pack-driver.ps1`, and `build-win7-guest-tools-iso.py`).
- **`Inf2Cat` date rejection**: `Inf2Cat.exe` fails if `DriverVer` in `viogpu3d.inf` is ahead of the build host's UTC clock. `build-win7-drivers.ps1` and `pack-driver.ps1` default to the current UTC date.
- **Ad-hoc signed `.app` Gatekeeper prompt**: Builds signed with `--signing-identity -` (without a Developer ID certificate) may trigger macOS quarantine warnings when downloaded. Clear quarantine attributes once with:
  ```bash
  xattr -cr "/Applications/Virtual Aero Glass.app"
  ```
- **Automated CI builds**: See [CI-SIGNING.md](./CI-SIGNING.md) and [`.github/workflows/build-release.yml`](../.github/workflows/build-release.yml) for GitHub Actions build and signing configuration.
