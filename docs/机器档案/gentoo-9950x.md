# 机器档案：gentoo-9950x（三卡）

> 索引与刷新命令 → `docs/机器档案/README.md`。**数字会漂**——怀疑过期就按 README 的现读
> 命令重测，不要从别处抄。最后一次实测：2026-11-24。

## 主机 / 系统 / 工具链

| 项 | 值 |
|---|---|
| hostname | `gentoo-9950x` |
| 发行版 / 内核 | Gentoo 2.18 / `6.18.64-lto` |
| 桌面 | KWin 6.8.3，Wayland（`WAYLAND_DISPLAY=wayland-1`，`DISPLAY=:0` 仅在 XWayland 下有效） |
| CPU | AMD Ryzen 9 9950X（16C/32T） |
| 内存 | 61 GiB |
| 编译器 / 构建 | clang 22.1.8 · CMake 4.3.4 · Ninja 1.13.2 · Release |
| 构建目录 | `build/`（配置在仓库根，CWD = `build/kdx/`） |

## 三块 GPU

| # | 设备 | PCI | 驱动 | 显存 | DRI 节点 | 显示输出 |
|---|---|---|---|---|---|---|
| 0 | AMD Radeon Graphics（Raphael iGPU，RADV） | `7d:00.0` | Mesa 26.3.1 | ~10.5 GiB（共享） | `card0` / `renderD128` | **是**：`DP-1` |
| 1 | NVIDIA RTX 5090（GB202） | `01:00.0` | NVIDIA 620.73.04 | 31.8 GiB | `card1` / `renderD129` | 无 |
| 2 | Intel Arc Pro B50（BMG G21，anv） | `12:00.0` | Mesa 26.3.1 | 15.9 GiB | `card2` / `renderD130` | 无 |

- **显示走核显**：`card0-DP-1` = 3840×2160@165，KWin 缩放 **1.75**，**HDR 已开**
  （SDR 白 500 nits / 峰值 1405 nits）。NVIDIA 与 Intel 都没有接显示器（各自 DP/HDMI 全
  disconnected）⟹ **NVIDIA 只能 prime offload 到 AMD 上屏**，`VK_KHR_display` 虽然 advertise
  但枚举到 0 个输出，不能当无头 surface 用。
- 2026-11 起 Intel 卡由 A310 换成 **B50**；旧文档里的 A310 读数是历史，不要再当本机现状。

## 默认设备选择（`just run`）

`pickPhysicalDevice` 打分式（`kdx/gfx/vk/utils.cppm`）：
`coreCount×1000 + 显存GiB×10 + 类型分（dGPU +500 / iGPU +200）`，取最高。

按本机实测值算：

| 设备 | 分数（约） |
|---|---|
| RTX 5090 | **1,024,810** |
| Arc Pro B50 | 1,024,650 |
| Raphael iGPU | 数百分（不参与竞争） |

⟹ 默认选 **5090**，但只领先 B50 **160 分**。换一块显存更大的 Intel 卡（或换显存更大的
NVIDIA 卡）都可能翻盘。**别把「默认是 5090」当常量**；每次跑先看启动日志
`Selected rendering GPU: … (score=…)`。

## 每块卡怎么跑

`just` 配方用 `VK_DRIVER_FILES` 只暴露一块 ICD，避免设备评分器自己挑：

| 配方 | 实际设备 | 关键 env |
|---|---|---|
| `just run` / `just smoke` / `just shot` | 打分选中的（今天 = 5090） | 无（全 ICD 可见） |
| `just run-dgpu` | RTX 5090 | `VK_DRIVER_FILES=<nvidia_icd>` + `__NV_PRIME_RENDER_OFFLOAD=1` + `__NV_PRIME_RENDER_OFFLOAD_PROVIDER=${KDX_DGPU_PROVIDER:-3}` + `__GLX_VENDOR_LIBRARY_NAME=zink` + `__VK_LAYER_NV_optimus=NVIDIA_only` |
| `just run-igpu` | Raphael iGPU | `VK_DRIVER_FILES=<radeon_icd>` |
| `just run-intel` | Arc Pro B50 | `VK_DRIVER_FILES=<intel_icd>` |

