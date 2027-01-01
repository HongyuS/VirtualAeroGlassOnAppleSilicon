# XP x86 Neptune 传输与图形探针

[当前 XP 图形兼容性、dxdiag 与 3DMark 测试范围](COMPATIBILITY.md)

当前 XP SP3 x86 Guest Tools 使用原生 XPDM 显示驱动和系统 OpenGL ICD，无需向游戏目录复制 DLL。构建与安装请参阅 [XP-BUILD.md](../../tools/WinGuestTools/XP-BUILD.md)。

## 早期应用局部 DLL 实验记录

以下步骤仅用于有快照的隔离测试副本。早期Neptune 驱动包安装自研 XPDM 显示 DLL `vagdisp.dll`，默认使用 XP 自带的 `framebuf.dll`。D3D9、D3D8、DirectDraw/D3D7 和 OpenGL 仍从应用目录加载，共用 `xpnpt.sys` 的 Neptune 传输。

- **v0.3**：`xpnpt.sys` 常驻 WDM VirtIO-GPU/Neptune 传输驱动（`\\.\XpNeptune0`，当时的 IOCTL ABI v1）+ `xptri.exe`（直连 Neptune v2 D3D11 离屏渲染与 `StretchDIBits` 窗口显示）。
- **v0.4（P4）**：抽取无 WDDM 依赖的 Triton D3D9 核心（`triton9/`），封装可复用 Neptune v2 D3D11 客户端（`xpnpt_d3d11.{h,c}`），实现应用目录内局部 `d3d9.dll`（`Direct3DCreate9` → `IDirect3D9` → `IDirect3DDevice9` → `Clear` / `DrawPrimitive` / `DrawPrimitiveUP` / `DrawIndexedPrimitive` / `Present`），并通过标准 `<d3d9.h>` 程序 `d3d9test.exe` 在 XP SP3 x86 真机虚拟环境实测通过。
- **v0.5**：接通 Neptune `workaround_offset` / `NPT_WA_*` 协商；扩展 `xpnpt_d3d11` 与 `d3d9.dll` 支持 2D 纹理（含 mipmap、格式转换、BC1/2/3 与分条上传）、采样器、FF 多阶段 TSS、混合/Alpha 测试/裁剪矩形、Render-To-Texture (RTT)、FF 平行光光照、`TRIANGLEFAN` 展开、最小 `CreateStateBlock` 及 SM3.0（`vs_3_0`/`ps_3_0` + `texld`）；使用用户本地下载的 GPTK 4.0 beta 4 在 **DXMT 与 Apple D3DMetal 双后端**完成 **8/8 PASS** 实测。

## 架构与文件

正式可分发驱动源码及构建入口位于 [drivers/xp-neptune](../../drivers/xp-neptune/)。此目录只保留实验工具、测试及其构建脚本。

- [xpnpt_ioctl.h](../../drivers/xp-neptune/xpnpt_ioctl.h)：共享 C89 IOCTL ABI（`\\.\XpNeptune0`，当前版本由 XPNPT_ABI_VERSION 定义）。
- [xpnpt.c](../../drivers/xp-neptune/xpnpt.c)：VirtIO GPU（`1af4:1050`）的 WDM 下层过滤驱动。通过控制队列提供 Neptune 传输，使用 BAR4 保存共享 blob，通过 `KeStackAttachProcess` 解映射用户态 MDL。
- [vagdisp.c](../../drivers/xp-vbe/vagdisp.c)：XPDM GDI 显示驱动。经 `EngDeviceIoControl` 向 `vagvbe.sys` 枚举、设置模式和映射帧缓冲，GDI 直接在映射的 RGB565 或 32 位表面绘制。
- [xpnpt_d3d11.h](../../drivers/xp-neptune/xpnpt_d3d11.h) · [xpnpt_d3d11.c](../../drivers/xp-neptune/xpnpt_d3d11.c)：可复用 Neptune v2 D3D11 客户端（128 KiB 命令环 + 2 MiB 回读区，支持 Buffer/Tex2D（含 mip）/SRV/RTV（指定 mip）/DSV/Sampler/VS/PS/IL/RS/DS/Blend/CB/Scissor/IndexedDraw/CopyResource/RESOURCE_MAP、`RING_WA_OFF` workaround 协商；缓冲分块与 2D 纹理分条 `has_box=1` 上传）。
- [triton9/](../../drivers/xp-neptune/triton9/)：从上游 Mesa Triton 抽取的无 WDDM 核心（`tritonDxbc.{h,c}`、`tritonDDI9_sm4.h`、`tritonDDI9_shader.c`、`tritonDDI9_ff.c`，MIT），配独立 `tritonDDI9.h` 与 WDK 7.1 兼容头（`compat/{stdint.h,triton_log.h,npt_workaround.h}`）。`npt_workaround.h` 已与宿主 `npt_library.h` 位定义对齐，并通过 `npt_set_host_workaround_flags` 在运行期接收宿主标志。
- [xpd3d9.cpp](../../drivers/xp-neptune/xpd3d9.cpp) · [xpd3d9.def](../../drivers/xp-neptune/xpd3d9.def)：局部 `d3d9.dll` COM 实现（`IDirect3D9`、`IDirect3DDevice9`、`IDirect3DTexture9`、`IDirect3DSurface9`（后备缓冲及纹理 mip）、`IDirect3DVertexBuffer9`、`IDirect3DIndexBuffer9`、`IDirect3DVertexDeclaration9`、`IDirect3DVertexShader9`、`IDirect3DPixelShader9`、`IDirect3DStateBlock9`）。
- [d3d9test.cpp](d3d9test.cpp)：标准 `<d3d9.h>` 8 项验证套件（Test 1: `FF-XYZRHW`；Test 2: `FF-3D+VB+ZBuf`；Test 3: `SM2.0-VS/PS`；Test 4: `Tex2D+FF+Fan`；Test 5: `Blend+ATest+Scissor`；Test 6: `RTT+IB+DIP`；Test 7: `FF-Lighting`；Test 8: `SM3.0-texld`）。
- [xptri.c](xptri.c) · [lab.c](lab.c) · [xpnpt.inf](../../drivers/xp-neptune/xpnpt.inf) · [build.cmd](build.cmd) · [make-iso.sh](make-iso.sh)：原有探针、安装/卸载工具与 WDK 7.1 ISO 构建脚本。

