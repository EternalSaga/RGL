# DDGI 与 RTXGI-DDGI 对账（标准实现接入）

> 状态：**现行**（2026-11-11 起）。本文是 DDGI「抄作业」对账的任务台账：标准默认值、偏差表、
> 标准自己承认的缺陷、下一步顺序。代码细节仍以 `.cppm` / `.slang` 文件头为准，本文不复述算法。
>
> 🔴 **本轮只做源码对账**（参考实现逐行 + 本仓逐行），**没有**跑渲染读数：表里凡写「未验」的
> 格子都是还没拿图像/日志验证过的，别当「没问题」读。下一轮的第一件事是给三处代数错误写
> 阳性锚点（§5）。
>
> 参考实现固定：本地仓库 `/home/robin/program/RTXGI-DDGI/`，`git rev-parse --short HEAD`
> = **f33e496**（2024-02-05，v1.3.7 线）。参考的**默认值真相源** = `rtxgi-sdk/include/rtxgi/ddgi/DDGIVolume.h`
> 的字段初始化 + `samples/test-harness/config/*.ini`；SDK 文档只解释为什么，不写是多少。

## 0. 一句话结论

**数学主干接上了，探针生命周期一件没接，另外有三处代数抄错。**

- 接上并对齐的：八面体映射、球面斐波那契方向集、三线性 8 角 + wrap shading + 切比雪夫可见性、
  hysteresis、border 对边镜像、射线数据/距离图集/探针数据的数据流；参数（256 射线 / 32 固定 /
  8·16 tile / 0.97 / 0.25 / 0.10 / gamma 5 / 距离指数 50 / 1.5·spacing 截断）与标准同值。
- 抄错的三处（§3.1）：**小权重压碎的幂次多乘了一次**、**逐 texel 方向映射除错了分母**（采样侧
  按 interior 读、写入侧按整个 tile 写，边缘方向最多差 **19.7°**）、**wrap shading 用了加过偏置
  的点**（标准用未加偏置的点）。
- 缺失的是**一整套探针生命周期**：variability + 收敛暂停、classification 第二阶段（附近没有
  几何也判 INACTIVE）、逐帧 relocation、滚动/旋转/多体积/体积外权重。
- 本仓多做了两个非标准机制：采样侧「整枚 tile 全 0 就跳过」与「负值/NaN 钳位」。前者的读数
  是好的，但标准也能产生同样的全 0 探针 ⟹ 按 skill 的判据它属于「待证的多余机制」（§3.5）。
- 性能上最大的差距不是算法：blend **没有**标准的共享内存协作加载（辐照度 28×、距离 256× 的
  射线数据重复读），且没有收敛暂停。

## 1. 参考实现的关键位置（钉版本用）

| 东西 | 文件 |
|---|---|
| 默认值与参数结构 | `rtxgi-sdk/include/rtxgi/ddgi/DDGIVolume.h`、`DDGIVolumeDescGPU.h` |
| 卷生命周期（滚动/旋转/RNG） | `rtxgi-sdk/src/ddgi/DDGIVolume.cpp` |
| 采样公式（三线性/wrap/切比雪夫/π） | `rtxgi-sdk/shaders/ddgi/Irradiance.hlsl` |
| 混合（辐照度 + 距离同一份代码，两套宏） | `rtxgi-sdk/shaders/ddgi/ProbeBlendingCS.hlsl` |
| 方向集与 ray data 编码 | `rtxgi-sdk/shaders/ddgi/include/ProbeRayCommon.hlsl` |
| relocation / classification | `rtxgi-sdk/shaders/ddgi/ProbeRelocationCS.hlsl`、`ProbeClassificationCS.hlsl` |
| variability 归约 | `rtxgi-sdk/shaders/ddgi/ReductionCS.hlsl` |
| 索引/UV/UV 归一化 | `rtxgi-sdk/shaders/ddgi/include/ProbeIndexing.hlsl`、`ProbeOctahedral.hlsl` |
| 样例的探针追踪与命中着色 | `samples/test-harness/shaders/ddgi/ProbeTraceRGS.hlsl`、`CHS.hlsl`、`include/Lighting.hlsl` |
| 样例的消费与更新顺序 | `samples/test-harness/shaders/IndirectCS.hlsl`、`src/graphics/DDGI_VK.cpp` |
| 样例配置（实际在跑的那组数） | `samples/test-harness/config/cornell.ini` |
| 标准自己写的使用说明/缺陷 | `/home/robin/program/RTXGI-DDGI/docs/DDGIVolume.md`、`/home/robin/program/RTXGI-DDGI/docs/Algorithms.md`、`/home/robin/program/RTXGI-DDGI/docs/Math.md` |

