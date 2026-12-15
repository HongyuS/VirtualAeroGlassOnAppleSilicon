# Windows 7 Benchmarks & Performance Highlights

All benchmarks below were measured on **Windows 7 SP1 (x64 & x86)** with **zero-hack WDDM 1.1 Aero Glass** enabled (no `CompositionPolicy`, `Force10OnWDDM1_0`, or forged WinSAT XML), running on **Apple M4 Max** (`12` vCPUs, default `X87Mode=balanced`, `60 Hz` Aero ON) on `main` (`06d4aea5` / `ad4db52b` / `76df7855`, driver `8.17.1.58147`, with historical `pkg58143` notes where preserved screenshots reflect earlier DX10/DX11 peak runs) under `HybridHypervisor 2.3` + `viogpu3d.sys` / `neptune_umd.dll` (`neptune_umd_x86.dll`) → `virglrenderer` → `DXMT` → `Metal`.

---

## 1. Classic Windows 7 SP1 Suites (x64 & x86)

| Benchmark | Result (`06d4aea5` / `8.17.1.58147`, 12 vCPU) | Key Subscores / Details | Screenshot |
|---|---|---|---|
| **Windows Experience Index (`winsat formal`, 60 Hz)** | **7.9 Base** | CPU `7.9`, Memory `7.9`, Aero Graphics `7.9`, Gaming `7.9`, Primary Disk `7.9` (`VideoEncode=7.9`) | [WEI_ControlPanel.png](../Source/screenshots/WEI_ControlPanel.png) |
| **3DMark 06** (DX9, `1280×1024`) | **`40,118`** | SM2.0 `14,003` (`GT1 118.19`, `GT2 115.20 fps`), HDR/SM3.0 `17,903` (`HDR1 232.03`, `HDR2 126.03 fps`), CPU `16,601` (`CPU1 5.713`, `CPU2 7.718 fps`) | [3DMark06_Score.png](../Source/screenshots/3DMark06_Score.png) |
| **3DMark Vantage** (DX10, Performance + F1–F6) | **`P49,433`** *(`pkg58143`)* | GPU `70,548` (`GT1 190.83`, `GT2 223.02 FPS`), CPU `26,046` (`CPU1 4088.06`, `CPU2 22.37 OPS`), FT4 GPU Cloth `58.00 FPS` | [3DMarkVantage_Score.png](../Source/screenshots/3DMarkVantage_Score.png) |
| **3DMark 11** (DX11, Performance `1280×720`) | **`P14,360`** *(DXMT v0.81)* / **`P24,790`** *(ARM64 D3DMetal 4.0b4)* | DXMT v0.81 (`pkg58151`): Graphics `13,574` (`147.26 / 74.19 / 83.74 / 28.12 FPS`), Physics `18,516`, Combined `15,925` (`0` WPF black lines); optional ARM64 D3DMetal 4.0b4: Graphics **`29,630`** (`173.38 / 155.80 / 187.76 / 73.87 FPS`), Physics `17,530`, Combined `15,458` | [3DMark11_Score.png](../Source/screenshots/3DMark11_Score.png) |
| **PCMark 7** (`PCMark suite`, 60 Hz Aero ON) | **`6,962`** | `Graphics - DirectX 9`: `153.53 fps`, Video playback `23.96 fps`, Data decrypting `290.13 MB/s` | [PCMark7_Score.png](../Source/screenshots/PCMark7_Score.png) |
| **PCMark Vantage x64** (`1440×810`, all 8 `Status=0`) | **`15,895`** | Memories `8,450`, TV & Movies `7,143`, Gaming `18,369`, Music `12,194`, Comm `20,629`, Prod `18,608`, HDD `10,488` | [PCMarkVantage_x64_Score.png](../Source/screenshots/PCMarkVantage_x64_Score.png) |
| **PCMark Vantage x86** (`1440×810`, all 8 `Status=0`) | **`13,335`** | Memories `6,216`, TV & Movies `5,726`, Gaming `16,894`, Music `8,220`, Comm `15,675`, Prod `15,661`, HDD `10,443` | [PCMarkVantage_x86_Score.png](../Source/screenshots/PCMarkVantage_x86_Score.png) |
| **`winsat mediaex` & `winsat dwm`** (60 Hz) | **`151 / 150 (TRUE)`** · **`521,088 MB/s`** | `mediaex`: 1080p H.264 `151`, 1080p VC-1 `151`, 1080i MPEG2 `297`; DWM: `521,088 MB/s` (x64) / `483,207 MB/s` (x86); raw `mem`: `219,692 MB/s` (x64) / `215,081 MB/s` (x86) | — |
| **CPU-Z 3.02.1** (`17.01.64` / `17.01.32`, 12T) | **`745.2` ST / `8,687.4` MT** (x64 GUI) | x64 CLI peak ST **`750.72`** (`11.66×` GUI scaling); x86 native `80.2 / 892.7` (up to `80.5 / 946.5`), WoW64 `81.4 / 896.1` (up to `82.3 / 947.2`) | [CPUZ_x64_Score.png](../Source/screenshots/CPUZ_x64_Score.png) |
| **7-Zip 26.06** (`b 2 -md23 -mmt12`) | **`99,892`** (x64) / **`71,504`** (x86) | x64 Pass 1 `92,810` C / `106,975` D (`-mmt1` `8,179`, default 12T `95,468`); x86 `-mmt1` `5,727`, default 12T `66,231` | — |
| **WinSAT `cpuformal`** (12 vCPUs) | **Dshow `0.454 s`** (x64) / **`0.588 s`** (x86) | x64: Multi LZW `2,297.3` (formal), Vista `6,217.5`, SHA1 `6,931.7 MB/s`; x86: Multi LZW `1,998.0`, AES `1,131.7`, Vista `7,063.0`, SHA1 `5,932.6 MB/s` | — |

