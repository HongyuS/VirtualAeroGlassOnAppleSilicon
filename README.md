# Virtual Aero Glass on Apple silicon

Run **Windows 7 SP1** (**x64** and **x86**, plus experimental **Windows Vista**) on Apple silicon with genuine **WDDM 1.1 Aero Glass** and **D3D8 / D3D9Ex / D3D10.1 / D3D11** hardware acceleration via built-in **DXMT Neptune** (based on [3Shain/dxmt v0.81](https://github.com/3Shain/dxmt/releases/tag/v0.81), or optional pure-ARM64 **Apple D3DMetal 4.0 beta 4+**) on Metal.
<p align="center">
  <a href="https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases"><img width="250" src="Source/screenshots/assets/download.svg" alt="Download Virtual Aero Glass"></a>
</p>

Virtual Aero Glass pairs [Hybrid Hypervisor](Source/HybridHypervisor) (64-bit long mode and native 32-bit protected mode dynamic binary translation on `Hypervisor.framework` with AVX/AVX2/FMA3/BMI, SDM-exact x87, and Hyper-V enlightenments) with a custom `viogpu3d` WDDM 1.1 kernel/user-mode driver stack (`neptune_umd`) backed by `virglrenderer`, **DXMT Neptune** (built-in default, [HongyuS/dxmt](https://github.com/HongyuS/dxmt)) or optional user-supplied **Apple D3DMetal 4.0 beta 4+** (pure `arm64`, zero Rosetta 2), and Metal. Windows 7 achieves native **Aero Glass** desktop compositing, ProMotion high-refresh-rate output (`Auto / 60 / 75 / 90 / 120 / 144 Hz`), and a **7.9** graphics score in Windows Experience Index (`winsat formal`).

Virtual Aero Glass is a community fork and is not affiliated with UTM, VirtualBuddy, Parallels Desktop, Microsoft, or Apple. Contributions are welcome!

## Recommended Project: AotianNeo/VirtualIntelMacOnAppleSilicon

> [!TIP]
> **Looking for broader Windows version support or an off-the-shelf signed GPU driver without Windows Test Mode?**
> We warmly recommend checking out [**AotianNeo/VirtualIntelMacOnAppleSilicon**](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon):
> - **Off-the-shelf signed GPU driver route (no Test Mode required)**: Unlike Virtual Aero Glass's custom test-signed `viogpu3d` WDDM 1.1 driver (which requires `bcdedit /set testsigning on`), `AotianNeo`'s GPU route works directly with ready-to-use signed drivers without enabling Windows Test Signing Mode, avoiding Test Mode watermarks and compatibility quirks.
> - **Broader Windows guest support (Windows XP through Windows 11)**: Supports a full range of Windows guests from Windows XP to Windows 11, whereas Virtual Aero Glass focuses specifically on Windows 7 SP1 (plus experimental Windows Vista) WDDM 1.1 Aero Glass.
> - **Pioneering HVDBT breakthroughs**: `AotianNeo` pioneered major Hybrid Hypervisor advances — including parallel translation, a disk AOT code cache, a Tier-2 hot-loop recompiler, and Legacy32/translator innovations — that directly inspired many of the CPU, MMU, and device improvements in this repository.

## Quick Start (Windows 7 x64 / x86 Aero Glass)

1. **Download** `VirtualAeroGlass.dmg` (drag-and-drop installer) or `VirtualAeroGlass.zip` from [Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases) (or see [docs/BUILDING.md](docs/BUILDING.md) to build from source).
2. **Create a Windows 7 SP1 x64 or x86 VM** in Virtual Aero Glass (optionally choosing a target library or creating an empty VM) and install Windows 7.
3. **Install Guest Tools & WDDM 1.1 Drivers**:
   - Choose **Actions → Install Guest Tools…** from the menu bar (or click the first-boot prompt) to mount the built-in dual-architecture Guest Tools ISO.
   - Open the mounted CD drive in Windows 7 and double-click **`InstallTools.bat`** (auto-elevates via UAC on Windows 7 and Vista, detects x64 vs. x86, enables `testsigning`, installs the `viogpu3d` WDDM 1.1 driver and `vag-agent`, configures `Z:` shared folders & clock sync, and optionally schedules a one-time `winsat formal` pass on next logon).
4. **Reboot Windows 7**: Let the scheduled `winsat formal` complete (or run `winsat formal` / *Rate this computer*) if Aero Glass is not yet active; Aero Glass activates natively with zero registry hacks, and the Guest Tools ISO **ejects automatically** once the updated driver and agent come online.
   - *Optional — Modern HTTPS*: Enable **Settings → Hardware → Network → Enable modern HTTPS (TLS 1.2 & Root CA)** (or run **`InstallTLSFix.bat`** from the Guest Tools ISO) to enable Schannel TLS 1.2 and import bundled modern Root CA certificates on Windows 7 / Vista.

## Documentation

- [**Building from Source**](docs/BUILDING.md) — Pinned upstream repos (`ANGLE`, `libepoxy`, [HongyuS/dxmt](https://github.com/HongyuS/dxmt) `neptune`, `d3dmetal-native`, `virglrenderer`, `viogpu-wddm`, `mesa`), canonical patches, and end-to-end Windows + macOS build instructions.
- [**Windows 7 Aero Glass Architecture**](docs/ARCHITECTURE-WIN7-AERO.md) — WDDM 1.1 (`1105`) / `DxgkDdiRenderKm` invariants, primary allocation contract, selectable `DXMT` / `D3DMetal` Neptune backends, host SHM Metal scanout, and ProMotion VSync pipeline.
- [**Benchmarks & Optimizations**](docs/BENCHMARKS.md) — Verified dual-arch x64 & x86 benchmarks (WEI 7.9, 3DMark 06/Vantage/11, PCMark 7/Vantage, Cinebench R15, Unigine Heaven/Valley, CPU-Z, 7-Zip, CoreMark, Whetstone, STREAM, SQLite, x264, Stockfish, y-cruncher, Super PI, DiskSpd, CrystalDiskMark), Hybrid Hypervisor highlights, and **DXMT Neptune vs. optional ARM64 Apple D3DMetal 4.0b4** comparisons.
- [**DirectX 8–11 Conformance Testing**](Source/probes/win7-d3d/conformance/README.md) — Four-layer conformance suite (`npt_backend_test`, on-demand Wine 11.0 tests, `vag-dxtest` pixel diffs, automated `dx-regression-runner.py`) and verified Win7 x64/x86 baselines.
- [**CI Builds, Test-Signing & Apple Notarization**](docs/CI-SIGNING.md) — Automated GitHub Actions workflow, persistent Windows test-signing `.pfx` setup, and macOS Developer ID + Notarization secrets guide.

## Frequently Asked Questions

### Which guest operating systems are supported?

- **Windows 7 SP1 (x64 & x86)**: Full WDDM 1.1 Aero Glass compositing along with `D3D9Ex`, `D3D10.0` / `10.1`, and `D3D11` GPU acceleration.
- **Windows Vista**: Experimental support.

### Which versions of macOS do I need as the host?

Virtual Aero Glass supports **macOS 26 Tahoe** and **macOS 27 Golden Gate** on Apple silicon (`MACOSX_DEPLOYMENT_TARGET = 26.0`). **macOS 27 Golden Gate** is the primary verified development host and is required for the optional Apple **D3DMetal 4.0 beta 4+** backend; **macOS 26 Tahoe** is supported with the built-in **DXMT Neptune** backend via CI builds.

### What kind of performance does Virtual Aero Glass offer?

On Apple silicon hosts, Virtual Aero Glass pairs Hybrid Hypervisor (`Accurate` 108/108 SDM-exact / `Balanced` / `Fast` x87 modes, AVX/AVX2/FMA3, native 32-bit x87 pipelining, and Hyper-V enlightenments) with Metal-backed **DXMT Neptune** (or optional pure-`arm64` Apple D3DMetal 4.0 beta 4+) for Windows D3D8–D3D11 workloads. See the verified Windows 7 x64 & x86 scores (WEI **7.9**, 3DMark 11 **P26,379**, 3DMark Vantage **P74,211**, 3DMark 06 **36,594**, Cinebench R15 **3,158 cb**, CPU-Z **762.9 / 8,695.6**, DiskSpd **2.70 GB/s**) below and in [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

### What if I encounter crashes, bugs, or other issues?

First, choose **Virtual Aero Glass → Check for Updates…** (built-in updater with background download, cryptographic verification, one-click **Restart and Install**, and automatic Guest Tools version notices) or check the [Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases) page, and temporarily disable third-party system tweaks such as [Ammonia](https://github.com/CoreBedtime/ammonia) that may interfere with virtualization software.

If the issue remains, [open a GitHub issue](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/issues?q=is%3Aissue) or submit a pull request. Include clear reproduction steps, a screenshot or screen recording, and diagnostics exported via **Settings → Export Diagnostics** (`Virtual Aero Glass Diagnostics.zip`, including `State/session.log` and `State/com1.log`).

## Screenshots

<p align="center">
  <a href="Source/screenshots/3DMark06_Score.png"><img src="Source/screenshots/3DMark06_Score.png" alt="3DMark 06 score on built-in DXMT Neptune: 36594 (SM2.0 14048, HDR/SM3.0 17971, CPU 9854)" width="32%"></a>
  <a href="Source/screenshots/3DMarkVantage_Score.png"><img src="Source/screenshots/3DMarkVantage_Score.png" alt="3DMark Vantage Performance score on built-in DXMT Neptune: P74211 (GPU 75568, CPU 70418, FT4 GPU Cloth 88.90 FPS)" width="32%"></a>
  <a href="Source/screenshots/3DMark11_Score.png"><img src="Source/screenshots/3DMark11_Score.png" alt="3DMark 11 Performance score on built-in DXMT Neptune: P26379 (Graphics 32315, Physics 18056, Combined 15646 — beats Apple D3DMetal 4.0b4 P24790 across all 4 Graphics Tests)" width="32%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/PCMark7_Score.png"><img src="Source/screenshots/PCMark7_Score.png" alt="PCMark 7 score: 6962" width="32%"></a>
  <a href="Source/screenshots/PCMarkVantage_x64_Score.png"><img src="Source/screenshots/PCMarkVantage_x64_Score.png" alt="PCMark Vantage x64 score: 16125 (all 8 suites Status=0)" width="32%"></a>
  <a href="Source/screenshots/PCMarkVantage_x86_Score.png"><img src="Source/screenshots/PCMarkVantage_x86_Score.png" alt="PCMark Vantage x86 score: 13658 (all 8 suites Status=0)" width="32%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/WEI_ControlPanel.png"><img src="Source/screenshots/WEI_ControlPanel.png" alt="Windows Experience Index base score: 7.9 (all subscores 7.9)" width="32%"></a>
  <a href="Source/screenshots/CinebenchR15_Score.png"><img src="Source/screenshots/CinebenchR15_Score.png" alt="Cinebench R15 64-bit CPU score: 3158 cb (12C/12T)" width="32%"></a>
  <a href="Source/screenshots/CPUZ_x64_Score.png"><img src="Source/screenshots/CPUZ_x64_Score.png" alt="CPU-Z 3.02.1 x64 benchmark: 762.9 single-thread / 8695.6 multi-thread (11.40x)" width="32%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/UnigineHeaven_D3D11.png"><img src="Source/screenshots/UnigineHeaven_D3D11.png" alt="Unigine Heaven 4.0 Direct3D 11 on Windows 7 Aero Glass with DXMT Neptune (108.90 FPS avg, peak 109.18 FPS, beating Apple D3DMetal 105.09 FPS)" width="32%"></a>
  <a href="Source/screenshots/UnigineValley_D3D11.png"><img src="Source/screenshots/UnigineValley_D3D11.png" alt="Unigine Valley 1.0 Direct3D 11 on Windows 7 Aero Glass with DXMT Neptune (89.07 FPS avg, live frame 87 FPS)" width="32%"></a>
  <a href="Source/screenshots/CrystalDiskMark_x64.png"><img src="Source/screenshots/CrystalDiskMark_x64.png" alt="CrystalDiskMark 6.0.2 x64: 2409.7 MB/s read, 2498.5 MB/s write sequential" width="32%"></a>
</p>

## Features & Architecture

- **Genuine WDDM 1.1 Aero Glass & Dual Metal Backends**: Custom Windows 7 WDDM 1.1 (`1105`) driver stack (`viogpu3d.sys` KMD with `DxgkDdiRenderKm` + x64/x86 `neptune_umd` with `D3D8`/`D3D9Ex`-on-`D3D11`) over pure-`arm64` `virglrenderer` and Metal. Ships with built-in **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt), **60/60** DX8–11 pixel-diff conformance, outperforming Apple D3DMetal 4.0b4 on 3DMark 11 `P26,379` and Unigine Heaven `108.90 FPS`) plus optional user-supplied pure-`arm64` **Apple D3DMetal 4.0 beta 4+** via **D3DMetal Setup…** (zero Rosetta 2). Supports ProMotion `Auto / 60–144 Hz` VSync, Retina scaling + automatic Windows DPI sync (up to `150%`), persistent Auto-Fit sizing, and a pinnable **Performance HUD** (`⌘⌥P`). See [docs/ARCHITECTURE-WIN7-AERO.md](docs/ARCHITECTURE-WIN7-AERO.md).
- **High-Performance Dual-Arch CPU & Storage (`Hybrid Hypervisor`)**: Full-system 64-bit (`x86_64`) and native 32-bit (`x86` PAE/Non-PAE) dynamic binary translation on `Hypervisor.framework` with `Accurate` (108/108 SDM-exact) / `Balanced` / `Fast` x87 modes, AVX/AVX2/FMA3/BMI (`Haswell-noTSX`), vendored minimal **Zydis v4.1.1** decoder, lookahead adaptive TCG fallback, Hyper-V enlightenments, KVA Shadow immunity, up to 64 vCPUs / 512 GiB RAM, and QCOW2 online `TRIM`/`UNMAP` with L2/refcount caching (~2.70 GB/s sequential and 25.5k 4K IOPS). See [docs/BENCHMARKS.md](docs/BENCHMARKS.md) for full engine details and dual-arch benchmarks.
- **Driverless Windows Guest Integration & Modern HTTPS**: Built-in `vag-agent` (v1.2 over standard COM2 `isa-serial`) provides bidirectional text & image clipboard, graceful shutdown, automatic UTC clock sync after macOS sleep/wake or VM pause/resume, zero-copy WebDAV Class 2 shared folders (`Z:`) and drag-and-drop file transfer with a cancelable progress HUD, **Modern HTTPS** (Schannel TLS 1.2 + bundled Root CAs via **Settings → Network** or `InstallTLSFix.bat`), and automatic Guest Tools upgrade alerts & post-install ISO ejection.
- **Native macOS Input, Hardware & VM Management**: SkyLight zero-Accessibility shortcut capture, inactive-window click-through, linear trackpad scrolling, 5-button mouse support (middle/side/extra), 3D Relative Mouse Mode (`⌘⇧M`), Caps Lock sync, optional `Command ↔ Ctrl` key mapping & PC keys (`Win+L`, `Print Screen`, `Insert`, `Context Menu`), macOS host battery & AC passthrough (`acpi-battery`), unified ICH9 USB2/UHCI passthrough (`useUSB2Only`) for stock Vista/Win7 inbox drivers, CoreAudio recovery & HDA crackling fixes, VM Pause/Resume (`⌘⌃P`), SeaBIOS `F2` Boot Menu, Offline Snapshots (`Actions → Snapshots…`), Multiple Libraries with per-VM **Move…** and **Resize Disk…** (up to 2048 GB), and signed in-app auto-updates.

## Credits & Third-Party Licenses

Virtual Aero Glass is licensed under the [MIT License](LICENSE). It builds on upstream [VirtualIntelMacOnAppleSilicon](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon) (by [nfzerox](https://github.com/nfzerox), including v2.3.x HVDBT split Part 0/1 code-cache invalidation and AppKit foundations), [AotianNeo/VirtualIntelMacOnAppleSilicon](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon) (for pioneering HVDBT lookahead adaptive TCG fallback, Legacy32/translator, monitor/x87 hardening, `VIMInputCoalescer`, cursor/refresh sync, VM Pause/Resume UI, and device breakthroughs), Daniel ([yang05051](https://github.com/yang05051/VirtualIntelMacOnAppleSilicon), for fast-click pointer-sync ordering & `inputGeneration` callback retirement, atomic `displayEpoch` capture/frame guards, scoped VM settings validation & safe `ReadPending()`, and on-demand forwarding port discovery), Ry ([Ry6000](https://github.com/Ry6000/VirtualIntelMacOnAppleSilicon), for missing shared installer ISO access and detach recovery), [timi2506](https://github.com/timi2506/VirtualIntelMacOnAppleSilicon) (for per-VM Move and wizard Library selector design), [Hybrid Hypervisor](Source/HybridHypervisor) by Sam Henri Gold, and these open source projects:

- [QEMU](https://www.qemu.org) (GPL-2.0) provides x86 / x86_64 emulation and virtual hardware devices alongside Hybrid Hypervisor.
- [Hybrid Hypervisor](Source/HybridHypervisor) (MIT), invented by Sam Henri Gold, powers the dynamic binary translation engine on Apple silicon.
- [Zydis](https://github.com/zyantific/zydis) (`v4.1.1`, MIT, minimal decoder mode) provides Intel-SDM-exact fallback x86/x86_64 instruction decoding in Hybrid Hypervisor.
- [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer) ([utmapp fork](https://github.com/utmapp/virglrenderer), MIT) bridges VirtIO-GPU 3D commands from Windows to host rendering backends.
- [DXMT](https://github.com/3Shain/dxmt) (`v0.81`, LGPL-2.1-or-later, Copyright Feifan He / CodeWeavers), the [utmapp/dxmt](https://github.com/utmapp/dxmt) native ABI fork (LGPL-2.1-or-later), and our dedicated native fork [HongyuS/dxmt](https://github.com/HongyuS/dxmt) (`neptune` branch, LGPL-2.1-or-later, fetched externally via [`Source/vendor/upstream-sources.json`](Source/vendor/upstream-sources.json)) translate Direct3D 10/11 (and `D3D8`/`D3D9Ex`-on-`D3D11`) workloads onto Apple Metal as dynamically linked `libdxmt-native.dylib`.
- [d3dmetal-native](https://github.com/utmapp/d3dmetal-native) (MIT, Copyright Turing Software LLC / UTM) provides the open-source pure-`arm64` bridge shim (`libd3dmetal-native.dylib`) for the optional Apple D3DMetal backend.
- [Wine](https://www.winehq.org) (`wine-11.0`, LGPL-2.1-or-later) Direct3D/DXGI test suites are fetched on demand by [`Source/scripts/build-wine-dx-tests.py`](Source/scripts/build-wine-dx-tests.py) for developer conformance testing only and are never committed or bundled in releases.
- [ANGLE](https://chromium.googlesource.com/angle/angle) (BSD-3-Clause) and [libepoxy](https://github.com/anholt/libepoxy) (MIT, [utmapp forks](https://github.com/utmapp)) provide host OpenGL ES / EGL interop for `virglrenderer`.
- [viogpu-wddm](https://github.com/utmapp/viogpu-wddm) (BSD-3-Clause, Red Hat) and [Mesa](https://github.com/utmapp/mesa) (`neptune` / `triton`, MIT) form the foundation of the Windows 7 WDDM 1.1 kernel and user-mode driver stack.
- [EDK II](https://github.com/tianocore/edk2) (BSD-2-Clause-Patent) provides UEFI firmware components alongside SeaBIOS for Windows booting.
- [UTM](https://github.com/utmapp/UTM) provides references for VirtIO-GPU/DXMT/D3DMetal graphics integration, networking, and USB integration on macOS.
- [libusb](https://libusb.info) (LGPL-2.1) and [usbredir](https://www.spice-space.org/usbredir.html) (LGPL-2.1) provide USB capture and redirection in the USB helper.
- **WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos** ([github.com/winfsp/winfsp](https://github.com/winfsp/winfsp), GPLv3 + [WinFsp FLOSS License Exception](https://github.com/winfsp/winfsp/blob/master/License.txt)): redistributed as the unmodified official signed MSI inside `VirtualAeroGlassTools.iso` to power local `Z:` VirtIO-FS shared folders alongside our BSD-3-Clause `viofs.sys` and `virtiofs.exe` ([virtio-win/kvm-guest-drivers-windows](https://github.com/virtio-win/kvm-guest-drivers-windows)). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for complete third-party license notices and Microsoft update non-redistribution boundaries.
- [dashboard-icons](https://github.com/homarr-labs/dashboard-icons) (Apache License 2.0, Windows icons by [lammersbjorn](https://github.com/lammersbjorn)) provides the bundled Windows OS icons (Microsoft and Windows trademarks remain the property of Microsoft Corporation).

> [!IMPORTANT]
> **Apple D3DMetal Compliance & Non-Redistribution Notice**: Apple's `D3DMetal.framework` and its shader compiler libraries (`libmetalirconverter`, `libdxcompiler`, `libdxilconv`, `libdxccontainer`) from Apple's *Evaluation environment for Windows games* (4.0 beta 4 or later) are **proprietary Apple software**. Virtual Aero Glass **never** commits, bundles, redistributes, or automatically downloads any Apple D3DMetal binaries (enforced by automated packaging checks in `package-vag-runtime.py` and `build-windows-app.py`). Built-in open-source **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt)) is always the default; users who opt into the optional Apple D3DMetal backend must supply `D3DMetal.framework` directly under Apple's software license via **D3DMetal Setup…**. Apple, Metal, and macOS are trademarks of Apple Inc.
