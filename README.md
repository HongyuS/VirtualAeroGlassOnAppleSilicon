# Virtual Aero Glass on Apple silicon

Run **Windows XP SP3 through Windows 11 26H2** (x64 and x86) on Apple silicon with genuine **Aero Glass** (Windows Vista WDDM 1.0 & Windows 7 SP1 WDDM 1.1), **Direct3D 8–12**, **Vulkan 1.4**, **OpenGL**, **Zero-Click Express Install**, **VirtIO-FS shared folders**, and **local vTPM 2.0** — all pure `arm64`, zero Rosetta 2.

<p align="center">
  <a href="https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases"><img width="250" src="Source/screenshots/assets/download.svg" alt="Download Virtual Aero Glass"></a>
</p>

Virtual Aero Glass pairs [Hybrid Hypervisor](Source/HybridHypervisor) (64-bit long mode and native 32-bit protected mode dynamic binary translation on `Hypervisor.framework` with modern non-AVX-512 Intel Raptor Lake ISA, SDM-exact x87, and Hyper-V enlightenments) with a custom multi-OS `viogpu3d` WDDM 1.0–2.2 driver stack (`neptune_umd`, Mesa Venus Vulkan 1.4 ICD, and tiered Gallium WGL OpenGL ICD) backed by `virglrenderer`, built-in **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt)), **KosmicKrisp** Vulkan-on-Metal, and optional user-supplied pure-`arm64` **Apple D3DMetal 4.0 beta 4+**.

Virtual Aero Glass is a community fork and is not affiliated with UTM, VirtualBuddy, Parallels Desktop, Microsoft, or Apple. Contributions are welcome!

## Recommended Project: AotianNeo/VirtualIntelMacOnAppleSilicon

> [!TIP]
> **Looking for an off-the-shelf signed GPU driver without Windows Test Signing Mode?**
> We warmly recommend checking out [**AotianNeo/VirtualIntelMacOnAppleSilicon**](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon):
> - **Signed GPU driver route (no Test Mode required)**: Virtual Aero Glass ships a custom test-signed `viogpu3d` WDDM driver stack (which requires `bcdedit /set testsigning on` inside Windows). `AotianNeo`'s GPU route works directly with ready-to-use signed drivers without enabling Windows Test Signing Mode, avoiding Test Mode watermarks and anti-cheat / compatibility quirks.
> - **Pioneering HVDBT breakthroughs**: `AotianNeo` pioneered major Hybrid Hypervisor advances — including parallel translation, disk AOT code caching, hot-loop recompilation, and Legacy32/translator innovations — that directly inspired many of the CPU, MMU, and device improvements in this repository.

## Showcase

<p align="center">
  <a href="Source/screenshots/showcase_vista_sp2_aero.png"><img src="Source/screenshots/showcase_vista_sp2_aero.png" alt="Windows Vista SP2 x64 — Genuine WDDM 1.0 frosted Aero Glass desktop" width="48%"></a>
  <a href="Source/screenshots/showcase_win7_sp1_aero.png"><img src="Source/screenshots/showcase_win7_sp1_aero.png" alt="Windows 7 SP1 x64 — Genuine WDDM 1.1 Aero Glass desktop with 7.9 Aero & Gaming graphics, Computer, and Calculator" width="48%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/showcase_win81_desktop.png"><img src="Source/screenshots/showcase_win81_desktop.png" alt="Windows 8.1 x64 — WDDM 1.3 HiDPI desktop with System, File Explorer (Z: shared folder), and Calculator" width="48%"></a>
  <a href="Source/screenshots/showcase_win10_1507.png"><img src="Source/screenshots/showcase_win10_1507.png" alt="Windows 10 1507 x64 — Classic original Windows 10 desktop and apps" width="48%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/showcase_win10_22h2_ffxiv.png"><img src="Source/screenshots/showcase_win10_22h2_ffxiv.png" alt="Windows 10 22H2 x64 running Final Fantasy XIV benchmark (DX11 on built-in DXMT Neptune)" width="48%"></a>
  <a href="Source/screenshots/showcase_win11_26h2_sottr_dx12.png"><img src="Source/screenshots/showcase_win11_26h2_sottr_dx12.png" alt="Windows 11 26H2 x64 running Shadow of the Tomb Raider (DX12 on optional Apple D3DMetal)" width="48%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/showcase_win11_26h2_wukong_dx12.png"><img src="Source/screenshots/showcase_win11_26h2_wukong_dx12.png" alt="Windows 11 26H2 x64 running Black Myth: Wukong Benchmark Tool (DX12 UE5 on optional Apple D3DMetal)" width="48%"></a>
  <a href="Source/screenshots/showcase_win11_26h2_gtav_dx12.png"><img src="Source/screenshots/showcase_win11_26h2_gtav_dx12.png" alt="Windows 11 26H2 x64 running Grand Theft Auto V Enhanced (DX12 on optional Apple D3DMetal)" width="48%"></a>
