# XPDM native DirectX path: validation and OpenGL handoff

Release candidate revision: `0x11448` (Windows XP x86, WDK 7.1). This is a native XPDM driver, not an app-local Direct3D/DirectDraw replacement. System `ddraw.dll`, `d3d8.dll`, and `d3d9.dll` enter `vagdisp.dll`/XPDM DDI and the Neptune command ring/host DXMT Metal backend. The display miniport remains `vagvbe.sys`. The shared Triton shader translator changes in this release are guarded for `VAG_KERNEL_TRITON` native path use. OpenGL is separate and not included in this release.

## Maintenance notes

- DirectDraw: ordinary windowed color fill, source/destination keys, overlap blit, WHITENESS and SRCCOPY work. Native XP DirectDraw filters unadvertised SRCINVERT before the driver; the probe deliberately reports this as `SKIP` (`DDERR_NORASTEROPHW`), not a pass. Legacy ROP support is limited by the XP runtime/DDI.
- Fullscreen 2D flip chains: XP rotates which `DD_SURFACE_GLOBAL` is the old primary. Copying a backed target into fixed scanout left the old primary with offset zero, which then became the next backbuffer and returned E_NOTIMPL on CPU ColorFill. The 2D-only path now swaps scanout/owned backing contents row-wise and moves ownership to the old front, so independent back/front contents survive repeated flips. The 3D-device flip path is unchanged. Current bounded repair is for matching full-screen geometry with an owned target allocation and zero-offset old front; multiple backbuffers were not validated.
- Direct3D 7 fixed-function: `GUID_D3DExtendedCaps.dwFVFCaps=8` enables the native runtime to deliver TEXCOORDINDEX state instead of silently using only UV0. 3DMark2000 Adventure's magenta atlas padding was sampled in the wrong coordinate set; no texture replacement or app workaround is required.
- Direct3D 8: native declaration/VS/PS1.x, fixed function, stateblock paths are exercised by `d3d8probe`.
- Direct3D 9: native programmable SM2/HWVP and SM3/HDR paths, shared translator and surface formats. PS1.1 TEXBEM/TEXBEML uses live stage matrix/luminance state; signed V8U8/Q8W8V8U8 mapping and cube-sampler dimension fixes restore the standard 3DMark2001 SE Pixel Shader water test.
- Immediate present: XP d3d9.dll derives its public `PresentationIntervals` from legacy `DDCAPS2_FLIPNOVSYNC` in **raw GDI2 Caps2**, not the raw PresentationIntervals field. Advertise the actual immediate flip/copy implementation through both DDCORECAPS and the raw GDI2 Caps2 bridge; do not advertise unsupported flip interval 2/3/4. This is the actual reason 3DMark06 previously warned, not shader version or the physical VGA aperture. Physical reported aperture and AGP/nonlocal heap negotiation are unchanged.

## Known limitations

- AGP texture acceleration unavailable in DxDiag; no phantom AGP heap is advertised. Physical `GetAvailableTextureMem` remains small; it is not a statement of host Metal texture residency.
- Advanced Pixel Shader (3DMark2001 SE) completes but has visually incorrect output. Experimental PS1.4 BEM/projection candidate passed a six-case exact shader probe but regressed real scene to black; not merged. Do not call this path complete.
- Successful selected benchmark runs do not imply all material/shader/format combinations or benchmark scores are reference-correct. In particular 3DMark06 all-tests/aggregate score is outside this release check; historic SM3/HDR work is not a fresh complete run here.
- OpenGL optimization is a separate next phase; preserve native DirectX baseline with the regression suite before editing shared resources. Don't infer OpenGL readiness from these tests.

## Reproduce

