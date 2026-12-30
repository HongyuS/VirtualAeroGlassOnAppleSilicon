# Virtual Aero Glass on Apple silicon

Run **Windows XP through Windows 11** on your Apple silicon Mac — fast, native, and with **no Rosetta 2**. Enjoy **Microsoft-signed Windows 11 drivers with UEFI Secure Boot and no Test Mode watermark**, real **Windows Vista & Windows 7 Aero Glass**, modern **3D games (DirectX 8–12, Vulkan 1.4, OpenGL)**, **one-click Windows installation**, **fast shared folders**, and **Windows 11 TPM 2.0** right out of the box.

<p align="center">
  <a href="https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases"><img width="250" src="Source/screenshots/assets/download.svg" alt="Download Virtual Aero Glass"></a>
</p>

Virtual Aero Glass is a community fork and is not affiliated with or endorsed by UTM / Turing Software, LLC, Red Hat, Inc., VirtualBuddy, Parallels Desktop, Microsoft, or Apple. Contributions are welcome!

## Related Apple Silicon Project

> [!TIP]
> Also check out [**AotianNeo/VirtualIntelMacOnAppleSilicon**](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon):
> - **Major speed breakthroughs**: Many of the CPU and translator speedups in Virtual Aero Glass were inspired by `AotianNeo`'s pioneering work on Hybrid Hypervisor.
> - **No Test Mode required on Windows 11**: Virtual Aero Glass now defaults to **Standard (Microsoft-Signed)** drivers with UEFI Secure Boot enabled on 64-bit Windows 11 — avoiding the Windows Test Mode watermark out of the box, with an optional switch to **High Performance (Test Mode)** for maximum DirectX 11 throughput and full Windows XP–10 support. `AotianNeo`'s fork remains a great lightweight alternative focused exclusively on modern Windows.

## Showcase

<p align="center">
  <a href="Source/screenshots/showcase_vista_sp2_aero.png"><img src="Source/screenshots/showcase_vista_sp2_aero.png" alt="Windows Vista SP2 — Real Aero Glass desktop" width="48%"></a>
  <a href="Source/screenshots/showcase_win7_sp1_aero.png"><img src="Source/screenshots/showcase_win7_sp1_aero.png" alt="Windows 7 SP1 — Real Aero Glass desktop (WEI 7.9)" width="48%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/showcase_win81_desktop.png"><img src="Source/screenshots/showcase_win81_desktop.png" alt="Windows 8.1 — Crisp Retina desktop with Z: shared folder" width="48%"></a>
  <a href="Source/screenshots/showcase_win10_1507.png"><img src="Source/screenshots/showcase_win10_1507.png" alt="Windows 10 1507 — Classic Windows 10 desktop" width="48%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/showcase_win10_22h2_ffxiv.png"><img src="Source/screenshots/showcase_win10_22h2_ffxiv.png" alt="Windows 10 22H2 — Final Fantasy XIV benchmark (DirectX 11)" width="48%"></a>
  <a href="Source/screenshots/showcase_win11_26h2_sottr_dx12.png"><img src="Source/screenshots/showcase_win11_26h2_sottr_dx12.png" alt="Windows 11 26H2 — Shadow of the Tomb Raider (DirectX 12)" width="48%"></a>
</p>
<p align="center">
  <a href="Source/screenshots/showcase_win11_26h2_wukong_dx12.png"><img src="Source/screenshots/showcase_win11_26h2_wukong_dx12.png" alt="Windows 11 26H2 — Black Myth: Wukong Benchmark (DirectX 12)" width="48%"></a>
  <a href="Source/screenshots/showcase_win11_26h2_gtav_dx12.png"><img src="Source/screenshots/showcase_win11_26h2_gtav_dx12.png" alt="Windows 11 26H2 — Grand Theft Auto V Enhanced (DirectX 12)" width="48%"></a>
</p>

> Want the full benchmark numbers and score screenshots? See [**docs/BENCHMARKS.md**](docs/BENCHMARKS.md).

## What Windows Versions Work?