</p>

> Full benchmark score screenshots (WEI 7.9, 3DMark 06/Vantage/11, PCMark 7/Vantage, Cinebench R15, Unigine Heaven/Valley, CPU-Z, CrystalDiskMark) and Windows 11 26H2 / Windows 10 22H2 game & CPU tables are in [**docs/BENCHMARKS.md**](docs/BENCHMARKS.md).

## Windows Guest Compatibility

| Guest OS | Architecture | Firmware / Storage | Graphics & Highlights |
|---|---|---|---|
| **Windows 11 (24H2 / 26H2)** | x64 | UEFI (OVMF) + local `swtpm` vTPM 2.0 · NVMe | WDDM 2.2 · DX8–11 + Vulkan 1.4 + Zink GL 2.1 (built-in) · **+ DX12 (FL 12_1 / SM 6_6) & OpenGL 4.2** (optional D3DMetal) · VirtIO-FS (`Z:`) |
| **Windows 10 (1507–22H2)** | x64 & x86 | UEFI / SeaBIOS · NVMe (x64) / AHCI | WDDM 2.2 · DX8–11 + Vulkan 1.4 + Zink GL 2.1 (built-in) · **+ DX12 (FL 12_0 / SM 6_5) & OpenGL 4.2** on 22H2 (optional D3DMetal) · VirtIO-FS (`Z:`) |
| **Windows 8 / 8.1** | x64 & x86 | UEFI / SeaBIOS · AHCI | WDDM 1.2 / 1.3 · DX8–11 + Vulkan 1.4 + Zink GL 2.1 · VirtIO-FS (`Z:`) |
| **Windows 7 SP1** | x64 & x86 | SeaBIOS · AHCI | **Genuine WDDM 1.1 (`1105`) Aero Glass** (zero registry hacks, WEI **7.9**) · DX8–11 + Vulkan 1.4 + Zink GL 2.1 · VirtIO-FS (`Z:`) · Modern HTTPS (TLS 1.2) |
| **Windows Vista SP2** | x64 & x86 | SeaBIOS · AHCI | **Genuine WDDM 1.0 frosted Aero Glass** (WinSAT **5.9**) · DX8–10.0 (+ DX10.1/11 with local Microsoft Platform Update) · WebDAV (`Z:`) · USB Audio |
| **Windows XP SP3** | x86 | SeaBIOS · IDE (LBA 2048 aligned) | XDDM 2D (`vagvbe.sys`) · Automated Express Install with 4K-aligned sparse FAT32 pre-format · WebDAV (`Z:`) |

## Graphics API Matrix

| Backend | Direct3D | Vulkan | OpenGL | macOS Host |
|---|---|---|---|---|
| **Built-in DXMT Neptune** *(open-source default)* | **D3D8 / D3D9Ex / D3D10 / D3D10.1 / D3D11** (Vista–Win11) | **Vulkan 1.4** via Mesa Venus + LunarG **KosmicKrisp** on Metal *(zero MoltenVK)* | **Hardware Zink OpenGL 2.1** over Venus *(with `softpipe` 3.3 fallback)* | macOS 26 Tahoe & macOS 27 Golden Gate |
| **Optional Apple D3DMetal 4.0 beta 4+** *(user-supplied pure `arm64`, zero Rosetta 2)* | **D3D8–D3D11 + Native Direct3D 12** (`FL 12_1 / SM 6_6` on Win11; `FL 12_0 / SM 6_5` on Win10 22H2) | **Vulkan 1.4** via Mesa Venus + LunarG **KosmicKrisp** on Metal | **Hardware OpenGL 4.2** (Core & Compatibility) via Mesa `OpenGLOn12` (Win10 22H2 / Win11) | macOS 27 Golden Gate+ |