---

## 2. Expanded Dual-Arch Benchmark Suite (x64 & x86)

Measured on `06d4aea5` / `ad4db52b` / `76df7855` (12 vCPUs on Apple M4 Max, `X87Mode=balanced`, `0` fault markers):

| Benchmark | Configuration | Win7 SP1 x64 | Win7 SP1 x86 | Screenshot |
|---|---|---|---|---|
| **Cinebench R15** (64-bit) | 12C/12T GUI · CLI (`-cb_cpux` / `-cb_cpu1`) | **`3,158 cb`** (GUI) · **`3,067.48 / 284.22 cb`** (CLI 12T / ST, `10.79×`) | N/A (x64-only) | [CinebenchR15_Score.png](../Source/screenshots/CinebenchR15_Score.png) |
| **Unigine Heaven 4.0** | `1280×720` High, AA Off (D3D11 Normal Tess / D3D9) | **D3D11 `77.31 FPS`** (`20,151` frames) / **D3D9 `235.31 FPS`** (`61,313` frames) | — | [UnigineHeaven_D3D11.png](../Source/screenshots/UnigineHeaven_D3D11.png) |
| **Unigine Valley 1.0** | `1280×720` High, AA Off (D3D11) | **D3D11 `61.11 FPS`** (`11,452` frames) | — | [UnigineValley_D3D11.png](../Source/screenshots/UnigineValley_D3D11.png) |
| **CoreMark v1.02** | ST / 12T | **`39,259` / `429,869`** (`10.95×`) | **`32,778` / `359,695`** (`10.97×`) | — |
| **Whetstone 1.2** | Single-thread (`MWIPS`) | **SSE2 `3,649.9`** | **Pure x87 `1,999.8`** vs **SSE2 `1,994.9`** | — |
| **STREAM 5.10** (`228.9 MiB`) | 12T Copy / Scale / Add / Triad | **`241.1 / 237.1 / 246.6 / 250.0 GB/s`** (ST `55.5–73.2`) | **`243.2 / 240.3 / 250.5 / 252.1 GB/s`** (ST `52.2–54.7`) | — |
| **SQLite 3.55.0 `speedtest1`** | `--memdb --size 100` *(lower is better)* | **`2.875 s`** | **`3.742 s`** | — |
| **zstd v1.6.0 / lz4 v1.11.1** | Compress / Decompress (`MB/s`) | zstd `-b1` **`378.5 / 1,327.7`**, `-b3` `250.7 / 1,238.6`; lz4 `-b1` **`486.8 / 3,120.0`** | zstd `-b3` `205.6 / 1,000.9`; lz4 `-b1` **`429.0 / 2,630.0`** | — |
| **VideoLAN x264 `r3222`** | 720p YUV420p (120f), `--preset medium --crf 23` | ST **`9.27`** / 12T **`83.04 fps`** (`8.96×`) | ST **`7.54`** / 12T **`70.30 fps`** (`9.32×`) | — |
| **Stockfish 17.1 AVX2** | ST / 12T (`nps`) | **`688.5K`** (`688,523`) / **`11.02M`** (`11,019,422`) | N/A (x64 AVX2) | — |
| **y-cruncher v0.8.5.9543** | Pi 25M compute *(lower is better)* | **`13-HSW`** (AVX2/FMA3): **`28.00 s`** (1T) / **`5.83 s`** (12T) | **`04-P4P`** (SSE2): **`13.83 s`** (1T) / **`1.46 s`** (12T, `9.49×`) | — |
| **Super PI Mod 1.5 XS** | `1M` (19 iters, `x87=balanced`) | **`12.51 s`** (WoW64) | **`12.61 s`** (native x86) | — |
| **Microsoft DiskSpd v2.0.21a** | `-c256M -d15 -W5 -Sh -L` (R / W) | Seq 1M QD8 **`2,688 / 2,699 MB/s`** (`2.70 GB/s`); Rnd 4K QD32 **`25.5k / 20.2k IOPS`**; QD1 **`20.5k / 15.2k IOPS`** (`0.048 / 0.065 ms`) | Seq 1M QD8 **`2,239 / 2,529 MB/s`**; Rnd 4K QD32 **`24.4k / 18.2k IOPS`**; QD1 **`19.8k / 15.7k IOPS`** (`0.050 / 0.063 ms`) | — |
| **CrystalDiskMark 6.0.2** | `1 × 100MiB`, `C:` (R / W `MB/s`) | SeqQ32T1 **`2,409.7 / 2,498.5`**, 4K Q8T8 `92.26 / 89.28`, Q32T1 `84.62 / 83.54`, Q1T1 `76.48 / 63.88` | SeqQ32T1 **`2,068.7 / 2,175.9`**, 4K Q8T8 `91.09 / 86.94`, Q32T1 `79.44 / 81.65`, Q1T1 `71.73 / 61.41` | [CrystalDiskMark_x64.png](../Source/screenshots/CrystalDiskMark_x64.png) |