| Windows Version | 64-bit / 32-bit | What Works |
|---|---|---|
| **Windows 11** *(24H2 / 26H2)* | 64-bit | **Standard (Microsoft-Signed) drivers + UEFI Secure Boot + no Test Mode watermark by default** · Built-in TPM 2.0 + fast NVMe storage · DirectX 8–11, Vulkan 1.4, OpenGL out of the box · **+ DirectX 12 & OpenGL 4.2** with optional Apple D3DMetal · Fast WHQL `Z:` shared folders · Optional switch to **High Performance (Test Mode)** for peak DirectX 11 speed |
| **Windows 10** *(1507–22H2)* | 64-bit & 32-bit | DirectX 8–11, Vulkan 1.4, OpenGL 2.1 out of the box · **+ DirectX 12 & OpenGL 4.2** on 22H2 with optional Apple D3DMetal · Fast `Z:` shared folders *(uses Test Mode drivers)* |
| **Windows 8 / 8.1** | 64-bit & 32-bit | DirectX 8–11, Vulkan 1.4, OpenGL 2.1 · Crisp Retina scaling · Fast `Z:` shared folders |
| **Windows 7 SP1** | 64-bit & 32-bit | **Real Aero Glass** (no hacks, Windows Experience Index **7.9**) · DirectX 8–11, Vulkan 1.4, OpenGL 2.1 · Fast `Z:` shared folders · Optional modern HTTPS fix |
| **Windows Vista SP2** | 64-bit & 32-bit | **Real Aero Glass** (WinSAT **5.9**) · DirectX 8–10 (+ DirectX 11 with Microsoft Platform Update) · `Z:` shared folders · Audio out of the box |
| **Windows XP SP3** | 32-bit | 2D display acceleration · Hands-free Express Install · `Z:` shared folders |

## How 3D Graphics & Driver Modes Work

Virtual Aero Glass handles **DirectX**, **Vulkan**, and **OpenGL** as separate pieces so you get hardware 3D right after install — with two selectable **DirectX backends** and (on 64-bit Windows 11) two selectable **driver modes**:

### DirectX Backend (Works in Both Driver Modes)

| DirectX Backend (in VM Settings) | DirectX | Vulkan *(always built-in)* | OpenGL *(Mesa Gallium WGL)* | macOS Required |
|---|---|---|---|---|
| **Built-in DXMT** *(default)* | **DirectX 8, 9, 10, 11** (Vista–Win11) | **Vulkan 1.4** via LunarG KosmicKrisp *(no MoltenVK)* | **OpenGL 2.1** via hardware Zink over Vulkan *(software fallback: 3.3)* | macOS 26 or 27 |
| **Optional Apple D3DMetal 4.0 beta 4+** *(bring your own)* | **DirectX 8–11 + DirectX 12** (Win10 22H2 & Win11) | **Vulkan 1.4** via LunarG KosmicKrisp | **OpenGL 4.2** via `OpenGLOn12` (runs on top of DirectX 12) | macOS 27+ |

### Windows Driver Mode (Windows 11 64-bit, Build 22000+)

| Driver Mode (Settings → Graphics) | Windows Versions | UEFI Secure Boot & Test Mode | 3D API Coverage & Trade-offs |
|---|---|---|---|
| **Standard (Microsoft-Signed)** *(default on new Win11 VMs)* | Windows 11 64-bit (`build 22000+`) | **UEFI Secure Boot ON**, **Test Mode OFF** (no desktop watermark) | Unmodified Microsoft-signed `viogpu3d.sys` & `viofs.sys` for DirectX 10–12 + hybrid user-mode DirectX 9, Vulkan 1.4, and OpenGL for standard desktop apps. Strictly signed (CIG) or Microsoft Store (UWP) apps use Microsoft-signed DirectX 10–12 only (and may fall back to GDI OpenGL 1.1). Heavy DirectX 11 games can run slightly slower than in High Performance mode; 32-bit OpenGL-on-D3D12 apps require built-in DXMT or High Performance mode. |
| **High Performance (Test Mode)** | Windows XP–11 (64-bit & 32-bit) | Secure Boot OFF, Windows Test Mode ON (desktop watermark) | Full multi-OS WDDM 1.0–2.2 & Aero Glass (Vista/Win7), maximum DirectX 11 throughput, and full desktop/Store DirectX 8–12, Vulkan 1.4, and OpenGL support. |

## Quick Start (3 Easy Steps)