WDK `7600.16385.1`, x86 WXP Free build, existing `build-display.cmd` workflow. Deploy driver only to a test guest/snapshot and reboot. In `xp-vbe`, build and run `build-ddrawprobe.cmd`/`ddrawprobe.exe`, `build-d3d7probe.cmd`/`d3d7probe.exe`, `build-d3d8probe.cmd`/`d3d8probe.exe`, `build-sm2probe.cmd`/`sm2probe.exe`. Native `sm2probe.exe --bump`, `--flip`, `--immediate`, `--stats`; use 32-bit desktop for pixel checks. DxDiag Display → Test DirectDraw (windowed primary stripes, windowed offscreen square, fullscreen flip square) and Test Direct3D (7/8/9 rotating cubes); only confirm visually observed tests. Launch 3DMark06 normally from its installed shortcut without command flags or warning suppression.

## Recorded clean 0x11448 validation (2026-12-30)

Test VM: isolated offline COW copy of XP SP3, 1 GB RAM, four emulated x86 CPUs on Apple Silicon; native system runtime DLLs, DXMT Metal backend. No app-local DLL, application patch, command-line compatibility override, or registry warning suppression. Visual tests were observed before confirming.

| Path | Evidence |
|---|---|
| DxDiag DirectDraw | 3/3 visual tests, all successful (primary stripes, windowed moving square, fullscreen moving square) |
| Native DirectDraw | 7/7 required tests, including three distinct NOVSYNC flips with pre-/post-flip front/back pixel readback; unsupported SRCINVERT separately skipped |
| DxDiag Direct3D 7/8/9 | All 3 native rotating textured cubes and all-success lines |
| Native D3D7 | 2/2 exact lightmap pixels (64,0,192 and 32,64,96) |
| Native D3D8 | 5/5 |
| Native D3D9 | Full SM2 regression exit 0; sampler11, fixed-function transform, D24S8, blend factor, constant matrices, R32F cube sampling explicitly pass; TEXBEM 4/4; fullscreen flip 6/6, immediate windowed 6/6 with exact visible desktop pixels |
| Native caps | PresentationIntervals 0x80000001, expected PS/VS3.0; no new fallback, present/read/texture/shader failures, owned surfaces and shader tokens zero after native regression shutdown |
| 3DMark06 Advanced Edition 1.2 | Normal cold launch directly from desktop; no warning or dismissal; SM2/HDR/CPU tests become selectable 2/2 each. Selected GT1 Return to Proxycon completed at 1280x1024, 67.868 FPS. Overall score N/A (single test). |
| 3DMark2001 SE standard Pixel Shader | Lit textured water observed on clean 11448, nonblank scene |
| 3DMark2000 Adventure High Detail | 1024x768, 32-bit display/textures, 24-bit depth. Neutral lightmapped courtyard observed at 2.86s; no magenta regression. |

## XPDM 0x1144B (0.6.0.3) — 3DMark06 HUD (2026-12-30 UTC)

A genuine COM3 custom desktop (1384x818) followed by 1280x800 native
3DMark06 fullscreen had the correct raw frame dimensions, but omitted the
white HUD background/black labels while retaining the blue values. The
same defect existed in earlier standard-mode screenshots. Trace: the
1024x64 ARGB panel uses fixed-function XYZ+UV, one stage, both COLOROP and
ALPHAOP SELECTARG1(TEXTURE), unused ARG2=TFACTOR (numeric 3), standard SRCALPHA blend. The independent [14a] probe used SPECULAR (numeric 4).
A simple alpha routing change did not fix the real scene. The equivalent
compact texture-only route avoids the unnecessarily generated TSS variant,
preserving coordinate/transform and multi-stage checks. No app-specific
shader, caps spoofing, or resolution override.

The fresh WDK7.1 signed mixed Guest Tools ISO installed in an isolated XP
SP3 x86 COW guest (exit 3010, reboot). The actual native 0x1144B driver shows
the full HUD in GT1 and GT2 and returns to the custom desktop correctly.
Same benchmark settings (1280x800, AA None, Optimal, VS/PS 3.0):
SM2 score 7284, GT1 65.704 FPS, GT2 55.689 FPS. Baseline 0x1144A: 7160,
65.573 and 53.766 FPS. These are single comparison runs, not a guaranteed
performance improvement. Native DD 7/7 (SRCINVERT optional skip), D3D7
lightmap 2/2, D3D8 5/5, GL10/10, SM2 full probe, immediate6/6, flip and bump
passed. New [14a] exact translucent texture-only RGB=(64,96,128) with unused
SPECULAR also passed. No outstanding allocations or fallback/read/present/
shader failures in the native suite.

