# XPDM D3D7 streaming and nonlocal texture investigation (0x1144E)

Windows XP SP3 x86, native DirectDraw/D3D HAL, Apple M1, 4 emulated vCPUs, 1 GiB guest RAM, 256 MiB Neptune host-memory aperture. All tests used an offline copy-on-write guest. The original VM disk was never written. Driver 0.6.0.6 / 0x1144E is the production geometry/capability cleanup; the shared heap probe is deliberately **not** part of the driver or installer.

## D3D7 performance and correctness

3DMark2000 Game 2 Adventure High Detail, 1024x768 32-bit display, 32-bit textures, 24-bit depth, double framebuffer, D3D Hardware T&L. Same guest and benchmark, interleaved geometry option OFF/ON, detailed counters reset on every run. The original 0x1144D run was 55.7 FPS; use the interleaved numbers for the direct comparison. Diagnostic driver (same source with extra counters):

| Run | FPS | Geometry bytes (VB + IB) | old expansion equivalent | Stream batches |
|---|---:|---:|---:|---:|
| ON 1 | 57.7 | 4,576,453,658 | 6,335,891,928 | 348,842 |
| OFF 1 | 57.2 | 6,287,991,696 | 6,287,991,696 | 346,482 |
| ON 2 | 57.5 | 4,563,850,504 | 6,319,133,784 | 348,006 |
| OFF 2 | 57.2 | 6,287,674,128 | 6,287,674,128 | 346,520 |

Approximately 27.8% fewer geometry bytes for the same drawn batches; only a modest ~0.7% mean FPS gain (57.6 vs 57.2), not a major change in frame rate. Median sampled QEMU process CPU ~103% in both versions. MAP readbacks accumulated roughly 7.3–8.8s across whole benchmark; this measures synchronization/CPU-visible readback, not pure GPU time. Presentation/readback remains a larger opportunity. No fallback, shader failure, read failure or present failure in these runs. No change to scene settings, lighting, texture quality, pacing or rasterization.

Production uses only legacy bounded TRIANGLELIST paths: validated draw vertex span and 16-bit index order, upload contiguous vertex span + index bytes into reusable buffers, negative base vertex preserves original indexes, fallback to existing expansion when not beneficial or not eligible. STRIP/FAN remain on old path (D3D11 strip restart/provoking semantics differ). A per-context CPU index scratch avoids allocate/free per legacy indexed list. Released with context and no cached foreign/user pointers. Toggle with `sm2probe --opt 1ff` (old path), `sm2probe --opt 3ff` (enabled/default); this flag does not alter presentation settings. `d3d7probe --indexed` renders nonzero-index list/strip, reads 71,300 interior pixels per draw; `--mem` exercises native texture memory classes. `--bench 0/1` exercises 120x32 draws with XYZ/TL and exact readback. The microbenchmark is not a game FPS claim.

## Nonlocal memory / AGP

DxDiag's legacy AGP texture acceleration is **unavailable**. Standard texture-bearing Direct3D7 HAL rendering is functional through actual system ddraw.dll. Explicit LOCAL and SYSTEM texture allocation/lock/write/sample returned RGB(64,128,192) correctly. NONLOCAL `GetAvailableVidMem` returns zero, explicit `CreateSurface` returns 0x88760276, caps TEXNONLOCAL=0. An old historical driver advertised a phantom extra heap without populating it. This is not a loss of actual AGP hardware or proof of broken accelerated texturing. The physical VGA frame buffer and CPU/GPU shared BAR4 transport aperture are distinct. 0x1144E removes residual internal fictitious 64 MiB nonlocal memory and nonlocal blit/update reports. It does not change physical video memory, claim an AGP chipset or hide DxDiag status.

A real **virtual nonlocal storage** proof has been implemented as a standalone user-mode probe using the existing transport. Build with WDK7.1 WXP free x86: from a scratch output directory call `Source/probes/xp-neptune/build-agp-shared-probe.cmd`, then run `agpsharedprobe.exe` when no competing user-mode Neptune client is active. It uses a template to query actual linear texture metadata, creates one 32 KiB generic CPU-writable HOST3D SHM blob, imports two 64x64 BGRA linear textures at offsets 0 and 16384, binds independent SRVs, CPU-writes opposite checkerboard patterns, alternates GPU draws and reads all pixels back. 16/16 frames x4096 exact pixels, no RESOURCE_UPDATE upload of texture contents. Copies of the vertex buffer and GPU readback are deliberately retained; this is a synchronized correctness proof, not a zero-copy present or benchmark. Both slots share real backing memory; this does not create a DirectDraw heap or enable AGP caps.