1. **Download & install** `VirtualAeroGlass.dmg` (or `.zip`) from [Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases).
2. **Drop in any Windows ISO** (XP SP3 through Windows 11 26H2): the app recognizes your Windows version automatically, lets you pick a username and disk size, enables **Standard (Microsoft-Signed) drivers + UEFI Secure Boot** automatically for Windows 11, and installs Windows hands-free with a live preview (click **Take Over** anytime for manual control).
3. **Wait for the desktop**: drivers, shared folders (`Z:`), clipboard sync, and Aero Glass (on Vista/Win7) are installed automatically — no manual driver hunting required.
   - *Already have a VM?* Click **Actions → Install Guest Tools…** and run **`Setup.exe`** on the CD drive. On Windows 11, you can switch between **Standard (Microsoft-Signed)** and **High Performance (Test Mode)** anytime in **Settings → Graphics → Driver Mode** (and toggle **UEFI Secure Boot** under **Settings → Security** once Microsoft-signed drivers are active).
   - *Want DirectX 12 & OpenGL 4.2 on Windows 10/11?* On macOS 27+, open **Virtual Aero Glass → D3DMetal Setup…** to select your own copy of Apple's `D3DMetal.framework` (4.0 beta 4+), then switch **Settings → Graphics → DirectX Backend** to **Apple D3DMetal**.
   - *Need modern websites on Vista or Windows 7?* Turn on **Settings → Hardware → Network → Enable modern HTTPS**.

## Highlights

- **No Test Mode Watermark on Windows 11**: New 64-bit Windows 11 VMs boot with **UEFI Secure Boot** and **Standard (Microsoft-Signed)** graphics and VirtIO-FS drivers by default, while keeping hardware DirectX 8–12, Vulkan 1.4, and OpenGL available for standard desktop apps — and allowing one-click switching to **High Performance (Test Mode)** whenever you want peak DirectX 11 performance.
- **Hands-Free Windows Setup**: Works from Windows XP SP3 all the way to Windows 11 26H2, including optional automatic downloads of official Microsoft updates for Vista and Windows 7 (saved locally on your Mac, never bundled).
- **Smooth Display & Gaming Feel**: ProMotion up to 144 Hz, sharp Retina scaling, automatic window resizing, 3D mouse lock (`⌘⇧M`), 5-button mouse support, and a pinnable **FPS / Performance HUD** (`⌘⌥P`).
- **Fast Native Speed**: Translates modern x86/x64 Windows instructions directly to Apple silicon ARM64 (no Rosetta 2), supports up to 64 virtual CPU cores and 512 GB RAM, and uses fast NVMe disks on Windows 10/11.
- **Easy File Sharing (`Z:`) & Mac Integration**: Share any Mac folder into Windows as drive `Z:` (fast VirtIO-FS on Windows 7–11, automatic WebDAV on Vista/XP), copy/paste text and images across Mac and Windows, drag-and-drop files, pass through USB devices and Mac battery status, take offline snapshots, and move or resize VM disks anytime.

## Technical Docs

- [**Building from Source**](docs/BUILDING.md) — How to build the macOS app, host runtime, and Windows drivers yourself.
- [**Graphics & Architecture Deep Dive**](docs/ARCHITECTURE-WIN7-AERO.md) — WDDM 1.0–2.2 driver design, Aero Glass internals, DXMT / D3DMetal, Vulkan 1.4 (Venus + KosmicKrisp), OpenGL tiers, VirtIO-FS, and vTPM 2.0.
- [**Benchmarks & Comparisons**](docs/BENCHMARKS.md) — Full CPU, game, 3D, Vulkan, OpenGL, and shared-folder test results.
- [**DirectX Conformance Suite**](Source/probes/win7-d3d/conformance/README.md) — Automated pixel and API tests across Windows versions.
- [**CI, Signing & Notarization**](docs/CI-SIGNING.md) — Automated GitHub Actions builds and code-signing setup.

## FAQ

### Which Macs and macOS versions are supported?

Any **Apple silicon Mac** (M1 / M2 / M3 / M4 series) running **macOS 26 Tahoe** or **macOS 27 Golden Gate**. Built-in DirectX 8–11, Vulkan 1.4, and OpenGL work on both macOS 26 and macOS 27. Optional **Apple D3DMetal 4.0 beta 4+** (for DirectX 12 and OpenGL 4.2) requires **macOS 27** or newer.

### Does Windows 11 require Windows Test Mode?

