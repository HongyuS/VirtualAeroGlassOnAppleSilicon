# Virtual Aero Glass on Apple silicon

Run **Windows 7 SP1** (**x64** and **x86**, plus experimental **Windows Vista**) on Apple silicon with genuine **WDDM 1.1 Aero Glass** and **D3D8 / D3D9Ex / D3D10.1 / D3D11** hardware acceleration via built-in **DXMT Neptune** (based on [3Shain/dxmt v0.81](https://github.com/3Shain/dxmt/releases/tag/v0.81), or optional pure-ARM64 **Apple D3DMetal 4.0 beta 4+**) on Metal.
<p align="center">
  <a href="https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases/latest/download/VirtualAeroGlass.zip"><img width="250" src="Source/screenshots/assets/download.svg" alt="Download Virtual Aero Glass"></a>
</p>

Virtual Aero Glass pairs [Hybrid Hypervisor](Source/HybridHypervisor) (64-bit long mode and native 32-bit legacy protected mode dynamic binary translation on Hypervisor.framework with AVX/AVX2/FMA3/BMI, Tier-1 `YMM8..15` register caching, resident 32-bit x87, `IA32_ARCH_CAPABILITIES` KVA Shadow immunity, and Hyper-V enlightenments) with a custom `viogpu3d` WDDM 1.1 kernel/user-mode driver stack (`neptune_umd`) backed by `virglrenderer`, **DXMT Neptune** (built-in default, [HongyuS/dxmt](https://github.com/HongyuS/dxmt)) or optional user-supplied **Apple D3DMetal 4.0 beta 4+** (pure `arm64`, zero Rosetta 2), and Metal. Windows 7 achieves native **Aero Glass** desktop compositing, ProMotion high-refresh-rate output (`Auto / 60 / 75 / 90 / 120 / 144 Hz`), and a **7.9** graphics score in Windows Experience Index (`winsat formal`).

Virtual Aero Glass is a community fork and is not affiliated with UTM, VirtualBuddy, Parallels Desktop, Microsoft, or Apple. Contributions are welcome!

## Recommended Project: AotianNeo/VirtualIntelMacOnAppleSilicon

> [!TIP]
> **Looking for broader Windows version support or an off-the-shelf signed GPU driver without Windows Test Mode?**
> We warmly recommend checking out [**AotianNeo/VirtualIntelMacOnAppleSilicon**](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon):
> - **Off-the-shelf signed GPU driver route (no Test Mode required)**: Unlike Virtual Aero Glass's custom test-signed `viogpu3d` WDDM 1.1 driver (which requires `bcdedit /set testsigning on`), `AotianNeo`'s GPU route works directly with ready-to-use signed drivers without enabling Windows Test Signing Mode, avoiding Test Mode watermarks and compatibility quirks.
> - **Broader Windows guest support (Windows XP through Windows 11)**: Supports a full range of Windows guests from Windows XP to Windows 11, whereas Virtual Aero Glass focuses specifically on Windows 7 SP1 (plus experimental Windows Vista) WDDM 1.1 Aero Glass.
> - **Pioneering HVDBT breakthroughs**: `AotianNeo` pioneered major Hybrid Hypervisor advances — including parallel translation, a disk AOT code cache, a Tier-2 hot-loop recompiler, and Legacy32/translator innovations — that directly inspired many of the CPU, MMU, and device improvements in this repository.

## Quick Start (Windows 7 x64 / x86 Aero Glass)

1. **Download** `VirtualAeroGlass.zip` from [Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases) (or see [docs/BUILDING.md](docs/BUILDING.md) to build from source).
2. **Create a Windows 7 SP1 x64 or x86 VM** in Virtual Aero Glass and install Windows 7.
3. **Install Guest Tools & WDDM 1.1 Drivers**:
   - Choose **Actions → Install Guest Tools…** from the menu bar to mount the built-in dual-architecture Guest Tools ISO.
   - Open the mounted CD drive in Windows 7 and run **`InstallTools.bat` as Administrator** (it auto-detects x64 vs. x86, enables `testsigning`, installs the `viogpu3d` WDDM 1.1 driver and `vag-agent.exe`, and configures shared folders).
4. **Reboot Windows 7** and run `winsat formal` (or click *Rate this computer* in System Properties) if Aero Glass is not yet active; Aero Glass compositing activates natively with zero registry hacks.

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

Virtual Aero Glass requires macOS 27 Golden Gate on Apple silicon.

### What kind of performance does Virtual Aero Glass offer?

On Apple silicon hosts, Virtual Aero Glass uses Hybrid Hypervisor for CPU workloads — including `Accurate` (108/108 SDM-exact) / `Balanced` / `Fast` x87 modes, native 32-bit resident x87 register pipelining, AVX/AVX2/FMA3 with Tier-1 `YMM8..15` register caching and 256-bit `VPMOVMSKB` `SHRN` fusion, `IA32_ARCH_CAPABILITIES` KVA Shadow immunity, and Hyper-V enlightenments — paired with Metal-backed DXMT/ANGLE for Windows D3D9–D3D11 workloads. See the Windows 7 3DMark, PCMark, Cinebench R15, Unigine, CPU-Z, CrystalDiskMark, and WEI 7.9 benchmarks below and in [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

### What if I encounter crashes, bugs, or other issues?

First, check the [Virtual Aero Glass Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases) page for updates, and temporarily uninstall third-party system tweaks such as [Ammonia](https://github.com/CoreBedtime/ammonia) that may interfere with virtualization software.

If the issue remains, [open a GitHub issue](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/issues?q=is%3Aissue) or submit a pull request. Include clear reproduction steps, a screenshot or screen recording, and diagnostics exported from Settings > Export Diagnostics (or the VM's `State/session.log` / `State/com1.log`).

## Screenshots

<p align="center">
  <a href="Source/screenshots/3DMark06_Score.png"><img src="Source/screenshots/3DMark06_Score.png" alt="3DMark 06 score on built-in DXMT Neptune: 41214 (SM2.0 14212, HDR/SM3.0 18507, CPU 17236)" width="32%"></a>
  <a href="Source/screenshots/3DMarkVantage_Score.png"><img src="Source/screenshots/3DMarkVantage_Score.png" alt="3DMark Vantage Performance score on built-in DXMT Neptune: P74211 (GPU 75568, CPU 70418, FT4 GPU Cloth 88.90 FPS)" width="32%"></a>
  <a href="Source/screenshots/3DMark11_Score.png"><img src="Source/screenshots/3DMark11_Score.png" alt="3DMark 11 Performance score on built-in DXMT Neptune: P26379 (Graphics 32315, Physics 18056, Combined 15646 — beats Apple D3DMetal 4.0b4 P24790 across all 4 Graphics Tests)" width="32%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/PCMark7_Score.png"><img src="Source/screenshots/PCMark7_Score.png" alt="PCMark 7 score: 6962" width="32%"></a>
  <a href="Source/screenshots/PCMarkVantage_x64_Score.png"><img src="Source/screenshots/PCMarkVantage_x64_Score.png" alt="PCMark Vantage x64 score: 15895" width="32%"></a>
  <a href="Source/screenshots/PCMarkVantage_x86_Score.png"><img src="Source/screenshots/PCMarkVantage_x86_Score.png" alt="PCMark Vantage x86 score: 13335" width="32%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/WEI_ControlPanel.png"><img src="Source/screenshots/WEI_ControlPanel.png" alt="Windows Experience Index base score: 7.9 (all subscores 7.9)" width="32%"></a>
  <a href="Source/screenshots/CinebenchR15_Score.png"><img src="Source/screenshots/CinebenchR15_Score.png" alt="Cinebench R15 64-bit CPU score: 3158 cb (12C/12T)" width="32%"></a>
  <a href="Source/screenshots/CPUZ_x64_Score.png"><img src="Source/screenshots/CPUZ_x64_Score.png" alt="CPU-Z 3.02.1 x64 benchmark: 745.2 single-thread / 8687.4 multi-thread (11.66x)" width="32%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/UnigineHeaven_D3D11.png"><img src="Source/screenshots/UnigineHeaven_D3D11.png" alt="Unigine Heaven 4.0 Direct3D 11 on Windows 7 Aero Glass with DXMT Neptune (108.90 FPS avg, beating Apple D3DMetal 105.09 FPS)" width="32%"></a>
  <a href="Source/screenshots/UnigineValley_D3D11.png"><img src="Source/screenshots/UnigineValley_D3D11.png" alt="Unigine Valley 1.0 Direct3D 11 on Windows 7 Aero Glass with DXMT Neptune (65.83 FPS avg)" width="32%"></a>
  <a href="Source/screenshots/CrystalDiskMark_x64.png"><img src="Source/screenshots/CrystalDiskMark_x64.png" alt="CrystalDiskMark 6.0.2 x64: 2409.7 MB/s read, 2498.5 MB/s write sequential" width="32%"></a>
</p>

## Technical Overview

- **CPU Emulation (`Hybrid Hypervisor`)**: As a high-performance full-system x86 and x86_64 dynamic binary translation engine on `arm64` hosts (permissively licensed under MIT), [Hybrid Hypervisor](Source/HybridHypervisor) [translates x86/x86_64 instructions into AArch64 blocks](Source/HybridHypervisor/Sources/CEngine/translate.c) — backed by a vendored minimal **Zydis v4.1.1** decoder for SDM-exact fallback decoding, fault-exact deferred flag deoptimization, refactored Tier-1 `YMM8..15` register caching with 256-bit `VPMOVMSKB` `SHRN` fusion, and 108/108 SDM-exact `accurate` x87 plus inline `FILD m64`/`FISTTP` — and executes them inside a [Hypervisor.framework virtual machine](Source/HybridHypervisor/Sources/Engine/Engine.swift) using hardware-backed shadow paging, 5-level fine-grained shadow PT locking, linearizable `note_ring` SMC tracking, and x86-compatible memory ordering. An [in-VM EL1 monitor](Source/HybridHypervisor/Monitor/monitor.c) accelerates page-table updates, exceptions, `IA32_ARCH_CAPABILITIES` / `SPEC_CTRL` / `PRED_CMD` KVA Shadow immunity, Hyper-V enlightenments, and both 64-bit long mode and native 32-bit legacy protected mode (Non-PAE & PAE). [QEMU's handoff layer](Source/vendor/qemu/target/i386/tcg/system/hvdbt.c) synchronizes CPU state whenever execution falls back to TCG, while QEMU emulates PC devices and timers through the engine's [C interface](Source/HybridHypervisor/Sources/Engine/EngineAPI.swift).
- **Windows WDDM 1.1 & Dual-Backend D3D8–D3D11 Graphics Stack**: A custom Windows 7 WDDM 1.1 (`1105`) driver stack (`viogpu3d.sys` KMD + `neptune_umd.dll` / `neptune_umd_x86.dll` UMD, including `D3D8`/`D3D9Ex`-on-`D3D11` via `tritonDDI9`) forwards Direct3D command streams over VirtIO-GPU to pure-`arm64` [`virglrenderer`](docs/ARCHITECTURE-WIN7-AERO.md) → built-in **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt), default) or optional user-supplied **Apple `D3DMetal.framework` 4.0 beta 4+** (via MIT `libd3dmetal-native.dylib`, zero Rosetta 2) → host `Metal`, with shared-memory Metal scanout and ProMotion VSync pacing. Verified by a 4-layer [DirectX 8–11 Conformance Suite](Source/probes/win7-d3d/conformance/README.md).
- **Devices, Input, Storage & Guest Integration**: Includes **macOS Host Battery & AC Passthrough (`acpi-battery`)**, **3D Relative Mouse Mode (`Cmd+Shift+M`)**, **Unified ICH9 USB2/UHCI Companion Passthrough (`useUSB2Only`)** for stock Vista/Win7 inbox USB drivers, CoreAudio 5 s bounded open timeout and async reopen protection alongside [HDA crackling fixes](Source/vendor/qemu/hw/audio/hda-codec.c), QCOW2 online `TRIM`/`UNMAP` and L2/refcount caching, [USB passthrough](Source/USBHelper/main.m), [slirp/bridged networking](Source/NetworkHelper/main.m), WebClient shared folder integration, and `vag-agent`.

## Highlights

- **Cross-Arch HVDBT, AVX2/FMA3 & SDM-Exact x87 Engine**: Vendored minimal **Zydis v4.1.1** decoder (`288/288` ISA completeness audit), fault-exact deferred flag deoptimization, refactored Tier-1 `YMM8..15` register cache (smart write-through, Belady/bypass eviction, loop-resident pinning, and 13 expanded cache-preserving VEX fast paths) with 256-bit `VPMOVMSKB` `SHRN` fusion, **108/108 SDM-exact `accurate` x87** inline paths plus inline `FILD m64` and `FISTTP` across x64 turbo and 32-bit resident pipelines (`7.88×` faster on Win7 x86), `IA32_ARCH_CAPABILITIES` KVA Shadow immunity (`KvaShadowEnabled=0`), and linearizable `note_ring` overflow with bounded CAS and `SEQ_CST` bitmaps.
- **Native 32-Bit Windows 7 (x86) & WoW64 Acceleration**: Native 32-bit Legacy Protected Mode (Non-PAE & PAE) and DR virtualization, a dual-arch 32-bit/64-bit WDDM 1.1 Guest Tools ISO, and 3-phase 32-bit CPU optimizations (EL0 x87 fast paths, PAE 64 KB `PTE_CONT` hugepage coalescing, resident 32-bit x87 register pipeline with static TOP folding, forward-DAG expansion, 64K indirect-branch hash table, cross-page `_ftol2_sse` inline folding, stack-slot forwarding, and NEON `pmovmskb`) — lifting CPU-Z `17.01.32` by ~2.6×–2.75× on native Win7 x86 (`80.2 / 892.7`, up to `80.5 / 946.5`) and WoW64 (`81.4 / 896.1`, up to `82.3 / 947.2`), while Win7 x64 reaches **`745.2–750.7` ST / `8,687.4` MT** (`11.66×` scaling) in CPU-Z and **`3,158 cb`** in Cinebench R15.
- **Windows 7 Gaming, Power & USB Passthrough**: **macOS Host Battery & AC Passthrough (`acpi-battery`, `PNP0C0A`/`ACPI0003`)** via event-driven IOKit power notifications, **3D Relative Mouse Mode (`Cmd+Shift+M`)** with deterministic HID pointer selection for 3D games, **Unified ICH9 USB2/UHCI Companion Passthrough (`useUSB2Only`)** routing Low/Full/High-speed USB devices natively to stock Vista/Win7 inbox drivers, and CoreAudio 5 s timeout + async reopen protection against wedged `coreaudiod`.
- **DXMT Neptune ([HongyuS/dxmt](https://github.com/HongyuS/dxmt) @ [a6921ad](https://github.com/HongyuS/dxmt/commit/a6921addf2d0c5b09de12cb2421fbfdc0acb4e0b)), Accelerated Pure-ARM64 Apple D3DMetal 4.0b4+ & DX8–DX11 Conformance**: Built-in DXMT (maintained cleanly in our LGPL-2.1 fork [HongyuS/dxmt](https://github.com/HongyuS/dxmt) on top of [3Shain/dxmt v0.81](https://github.com/3Shain/dxmt/releases/tag/v0.81) and [utmapp/dxmt](https://github.com/utmapp/dxmt)) adds Apple Silicon CB suballocation, queue-wide `MTLResidencySet`, two-pass TBDR `StoreActionDontCare`/`MultisampleResolve`, `airconv` LLVM/narrow-varying passes, wide GS Object TG, and Apple-parity packed-strip tessellation — lifting 3DMark 11 from `P14,360` to **`P26,379`** (`+83.7%`, Graphics `32,315`, **beating Apple D3DMetal 4.0b4 `P24,790` across all 4 GTs**), Heaven D3D11 to **`108.90 FPS`** (beating D3DMetal `105.09 FPS`), Valley D3D11 to **`65.83 FPS`**, 3DMark Vantage to **`P74,211`** (`+50.1%`, with 32-bit x87 `_ftol2_sse` fixes), Heaven D3D9 to **`245.42 FPS`**, and 3DMark 06 to **`41,214`**, with **60/60 (100%)** pixel-diff conformance and `0` WPF black lines. Meanwhile, `UpdateSubresource1` `CopyFlags` streaming boosts optional pure-`arm64` **Apple D3DMetal 4.0b4+** WinSAT DWM **`2.32×`** (`588,550 MB/s`), Heaven D3D9 **`4.26×`** (`230.98 FPS`), and 3DMark 06 **`1.89×`** (`33,882`).
- **Scalable MMU, Online TRIM/UNMAP & App Experience**: 5-level fine-grained shadow page-table locks, expanded 750 MB code cache, up to 64 vCPUs and 512 GiB guest RAM limits, AVX / AVX2 / FMA3 / F16C / BMI1 / BMI2 / XSAVE / FSGSBASE / RDRAND ISA support (`Haswell-noTSX` for Windows 7; opt-out via `VIM_WIN_NO_AVX=1`), in-engine vAPIC + Hyper-V enlightenments, QCOW2 `l2-cache-size=16M,refcount-cache-size=4M,discard=unmap,detect-zeroes=unmap` + `rotation_rate=1` (~2.70 GB/s sequential and 25.5k 4K IOPS in DiskSpd), Performance HUD (`⌘⌥P`), Offline Snapshots manager (`Actions → Snapshots…`), Full Screen Menu Bar toggle, Multiple Libraries support, and lifted UI CPU/RAM caps.

## Credits & Third-Party Licenses

Virtual Aero Glass is licensed under the [MIT License](LICENSE). It builds on upstream [VirtualIntelMacOnAppleSilicon](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon) (2.3 release by [nfzerox](https://github.com/nfzerox)), [AotianNeo/VirtualIntelMacOnAppleSilicon](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon) (for pioneering HVDBT, Legacy32/translator, and device breakthroughs as well as PR #66/#67/#71/#72 contributions), [Hybrid Hypervisor](Source/HybridHypervisor) by Sam Henri Gold, and these open source projects:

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
- [dashboard-icons](https://github.com/homarr-labs/dashboard-icons) (Apache License 2.0, Windows icons by [lammersbjorn](https://github.com/lammersbjorn)) provides the bundled Windows OS icons (Microsoft and Windows trademarks remain the property of Microsoft Corporation).

> [!IMPORTANT]
> **Apple D3DMetal Compliance & Non-Redistribution Notice**: Apple's `D3DMetal.framework` and its shader compiler libraries (`libmetalirconverter`, `libdxcompiler`, `libdxilconv`, `libdxccontainer`) from Apple's *Evaluation environment for Windows games* (4.0 beta 4 or later) are **proprietary Apple software**. Virtual Aero Glass **never** commits, bundles, redistributes, or automatically downloads any Apple D3DMetal binaries (enforced by automated packaging checks in `package-vag-runtime.py` and `build-windows-app.py`). Built-in open-source **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt)) is always the default; users who opt into the optional Apple D3DMetal backend must supply `D3DMetal.framework` directly under Apple's software license via **D3DMetal Setup…**. Apple, Metal, and macOS are trademarks of Apple Inc.