A production XPDM equivalent requires a finite driver-managed heap and explicit per-DD owner records. Existing XPDM CreateSurface can occur before a D3D device; the kernel KBlob API provides KVA only, while user-mode BLOB_CREATE maps UVA only in an exclusive owner session. The current `VagDD_MapMemory` maps BAR0 only, `VagFreeOwned` calls EngFreeUserMem, and Neptune resources are scoped to host contexts. Implement an isolated BAR4 reservation (not ring/control/readback storage), per-process mapping/unmapping with owner refs, cross-context attach/import, per-surface offset/format and budget tracking, synchronization before CPU writes and overwrite/reuse/free, rollback/restore and process teardown. Restrict initial format to proven single-mip BGRA/XRGB if verified, decline unsupported formats and exhaustion; do not fake GART addresses, nonlocal flags or whole aperture as allocatable texture bytes. Only advertise `DDSCAPS_NONLOCALVIDMEM`/`D3DDEVCAPS_TEXTURENONLOCALVIDMEM` after actual native DirectDraw allocation and sampling plus cross-context/restore/exhaustion tests pass. Microsoft explicitly permits a virtual/PCIe nonlocal texture equivalent without actual AGP bus, but the actual XP runtime's DDI heap and nonlocal query semantics still apply.

References:
- [Microsoft VIDEO_MEMORY / VIDEOMEMORY](https://learn.microsoft.com/en-us/windows/win32/api/ddrawint/ns-ddrawint-videomemory)
- [Microsoft DdGetAvailDriverMemory](https://learn.microsoft.com/en-us/windows/win32/api/ddrawint/nc-ddrawint-pdd_getavaildrivermemory)
- [Microsoft PCI Express FAQ for Graphics](https://learn.microsoft.com/en-us/windows-hardware/drivers/pci/pci-express-faq-for-graphics)
- [Microsoft D3DHAL_DRAWPRIMITIVES2DATA](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dhal/ns-d3dhal-_d3dhal_drawprimitives2data)

## Final signed 0x1144E package

Actual production ON 57.6 FPS / 4,574,582,590 bytes (348,681 streaming batches); OFF 57.3 FPS / 6,288,751,008 bytes (346,511 batches). Median sampled QEMU CPU 102.6% vs 103.0%. The final result corroborates the diagnostic reduction (~27.3% aggregate, ~27.7% per batch); FPS gain is small (~0.5%). No claim of significant CPU or frame-rate reduction.

Fresh WDK7.1 x86 `build-xp-guest-tools.cmd` test-signed package and INF catalog (Inf2Cat: no errors). Mixed Guest Tools ISO generated with existing Vista/7/8/modern inputs. `Setup.exe /quiet /norestart` actual exit3010 and guest reboot. Installed vagdisp.dll, vagvbe.sys, xpnpt.sys, vaggl.dll, vagd3d9.dll SHA-256 all byte-identical to package. ISO manifest 247/247 SHA-256 entries pass. DxDiag shows 0.6.0.6, 256MB estimate, DD/D3D accelerations enabled, AGP unavailable; actual DirectDraw stripes and windowed/fullscreen bouncing square succeeded, Direct3D7/8/9 spinning textured cubes succeeded. Native DirectDraw 7/7 (SRCINVERT unsupported and skipped), D3D7 TCI2/2 and indexed 2x71,300 pixels, D3D8 5/5, D3D9 immediate6/6, fullscreen flip6, bump4/4, native managed mip/TFACTOR/cube shader regression pass; OpenGL10/10 and unmap stress 256/256 swaps/screen pixels plus 38/38 explicit reads across two context lifetimes. Standalone shared heap probe source freshly compiled and repeated 16/16 exact sampled frames. No backend/host changes required. No claim of broader OpenGL conformance or AGP integration.

ISO: `VirtualAeroGlassTools-XP-1144E.iso`, 195743744 bytes, SHA-256 `34d6428fb4567393a7f0c1b79a7439667ec9ecd1cd1e4f0d5cad0b0420129049`.

Final cold-launch 3DMark06 showed no compatibility warning. Two SM2 graphics tests at 1280x800, AA None, Filtering Optimal, VS/PS3.0 completed with SM2 score 8242 (GT1 69.255 FPS, GT2 68.109 FPS), full illustrated loading background and white HUD, Firefly Forest rendered normally at sampled mid-scene. CPU and HDR tests not selected; overall score N/A. This is a regression smoke, not proof of lighting accuracy for every scene or a new DX9 performance claim.