- `run-dgpu` 的 prime env 是给 **Wayland/XWayland 合成路径**用的；`VK_DRIVER_FILES` 已经让它
  只看见 NVIDIA，`__NV_PRIME_RENDER_OFFLOAD_PROVIDER` 的默认值 3 是本机沿用，不是跨机契约。
- `just smoke` / `just shot` 若走 headless，见下一节：NVIDIA 上今天还跑不了。
- **跑前查残留**：`pgrep -ax kdx`。`tools/smoke.py` 看到任何 `kdx` 在跑会直接 FAIL（防并行
  污染）；窗口模式的旧进程也会挡住它。

## Headless（离屏）能力矩阵

| 设备 | 驱动原生 `VK_EXT_headless_surface` | `VK_KHR_display` 有输出 | 默认（`headless_backend="auto"`） |
|---|---|---|---|
| AMD iGPU | ✅ | — | headless surface（WSI/acquire/present 全跑） |
| Intel B50 | ✅ | — | headless surface（WSI/acquire/present 全跑） |
| **NVIDIA 5090** | ❌ 不 advertise | ❌ 0 个 display | **surface-less**（自建后缓冲、present no-op） |

- `auto` 的定义 = 「instance 能看到 `VK_EXT_headless_surface` 就走 WSI，否则退 surface-less」。
  `just smoke` / `just shot` 在 NVIDIA 上今天默认走 surface-less（不需要窗口）。
- **想要 NVIDIA 也走同一条 WSI 链**（性能/时序测量）：用本仓 vendored 的 Mesa
  `vulkan-wsi-layer`（MIT，`third_party/vulkan-wsi-layer`；NVIDIA 官方说明该扩展只经 layer
  实现）：

  ```bash
  just wsi-layer            # 产物 → build/wsi-layer/
  just smoke-dgpu-wsi       # NVIDIA ICD + VK_LAYER_window_system_integration
  just shot-dgpu-wsi --name nv_wsi
  ```

  该层**不装系统 implicit 层**（否则对全系统 Vulkan 应用生效）；只在上述配方/显式 env 下启用。
- 显式选后端：`--set 'headless_backend="surface"'`（缺扩展 = 启动失败并点名）或
  `"offscreen"`（强制纯离屏）。启动日志有一行 `Headless backend: ...` 说明实际走的哪条。
- 上屏测试仍用 `just run` / `just run-dgpu`；不要为了冒烟起可见窗（会把 compositor 时序
  混进读数）。

## 设备能力差异（本机三卡）

本表的**权威现读口** = 引擎启动日志 `Mesh/task device caps:` 与
`python3 tools/smoke.py smoke` 摘要的 `设备规格` 行；下面是 2026-11-24 的快照，只用于
快速判断「这条墙会不会挡路」。

| 项 | RTX 5090 | Arc Pro B50 | Raphael iGPU |
|---|---|---|---|
| `maxMeshWorkGroupInvocations` | **128** | 1024 | 256 |
| `maxTaskWorkGroupInvocations` | **128** | 1024 | 1024 |
| `maxMeshOutputVertices / Primitives` | 256 / 256 | 256 / 256 | 256 / 256 |
| `maxPerStageDescriptorUpdateAfterBindSampledImages` | 1,048,576 | 33,554,432 | 8,388,606 |
| descriptor heap `resourceHeapAlignment` | **64 B** | 64 B | 4 B |
| descriptor heap `minResourceHeapReservedRange` | **0x17A00（96,768 B）** | 0 | 0 |
| `deviceGeneratedCommands` | ✅ | ✅ | ✅ |
| `graphicsPipelineLibrary` | ✅ | ✅ | ✅ |

**三条本机容易踩的墙**：

1. **NVIDIA mesh 入口 ≤128 线程**（本机 256 线程的 meshlet 入口在 NV 上超规；ANV/RADV 宽松）。
   改 mesh shader `numthreads` 前先看这条。