## 实测环境和复现

### 单 GPU XPDM 实验

在采用 `virtio-vga-gl` 的 XP SP3 x86 测试副本中，管理员运行：

```bat
D:\build.cmd
cd /d C:\xpnpt
lab install
```

重启并确认 `lab abi` 显示预期的传输版本后，运行 `lab use-display` 并再次重启。用显示属性切换 32 位和 16 位模式，检查桌面刷新，再用应用目录中的测试程序验证原有 Neptune 路径。恢复时运行 `lab restore-display` 并重启。也可以通过安装前快照恢复。

`build.cmd` 同时输出可复制到其他 XP 测试机的 `C:\xpnpt\package`。管理员从 `driver` 目录运行 `lab.exe install`，重启后运行 `lab.exe use-display` 再重启。将 `app-local` 中的四个 DLL 一起部署到目标应用的 EXE 旁。D3D8、DirectDraw/D3D7 和 OpenGL 使用同目录的 Neptune D3D9 实现。这是早期应用局部 DLL 实验流程，现已支持原生 DirectDraw/D3D HAL 和 OpenGL ICD，正式安装请使用 Guest Tools。

首轮单 GPU 验证中，XP SP3 x86 冷启动后报告 `vagdisp.dll` 为活动显示驱动。800×600×32、1024×768×16、1280×800×32 的模式切换及 GDI 像素读写均通过。Neptune ABI 2 与 DXMT 后端上，D3D9 探针通过 26/26 项，D3D8、DirectDraw/D3D7、OpenGL 探针各通过 4/4 项。

XPDM 通过 `vagvbe.sys` 将光标形状、位置和显隐状态传到 `xpnpt.sys`。Neptune 在控制队列上传位图，在 VirtIO-GPU 队列 1 更新光标。支持最大 64×64 的预乘 BGRA 和可表达为透明、黑色、白色的单色光标。需要反色、超尺寸或上传失败时由 GDI 模拟。现有异步 DirectScanout 绘制的备用箭头只在硬件光标未接管时使用。窗口化 3D 仍通过现有 Present 路径显示。

### 历史双设备实验

1. 独立 XP 副本 + WDK 7.1（`C:\WinDDK\7600.16385.1`）+ 安装前可回滚快照。
2. QEMU 启动参数保留 `VGA` 作为主桌面输出、`virtio-gpu-gl-pci` 作为副加速卡且 `max_outputs=1`（**不要使用 `max_outputs=0`**）。
   - **DXMT 后端**：`NPT_BACKEND=dxmt`、`DXMT_LOG_LEVEL=info`、`DXMT_PROFILE=1`、`NPT_DEBUG=profile`。
   - **Apple D3DMetal 后端**：只读挂载本地 `Game_Porting_Toolkit_4.0_beta_4.dmg` 及其中嵌套的 `Evaluation environment for Windows games 4.0 beta 4.dmg`，设置 `NPT_BACKEND=d3dmetal`、`D3DMETAL_FRAMEWORK_PATH=<挂载路径>/redist/lib/external/D3DMetal.framework`、`NPT_DEBUG=profile`（切勿将 Apple 专有二进制提交进仓库）。
3. 执行 `./make-iso.sh` 打包并挂入实验机，XP 管理员命令行运行：

```bat
D:\build.cmd
cd /d C:\xpnpt
lab install
lab
d3d9test --hold 8
lab remove
sc query xpnpt
d3d9test
sc query vagvbe
```

## v0.5 实测结果（2026-12-27，DXMT vs Apple D3DMetal 4.0 beta 4）

