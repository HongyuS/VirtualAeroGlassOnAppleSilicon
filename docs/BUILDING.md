# Building Virtual Aero Glass from Source

This guide covers building the complete **Virtual Aero Glass** stack from source:

1. **Multi-OS Windows Guest Drivers & Guest Agent** (Microsoft WHCP-signed Windows 11 x64 `viogpu3d.sys` & WHQL-signed `viofs.sys` for Secure Boot mode without Test Mode; plus custom-built Vista SP2 x64/x86 WDDM 1.0, Win7 SP1 x64/x86 WDDM 1.1, Win8/8.1 x64/x86 WDDM 1.2/1.3, Win10/11 x64/x86 WDDM 2.2, WinXP SP3 x86 unified XPDM 2D/3D Neptune driver built with WDK 7.1, VirtIO-FS `viofs.sys` + `virtiofs.exe` + official WinFsp v2.2 MSI, Mesa Venus Vulkan 1.4 ICD, Khronos `vulkan-1.dll`, Gallium WGL tiered OpenGL ICD, plus `vag-agent.exe`, `vag-agent-x86.exe`, and `Setup.exe`).
2. **macOS Host Runtime** (`ANGLE`, `libepoxy`, `DXMT Neptune`, `d3dmetal-native`, `KosmicKrisp`, `virglrenderer` with Neptune + Venus, `libtpms` + `swtpm` vTPM 2.0, `Zydis`, `HybridHypervisor`, `QEMU`, verified `OVMF` firmware) on Apple silicon.
3. **Self-Contained `Virtual Aero Glass.app` + `VirtualAeroGlass.dmg` / `.zip` + `VirtualAeroGlassTools.iso`** release bundle.

> [!NOTE]
> Running `Source/Build.command` or `xcodebuild` alone only builds the Cocoa app wrapper (`Virtual Aero Glass.app`). Hardware-accelerated Windows graphics, Vulkan 1.4, OpenGL, vTPM 2.0, and VirtIO-FS require both the host runtime (`virglrenderer` + `DXMT` + `KosmicKrisp` + `ANGLE` + `swtpm` + `QEMU`) and the signed multi-OS guest drivers packaged into `VirtualAeroGlassTools.iso`.

---

## 1. Upstream Sources & Canonical Patches

All external GPU, vTPM, Vulkan, VirtIO-FS, and Windows driver components are pinned to exact commits, checksums, and canonical patches in [`Source/vendor/upstream-sources.json`](../Source/vendor/upstream-sources.json):

