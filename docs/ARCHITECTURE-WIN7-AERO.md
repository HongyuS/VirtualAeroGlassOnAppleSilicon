# Windows 7 Aero Glass Architecture

This document summarizes the key architectural mechanisms enabling **zero-hack Windows 7 SP1 x64/x86 WDDM 1.1 Aero Glass** and **D3D8 / D3D9Ex / D3D10.1 / D3D11 hardware acceleration** on Apple silicon via `HybridHypervisor`, `QEMU`, `virglrenderer`, built-in **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt) @ [a6921ad](https://github.com/HongyuS/dxmt/commit/a6921addf2d0c5b09de12cb2421fbfdc0acb4e0b), or optional pure-`arm64` user-supplied `Apple D3DMetal 4.0b4+`), and `Metal`.

---

## 1. End-to-End Graphics & Compositing Data Path

```text
Windows 7 Guest (x86_64 & native 32-bit x86 under HybridHypervisor 2.3)
  ├── DWM (dwm.exe / dwmcore.dll, D3D10.1 FL 10_1)
  ├── D3D11 / D3D10.1 / D3D10 / D3D9Ex Apps (x64 & x86 WOW64)
  │     │
  │     ▼
  │   neptune_umd.dll / neptune_umd_x86.dll (Mesa Triton + D3D9-on-D3D11 bridge)
  │     │  VirtIO-GPU 3D commands (Neptune capset 7) + Host-visible shared blobs
  │     ▼
  └── viogpu3d.sys (WDDM 1.1 KMD, KMTQAITYPE_DRIVERVERSION = 1105 + DxgkDdiRenderKm)
        │  VirtIO-GPU PCI BAR / 40-bit high_direct hostmem + VidPn flip scanout
        ▼
macOS Host (pure arm64, zero Rosetta 2)
  ├── QEMU (virtio-vga-gl, blob=true, hostmem=2G, phase-locked ns refresh timer)
  │     ├── virgl_render_server (NPT_BACKEND=dxmt -> libdxmt-native [HongyuS/dxmt neptune, built-in default]
  │     │                        or NPT_BACKEND=d3dmetal -> libd3dmetal-native [MIT] -> user-supplied Apple D3DMetal 4.0b4+)
  │     └── SHM-backed linear MTLTexture export (VIRGL_RESOURCE_FD_SHM)
  └── Virtual Aero Glass.app (VIMDisplayConnection -> VIMMetalView CAMetalLayer)
```

---

## 2. Genuine WDDM 1.1 (`1105`) & `DxgkDdiRenderKm`

By inspecting Windows 7 `dxgkrnl.sys` and `dwmcore.dll`:
- `dwmcore.dll` creates its compositor device via `d3d10_1.dll!D3D10CreateDevice1` on a feature-level ladder (`10.1 → 10.0 → 9.3 → 9.2 → 9.1`).
- Windows 7 `dxgkrnl.sys` reports **`KMTQAITYPE_DRIVERVERSION = 1105` (WDDM 1.1)** when the KMD:
  1. Sets `DXGKDDI_INTERFACE_VERSION_WIN7` (`0x2005`) and `WDDMVersion = DXGKDDI_WDDMv1`, and
  2. Implements **`DxgkDdiRenderKm`** alongside `DXGK_DRIVERCAPS.PresentationCaps.SupportKernelModeCommandBuffer = 1`.
- When `KMTQAITYPE_DRIVERVERSION == 1105`, `dwmcore.dll` natively selects **`D3D_FEATURE_LEVEL_10_1`** with **zero registry overrides** (no `Force10OnWDDM1_0`, no `CompositionPolicy`, no forged WinSAT XML).

### `DxgkDdiRenderKm` GDI Acceleration Invariants (`viogpu3d.sys`)
1. **Segment placement**: All 6 `D3DKMDT_GDISURFACETYPE` allocations must reside in cache-coherent **Aperture Segment 1** (`m_pMDL` system RAM), never in unmapped PCI BAR memory (Segment 2).
2. **Patch list & DMA slot**: `RenderKm` must populate `pPatchLocationListOut` for referenced allocations (so `dxgmms1.sys` issues `BuildPagingBuffer(MAP_APERTURE_SEGMENT)`) and advance the full `sizeof(VIOGPU_DMA_PRIVATE)` slot so `dxgkrnl` does not pack two `RenderKm` submissions onto one private buffer.
3. **Execution timing**: GDI ops (`ExecuteGdiRenderKmStream`) run in `VioGpuCommand::Run()`, not `DxgkDdiPatch`, because `dxgkrnl` skips `Patch` on subsequent repaints when allocations remain resident at the same segment address.
4. **Dynamic-pitch `cdd.dll` staging**: `cdd.dll` uses its 4 MiB `STAGING_CPUVISIBLE` surface as a linear arena where `SrcRect.top * SrcPitch + SrcRect.left * Bpp` can exceed `alloc->GetHeight()`; operations with non-zero pitch overrides (`HasOverridePitch`) skip height clamping and bounds-check rows against `ByteSize`.

---

## 3. Runtime-Created Primary Allocation Contract

When `dxgkrnl` creates the desktop primary allocation itself, `pCreateAllocation->PrivateDriverDataSize == 0`, while `allocationInfo->PrivateDriverDataSize` may still hold an uninitialized non-zero size (`204`).

`viogpu3d.sys` explicitly checks `pCreateAllocation->PrivateDriverDataSize == 0` as the signal for a runtime-created primary, reads the active geometry from the committed VidPn mode, synthesizes a shareable `VIOGPU_RESOURCE_TYPE_BLOB` (`HOST3D | USE_SHAREABLE`), and returns a Segment 2 CPU-visible `DXGK_ALLOCATIONINFO` descriptor (`PreferredSegment.SegmentId0 = 2`, `Flags.CpuVisible = TRUE`, `Alignment = 0`, `PitchAlignedSize = 0`).

---

## 4. Host Shared-Memory Metal Scanout & Selectable Neptune Backends

- **Shared texture export**: When `(gr->base.bind & VIRGL_BIND_SHARED) != 0`, `virglrenderer` (`vrend_metal.m`) creates a 256-byte row-aligned linear `MTLTexture` backed by macOS POSIX shared memory (`shm_open` with a short name `< 31` chars) and exports it via `VIRGL_RESOURCE_FD_SHM`.
- **`fstat` size query**: On macOS, `lseek(..., SEEK_END)` returns `ESPIPE` on POSIX `shm_open` file descriptors; `proxy_context_attach_resource` uses `fstat()` to query the backing size cleanly.
- **Built-in DXMT (`NPT_BACKEND=dxmt`, default)**: Fetched directly from the dedicated LGPL-2.1-or-later native fork [HongyuS/dxmt](https://github.com/HongyuS/dxmt) ([neptune](https://github.com/HongyuS/dxmt/tree/neptune) branch @ [a6921ad](https://github.com/HongyuS/dxmt/commit/a6921addf2d0c5b09de12cb2421fbfdc0acb4e0b), based on [3Shain/dxmt v0.81](https://github.com/3Shain/dxmt/releases/tag/v0.81) + [utmapp/dxmt](https://github.com/utmapp/dxmt) native ABI), providing `R32G32B32_*` Texture1D/2D emulation with synthetic alpha=1.0 on typeless float SRVs, cross-dimension `CopySubresourceRegion`, multi-slot / indexed VS & GS Stream Output, zero-viewport SO Metal validation safety, safe immediate-context teardown, and Apple Silicon Tier 1–3 DX11 optimizations (CB suballocation, queue-wide `MTLResidencySet`, two-pass TBDR `StoreActionDontCare`/`MultisampleResolve`, `airconv` LLVM & narrow-varying passes, wide GS Object TG, and packed-strip tessellation) — with zero LGPL DXMT patch code stored in this MIT repository.
- **Optional Pure-ARM64 Apple D3DMetal 4.0b4+ (`NPT_BACKEND=d3dmetal`)**: Dynamically loads the MIT-licensed `libd3dmetal-native.dylib` bridge shim, which in turn `dlopen`s a user-supplied, native `arm64` Apple `D3DMetal.framework` (`>= 4.0b4`, validated across all 5 Mach-O binaries, `LC_SOURCE_VERSION`, and `LC_BUILD_VERSION` `minos`). Apple's proprietary `D3DMetal.framework` is never bundled or redistributed; `dmn_com_hooks.cpp` guards upstream D3DMetal 4.0b4 NULL-IB draw and Buffer-RTV/DSV SIGSEGVs and swizzles shared-texture creation for linear scanout export.

---

## 5. Windows 7 UMD Compatibility (`neptune_umd.dll`)

- **WDDM 1.1 sync fallback**: `npt_renderer_virtgpu_win32.c` avoids WDDM 1.2+ `D3DKMTSignalSynchronizationObject2` (`Flags.EnqueueCpuEvent`), which fails with `0xc000000d` on Windows 7, falling back to `D3DDDI_CPU_NOTIFICATION` sync objects for `virtgpu_drain` and cross-process shared surfaces.
- **Version-bounded callback tables**: `tritonCreateDevice` copies `D3DDDI_DEVICECALLBACKS` bounded strictly by `pArgs->Interface` so WDDM 1.1 runtimes never trigger out-of-bounds reads past the Win7 callback struct size.
- **D3D9Ex-on-D3D11 Bridge (`tritonDDI9*.c`)**: Translates D3D9Ex DDI calls (used by `winsat formal`, DWM shared surface redirection, VMR9/DXVA2 video playback, WPF, and DX9 games) onto an internal Neptune D3D11 device inside `neptune_umd.dll` / `neptune_umd_x86.dll`, including SM2/SM3 → SM4 DXBC shader translation, zero-IPC shared-memory command rings for DXMT, and wire-compatible `UpdateSubresource1` `CopyFlags` (`COPY_DISCARD` / `COPY_NO_OVERWRITE`) + `512K/256K/512K` dynamic rings with `fastPresentStreak` hysteresis for non-external-buffer backends (Apple D3DMetal).
- **Static CRT (`/MT`)**: Both x64 and x86 UMDs link statically against the MSVC CRT so they depend only on core Win7 system DLLs (`KERNEL32.dll`, `USER32.dll`, `GDI32.dll`).

---

## 6. Display Refresh Rate, ProMotion VSync & Live Resize

- **Phase-locked nanosecond refresh**: QEMU `ui/console.c` uses a nanosecond `DisplayState.gui_timer` (`timer_new_ns`) so fractional refresh intervals such as 120 Hz (`8.333 ms`) or 75 Hz (`13.333 ms`) do not drift or beat against 1 ms integer truncation.
- **EDID / DisplayID propagation**: Host display refresh settings (`Auto / 60 / 75 / 90 / 120 / 144 Hz`) propagate through QEMU `virtio-gpu` EDID/DisplayID blocks into `viogpu3d.sys`, with high-resolution waitable timers in `FlipThread` avoiding Windows 7's default 15.625 ms `KeSetTimer` quantization.
- **Non-blocking Metal presentation & DPI sync**: `VIMMetalView` supports asynchronous `nextDrawable` acquisition off the AppKit main thread, disables `CAMetalLayer.displaySyncEnabled` during `inLiveResize`, and detects ProMotion refresh rates via `NSScreen` (`maximumFramesPerSecond` / `minimumRefreshInterval`) first before falling back to `CVDisplayLink`. Auto-Fit logical target dimensions persist across refresh/Retina switches, and optional Windows DPI sync updates `LogPixels` (100% / 125% / 150%) through `vag-agent`.

---

## 7. Guest Integration & Modern HTTPS (`COM2` + WebDAV)

- **Driverless COM2 `vag-agent` (v1.2)**: Runs inside the interactive Windows user session over standard `isa-serial` COM2 (JSON-Lines, zero third-party VirtIO-serial drivers). `InstallTools.bat` registers `VAGGuestAgent` at `/SC ONLOGON /RL LIMITED` so mapped `Z:` WebDAV drives stay visible to non-elevated Windows Explorer.
- **Least-privilege on-demand elevation**: Privileged operations (`sync-clock` after macOS host wake or VM pause/resume, and `apply-tls-fix` for Schannel TLS 1.2 + bundled Root CA installation via `InstallTLSFix.bat`) delegate to on-demand `NT AUTHORITY\SYSTEM` (`S-1-5-18`) Scheduled Tasks (`VAGClockSync`, `VAGApplyTLSFix`) registered with an authenticated-user invoke ACL.
- **Zero-copy WebDAV & drag-and-drop**: Host `VIMSharedFolderServer` serves shared folders (`Z:`) and zero-copy drag-and-drop transfer tokens over localhost WebDAV Class 2 (with reversible Win32 filename sanitization, progress reporting, and cancel/rollback), falling back automatically to backpressure-controlled COM2 inline chunks when WebDAV is unavailable.