## Quick Start (Zero-Click Express Install)

1. **Download** `VirtualAeroGlass.dmg` (drag-and-drop installer) or `VirtualAeroGlass.zip` from [Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases) (or see [docs/BUILDING.md](docs/BUILDING.md) to build from source).
2. **Select any Windows ISO** (XP SP3 through Windows 11 26H2): Virtual Aero Glass automatically inspects the ISO, detects OS version/edition/architecture, presents a clean pre-install configuration form (account, disk size, optional local Microsoft Update Catalog downloads for Vista/Win7 with resume and caching), and runs **Zero-Click Express Install** with a live preview overlay and Liquid Glass manual takeover if you ever want to intervene.
3. **Automatic Drivers, Aero Glass & Guest Integration**: Express Install automatically enables `testsigning`, installs the matching `viogpu3d` WDDM (or XP XDDM) driver, Vulkan 1.4 / OpenGL ICDs, VirtIO-FS (`Z:`) with WinFsp v2.2, `vag-agent`, and Aero Glass (`winsat formal` on Vista/Win7), then cleanly ejects the Guest Tools ISO.
   - *Manual / Existing VMs*: Choose **Actions → Install Guest Tools…** and run **`Setup.exe`** or **`InstallTools.bat`** from the mounted CD drive.
   - *Optional Direct3D 12 & OpenGL 4.2*: On macOS 27+, open **Virtual Aero Glass → D3DMetal Setup…** to point to your own Apple `D3DMetal.framework` (4.0 beta 4+), then switch a Windows 10/11 VM's **Settings → Graphics → DirectX Backend** to **Apple D3DMetal**.
   - *Optional Modern HTTPS on Vista/Win7*: Enable **Settings → Hardware → Network → Enable modern HTTPS (TLS 1.2 & Root CA)** (or run **`InstallTLSFix.bat`** from Guest Tools).

## Key Features & Architecture

- **Zero-Click Express Install & Multi-OS Lifecycle**: Automatic Windows ISO inspection, pre-install setup form, automated local Microsoft Update Catalog downloads (SHA-256 verified, resumable, cached locally — never redistributed), live preview overlay with Liquid Glass manual takeover, automatic LBA 2048 aligned disk pre-formatting for Windows XP SP3, and local out-of-process `swtpm` vTPM 2.0 + UEFI OVMF for Windows 11.
- **Multi-API Metal Graphics (`DXMT Neptune` + `KosmicKrisp` + Optional `D3DMetal`)**: Custom WDDM 1.0–2.2 (`viogpu3d.sys` + `neptune_umd`) and Vulkan/OpenGL (`vulkan_virtio`, `libgallium_wgl`) stack over pure-`arm64` `virglrenderer` and Metal. Supports ProMotion `Auto / 60–144 Hz` VSync, Retina scaling + automatic Windows DPI sync, persistent Auto-Fit sizing, and a pinnable **Performance HUD** (`⌘⌥P`). See [docs/ARCHITECTURE-WIN7-AERO.md](docs/ARCHITECTURE-WIN7-AERO.md).
- **Modern Intel ISA HVDBT & NVMe Storage (`Hybrid Hypervisor`)**: Full-system 64-bit (`x86_64`) and native 32-bit (`x86` PAE/Non-PAE) dynamic binary translation on `Hypervisor.framework` with modern non-AVX-512 Intel Raptor Lake ISA (`VAES`, `VPCLMULQDQ`, `GFNI`, `AVX-VNNI`, 4-round fused `SHA-NI`, `RDPID`, `SERIALIZE`, `XGETBV1`), `Accurate` (`108/108` SDM-exact) / `Balanced` / `Fast` x87 modes, vendored minimal **Zydis v4.1.1**, Hyper-V SynIC `STIMER` acceleration, KVA Shadow immunity, up to 64 vCPUs / 512 GiB RAM, and default NVMe storage on Windows 10/11 x64 with QCOW2 online `TRIM`/`UNMAP`. See [docs/BENCHMARKS.md](docs/BENCHMARKS.md).
- **High-Performance VirtIO-FS Shared Folders (`Z:`) & Driverless Guest Integration**: In-process QEMU `virtio-fs-pci` paired with signed `viofs.sys`, `virtiofs.exe`, and official WinFsp v2.2 delivers ~95.5k 4K random read IOPS and 1.44 GB/s multi-thread throughput on Windows 7–11 (with automatic zero-copy WebDAV Class 2 fallback on Vista/XP). Built-in COM2 `vag-agent` provides bidirectional text/image clipboard, graceful shutdown, UTC clock sync after sleep/wake, drag-and-drop file transfer, and zero-VBScript native Win32/COM installer integration.
- **Native macOS Input, Hardware & VM Management**: SkyLight zero-Accessibility shortcut capture, inactive-window click-through, linear trackpad scrolling, 5-button mouse support, 3D Relative Mouse Mode (`⌘⇧M`), Caps Lock sync, optional `Command ↔ Ctrl` mapping & PC keys (`Win+L`, `Print Screen`, `Insert`, `Context Menu`), macOS host battery & AC passthrough (`acpi-battery`), ICH9 USB2/UHCI passthrough (`useUSB2Only`) for Vista/Win7 inbox drivers, CoreAudio recovery, VM Pause/Resume (`⌘⌃P`), SeaBIOS `F2` Boot Menu, Offline Snapshots (`Actions → Snapshots…`), Multiple Libraries with per-VM **Move…** and **Resize Disk…** (up to 2048 GB), and signed in-app auto-updates.

