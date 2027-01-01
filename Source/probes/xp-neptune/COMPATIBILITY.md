# Windows XP 图形兼容性现状

## XP SP3 x86 当前支持范围

Guest Tools 0.6.0.7 保留微软系统图形库。DirectDraw 和从初代到 Direct3D 9 的图形路径走原生 XPDM HAL。XP 原生运行库实测覆盖 DirectX 2/3 的初代执行缓冲区接口、DirectX 5/6 的 COM 接口，以及 Direct3D 7/8/9。系统 OpenGL ICD 通过私有 `vagd3d9.dll` 接入 Neptune/DXMT，已验证 OpenGL 1.1–1.5，1144D 原生 GL 探针通过 10/10。应用目录中的替代 DLL 为可选组件。详见[安装说明](../../tools/WinGuestTools/XP-BUILD.md)和[回归记录](../../drivers/xp-vbe/DX-PATH-VALIDATION.md)。

以下是各阶段的实验记录，旧版能力和探针计数仅供对照。

## 早期原生 XPDM HAL 实验

XP SP3 x86 单 GPU 隔离测试机使用 `vagdisp.dll`。系统 DirectDraw 返回硬件 HAL 和 AGP 非本地内存，系统 Direct3D 7 枚举出 HAL。系统 Direct3D 8 和 9 的 `GetDeviceCaps(HAL)` 均返回 `S_OK`，Direct3D 9 的 32 位窗口模式 `CheckDeviceType` 也通过。`dxdiag /t` 显示 DDI 9，DirectDraw、Direct3D 和 AGP 均为 Enabled。系统 OpenGL ICD 探针通过 4/4。

系统 `C:\WINDOWS\System32\d3d9.dll` 的 `CreateDevice(HAL)` 已返回 `S_OK`。通过 `CreateSurfaceEx` 表面句柄表（`EngAllocUserMem` 分配真实后备内存）、`ContextCreate`/`ContextDestroy`、`ValidateTextureStageState` 及零 CRT 的 DP2 命令解析器（支持 `CLEAR`、`SETSTREAMSOURCE`/`SETSTREAMSOURCE2`、`DRAWPRIMITIVE`/`DRAWPRIMITIVE2` 及顶点着色器声明/函数创建），隔离测试机实测 `Clear(10,10)=0xff0080ff`、`Tri(160,120)=0xffff0000`、`LockRect` 与 `Present` 均返回 `S_OK`。