---

## 3. Key CPU & GPU Optimizations (`06d4aea5`)

- **Refactored Tier-1 `YMM8..15` Register Cache & 256-Bit `VPMOVMSKB` `SHRN` Fusion**:
  - Backward `O(N)` liveness hints, smart write-through vs. bounded write-back (eliminating Apple Silicon TSO store-burst stalls), Belady eviction with cold one-shot bypass, write-through loop-resident pinning, and 13 expanded cache-preserving VEX fast paths (`vpmuludq`, `vpmaddwd`, FEAT_I8MM `vpmaddubsw`, shifts, `vpshufd`, blends, broadcasts).
  - Live Win7 x64 A/B verified gains: **`+8.0%`** `avx2_12ymm_fma` ON vs. OFF (`95.51` vs. `88.40 GFLOP/s`; `+46.1%` vs. initial cache), **`-31.2%`** `y-cruncher 13-HSW` 12T compute time (`5.83 s` vs. `8.48 s`; `-13.0%` 1T ON vs. OFF), **`+5.1%` ST / `+1.7%` 12T** Stockfish 17.1 AVX2, and **`+72.6%`** 256-bit `VPMOVMSKB` `SHRN` scan throughput (`61.6` vs. `35.7 GB/s`).
- **108/108 SDM-Exact `accurate` x87 & Inline `FILD m64` / `FISTTP`**:
  - Three-tier `X87Mode` (`accurate`, `balanced` default, `fast`) with exact integer-only inline x87 paths passing **`108/108`** differential TCG checks in `accurate` mode, plus precision-safe inline `FILD m64` (`DF /5`) and `FISTTP m16/m32/m64` across both x64 Turbo (`d26..d31` coexisting with resident `ymm0–ymm7` upper halves) and native 32-bit resident x87 pipelines.
  - Live Win7 A/B verified gains: **`7.88×`** faster `x87_fild_fisttp_i64` on Win7 x86 (`81.28 ns → 10.31 ns`), **`3.4×–4.6×`** faster on x64 (`2.63 ns`), lifting x86 pure-x87 Whetstone to **`1,999.8 MWIPS`** (matching SSE2).
