# Layer 0: Host-Side Native Backend Gate (`npt_backend_test`)

Pure-`arm64`, backend-agnostic host conformance binary that dynamically `dlopen()`s either `libdxmt-native.dylib` or `libd3dmetal-native.dylib` with **zero VM boot overhead** (~150–400 ms) and **zero link-time dependency** on either backend.

## Build

```bash
Source/probes/win7-d3d/host-native/build.sh
```

Produces `Source/Build/Win7-Tests/host/npt_backend_test` (pure `arm64`, linked only against `libc++.1.dylib` and `libSystem.B.dylib`).

## Usage

```bash
# Default DXMT backend (Source/Build/GPU-arm64/lib/libdxmt-native.dylib)
Source/Build/Win7-Tests/host/npt_backend_test --backend dxmt --json /tmp/layer0-dxmt.json

# DXMT with Metal API validation enabled
MTL_DEBUG_LAYER=1 Source/Build/Win7-Tests/host/npt_backend_test --backend dxmt

# DXMT with forced software BC decompression
DXMT_FORCE_BC_EMULATION=1 MTL_DEBUG_LAYER=1 Source/Build/Win7-Tests/host/npt_backend_test --backend dxmt

# Native ARM64 D3DMetal 4.0 beta 4+
Source/Build/Win7-Tests/host/npt_backend_test \
  --lib /path/to/libd3dmetal-native.dylib \
  --d3dmetal-framework "/path/to/D3DMetal.framework" \
  --json /tmp/layer0-d3dm.json
```

### CLI Options

| Flag | Description |
|---|---|
| `--backend dxmt\|d3dmetal` | Select default backend dylib under `Source/Build/GPU-arm64/lib/` (default: `dxmt`) |
| `--lib <path>` | Explicit backend dylib path (overrides `--backend` path resolution) |
| `--d3dmetal-framework <path>` | Sets `D3DMETAL_FRAMEWORK_PATH` prior to `dlopen()` |
| `--json <path>` | Write structured JSON report (`summary`, `crcs`, per-check `results`) |
| `--out <path>` | Mirror stdout line output to a text file |
| `--filter <substr>` | Run only test groups whose name contains `<substr>` |
| `--stress-iters <N>` | Iteration count for `teardown_stress` (default: `50`) |
| `--allow-crash-probes` | Run probes known to crash on D3DMetal 4.0b4 (e.g. `SemanticName==NULL` SO hole) |
| `--list` | Print all test group names and exit |

## Test Coverage

1. **Embedder ABI (`embedder_abi`)**: Auto-detects `dxmt_` vs `dmn_` prefix, verifies `DXN_ABI_VERSION == 1`, `CreateDXGIFactory1` / `EnumAdapters1`, and kqueue-backed `*_event_{create,dup_fd,close}`.
2. **Upstream DXMT Native Suite (181 checks)**: All checks from `dxmt/tests/native/d3d11_test.cpp` (`device_info`, `format_support`, `buffer_roundtrip`, `dynamic_external` [auto-`[SKIP]` when backend omits `d3d11_buffer_bind_external_fd`], `texture_roundtrip`, `staging_update`, `draw_*`, `compat_shapes`, `depth`, `blend_additive`, `msaa_resolve`, `compute`, `query_event` [1 ms bounded poll fix], `fence_event`, `srgb_write`, `bc1_texture` across all upload paths).
3. **Win7 / Neptune Regression Guards**:
   - `rgb32_formats`: `R32G32B32_{FLOAT,UINT,SINT,TYPELESS}` `CheckFormatSupport`, Texture2D (12-byte tight + padded `UpdateSubresource`), Texture1D, Typeless+Float view, `UINT`/`SINT` `ld`, and typed `Buffer<float4>` SRV probe.
   - `stream_output`: VS-only single-slot SO, multi-slot (`OutputSlot 0 & 1`) + `SemanticName == NULL` hole SO, indexed `DrawIndexed` SO, real GS `PointStream` + SO, and real GS `TriangleStream` + SO (both `D3D11_SO_NO_RASTERIZED_STREAM` and `RasterizedStream = 0` with RTV+PS verification).
   - `queries_timestamp_so`: `D3D11_QUERY_TIMESTAMP_DISJOINT` + `D3D11_QUERY_TIMESTAMP`, plus `D3D11_QUERY_SO_STATISTICS` (records clean `[SKIP]` if backend returns `E_NOTIMPL`).
   - `shared_linear_export`: `DXN_MISC_LINEAR_EXPORT` (`0x40000000`) alone and combined with `D3D11_RESOURCE_MISC_SHARED` cross-device `GetSharedHandle` -> `OpenSharedResource` pixel readback.
   - `triton9_sm4_shader`: Offline-assembled SM4.0 DXBC pair modeling `tritonDDI9_ff.c` (`cb0[105]`, `cb2[11]`, sparse `o1`/`o3` linkage, WVP `dp4` + half-pixel `mad`, `Texture2D` sample + saturate modulate).
   - `teardown_stress`: Rapid `N`-iteration device create/draw/flush/release loop catching async encode-thread teardown UAFs.
