# Virtual Aero Glass on Apple silicon

Run **Windows 7 SP1** (**x64** and **x86**, plus experimental **Windows Vista**) on Apple silicon with genuine **WDDM 1.1 Aero Glass** and **D3D9Ex / D3D10.1 / D3D11** hardware acceleration via DXMT & Metal.

Virtual Aero Glass pairs [Hybrid Hypervisor](Source/HybridHypervisor) (64-bit long mode and native 32-bit legacy protected mode dynamic binary translation on Hypervisor.framework with AVX/AVX2/FMA3/BMI, resident 32-bit x87, and Hyper-V enlightenments) with a custom `viogpu3d` WDDM 1.1 kernel/user-mode driver stack (`neptune_umd`) backed by `virglrenderer`, DXMT, and Metal. Windows 7 achieves native **Aero Glass** desktop compositing, ProMotion high-refresh-rate output (`Auto / 60 / 75 / 90 / 120 / 144 Hz`), and a **7.9** graphics score in Windows Experience Index (`winsat formal`).

Virtual Aero Glass is a community fork and is not affiliated with UTM, VirtualBuddy, Parallels Desktop, Microsoft, or Apple. Contributions are welcome!

## Recommended Project: AotianNeo/VirtualIntelMacOnAppleSilicon

> [!TIP]
> **Looking for the best CPU performance or a cleaner Windows GPU setup without Test Mode?**
> We strongly recommend checking out [**AotianNeo/VirtualIntelMacOnAppleSilicon**](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon):
> - **Outstanding CPU performance**: It delivers industry-leading x86 and x86_64 dynamic binary translation throughput on Apple silicon — many of our recent 32-bit legacy protected mode, x87, and translator optimizations are built directly on `AotianNeo`'s innovations.
> - **Off-the-shelf GPU driver route with no Test Mode required**: Unlike Virtual Aero Glass's custom test-signed `viogpu3d` WDDM 1.1 driver (which requires `bcdedit /set testsigning on`), `AotianNeo`'s GPU route works directly with ready-to-use signed drivers without enabling Windows Test Signing Mode, avoiding Test Mode watermarks and compatibility quirks.

## Quick Start (Windows 7 x64 / x86 Aero Glass)

1. **Download or build** `VirtualAeroGlass.zip` (and optionally `VirtualAeroGlassTools.iso`) from [Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases), or see [docs/BUILDING.md](docs/BUILDING.md) to compile from source.
   - *Note*: If the release was built with ad-hoc signing (no Apple Developer ID), clear macOS quarantine once after extracting:
     ```bash
     xattr -cr "/Applications/Virtual Aero Glass.app"
     ```
2. **Create a Windows 7 SP1 x64 or x86 VM** in Virtual Aero Glass and install Windows 7.
3. **Install Guest Tools & WDDM 1.1 Drivers**:
   - Mount the dual-architecture `VirtualAeroGlassTools.iso` inside the VM (bundled in `Virtual Aero Glass.app/Contents/Resources/Runtime/VirtualAeroGlassTools.iso`, or attached as a separate Release asset).
   - Open the mounted CD drive in Windows 7 and run **`InstallTools.bat` as Administrator** (or run `InstallTools.bat /quiet /norestart` from an elevated Command Prompt).
   - `InstallTools.bat` automatically detects 64-bit vs. 32-bit Windows, installs the driver test-signing certificate, enables `bcdedit /set testsigning on`, installs the matching 64-bit or 32-bit `viogpu3d` WDDM 1.1 driver (`viogpu3d.sys` + `neptune_umd.dll` / `neptune_umd_x86.dll`), configures WebClient shared folders, and installs `vag-agent.exe`.
4. **Reboot Windows 7** and run `winsat formal` (or click *Rate this computer* in System Properties) if Aero Glass is not yet active; Aero Glass compositing activates natively with zero registry hacks.

## Documentation

- [**Building from Source**](docs/BUILDING.md) — Pinned upstream repos (`ANGLE`, `libepoxy`, `DXMT`, `virglrenderer`, `viogpu-wddm`, `mesa`), canonical patches, and end-to-end Windows + macOS build instructions.
- [**Windows 7 Aero Glass Architecture**](docs/ARCHITECTURE-WIN7-AERO.md) — WDDM 1.1 (`1105`) / `DxgkDdiRenderKm` invariants, primary allocation contract, host SHM Metal scanout, and ProMotion VSync pipeline.
- [**Benchmarks & Optimizations**](docs/BENCHMARKS.md) — Verified WEI 7.9, 3DMark 06/Vantage/11, PCMark 7/Vantage results and HybridHypervisor / DXMT / D3D9-on-D3D11 highlights.
- [**CI Builds, Test-Signing & Apple Notarization**](docs/CI-SIGNING.md) — Automated GitHub Actions workflow, persistent Windows test-signing `.pfx` setup, and macOS Developer ID + Notarization secrets guide.