`vagdd.c` → `vagvbe.sys` → `xpnpt.sys`（独立内核端点 `\Device\VagXpNeptune` 与 `kblobs[8]`）的 Neptune 内核桥接与命令环已打通。新增零 CRT、零浮点的内核 ring 客户端 [vagnptring.c](../../drivers/xp-vbe/vagnptring.c)，在 `VAG_DP2OP_CLEAR` 懒创建 Neptune ring 与 DXMT `D3D_FEATURE_LEVEL_11_0` 设备并执行 `OMSetRenderTargets` → `ClearRenderTargetView` → `CopyResource` → `Flush` → `RESOURCE_MAP` 回读 → `RESOURCE_UNMAP`（失败自动回落软光栅）。已通过“冒烟枪”颜色测试（`VAG_METAL_SMOKING_GUN_COLOR=0xFFFF00FFUL` 时应用传 `0xff0080ff`，`LockRect` 精确读回 `0xffff00ff`）确认像素确由 Apple Silicon Metal（`libdxmt-native.dylib`）渲染回读；干净版本恢复 `Clear(10,10)=0xff0080ff`、`Tri(160,120)=0xffff0000`，且用户态 OpenGL ICD `SUMMARYGL: 4/4 PASS`。同时修复了 `FreeSurfacesForLocal` 未销毁 Neptune 上下文与 `VagDD_DestroySurface` 未清除表面句柄表的两处生命周期问题。最小三角形绘制也已切到同一路径：`VAG_DP2OP_DRAWPRIMITIVE`/`DRAWPRIMITIVE2` 的 `TRIANGLELIST` 在 `rtValid` 时用固定 DXBC（现为 [vagshaders.h](../../drivers/xp-vbe/vagshaders.h) 中的 VS 与 24 个 PS 变体）和动态 VB（`RESOURCE_UPDATE` + `IASet*`/`VSSetShader`/`PSSetShader`/`RSSetState`/`RSSetViewports`/`Draw`）在 Metal 上渲染后回读；冒烟枪测试（`VAG_METAL_SMOKING_GUN_TRI_COLOR=0xFF00FF00UL`）中应用传入红色顶点却读回 `0xff00ff00`，确认像素来自 Metal；干净版本 `Tri(160,120)=0xffff0000`，OpenGL ICD 仍 `4/4 PASS`。随后把统一路径推进到“GPU 侧 RT 为准、按需回读”：`Clear`/`Draw` 不再每次 `CopyResource`+回读，仅在 `LockRect`、`Blt`、目标切换及销毁前由 `VagMetalSyncToPtr` 同步到 `fpVidMem`；部分矩形 Clear 在保留原 RT 内容后用 Metal 实心四边形完成；新增 D3D11 混合/光栅化状态缓存与 `OMSetBlendState`/`RSSetState`/`RSSetScissorRects`，把 D3D9 的 alpha 混合、颜色写掩码、cull/fill、scissor 映射到 Metal；`DRAWPRIMITIVE`/`DRAWPRIMITIVE2` 扩展支持 `TRIANGLESTRIP`/`TRIANGLEFAN`，并接入 `CLIPPEDTRIANGLEFAN`（离屏顶点裁剪 fan）。隔离测试机 `stage4` 回归通过全清屏、连续绘制、部分 Clear、scissor、alpha 混合与 strip，`cdren.exe` 与 OpenGL `4/4` 保持通过；同时将 `VAG_RING_MAX_WAIT_LOOPS` 提升至 `150000000` 以覆盖首次 DXMT 管线编译，ring 拷贝改为按 dword 批量写入。随后接入纹理上传与采样（动态/托管纹理经 `LockRect`/`UnlockRect` 更新，按表面 generation/version 增量 `UpdateTex2d` 到 4 槽纹理缓存，支持 32bpp/16bpp 表面；8 槽采样器缓存映射 point/linear、wrap/clamp/mirror/border 与各向异性；24 个 PS 变体覆盖顶点色、纹理×顶点色、仅纹理三种模式和 alpha test 函数，实测 point+clamp）、索引绘制（`SETINDICES` 记录 16/32 位索引宽度，`DRAWINDEXEDPRIMITIVE`/`DRAWINDEXEDPRIMITIVE2` 支持 `BaseVertexIndex`/`StartIndex`/`MinVertexIndex`/`NumVertices`）、16bpp render target（`B5G6R5_UNORM` 创建、RT 绑定、Clear、Draw 与 `GetRenderTargetData` 回读）以及 alpha test（`ALPHATESTENABLE`/`ALPHAFUNC`/`ALPHAREF` 映射到 PS 变体的 `discard`，支持 NEVER/LESS/EQUAL/LESSEQUAL/GREATER/NOTEQUAL/GREATEREQUAL；纹素 alpha 与顶点 alpha 调制后比较；`TEXBLT` 按实测 36 字节结构拷贝并递增版本；Metal 失败仍安全回落 32/16bpp 软光栅，软光栅同样支持 16bpp、FVF/stride 顶点布局与 alpha test）。隔离测试机 `stage5` 扩展用例（动态/托管纹理、16bpp 纹理与 RT、纹理与顶点 alpha test 六种比较函数、16 位索引与 base/start 偏移、SELECTARG1 与 MODULATE）全部 PASS；`stage4`、`cdren.exe` 与 OpenGL ICD `4/4` 回归通过。 [XPDM HAL 源码](../../drivers/xp-vbe/vagdd.c) · [内核桥协议](../../drivers/xp-vbe/vagkernelnpt.h) · [Shader blob](../../drivers/xp-vbe/vagshaders.h)

### `MmWriteCombined` 映射评估