| Component | Upstream Repository | Pinned Commit / Version | Branch / Tag | License | Canonical Patch / Notes |
|---|---|---|---|---|---|
| **ANGLE** | [utmapp/WebKit](https://github.com/utmapp/WebKit) (`Source/ThirdParty/ANGLE`) | [ed78ab6e1a3](https://github.com/utmapp/WebKit/commit/ed78ab6e1a37f4f11583a0bd038f22ec91f3ff10) | `main` | BSD-3-Clause | [`webkit-angle-dylib-loader.patch`](../Source/vendor/patches/webkit-angle-dylib-loader.patch) |
| **libepoxy** | [utmapp/libepoxy](https://github.com/utmapp/libepoxy) | [15d904dcb1d](https://github.com/utmapp/libepoxy/commit/15d904dcb1d5a8d626ffe11e8f3339499d6f7b09) | `macos-venus` | MIT | — |
| **DXMT Neptune** | [HongyuS/dxmt](https://github.com/HongyuS/dxmt) *(fork of [3Shain/dxmt](https://github.com/3Shain/dxmt) + [utmapp/dxmt](https://github.com/utmapp/dxmt))* | [2c2ebf19cd0](https://github.com/HongyuS/dxmt/commit/2c2ebf19cd02d405d7bd72c88c76216425544155) | [neptune](https://github.com/HongyuS/dxmt/tree/neptune) | LGPL-2.1-or-later | — *(maintained in LGPL fork)* |
| **d3dmetal-native** | [utmapp/d3dmetal-native](https://github.com/utmapp/d3dmetal-native) | [f799d73b73c](https://github.com/utmapp/d3dmetal-native/commit/f799d73b73c3617b0dc400c06a8aafb325d351c8) | `main` | MIT | [`d3dmetal-native-arm64-d3dm4.patch`](../Source/vendor/patches/d3dmetal-native-arm64-d3dm4.patch) |
| **virglrenderer** | [utmapp/virglrenderer](https://github.com/utmapp/virglrenderer) | [dd0652b13e5](https://github.com/utmapp/virglrenderer/commit/dd0652b13e589c4c124ea79123a3adcd85173f4f) | `macos-next` | MIT | [`virglrenderer-metal-shared-shm.patch`](../Source/vendor/patches/virglrenderer-metal-shared-shm.patch) |
| **KosmicKrisp** | [LunarG/KosmicKrisp](https://github.com/LunarG/KosmicKrisp) *(LunarG Vulkan SDK `1.4.370.0`)* | [adad2398e99](https://github.com/LunarG/KosmicKrisp/commit/adad2398e9916187715a8e79e698ad8d1da69eb6) | SDK `1.4.370.0` | MIT | Bundled `libvulkan_kosmickrisp.dylib` (SHA-256 verified) + [`Mesa-LICENSE.txt`](../Source/vendor/licenses/Mesa-LICENSE.txt) |
| **WDDM KMD (Custom)** | [utmapp/viogpu-wddm](https://github.com/utmapp/viogpu-wddm) | [d25bb08c4a9](https://github.com/utmapp/viogpu-wddm/commit/d25bb08c4a9cfb034f4db9ea9e2982a8be02e86b) | `neptune` | BSD-2-Clause | [`viogpu-wddm-win7-wddm11.patch`](../Source/vendor/patches/viogpu-wddm-win7-wddm11.patch) |
| **WDDM KMD/UMD (WHCP Signed, Win11 x64)** | [utmapp/viogpu-wddm](https://github.com/utmapp/viogpu-wddm/releases/tag/v0.6) *(Turing Software, LLC / UTM)* | `100.6.101.58000` | `v0.6` | BSD-2-Clause / MIT | Unmodified Microsoft WHCP-signed `viogpu3d-x64-signed.zip` (archive + per-file SHA-256 & `--whcp` catalog verified via `fetch-signed-drivers.py`) |
| **Mesa (Triton / Venus / Gallium WGL)** | [utmapp/mesa](https://github.com/utmapp/mesa) | [68b837cda82](https://github.com/utmapp/mesa/commit/68b837cda82b83e4778f60dc40b471b0545ea9c3) | `neptune` | MIT | [`mesa-triton-win7-ddi.patch`](../Source/vendor/patches/mesa-triton-win7-ddi.patch) |
| **Vulkan-Headers** | [KhronosGroup/Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | [ca4ece43971](https://github.com/KhronosGroup/Vulkan-Headers/commit/ca4ece43971296ea761ab4d80425b2bdc142db71) | `vulkan-sdk-1.4.370.0` | Apache-2.0 | — |
| **Vulkan-Loader** | [KhronosGroup/Vulkan-Loader](https://github.com/KhronosGroup/Vulkan-Loader) | [664d675319b](https://github.com/KhronosGroup/Vulkan-Loader/commit/664d675319b3b59671709f9af46563ac65a51e6b) | `vulkan-sdk-1.4.370.0` | Apache-2.0 | Built into guest `vulkan-1.dll` (x64 & x86) |
| **virtio-win (`viofs`, Custom)** | [virtio-win/kvm-guest-drivers-windows](https://github.com/virtio-win/kvm-guest-drivers-windows) | [df5e16eb708](https://github.com/virtio-win/kvm-guest-drivers-windows/commit/df5e16eb708f1424824d147de2f79a59490abaeb) | `master` | BSD-3-Clause | [`kvm-guest-drivers-viofs-win7.patch`](../Source/vendor/patches/kvm-guest-drivers-viofs-win7.patch) |
| **virtio-win (`viofs`, WHQL Signed, Win11 x64)** | [Fedora `virtio-win 0.1.302-1`](https://fedorapeople.org/groups/virt/virtio-win/direct-downloads/archive-virtio/virtio-win-0.1.302-1/) *(Red Hat, Inc.)* | `100.103.104.30200` | `0.1.302-1` | BSD-3-Clause | Unmodified Microsoft WHQL-signed `viofs/w11/amd64` (per-file SHA-256 & `--whcp` catalog verified via `fetch-signed-drivers.py`) |
| **WinFsp** | [winfsp/winfsp](https://github.com/winfsp/winfsp) | `v2.2.26323` | `v2.2` | GPL-3.0 + FLOSS Exception | Official signed `winfsp-2.2.26323.msi` (SHA-256 verified) |
| **Zydis** | [zyantific/zydis](https://github.com/zyantific/zydis) | [a2278f1d254](https://github.com/zyantific/zydis/commit/a2278f1d254e492f6a6b39f6cb5d1f5d515659dc) | `v4.1.1` | MIT | — |
| **libtpms** | [stefanberger/libtpms](https://github.com/stefanberger/libtpms) | [e09759c53e2](https://github.com/stefanberger/libtpms/commit/e09759c53e2184f5a4865f21aa03ef7036e29bbb) | `v0.10.3` | BSD-3-Clause | Statically linked into out-of-process `swtpm` |
| **swtpm** | [stefanberger/swtpm](https://github.com/stefanberger/swtpm) | [32b5a057599](https://github.com/stefanberger/swtpm/commit/32b5a0575991a73398de9749d63cafd847008af2) | `v0.10.2` | BSD-3-Clause | Bundled out-of-process as `libexec/swtpm` |
| **Wine DX Tests *(optional)*** | [wine-mirror/wine](https://github.com/wine-mirror/wine) | [db11d0fe6a1](https://github.com/wine-mirror/wine/commit/db11d0fe6a169c457e23d007e20404643d067aa8) | [wine-11.0](https://github.com/wine-mirror/wine/tree/wine-11.0) | LGPL-2.1-or-later | Fetched on demand by `build-wine-dx-tests.py` (never committed or bundled) |

---

## 2. Step 1 — Build the Multi-OS Windows Drivers & Guest Agent (Windows)

### Prerequisites (Windows x64 or Windows ARM64)
- **Visual Studio 2022** with *Desktop development with C++* (x64 & x86 MSVC build tools + CMake tools for building Khronos `Vulkan-Loader`)
- **Windows Driver Kit (WDK)** `10.0.26100` (providing `d3d10umddi.h`, `d3dkmthk.h`, `Inf2Cat.exe`, `signtool.exe`, and Microsoft-signed Windows SDK `dxil.dll` for Windows 10/11 `OpenGLOn12`)
- **Windows Driver Kit (WDK) 7.1.0 (`7600.16385.1`)** for building the unified Windows XP SP3 x86 XPDM 2D/3D driver package (`Source/scripts/ensure-wdk71.ps1 -InstallDir C:\wdk-7.1` provisions a self-contained x86+amd64 WDK 7.1 tree from Microsoft's official ISO with SHA-256 verification and the `.NET 4.x` `Inf2Cat.exe.config` shim)
- **WinFlexBison** (`win_flex` and `win_bison` on `PATH`, required by Meson for Mesa's GLSL lexer/parser when building OpenGL):
  ```powershell
  choco install -y winflexbison3
  ```
- **Python 3.12+** with Meson, Ninja, Mako, and PyYAML:
  ```powershell
  python -m pip install meson ninja mako pyyaml
  ```
- **Git for Windows**

### Build Command & Driver Versioning (`custom_driver_minor`)
Custom WDDM and VirtIO-FS Windows driver minor versions (`vista`, `win7`, `win8`, `modern`, and `viofs`) are governed by a single top-level integer **`"custom_driver_minor"`** in [`Source/vendor/upstream-sources.json`](../Source/vendor/upstream-sources.json) (currently `58235`, valid range `58235..65535`); the Windows XP SP3 x86 XPDM driver package tracks its own semantic version (`0.6.0.x`) in `Source/drivers/xp-neptune/xpnpt.inf` and `Source/drivers/xp-vbe/vagxp-version.rc`. Local builds, PR CI, and release CI all read `"custom_driver_minor"` automatically:
- Bump `"custom_driver_minor"` by `+1` **only** when Windows WDDM or VirtIO-FS driver sources or patches change.
- Never decrease `"custom_driver_minor"` below a previously published release (otherwise Windows `pnputil` skips upgrades on existing VMs).

From an x64 or ARM64 PowerShell prompt at the repository root (after provisioning WDK 7.1 via `Source\scripts\ensure-wdk71.ps1 -InstallDir C:\wdk-7.1`):

```powershell
.\Source\scripts\build-win7-drivers.ps1 -Wdk7Path C:\wdk-7.1 -BuildProbe
```

When `-Minor` is omitted, `build-win7-drivers.ps1` reads `"custom_driver_minor"` from `Source/vendor/upstream-sources.json` automatically (pass `-Minor <N>` only to test a higher local version).

What this script does automatically:
1. Clones `viogpu-wddm`, `mesa`, `kvm-guest-drivers-windows`, `Vulkan-Headers`, and `Vulkan-Loader` at their pinned commits and applies the canonical patches.
2. Resolves or automatically downloads and SHA-256 verifies:
   - MIT **[YY-Thunks `v1.2.3`](https://github.com/Chuyu-Team/YY-Thunks)** (pass `-YyThunksDir <dir>` or set `YY_THUNKS_DIR` to reuse a cached directory).
   - Official signed **[WinFsp `v2.2.26323`](https://github.com/winfsp/winfsp)** MSI (pass `-WinFspCacheDir <dir>` or set `WINFSP_CACHE_DIR` to reuse a cached directory), extracting its SDK headers/libs to link `virtiofs.exe` / `virtiofs-x86.exe`.
3. Compiles **both x64 and x86 (Win32)** `viogpu3d.sys` (Vista WDDM 1.0, Win7 WDDM 1.1, Win8/8.1 WDDM 1.2/1.3, Win10/11 WDDM 2.2), `viogpuap.exe`, `vgpusrv.exe`, and `viofs.sys` + `virtiofs.exe` / `virtiofs-x86.exe` via MSBuild, plus the unified Windows XP SP3 x86 XPDM 2D/3D driver package (`vagvbe.sys`, `vagdisp.dll`, `xpnpt.sys`, `vaggl.dll`, `vagd3d9.dll`, `vagxpdisplay.exe`, and `app-local/*.dll`) via WDK 7.1 (`-Wdk7Path` / `WDK7_PATH`). For 32-bit KMD and KMDF 1.9 linkage on WDK 26100+, the script resolves or extracts WDK `10.0.22621.0` `km\x86` and KMDF 1.9 libraries side-by-side (or accepts `-Wdk22621KmX86` / `-Wdk22621Kmdf19`).
4. Compiles x64 and x86 Mesa user-mode drivers (`neptune_umd.dll`, `vulkan_virtio.dll`, and `libgallium_wgl.dll` with `d3d12,zink,softpipe`) via Meson + Ninja with static CRT (`-Db_vscrt=mt`), Windows 7 target (`-Dmin-windows-version=7`), and WDK headers, plus official Khronos `vulkan-1.dll` (x64 & x86) via CMake, validating every PE binary via [`win7_pe_validation.py`](../Source/scripts/win7_pe_validation.py) against stock Windows 7 SP1 import/export/architecture rules.
5. Compiles `vag-agent.exe` (x64, subsystem `5.02`), `vag-agent-x86.exe` (x86, subsystem `5.01`), `Setup.exe` (x86, subsystem `5.01`), and optional `d3dprobe.exe` / `d3dprobe_x86.exe` (when `-BuildProbe` is passed) with static `/MT` + YY-Thunks XP/Vista thunking, validating every binary against Windows 7 SP1 and Windows XP SP3 import gates.
6. Stages and signs **all 9 graphics driver tracks and 4 VirtIO-FS driver tracks** with the exact same validated certificate (`Win7DriverSigning.ps1`), preserves Microsoft's original Authenticode signature on SDK `dxil.dll` for Windows 10/11 packages, and writes a deterministic **`build-manifest.json`** (schema v1) consumed by `build-win7-guest-tools-iso.py`:
   - `pkg<MINOR>-vista/` & `pkg<MINOR>-vista-x86/` — Windows Vista SP2 x64 / x86 (WDDM 1.0)
   - `pkg<MINOR>/` & `pkg<MINOR>-x86/` — Windows 7 SP1 x64 / x86 (WDDM 1.1 + Venus Vulkan + Gallium WGL)
   - `pkg<MINOR>-win8/` & `pkg<MINOR>-win8-x86/` — Windows 8.0 / 8.1 x64 / x86 (WDDM 1.2/1.3 + Venus Vulkan + Gallium WGL)
   - `pkg<MINOR>-modern/` & `pkg<MINOR>-modern-x86/` — Windows 10 / 11 x64 / x86 (WDDM 2.2 + Venus Vulkan + Gallium WGL + SDK `dxil.dll`)
   - `xp-x86/` — Windows XP SP3 x86 unified XPDM 2D/3D package (`xpnpt.inf`, SHA-1 signed `xpnpt.cat`, `vagvbe.sys`, `vagdisp.dll`, `xpnpt.sys`, `vaggl.dll`, `vagd3d9.dll`, `vagxpdisplay.exe`, and `app-local/{d3d9,d3d8,ddraw,opengl32}.dll`)
   - `viofs-win7-x64/`, `viofs-win7-x86/`, `viofs-modern-x64/`, `viofs-modern-x86/` + `virtiofs/` + `redist/winfsp-2.2.26323.msi`

Optional signing and caching parameters:
- `-PfxPath C:\path\to\cert.pfx -PfxPassword "..."`: sign with a persistent test-signing `.pfx` (fails closed if invalid or malformed; see [CI-SIGNING.md](./CI-SIGNING.md)).
- `-CertThumbprint <SHA1>`: sign with a validated certificate already in `Cert:\CurrentUser\My`.
- `-Wdk7Path <dir>`: path to a space-free WDK 7.1.0 directory (defaults to `WDK7_PATH` or `C:\WinDDK\7600.16385.1`; provision with `Source\scripts\ensure-wdk71.ps1`).
- `-YyThunksDir <dir>` / `-WinFspCacheDir <dir>`: reuse pre-cached `YY-Thunks v1.2.3` and `winfsp-2.2.26323.msi`.
- If signing flags are omitted, the script uses an existing valid `WDKTestCert` in `Cert:\CurrentUser\My` or creates a compliant local `CN=Virtual Aero Glass Test Signing` self-signed end-entity code-signing certificate (`CA:FALSE`, `DigitalSignature`, `Code Signing`, `SHA1`).

Output artifacts (under `Source/Build/Win7-Drivers/` by default, or `-OutDir`):
- Manifest: `build-manifest.json`
- Graphics driver tracks: `pkg<MINOR>-vista{,-x86}/`, `pkg<MINOR>{,-x86}/`, `pkg<MINOR>-win8{,-x86}/`, `pkg<MINOR>-modern{,-x86}/`, `xp-x86/`
- VirtIO-FS & Vulkan loader: `viofs-{win7,modern}-{x64,x86}/`, `virtiofs/virtiofs{,-x86}.exe`, `redist/winfsp-2.2.26323.msi`, `vulkan-loader/{x64,x86}/vulkan-1.dll`
- Guest tools & probes: `agent/vag-agent{,-x86}.exe`, `agent/Setup.exe`, and (with `-BuildProbe`) `probe/d3dprobe{,_x86}.exe`

---

## 3. Step 2 — Build the macOS Host Runtime & App (Apple Silicon)

### Prerequisites (macOS on Apple Silicon)
- **macOS 26 Tahoe** or **macOS 27 Golden Gate** with **Xcode 26** or **Xcode 27** (`MACOSX_DEPLOYMENT_TARGET = 26.0`; macOS 27 is required for optional Apple D3DMetal 4.0 beta 4+, while built-in DXMT Neptune and KosmicKrisp Vulkan 1.4 support macOS 26+)
- **Homebrew** packages:
  ```bash
  brew install meson ninja pkg-config llvm@15 zstd pixman glib libslirp sdl2 libusb autoconf automake libtool openssl@3 json-glib libtasn1 python@3.13
  ```
- **LunarG Vulkan SDK `1.4.370.0`** (`com.lunarg.vulkan.core`, providing `libvulkan_kosmickrisp.dylib` for host Venus Vulkan 1.4 without MoltenVK):
  Install via the official LunarG macOS installer into `~/VulkanSDK/1.4.370.0` (or export `VULKAN_SDK=/path/to/sdk` or pass `--vulkan-sdk` to `build-host-runtime.py`). Headless CLI install example matching CI:
  ```bash
  curl -fsSL https://sdk.lunarg.com/sdk/download/1.4.370.0/mac/vulkansdk-macos-1.4.370.0.zip -o /tmp/vulkansdk.zip
  unzip -q /tmp/vulkansdk.zip -d /tmp/vulkansdk-unpacked
  INSTALLER="$(find /tmp/vulkansdk-unpacked -maxdepth 4 -type f -path '*.app/Contents/MacOS/vulkansdk-*' | head -n 1)"
  "$INSTALLER" --root "$HOME/VulkanSDK/1.4.370.0" --accept-licenses --default-answer --confirm-command install com.lunarg.vulkan.core
  ```

### 3.1 Build Host GPU Runtime, vTPM, HybridHypervisor & QEMU
Run [`Source/scripts/build-host-runtime.py`](../Source/scripts/build-host-runtime.py) from the repository root:

```bash
python3 Source/scripts/build-host-runtime.py
```

This fetches and patches `ANGLE`, `libepoxy`, **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt)), `d3dmetal-native` (MIT bridge shim), `virglrenderer` (with both Neptune and Venus enabled), stages SHA-256-verified `libvulkan_kosmickrisp.dylib`, builds out-of-process vTPM 2.0 (`libtpms` + `swtpm`), builds `Source/HybridHypervisor` (with vendored `Zydis v4.1.1`), and configures + builds `qemu-system-x86_64` (with `--enable-tpm` and in-process `virtio-fs-pci`) and `qemu-img` in `Source/Build/QEMU-arm64/`.

You can also rebuild a single component via `--component`:
```bash
python3 Source/scripts/build-host-runtime.py --component dxmt --skip-fetch
python3 Source/scripts/build-host-runtime.py --component d3dmetal --skip-fetch
python3 Source/scripts/build-host-runtime.py --component kosmickrisp --skip-fetch
python3 Source/scripts/build-host-runtime.py --component virglrenderer --skip-fetch
python3 Source/scripts/build-host-runtime.py --component vtpm --skip-fetch
python3 Source/scripts/build-host-runtime.py --component qemu --skip-fetch
```

### 3.2 Fetch & Verify Microsoft-Signed (WHCP) Windows 11 Drivers
Before building a dual-track `VirtualAeroGlassTools.iso` that supports UEFI Secure Boot and Test-Mode-free Windows 11 64-bit (`build 22000+`), run [`Source/scripts/fetch-signed-drivers.py`](../Source/scripts/fetch-signed-drivers.py) to fetch, verify, and atomically stage the pinned WHCP packages from [`Source/vendor/upstream-sources.json`](../Source/vendor/upstream-sources.json):

```bash
python3 Source/scripts/fetch-signed-drivers.py \
  --out-dir Source/Build/Signed-Drivers \
  --cache-dir Source/Build/Signed-Drivers-Cache
```

What this script verifies fail-closed before staging `wddm-signed-x64/`, `viofs-signed-x64/`, and `virtio-win_license.txt`:
1. Downloads the pinned `viogpu3d-x64-signed.zip` (`100.6.101.58000`) and `virtio-win-0.1.302.iso` (`100.103.104.30200`) archives (or accepts local files via `--viogpu3d-archive` and `--viofs-archive` for offline builds).
2. Verifies the pinned `archive_sha256` (when present) and **every individual file's SHA-256** against `Source/vendor/upstream-sources.json`.
3. Runs `win7_cert_validation.py --whcp` against both `viogpu3d.cat` and `viofs.cat` (confirming authentic Microsoft WHCP catalog chains) and `win7_pe_validation.py` against all extracted binaries.
4. Atomically stages the verified directories into `--out-dir`. You can re-verify an already-staged directory offline anytime with:
   ```bash
   python3 Source/scripts/fetch-signed-drivers.py --out-dir Source/Build/Signed-Drivers --verify-only
   ```

### 3.3 Build Dual-Track `VirtualAeroGlassTools.iso`
Copy the Windows build output directory (`build-manifest.json`, all `pkg*`, `xp-x86`, `viofs-*`, `virtiofs`, `redist`, `vulkan-loader`, and `agent/` directories) into `Source/Build/Win7-Drivers/` (if built on a separate Windows machine), then run [`Source/scripts/build-win7-guest-tools-iso.py`](../Source/scripts/build-win7-guest-tools-iso.py) with `--build-manifest` and the verified WHCP directories:

```bash
python3 Source/scripts/build-win7-guest-tools-iso.py \
  --build-manifest Source/Build/Win7-Drivers/build-manifest.json \
  --drivers-signed-x64 Source/Build/Signed-Drivers/wddm-signed-x64 \
  --drivers-viofs-signed-x64 Source/Build/Signed-Drivers/viofs-signed-x64 \
  --version-json-out Source/Build/Win7-Drivers/VirtualAeroGlassTools.version.json \
  --output Source/Build/Win7-Drivers/VirtualAeroGlassTools.iso
```

The script automatically validates the X.509 certificate chain embedded across all Custom `.cat` files via [`win7_cert_validation.py`](../Source/scripts/win7_cert_validation.py) (failing closed on malformed `CA:TRUE` leaf certs or signer mismatch across tracks), validates the WHCP catalogs via `--whcp` and pinned SHA-256 digests against `Source/vendor/upstream-sources.json`, validates every staged Windows PE binary (`.dll`, `.exe`, `.sys`) via [`win7_pe_validation.py`](../Source/scripts/win7_pe_validation.py), stages the public driver certificate(s), bundles `Setup.exe`, `InstallTools.bat`, `InstallTLSFix.bat`, Khronos `vulkan-1.dll`, unmodified WinFsp v2.2 MSI, and trusted Root CA certificates (`certs/root_*.cer`, sourced from `--root-certs` or macOS `/etc/ssl/cert.pem`), and writes `GuestToolsVersion.json` (schema v2) recording both the `custom` and `signed` driver tracks.

### 3.4 Build & Package `Virtual Aero Glass.app`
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

`package-vag-runtime.py` relocates all Homebrew/local dylibs into `Contents/Resources/Runtime/lib/`, bundles only open-source runtime libraries (`libdxmt-native.dylib`, MIT `libd3dmetal-native.dylib`, `libvulkan_kosmickrisp.dylib`, `libvirglrenderer.1.dylib`, ANGLE, libepoxy, out-of-process `libexec/swtpm`), verifies bundled UEFI `OVMF_CODE.fd` + `OVMF_VARS.fd` against `BuildReceipt.plist` SHA-256 checksums (fail-closed), enforces a hard portability & compliance check rejecting any external `/opt/homebrew` / `/Users/` references, MoltenVK, or proprietary Apple `D3DMetal.framework` binaries, signs nested helpers and binaries inside-out (with `com.apple.security.hypervisor` + `com.apple.security.cs.allow-jit` entitlements on `qemu-system-x86_64`), and runs a clean-environment smoke check.

### 3.5 Run Automated Host Tests (CI Parity)
After building the host runtime, run the same host unit, localization, and configuration test suites executed by GitHub Actions:

```bash
python3 Source/scripts/run-host-unit-tests.py -j 4
./Source/scripts/test-localization
./Source/scripts/test-machine-configuration
```

---

## 4. Troubleshooting Notes

- **Missing `win_flex` / `win_bison` on Windows**: Mesa's OpenGL (`-Dopengl=true`) build requires Flex and Bison to generate the GLSL lexer/parser. Install `winflexbison3` via Chocolatey (`choco install -y winflexbison3`) and ensure `C:\ProgramData\chocolatey\bin` is on `PATH`.
- **Missing `libvulkan_kosmickrisp.dylib` on macOS**: Install LunarG Vulkan SDK `1.4.370.0` (`com.lunarg.vulkan.core`) and point `VULKAN_SDK` or `--vulkan-sdk` to the SDK root; `build-host-runtime.py` rejects MoltenVK and verifies system-only dylib linkage.
- **Missing UCRT on Windows 7 SP1**: Stock Windows 7 lacks Windows 10 Universal CRT (`api-ms-win-crt-*.dll`). Every Windows guest binary (`neptune_umd.dll`, `vulkan_virtio.dll`, `libgallium_wgl.dll`, `vulkan-1.dll`, `vag-agent.exe`, `Setup.exe`, `d3dprobe.exe`) **must** be linked with `/MT` (`-Db_vscrt=mt` in Meson).
- **Missing `WakeByAddressAll` / `api-ms-win-core-synch-l1-2-0.dll` on Windows 7 SP1**: Upstream Mesa defaults `min-windows-version` to `8`, which links `synchronization.lib`. Any Meson configuration for Windows 7 SP1 **must** pass `-Dmin-windows-version=7` (enforced fail-closed by `win7_pe_validation.py`).
- **`Inf2Cat` date rejection**: `Inf2Cat.exe` fails if `DriverVer` in `viogpu3d.inf` or `xpnpt.inf` is ahead of the build host's UTC clock. `build-win7-drivers.ps1` defaults to the current UTC date and clamps any future `xpnpt.inf` date to UTC while preserving its `0.6.0.x` version.
- **Ad-hoc signed `.app` Gatekeeper prompt**: Builds signed with `--signing-identity -` (without a Developer ID certificate) may trigger macOS quarantine warnings when downloaded. Clear quarantine attributes once with:
  ```bash
  xattr -cr "/Applications/Virtual Aero Glass.app"
  ```
- **Automated CI builds**: See [CI-SIGNING.md](./CI-SIGNING.md) and [`.github/workflows/build-release.yml`](../.github/workflows/build-release.yml) for GitHub Actions build and signing configuration.