SM2 baseline profiling recorded 15.72M draws/14,614 flip calls, 12.90M
constant buffer updates and 10.26GB of exact VS/PS float payload over both
tests; shader compile misses totaled 0.113s, readback map/unmap/copy about
0.7ms per flip. This indicates significant CPU submission/constant traffic
rather than compilation stalls. Host publisher cadence is not actual
benchmark frame time. No general stutter fix is claimed by this HUD patch.

Additional installed 0x1144B checks: actual interactive DxDiag DirectDraw
all three tests (stripes, windowed and fullscreen moving square) and
D3D7/8/9 textured cubes were observed and all passed. DxDiag displayed
0.06.0000.0003, estimated 256.0MB and the actual restored custom
1384x818/32-bit/60Hz mode.

### Constant-buffer size experiment (rejected; not shipped)

A separate diagnostic DLL toggled current coarse 8/16/32/64/128/full
constant-buffer size classes and finer 4–240 register classes, preserving
shader values and invalidation. Identical standalone native GT1
1280x800 runs gave 64.972 vs 63.719 FPS. A native flip callback histogram
after the first full-size programmable VS+PS draw gave p50 12.5 vs 13.0ms,
p95 26.5 vs 28.0ms and p99 32.5 vs 34.0ms (callback spacing, not GPU
completion). QEMU CPU was 116.63% vs 117.57%, render-worker CPU 26.49% vs
26.02% (100% one CPU core). Exact PS/VS float bytes declined from
3,542,237,696 to 3,270,580,864 (7.7%; normalized per draw 5.4%), but the
candidate did not improve CPU or frame pacing. No error/fallback appeared;
nevertheless the candidate was not merged. A single pair is not proof
of a small performance change. The release retains the old sizing and
only the independently validated HUD correctness change.

## XPDM 0x1144D (0.6.0.5) — loading texture and managed mip chains

3DMark06 black loading artwork used pretransformed XYZRHW vertices, one
1024x1024 XRGB texture, and both COLOROP and ALPHAOP MODULATE(TEXTURE,TFACTOR).
The old general TSS shader was incompatible with the legacy compact TL
varying linkage. The exact single-stage compact equivalent multiplies
texture by actual constant factor (including alpha); no app-specific
shader handling. Native [14b] changed 0/2 to 2/2. Real loading now displays
the artwork, title, logos and progress.

GT1 1280x800 had pronounced gold/black interference and granularity over
minified floor and rail materials. Trace: native system D3D9 sent 169
TEXBLT commands (no DP2 BLT); managed system-memory source roots had 8–12
mips with attachments, but destination lightweight surfaces had only
level zero allocated. Actual BC1/2/3 material samplers requested mip linear.
The opt-in diagnostic copied 146/146 full 2D chains, 1,345 lower levels,
23,370,061 bytes; real floor texture/lighting became substantially smoother.
Exact [13m] A8R8G8B8 and DXT1 seven-level pixel tests pass 6/6 (old 2/6):
NONE samples red base, POINT/LINEAR minification sample green last level.
No fabricated mip content: attachment format, pitch, logical dimensions
(and BC storage dimensions), count and bounded size checked; bytes copied
into destination-owned shadow during TEXBLT. Resource cache includes mip
count/version; D3D11 real subresources, NONE clamps LOD zero. Unsupported
partial copy or CPU update drops stale lower chain. Supported scope is
full managed 2D TEXBLT chains, not complete partial mip, cube, volume or
autogeneration semantics. No AA used; not a full conformance claim.

### Rejected 0x1144C depth-bias experiment — NOT shipped