## 2. 三处代数错误的推导（给写测试的人）

### 2.1 逐 texel 方向映射：`ddgiOctTileUv` 的分母

采样侧（两侧同式，`Irradiance.hlsl:135,177` / `ddgi_volume.slang:160-168`）：

```
uv_texel = tileOrigin + tile/2 + octant · (interior/2)
```

所以「tile 内第 i 枚 texel 中心」对应的八面体坐标是：

```
i + 0.5 = tile/2 + octant · (interior/2)
octant  = (i + 0.5 − tile/2) / (interior/2) = (i − 3.5)/3      （辐照度：tile 8、interior 6）
```

参考的写入侧正是这个式子：`ProbeBlendingCS.hlsl:353,400` 把 tile 内下标先减 1（去 border）再
除以 **interior**（`DDGI.cpp:151` 编译期定义）。本仓写入侧（`ddgi_octahedral.slang:83-87`）除以
**numTexels**：

```
octant = (i + 0.5)/8·2 − 1 = (i − 3.5)/4     ← 本仓
octant = (i − 0.5)/6·2 − 1 = (i − 3.5)/3     ← 参考 / 采样侧
```

数值：6 枚 interior texel 的本仓方向是 `[−0.625, −0.375, −0.125, 0.125, 0.375, 0.625]`，标准是
`[−0.8333, −0.5, −0.1667, 0.1667, 0.5, 0.8333]`。采样侧按后者读 ⟹ 最边缘方向读到的是
`octant = ±0.625` 的 texel，方向误差 = `dec(−0.8333, 0)` 与 `dec(−0.625, 0)` 的夹角
= **19.65°**（`dec` 为八面体解码）。距离 tile 同理（除 16 应为除 14），相对误差小一些。

🔴 `tests/test_ddgi_volume.cppm:255-279` 的期望值写的是 `−1 + (2i+1)/numTexels`，它钉的正是
错误的那一侧；注释说「interior 与 tile 的关系错了这条会红」——**这条并没有测 interior**。
修的时候这条用例必须连期望值一起改，并补一条「`ddgiOctTileUv(i, interior)` 与
`ddgiProbeUv(octant)` 互逆」的往返用例。

### 2.2 小权重压碎：多乘了一次 `weight`

参考（`Irradiance.hlsl:164-168`）：

```
weight *= (weight · weight) / (0.2 · 0.2)   ⟹ w³/0.04
```

本仓（`ddgi_irradiance_core.slang:152-153`）：

```
weight *= (weight · weight · weight) / (0.2 · 0.2)   ⟹ w⁴/0.04
```

后果：参考在 `w = 0.2` 处连续（0.2³/0.04 = 0.2），本仓在 0.2 处从 0.2 直接掉到 0.04。
`w = 0.05` 时参考给 0.003125，本仓给 0.000195（小 16 倍）。这会显著加强低可见性方向的压制，
把 `kVisibilityFloor = 0.05` 那层「不许归零」的兜底抵消掉。

🔴 本仓注释写的是「`w *= w³/threshold²` 在阈值处连续」——注释描述的是参考式，代码是四次方。

### 2.3 wrap shading 用了加过偏置的点

参考（`Irradiance.hlsl:111,128`）：