- **Core HVDBT, Minimal Zydis v4.1.1 & `IA32_ARCH_CAPABILITIES` KVA Shadow Immunity**:
  - Vendored minimal **Zydis v4.1.1** decoder (`288/288` ISA completeness audit), fault-exact deferred flag deoptimization, 64K indirect-branch hash table, lock-free CPL0 present-PTE software-bit CAS, 5-level fine-grained shadow PT locks, linearizable `note_ring` overflow (bounded CAS + `SEQ_CST` 2-level bitmap), and `IA32_ARCH_CAPABILITIES` / `SPEC_CTRL` / `PRED_CMD` hardware immunity advertising (`KvaShadowEnabled=0` in Windows 7, reducing `nt_yield_execution` latency `-4.9%`).
  - Paired with native EL0 `LSL`/`LAR`/`MOV CR8`/`MOV SEG`/inline `RDTSCP`/`FXSAVE`/`FXRSTOR`, EL1 ACPI PM timer (`0x608`), `DBGBVR0_EL1` hardware breakpoint boundary stepping, EL1 `CPUID` cache, native 32-bit `tr_compat` addressing, and AES-NI round-chain fusion.
- **D3D8/D3D9Ex-on-D3D11 Bridge (`tritonDDI9*`), DXMT v0.81 & Optional Pure-ARM64 Apple D3DMetal 4.0b4+**:
  - Zero-IPC shared-memory command rings (plus exact-slice `UpdateSubresource` default-ring fallback for D3DMetal), coalesced dirty-range uploads, opaque-alpha sampling enforcement (eliminating 3DMark 11 WPF black vertical lines), fixed-function half-pixel & integer vertex unpacking, static fan index buffers, draw-state caching, YUV/DXVA2 video processor support (for VMR9 / PCMark Vantage TV & Movies), and adaptive DWM-queued presentation pacing.
  - Upgraded host DXMT to `3Shain/dxmt` **v0.81** (`ca4f7fb1`, `AIRCONV_VERSION 35`): cross-dimension `CopySubresourceRegion`, `DXGI_FORMAT_R32G32B32_*` emulation with synthetic alpha=1.0 on typeless float SRVs, multi-slot / indexed VS & GS Stream Output, zero-viewport SO Metal validation safety, safe immediate-context drain on teardown (`WaitUntilGPUIdle`), and persistent `DXMT_SHADER_CACHE_PATH` shader caching.

---

## 4. DirectX Backend Comparison (`pkg58151`, Win7 SP1 on Apple M4 Max)

Apples-to-apples comparison on identical `viogpu3d` / `neptune_umd` driver **`8.17.1.58151`** (`12` vCPUs, pure `arm64`, zero Rosetta 2, `100%` Health Gate pass):

| Benchmark / Metric | Legacy DXMT (`1fe2e75`) | **DXMT v0.81 (`ca4f7fb1`, Built-in)** | **ARM64 Apple D3DMetal 4.0b4 (Optional)** |
|---|---|---|---|
| **3DMark 11 Performance (`720p`, D3D11)** | `P13,981` (GFX `13,304`) | **`P14,360` (`+2.7%`)** (GFX `13,574`, Comb `15,925` `+9.0%`) | **`P24,790` (GFX `29,630`, `2.18×`, GT4 `2.63×`)** |
| **Unigine Heaven 4.0 D3D11 (`720p`)** | `78.33 FPS` | **`79.56 FPS` (`+1.6%`)** | **`105.09 FPS` (`1.32×`)** |
| **Unigine Heaven 4.0 D3D9 (`720p`)** | `228.17 FPS` | **`235.44 FPS` (`+3.2%`, `4.34×` vs D3DMetal)** | `54.24 FPS` |
| **3DMark 06 (`1280×1024`, D3D9)** | `39,875` | **`40,800` (`+2.3%`, SM3 `18,454` `+5.2%`, `2.28×`)** | `17,928` |
| **`winsat dwm -v` (Win7 x64 / x86)** | `479,011 MB/s` | **`472,062` / `473,710 MB/s` (`~1.85×`)** | `253,791` / `257,570 MB/s` |
| **Layer 0 `npt_backend_test`** | `316/0/1` | **`324/0/1`** (`MTL_DEBUG_LAYER=1`: `0` errs) | `300/2/3` (`--filter guards`: `24/0/0`) |
| **Layer 2 `vag-dxtest` (x64 + wow64 + x86)** | `60/60 (100%)` | **`60/60 (100%)`** | `57/60` (only upstream `dx11.rgb32_texture2d`) |

> Built-in **DXMT v0.81** is recommended as the everyday default (zero setup, 100% pixel-diff conformance, fastest Aero DWM and DX8/DX9 performance). Optional pure-`arm64` **Apple D3DMetal 4.0b4+** (user-supplied via **D3DMetal Setup…**) excels on heavy DirectX 11 workloads.