In isolation the advertised D3D9 depth bias omission appeared correctable
by normalized UNORM signed integer and slope bits, native exact D16/D24S8
8/12→12/12. Actual GT1 trace had no nonzero bias. But full 1144C combined
production benchmark exposed a regression: GT2 Firefly Forest at 14.64s
large black sky polygon, absent in prior 1144B at 14.36s. Same diagnostic
DLL with only bias flag off (mips and loading on) had normal sky throughout
13.55–18.04s (at 14.70s matched scene). Thus the apparently successful
synthetic depth-bias fix was rejected. Its source is preserved separately,
not part of 1144D. Prior depth-bias behavior retained until actual DXMT
semantics are addressed; no new depth-bias conformance claim.

### Clean 0x1144D native regression

Fresh WDK7.1 signed mixed ISO, all 247 file hashes checked, actual
Setup.exe returned 3010 and rebooted isolated XP SP3 x86 COW guest.
Installed vagdisp.dll SHA256 matches ISO; system d3d9.dll rev1144D.
Full SM2 no failures, mip6/6, TFACTOR2/2, DD7/7 (unadvertised SRCINVERT
skipped), D3D7 2/2, D3D8 5/5, native GL10/10, unmap stress 256/256
visible pixels and 38/38 explicit reads, IMMEDIATE6/6, fullscreen flip
six frames, TEXBEM4/4. No fallback/read/present/shader/texture failure,
zero live allocations, contexts, surfaces or destroy failure at end.

Production actual 3DMark06: genuine custom 1384x818 desktop to 1280x800
AA None/Optimal VS/PS3.0. Signed 1144D GT2 normal sky at 12.13–17.90s
including 14.44s; GT1 complete loading art and corrected lit floor at
26.54s and 27.69s, HUD retained. Both targeted runs stopped manually
after relevant evidence; no new aggregate benchmark score claimed.

## Legacy native interfaces (0x1144F, 0.6.0.7; XP SP3 x86)

DirectX release names and COM interface generations are different: DirectX 1 had no Direct3D API; DirectX 2/3 expose the original `IDirect3D` / `IDirect3DDevice` execute-buffer interface; DirectX 4 was not publicly released; DirectX 5 uses `IDirect3D2` / `IDirect3DDevice2`, and DirectX 6 uses `IDirect3D3` / `IDirect3DDevice3`. The following tests run those interfaces through the **native XP runtime** (`C:\WINDOWS\system32\ddraw.dll`, `D3DIM.DLL`, explicit HAL GUID), not on the original 1990s OS or with an app-local wrapper.

- Original Execute returned `E_OUTOFMEMORY` despite successful setup. Native-runtime diagnostic showed the legacy advertised `dwMaxVertexCount=65536` caused D3DIM to request 65568 vertices (32 internal reserve); its 16-bit VB creation rejected that request with `0x88760825`, which Execute translated into `E_OUTOFMEMORY`. The V1 cap is now 65503, leaving exactly 32 internal slots below 65536. Raw V1 flags now include the documented required `FLOATTLVERTEX` and no prohibited execute/TL vertex video-memory flags. D3D8/9 caps are unchanged.
- Original and DX5 runtimes deliver raw `TEXTUREHANDLE`, `TEXTUREMAPBLEND`, legacy address/filter render states over DP2, not necessarily modern texture stage states. The fixed-function draw uses an isolated effective stage-0 overlay and restores explicit stage state afterward. Six verified texture blend modes (COPY, DECAL, MODULATE, MODULATEALPHA, DECALALPHA, ADD) are advertised; mask modes are not. MODULATE chooses texture alpha for ARGB and diffuse alpha for XRGB. Legacy sampler state respects combined/per-axis address precedence. A cached canonical varying VS now matches generated TSS PS for converted legacy TL vertices. Execute DP2 render-state updates also mirror the runtime-owned state array, per XPDM DDI.
- Build `build-d3dlegacyprobe.cmd` using WDK 7.1 x86 WXP Free; run `d3dlegacyprobe.exe 3`, `3 clip`, `5`, `6` on a 32-bit display. Each probe uses actual HAL render targets, texture/vertex operations and center-pixel readback; `sm2probe --perf` verifies native driver draws, resource cleanup and revision.