```
worldPosToAdjProbe = normalize(adjacentProbe − worldPosition)        ← 未加偏置
wrapShading = (dot(worldPosToAdjProbe, direction) + 1) · 0.5
```

本仓（`ddgi_irradiance_core.slang:128,133`）：`posToProbe = probePos − biasedPRt`，wrap 用的
就是这条加过偏置的方向。切比雪夫用的距离/方向两侧都用加偏置的点（这一半是对的），只有 wrap
用错了点。

影响与 §3.2 的偏置尺度问题叠加：本仓 bias 的 xyz 分量是 0.1 单位，而 probe spacing 是
0.155 单位（65%）——探针到查询点的距离本身就只有 0.1 量级时，加偏置会把方向甩出去几十度，
wrap 权重从 ~1.2 掉到 ~0.2 是可能的。**修 2.3 之前先把偏置尺度对齐（§3.2 的前两行），否则
读不出是谁的贡献。**

## 3. 偏差表

判决口径照 skill `rgl-copy-homework`：**架构约束**（参考能做、本仓缺子系统）/ **scope cut**
（能做、没做）/ **多余机制**（参考不做、我们多做）/ **抄错**（同一件事算错）。

### 3.1 代数与公式

| 特性 | 参考行为（文件:行） | 本仓行为（文件:行） | 判决 | 证据 / 影响 | 状态 |
|---|---|---|---|---|---|
| 小权重压碎 | `w³/0.04`（`Irradiance.hlsl:164-168`） | `w⁴/0.04`（`ddgi_irradiance_core.slang:152-153`） | **抄错** | 见 §2.2；阈值处不连续 | 待修 |
| 逐 texel 八面体方向 | 除 interior（`ProbeBlendingCS.hlsl:353,400`；`DDGI.cpp:151,181`） | 除 numTexels（`ddgi_octahedral.slang:83-87` → `ddgi_blend_irradiance.comp.slang:188-189`、`ddgi_blend_distance.comp.slang:122-123`） | **抄错** | 见 §2.1；边缘方向差 19.65° | 待修 |
| wrap shading 的取点 | 未加偏置（`Irradiance.hlsl:111,128`） | 加过偏置（`ddgi_irradiance_core.slang:128,133`） | **抄错** | 见 §2.3 | 待修 |
| 亮度突变步长缩放 | 编码域 `delta *= 0.25`（`ProbeBlendingCS.hlsl:529-533`） | 线性域 `delta *= 0.25`（`ddgi_blend_irradiance.comp.slang:236-241`） | 未对齐 | 阈值在编码域、缩放只在线性域，高动态范围下不等价 | 待接 |
| 变暗最小步长 | 1/1024，且明说 32-bit 格式也用来加快亮→暗（`ProbeBlendingCS.hlsl:537-549`） | 无（`ddgi_blend_irradiance.comp.slang:27-30` 写「fp16 不需要」） | **scope cut** | 本仓理由只覆盖「量化台阶」那一半；标准注释说它同时服务收敛速度 | 记账（M2 量过再定） |
| 距离混合的固定射线 | relocation 或 classification 开时，从第 32 条开始（`ProbeBlendingCS.hlsl:403-409`） | 距离从 0 开始（`ddgi_blend_distance.comp.slang:127`） | 未对齐 | 本仓理由「距离没有偏置」与标准注释「fixed rays 的规则性会偏置 radiance **和 distance**」直接冲突；且固定射线正是 classification 用的那 32 条 | 待接 |
| 辐照度混合跳过固定射线 | 同条件才跳过（`ProbeBlendingCS.hlsl:405-409`） | 无条件跳过（`ddgi_volume.cppm:108`） | 等价 | 本仓 relocation 恒在启动期跑 ⟹ 与样例的「reloc/class 开」同态 | 不修 |
| 命中辐亮度 HDR 夹 | `saturate(radiance)`（`ProbeTraceRGS.hlsl:200`） | 不夹（`ddgi_trace.comp.slang:385`） | 刻意 | 标准的夹与 10-bit ray data 打包绑定；本仓 F32x4 无此约束。副作用：HDR 直接进 fp16 图集 | 待测 |
| 递归采样偏置 | 法向 bias + 沿射线 view bias（`ProbeTraceRGS.hlsl:167` → `Irradiance.hlsl:28-31`） | 只有法向 bias（`ddgi_trace.comp.slang:381`） | 抄漏一半 | 标准两项都加；本仓 `ddgiParams.z`（view bias）没进递归 | 待接 |
| 递归的体积外权重 | `volumeBlendWeight`，体积外为 0（`ProbeTraceRGS.hlsl:177-192`） | 无（`ddgi_irradiance_core.slang:95-191`） | **缺失** | 盒外命中点仍会拿钳边探针的值 | 待接 |
| 定向光阴影射线远界 | 1e27（`Lighting.hlsl:167`） | 体积 AABB 体对角线（`ddgi_trace.comp.slang:24-27,282`、`ddgi_volume.cppm:523-528`） | **scope cut（已知不彻底）** | 命中点在体积盒外时，该挡的光可能没挡（阴影短一截）；本仓 `docs/ddgi_plan.md §9.2` 已记 | 记账（M2） |