`xpnpt.sys` 在 `VAG_NPT_OP_KBLOB_CREATE` 中把 ring blob 以 `MmMapIoSpace(..., MmNonCached)` 映射（[xpnpt.c](xpnpt.c) 的 `KBLOB_CREATE` 分支）。该 2.1 MiB 区域同时承载控制头（`tail`/`head`/`status` 轮询、命令描述符、回执）和批量负载（`UpdateTex2d`/`UpdateBuffer` 每块最多 32 KiB 条带）。

结论：**当前保持 `MmNonCached`，不改为 `MmWriteCombined`**。理由：

1. 控制/轮询路径没有收益：WC 读仍为非缓存读，`head`/`status` 轮询速度与 UC 相同；WC 只合并写。
2. 顺序与可见性风险：WC 写为弱序，可能滞留写合并缓冲。ring 协议要求 guest 写完负载后发布 `tail`，host 看到 `tail` 后读取负载；若改用 WC，必须把 `RingBarrier`（现为 `lock or dword ptr [esp], 0`）替换或补充为 `sfence`/`mfence` 并审计全部发布/消费点，否则 host 可能读到旧负载或 guest 提前消费回执。当前代码在 `RingPublishAndWake` 前后有屏障，但未按 WC 语义做过压力验证。
3. 平台可用性：XP x86 上 `MmMapIoSpace` 的 `MmWriteCombined` 是否真正生效依赖 PAT/芯片组，部分平台会退化为 UC 或行为不一致，需要在目标机实测确认。
4. 收益未量化：批量写主要是纹理/顶点上传；host 侧 DXMT `UpdateSubresource`/staging 拷贝可能才是主开销，应先用上传微基准（连续 `LockRect`/`Unlock` 与 `UpdateTex2d` 计时）确认 ring 写入占比。

若后续确认瓶颈在 ring 写入，建议拆分为“小 UC 控制/回执区 + 独立 WC 批量负载 blob”：在 `VAG_NPT_REQ` 增加映射标志并由 `xpnpt.c` 传递，批量 blob 用 `MmWriteCombined` 映射；这会涉及 host 侧 D3D11 命令格式引用 blob 偏移，需同步修改传输协议，并在发布/消费边界加入 `sfence`/`mfence` 后做一致性压力测试。当前保持 `MmNonCached` 更简单且已实测稳定。

### 早期两条图形路径

- **系统 XPDM HAL 路径**：`vagdisp.dll` 提供系统 `d3d9.dll` 的 HAL/DDI，当前覆盖 Clear、DrawPrimitive/UP、strip/fan、纹理上传与采样、索引绘制、16/32bpp RT、alpha test、混合与 scissor 等固定功能子集；shader DDI、深度/模板、MRT 等仍待扩展。
- **应用局部 DLL 路径**：`d3d9.dll`、`d3d8.dll`、`ddraw.dll`、`opengl32.dll` 随包部署到应用目录，只对加载它们的进程生效。D3D9（[xpd3d9.cpp](xpd3d9.cpp)）、D3D8（[xpd3d8.cpp](xpd3d8.cpp)）和 DirectDraw/D3D7（[xpddraw.cpp](xpddraw.cpp)）已实现，隔离测试机上 3DMark2000、2001 SE、03、06 均可运行且渲染正常；OpenGL 当前由应用局部 `opengl32.dll`/`vaggl.dll` 临时集成，后续再替换为更合适的方案。

## 历史对照环境

下文的系统软件路径对照使用 XP SP3 x86、单卡 VirtIO-VGA、`vagvbe.sys`、系统 `framebuf.dll` 和 `xpnpt.sys`，以及部署在应用目录中的 Neptune 运行库。 [构建和安装](README.md)

## 系统图形接口与应用局部接口

XP 桌面由 `vagvbe.sys` 和系统自带的 `framebuf.dll` 驱动。INF 将 xpnpt 注册为下层过滤驱动，给用户态提供 Neptune 传输。系统 DirectDraw 和 Direct3D runtime 依赖显示驱动提供对应的 HAL 和 DDI。应用目录中的 `d3d9.dll` 只对实际加载它的进程有效。因而 dxdiag 显示 `framebuf.dll`、DDI 版本未知以及 DirectDraw、Direct3D 和 AGP 纹理加速不可用，符合当前实现。显示模式里的 60 Hz 是桌面模式参数。参见 [XP 安装 INF](xpnpt.inf)、[局部 DLL 导出](xpd3d9.def)和 [Microsoft DdGetDriverInfo 说明](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ddrawint/nc-ddrawint-pdd_getdriverinfo)。

