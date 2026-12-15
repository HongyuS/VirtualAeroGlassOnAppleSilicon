# `vag-dxtest` — Layer 2 DirectX Pixel-Differential Conformance Suite

Self-contained Windows 7 SP1 (x86 & x64) DirectX 8 / 9 / 9Ex / 10 / 10.1 / 11 pixel-differential test binary with zero UCRT, zero MinGW runtime DLLs, and zero runtime `D3DCompiler` dependency.

## Build (macOS with Homebrew `mingw-w64`)

```bash
python3 Source/probes/win7-d3d/dxtest/build.py
```

Outputs (git-ignored):
- `Source/Build/Win7-Tests/dxtest/vag_dxtest_x86.exe`
- `Source/Build/Win7-Tests/dxtest/vag_dxtest_x64.exe`
- `Source/Build/Win7-Tests/dxtest/manifest.json`

`build.py` automatically runs `objdump -p` on both binaries and fails the build if any DLL outside `{KERNEL32.dll, USER32.dll, GDI32.dll, msvcrt.dll}` is statically imported. All DirectX DLLs (`d3d8.dll`, `d3d9.dll`, `d3d10.dll`, `d3d10_1.dll`, `d3d11.dll`) are loaded dynamically at runtime via `LoadLibraryA`.

## Usage (Windows 7 Guest)

```bat
vag_dxtest_x64.exe --out-dir C:\vag-tests\diff --json C:\vag-tests\dxtest_x64.json
vag_dxtest_x86.exe --suite all --out-dir C:\vag-tests\diff --json C:\vag-tests\dxtest_x86.json
```

### CLI Options

| Flag | Description |
|---|---|
| `--suite all\|dx8\|dx9\|dx9ex\|dx10\|dx11` | Select suite (default: `all`; `dx8` is x86-only) |
| `--filter <substr>` | Run only tests whose name contains `<substr>` |
| `--out-dir <dir>` | Directory for 3-panel failure diff PNGs (`<test>_diff.png`) |
| `--json <file>` | Write structured JSON report |
| `--ref-dll <path>` | Explicit path to optional `d3dref9.dll` for live `D3DDEVTYPE_REF` oracle |
| `--tol <N>` | Default per-channel RGBA tolerance (default: `2`) |
| `--list` | List matching test names and exit |

## Oracles & Diff PNG Output

- **DX10 / DX10.1 / DX11 / D3D10Level9 (`FL 9_1–9_3`)**: In-process live **HAL vs Win7 inbox `WARP`** (`[ORACLE=WARP]`).
- **DX8 / DX9 / DX9Ex**: Auto-detects `--ref-dll`, `C:\vag\ref\d3dref9.dll`, or `d3dref9.dll` on `PATH` for live **HAL vs `D3DDEVTYPE_REF`** (`[ORACLE=REF]`); automatically degrades to exact analytical golden expectations (`[ORACLE=GOLDEN]`) when absent.
- **Diff PNG**: On any pixel mismatch exceeding tolerance, writes `<out_dir>/<test_name>_diff.png` as a side-by-side 3-panel image `[HAL | REF/WARP/EXPECTED | 10x Amplified Diff]` using a built-in zero-dependency PNG encoder.

## Suites & Tests

- **`dx9` (`suite_dx9_align.cpp`)**: `ff_vs_halfpixel`, `vs_alignment_parity`, `border_sampler_right_edge`, `tss_tex_transform_and_const`, `vpos_center`, `partial_texblt_and_x8r8g8b8`
- **`dx9ex` (`suite_dx9ex.cpp`)**: `presentex_and_state`, `shared_texture_openresource`, `d3d10level9_fl9x`, `dxva2_nv12_probe`
- **`dx8` (`suite_dx8.cpp`, x86-only)**: `xyzrhw_and_tl`, `tss_modulate_managed`, `stateblock_copyrects`
- **`dx10` / `dx11` (`suite_dx10_11.cpp`)**: `dx10.draw_blend_srv`, `dx10_1.fl10_1_msaa`, `dx11.basic_cbuf_tex_srgb_depth`, `dx11.rgb32_texture2d`, `dx11.stream_output_vs_and_gs`, `dx11.compute_uav_atomic`, `dx11.bc1_texture_upload`, `dx11.deferred_context_cmdlist`