### 3.2 默认值与尺度（「只抄算法不抄默认值」的变体：抄了数、没抄单位）

| 特性 | 参考行为（文件:行） | 本仓行为（文件:行） | 判决 | 证据 / 影响 | 状态 |
|---|---|---|---|---|---|
| 采样法向偏置 | 默认 0.1，但文档明说**世界量、默认值大概率不适合你的内容**（`DDGIVolume.h:134`、`/home/robin/program/RTXGI-DDGI/docs/DDGIVolume.md` 末节）；cornell 用 0.02（0.067·spacing）（`cornell.ini:101`） | 0.1（`ddgi_volume.cppm:152`） | **尺度没换算** | 本仓 spacing = 0.155 单位（`configs/runtime.lua` 的 `rtgi.grid`）⟹ 0.65·spacing；1 单位 ≈ 25.8 m ⟹ 0.1 单位 ≈ 2.58 m | 待定（M2） |
| 采样视线偏置 | 默认 0.1；cornell 0.1（0.33·spacing）（`DDGIVolume.h:135`、`cornell.ini:102`） | 0.1（`ddgi_volume.cppm:154`） | 相对值偏大 2× | 0.65·spacing vs 0.33·spacing；同一枚常数在两种尺度下含义不同 | 待定（M2） |
| relocation 的「最远正面」上限 | `min(farthestFrontfaceDistance, 1.f)`（米）（`ProbeRelocationCS.hlsl:211`） | 逐字 `min(…, 1.0)`（`ddgi_relocate.comp.slang:197`） | 尺度未换算 | 1 单位 ≈ 25.8 m，该上限在本仓几乎永不生效；实际约束只剩椭球 0.45·spacing | 记账 |
| relocation 的最小正面间距 | 默认 1.0（米），cornell 用 0.1（`DDGIVolume.h:152`、`cornell.ini:84`） | 0.5·min spacing（`ddgi_relocate.cppm:107-112`） | 已换算（本仓更好） | 明确按网格尺度缩放，不抄 1.0 | 不修 |
| relocation 轮数 / 椭球 / 背面阈值 | 每帧一次，上限 0.45²，阈值 0.25（`ProbeRelocationCS.hlsl:195-230`、`DDGIVolume.h:145-152`） | 启动期 3 轮 + 1 轮分类，0.45²，0.25（`ddgi_relocate.cppm:113-115`） | scope cut | 见 §3.4 | 记账 |
| 探针射线远界 | `probeMaxRayDistance`（默认 1e27，cornell 10）（`DDGIVolume.h:110`、`cornell.ini:103`） | 固定占位 1000 单位（`ddgi_passes_impl.cppm:40`） | **scope cut / 债** | 场景半径 1.16 单位 ⟹ 860×；与实时链同一条债 | 记账（M2） |
| 辐照度/距离 tile、射线数、固定数 | 8(6)/16(14)、256、32（`cornell.ini:97-99`、`Common.hlsl:39`） | 同（`ddgi_volume.cppm:62-71,89,97`） | 已对齐 | | 已对齐 |
| hysteresis / 两阈值 / gamma / 距离指数 | 0.97 / 0.25 / 0.10 / 5 / 50（`DDGIVolume.h:107,113,116,120,125`） | 同值（`ddgi_volume.cppm:119-147`） | 已对齐 | 两阈值的比较域见 §3.3 首行 | 已对齐 |
| 背面阈值 | blending 0.1（随机射线）、reloc/class 0.25（固定射线）（`DDGIVolume.h:145-152`） | 同值（`ddgi_blend_irradiance.comp.slang:120`、`ddgi_relocate.cppm:115`） | 已对齐 | | 已对齐 |