## Documentation

- [**Building from Source**](docs/BUILDING.md) — Pinned upstream repos (`ANGLE`, `libepoxy`, [HongyuS/dxmt](https://github.com/HongyuS/dxmt) `neptune`, `d3dmetal-native`, `KosmicKrisp`, `virglrenderer`, `viogpu-wddm`, `mesa`, `Vulkan-Loader`/`Vulkan-Headers`, `swtpm`/`libtpms`, `kvm-guest-drivers-windows`, `WinFsp`), canonical patches, and end-to-end Windows + macOS build instructions.
- [**Multi-OS Graphics & Aero Glass Architecture**](docs/ARCHITECTURE-WIN7-AERO.md) — WDDM 1.0–2.2 driver tracks, WDDM 1.1 (`1105`) / `DxgkDdiRenderKm` invariants, DXMT / D3DMetal Neptune backends, Venus + KosmicKrisp Vulkan 1.4, tiered OpenGL (`OpenGLOn12` / `Zink` / `softpipe`), VirtIO-FS, and local vTPM 2.0.
- [**Benchmarks & Performance Highlights**](docs/BENCHMARKS.md) — Verified Windows 11 26H2, Windows 10 22H2, and Windows 7 SP1 (x64 & x86) CPU, DX11/DX12 game, Vulkan 1.4, OpenGL, and VirtIO-FS results, including honest comparisons against VMPal x64.
- [**DirectX 8–11 Conformance Testing**](Source/probes/win7-d3d/conformance/README.md) — Four-layer conformance suite (`npt_backend_test`, on-demand Wine 11.0 tests, `vag-dxtest` pixel diffs) and verified multi-OS baselines.
- [**CI Builds, Test-Signing & Apple Notarization**](docs/CI-SIGNING.md) — Automated GitHub Actions workflow, persistent Windows test-signing `.pfx` setup, and macOS Developer ID + Notarization secrets guide.

## Frequently Asked Questions

### Which host macOS versions are supported?

Virtual Aero Glass supports **macOS 26 Tahoe** and **macOS 27 Golden Gate** on Apple silicon (`MACOSX_DEPLOYMENT_TARGET = 26.0`). Built-in **DXMT Neptune** and **KosmicKrisp Vulkan 1.4** run on both macOS 26 and macOS 27; optional pure-`arm64` **Apple D3DMetal 4.0 beta 4+** (for Direct3D 12 and OpenGL 4.2) requires **macOS 27 Golden Gate** or later.

### What kind of performance does Virtual Aero Glass offer?

On Apple M4 Max (`12 vCPU / 24 GiB RAM`), Windows 11 26H2 achieves **Cinebench R23 `13,725` MT / `1,251` ST**, **y-cruncher 100M `3.94 s`**, **7-Zip SHA-256 `2,016 MB/s`**, **Superposition `162–166 FPS`**, **FFXIV Dawntrail `9,799` (Win11) / `10,454` (Win10)** on built-in DXMT Neptune, and **Shadow of the Tomb Raider DX12 `110–114 FPS`**, **GravityMark DX12 `199–205 FPS`**, **Black Myth: Wukong Benchmark `45 FPS`** (`1080p High`, native TSR 100%), **GTA V Enhanced `113.7–127.8 FPS`** (`2880×1620` High 5-pass benchmark), and **FurMark 2 OpenGL 4.2 `114.6 FPS`** with optional Apple D3DMetal. Windows 7 SP1 achieves **WEI `7.9`**, **3DMark 11 `P26,379`**, **3DMark Vantage `P74,211`**, **Unigine Heaven D3D11 `108.9 FPS`**, and **VirtIO-FS `95.5k` 4K random read IOPS**. Full tables and test conditions are in [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

### What if I encounter crashes, bugs, or other issues?

First, choose **Virtual Aero Glass → Check for Updates…** or check [Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases), and temporarily disable third-party macOS tweaks such as [Ammonia](https://github.com/CoreBedtime/ammonia) that may interfere with virtualization software.

If the issue remains, [open a GitHub issue](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/issues?q=is%3Aissue) or submit a pull request. Include reproduction steps, a screenshot or recording, and diagnostics exported via **Settings → Export Diagnostics** (`Virtual Aero Glass Diagnostics.zip`, including `State/session.log` and `State/com1.log`).

## Credits & Third-Party Licenses

Virtual Aero Glass is licensed under the [MIT License](LICENSE). It builds on upstream [VirtualIntelMacOnAppleSilicon](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon) (by [nfzerox](https://github.com/nfzerox)), [AotianNeo/VirtualIntelMacOnAppleSilicon](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon), Daniel ([yang05051](https://github.com/yang05051/VirtualIntelMacOnAppleSilicon)), Ry ([Ry6000](https://github.com/Ry6000/VirtualIntelMacOnAppleSilicon)), [timi2506](https://github.com/timi2506/VirtualIntelMacOnAppleSilicon), [Hybrid Hypervisor](Source/HybridHypervisor) by Sam Henri Gold, and these open-source projects (complete notices in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)):

- [QEMU](https://www.qemu.org) (GPL-2.0) provides x86 / x86_64 emulation, virtual devices, TPM emulator backend, and in-process macOS `virtio-fs-pci` alongside Hybrid Hypervisor.
- [Hybrid Hypervisor](Source/HybridHypervisor) (MIT), invented by Sam Henri Gold, powers the dynamic binary translation engine on Apple silicon.
- [Zydis](https://github.com/zyantific/zydis) (`v4.1.1`, MIT, minimal decoder mode) provides Intel-SDM-exact fallback instruction decoding in Hybrid Hypervisor.
- [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer) ([utmapp fork](https://github.com/utmapp/virglrenderer), MIT) bridges VirtIO-GPU Neptune and Venus 3D commands from Windows to host Metal backends.
- [DXMT](https://github.com/3Shain/dxmt) (`v0.81`, LGPL-2.1-or-later, Copyright Feifan He / CodeWeavers), [utmapp/dxmt](https://github.com/utmapp/dxmt) (LGPL-2.1-or-later), and our dedicated native fork [HongyuS/dxmt](https://github.com/HongyuS/dxmt) (`neptune` branch, LGPL-2.1-or-later) translate Direct3D 10/11 (and `D3D8`/`D3D9Ex`-on-`D3D11`) onto Apple Metal as dynamically linked `libdxmt-native.dylib`.
- [KosmicKrisp](https://github.com/LunarG/KosmicKrisp) (LunarG Vulkan SDK `1.4.370.0`, MIT, [`Mesa-LICENSE.txt`](Source/vendor/licenses/Mesa-LICENSE.txt)) provides native macOS Metal Vulkan 1.4 (`libvulkan_kosmickrisp.dylib`) for host Venus without MoltenVK.
- [Khronos Vulkan-Loader](https://github.com/KhronosGroup/Vulkan-Loader) & [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) (`1.4.370.0`, Apache-2.0) provide the guest `vulkan-1.dll` loader bundled in `VirtualAeroGlassTools.iso`.
- [d3dmetal-native](https://github.com/utmapp/d3dmetal-native) (MIT, Copyright Turing Software LLC / UTM) provides the open-source pure-`arm64` bridge shim (`libd3dmetal-native.dylib`) for the optional Apple D3DMetal backend.
- [viogpu-wddm](https://github.com/utmapp/viogpu-wddm) (BSD-3-Clause, Red Hat) and [Mesa](https://github.com/utmapp/mesa) (`neptune` / `triton` / `venus` / `OpenGLOn12` / `zink` / `softpipe`, MIT) power the multi-OS Windows WDDM, Vulkan 1.4, and tiered OpenGL drivers.
- [swtpm](https://github.com/stefanberger/swtpm) (`v0.10.2`, BSD-3-Clause) and [libtpms](https://github.com/stefanberger/libtpms) (`v0.10.3`, BSD-3-Clause) provide local out-of-process vTPM 2.0 emulation for Windows 11.
- [ANGLE](https://chromium.googlesource.com/angle/angle) (BSD-3-Clause) and [libepoxy](https://github.com/anholt/libepoxy) (MIT, [utmapp forks](https://github.com/utmapp)) provide host OpenGL ES / EGL interop for `virglrenderer`.
- [EDK II](https://github.com/tianocore/edk2) (BSD-2-Clause-Patent) provides UEFI OVMF firmware alongside SeaBIOS.
- [UTM](https://github.com/utmapp/UTM) provides references for VirtIO-GPU/DXMT/D3DMetal graphics, networking, and USB integration on macOS.
- [libusb](https://libusb.info) (LGPL-2.1) and [usbredir](https://www.spice-space.org/usbredir.html) (LGPL-2.1) provide USB capture and redirection.
- [YY-Thunks](https://github.com/Chuyu-Team/YY-Thunks) (`v1.2.3`, MIT) provides Windows XP / Vista / 7 ABI thunks for statically linked guest tools.
- **WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos** ([github.com/winfsp/winfsp](https://github.com/winfsp/winfsp), GPLv3 + [WinFsp FLOSS License Exception](https://github.com/winfsp/winfsp/blob/master/License.txt)): redistributed as the unmodified official signed MSI inside `VirtualAeroGlassTools.iso` alongside BSD-3-Clause `viofs.sys` and `virtiofs.exe` ([virtio-win/kvm-guest-drivers-windows](https://github.com/virtio-win/kvm-guest-drivers-windows)).
- [Wine](https://www.winehq.org) (`wine-11.0`, LGPL-2.1-or-later) Direct3D/DXGI tests are fetched on demand by [`Source/scripts/build-wine-dx-tests.py`](Source/scripts/build-wine-dx-tests.py) for developer conformance testing only and are never committed or bundled.
- [dashboard-icons](https://github.com/homarr-labs/dashboard-icons) (Apache License 2.0, Windows icons by [lammersbjorn](https://github.com/lammersbjorn)) provides bundled Windows OS icons (Microsoft and Windows trademarks remain the property of Microsoft Corporation).

> [!IMPORTANT]
> **Apple D3DMetal Compliance & Non-Redistribution Notice**: Apple's `D3DMetal.framework` and its shader compiler libraries (`libmetalirconverter`, `libdxcompiler`, `libdxilconv`, `libdxccontainer`) from Apple's *Evaluation environment for Windows games* (4.0 beta 4 or later) are **proprietary Apple software**. Virtual Aero Glass **never** commits, bundles, redistributes, or automatically downloads any Apple D3DMetal binaries (enforced by automated packaging checks in `package-vag-runtime.py` and `build-windows-app.py`). Built-in open-source **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt)) is always the default; users who opt into the optional Apple D3DMetal backend must supply `D3DMetal.framework` directly under Apple's software license via **D3DMetal Setup…**. Apple, Metal, and macOS are trademarks of Apple Inc.
