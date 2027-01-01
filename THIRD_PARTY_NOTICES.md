# Third-Party Software Notices and Licenses

Virtual Aero Glass (`Virtual Aero Glass.app`, `vag-agent.exe`, `Setup.exe`, and host tooling) is licensed under the **MIT License** (see [LICENSE](LICENSE)). Virtual Aero Glass is an independent community project and is not affiliated with or endorsed by Red Hat, Inc., Turing Software, LLC, UTM, Microsoft Corporation, or Apple Inc. The application packages and interoperates with the following third-party software, each governed by its respective license. Pinned upstream commits and checksums are tracked in [`Source/vendor/upstream-sources.json`](Source/vendor/upstream-sources.json).

---

## WinFsp (Windows File System Proxy)

> **WinFsp - Windows File System Proxy, Copyright (C) Bill Zissimopoulos**  
> Source & releases: <https://github.com/winfsp/winfsp>

- **License**: GNU General Public License v3.0 with the [WinFsp FLOSS License Exception](https://github.com/winfsp/winfsp/blob/master/License.txt)
- **Usage & Compliance**:
  - `VirtualAeroGlassTools.iso` redistributes the **unmodified official signed WinFsp v2.2 MSI** (`winfsp-2.2.26323.msi`), verified by pinned SHA-256 at build time.
  - Guest `virtiofs.exe` (BSD-3-Clause, OSI-approved) dynamically links against `winfsp-x64.dll` / `winfsp-x86.dll` under the WinFsp FLOSS License Exception.

---

## virtio-win (`kvm-guest-drivers-windows`) & `viogpu-wddm`

- **Sources**:
  - <https://github.com/virtio-win/kvm-guest-drivers-windows>
  - <https://fedorapeople.org/groups/virt/virtio-win/direct-downloads/>
  - <https://github.com/utmapp/viogpu-wddm>
- **Licenses**:
  - `kvm-guest-drivers-windows` / Fedora `virtio-win`: BSD-3-Clause (Red Hat, Inc. and contributors; see [`Source/vendor/licenses/virtio-win-LICENSE.txt`](Source/vendor/licenses/virtio-win-LICENSE.txt))
  - `utmapp/viogpu-wddm`: BSD-2-Clause (Red Hat, Inc. and contributors; see [`Source/vendor/licenses/viogpu-wddm-LICENSE.txt`](Source/vendor/licenses/viogpu-wddm-LICENSE.txt))
- **Usage**:
  - **Standard (Microsoft-Signed) Mode (64-bit Windows 11, Build 22000+ — UEFI Secure Boot compatible)**: `VirtualAeroGlassTools.iso` redistributes two unmodified upstream Microsoft-signed driver packages under `drivers/wddm-signed-x64/` and `drivers/viofs-signed-x64/`, verified file-by-file against pinned SHA-256 digests and WHCP PKCS#7 catalog chains at build time, with full upstream license texts included in `LICENSES/` inside the ISO and in `Contents/Resources/Licenses/` inside the macOS app bundle:
    - **VirtIO-GPU 3D WDDM (`viogpu3d` `100.6.101.58000`)**: unmodified official `v0.6` binary release (`viogpu3d-x64-signed.zip`) published and EV-signed by **Turing Software, LLC (UTM)** and Microsoft WHCP–signed, built from BSD-2-Clause `utmapp/viogpu-wddm@d25bb08c4a` (`viogpu3d.sys`, `vgpusrv.exe`, `viogpuap.exe`) and MIT `utmapp/mesa@68b837cda8` (`neptune_umd{,_x86}.dll`, `vulkan_virtio.dll`).
    - **VirtIO-FS (`viofs` `100.103.104.30200`)**: unmodified official `virtio-win` `0.1.302-1` (`viofs/w11/amd64/viofs.{sys,inf,cat}`) binary package published by **Red Hat, Inc. / Fedora `virtio-win`** and Microsoft WHQL–signed, built from BSD-3-Clause `virtio-win/kvm-guest-drivers-windows`.
    - **Co-staged User-Mode ICDs (D3D9 / Vulkan / OpenGL) & Mode Trade-offs**: While keeping Microsoft WHCP–signed `viogpu3d.sys` (`v100.6.101.58000`) and `UserModeDriverName` slots 1–3 (WHCP `neptune_umd{,_x86}.dll` for D3D10/11/12) strictly untouched so UEFI Secure Boot stays ON with `testsigning` OFF, Guest Tools stages Virtual Aero Glass's user-mode graphics ICDs under `%ProgramFiles%\Virtual Aero Glass\umd\`:
      1. **D3D9 UMD (slot 0 only)**: `vag_d3d9_umd{,_x86}.dll` (Mesa Triton D3D8/D3D9/D3D9Ex-on-D3D11).
      2. **Vulkan 1.4 ICD (x64 & x86 WoW64)**: `vag_vulkan_virtio{,_x86}.dll` + `vag_virtio_icd{,_x86}.json` (Mesa Venus with DXGI keyed-mutex WSI and Vulkan 1.1->1.2+ feature fix), deduplicating the adapter's `VulkanDriverName` entry so `vulkan-1.dll` exposes strictly one physical device.
      3. **OpenGL ICD (x64 & x86 WoW64)**: `gl64\vag_gallium_wgl.dll` + unmodified Microsoft-signed Windows SDK `gl64\dxil.dll` and `gl86\vag_gallium_wgl_x86.dll` + unmodified Microsoft-signed Windows SDK `gl86\dxil.dll` (Mesa Gallium WGL `OpenGLOn12` / `softpipe`; see *Proprietary Third-Party Software Non-Redistribution Boundaries* below regarding Windows SDK `dxil.dll`).
      - **Known trade-offs vs. High Performance (Test Mode)**: (1) processes enforcing strict Code Integrity Guard (CIG / Microsoft-signed-only binary policy, e.g. UWP/Store/protected processes) use WHCP D3D10/11/12 and may reject non-WHQL user-mode D3D9/OpenGL/Vulkan ICDs (falling back to Windows GDI Generic 1.1 for OpenGL); (2) heavy DX11 workloads are slower than High Performance (Test Mode) because upstream WHCP `neptune_umd.dll` `v0.6` lacks VAG's D3D11 ring staging, deferred InputLayout/VS caching, and `UpdateSubresource1` `copy_flags`; (3) under Apple D3DMetal, upstream WHCP `neptune_umd.dll` reports D3D12 `UMA=TRUE`. Windows 10 (builds `< 22000`) is unsupported on the Microsoft-signed mode because upstream `viogpu3d.sys` `v0.6` requires Windows 11 WDDM paging semantics (`PagingBufferSegmentId = 0`).
  - **High Performance (Test Mode) (Windows Vista–Windows 11)**: Windows guest VirtIO-FS kernel driver (`viofs.sys`) and resident user-mode service (`virtiofs.exe` / `virtiofs-x86.exe`, shared by both driver modes) built from pinned upstream source with Virtual Aero Glass patches (`Source/vendor/patches/kvm-guest-drivers-viofs-win7.patch`), plus WDDM 1.0–2.2 kernel-mode graphics driver (`viogpu3d.sys`) and utilities (`viogpuap.exe`, `vgpusrv.exe`) built with `Source/vendor/patches/viogpu-wddm-win7-wddm11.patch`. *(Windows XP SP3 x86 does not use `viogpu3d.sys`, `viofs.sys`, or Windows Test Mode; it uses Virtual Aero Glass's own MIT-licensed XPDM graphics and Neptune transport drivers.)*

---

## QEMU

- **Source**: <https://gitlab.com/qemu-project/qemu>
- **License**: GNU General Public License v2.0
- **Usage**: Vendored out-of-process emulator (`qemu-system-x86_64`, `qemu-img`) including the in-process macOS `virtio-fs-pci` device (`Source/vendor/qemu/hw/virtio/virtio-fs*.{c,h}`) and TPM emulator backend (`--enable-tpm`). Communicates with the MIT-licensed macOS host app solely over QMP and Unix domain sockets. QEMU is strictly kept free of Apache-2.0 OpenSSL (`libcrypto`/`libssl`) and `libtpms` linkage.

---

## swtpm & libtpms

- **Sources**:
  - `swtpm` (`v0.10.2`): <https://github.com/stefanberger/swtpm>
  - `libtpms` (`v0.10.3`): <https://github.com/stefanberger/libtpms>
- **License**: BSD-3-Clause
- **Usage**: Local out-of-process virtual TPM 2.0 emulator (`Contents/Resources/Runtime/libexec/swtpm`, statically linking TPM 2.0-only `libtpms`) enabling native Windows 11 UEFI + TPM 2.0 boot and installation without cloud or external host daemons. Communicates with QEMU strictly over a per-VM Unix domain socket.

---

## DXMT Neptune

- **Source**: <https://github.com/HongyuS/dxmt> (fork of [3Shain/dxmt](https://github.com/3Shain/dxmt) and [utmapp/dxmt](https://github.com/utmapp/dxmt))
- **License**: GNU Lesser General Public License v2.1 (or later), Copyright Feifan He / CodeWeavers and contributors
- **Usage**: Native Apple Silicon Metal 3.x Direct3D 10/11 & DXGI graphics backend dynamically loaded as `libdxmt-native.dylib`.

---

## d3dmetal-native

- **Source**: <https://github.com/utmapp/d3dmetal-native>
- **License**: MIT License, Copyright Turing Software LLC / UTM
- **Usage**: Open-source pure-`arm64` bridge shim (`libd3dmetal-native.dylib`, built with `Source/vendor/patches/d3dmetal-native-arm64-d3dm4.patch`) that dynamically loads a user-supplied Apple `D3DMetal.framework` when opted in via **D3DMetal Setup…**.

---

## KosmicKrisp (Mesa Vulkan-on-Metal ICD)

- **Source**: <https://github.com/LunarG/KosmicKrisp> (LunarG Vulkan SDK `1.4.370.0`, upstream Mesa)
- **License**: MIT License (full notice bundled in [`Source/vendor/licenses/Mesa-LICENSE.txt`](Source/vendor/licenses/Mesa-LICENSE.txt))
- **Usage**: Native macOS Metal Vulkan 1.4 ICD (`libvulkan_kosmickrisp.dylib`), SHA-256 verified at build time and bundled into the host runtime to power guest Vulkan 1.4 via `virglrenderer` Venus with zero MoltenVK dependency.

---

## Khronos Vulkan-Loader & Vulkan-Headers

- **Sources**:
  - `Vulkan-Loader` (`vulkan-sdk-1.4.370.0`): <https://github.com/KhronosGroup/Vulkan-Loader>
  - `Vulkan-Headers` (`vulkan-sdk-1.4.370.0`): <https://github.com/KhronosGroup/Vulkan-Headers>
- **License**: Apache License 2.0
- **Usage**: Official Windows Vulkan ICD loader (`vulkan-1.dll`, x64 and x86) built from pinned source with static CRT linkage and bundled inside `VirtualAeroGlassTools.iso` (installed without downgrading any newer existing system loader).

---

## Mesa (`neptune` / `triton` / `venus` / `zink` / `d3d12` / `OpenGLOn12` / `softpipe`)

- **Source**: <https://github.com/utmapp/mesa> (fork of <https://gitlab.freedesktop.org/mesa/mesa>)
- **License**: MIT License (see [`Source/vendor/licenses/Mesa-LICENSE.txt`](Source/vendor/licenses/Mesa-LICENSE.txt))
- **Usage**: Built with `Source/vendor/patches/mesa-triton-win7-ddi.patch` into the Windows guest graphics user-mode drivers (x64 & x86):
  - `neptune_umd.dll` / `neptune_umd_x86.dll` — Triton D3D8/D3D9Ex-on-D3D11, D3D10/10.1, D3D11, and D3D12 (DDI 0075/0082) user-mode driver.
  - `vulkan_virtio.dll` / `vulkan_virtio_x86.dll` — VirtIO Venus Vulkan 1.4 ICD with DXGI keyed-mutex WSI (Win10/11) and GDI WSI (Win7/8).
  - `libgallium_wgl.dll` / `libgallium_wgl_x86.dll` — Unified tiered Gallium WGL OpenGL ICD supporting `OpenGLOn12` (OpenGL 4.2 on Win10/11 with D3D12), hardware `Zink` over Venus (OpenGL 2.1 on Win7–Win11), and `softpipe` (OpenGL 3.3 software fallback).

---

## virglrenderer, libepoxy, ANGLE

- **virglrenderer**: <https://github.com/utmapp/virglrenderer> (fork of <https://gitlab.freedesktop.org/virgl/virglrenderer>), **MIT License** — out-of-process VirtIO-GPU 3D server (`virgl_render_server`, `libvirglrenderer.1.dylib`) with Neptune and Venus contexts (`Source/vendor/patches/virglrenderer-metal-shared-shm.patch`).
- **libepoxy**: <https://github.com/utmapp/libepoxy> (fork of <https://github.com/anholt/libepoxy>), **MIT License** — OpenGL/EGL function pointer dispatch.
- **ANGLE**: <https://github.com/utmapp/WebKit> (`Source/ThirdParty/ANGLE`, upstream <https://chromium.googlesource.com/angle/angle>), **BSD-3-Clause License** — host OpenGL ES / EGL translation (`Source/vendor/patches/webkit-angle-dylib-loader.patch`).

---

## Zydis

- **Source**: <https://github.com/zyantific/zydis> (`v4.1.1`)
- **License**: MIT License
- **Usage**: Vendored minimal x86/x86_64 instruction decoder used by Hybrid Hypervisor (`Source/HybridHypervisor`).

---

## EDK II (OVMF) & Microsoft Public UEFI Secure Boot CA Certificates

- **Sources**:
  - <https://github.com/tianocore/edk2> (TianoCore EDK II OVMF firmware & `OvmfPkg/EnrollDefaultKeys/AuthData.c`, Copyright (C) 2014–2019 Red Hat, Inc.)
  - <https://github.com/microsoft/secureboot_objects> (Microsoft Corporation public 2023 UEFI Secure Boot CA X.509 certificates)
- **License**: BSD-2-Clause-Patent (EDK II); public X.509 CA certificates published by Microsoft Corporation for UEFI Secure Boot enrollment
- **Usage**: Bundled UEFI firmware images (`OVMF_CODE.fd`, `OVMF_VARS.fd`, SHA-256 verified against `BuildReceipt.plist`) for modern Windows UEFI booting, and host-side Secure Boot key enrollment in [`Source/VirtualIntelMac/VIMWindowsOVMFSecureBoot.h`](Source/VirtualIntelMac/VIMWindowsOVMFSecureBoot.h) (enrolling Microsoft's 2011 and 2023 KEK / Windows Production PCA / UEFI CA / Option ROM CA certificates into per-VM `OVMF_VARS.fd`).

---

## libusb & usbredir

- **libusb**: <https://libusb.info> — **GNU Lesser General Public License v2.1 (or later)** (`Source/vendor/patches/libusb-darwin-cancel-bulk-stream.patch`)
- **usbredir**: <https://www.spice-space.org/usbredir.html> — **GNU Lesser General Public License v2.1 (or later)**
- `qemu-system-x86_64` statically links libusb and the usbredir parser for USB passthrough (`usb-redir`). The macOS USB helper, when included, statically links libusb, the usbredir parser and the usbredir host library.
- Every app with the runtime includes `libusb-LGPL-2.1.txt`, `usbredir-LGPL-2.1.txt`, `QEMU-GPL-2.0.txt`, and `THIRD_PARTY_NOTICES.md` under `Contents/Resources/Licenses/`, including ad-hoc builds without the helper.
- Corresponding source code for every release (including QEMU, libusb, usbredir, patches, and build/relinking scripts) is published at <https://github.com/HongyuS/VirtualAeroGlassOnAppleSilicon> under the matching release tag. The libusb sources are in `libusb/` inside `Source/vendor/qemu-dependency-sources.tar.gz`, with patches in `Source/vendor/patches/libusb-*.patch`. The usbredir, QEMU and helper sources are in `Source/vendor/usbredir/`, `Source/vendor/qemu/` and `Source/USBHelper/`.
- To relink with modified libraries, run `python3 Source/scripts/build_usb_deps.py --rebuild` (update `Source/vendor/qemu-dependency-sources.sha256` if replacing the source archive), then rebuild QEMU with `python3 Source/scripts/build-host-runtime.py --component qemu` and package the app and helper with `python3 Source/scripts/build-app --signing-identity local`. See [LGPL 2.1, section 6](https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html) and [GPL 2.0, sections 1–3](https://www.gnu.org/licenses/old-licenses/gpl-2.0.html) for distribution and relinking terms.

---

## YY-Thunks

- **Source**: <https://github.com/Chuyu-Team/YY-Thunks> (`v1.2.3`)
- **License**: MIT License
- **Usage**: Windows XP SP3 / Vista / Windows 7 SP1 ABI compatibility thunks for statically linked guest user-mode binaries (`vag-agent`, `Setup.exe`, `d3dprobe`).

---

## dashboard-icons

- **Source**: <https://github.com/homarr-labs/dashboard-icons> (Windows icons by [lammersbjorn](https://github.com/lammersbjorn))
- **License**: Apache License 2.0
- **Usage**: Bundled Windows OS artwork in the VM library and creation wizard. Microsoft and Windows trademarks remain the property of Microsoft Corporation.

---

## Wine Direct3D Test Suite (Developer Conformance Only — Not Bundled)

- **Source**: <https://github.com/wine-mirror/wine> (`wine-11.0`)
- **License**: GNU Lesser General Public License v2.1 (or later)
- **Usage**: Fetched on demand by `Source/scripts/build-wine-dx-tests.py` for developer Direct3D/DXGI conformance testing only; never committed to the repository or bundled in releases.

---

## Proprietary Third-Party Software Non-Redistribution Boundaries

1. **Microsoft Windows Updates (`.msu` / `.cab`)**: Distributed release artifacts (`VirtualAeroGlass.dmg`, `VirtualAeroGlass.zip`, and `VirtualAeroGlassTools.iso`) strictly contain **no** proprietary Microsoft `.msu` or `.cab` update binaries. `Source/support/windows-updates-catalog.json` stores public catalog metadata only; users' Macs download verified `.msu` files directly from official Microsoft Update Catalog HTTPS servers into their local `UpdatesCache/` during local VM setup.
2. **Apple D3DMetal (`D3DMetal.framework`)**: Apple's `D3DMetal.framework` and its shader compiler libraries (`libmetalirconverter`, `libdxcompiler`, `libdxilconv`, `libdxccontainer`) are proprietary Apple software and are **never** committed, bundled, redistributed, or automatically downloaded (enforced by automated packaging checks). Built-in open-source DXMT Neptune is always the default; users who opt into Apple D3DMetal supply `D3DMetal.framework` locally under Apple's license via **D3DMetal Setup…**.
3. **Microsoft Windows SDK `dxil.dll`**: On Windows 10/11 driver builds, `build-win7-drivers.ps1` stages the unmodified Microsoft-signed Windows SDK `dxil.dll` (required by Windows D3D12 / Mesa `OpenGLOn12` DXIL signing validation) with Microsoft's original Authenticode signature intact and never re-signed.