2. **NVIDIA 描述符堆有 96 KiB reserved range、对齐 64 B**：槽号要跳过 reserved 区，
   地址对齐由 `VmaBuffer.cppm` 统一处理，别在消费点手算。
3. **Intel/AMD 的 descriptor heap 无 reserved range、对齐 64/4 B**：跨卡读数不能互拷槽号。

**`just test-gpu` 在本机的已知红**（2026-11-24，NVIDIA 620.73）：80 例中 72 过、8 红，全部是
**设备相关 golden**，不在 `just gates` 的六步里：UNORM 0.5→127（NV tie 舍入）、`dheap 0`
（`szUbo==szSsbo` 等式 NV 不成立）、`izb_1b` 能力面、`rt_asm TC1/TC2/TC3/TC4/TC7` 的
`primitiveIndex`（NV 返回 1 而 golden 期望 0）。要跨驱动用它们，先把断言改写成读能力/相对判据。

## HDR 现场（债-201，2026-11-24 已修 scRGB）

- 显示器 HDR 开 ⟹ SDL 窗口属性 `SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN=true` ⟹
  `SDLWindow::selectFormat` 选 `R16G16B16A16_SFLOAT + eExtendedSrgbLinearEXT`（scRGB）。
- **scRGB 输出刻度**：tonemap 用 `TonemapScRgb` 泛型特化（ACES 后乘 **203/80**；scRGB 1.0=80 nits、
  SDR 白=203 nits）。SDR 路径仍用 `TonemapSdr`（恒等）⟹ 出厂离屏截图逐位不变。
- **HDR metadata**：`VK_EXT_hdr_metadata`（可选设备扩展，NVIDIA/AMD 都 advertise）在 swapchain
  创建/重建后发 Rec.709 primaries + maxLuminance=1000 / maxCLL=1000 / maxFALL=400；没有它 KWin
  会把 scRGB 的 80 nits 当内容上限，高光压平 ⟹ 整帧灰蒙。
- `/shot` 回读后缓冲时按同一组常数乘 **80/203** 再 sRGB 编码 ⟹ HDR 窗与 SDR 窗的 PNG 可比。
- `diagnostics.no_hdr = true` 强制回 `B8G8R8A8_SRGB + eSrgbNonlinear`（SDR 对照臂）。
- **HDR10/PQ 仍未实现**：`selectFormat` 不再选 `A2B10G10R10 + HDR10_ST2084`（缺 PQ 编码 +
  Rec.2020 矩阵），会回落到 SDR；scRGB 是当前唯一 HDR 路径。
- 运行期切换显示器的 HDR 开关：swapchain 会重建，但 tonemap 特化是启动期选的 ⟹ **必须重启**
  （引擎会打一条 warn）。
- 离屏验证（隐藏窗 + RPC，不截屏）：NVIDIA 5090、同机位 HDR vs SDR，`/shot` 的
  mean 79.757/79.786、p50 57.67/57.67、p95 227.33/227.33、mean\|Δ\|=**0.276 LSB**、p99=2。
  启动日志现场：`HDR metadata: scRGB ...` + `tonemap: HDR scRGB variant ... selected`。
- **用户目检（2026-11-24）**：窗口 HDR 已基本正常，不再灰蒙蒙一片；剩余是亮度/对比的**调参**，
  不是输出变换缺失。调参入口 = metadata 的 1000/400 与 shader 的 203/80 常量（改它们要同步
  `vk_hdr_metadata.cppm` 与 `tonemap.frag.slang`）。
- 复现 HDR 状态：

```bash
kscreen-doctor -o | grep -E "HDR|SDR brightness|Peak brightness|Scale|Geometry"
```

## 现读命令

统一在 `docs/机器档案/README.md`（含建档五组命令），本档案不复制第二份。

## 未决 / 迁移中

- **NVIDIA WSI 统一**：✅ 两条后端都跑通——`just smoke`（surface-less）与
  `just smoke-dgpu-wsi`（WSI Layer + headless surface）均 PASS，同机位同配置的 `/shot`
  **PNG sha256 逐位相同**（`ebaea861…`）。后续只需在别的场景/尺寸上补冒烟。