## Frequently Asked Questions

### Which guest operating systems are supported?

- **Windows 7 SP1 (x64 & x86)**: Full WDDM 1.1 Aero Glass compositing along with `D3D9Ex`, `D3D10.0` / `10.1`, and `D3D11` GPU acceleration.
- **Windows Vista**: Experimental support.

### Which versions of macOS do I need as the host?

Virtual Aero Glass requires macOS 27 Golden Gate on Apple silicon.

### What kind of performance does Virtual Aero Glass offer?

On Apple silicon hosts, Virtual Aero Glass uses Hybrid Hypervisor for CPU workloads — including `Accurate / Balanced / Fast` x87 modes, native 32-bit resident x87 register pipelining, AVX/AVX2/FMA3, and Hyper-V enlightenments — paired with Metal-backed DXMT/ANGLE for Windows D3D9–D3D11 workloads. See the Windows 7 3DMark, PCMark, and WEI 7.9 benchmarks below and in [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

### What if I encounter crashes, bugs, or other issues?

First, check the [Virtual Aero Glass Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases) page for updates, and temporarily uninstall third-party system tweaks such as [Ammonia](https://github.com/CoreBedtime/ammonia) that may interfere with virtualization software.

If the issue remains, [open a GitHub issue](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/issues?q=is%3Aissue) or submit a pull request. Include clear reproduction steps, a screenshot or screen recording, and diagnostics exported from Settings > Export Diagnostics (or the VM's `State/session.log` / `State/com1.log`).

## Screenshots

<p align="center">
  <a href="Source/screenshots/3DMark06_Score.png"><img src="Source/screenshots/3DMark06_Score.png" alt="3DMark 06 score: 26041" width="32%"></a>
  <a href="Source/screenshots/3DMarkVantage_Score.png"><img src="Source/screenshots/3DMarkVantage_Score.png" alt="3DMark Vantage Performance score: P49433" width="32%"></a>
  <a href="Source/screenshots/3DMark11_Score.png"><img src="Source/screenshots/3DMark11_Score.png" alt="3DMark 11 Performance score: P14010" width="32%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/PCMark7_Score.png"><img src="Source/screenshots/PCMark7_Score.png" alt="PCMark 7 score: 6075" width="32%"></a>
  <a href="Source/screenshots/PCMarkVantage_x86_Score.png"><img src="Source/screenshots/PCMarkVantage_x86_Score.png" alt="PCMark Vantage x86 score: 13353" width="32%"></a>
  <a href="Source/screenshots/PCMarkVantage_x64_Score.png"><img src="Source/screenshots/PCMarkVantage_x64_Score.png" alt="PCMark Vantage x64 score: 16409" width="32%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/WEI_ControlPanel.png"><img src="Source/screenshots/WEI_ControlPanel.png" alt="Windows Experience Index base score: 7.9" width="32%"></a>
</p>

## Technical Overview

- **CPU Emulation (`Hybrid Hypervisor`)**: As a high-performance full-system x86 and x86_64 dynamic binary translation engine on `arm64` hosts (permissively licensed under MIT), [Hybrid Hypervisor](Source/HybridHypervisor) [translates x86/x86_64 instructions into AArch64 blocks](Source/HybridHypervisor/Sources/CEngine/translate.c) and executes them inside a [Hypervisor.framework virtual machine](Source/HybridHypervisor/Sources/Engine/Engine.swift) using hardware-backed shadow paging, 5-level fine-grained shadow PT locking, and x86-compatible memory ordering. An [in-VM EL1 monitor](Source/HybridHypervisor/Monitor/monitor.c) accelerates page-table updates, exceptions, Hyper-V enlightenments, and both 64-bit long mode and native 32-bit legacy protected mode (Non-PAE & PAE). [QEMU's handoff layer](Source/vendor/qemu/target/i386/tcg/system/hvdbt.c) synchronizes CPU state whenever execution falls back to TCG, while QEMU emulates PC devices and timers through the engine's [C interface](Source/HybridHypervisor/Sources/Engine/EngineAPI.swift).
- **Windows WDDM 1.1 & D3D9–D3D11 Graphics Stack**: A custom Windows 7 WDDM 1.1 (`1105`) driver stack (`viogpu3d.sys` KMD + `neptune_umd.dll` / `neptune_umd_x86.dll` UMD, including `D3D9Ex`-on-`D3D11` via `tritonDDI9`) forwards Direct3D command streams over VirtIO-GPU to [`virglrenderer`](docs/ARCHITECTURE-WIN7-AERO.md) → `DXMT` → host `Metal`, with shared-memory Metal scanout and ProMotion VSync pacing.
- **Devices, Storage & Guest Integration**: Includes QCOW2 online `TRIM`/`UNMAP` and L2/refcount caching, QEMU optimizations to reduce [audio skips and crackling](Source/vendor/qemu/hw/audio/hda-codec.c), [USB passthrough](Source/USBHelper/main.m), [slirp/bridged networking](Source/NetworkHelper/main.m), WebClient shared folder integration, and `vag-agent`.

## Highlights

- **Native 32-Bit Windows 7 (x86) & WoW64 Acceleration**: Added native 32-bit Legacy Protected Mode (Non-PAE & PAE) and DR virtualization, a dual-arch 32-bit/64-bit WDDM 1.1 Guest Tools ISO, and 3-phase 32-bit CPU optimizations (EL0 x87 fast paths, PAE 64 KB `PTE_CONT` hugepage coalescing, resident 32-bit x87 register pipeline with static TOP folding, forward-DAG expansion, per-vCPU L1 indirect/ret lookup, cross-page `_ftol2_sse` inline folding, stack-slot forwarding, and NEON `pmovmskb`) — lifting CPU-Z `17.01.32` (12T) by ~2.6x–2.75x on both native Windows 7 x86 (`30.0 / 344.5` → `80.5 / 946.5`) and WoW64 (`31.2 / 362.3` → `82.3 / 947.2`) with zero x64 regression (`720.0 / 8046.6` → `732.6 / 8361.8`).
- **Scalable MMU & HybridHypervisor 2.3 Engine**: 5-level fine-grained shadow page-table locks, expanded 750 MB code cache, up to 64 vCPUs and 512 GiB guest RAM limits, AVX / AVX2 / FMA3 / F16C / BMI1 / BMI2 / XSAVE / FSGSBASE / RDRAND ISA support (`Haswell-noTSX` for Windows 7; opt-out via `VIM_WIN_NO_AVX=1`), in-engine vAPIC + Hyper-V enlightenments, HPET seqlock, 64-bit PCI `high_direct`, and Stage-1 2M + 64K `PTE_CONT`.
- **QCOW2 Online TRIM/UNMAP & App Experience**: Enabled `l2-cache-size=16M,refcount-cache-size=4M,discard=unmap,detect-zeroes=unmap` and `rotation_rate=1` for automatic host space reclamation, along with Performance HUD (`⌘⌥P` / toolbar speedometer), Offline Snapshots manager (`Actions → Snapshots…`), Full Screen Menu Bar toggle, Multiple Libraries support, and lifted UI CPU/RAM caps.

## Credits

Virtual Aero Glass builds on upstream [VirtualIntelMacOnAppleSilicon](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon) (2.3 release by [nfzerox](https://github.com/nfzerox)), [AotianNeo/VirtualIntelMacOnAppleSilicon](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon) (for exceptional CPU performance, Legacy32/translator breakthroughs, and PR #66/#67/#71/#72 contributions), [Hybrid Hypervisor](Source/HybridHypervisor) by Sam Henri Gold, and these open source projects:

- [QEMU](https://www.qemu.org) provides x86 / x86_64 emulation and virtual hardware devices alongside Hybrid Hypervisor.
- [Hybrid Hypervisor](Source/HybridHypervisor), invented by Sam Henri Gold, powers the dynamic binary translation engine on Apple silicon.
- [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer) ([utmapp fork](https://github.com/utmapp/virglrenderer)) bridges VirtIO-GPU 3D commands from Windows to host rendering backends.
- [DXMT](https://github.com/3Shain/dxmt) ([utmapp fork](https://github.com/utmapp/dxmt)) translates Direct3D 10/11 (and `D3D9Ex`-on-`D3D11`) workloads onto Apple Metal.
- [ANGLE](https://chromium.googlesource.com/angle/angle) and [libepoxy](https://github.com/anholt/libepoxy) ([utmapp forks](https://github.com/utmapp)) provide host OpenGL ES / EGL interop for `virglrenderer`.
- [viogpu-wddm](https://github.com/utmapp/viogpu-wddm) and [Mesa](https://github.com/utmapp/mesa) (`neptune` / `triton`) form the foundation of the Windows 7 WDDM 1.1 kernel and user-mode driver stack.
- [EDK II](https://github.com/tianocore/edk2) provides UEFI firmware components alongside SeaBIOS for Windows booting.
- [UTM](https://github.com/utmapp/UTM) provides references for VirtIO-GPU/DXMT graphics integration, networking, and USB integration on macOS.
- [libusb](https://libusb.info) and [usbredir](https://www.spice-space.org/usbredir.html) provide USB capture and redirection in the USB helper.
- [dashboard-icons](https://github.com/homarr-labs/dashboard-icons) (Apache License 2.0, Windows icons by [lammersbjorn](https://github.com/lammersbjorn)) provides the bundled Windows OS icons (Microsoft and Windows trademarks remain the property of Microsoft Corporation).