### 3.3 数据契约与格式（刻意不同，已定性）

| 特性 | 参考行为（文件:行） | 本仓行为（文件:行） | 判决 | 备注 | 状态 |
|---|---|---|---|---|---|
| 辐照度图集 | U32 10-bit + gamma(5) 编码；采样侧解码 + ×1.0989（`cornell.ini:90`、`Irradiance.hlsl:182-201`） | RGBA16F 线性（`render_graph_contracts.cppm:702`） | 刻意（精度换换算） | 唯一的配套动作 = 两枚阈值比较搬到编码域（`ddgi_blend_irradiance.comp.slang:135-138`） | 不修 |
| 距离图集 | 存 mean/2，采样侧 ×2（`ProbeBlendingCS.hlsl:500-502`、`Irradiance.hlsl:138`） | 存原始 mean/mean²，两侧都不乘 2 | 刻意 | 等价 | 不修 |
| 射线数据 | 可配，样例 F32x2 + R10G10B10 打包 + 暗值截 1/255（`cornell.ini:89`、`ProbeRayCommon.hlsl:39-46`） | RGBA32F，无打包（`render_graph_contracts.cppm:698`） | 刻意 | 4 MiB vs 8 MiB；打包与 `saturate` 是低比特补偿 | 不修 |
| 探针数据 | Texture2DArray 一 texel/探针，F16x4（`cornell.ini:92`、`ProbeDataCommon.hlsl:24-46`） | `StructuredBuffer<float4>` 16B/探针（`ddgi_probe_data.slang:38-44`） | 刻意 | 偏移单位同为 spacing | 不修 |
| 历史读写 | 同一张 UAV 自读（`ProbeBlendingCS.hlsl:506,570`） | 独立 history 图 + 帧末 blit（`ddgi_blend_*.comp.slang` 文件头） | **架构约束** | 本机 RADV 对 RGBA16F/RG16F/RGBA32F 不报 GENERAL_READ（`ddgi_blend_irradiance.comp.slang:11-20` 的实测） | 不修 |
| 图集铺法 | Texture2DArray（slice=y）、U=x/V=z（`ProbeIndexing.hlsl:185-203`） | 单张 2D、U=z/V=x+y·countsX（`ddgi_volume.slang:25-40`） | 刻意 | 非对称网格有单测；出厂 16×8×16 下尺寸相同、转置看不出来 | 不修 |
| 探针线性号 | `y·(cx·cz) + x + cx·z`（`ProbeIndexing.hlsl:80-87`） | `x + y·cx + z·cx·cy`（`ddgi_irradiance_core.slang:83-86`） | 刻意 | 与铺法同轴，自洽；两套编号不可混用 | 不修 |
| 探针状态 | ACTIVE=0 / INACTIVE=1（`Common.hlsl:41-42`） | 同值（`ddgi_probe_data.slang:46-50`） | 已对齐 | | 已对齐 |
| miss 哨兵 | 1e27（`ProbeRayCommon.hlsl:24`） | 1e27（`ddgi_trace.comp.slang:183`） | 已对齐 | | 已对齐 |

### 3.4 缺失的标准特性