| Native XP interface | Final installed ISO validation |
|---|---|
| DX2/3 original Execute, unclipped and clipped | 4/4 each: solid triangle pair, texture handle COPY, MODULATE, persisted execute state; S_OK on all 8 Execute calls |
| DX5 Device2 | 16/16: solid/textured TL, six RGB+alpha blend modes, XRGB MODULATE, point/linear, wrap/clamp, normal alpha blend and Z16 occlusion |
| DX6 Device3 | 6/6: solid, explicit stage texture, indexed legacy macro, return to explicit stage state, alpha blend and Z16 |
| DX7/8/9 and OpenGL regression | DxDiag DirectDraw 3/3 plus Direct3D7/8/9 visually observed cubes and successful summary; native DirectDraw 7/7 (SRCINVERT separately skipped), DX7 TCI 2/2 + memory contracts and indexed pixel checks, DX8 5/5, full native SM2 (incl managed mips, HUD and cube), immediate 6/6, fullscreen flip 6/6, BUMP 4/4, system GL 10/10 |

Not universal API conformance. Old runtime may suppress redundant render-state API calls; the driver cannot act on a token that was not delivered. The tested mixed DX6 transition changes the actual legacy macro value before returning to explicit TSS. Point and line rendering, legacy mask blend modes, perspective/RHW fidelity beyond the tested TL vertices, fog/lighting, original game compatibility and exhaustive execute-buffer instructions remain unvalidated. The native runtime's optional ExecuteBuffer `Validate(NULL callback)` still returns E_NOTIMPL; this does not prevent actual Execute. Runtime-parser traffic includes unknown opcode 11 on Execute, which did not prevent correct tested rendering. AGP/nonlocal remains unavailable by design (no fabricated capability); separate shared BAR4 texture prototype still passes 16/16.