在同一个隔离的 XP 副本中，用 WDK 7.1 编译 [d3d9test](d3d9test.cpp)，分别查询系统与应用局部 runtime。查询固定使用适配器 0 和 `D3DDEVTYPE_HAL`，不创建绘图设备。

| 执行命令 | 实际加载模块 | GetDeviceCaps |
| --- | --- | --- |
| `d3d9test --caps-only --system-runtime` | `C:\WINDOWS\system32\d3d9.dll` | `0x8876086a`，D3DERR_NOTAVAILABLE |
| `d3d9test --caps-only` | `C:\xpnpt\d3d9.dll` | `S_OK`，报告 VS 3.0、PS 3.0 |
| `d3d9test` | `C:\xpnpt\d3d9.dll` | 创建设备，八项渲染与像素测试全部通过 |

早期系统对照曾复现 3DMark06 的错误码，当时 3DMark2000/2001 SE 因缺少 DirectDraw/D3D7 和 D3D8 入口而失败。此后已加入应用局部 `d3d8.dll` 与 `ddraw.dll`（D3D7 接口）；隔离测试机上 3DMark2000、2001 SE、03、06 通过应用局部 Neptune DLL 运行，渲染正常。

## 对照环境的支持矩阵

| 图形 API | 当时支持 | 已验证的边界 |
| --- | --- | --- |
| GDI | XP 桌面工作 | XPDM miniport 和系统 framebuffer，1280×800×32 实测 |
| DirectDraw | 应用局部 `ddraw.dll` 已实现（含 D3D7 接口）；系统加速 HAL 未接入 | 隔离测试机 3DMark2000 渲染正常；系统级 DirectDraw HAL 仍走软件/未接入。 |
| Direct3D 7 | 应用局部 `ddraw.dll` 提供 D3D7 接口 | 3DMark2000 实测渲染正常；系统级 D3D7 DDI 未接入。 |
| Direct3D 8/8.1 | 应用局部 `d3d8.dll` 已实现（[xpd3d8.cpp](xpd3d8.cpp)） | 3DMark2001 SE 实测渲染正常；应用目录 DLL 仅对加载它的进程生效。 |
| Direct3D 9 / 9.0c | 应用局部 `d3d9.dll` 已实现（[xpd3d9.cpp](xpd3d9.cpp)）；系统 XPDM HAL 为固定功能子集 | 应用局部路径通过 3DMark03/06 实机运行、渲染正常；固定功能预变换顶点、WVP/顶点缓冲与深度遮挡、SM2.0 VS/PS、二维纹理与 triangle fan、alpha 混合/测试与 scissor、纹理 render target 与索引绘制、固定功能光照、SM3.0 VS/PS 与纹理采样/常量乘法。 |
| OpenGL 1.1–2.1 | 应用局部 `opengl32.dll`/`vaggl.dll` 临时集成 | 探针 4/4 通过；当前作为临时方案随包分发，后续替换为更合适的实现。 |

八项渲染测试覆盖特定状态、资源和 shader。现有 `GetDeviceCaps` 返回静态声明。源码中的多个 `CheckDevice*` 接口无条件返回成功，volume 纹理、cube render target、独立 render target 创建、`GetRenderTargetData`、query、额外交换链和多种 surface 拷贝缺实现，MSAA 查询只接受 NONE，Reset 仅重置状态。现阶段不能据此宣称完整的 SM3.0、D3D9.0c 或实游戏兼容。优先让 caps 与格式检查反映真实能力，再用用例逐项扩展。参见 [应用局部 D3D9 实现](xpd3d9.cpp)。

## 3DMark 测试定位