| 特性 | 参考行为（文件:行） | 本仓 | 判决 | 后果 | 状态 |
|---|---|---|---|---|---|
| 体积外权重 | `DDGIGetVolumeBlendWeight`，盒外一个 spacing 内线性淡出；消费与探针递归都乘（`Irradiance.hlsl:39-59`、`IndirectCS.hlsl:95-107`、`ProbeTraceRGS.hlsl:177-192`） | 无；盒外钳到边界探针（`ddgi_volume.slang:77-86`） | 缺失 | 出厂 AABB 覆盖整个场景 ⟹ 内部无差；盒边界一个 spacing 带内是硬切不是淡出 | 待接（低优先） |
| 多体积 | 逐体积累加 + 各自权重（`IndirectCS.hlsl:76-108`） | 单卷，绑定 53..56 一套 | **scope cut（M4）** | 大世界要拆卷时才有差 | 记账 |
| 滚动体积（ISV） | movementType + scrollOffsets/clear flags + scroll 共享内存测试（`DDGIVolume.cpp:399-438`、`ProbeBlendingCS.hlsl:205-229`） | 无 | **scope cut（M4）** | | 记账 |
| 体积旋转 | eulerAngles → 四元数；探针位置/采样/分类都转（`ProbeCommon.hlsl:40`、`ProbeIndexing.hlsl:142`） | 无（轴对齐） | **scope cut（M4）** | | 记账 |
| relocation 频率 | 每帧，吃本帧 ray data；可 reset（`DDGI_VK.cpp:1682`、`ProbeRelocationCS.hlsl:236-275`） | 启动期一次性 3 轮；无 reset（`ddgi_relocate.cppm:107-115`） | **scope cut** | 动态几何/移动体积下偏移与状态永不更新 | 记账 |
| classification 第二阶段 | 固定射线与体素平面求交，附近没有正面几何也判 INACTIVE（`ProbeClassificationCS.hlsl:164-214`） | 只有背面占比一条（`ddgi_relocate.comp.slang:166-174`） | **scope cut** | 本仓保留更多 ACTIVE 探针：trace/blend 白跑，采样也仍吃它们 | 待接 |
| variability + 收敛暂停 | 逐 texel 变异系数（`ProbeBlendingCS.hlsl:552-562`）+ 两级归约（`ReductionCS.hlsl`）+ 低于阈值暂停整卷（`DDGI_VK.cpp:1633-1641`） | 无；每帧 52.4 万射线无条件跑 | **scope cut（M3）** | 静止场景没有「收敛后停机」的唯一标准机制 | 待接 |
| trace 的探针状态早退 | INACTIVE 探针只追固定 32 条；固定射线命中正面只存距离不着色（`ProbeTraceRGS.hlsl:56-57,150-157`） | 全部探针全部射线都追且都着色（`ddgi_trace.comp.slang:315-400`） | 缺失（性能） | 输出等价（blend/采样侧已剔 INACTIVE），纯白跑 | 待接 |
| 探针可视化 | showProbes / probeVisType / 纹理视图（`/home/robin/program/RTXGI-DDGI/docs/DDGIVolume.md`、`samples/.../visualizations/`） | 无 | 工具缺口 | 不影响出图 | 记账 |

### 3.5 本仓多做的机制（默认删；留必须给读数）