References: [Microsoft XPDM legacy capabilities](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dhal/ns-d3dhal-_d3ddevicedesc_v1), [DP2 execute render-state array](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dhal/ns-d3dhal-_d3dhal_drawprimitives2data), [DirectX 4 release history](https://devblogs.microsoft.com/oldnewthing/20040122-00/?p=40963).

Real benchmark smoke on the final signed ISO: 3DMark2000 Adventure High Detail (1024×768 32-bit display and textures, Z24, double buffering) completed at 57.7 FPS; no magenta lightmap regression. 3DMark06 cold launch without compatibility warning, with 1280×800/no AA/Optimal/VS3.0/PS3.0, completed both selected SM2 graphics tests: score 8289, Return to Proxycon 69.702 FPS, Firefly Forest 68.442 FPS. Loading artwork, HUD, foreground textures/lighting and Firefly Forest sky near 16.64s visibly intact. No overall aggregate score or HDR/CPU tests in this run. All native regression resource counters returned to zero; windowed GL unmap stress 256/256 visible pixels and 38/38 explicit reads. This is a correctness regression, not a controlled performance improvement claim.

Signed mixed Guest Tools ISO `VirtualAeroGlassTools-XP-1144F.iso`, 195743744 bytes, SHA-256 `58a25abfde3eb5d7b62a9a006c6e0857b44a79d9961717c038061e092db7d0d5`. All 247 payload checks passed; actual ISO `Setup.exe /quiet /norestart` returned 3010 and after reboot the system `vagdisp.dll` matched SHA-256 `1799e2c5199abadf785db9993d2086f6002eb71dbe86e42f4ffd1eaef575f751`. DxDiag shows 0.06.0000.0007 and 256.0 MB configured shared graphics memory. AGP remains honestly unavailable. Build with existing `Source/tools/WinGuestTools/Setup/build-xp-guest-tools.cmd` (fresh output directory) and `Source/scripts/build-win7-guest-tools-iso.py` (existing signed Win7+ build manifest plus fresh XP payload/setup).

## Windowed D3D9 compositor regression (0x11450, 0.6.0.8)

Supermium 150.0.7871.323 on XP SP3 x86 reproduced a white client on the
predecessor. Its ANGLE D3D9 GPU process received D3DERR_NOTAVAILABLE from
CreateQuery(EVENT); the native probe reproduced that result without Chromium.
The XP HAL now advertises only the event query. Per-context query resources
are backed by Neptune D3D11 EVENT objects, and a DP2 query response is sent
only when host GetData signals actual completion. The test verifies pending
and completed states, reuse, and destruction with work pending.

Event support alone left the browser's title bar and raster textures blank.
The browser used D3DDP2OP_SURFACEBLT, which had previously been consumed as a
no-op. The driver now routes level-zero, same-size copies through the existing
validated blit path, including its CPU/GPU backing and version handling.
An UpdateSurface probe now gets the exact uploaded pixel instead of
successful HRESULT plus zeros. It also exercises a positive offset with
source and destination subrectangles, preservation of adjacent pixels,
A8 render-target readback and a clipped additional COPY swap-chain Present.

On a private offline clone of the reported VM (1 GiB, four vCPUs, DXMT),
the fixed native HAL rendered the browser toolbar, CSS, text and Canvas 2D
for a local page with GPU compositing left enabled. Its D3D9 GPU process
loaded the system d3d9.dll and the browser's libGLESv2.dll. Six screenshot
samples matched the software-compositing control; five had been white with
the event-only candidate. This does not enable D3D9Ex, WebGL in Supermium
or unverified SURFACEBLT mip levels. Re-run with `build-d3d9eventprobe.cmd`
and `build-d3d9surfaceprobe.cmd` from a separate WDK 7.1 output directory.

## Windowed programmable FVF declaration (0x11451, 0.6.0.9)

Native Supermium ANGLE/D3D9 exposed a real `backdrop-filter` regression: CSS
blur panels over a checkerboard, and the navbar of a public blog snapshot,
showed sharp background plus red triangular fallback. The same browser,
viewport and page with `--disable-gpu-compositing` rendered the glass blur.
Driver instrumentation captured the failed draws: DP2 SETVERTEXSHADERDECL
selector `0x00020104` (XYZRHW + TEX1/FLOAT4), 32-byte stride, triangle strip,
2 primitives, PS handle 3, no VS function, no matching declaration blob,
raw `dwVertexType=0`, context FVF=0. This is legal legacy FVF selection
(bit 0 clear), not declaration-table exhaustion (6 active slots at capture).

Prefer explicit declaration blobs when supplied; otherwise synthesize from
the exact even selector, not stale context FVF or guessed stride. Preserve
separate VS function state. A missing odd declaration is not an FVF. This
covers native ANGLE and other D3D9 clients using this documented state path.

The checkerboard blur interior RGB mean absolute error vs same-browser
software compositor changed from 94.584 to 0.557 levels; saturation+blur
68.008 to 0.224. The thin blur boundary still differs from software, so
this is not a claim of whole-panel bit-exactness. The same public website
snapshot at the same scroll position rendered a blurred navbar, with aligned
navbar RGB MAE 23.450 to 5.186. The hardware browser run recorded 29,979
successful SM2 draws and zero fallback, unknown or shader/present failures.

Native `d3d9fvfprobe` verifies eight exact programmable texture pixels across
SWVP/HWVP, FVF/explicit declaration, DrawPrimitiveUP and vertex-buffer paths.
The simpler native API probe also passes on the predecessor (runtime may
supply a real declaration); the browser checkerboard is the reproduction.
The candidate passed DirectDraw 7/7 (SRCINVERT expected skip), D3D2/3/5/6,
D3D7, D3D8, D3D9 EVENT pending/reuse, A8/offset/secondary COPY Present,
SM2 immediate/flip/bump and system OpenGL 10/10. Known legacy opcode11
unknown count is unrelated; all tested exact pixels passed. This does not
assert WebGL/WebGPU support or prove that all intermittent browser flashes
or GPU process crashes are eliminated.