| 版本 | 图形入口与测试重点 |
| --- | --- |
| 2000 | DirectX 7，固定功能和 T&L |
| 2001 SE | DirectX 8.1。不同场景使用固定功能和 shader 1.x，SE 新增 PS 1.4 测试 |
| 03 | D3D9.0 引擎。混合低级硬件能力路径，Mother Nature 验证 SM2.0。适合作为局部 D3D9 兼容首个基准目标 |
| 06 | D3D9.0c 时代的压力测试。两项 SM2.0、两项 HDR/SM3.0，额外检验浮点纹理和混合等能力 |

DirectX 9.0c 是 runtime 版本。同一个 runtime 可以服务不同能力等级的设备，shader 版本、格式和操作由设备逐项报告。03 和 06 的场景、API 调用及资源需求各异，应分别记录设备探测、首帧、完整子测试与得分。XP SP3 已有 9.0c 核心，单独安装旧版 D3DX 等可选组件可以补齐 DLL 依赖。参见 [Microsoft DirectX 安装说明](https://learn.microsoft.com/en-us/windows/desktop/DxTechArts/directx-setup-for-game-developers)、[UL 历史基准](https://benchmarks.ul.com/legacy-benchmarks)、[03 白皮书](https://benchmarks.ul.com/downloads/3DMark03_Whitepaper.pdf)及 [06 白皮书](https://benchmarks.ul.com/downloads/3DMark06_Whitepaper.pdf)。

3DMark03 启动日志确认 `Direct3DCreate9` 来自应用目录中的 Neptune DLL。程序查询 DXT1 和 DXT3 立方体纹理格式，弹出缺少立方体纹理的警告，随后四项游戏测试均显示不支持。该次启动日志没有 `CreateDevice` 调用。

现已加入可采样立方体纹理，支持 A8R8G8B8、X8R8G8B8、DXT1 和 DXT3。通过 Neptune 创建带六个切片的 D3D11 Texture2D，按面和 mip 上传，使用 cube SRV 采样。XP SP3 / DXMT 副本新增用例验证了 A8R8G8B8、DXT1、DXT3 的六个方向及 mip 1，原八项回归通过，总计 9/9。后续 3DMark03/06 场景已在隔离测试机上运行，渲染正常；cube render target 与自动生成 mip 仍按需补齐。

再试 3DMark03 时，从同一个命令提示符将 `VAG_XPD3D9_TRACE` 设置为可写的本地日志绝对路径。重新编译的应用局部 DLL 会记录模块路径、适配器和设备创建查询，便于定位后续退出位置。

四项游戏测试变为可选后，3DMark03 能创建设备并开始上传纹理。实际运行暴露了两个首帧问题。压缩纹理最小 mip 的数据需要完整压缩块，上传区域仍受逻辑尺寸限制。整 mip 上传现在省略区域结构。1280×800 的 BGRA8 帧需要至少 4,096,000 字节，超过旧回读缓冲的 2 MiB。现在按 backbuffer 尺寸和行对齐分配。XP / DXMT 副本实测 1×1 cube mip 回归及 `d3d9test --present-1280x800` 的 Present 和末端像素均通过。后续 3DMark03 场景已实机运行并正常渲染。

## 开源复用范围

- **D3D8/8.1** 已实现应用局部 `d3d8.dll`（[xpd3d8.cpp](xpd3d8.cpp)）；后续补全可参考 BSD-2-Clause 的 d3d8to9 的 COM 与 shader/声明映射。参见 [d3d8to9](https://github.com/crosire/d3d8to9)。
- **DirectDraw/D3D7** 已实现应用局部 `ddraw.dll`（[xpddraw.cpp](xpddraw.cpp)）；后续补全可参考 DxWrapper 的 Dd7to9（surface、调色板、ColorKey、翻转及 D3D7 固定功能映射）。参见 [DxWrapper](https://github.com/elishacloud/dxwrapper)、[XP 讨论](https://github.com/elishacloud/dxwrapper/discussions/232)和 [DDrawCompat](https://github.com/narzoul/DDrawCompat)。
- **系统级接入** 继续走独立 XPDM HAL/DDI 方案，复用 Neptune 传输和已测渲染逻辑；应用局部 DLL 继续按程序目录部署，保留系统 DLL。基准报告注明实际加载的模块和渲染路径。