| 机制 | 本仓 | 参考 | 判决 | 证据 | 状态 |
|---|---|---|---|---|---|
| 整枚全 0 tile 跳过 | 8 角里某角辐照度全 0 就跳过（`ddgi_irradiance_core.slang:165-176`） | 无；0 以权重参与平均（`Irradiance.hlsl:180-188`） | **多余机制（待证）** | 读数好（用户机位黑带 8.27%→3.97%，`docs/ddgi_plan.md §8.15`），但标准也会产生「ACTIVE 且整枚 0」：blending 的背面阈值 0.1 比 classification 的 0.25 更严 ⟹ 夹在中间那批探针 blend 永远跳过、classification 却留 ACTIVE | 待证（先证明标准也有） |
| 负值/NaN 钳位 | `ddgiSanitizeIrradiance` 写回 + 消费两侧（`ddgi_volume.slang:170-187`） | 无 | **护栏（根因未定位）** | 本仓记录过「负值经递归自我维持」（`docs/ddgi_plan.md §8.13`）。这条是兜底不是修好；根因种子未找到 | 待查（债） |
| 首帧不读历史 + 无条件写 | `historyValid`（`ddgi_passes_impl.cppm:163,225,291`） | 显式 `ClearProbes(0,0,0,1)` + 黑历史 h=0（`DDGI_VK.cpp:1530`、`ProbeBlendingCS.hlsl:510-511`） | 等价（本仓更保守） | 标准用创建期清零解决同一问题 | 不修 |
| 确定性旋转 | 固定种子 + 帧号 → 四元数（`ddgi_volume.cppm:157`、`ddgi_passes_impl.cppm:51-57`） | `std::mt19937` + system time（`DDGIVolume.cpp:440-482`） | 刻意 | 统计等价；本仓多一条「同输入逐位同」 | 不修 |
| 天空表 | 复用烘焙两级天空表（`ddgi_trace.comp.slang:389-399`） | 样例用常数 `skyRadiance`（`ProbeTraceRGS.hlsl:135`） | 本仓更细 | 不影响算法对账 | 不修 |

### 3.6 性能形态

| 项 | 参考 | 本仓 | 影响 |
|---|---|---|---|
| blend 的射线数据加载 | 共享内存协作：每探针先合作搬 256 条到 groupshared，再从共享内存累加（`RTXGI_DDGI_BLEND_SHARED_MEMORY` 默认 ON，`samples/test-harness/CMakeLists.txt:241`；`ProbeBlendingCS.hlsl:174-203,424-448,475-479`） | 每个 texel 线程各自循环读 + 各自重算方向（`ddgi_blend_irradiance.comp.slang:196-213`、`ddgi_blend_distance.comp.slang:127-138`） | 每探针 global load：辐照度 **64×224 = 14336 vs 512（28×）**；距离 **256×256 = 65536 vs 256（256×）**；方向重算同倍数。命中 L1 时是吞吐/指令成本，不是 DRAM 带宽 |
| 收敛暂停 | variability 低于阈值暂停整卷（`DDGI_VK.cpp:1633-1641`） | 无 | 静止场景持续 52.4 万射线/帧 |
| 内存 | 辐照度 0.5 MiB + 射线 4 MiB + 距离 2 MiB + 探针 16 KiB ≈ 6.5 MiB | 1 MiB + 8 MiB + 2 MiB + 32 KiB ≈ 11 MiB | 可忽略；射线数据 2× |
| pass 计时 | 每 pass GPU timestamp（`DDGI_VK.cpp` 的 rt/blend/relocate/classify/variability 五个 stat） | 无（`just cpu` 对 DDGI compute 读 0.000 ms，`docs/ddgi_plan.md §6/§9.7`） | M2 前必须先补量具 |

## 4. 标准自己承认的缺陷（验收基线，逐条给读数）

按 skill §1.3：标准的缺陷不是待办，是**验收基线**。下表「读数」列本轮**全部未验**（只做了源码
对账），下一轮逐条补。