- **编译**：WDK 7.1 XP x86 下全部目标（`xpnpt.sys`、`lab.exe`、`xptri.exe`、`triton9`、`xpnpt_d3d11.c`、`xpd3d9.cpp`、`d3d9.dll`、`d3d9test.exe`）**零错误零警告**。
- **双后端对比**：

| 项目 | DXMT (`libdxmt-native.dylib`) | Apple D3DMetal 4.0 beta 4 (`libd3dmetal-native.dylib`) |
|---|---|---|
| VirtIO capset / wire | `capsets=3 wire=2 caps=0x000000b6` | `capsets=3 wire=2 caps=0x00000041` |
| directx-native ABI（当时实验日志） | ABI 1 | ABI 1 |
| Test 1 (`FF-XYZRHW`) | `bg=(10,40,40) top=(210,23,23) br=(36,193,26) PASS` | `bg=(10,40,40) top=(210,23,23) br=(36,193,26) PASS` |
| Test 2 (`FF-3D+VB+ZBuf`) | `center=(0,255,0) outer=(255,0,0) PASS` | `center=(0,255,0) outer=(255,0,0) PASS` |
| Test 3 (`SM2.0-VS/PS`) | `bg=(20,36,72) top=(209,21,23) br=(31,173,32) bl=(31,30,191) PASS` | `bg=(20,36,72) top=(209,21,23) br=(31,173,32) bl=(31,30,191) PASS` |
| Test 4 (`Tex2D+FF+Fan`) | `tl=(255,0,0) tr=(0,255,0) bl=(0,0,255) br=(255,255,0) PASS` | `tl=(255,0,0) tr=(0,255,0) bl=(0,0,255) br=(255,255,0) PASS` |
| Test 5 (`Blend+ATest+Scissor`) | `out=(0,0,128) in=(128,0,64) pass=(0,255,0) disc=(128,0,64) PASS` | `out=(0,0,128) in=(128,0,64) pass=(0,255,0) disc=(128,0,64) PASS` |
| Test 6 (`RTT+IB+DIP`) | `bg=(20,20,20) corner=(0,220,224) center=(255,255,0) PASS` | `bg=(20,20,20) corner=(0,220,224) center=(255,255,0) PASS` |
| Test 7 (`FF-Lighting`) | `lit=(255,143,16) dark=(16,16,16) PASS` | `lit=(255,143,16) dark=(16,16,16) PASS` |
| Test 8 (`SM3.0-texld`) | `tl=(127,0,0) tr=(0,255,0) bl=(0,0,255) br=(127,255,0) PASS` | `tl=(127,0,0) tr=(0,255,0) bl=(0,0,255) br=(127,255,0) PASS` |
| 总结 | **`SUMMARY: 8/8 PASS`** | **`SUMMARY: 8/8 PASS`** |
| 负对照（`lab remove` 后） | `CreateDevice failed hr=0x8876086a`，`vagvbe` `RUNNING` | `CreateDevice failed hr=0x8876086a`，`vagvbe` `RUNNING` |

- **宿主日志要点**：
  - `host_dxmt.log`：`loaded D3D11 library: libdxmt-native.dylib`，`DXMT-PROF reason=destroy submits=92 render_passes=12 blit_passes=102 shader_compiles=7 shader_disk_hits=5 pso_compiles=9`，干净退出。
  - `host_d3dmetal.log`：`loaded D3D11 library: libd3dmetal-native.dylib` / `loaded DXGI library` / `loaded D3D12 library`，`backend library: directx-native ABI 1`，`created Neptune context 1 (xpd3d9)`，零致命错误（`D3D11On12CreateDevice` 缺失提示为可选符号）。

## v0.4（P4）历史结果（2026-12-27）

- 首版局部 `d3d9.dll` 3 项测试全部 `PASS`；修复了向 64 KiB `upVB` 写入子区间需置 `has_box=1` 的问题。

## v0.3 历史结果（保留对照）

- `xptri --hold 6`（`ctx=2`）：`D3D11CreateDevice S_OK, FeatureLevel=0xb000`，Frame 2（绿底 CMY）与 Frame 1（蓝底 RGB）均 `PASS`，`DXMT-PROF` 记录 `render_passes=2`, `blit_passes=2`, `shader_disk_hits=2`, `gpu_finish_ns=2.91 ms`。

## 早期实验阶段计划（历史）

1. 继续扩充 **D3D9.0c** 兼容性（立方体/体积纹理、MRT、雾效、用户裁剪面、多流顶点输入、动态锁优化与真实 XP D3D9 游戏/基准测试）。
2. 复用 `xpnpt_d3d11` + `triton9/` 开发局部 **D3D8/8.1**（`d3d8.dll`）。
3. 开发 **DirectDraw**（表面管理、8 位调色板、ColorKey、Blt/Flip、纹理加速）与 **Direct3D 7**。
4. 验证 **OpenGL 1.1–2.1**（WGL/ICD / Venus 可行性与探针）。
5. 设计并实现原生 **XPDM** display DLL / miniport 到 `xpnpt.sys` 的桥接（保留 `vagvbe` GDI 基线）。
