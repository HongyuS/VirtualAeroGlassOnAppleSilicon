# Multi-OS Windows Graphics & Aero Glass Architecture

This document summarizes the key architectural mechanisms powering **Virtual Aero Glass** across Windows XP SP3 through Windows 11 26H2 on Apple silicon — including **native Windows XP SP3 XPDM DirectDraw and Direct3D from the original API through D3D9 (SM2.0 & SM3.0/HDR)**, **dual-track Microsoft-signed (WHCP) Windows 11 drivers with UEFI Secure Boot**, **zero-hack Windows Vista WDDM 1.0 & Windows 7 SP1 WDDM 1.1 Aero Glass**, **Direct3D 8–12**, **Vulkan 1.4**, **tiered OpenGL**, **VirtIO-FS shared folders**, and **local vTPM 2.0** over `HybridHypervisor`, `QEMU`, `virglrenderer`, built-in **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt) @ [2c2ebf1](https://github.com/HongyuS/dxmt/commit/2c2ebf19cd02d405d7bd72c88c76216425544155)), **KosmicKrisp**, optional pure-`arm64` user-supplied **Apple D3DMetal 4.0 beta 4+**, and **Metal**.

---

## 1. End-to-End Multi-API Graphics & Compositing Data Path

```text
Windows Guest (XP SP3 x86 -> Vista SP2 -> Win7 SP1 -> Win8/8.1 -> Win10 -> Win11 26H2)
  ├── DWM (Aero Glass on Vista WDDM 1.0 & Win7 WDDM 1.1; Modern DWM on Win8–Win11)
  ├── Direct3D 8 / 9Ex / 10 / 10.1 / 11 / 12 Apps (x64 & x86 WoW64)
  │     └── neptune_umd.dll / neptune_umd_x86.dll (Mesa Triton + D3D9Ex-on-D3D11 + D3D12 DDI 0075/0082)
  ├── Vulkan 1.4 Apps (Win7–Win11, x64 & x86 WoW64)
  │     └── vulkan-1.dll (Khronos) -> vulkan_virtio{,_x86}.dll (Mesa Venus + DXGI / GDI WSI)
  ├── OpenGL Apps (Win7–Win11, x64 & x86 WoW64)
  │     └── libgallium_wgl{,_x86}.dll (Tiered: OpenGLOn12 4.2 -> Zink 2.1 over Venus -> softpipe 3.3)
  │           │
  │           ▼  VirtIO-GPU 3D commands (Neptune capset + Venus capset) & shared blobs
  ├── viogpu3d.sys (WDDM 1.0 / 1.1 / 1.2 / 1.3 / 2.2 KMD, Vista–Win11)
  │     │
  └── [Windows XP SP3 x86 Native XPDM Path]
        ├── System ddraw.dll / d3dim700.dll / d3d8.dll / d3d9.dll (no app-local DLLs)
        │     └── vagdisp.dll (vagdd.c DDI/DP2 + vag_triton_bridge.cpp/triton9 + vagnptring.c)
        └── vagvbe.sys (XPDM video miniport, Neptune IOCTL ring transport)
              │  VirtIO-GPU PCI BAR / high_direct hostmem + VidPn / XPDM scanout
              ▼
macOS Host (pure arm64, zero Rosetta 2)
  ├── QEMU (virtio-vga-gl, blob=true, venus=true, in-process virtio-fs-pci, swtpm vTPM 2.0, phase-locked ns timer)
  │     ├── virgl_render_server
  │     │     ├── Neptune: NPT_BACKEND=dxmt -> libdxmt-native.dylib [HongyuS/dxmt neptune, built-in default]
  │     │     │        or  NPT_BACKEND=d3dmetal -> libd3dmetal-native.dylib [MIT] -> user Apple D3DMetal 4.0b4+
  │     │     └── Venus:   VKR_VULKAN_LIBRARY -> libvulkan_kosmickrisp.dylib [LunarG KosmicKrisp MIT on Metal]
  │     └── Linear Metal shared-memory scanout export (VIRGL_RESOURCE_FD_SHM)
  └── Virtual Aero Glass.app (VIMDisplayConnection -> VIMMetalView CAMetalLayer)
```

---

## 2. Multi-OS WDDM & XPDM Driver Tracks (XP through WDDM 2.2)

`build-win7-drivers.ps1` compiles and signs dedicated driver packages for each Windows WDDM generation from a unified `viogpu-wddm` + `mesa` source base; Windows XP SP3 (x86) ships a dedicated native XPDM 2D/3D driver package built with WDK 7.1 (`xpnpt.inf`, `xpnpt.cat`, `vagvbe.sys`, `vagdisp.dll`, `xpnpt.sys`, `vaggl.dll`, `vagd3d9.dll`, `vagxpdisplay.exe`, and `app-local/*.dll`):

| Windows Track | Driver Model | Direct3D | Vulkan 1.4 | OpenGL | Notes |
|---|---|---|---|---|---|
| **Windows XP SP3 (x86)** | **XPDM 3D** (`vagvbe.sys` + `vagdisp.dll`) | DirectDraw and Direct3D from the original API through D3D9 (validated paths, including SM2.0 and SM3.0/HDR) | — | System ICD, OpenGL 1.1–1.5 (tested) | Native system `ddraw`/`d3d8`/`d3d9` → DP2/Triton9 → Neptune ring → DXMT Metal; LBA 2048 sparse FAT32 pre-format; `Setup.exe` & `vag-agent-x86.exe` linked with `YY-Thunks` |
| **Windows Vista SP2 (x64 & x86)** | **WDDM 1.0** (`8.17.1.*`) | D3D8 / 9Ex / 10.0 (+ 10.1 / 11 with Platform Update) | — | Software / GDI | Genuine frosted Aero Glass (`WinSAT 5.9`); VRAM clamped `<= 2 GiB` to prevent WDDM 1.0 WinSAT 4 GiB wrap; `usb-audio` default |
| **Windows 7 SP1 (x64 & x86)** | **WDDM 1.1** (`1105`, `8.17.1.*`) | D3D8 / 9Ex / 10.0 / 10.1 / 11 | Venus (GDI WSI) | Zink 2.1 / softpipe 3.3 | Zero-hack Aero Glass (`DxgkDdiRenderKm`, `WinSAT 7.9`); VirtIO-FS (`Z:`) + optional Modern HTTPS TLS 1.2 |
| **Windows 8.0 / 8.1 (x64 & x86)** | **WDDM 1.2 / 1.3** (`100.6.101.*`) | D3D8 / 9Ex / 10 / 10.1 / 11 | Venus (GDI WSI) | Zink 2.1 / softpipe 3.3 | Native DWM composition, Retina DPI scaling, VirtIO-FS (`Z:`) |
| **Windows 10 (1507–22H2, x64 & x86)** | **WDDM 2.2** (`GpuMmu`, `100.6.101.*`) | D3D8–11 (DXMT) · **+ D3D12 FL 12_0 / SM 6_5** (D3DMetal) | Venus (DXGI WSI) | **OpenGLOn12 4.2** (when D3D12 enabled) / Zink 2.1 (over Venus) | `nvme` default on x64; D3D12 DDI 0075/0082 support |
| **Windows 11 (24H2 / 26H2, x64)** | **Dual-Track WDDM 2.2** — Standard (Microsoft-Signed WHCP, `100.6.101.58000`, default) or High Performance (Test Mode, `100.6.101.*`) | D3D8–11 (DXMT) · **+ D3D12 FL 12_1 / SM 6_6** (D3DMetal) | Venus (DXGI WSI) | **OpenGLOn12 4.2** (when D3D12 enabled) / Zink 2.1 (over Venus) | UEFI Secure Boot + local `swtpm` vTPM 2.0 + `nvme` + Raptor Lake non-AVX-512 ISA; Standard mode requires `build >= 22000` and pairs WHCP `viogpu3d.sys` / `viofs.sys` with hybrid user-mode ICDs |

### Dual-Track Windows 11 WHCP Drivers, UEFI Secure Boot & Hybrid User-Mode ICDs

On 64-bit Windows 11 (`build >= 22000`), `VirtualAeroGlassTools.iso` ships both **Standard (Microsoft-Signed)** (`signed` track, default for new VMs) and **High Performance (Test Mode)** (`custom` track), switchable without reinstalling Windows:

1. **Unmodified WHCP Kernel Drivers & Catalog Integrity**:
   - Graphics: unmodified Microsoft WHCP-signed `viogpu3d.sys` + `neptune_umd{,_x86}.dll` (`100.6.101.58000`, published and EV-signed by Turing Software, LLC / UTM in `utmapp/viogpu-wddm v0.6`, BSD-2-Clause + MIT Mesa, pinned in `Source/vendor/upstream-sources.json`).
   - Shared Folders: unmodified Microsoft WHQL-signed `viofs.sys` (`100.103.104.30200`, published by Red Hat, Inc. in Fedora `virtio-win 0.1.302-1`, BSD-3-Clause).
   - Every binary and `.cat` file is verified against pinned SHA-256 digests and Microsoft WHCP PKCS#7 chains (`win7_cert_validation.py --whcp`) before staging so Windows loads the drivers with `TestSigning=OFF` and UEFI Secure Boot active.
2. **Host-Side UEFI Secure Boot (`OVMF_VARS.fd`) Enrollment**:
   - `VIMWindowsOVMFSecureBoot.h` parses and updates the VM's persistent OVMF Authenticated Variable Store (`OVMF_VARS.fd`) directly on the host, enrolling Microsoft's standard 2011 and 2023 UEFI Secure Boot CA certificates (`PK`, `KEK`, and `db` entries derived from TianoCore EDK II `OvmfPkg/EnrollDefaultKeys/AuthData.c`, BSD-2-Clause-Patent, and Microsoft's public `secureboot_objects`) and toggling `SecureBootEnable` cleanly.
   - New Windows 11 64-bit VMs default to `signed` driver mode with Secure Boot enabled; switching to `custom` mode disables Secure Boot cleanly before enabling Test Mode, and switching back to `signed` verifies WHCP driver binding before re-enabling Secure Boot.
3. **Hybrid User-Mode Graphics ICDs (`%ProgramFiles%\Virtual Aero Glass\umd\`)**:
   - To provide DirectX 8/9, Vulkan 1.4, and OpenGL on the Signed track **without** modifying WHCP `viogpu3d.sys` or `UserModeDriverName` DirectX 10/11/12 slots 1–3, `Setup.exe` / `InstallTools.bat` / `vag-agent.exe` stage Virtual Aero Glass's user-mode ICDs alongside the WHCP package for standard Win32 apps:
     - **D3D8 / D3D9 / D3D9Ex (`UserModeDriverName{,Wow}` slot 0)**: `vag_d3d9_umd{,_x86}.dll` (leaving slots 1–3 pointing strictly at the untouched WHCP DriverStore `neptune_umd{,_x86}.dll`).
     - **Vulkan 1.4 (x64 & WoW64 x86, DXGI WSI)**: `vag_vulkan_virtio{,_x86}.dll` + `vag_virtio_icd{,_x86}.json` registered under `HKLM\SOFTWARE[\WOW6432Node]\Khronos\Vulkan\Drivers`, deduplicating the WHCP `Display\0000\VulkanDriverName{,Wow}` entry (backed up under `VagOrigVulkanDriverName{,Wow}`) so `vulkan-1.dll` enumerates strictly one physical device.
     - **OpenGL (x64 & WoW64 x86)**: Architecture-isolated `gl64\vag_gallium_wgl.dll` and `gl86\vag_gallium_wgl_x86.dll` each co-located with their matching Microsoft-signed Windows SDK `dxil.dll`, registered via `OpenGLDriverName{,Wow}` (`REG_MULTI_SZ`) + `OpenGLVersion=1` + `OpenGLFlags=3`.
   - Switching `signed → custom` cleanly tears down all hybrid Vulkan/OpenGL registry entries and restores native Custom track registrations. Strictly sandboxed (CIG) or UWP apps load only Microsoft-signed DirectX 10–12 user-mode modules.

---

## 3. Genuine Vista WDDM 1.0 & Windows 7 WDDM 1.1 (`1105`) Aero Glass

By inspecting Windows 7 `dxgkrnl.sys` and `dwmcore.dll`:
- `dwmcore.dll` creates its compositor device via `d3d10_1.dll!D3D10CreateDevice1` on a feature-level ladder (`10.1 → 10.0 → 9.3 → 9.2 → 9.1`).
- Windows 7 `dxgkrnl.sys` reports **`KMTQAITYPE_DRIVERVERSION = 1105` (WDDM 1.1)** when the KMD:
  1. Sets `DXGKDDI_INTERFACE_VERSION_WIN7` (`0x2005`) and `WDDMVersion = DXGKDDI_WDDMv1`, and
  2. Implements **`DxgkDdiRenderKm`** alongside `DXGK_DRIVERCAPS.PresentationCaps.SupportKernelModeCommandBuffer = 1`.
- When `KMTQAITYPE_DRIVERVERSION == 1105`, `dwmcore.dll` natively selects **`D3D_FEATURE_LEVEL_10_1`** with **zero registry overrides** (no `Force10OnWDDM1_0`, no `CompositionPolicy`, no forged WinSAT XML).
- On **Windows Vista SP2 (WDDM 1.0)**, `viogpu3d.sys` clamps reported shared video memory to `<= 2 GiB` (`VIOGPU_VISTA`, matching the host `build < 7000` cap) so Vista's 32-bit `WinSAT` memory calculations do not wrap on 4 GiB+, enabling native frosted Aero Glass (`5.9` WinSAT) and D3D10.0 (+ D3D10.1/11 when Microsoft's Platform Update is installed locally).

### `DxgkDdiRenderKm` GDI Acceleration Invariants (`viogpu3d.sys`)
1. **Segment placement**: All 6 `D3DKMDT_GDISURFACETYPE` allocations reside in cache-coherent **Aperture Segment 1** (`m_pMDL` system RAM), never in unmapped PCI BAR memory (Segment 2).
2. **Patch list & DMA slot**: `RenderKm` populates `pPatchLocationListOut` for referenced allocations (so `dxgmms1.sys` issues `BuildPagingBuffer(MAP_APERTURE_SEGMENT)`) and advances the full `sizeof(VIOGPU_DMA_PRIVATE)` slot so `dxgkrnl` does not pack two `RenderKm` submissions onto one private buffer.
3. **Execution timing**: GDI ops (`ExecuteGdiRenderKmStream`) run in `VioGpuCommand::Run()`, not `DxgkDdiPatch`, because `dxgkrnl` skips `Patch` on subsequent repaints when allocations remain resident at the same segment address.
4. **Dynamic-pitch `cdd.dll` staging**: `cdd.dll` uses its 4 MiB `STAGING_CPUVISIBLE` surface as a linear arena where `SrcRect.top * SrcPitch + SrcRect.left * Bpp` can exceed `alloc->GetHeight()`; operations with non-zero pitch overrides (`HasOverridePitch`) skip height clamping and bounds-check rows against `ByteSize`.
5. **Kernel safety**: Kernel stack usage is audited per-function across KMD builds, MMIO mappings enforce non-executable pool/mapping attributes where supported (`MmMapIoSpaceEx`), and Vista/Win7 builds exclude Win8+ `DrvRtPoolNxOptIn`.

### Runtime-Created Primary Allocation Contract
When `dxgkrnl` creates the desktop primary allocation itself, `pCreateAllocation->PrivateDriverDataSize == 0`, while `allocationInfo->PrivateDriverDataSize` may still hold an uninitialized non-zero size (`204`). `viogpu3d.sys` explicitly checks `pCreateAllocation->PrivateDriverDataSize == 0`, reads the active geometry from the committed VidPn mode, synthesizes a shareable `VIOGPU_RESOURCE_TYPE_BLOB` (`HOST3D | USE_SHAREABLE`), and returns a Segment 2 CPU-visible `DXGK_ALLOCATIONINFO` descriptor (`PreferredSegment.SegmentId0 = 2`, `Flags.CpuVisible = TRUE`, `Alignment = 0`, `PitchAlignedSize = 0`).

---

## 4. Host Shared-Memory Metal Scanout & Selectable Neptune Backends

- **Linear Metal Shared-Memory Scanout**: When `(gr->base.bind & VIRGL_BIND_SHARED) != 0`, `virglrenderer` (`vrend_metal.m`) creates a 256-byte row-aligned linear `MTLTexture` backed by macOS POSIX shared memory (`shm_open` with a short name `< 31` chars) and exports it via `VIRGL_RESOURCE_FD_SHM`, enabling zero-copy coherent 2D transfers and linear scanout presentation. `proxy_context_attach_resource` uses `fstat()` because macOS `lseek(..., SEEK_END)` returns `ESPIPE` on POSIX `shm_open` descriptors.
- **Built-in DXMT Neptune (`NPT_BACKEND=dxmt`, default)**: Fetched directly from the dedicated LGPL-2.1-or-later native fork [HongyuS/dxmt](https://github.com/HongyuS/dxmt) ([neptune](https://github.com/HongyuS/dxmt/tree/neptune) branch, based on [3Shain/dxmt v0.81](https://github.com/3Shain/dxmt/releases/tag/v0.81) + [utmapp/dxmt](https://github.com/utmapp/dxmt) native ABI). Includes `R32G32B32_*` Texture1D/2D emulation, cross-dimension `CopySubresourceRegion`, multi-slot / indexed VS & GS Stream Output, exact FP-contraction / depth-comparison lowering (resolving Unigine Superposition shadow artifacts), 32-bit typeless-to-`R32` UAV casting, native per-app profile overrides, queue-wide `MTLResidencySet`, two-pass TBDR `StoreActionDontCare`/`MultisampleResolve`, wide GS Object TG, and packed-strip tessellation.
- **Optional Pure-ARM64 Apple D3DMetal 4.0 beta 4+ (`NPT_BACKEND=d3dmetal`)**: Dynamically loads the MIT-licensed `libd3dmetal-native.dylib` bridge shim, which `dlopen`s a user-supplied, native `arm64` Apple `D3DMetal.framework` (`>= 4.0b4`, validated across all 5 Mach-O binaries). Enables native **Direct3D 12** (`FL 12_1` / `SM 6_6` on Win11, `FL 12_0` / `SM 6_5` on Win10 22H2) and **OpenGL 4.2** via `OpenGLOn12`. Includes `MTL4CommandQueue` residency-set hooking for imported shared-memory donor heaps, `MDEFenceD3DMetal` D3D11 fence capture, `DmnShadowHeap -notifyResourceReleasing:` safety under Metal API validation, and NULL-IB / buffer-view crash guards. Apple's proprietary `D3DMetal.framework` is never bundled or redistributed.
- **Neptune RPC, Boundary Sanitization & Guest UMD Optimizations**:
  - Guest `neptune_umd.dll` / `neptune_umd_x86.dll` stages fire-and-forget D3D11 `DeviceContext{,1,2,3}` calls and small updates into a per-thread 16 KiB command staging buffer with ring-ordered cross-thread flushing, caches input layouts by 128-bit DXBC input-signature hash, keeps WDDM 2.x Blt-present submissions pipelined (`tritonDxgiBltFinishPresent` preserves synchronous waits only for WDDM 1.x Aero DWM), and gates serial `0x3F8` `VioGpuComLog` output on modern WDDM 2.x builds.
  - Host `virglrenderer` batches Neptune ring-head writes, uses fast handle lookup tables plus per-context `npt_object`/`npt_identity` freelists and inline ID storage (`NPT_IDENTITY_INLINE_IDS = 2`) under `object_mutex`, and sanitizes undefined upper bits on `D3D11_BUFFEREX_SRV::Flags` (`CreateShaderResourceView{,1}`) and `D3D11_BUFFER_UAV::Flags` (`CreateUnorderedAccessView{,1}`) at the Neptune boundary — protecting strict DXMT validation against uninitialized guest stack bits from upstream WHCP `neptune_umd.dll` while keeping DXMT's validation of defined flag combinations untouched.
  - QEMU's `virtio-gpu-virgl` path completes synchronous ring-0 resource/blob control commands (`RESOURCE_CREATE_BLOB`, `CTX_ATTACH/DETACH_RESOURCE`, `RESOURCE_ATTACH/DETACH_BACKING`, `RESOURCE_UNMAP_BLOB`, `RESOURCE_UNREF`, `TRANSFER_TO_HOST_3D`) inline when no earlier global fence is pending, avoiding unrelated ANGLE GL sync fences and 1 ms poll stalls while preserving ring-indexed context fences and global FIFO fence ordering.

---

## 5. Vulkan 1.4 (Venus + KosmicKrisp) & Tiered OpenGL

- **Host Vulkan 1.4 without MoltenVK**: `virglrenderer` builds with Venus enabled alongside Neptune and loads the bundled MIT-licensed **KosmicKrisp** ICD (`libvulkan_kosmickrisp.dylib`, LunarG Vulkan SDK `1.4.370.0`) fail-closed via `VKR_VULKAN_LIBRARY` (with direct `vk_icdGetInstanceProcAddr` fallback and strict rejection of MoltenVK). On Apple Silicon UMA hosts, Venus synthesizes a non-`HOST_VISIBLE` `DEVICE_LOCAL` memory type so `VK_IMAGE_TILING_OPTIMAL` images remain on native GPU memory rather than host-pointer SHM imports, and withholds optional `VK_EXT_extended_dynamic_state3` when `extendedDynamicState3PolygonMode` is absent.
- **Guest Vulkan 1.4 ICD (`vulkan_virtio{,_x86}.dll`)**: Paired with official Khronos `vulkan-1.dll` (installed without downgrading newer versions). Uses D3D11/DXGI keyed-mutex buffer-blit WSI with synchronous Win32 presentation on Windows 10/11 and GDI software WSI on Windows 7/8. Supports Windows 7 WDDM 1.1 sync fallback (`D3DDDI_CPU_NOTIFICATION`) and queries host features at the highest mutually supported API version so Vulkan 1.0/1.1 applications receive full Vulkan 1.2+ features.
- **Tiered Gallium WGL OpenGL (`libgallium_wgl{,_x86}.dll`)**: Automatically selects the highest available backend at runtime:
  1. **`OpenGLOn12` (OpenGL 4.2 Core & Compatibility)**: Active on Windows 10 22H2 & Windows 11 when Direct3D 12 (via optional Apple D3DMetal) and Microsoft-signed Windows SDK `dxil.dll` are present.
  2. **Hardware `Zink` over Venus (OpenGL 2.1)**: Active out of the box across Windows 7 through Windows 11 whenever Direct3D 12 is not enabled (handled independently of DXMT, hardware-accelerated over Venus + KosmicKrisp Vulkan 1.4).
  3. **`softpipe` (OpenGL 3.3)**: Automatic software fallback when neither D3D12 nor Venus is available.

---

## 6. Windows 7 / Legacy UMD Compatibility (`neptune_umd.dll`)

- **WDDM 1.1 sync fallback**: `npt_renderer_virtgpu_win32.c` avoids WDDM 1.2+ `D3DKMTSignalSynchronizationObject2` (`Flags.EnqueueCpuEvent`), which fails with `0xc000000d` on Windows 7, falling back to `D3DDDI_CPU_NOTIFICATION` sync objects.
- **Version-bounded callback tables**: `tritonCreateDevice` copies `D3DDDI_DEVICECALLBACKS` bounded strictly by `pArgs->Interface`.
- **D3D8 / D3D9Ex-on-D3D11 Bridge (`tritonDDI9*.c`)**: Translates D3D8/D3D9Ex DDI calls onto an internal Neptune D3D11 device (SM2/SM3 → SM4 DXBC shader translation, zero-IPC shared-memory rings for DXMT, `UpdateSubresource1` `CopyFlags` + `512K/256K/512K` rings with `fastPresentStreak` hysteresis for D3DMetal, and `NTAPI` FLS destructors safe for 32-bit x86 WoW64 teardown).
- **Static CRT (`/MT`) & `-Dmin-windows-version=7`**: All guest UMDs and tools link statically against the MSVC CRT and avoid Win8+ `synchronization.lib` imports (enforced fail-closed by `win7_pe_validation.py`).

---

## 7. Windows XP SP3 Native XPDM 3D Graphics Path (`vagvbe.sys` + `vagdisp.dll`)

Unlike app-local Direct3D wrapper DLLs, Windows XP SP3 runs a **native XPDM 3D driver** built with WDK `7600.16385.1` (current driver `0.6.0.18` / `rev 0x1145A`; see [DX-PATH-VALIDATION.md](../Source/drivers/xp-vbe/DX-PATH-VALIDATION.md)) with **no Windows Test Mode required**. Unmodified system `ddraw.dll`, `d3dim700.dll`, `d3d8.dll`, and `d3d9.dll` dispatch through `vagdisp.dll` and the `vagvbe.sys` miniport into the shared host Neptune/DXMT Metal backend:

- **Display Driver (`Source/drivers/xp-vbe/vagdisp.c`, `vagdd.c`)**:
  - Implements DirectDraw and Direct3D 7/8/9 XPDM DDI callbacks, including a full `DP2` command-stream parser, fixed-function lighting/TSS, stateblock handling, and a 2D fullscreen flip-chain backing swap (`DD_SURFACE_GLOBAL` row-wise swap with ownership transfer to the old front buffer so independent front/back contents survive repeated flips).
  - Supports the original Direct3D execute-buffer interface used by DirectX 2/3 and the legacy texture states used by the DirectX 5/6 COM interfaces.
  - Advertises `GUID_D3DExtendedCaps.dwFVFCaps = 8` for multi-UV `TEXCOORDINDEX` delivery on D3D7 fixed-function pipelines, and exposes immediate present via legacy `DDCAPS2_FLIPNOVSYNC` in both `DDCORECAPS` and the raw GDI2 `Caps2` bridge (so XP `d3d9.dll` reports `PresentationIntervals = 0x80000001` without warning dialogs or registry overrides).
  - Reports the driver-managed Neptune VRAM pool via kernel-mode-guarded `VAG_QUERY_APERTURE_IOCTL` + `GUID_MiscellaneousCallbacks::GetAvailDriverMemory` (up to `512 MiB` driver surface budget, decrementing live as driver-owned surfaces are allocated without double-counting the BAR0 heap or advertising phantom AGP memory).
  - Guards shutdown and display-mode-restore scanout writes (`VagDD_InvalidatePdevScanouts` in `DisableSurface` and `AssertMode(FALSE)`, scanout clearing before `VagMetalShutdown` in `VagDisableDirectDraw`, and owning-process readback checks) so fullscreen crashes or mode switches never corrupt desktop scanouts.
- **Shader Translation (`vag_triton_bridge.cpp`, `Source/drivers/xp-neptune/triton9/`)**:
  - Bridges kernel-mode XP display driver execution (`VAG_KERNEL_TRITON`) to the shared Triton translator, compiling SM1.x/SM2.0/SM3.0 pixel & vertex shaders (including PS1.1 `TEXBEM`/`TEXBEML` live stage matrices and cube-sampler dimensions) and fixed-function vertex pipelines into SM4 DXBC for the host DXMT backend.
- **Neptune Command Ring, Caching & Dynamic Resize (`vagnptring.c/.h`, `vagkernelnpt-miniport.c/.h`, `vagxpdisplay.exe`)**:
  - Transports GPU commands from `vagdisp.dll` through `vagvbe.sys` Neptune IOCTLs onto the host `virgl_render_server` DXMT Metal backend, paired with `xpnpt.sys` and the `vagxpdisplay.exe` COM3 companion for 1x dynamic window resizing.
  - Uses a **48-entry RT cache pool** (`VAG_NPT_RT_POOL = 47` pooled + 1 active), GPU geometry VB/IB caching, GPU-side `StretchRect`, gated host notifications, and bounded teardown waits.
  - Handles texture/block-compressed/signed-bump uploads (DXT1/3/5, `XRGB`, `L16`, signed `V8U8`/`Q8W8V8U8`, `R32F` cube maps).
  - New Windows XP SP3 x86 VMs enable Neptune 3D automatically; existing Standard VGA XP SP3 VMs can switch between Neptune 3D and Standard VGA (2D) in **Settings → Graphics**, then reboot and run Guest Tools `Setup.exe`.
- **Validation & Known Boundaries (`0.6.0.18` / `rev 0x1145A`, clean isolated XP SP3 CoW VMs)**:
  - **DirectDraw / D3D7 / D3D8 / D3D9**: DxDiag DirectDraw 3/3 and Direct3D 7/8/9 rotating cubes passed; native `ddrawprobe` 7/7 (unsupported `SRCINVERT` explicitly skipped), `d3d7probe` 2/2, `d3d8probe` 5/5, `sm2probe --full --stats`, `d3d9-memory-probe` (`512 MiB` live budget + 0 MiB driver texture VA retention), `d3d9-mode-restore-probe` (normal and `--abort`), `triton-bounds` 12/12, and `vag_dxtest_x86` (DX8 3/3 + DX9 6/6) all pass with **0 Metal validation errors** under `MTL_DEBUG_LAYER=1`.
  - **Benchmarks (`4 vCPU / 3 GB RAM / 512 MB VRAM`, Apple M4 Max, built-in DXMT)**: 3DMark2000 **`15,081`** (`0.6.0.17`), 3DMark2001 SE **`50,391`** (`0.6.0.17`), 3DMark03 **`73,325`**, 3DMark05 **`36,828`**, and 3DMark06 **`27,198`** (**SM2.0 `11,058`**, **HDR/SM3.0 `12,187`**, **CPU `7,987`** @ `1280×1024`), all completing with zero software fallbacks, zero driver allocation failures, and zero leaked surfaces on exit (full details in [BENCHMARKS.md](BENCHMARKS.md)).
  - **Limitations**: The system OpenGL ICD (`vaggl.dll` + `vagd3d9.dll`) passes targeted OpenGL 1.1–1.5 tests; OpenGL 2.x is not supported. AGP texture acceleration is not advertised; 3DMark2001 SE Advanced Pixel Shader (PS1.4 BEM/projection) still produces visually incorrect output.

---

## 8. High-Performance VirtIO-FS, vTPM 2.0, Modern ISA HVDBT & Display

- **VirtIO-FS Shared Folders (`Z:`)**: QEMU embeds an in-process macOS `virtio-fs-pci` FUSE device (`Source/vendor/qemu/hw/virtio/virtio-fs*.{c,h}`), paired in Windows 7–11 guests with BSD-3-Clause `viofs.sys` (or Microsoft WHQL-signed `viofs.sys` `100.103.104.30200` on the Windows 11 Signed track), `virtiofs.exe` / `virtiofs-x86.exe`, and the official unmodified signed WinFsp v2.2 MSI (`winfsp-2.2.26323.msi`). Includes a fix for Windows Cache Manager (`Cc`) read-only-to-read-write paging-write durability (`0` `FUSE_WRITE` errors, verified across 21/21 conformance gates). When running against upstream WHQL `viofs.sys` (which does not expose Virtual Aero Glass's custom zero-copy read/write IOCTLs), `virtiofs.exe` automatically falls back to standard `METHOD_OUT_DIRECT` `FUSE_READ`/`FUSE_WRITE` requests backed by a thread-local page-aligned reusable I/O buffer (`ThreadIoBuffer`), avoiding per-call `VirtualAlloc`/TLB shootdown overhead. Windows Vista and XP automatically fall back to zero-copy localhost WebDAV Class 2 (`Z:`).
- **Local vTPM 2.0 (`swtpm`)**: Bundled out-of-process BSD-3-Clause `swtpm` (statically linking TPM 2.0-only `libtpms`) provides per-VM persistent TPM 2.0 state over a Unix domain socket for Windows 11 UEFI boot and BitLocker/Windows Security compatibility, while keeping GPLv2-only QEMU strictly separated from OpenSSL and `libtpms`.
- **Modern Intel ISA, SMP HVDBT & 4 KiB BAR4 Hostmem Remapping**: Hybrid Hypervisor supports modern non-AVX-512 Intel Raptor Lake instructions (`VAES`, `VPCLMULQDQ`, `GFNI`, `AVX-VNNI`, `SHA-NI` 4-round fusion, `RDPID`, `SERIALIZE`, `XGETBV1`, multi-REX decoding, 32-bit `RDRAND`, direct EL1 `#UD` delivery), bidirectional Hyper-V enlightenment MSR synchronization across QEMU TCG and EL1 handoffs, EL1 message-mode SynIC `STIMER` acceleration, lock-free EL1 PFN fast links with 128K view hash tables and live-view-only sharing, and default `nvme` storage on Windows 10/11 x64. To support upstream WHCP `viogpu3d.sys` VirtIO-GPU blob mappings at arbitrary 4 KiB offsets on Apple silicon's 16 KiB host pages without full guest shadow-table flushes, HVDBT implements a 4 KiB-granular BAR4 hostmem remap table and bounce IPA arena: unmaps clear the remap slot and call `hv_vm_unmap` synchronously before host `munmap`, quarantine bounce IPAs lazily behind a completion generation counter, and track hostmem shadow entries in a 2-level atomic leaf bitmap so `shadow_drop_hostmem()` zaps only hostmem L0 PTEs while leaving guest RAM shadow tables intact.
- **Display Refresh Rate, ProMotion VSync & Live Resize**: Phase-locked nanosecond QEMU refresh timer (`Auto / 60 / 75 / 90 / 120 / 144 Hz`), EDID/DisplayID propagation into `viogpu3d.sys`, high-resolution `FlipThread` waitable timers, asynchronous `VIMMetalView` `nextDrawable` acquisition, persistent Auto-Fit sizing, and optional automatic Windows DPI sync via `vag-agent`.
- **Driverless `vag-agent` (COM2) & Zero-VBScript Guest Tools**: `vag-agent` runs over standard `isa-serial` COM2 (JSON-Lines) and handles clipboard sync, graceful shutdown, UTC clock sync, drag-and-drop transfer, and native Win32/COM installer tasks (zero `.vbs` helper scripts), delegating privileged clock sync and Modern HTTPS TLS 1.2 + Root CA installation to on-demand `NT AUTHORITY\SYSTEM` Scheduled Tasks (`VAGClockSync`, `VAGApplyTLSFix`).