| 标准承认的缺陷 | 参考出处 | 本仓符合吗 | 读数 |
|---|---|---|---|
| 只能表现低频 GI，高频细节丢失 | `/home/robin/program/RTXGI-DDGI/docs/Algorithms.md` | 符合（同一算法） | 未验 |
| 光照变化有不可避免的最小延迟（hysteresis） | `DDGIVolume.h:105-108` | 符合（0.97 同值） | 未验（§6 表「收敛速度」本来就空着） |
| 薄墙/零厚度墙漏光 | `/home/robin/program/RTXGI-DDGI/docs/DDGIVolume.md` 规则 | 符合（同一算法） | 未验；本仓 bias 偏大可能加剧 |
| `probeViewBias` 是世界量，SDK 默认值大概率不适合你的内容 | `/home/robin/program/RTXGI-DDGI/docs/DDGIVolume.md` 末节 | **不符合**（直接搬 0.1，未按尺度换算） | 见 §3.2 前两行 |
| variability 可能永远不归零，暂停决策归应用 | `/home/robin/program/RTXGI-DDGI/docs/DDGIVolume.md` §Probe Variability | 测不出（本仓没有 variability） | — |
| relocation 最多挪 0.45 格子，挪不动的探针仍可能贴面 | `ProbeRelocationCS.hlsl:223-230` | 符合（同上限），但只跑一次 | 未验 |
| 8 角全 INACTIVE 时采样返回 0（黑块） | `Irradiance.hlsl:191` | 符合（`sumW≤0` 早退） | 未验 |
| `saturate(radiance)` 丢 HDR 能量 | `ProbeTraceRGS.hlsl:194-200` | **不符合**（本仓不夹） | 未验；按 skill，本仓「更好」先怀疑隐藏偏离 |
| 切比雪夫假设单峰距离分布 | `/home/robin/program/RTXGI-DDGI/docs/Math.md` / JCGT | 符合 | 未验 |
| 只做漫反射，低粗糙度 specular 不覆盖 | `/home/robin/program/RTXGI-DDGI/docs/Algorithms.md` | 符合（与渲染器 specular 通路分开） | 未验 |

## 5. 下一步（按依赖顺序，不许先调参）

1. **修三处代数**（§2.1/2.2/2.3），并给每条配阳性锚点：
   - `ddgiOctTileUv` 与 `ddgiProbeUv` 的互逆往返（非对称 counts + 两种 tile 尺寸）；
   - 压碎公式的阈值连续性（`w = 0.2` 两侧差 < 1e-6）；
   - wrap 方向用未加偏置点的解析对照。
   🔴 三处全在 GPU 侧、`just test` 跑不到 ⟹ CPU 对偶要先补进 `ddgi_volume.cppm` 并写单测
   （这是 skill `rgl-test-discipline` 的「阳性锚点」要求：让差异必须出现的输入）。
2. **对齐 §3.1 的两条半抄**：编码域步长缩放、递归采样的 view bias。先量再定，不直接开。
3. **接 classification 第二阶段 + trace 的 INACTIVE/固定射线早退**（两者都吃固定 32 条，一起做）。
4. **接 variability + 归约 + 收敛暂停**（M3 的「收敛后停机」半边）。
5. **动态 relocation + reset**（场景有动态几何时；否则只留债）。
6. **滚动/旋转/多体积/体积外权重**（M4，按场景需求排期）。
7. **最后才是 M2**：偏置尺度、射线远界、距离指数等调参 + 共享内存协作 + pass 计时。

收口口径（skill §7）：标准特性都在（缺的每条有判决与接回时机）、默认值对齐（差异只剩已定性的
架构约束）、非退化测试通过、标准缺陷逐条有读数。在此之前的任何「画面变好」都不算对账收口。

## 6. 本轮的证据与复现

- 参考版本：`git -C /home/robin/program/RTXGI-DDGI rev-parse --short HEAD` = `f33e496`。
- 本仓对账文件：`rgl/shaders/ddgi_*.slang`（11 个）、`rgl/ddgi_volume.cppm`、
  `rgl/ddgi_passes_impl.cppm`、`rgl/ddgi_relocate.cppm`、`rgl/render_graph_contracts.cppm`、
  `configs/runtime.lua`（`rtgi.grid`）、`tests/test_ddgi_volume.cppm`。
- 本轮**没有**跑渲染读数；下一轮第一件事是 §5 第 1 条的单测，然后才是
  `just build` → `just test` → `just gates` 与 `just regress` / `just shot` 的 DDGI 臂。
- 19.65° 的推导脚本口径：八面体 decode 用两侧同一份公式（`ddgi_octahedral.slang:71-77`），
  比较 `dec(−0.8333, 0)` 与 `dec(−0.625, 0)` 的夹角。