No. New 64-bit **Windows 11** (`build 22000+`) VMs default to **Standard (Microsoft-Signed)** graphics (`viogpu3d.sys`) and shared-folder (`viofs.sys`) drivers with **UEFI Secure Boot enabled** and **Test Mode disabled** (no desktop watermark). Both built-in **DXMT** and optional **Apple D3DMetal 4.0 beta 4+** work in Standard mode, alongside hardware DirectX 9, Vulkan 1.4, and OpenGL support for standard desktop apps. You can switch an existing Windows 11 VM between **Standard (Microsoft-Signed)** and **High Performance (Test Mode)** anytime in **Settings → Graphics → Driver Mode**. Windows XP through Windows 10 (and 32-bit guests) continue to use the Test Mode multi-OS driver track.

### How fast is it?

On an Apple M4 Max (`12 vCPU / 24 GB RAM`):
- **Windows 11 26H2**: Cinebench R23 **`13,725` MT / `1,251` ST**, *Shadow of the Tomb Raider* DX12 **`110–114 FPS`**, *GTA V Enhanced* (`2880×1620` High, DX12) **`114–128 FPS`**, *Black Myth: Wukong* Benchmark (`1080p High`, DX12) **`45 FPS`**, *Final Fantasy XIV* (`1080p High`, built-in DXMT) **`71–75 FPS`**, Unigine Superposition (`1080p Medium`, built-in DXMT) **`162–166 FPS`**.
- **Windows 7 SP1**: Windows Experience Index **`7.9`**, 3DMark 11 **`P26,379`**, 3DMark Vantage **`P74,211`**, Unigine Heaven **`108.9 FPS`**, and `Z:` shared-folder reads up to **`95.5k IOPS`**.

