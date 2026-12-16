# DirectX 8–11 Conformance Testing & Baselines

This directory stores the machine-readable Windows 7 SP1 conformance baselines used by [`dx-regression-runner.py`](../tools/dx-regression-runner.py) across Virtual Aero Glass's four-layer DirectX verification stack.

## Four-Layer Architecture

| Layer | Suite | Scope | Location |
|---|---|---|---|
| **Layer 0** | `npt_backend_test` | Host-native pure-`arm64` D3D11 / DXGI / Metal backend gate (`dxmt` and `d3dmetal`, `< 300 ms`, `MTL_DEBUG_LAYER=1`, `DXMT_FORCE_BC_EMULATION=1`) | [`../host-native/`](../host-native/README.md) |
| **Layer 1** | Wine 11.0 Direct3D / DXGI tests | Industry-standard `d3d8`, `d3d9`, `d3d10core`, `d3d10_1`, `d3d11`, `dxgi` suites (`x64`, `wow64`, native `x86`, HAL + Win7 inbox WARP) | Built on demand via [`build-wine-dx-tests.py`](../../../scripts/build-wine-dx-tests.py) |
| **Layer 2** | `vag-dxtest` | Self-contained pixel-diff regression tests (DX8, DX9 half-pixel / opaque-alpha / WPF patterns, DX9Ex shared surfaces, DX10/10.1/11 vs. WARP / REF / golden) | [`../dxtest/`](../dxtest/README.md) |
| **Layer 3** | `dx-regression-runner.py` | End-to-end automated harness over `win7-ctl.py` + `relay-server.py`, enforcing the mandatory 7-counter Health Gate and JSON baseline diffing | [`../tools/dx-regression-runner.py`](../tools/dx-regression-runner.py) |

> [!NOTE]
> **Wine 11.0 Licensing Note**: Wine Direct3D/DXGI test sources (`wine-11.0`, `LGPL-2.1-or-later`) are fetched on demand into git-ignored `Source/Build/Win7-Tests/` by `Source/scripts/build-wine-dx-tests.py` for developer testing only. Neither Wine source files nor compiled Wine test binaries are committed to this repository or bundled in app releases.

## Quick Commands

```bash
# 1. Build Layer 0 (host-native, pure arm64)
bash Source/probes/win7-d3d/host-native/build.sh
MTL_DEBUG_LAYER=1 Source/Build/Win7-Tests/host/npt_backend_test --backend dxmt

# 2. Build Layer 1 (Wine 11.0 dual-arch x86/x64, requires Homebrew mingw-w64)
python3 Source/scripts/build-wine-dx-tests.py

# 3. Build Layer 2 (vag-dxtest dual-arch x86/x64)
python3 Source/probes/win7-d3d/dxtest/build.py

# 4. Run Layer 3 regression check against committed baselines
python3 Source/probes/win7-d3d/tools/dx-regression-runner.py --self-test
python3 Source/probes/win7-d3d/tools/dx-regression-runner.py \
  --backend dxmt --suites host --mtl-debug \
  --baseline Source/probes/win7-d3d/conformance/baselines/win7-x64-dxmt.json
```

## Mandatory Health Gate

Every conformance run must record **`0`** across all seven counters to pass:

1. Host `virgl_render_server` crashes / `SIGABRT` / `SIGSEGV`
2. Metal validation errors (`MTL_DEBUG_LAYER=1`)
3. Guest KMD fatal log entries (`viogpu3d.sys`)
4. Unexpected `TR_STUB` calls in `neptune_umd`
5. Guest GPU TDR resets (Event ID `4101`)
6. Guest application crashes (Event ID `1000`)
7. Guest crash WER dumps

## Verified Baselines (`baselines/`)

Measured on **Windows 7 SP1** (`viogpu3d` / `neptune_umd` driver `8.17.1.58153`) on **Apple M4 Max** (`macOS 27`, pure `arm64`, zero Rosetta 2):

| Baseline File | Guest OS | Host Backend | Health Gate | Layer 0 | Layer 1 (Wine 11.0) | Layer 2 (`vag-dxtest`) |
|---|---|---|---|---|---|---|
| [`win7-x64-dxmt.json`](baselines/win7-x64-dxmt.json) | Win7 SP1 x64 (`x64` + `wow64`) | **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt) @ [a6921ad](https://github.com/HongyuS/dxmt/commit/a6921addf2d0c5b09de12cb2421fbfdc0acb4e0b)) | **PASS (0/7)** | `324/0/1` (`MTL_DEBUG_LAYER=1`: `324/0/1`, `0` errs) | `361,075` exec (`21` mods, `fail=583`), `d3d9/device` 0 driver bugs, `d3d10core`/`dxgi` 0 `HAL_ONLY_FAIL` | **`39/39` (100%)** (`18/18` x64, `21/21` wow64) |
| [`win7-x86-dxmt.json`](baselines/win7-x86-dxmt.json) | Win7 SP1 x86 (native 32-bit) | **DXMT Neptune** ([HongyuS/dxmt](https://github.com/HongyuS/dxmt) @ [a6921ad](https://github.com/HongyuS/dxmt/commit/a6921addf2d0c5b09de12cb2421fbfdc0acb4e0b)) | **PASS (0/7)** | `324/0/1` (`MTL_DEBUG_LAYER=1`: `324/0/1`, `0` errs) | `185,198` exec (`11` mods, `fail=279`), `d3d9/device` **`157,317/1` (`99.9994%`)**, `d3d10core`/`dxgi` 0 `HAL_ONLY_FAIL` | **`21/21` (100%)** |
| [`win7-x64-d3dmetal.json`](baselines/win7-x64-d3dmetal.json) | Win7 SP1 x64 (`x64` + `wow64`) | **ARM64 Apple D3DMetal 4.0b4** (user-supplied) | **PASS (0/7)** | `300/2/3` (`13/13` CRCs identical) | `361,073` exec (`21` mods, `fail=420`), `d3d9/device` 0 driver bugs, `0 HAL_ONLY_FAIL` on `d3d10core`/`d3d11`/`dxgi` | **`37/39`** (`17/18` x64, `20/21` wow64 — only upstream `dx11.rgb32_texture2d`) |
| [`win7-x86-d3dmetal.json`](baselines/win7-x86-d3dmetal.json) | Win7 SP1 x86 (native 32-bit) | **ARM64 Apple D3DMetal 4.0b4** (user-supplied) | **PASS (0/7)** | `300/2/3` (`13/13` CRCs identical) | `185,197` exec (`11` mods, `fail=197`), `d3d9/device` **`157,316/1` (`99.9994%`)**, `0 HAL_ONLY_FAIL` on `d3d10core`/`d3d11`/`dxgi` | **`20/21`** (only upstream `dx11.rgb32_texture2d`) |

### Known Upstream Notes
- **Apple D3DMetal 4.0 beta 4**: `R32G32B32_FLOAT` Texture2D row-stride handling (`dx11.rgb32_texture2d`, Layer 0 `rgb32_tex2d_update_padded`) and multi-slot VS Stream Output (`so_vs_multislot`) are upstream D3DMetal 4.0b4 limitations. All NULL-IB `DrawIndexed*` and `CreateRenderTargetView(Buffer)` upstream SIGSEGVs are safely guarded in `libd3dmetal-native.dylib` and `neptune_umd`.
- **Native Win7 x86 `d3d8/device`**: Excluded from automated native `x86` runs due to a guest-side `4096×2160 → 400×300` fullscreen mode-switch stall (`d3d8/device` passes cleanly under `wow64` on Win7 x64).