Full numbers and settings are in [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

### Something crashed or isn't working — what should I do?

1. Check **Virtual Aero Glass → Check for Updates…** (or [Releases](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/releases)) and temporarily disable macOS injection tweaks such as [Ammonia](https://github.com/CoreBedtime/ammonia).
2. [Open a GitHub issue](https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon/issues?q=is%3Aissue) with what happened, a screenshot, and the zip file from **Settings → Export Diagnostics**.

## Credits & Third-Party Licenses

Virtual Aero Glass is licensed under the [MIT License](LICENSE), created by [Hongyu Shi](https://github.com/HongyuS) with direct contributions from [AotianNeo](https://github.com/AotianNeo) and [Spencer Maqa](https://github.com/maqa588). It builds on upstream [VirtualIntelMacOnAppleSilicon](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon) (by [nfzerox](https://github.com/nfzerox)), [Hybrid Hypervisor](Source/HybridHypervisor) (by [Sam Henri Gold](https://github.com/samhenrigold)), [AotianNeo/VirtualIntelMacOnAppleSilicon](https://github.com/AotianNeo/VirtualIntelMacOnAppleSilicon), Daniel ([yang05051](https://github.com/yang05051/VirtualIntelMacOnAppleSilicon)), Ry ([Ry6000](https://github.com/Ry6000/VirtualIntelMacOnAppleSilicon)), [timi2506](https://github.com/timi2506/VirtualIntelMacOnAppleSilicon), [netsflex](https://github.com/netsflex/Virtualx86onAppleSilicon), and upstream contributors [Dan Chapman](https://github.com/dantchapman), [Damon Lu](https://github.com/WhatDamon), [nyg](https://github.com/nyg), [UrkiMimi](https://github.com/UrkiMimi), [Brad Laue](https://github.com/brad-x), [Ely Wright](https://github.com/KiwiOnGit), [Nihaal Sharma](https://github.com/neon443), [Zach Bennoui](https://github.com/ZachB100), and [いえなが](https://github.com/ienaga045), along with these open-source projects (complete notices in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)):

- [QEMU](https://www.qemu.org) (GPL-2.0) provides x86 / x86_64 emulation, virtual devices, TPM emulator backend, and in-process macOS `virtio-fs-pci` alongside Hybrid Hypervisor.
- [Hybrid Hypervisor](Source/HybridHypervisor) (MIT), invented by Sam Henri Gold, powers the dynamic binary translation engine on Apple silicon.
- [Zydis](https://github.com/zyantific/zydis) (`v4.1.1`, MIT, minimal decoder mode) provides Intel-SDM-exact fallback instruction decoding in Hybrid Hypervisor.
- [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer) ([utmapp fork](https://github.com/utmapp/virglrenderer), MIT) bridges VirtIO-GPU Neptune and Venus 3D commands from Windows to host Metal backends.
- [DXMT](https://github.com/3Shain/dxmt) (`v0.81`, LGPL-2.1-or-later, Copyright Feifan He / CodeWeavers), [utmapp/dxmt](https://github.com/utmapp/dxmt) (LGPL-2.1-or-later), and the dedicated native fork [HongyuS/dxmt](https://github.com/HongyuS/dxmt) (`neptune` branch, LGPL-2.1-or-later) translate Direct3D 10/11 (and `D3D8`/`D3D9Ex`-on-`D3D11`) onto Apple Metal as dynamically linked `libdxmt-native.dylib`.
- [KosmicKrisp](https://github.com/LunarG/KosmicKrisp) (LunarG Vulkan SDK `1.4.370.0`, MIT, [`Mesa-LICENSE.txt`](Source/vendor/licenses/Mesa-LICENSE.txt)) provides native macOS Metal Vulkan 1.4 (`libvulkan_kosmickrisp.dylib`) for host Venus without MoltenVK.
- [Khronos Vulkan-Loader](https://github.com/KhronosGroup/Vulkan-Loader) & [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) (`1.4.370.0`, Apache-2.0) provide the guest `vulkan-1.dll` loader bundled in `VirtualAeroGlassTools.iso`.
- [d3dmetal-native](https://github.com/utmapp/d3dmetal-native) (MIT, Copyright Turing Software LLC / UTM) provides the open-source pure-`arm64` bridge shim (`libd3dmetal-native.dylib`) for the optional Apple D3DMetal backend.
- [viogpu-wddm](https://github.com/utmapp/viogpu-wddm) (BSD-2-Clause, Red Hat, Inc. and contributors; unmodified Microsoft WHCP-signed `v0.6` Windows 11 binaries published and EV-signed by **Turing Software, LLC / UTM**) and [Mesa](https://github.com/utmapp/mesa) (`neptune` / `triton` / `venus` / `OpenGLOn12` / `zink` / `softpipe`, MIT) power the multi-OS Windows WDDM, Vulkan 1.4, and tiered OpenGL drivers.
- [swtpm](https://github.com/stefanberger/swtpm) (`v0.10.2`, BSD-3-Clause) and [libtpms](https://github.com/stefanberger/libtpms) (`v0.10.3`, BSD-3-Clause) provide local out-of-process vTPM 2.0 emulation for Windows 11.
- [ANGLE](https://chromium.googlesource.com/angle/angle) (BSD-3-Clause) and [libepoxy](https://github.com/anholt/libepoxy) (MIT, [utmapp forks](https://github.com/utmapp)) provide host OpenGL ES / EGL interop for `virglrenderer`.
- [EDK II](https://github.com/tianocore/edk2) (BSD-2-Clause-Patent) provides UEFI OVMF firmware alongside SeaBIOS and the 2011 Microsoft UEFI Secure Boot CA certificates (`OvmfPkg/EnrollDefaultKeys/AuthData.c`), paired with Microsoft's public 2023 UEFI Secure Boot CA certificates ([microsoft/secureboot_objects](https://github.com/microsoft/secureboot_objects)).
- [UTM](https://github.com/utmapp/UTM) provides references for VirtIO-GPU/DXMT/D3DMetal graphics, networking, and USB integration on macOS.
- [libusb](https://libusb.info) (LGPL-2.1) and [usbredir](https://www.spice-space.org/usbredir.html) (LGPL-2.1) provide USB capture and redirection.
- [YY-Thunks](https://github.com/Chuyu-Team/YY-Thunks) (`v1.2.3`, MIT) provides Windows XP / Vista / 7 ABI thunks for statically linked guest tools.
- **WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos** ([github.com/winfsp/winfsp](https://github.com/winfsp/winfsp), GPLv3 + [WinFsp FLOSS License Exception](https://github.com/winfsp/winfsp/blob/master/License.txt)): redistributed as the unmodified official signed MSI inside `VirtualAeroGlassTools.iso` alongside BSD-3-Clause `viofs.sys` and `virtiofs.exe` ([virtio-win/kvm-guest-drivers-windows](https://github.com/virtio-win/kvm-guest-drivers-windows), including unmodified Microsoft WHQL-signed `virtio-win` `0.1.302-1` binaries published by **Red Hat, Inc.**).
