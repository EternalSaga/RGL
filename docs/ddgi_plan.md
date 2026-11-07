# DDGI（动态漫反射全局光照）移植计划

状态：**M1-A + M1-B + M1-C 已落地（未提交）**，M2 起未动。2026-11-06 立项，同日落地地基
（八面体/体积数学/配置枚举）与接管线（采样面 + 三条 compute pass + 选路）；2026-11-07 落地
M1-C（命中着色 = 直接光 + 递归，见 §9）。
**读这份文档时先看 §8 与 §9**——那是现场口径（含实测读数与"哪些地方读起来像完工而其实没有"）。

> 🔴 **本篇 §8.1 / §8.2 / §9 里所有 DDGI 臂的图像读数作废，且作废原因换过两次，别照旧文引用。**
>
> **原因一（债-187，已修）**：`fillRtgiParams` 每帧写 `ddgiShift = 渲染原点 − tuning.rtOrigin`，
> 而 `RtgiGridTuning::rtOrigin` 一度只在 `rtgi.surface_probes_consume` 门开时才被赋值（出厂关）
> ⟹ 整个 M1-B/M1-C 期间 `ddgiShift` 等于**渲染原点本身** ⟹ 探针追踪的射线原点离几何
> 1.66 单位 ≈ 50 m。这一条修好后的读数是均值 **38.0402**（原 74.77，pixel `644816696e533be2`）。
>
> 🔴 **原因二（债-189，本刀）**：原因一修完的 DDGI 仍然**比「完全没有 GI」还暗**——
> 把采样强制归零做参照，帧 64 均值是 **67.1083**，而修完原因一之后只有 **38.0402**。
> 曝光是 `configs/scene.lua` 的常量（非自适应）、ACES 单调 ⟹ 「加一项辐照度反而更暗」只能
> 是**那一项是负的**。根因侧护栏 = `ddgi_blend_irradiance` 写回处钳位，消费端另有一层兜底。
> 修后均值 **94.1316**（与出厂 sh9 的比 **1.1350**，是「GI 在加光」的正确方向）。
> 全部读数、判据配方、来源定位与**尚未定位的种子** → **§8.13**。
>
> ⚠ 两条曾被写进本篇、现已推翻的说法，留在这里防止有人再提：
> ① **「DDGI 的 volume/probe/atlas 留在绝对空间，需要把 aabb 减掉 `rtOrigin`」——不成立**，
>    体积中心在 GPU 侧一直是 `centerRt = aabbCenter_abs − rtOrigin`（代数与实测见 §2 的
>    「空间口径」段）。照那句话改 = 探针离几何 50 m 的回归。
> ② **「修后出图是漂浮的缩小建筑」——那不是 DDGI 的症状**：出厂 `gi_source="sh9"` 同帧
>    有完全相同的漂浮微缩城镇，那是场景本身（缩尺模型，世界半径 1.1626 单位）。
>
> 🔴 **M1-B/M1-C 的全套读数（四臂对照 / 96 帧静止稳定性 / 确定性 / `--sync` / 能量一致性）
> 本刀未重跑，旧数一律不许引用。** 另有一条新事实要先记账：修后 DDGI 臂在**钉帧 64** 下
> 三次独立进程给出 92.0684 / 93.1017 / 94.0477 三个不同 pixel_sha256（修前是三次逐位相同）
> ⟹ 确定性判据在修后是**红**的，属下一刀的范围（§8.13 末条）。
> 出厂（`gi_source="sh9"`）不受本刀影响：出厂锚文件 sha256 `a7f66306a94ffb6e…` 在修复态
> 二进制上复现两次，像素层 `d9b0fadb725f36f3`。

上游：NVIDIA RTXGI-DDGI v1.3（参考实现，只读规格用）；论文
《Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields》(JCGT 2019)。

## 0. 为什么做、以及它**不**解决什么

`docs/rtgi_realtime_plan.md` 的屏幕空间实时链（半分辨率随机射线 + 时域累积 + à-trous）
在静止机位下仍有时域残余（2026-11-06 实测：修复前 p99 3.48 LSB，8 ray/pixel 后 1.28），
且它的稳定性依赖屏幕空间历史 ⟹ 相机运动时靠重投影，本质是"用历史换稳定"。

DDGI 换的是**存储位置**：把辐照度存在世界空间的探针网格里，逐帧用射线更新 + hysteresis
收敛。于是①没有屏幕空间历史，不存在重投影失效；②能直接吃动态光和动态物体；
③静止机位下收敛后逐帧稳定（探针不再变）。

🔴 **它不解决光栅边缘走样**：同一天实测过「门洞在相机微动下爆闪」，关掉实时 GI 后闪烁
不降（5.31 vs 5.15），关 meshlet / 关阴影也无改善；那是 `aa = "off"` 的边缘走样，
属于抗锯齿线（TAA/FSR/超采样），与 GI 路线无关。**本计划不要拿它当那个问题的解。**

## 1. 与参考实现的三处刻意差异（先声明，免得被"为什么不照抄"绊住）

| 项 | RTXGI v1.3 | 本项目 | 理由 |
|---|---|---|---|
| 探针追踪 | `vkCmdTraceRaysKHR`（RT pipeline） | **compute + `RayQuery`**（一线程一条探针射线） | 保持现有设备形态：`rtgi.enabled` 的三条扩展（AS + ray_query + deferred_host_operations）已够；RT pipeline 目前只服务 GT 离线通路（`rtgi.reference`，默认关）。引它进交付路径是一次设备形态变更，收益只是写法，不值得 |
| 图集布局 | 6 张 `Texture2DArray`，辐照度 R10G10B10A2 + gamma(5) 编码、距离 RG16F 且存 `mean/2` | **单张 2D 图集**（探针按 z 分带铺开），辐照度 **RGBA16F 线性**、距离 **RG16F 存原始 `mean`/`mean²`** | 显存够（见 §3），省掉 gamma 往返与 `×2`/`×1.0989` 两个补偿常数——那两个常数是低比特格式的补偿，不是算法本体。少了两个"抄错了看不出来"的点 |
| 🔴 阈值比较的**数值域** | 辐照度**存的就是** gamma(5) 编码值，`probeIrradianceThreshold`(0.25) / `probeBrightnessThreshold`(0.10) 两枚阈值与 hysteresis 的 lerp **都在编码域**做（`ProbeBlendingCS.hlsl:514` 先 `pow(1/gamma)` 再比） | **存储留线性**（上一行），只把**两枚阈值的比较**搬回编码域（`thresholdDomain = pow(max(E,0), 1/5)`，gamma 由 CPU push 进来）；lerp 与累加仍在线性域 | 上一行省掉的是**字节解释**上的 gamma 往返，但两枚阈值是**绝对量纲**的常数、它们的含义由域定义 —— 留在线性域比较 = 同一个数换了含义，这一处改之前确实不对齐。⚠ **但它不是静止场景阶梯跨级的成因**：搬完之后跨级只是推迟一帧、幅度一位没降（0.765→0.773、0.869→0.869），逐帧对照与排除掉的两条假设见 §8.11 |

除此之外的公式（八面体、三线性 + wrap shading + 切比雪夫可见性、hysteresis、border 复制、
Spherical Fibonacci 射线方向）按参考实现与论文实现，**不逐行移植 HLSL**（避免派生作品与许可证
牵扯；参考仓库只当规格读）。

## 2. 体积与参数（复用现有探针网格）

- 参数源 = `configs/runtime.lua` 的 `rtgi.grid`（**不新增网格参数**）：`aabb_min/aabb_max/res`。
  出厂 `res = 16×8×16` ⟹ **2048 枚探针**。
- `origin` = AABB 中心；`spacing` = `(aabb_max − aabb_min) / (res − 1)`（含两端点口径，
  与现有烘焙/闭式侧同一份事实，**不许再算第二份**）。
- 探针世界位置 = `coord * spacing − spacing*(counts−1)/2 + origin`（无旋转、无滚动；
  本刀的体积与场景 AABB 轴对齐，旋转/滚动是后续可选）。
- 每探针射线数 `raysPerProbe`：起步 **64**（其中 32 根固定方向、32 根每帧旋转——
  固定方向留给将来的 relocation/classification，本刀不用但先按这个形状取方向，
  换参数时不至于整套方向重来）。

### 2.1 空间口径（🔴 已定案，别再提「把 aabb 减掉 `rtOrigin`」）

**配置里的 `rtgi.grid.aabb_*` 是绝对世界坐标，装配与着色两侧都不许再对它减 `rtOrigin`。**
体积在 GPU 侧的位置由 scene data 现算，两个消费者（`ddgi_irradiance_core.slang`、
`ddgi_trace.comp.slang`）吃的是同一条式子：

```
scene data  origin  = aabbMin_abs − 渲染原点        （render_list_scene_tail.cppm::fillRtgiParams）
scene data  ddgiShift = 渲染原点 − RT 原点           （同上，无条件写、按门读，见 债-187）
centerRt = origin + extent·0.5 + ddgiShift = aabbCenter_abs − RT 原点   ← 已经是 RT 原点空间
```

而查询点 `biasedPRt = P + ddgiShift`（`P` 是渲染相对），两者相减时 **`ddgiShift` 恒等抵消**：
`biasedPRt − centerRt = P_abs − aabbCenter_abs`。⟹ 采样侧的体积位置**与两枚原点都无关**，
只与「绝对 aabb 中心 vs 绝对像素位置」有关，本来就已经对齐；追踪侧的探针原点
（`centerRt`）与 TLAS 实例（`绝对 − rtOrigin`）同空间，也对齐。

实测旁证（本机，默认机位，帧 64）：把配置的 aabb 沿 x 平移 **±1.65 单位（≈50 m，大于场景
半径 1.1626）**，DDGI 出图**逐位不变**；沿 z ±1.05 同样逐位不变；沿 y 只在 +0.75（体积下界
抬过地面）才变。⟹ 出图对体积**平移**的响应被采样侧的抵消吸收了，改 aabb 的语义只会改
`centerRt` 与几何的相对关系 = **把它推离几何**，不是修它。反例算过：若按「aabb 减 `rtOrigin`」
改，`centerRt` 变成 `aabbCenter_abs − 2·rtOrigin`，探针离几何 1.66 单位 ≈ 50 m。

🔴 **CPU 侧的 `DdgiVolumeDesc::origin` 没有任何 GPU 消费者**（只被 `ddgi_volume.cppm` 自己的
`ddgiProbeWorldPos` / `ddgiBaseProbeCoords` 吃，而这两个函数只被 tests 调用；
`ddgiMaxRayDistance` / `ddgiShadowRayTMaxDir` 只吃 `spacing`/`counts`，平移不变）
⟹ 给 `ddgiVolumeFromRuntime` 加 `rtOrigin` 入参是**对出图零影响的空改动**，而改 scene data
那一侧是回归。这一条就是「第二刀」被停掉的依据。

## 3. 资源

| 资源 | 形态 | 尺寸（出厂 16×8×16） | 说明 |
|---|---|---|---|
| 辐照度图集 | 2D `RGBA16F`，storage+sampled | 128×1024 | 每探针 8×8 tile = 6×6 interior + 1 texel border |
| 距离图集 | 2D `RG16F`，storage+sampled | **256×2048** | 每探针 16×16 tile = 14×14 interior + border；R=mean，G=mean² |
| 探针数据 | `StructuredBuffer<float4>` | 2048 × 16B | xyz = relocation 偏移/spacing（本刀恒 0），w = 状态（本刀恒 0 = ACTIVE） |
| 射线数据 | `StructuredBuffer<float4>` | 2048×64 × 16B ≈ 2 MiB | rgb = 命中辐亮度 L，a = hitT（miss = 1e27） |

显存合计 ≈ 1 MiB（辐照度）+ 2 MiB（距离）+ 32 KiB + 2 MiB ≈ **5 MiB**，可忽略。

**单张 2D 图集的铺法（唯一真相源 = `ddgi_volume.slang::ddgiProbeTileOrigin` 与
`ddgi_volume.cppm` 的同名对账函数，本表只是转述）**：
`tile 列 = coord.z`、`tile 行 = coord.x + coord.y·countsX` ⟹
`宽 = countsZ·numTexels`、`高 = countsX·countsY·numTexels`。
🔴 这是参考实现（U←x / V←z / slice←y）的**转置**：出厂 `countsX == countsZ == 16` 时两种
铺法尺寸完全相同、转置错位**看不出来**，所以单测用 `counts = (2,3,5)` 的非对称网格把
「z 走列 / x 走行 / y 走一整带」分别钉死。要改回参考同轴 = 改两处公式 + 那三条期望值。

## 4. 每帧流水线（4 条 pass，全 compute）

1. **`ddgi_trace`**：一线程 = 一枚探针的一条射线 → `RayQuery`。
   - 命中：读命中实例的 albedo（复用现有颜色表 `RtgiProbeGridColor`）+ 法向（从命中几何解）
     → 直接光 = 太阳（`lights.slang` 的 dir 光，一条 shadow ray）+ 递归项
     `(min(albedo,0.9)/π) · E_prev(命中点, 法向)`（采样**上一帧**图集）。
   - miss：天空辐亮度（复用烘焙那条 `skyCellOf` 查表，与现有烘焙同源）。
   - 写射线数据。确定性：方向只依赖探针坐标、射线序号、帧号（固定种子），不读时钟。
2. **`ddgi_blend_irradiance`**：一组 = 一枚探针（8×8=64 线程）→ 余弦加权累加 → 归一化
   （除 `2·Σw`）→ hysteresis 混合（0.97；历史全黑则丢弃历史；大变化阈值 0.25 时
   `hysteresis −= 0.75`；单帧最大变化按亮度阈值削 1/4）→ 写图集 + **同 dispatch 内复制
   border texel**（组内统一 barrier，不照抄参考实现"只在 border 线程调 barrier"的 UB 写法）。
3. **`ddgi_blend_distance`**：同上，一组 = 一枚探针（16×16=256 线程），权重
   `pow(max(0,cos), 50)`，距离截断 `1.5·|spacing|`，存 mean / mean²，hysteresis 同档。
4. **`ddgi_probe_data`**：本刀只把 relocation 偏移清零、状态置 ACTIVE（占位 pass，
   为 M3 留接口；也可以先不建，由 M3 再加）。

消费者（`rtgi.slang::rtgiIrradiance`）加**一枚枚举选路** `rtgi.giSource = "sh9" | "ddgi"`：
- `sh9` = 现有 3D SH9 场（默认，出厂暂不变）；
- `ddgi` = 新的采样面模块（M1-B 落地 = `rgl/shaders/ddgi_sample.slang`）：
  三线性取 8 角探针 → 每角：八面体方向 → tile UV → 距离图集采样 → 切比雪夫可见性权重 →
  wrap shading 权重 → 辐照度图集采样 → 权重累加 → 归一化后 `× 2π` 得 **E**。
- 两条路径返回的都是**辐照度 E**，π 契约不变。

## 5. 新增/改动的文件

**M1-A 已落地**（2026-11-06）：八面体编解码、体积数学、CPU 侧尺寸/校验、配置枚举
（`rtgi.gi_source`，默认 `"sh9"`）。文件：`rgl/shaders/ddgi_octahedral.slang`、
`rgl/shaders/ddgi_volume.slang`、`rgl/ddgi_volume.cppm`（进 rlbase 清单）、
`tests/test_ddgi_volume.cppm`、`tests/test_gi_source.cppm`。

**M1-B 已落地**（2026-11-06，未提交）：采样面、三条 compute pass、图装饰、装配与槽映射、
消费者选路。新增文件：

| 文件 | 职责 |
|---|---|
| `rgl/shaders/ddgi_sample.slang` | 体积采样面（消费者唯一入口，binding 53..56，返回 E） |
| `rgl/shaders/ddgi_trace.comp.slang` | pass 1：一线程 = 一枚探针的一条射线 → `RayQuery` |
| `rgl/shaders/ddgi_blend_irradiance.comp.slang` | pass 2：一组 = 一枚探针（8×8），余弦加权 + hysteresis |
| `rgl/shaders/ddgi_blend_distance.comp.slang` | pass 3：一组 = 一枚探针（16×16），`pow(cos,50)` + mean/mean² |
| `rgl/shaders/ddgi_rays.slang` | 三个消费者共用的球面斐波那契 + 逐帧旋转（叶子模块） |
| `rgl/shaders/ddgi_probe_data.slang` + `ddgi_probe_data_schema.lua` | `DdgiProbeData` 16B 契约（反射两侧同源） |
| `rgl/ddgi_passes.cppm` / `rgl/ddgi_passes_impl.cppm` | 三条 pass 的 `ComputePassBody` 节点体 |
| `rgl/render_graph_decorate_ddgi.cppm` | 图装饰（三条 pass + 五张附件 + 两条帧末提交） |
| `rgl/vkresources_ddgi.cppm` | `Resources::ensureDdgiProbeSlot`（binding 55 的 buffer） |

改动的既有文件（要点）：`rgl/shaders/rtgi.slang`（`rtgiIrradiance` 的 DDGI 分支，**排在实时分支
之前**）、`rgl/shaders/scene.slang` + `rgl/scene_data.cppm` + `rgl/frame_draw_list.cppm` +
`rgl/render_list_impl.cppm`（`RtgiParamsBlock` 从 80B 扩到 128B，第 80..127 字节 = 三条新 vec4）、
`rgl/ddgi_volume.cppm`（调参常量 + 七个新纯函数）、`rgl/main*.cppm`（装配与接线）、
`rgl/pass_vocabulary.cppm` / `rgl/render_graph_formats.cppm` / `rgl/render_graph_rtslot.cppm`
（三条 pass 的词表与新格式 `rg16_sfloat`）、`rgl/frame_draw_list.cppm`（新增 `writeRtgiRegion`，
见 §8.8）。

## 6. 验收（沿用现有仪器，不发明指标）

| 判据 | 怎么量 | 通过线 |
|---|---|---|
| 结构/契约 | `just build` + `just test` + `just tools-check` + `just checks --strict` | 全绿 |
| 设备/同步 | `just smoke` 的 errors/VVL | 0 / 0 |
| 能量一致性 | DDGI 臂 vs SH9 臂，同机位同帧，8-bit luma 均值比 + 与 GT 相关 | 比值明显离开 0 与 ∞，落在实测带内；归因用 2 臂对照 |
| 静止稳定性 | 静态机位连拍 16 帧（`/shotburst`）逐像素时序 std | **优于**实时屏幕空间链（p99 ≤ 1.28 LSB，目标 ≤ 1.0） |
| 收敛速度 | 改太阳/加动态物体后，每帧 luma 变化衰减到 <1 LSB 的帧数 | 记录读数，>120 帧视为不可接受 |
| 门禁 | `just gates` 五步 | 全绿；门关（`gi_source = "sh9"`）逐位不变 |

## 7. 里程碑

- **M1**（本段）：§3 资源 + §4 前三条 pass + 采样 + 选路。不做 relocation/classification/
  variability/scrolling。验收 = 上表全部。
- **M2**：调参（bias / hysteresis / rays）、性能读数（逐 pass GPU 时间——注意现有
  `just cpu` 对 `rtgi_trace` 读 0.000 ms 的仪器缺口，先修量具再谈预算）。
- **M3**（可选）：relocation / classification / variability（收敛后跳过整卷更新）。
- **M4**（可选）：滚动体积 / 旋转体积，支持大世界。

## 8. M1-B 现状与已知边界

M1-B（接渲染管线）2026-11-06 落地，未提交。本节写的是**这一刀做成了什么形态、以及哪些地方
读起来像完工而其实没有**。§4 那张流水线图是计划口径，本节是现场口径，冲突处以本节为准。

### 8.1 实测读数（本机 AMD Radeon 8060S / RADV STRIX_HALO，Vulkan 1.4.354）

> 🔴 **本表凡涉及 DDGI 臂的图像读数（两臂差异面积 / 两臂亮度比 / 能量一致性 / 静止稳定性 /
> 四臂对照的 ②④ 两臂）均已作废，本刀不重跑（下一刀的范围）。** 作废原因**换过两次**，
> 旧文里那两个都不对：① 曾归给「`rtOrigin` 零值 ⟹ 体积摆到场景外 50 m」（债-187，只解释了
> 追踪侧，修好后 DDGI 仍比「没有 GI」还暗）；② 曾把出图形态描述成「漂浮的缩小建筑」（那是
> 场景本身，出厂 sh9 同帧一样有）。现行结论 = **`ddgi_blend_irradiance` 写回的负值经递归
> 自我维持 ⟹ GI 在减光**，见 §8.13 与台账 **债-189**。
> 与 DDGI 无关的两行（出厂逐位不变、门关冒烟）仍然有效：出厂锚文件 sha256
> `a7f66306a94ffb6e…` 在债-189 修复态二进制上又复跑两次，均一致（像素层 `d9b0fadb725f36f3`）。

| 判据 | 命令 | 读数 |
|---|---|---|
| 出厂逐位不变 | `python3 tools/smoke.py shot --name m1c_anchor --start-frame 64` ×2 | 两次均 `a7f66306a94ffb6e…`（= 既有锚） |
| 门关冒烟 | `just smoke` | PASS errors=0 warnings=0，attachments=21 |
| 门开冒烟 | `python3 tools/smoke.py smoke --set 'gi_source="ddgi"'` | PASS errors=0 warnings=0，attachments=**26**（+3 图集 +2 历史） |
| 三条 pass 落图 | 同上，看引擎日志 | `ddgi: trace …` / `ddgi: blend_irradiance …` / `ddgi: blend_distance …` 三行（`ddgi_passes_impl.cppm:105/158/223`） |
| 两臂差异面积 | 第 64 帧两臂逐像素 | **33.694%** 像素改变，最大 **123 LSB**，bbox (332,131)–(1279,719) |
| 两臂亮度比 | 同上，Rec.709 字节域 | 全帧均值 82.94 → 74.62，比值 **0.8997** |
| 能量一致性 | 朝天平面区域（见 8.2） | 广场地面线性域比值 **0.9413**、运河水面 **1.0007**，均在 ±30% 内 |
| 静止稳定性 | 绝对锚连拍（见下面那条口径说明） | ddgi 64 帧（96..159）**1 次跨级**（帧 116→117，+0.729）、末 8 帧逐帧 \|Δ\| 全 < 0.05、末帧−首帧 **−0.493**；同窗口 sh9 臂最大 \|Δ\| = **0.009**、漂移 −0.071、零次跨级 |
| 确定性 | 同一条命令两个独立进程，同一绝对帧 96 | 逐位相同，两遍均 `306d0cfc01e895c7`（本刀新测） |
| 结构/契约 | `just build` / `just test` / `just checks --strict` | 0 警告 / **1160 passed 0 failed** / exit 0 且 0 警告 |

**四臂对照（第 64 帧，`--start-frame 64`）**。加第三/第四臂的理由：出厂 `rtgi.realtime = true`
⟹ 上面那列"sh9 臂"的 GI 其实来自**实时屏幕空间链**，不是 sh9 探针场。要拿 DDGI 跟"另一个世界
空间探针来源"比，得把实时链摘掉：

| 臂 | 配置 | 文件 sha256（前 16） | 全帧均值 luma | 广场地面线性 E |
|---|---|---|---|---|
| ① sh9 + 实时链（出厂） | 默认 | `a7f66306a94ffb6e` | 82.94 | 0.033161 |
| ② ddgi + 实时链在场 | `gi_source="ddgi"` | `2f5cc2fa4a96eca5` | 74.62 | 0.031214 |
| ③ sh9 探针场 | `realtime=false` | `f2de982afcf545d6` | 84.37 | 0.033707 |
| ④ ddgi，无实时链 | `realtime=false gi_source="ddgi"` | **`2f5cc2fa4a96eca5`** | 74.62 | 0.031214 |

两条由此而来的结论：

- **② 与 ④ 逐位相同**（0 像素差异）⟹ DDGI 分支确实**完全顶掉**了实时分支（实时链的六条 pass
  照跑、产物照写，只是消费者不读它）。这条同时是"分支排在实时之前"那句接线契约的实机证据。
- ④/③ = **0.8845**（全帧）、广场地面线性域 **0.9260**、运河水面 **0.9874** ⟹ 与"同口径"的
  sh9 探针场比，DDGI 低 7%~11%，仍在 ±30% 内。能量偏低的方向与 §8.3（无直接光、无反照率）一致。

⚠ 本表 ② ④ 的哈希随两处语义修正换过两次：border 取源改成对边镜像
（`88dbb189b0aba14f` → `5449fcc579c34db4`）、阈值比较搬进编码域（→ `2f5cc2fa4a96eca5`）。
两次的影响都很小（全帧均值 74.77 → 74.81 → 74.62，广场地面线性 E 0.031275 → 0.031214）
——与"辐照度是低频量"的预期一致。① ③ 两臂始终不受影响（DDGI 的 pass 根本不在图里）。

**静止稳定性的量法（本刀换过一次，口径写死在这里）**：`regress.py burst --warmup N` 是
"等到 frame ≥ N 才发连拍"，实测三次分别落在 64/65/66 ⟹ 对时域特性**起点不可复现**
（§8.10 就是这么暴露的）。改用引擎本来就有的**绝对锚** `POST /shotburst {"start_frame": N}`
并核对回包 `startFrame == N`（锚已过引擎回 409，不静默退回相对）。采集脚本 =
`/tmp/opencode/m1c_burst.py`（临时量具，不入仓；PNG 解码与亮度口径直接调 `tools/regress.py`）。
ddgi 的 0.493 漂移与跨级不是 0 是**设计后果**：hysteresis 是跨帧累积、射线方向逐帧旋转，
两者都是时域项 —— 但**跨级本身是问题**，见 §8.11。

**读数落盘物**（本轮 = 阈值域修正之后，全部来自同一个二进制）：

| 东西 | 在哪 |
|---|---|
| 四臂截图 | `build/rgl/screenshots/m1c_{anchor,ddgi_f64,sh9_noreal_f64,ddgi_noreal_f64}.png` |
| 收敛曲线 64 帧（96..159）+ 逐帧文件 sha256 | `/tmp/opencode/m1c_curve_final.txt`、`/tmp/opencode/m1c_ddgi/curve_ddgi.txt` |
| 收敛曲线 192 帧（32..223，四次跨级都在里面） | `/tmp/opencode/m1c_curve192.txt`、`/tmp/opencode/m1c_ddgi192/curve_ddgi192.txt` |
| sh9 同窗口对照（证明场景不动） | `/tmp/opencode/m1c_curve_sh9.txt`、`/tmp/opencode/m1c_sh9/curve_sh9.txt` |
| 修复前后逐帧对照 + 亮度比 | `/tmp/opencode/m1c_ratio.txt`、`/tmp/opencode/m1c_ratio3.txt`（修复前的对应物 = `/tmp/opencode/m1b_convergence.txt`） |
| 门开引擎日志 | `/tmp/opencode/m1c_ddgi_engine.log` |
| 采集/复算脚本（临时量具，不入仓） | `/tmp/opencode/m1c_burst.py`（绝对锚连拍 + 判据读数 + 两遍确定性）、`/tmp/opencode/m1c_ratio*.py` 段的调用口径写在 §8.1 表里 |

重跑 = 按 §8.1 表里的命令出图，再 `python3 /tmp/opencode/m1c_burst.py --start-frame 96 --n 64
--tag ddgi --set 'gi_source="ddgi"' --twice`。

### 8.2 能量判据的区域是怎么来的

两块区域不是"随便框一块"：判据要的是**GI 由天空项主导**的表面，即法向朝天的平面。

- `plaza_ground` = (980,210)–(1260,330)，画面右侧的铺石广场，平坦朝上、在建筑阴影里
  （阴影里的漫反射几乎只剩 GI，直接光项最小 ⟹ 这一格最接近"纯 GI 读数"）；
- `canal_water` = (120,400)–(400,540)，左侧运河水面，平坦朝上（含一小条码头边缘，
  所以它是副证不是主判据）。

两块的裁片已人工看过确认框对了东西，但**不落在 `build/rgl/screenshots/`**：`regress.py` 的
selftest 会扫那个目录里最近的 PNG、要求过滤器类型覆盖到非平凡分支（Sub/Up/Paeth），
而按区域裁出来的小图全是 filter 0 —— 实测把四张裁片放进去之后 `regress.py` 自检当场红
（「真实截图 filter 分布覆盖非平凡分支（实得 ((0, 140),)）」，删掉裁片即恢复）。
往那个目录写**非引擎出图**的 PNG 之前要先想这条。
体积覆盖不是问题：出厂 `rtgi.grid` 的 AABB 是 ±1.1626，而**整个场景的世界半径就是 1.1626**
（`configs/runtime.lua` 债-168 那段尺度事实）⟹ 可见画面基本落在体积内，采样点不必靠钳边兜出去。

### 8.3 ~~不做直接光、不做递归~~（已被 M1-C 取代，见 §9）

本节写的是 M1-B 的边界，**那条边界已经在 M1-C 收掉**：`ddgi_trace` 的命中辐亮度今天不是
`baseColor` 常数发射面，而是「直接光（含阴影射线）+ 递归（上一帧辐照度）」。公式、能量口径、
实测读数与**仍然没做**的部分 → §9。留这一节的理由只剩一条：它记的「本场景 1591/1591 个实例的
baseColor 是纯白（债-169）⟹ 量不到任何有色反弹」**到今天仍然成立**，M1-C 的直接光吃的还是
同一张颜色表，所以反照率仍然没有颜色可言。

### 8.4 射线数据的容器与 §3 那张表不一致（元素契约不变）

§3 表写 `StructuredBuffer<float4>`，实现是 **`rgba32_sfloat` 的 2D storage image**
（宽 = `kRaysPerProbe` = 64，高 = `probeCount`）。原因不是省事：`precheckComputeOutputs`
要求**图内每条 compute pass 至少写一张 image**，而三条 ddgi pass 里 trace 只写射线数据，
用 StructuredBuffer 就过不了那道预检。元素契约（`float4 = (L.rgb, hitT)`，miss = 1e27，
背面 = `-hitT × 0.2`）与总字节数一位没变。要改回 StructuredBuffer = 先给预检加"写 buffer 也算"
的口径，那是另一刀。

### 8.5 历史不走 UAV 自读，走图的 history 附件

参考实现的 blend 核在同一条 dispatch 里读 `Output[tid]` 当历史（UAV 自读）。本机实测：
RGBA16F / RG16F / RGBA32F 三种格式的 `optimalTilingFeatures = 0x1dd83`，**都不含**
`VK_FORMAT_FEATURE_2_GENERAL_READ_BIT` ⟹ 照抄就是未定义行为（今天能跑出图，换驱动/换
tiling 就是读脏）。改法 = 历史由渲染图的 `history` 附件承载 + 两条帧末 blit（与 rtgi 实时链
`rtgi_commit` / `rtgi_commit2` 同一条既有机制），blend 读的是**上一帧**的历史槽而不是自己
正在写的那张。

### 8.6 border 取源 = 对边镜像（与参考实现同式；这里记的是**改过一遍**的账）

第一版把 border 取源写成了**复制最近的 interior 边缘**，理由写的是"八面体正方形边界在球面上
退化、没有下一张面可接，所以镜像没有对应物"。**这个理由是错的**：正方形是**自粘**的——边界
不是某张贴图的边，而是同一个球面折进方块后自己贴自己的地方，越过 `u = +1` 再回来的方向与从
另一侧进去的方向是同一批（赤道那一圈）⟹ "越过边界"的语义是**反射到对边**。参考实现
`ProbeBlendingCS.hlsl::UpdateBorderTexel` 的 corner / row / column 三支正是这个意思
（角：两轴都翻到对侧 interior 边缘；行/列：越界那轴取紧邻 interior，**沿边那轴翻** `last − 下标`）。

后果的形态值得记一笔，因为它是本项目反复登记的那一类：**只在赤道附近（正方形四条边）有缝，
而辐照度是低频量 ⟹ 画面只是"边缘略糊/略跳"**。不会崩、不会响、两臂对比也看不出名堂。
所以这一处**没有**任何渲染级判据，只能靠单测把语义钉住：

- `tests/test_ddgi_volume`「四边与四角取对边镜像」= 坐标层面逐条钉（四边各一条 + 四角各一条 +
  「取源恒在 interior 区内」的构造性不变式）；
- 🔴 同文件「单点非零 tile ⟹ 边界拿到对边镜像值」= **阳性锚**，判据形态是
  **「沿边那根坐标必须被换掉，而且换不到自己身上」**（tile 边长为偶数 ⟹ `last − y` 无整数不动点）。
  必须有它的原因是：旧的复制写法在坐标层面**自洽**（四条边都"看着对"、取源也恒在 interior 内）。
  ⚠ 这条一开始写的是"数一数几枚边界读到非零"，拿旧实现做变异自检时**它不红**——镜像与复制是
  **共轭**的两种规则，同一张合成 tile 下读到的枚数相同（实测都是 3 枚，只是位置不同）。
  换成"坐标换没换"之后，旧实现下四处断言同时红（变异自检记录见本文件头的 M15b）。

两侧仍是同一个纯函数（`ddgi_volume.slang::ddgiBorderSourceTexel` ↔
`ddgi_volume.cppm::ddgiBorderSourceTexel`，CPU 那份有单测、GPU 那份逐字同式），
两条 blend pass 共用它，只差 tile 边长（8 / 16）。

### 8.7 没有主机侧读数的两条 GPU 分支

- **背面占比 → 整枚探针不更新**（阈值 0.1）：判定与丢弃都发生在 blend 核内部，CPU 侧
  今天**没有任何回读**，也就没有台账数字。它错了（比如恒判成超阈值）只会表现为"GI 不动"。
- **hysteresis 的收敛速度**：§6 表里"改太阳后每帧变化衰减到 <1 LSB 的帧数"这一条**未量**
  （本刀没有可改的动态光源，且 8 帧连拍不足以看衰减尾巴）。

这两条要等 M2 的回读量具，或等 M1-C 做出可改光源的场景之后再看。

### 8.8 🔴 这一刀踩的雷：参数写侧漏字段 ⟹ `gi_source` 静默失效

第一次接完管线的实机读数：**ddgi 臂与 sh9 臂的成片逐位相同**（同一个 sha256），而
errors=0、VVL 0、`just reflect` 0 问题、三条 pass 的启动日志都在、`just test` 全绿。

根因不在 DDGI：`vkrenderer_impl` 把 `SceneFrameData` 拼成契约 `RtgiParamsBlock` 用的是
**聚合初始化列表**，M1-B 给契约加了三条 vec4 而这个列表停在旧的五条 ⟹ 没列出的三条被
**静默零初始化** ⟹ shader 读到 `ddgiParams.x = 0` ⟹ DDGI 分支一次都不进。
「填值对了、写字节漏了」这一跳当时**没有任何判据**：`tests/test_rtgi_params` 钉的是布局
（(a)）与填值（(b)(c)(d)），中间那一跳没人看。

处置（按"让错的东西编不过"而不是"让它被看见"）：
1. 写侧抽成 `frame_draw_list::writeRtgiRegion`，改成**整块 memcpy** ⟹ 新增字段自动跟着走；
2. 函数头两条 `static_assert` 钉住「`SceneFrameData` 那八条连续、总宽 == 契约宽」⟹
   漏加字段变成**编译期**红；
3. `tests/test_rtgi_params` 补两条用例（八条各填不同哨兵 ⟹ 每 16 字节各写到哪一格 + 区外不动；
   以及只写 `ddgiParams` 的回归锚）。变异自检：把 memcpy 长度改回 80B（= 现场那次失效的
   形状）⟹ 两条用例当场红（门位读回 0 而不是 1）。

这是 AGENTS §项目哲学第 2 条点名的债-118（"调用点用聚合初始化时生成物重新失去保护"）的
**又一个实例**，且形态不同：那次是位置初始化丢名字，这次是**指定初始化漏成员**。
同一条 `RtgiParamsBlock` 拼块写法在 `vkrenderer_impl` 里还有别处（wet/shadow/light 各区仍是
内联 memcpy + 拼块），**那些区还在同一个坑里**——本刀只把 RTGI 区捞出来，其余未动。

### 8.9 DDGI 的烘焙指针曾经读错蕴含（`rtgi.realtime` ≠ `rtgi.enabled`）

量第四臂（`realtime=false` + `gi_source="ddgi"`）时撞出来的：装配层拒启动，消息说
`rtgi.gi_source = "ddgi" 蕴含 rtgi.enabled = true`，而配置里 `rtgi.enabled` 就是 true、
启动日志里 BLAS/TLAS/grid bake 三行都在。**消息指错门**（拒启动本身是对的，所以它没被
"两臂逐位相同"那类判据抓到）。

根因 = `assembleBackEnd` 只有一个 `RtgiBake*` 入参，而它同时被 `assembleRtgiTrace` 当
"门关就早退"的门用（那个门是 `rtgi.realtime`）。DDGI 复用了同一个指针 ⟹ 它的成立条件被
悄悄换成了"实时链开着"，而它真正需要的是"烘焙跑过"（= `rtgi.enabled`）。

处置 = 拆成两个入参：`rtgiBake`（门 = `rtgi.realtime`，实时链专用）与 `ddgiBake`
（门 = `rtgi.enabled`，DDGI 用），两边各读自己那条蕴含；`assembleDdgiPasses` 的判据 1
注释同步改准（它原先写"今天不可达"，现在 nullptr 是 `rtgi.enabled=false` 的正常形态，
由判据 2 报出点名配置键的消息）。

**这条为什么值得单独记**：它是"两个消费者共用一个指针、而它们的成立条件不同"的通用形态，
与 §8.8 是同一类错（**接线读错源**）的两种表现——一个静默、一个指错门。M1-C 接直接光时
还要往这条接线上加东西（太阳参数、shadow ray 的 TLAS），加之前先读这两节。

### 8.10 🔴 32 帧窗口内**没收敛**：「8 帧相邻帧差」这条读数不能当判据用

第一次量静止稳定性得到 0.030（与实时链的 0.066 相当），第二次同样的命令得到 **0.133**。
差在哪不是噪声，是**连拍起点帧**：`regress.py burst --warmup 64` 是"等到 frame ≥ 64 才开连拍"，
实测三次分别落在 64 / 65 / 66，而 DDGI 在这段窗口里**还在台阶式爬升**——起点差一两帧，
窗口里有没有踩到那个台阶就完全不同。

拉长到 32 帧（起点 frame=65，border 改镜像之后重测）看逐帧全帧均值 luma 就清楚了
（`/tmp/opencode/m1b_convergence.txt`）：

```
74.862, 74.894, …… 74.917, 74.970,                ← 台阶 1（+0.77）
75.736, 75.646, …… 75.727, 75.727,                ← 台阶 2（+0.87）
76.596, 76.574, …… 76.426, 76.418                 末帧 − 首帧 = +1.555
```

- 稳态相邻帧差是 **0.01~0.06** 量级（与实时链的 0.066 同量级），两次台阶是 **0.765** 与 **0.869**；
- 台阶 1 那一步改了 **27.166%** 的像素、最大 30 LSB、bbox 覆盖右下大半屏 ⟹ 不是单枚探针的事，
  是**一批探针同时换态**（形态与 blend 核里"变化超过阈值就把 hysteresis 削掉 0.75"那条规则一致：
  它一旦触发，那一枚探针当帧几乎全量吃新值）；
- 32 帧末尾仍在 +1.56 的漂移上，**没有**收敛到 §6 表要的"每帧变化衰减到 <1 LSB"；
- 两次台阶相隔 16/17 帧——**不是周期**：后来把窗口拉长到 192 帧（绝对帧钉死）看到四次跨级落在
  帧 50 / 72 / 89 / 116，间隔 22 / 17 / 27，之后 107 帧一次都没有 ⟹ 是收敛过程中的**一次性**
  事件，越来越稀。逐条读数与归因 → §8.11。

所以本刀的诚实口径曾是：**静止稳定性这条没通过**。§8.11 记了第一次修正（阈值比较域，
**没修好**）；§8.12 记了真正的成因与修法（**每探针射线 64 → 256**，跨级清零）。
✅ 收尾状态：256 射线档在同一窗口 0 次跨级、尾段逐帧 |Δ| ≤ 0.05 LSB、同绝对帧跨进程逐位相同
⟹ 这条**通过**，读数见 §8.12。⚠ 旧的 0.030 LSB 读数作废（它依赖起点帧，32 帧窗口不支持它）。

### 8.11 🔴 阶梯收敛：一次**没修好**的修正（阈值比较域），以及它排除掉的方向

**现象**（§8.10）：静止场景、`gi_source="ddgi"`，全幅均值 luma 每隔十几二十帧**跳一级**
（一次 +0.7~+1.0 LSB），跳完就停在新水平上。修复前 32 帧窗口里两次。

**提出的机理**（主 agent 的判断，我逐条对代码核对）：`kIrradianceThreshold = 0.25` /
`kBrightnessThreshold = 0.10` 是参考实现在 **gamma(5) 编码后的 [0,1] 域**里调的常数，
而 §1 把存储改成了线性 RGBA16F ⟹ 比较落进线性域，同一个数的含义变了，"大变化"判据提前且
成片触发。**核对结果：机理的前半段成立，后半段（"1/1024 最小步进也串了域"）不成立。**

| 说法 | 核对 |
|---|---|
| 参考实现在比较前做 `pow(E, 1/gamma)` | ✅ `ProbeBlendingCS.hlsl:514` 先编码，再算 `delta`、再比两枚阈值；而且它**存的就是编码值**（消费者侧再解回来，那是 §1 差异表第 1 条）⟹ 这两枚常数确实是编码域常数 |
| 本项目把比较留在了线性域 | ✅ `ddgi_blend_irradiance.comp.slang` 里 `old` / `sum` 都是图集里的线性值 |
| 「最小步进 1/1024 也在编码域」 | ❌ **本文件从来没有这一步**（§1 差异表把它当"低比特格式的补偿、线性 fp16 不需要"刻意省掉了，见文件头差别②）。要搬一个不存在的常量无从搬起 ⟹ 这一条**没做**，也提醒后来人别去代码里找它 |

**做了什么**：只把**比较**搬到编码域。`thresholdDomain(E) = pow(max(E,0), 1/gamma)`，
两枚阈值各编码后再比；**lerp 与累加留在线性域**（不学参考实现连 lerp 一起搬——那等于把 §1
那条差异撤销一半，而 fp16 在编码域的相对精度更差，正是当初选线性存储的理由）。
gamma 走 CPU push（`kIrradianceEncodingGamma = 5.0f`，占原 `pad1` 那格，结构体 80B 不变），
shader 不写死。距离那条 pass 不在此列：它只有 hysteresis、没有阈值（与参考实现同）。

**🔴 实测结论：这个修正没有修好阶梯收敛。** 同一条命令、同一个绝对帧窗口，修复前后逐帧对比
（`/tmp/opencode/m1c_curve192.txt` vs `/tmp/opencode/m1b_convergence.txt`）：

| 帧 | 修复前 | 修复后 | 差 |
|---|---|---|---|
| 71 | 74.970 | 74.771 | −0.199 |
| **72** | **75.736**（跨级 +0.765） | 74.830 | −0.906 |
| **73** | 75.646 | **75.603**（跨级 +0.773） | −0.043 |
| **89** | **76.596**（跨级 +0.869） | 75.700 | −0.896 |
| **90** | 76.574 | **76.569**（跨级 +0.869） | −0.005 |

**跨级只是被推迟了一帧，幅度一位没变**（0.765→0.773、0.869→0.869）。能量侧也几乎没动：
第 64 帧 ddgi/sh9 均值亮度比 0.9020 → **0.8997**，广场地面线性 E 比 0.9431 → **0.9413**。
⟹ 阈值域这件事**是真的**（常数确实该在编码域比，改完之后语义与参考实现对齐了），
但它**不是阶梯的成因**。这一条要记下来，否则下一个读文档的人会以为已经修掉了。

**排除掉的两条**（都有实测）：

- **不是场景在动**：同一台机器、同一窗口（绝对帧 96..159）跑出厂 sh9 臂，
  最大单帧 |Δ| = **0.009**、末帧−首帧 = **−0.071**、零次跨级 ⟹ 场景是静止的，跨级是 DDGI 自己的。
- **不是采集起点没钉住**：改用绝对锚 `/shotburst {"start_frame": N}` 之后，
  两个独立进程在同一绝对帧的 PNG **逐位相同**（帧 96 两次均 `306d0cfc01e895c7`），
  且 64 帧窗口与 192 帧窗口在重叠区间 96..159 的逐帧均值**最大差 0.000000**
  ⟹ 历史换代 / barrier / UAV 自读这条线可以排除（`historyValid` 只在换代那一帧为 0，
  而换代需要 RT 附件重建，日志里 0 条 resize/warning）。

**现在最像的解释**（未证实，留给下一步）：把窗口拉到 192 帧，四次跨级落在绝对帧
**50 / 72 / 89 / 116**，间隔 22 / 17 / 27 帧，**之后 107 帧一次都没有** ⟹ 不是周期，
是收敛过程中越来越稀的**一次性事件**。而"大变化"判据取的是 `max3(oldE − newE)`
——**任一通道**变暗超过阈值就把整枚 texel 的 hysteresis 削到 0.22，于是**亮度可以朝上跳**
（本场景天空有色、实例 baseColor 全白，通道之间确实会分叉）。触发源最可能是逐帧旋转那
32 根方向的蒙特卡洛噪声：某一帧的样本让某枚 texel 的某个通道显著变暗，整枚 texel 就吃一次
0.78·delta 的大步。收敛后期 delta 变小，不再越过阈值 ⟹ 事件自然停止。

**下一步该做的不是再调这两枚阈值**，而是先让这件事**可观测**：把"本帧有多少枚 texel 触发了
削阈值"回读到 host（§8.7 已经登记过背面比例没有 host 读数，同一把债）。没有这个读数，
任何"调 hysteresis / 调阈值 / 改旋转射线根数"都是在没有判据的四个自由度上试。

**验收读数（绝对帧钉死，`/tmp/opencode/m1c_curve*.txt` 落盘）**：

| 判据 | 通过线 | 实测（修复后） | 判定 |
|---|---|---|---|
| 跨级次数与幅度（96..159，64 帧） | ≤ 2 次，且幅度降到 ~0.1 LSB | **1 次**（帧 116→117，+0.729） | 次数在线上，**幅度一位没降** |
| 同上，拉长窗口（32..223，192 帧） | — | **4 次**：帧 50→51 +1.016、72→73 +0.773、89→90 +0.869、116→117 +0.729；之后 107 帧零次 | 记录 |
| 与修复前**同窗口**逐帧对照（65..96） | — | 修复前 2 次（71→72 +0.765、88→89 +0.869）；修复后 2 次（72→73 +0.773、89→90 +0.869） | ❌ **没有改善**（"64 帧里 1 次"不是进步：窗口起点 96 已经越过其中两次） |
| 末 8 帧逐帧 \|Δ\| | 全部 < 0.05 LSB | 0.020/0.022/0.009/0.033/0.029/0.015/0.039/0.027 | ✅ |
| 末帧 − 首帧 \|·\| | ≤ 0.3 LSB | **0.493**（96..159）；**3.958**（32..223） | ❌ |
| 确定性（同命令两遍，同绝对帧） | 逐位相同 | 两遍均 `306d0cfc01e895c7`；且 64 帧与 192 帧两条曲线在重叠区间最大差 0.000000 | ✅（本刀新测） |
| ddgi/sh9 均值亮度比 | 记录 | **0.8997**（修复前 0.9020） | 记录 |

### 8.12 ✅ 阶梯收敛的真正成因与修法（每探针射线 64 → 256）

§8.11 把方向指向"逐帧旋转射线的蒙特卡洛噪声触发大变化判据"，但当时**没有直接验证**。
2026-11-06 用一次单变量实验收口：只改 `ddgi_volume.cppm::kRaysPerProbe`（64 → 256），
其余一律不动（阈值比较域保持 §8.11 的修法、hysteresis 0.97、同一机位、同一绝对帧窗口）。

**结果（`/tmp/opencode/r256/`，绝对帧 32..127 共 96 帧）**：

| 判据 | 64 射线（§8.11） | **256 射线（本节）** |
|---|---|---|
| 单帧 \|Δ\| > 0.2 LSB 的次数 | 4 次 / 192 帧（+0.73 ~ +1.02） | **0 次** |
| 尾段逐帧 \|Δ\| | 0.02 ~ 0.04（但有跨级） | **≤ 0.016（一处 0.110）** |
| 收敛形状 | 平走 → 突跳 → 平走 | **平滑单调**（每 8 帧增量 0.17 → 0.03 → 0.01） |
| 收敛到平坦 | 192 帧仍在漂（末帧−首帧 3.958） | 约 **90 帧** 进入 \|Δ\| ≤ 0.02 |
| 跨进程确定性（同绝对帧） | 逐位相同 | **逐位相同**（3 帧两遍哈希全同） |

⟹ 成因确认 = **单帧估计的方差**（不是阈值语义、不是同步、不是场景运动）。256 射线把标准差
压掉一半，探针的「大变化」判据不再被噪声成片触发。成本 = 2048×256 = **52.4 万条射线/帧**，
仍低于实时屏幕空间链的 8 spp 半分辨率（约 184 万条），所以这不是"用性能换稳定"的让步。

**留下的两条边界**（写清，别当成已解决）：
- 256 是实测点，不是扫描出来的最优点：128 没测。要往下调必须用同一套判据（跨级次数 + 尾段
  \|Δ\| + 收敛帧数）重测，不能凭"看起来还行"。
- 收敛期约 90 帧（1.5 s @60fps）内画面仍在缓慢变亮——这是从"距离图集空"开始的正常热身
  （距离 0 ⟹ 切比雪夫可见性权重贴 0.05 保底 ⟹ GI 偏暗，随后回升）。要缩短只能做距离图集的
  初值（例如按 `probeMaxRayDistance` 预填），本刀没做，登记为 M2 的可选项。

### 8.13 🔴 债-189：DDGI 的 GI 在**减光**（写回负值经递归自我维持），以及一条不靠探针的判据

**症状（探针无关，两行读数就够）**：修完 债-187 之后，DDGI 臂帧 64 均值 **38.0402**，
而把 `ddgiSampleIrradiance` 的返回强制改成 `float3(0)`（= 「这一臂完全没有 GI」的参照臂）
得到 **67.1083**。曝光是 `configs/scene.lua` 顶层常量（非自适应，唯一消费者
`tonemap.frag.slang::readExposure`），ACES 单调 ⟹ 「多一项辐照度反而更暗」只能是
**那一项为负**。

**为什么数学上不该有负值**：写回式 `value = old + (1−h)·delta` 等价于
`h·old + (1−h)·sum`，而 `h ∈ {0, 0.22, 0.97} ⊂ [0,1]`（`kHysteresis` 0.97，被两枚阈值
最多拉低 0.75），`sum` 的权重是 `max(0, dot(·))` ⟹ **old、sum 都非负时不可能为负**。
所以负值只能是「存进去之前就已经脏」。

**来源定位（在 HEAD 态上只加一处钳位，其余全原样）**：

| 单点钳位 | DDGI 帧 64 均值 | 判据（> 67.1083） |
|---|---|---|
| 无（HEAD 锚） | 38.0402 | 红 |
| 只钳 miss 的天空辐亮度 `sky` | 38.0402 | 红 ⟹ **不是天空表** |
| 只钳直接光 `direct` | 38.0402 | 红 ⟹ **不是直接光** |
| **只钳递归项 `ePrev`** | **81.6783** | **绿 ⟹ 负值经递归项进射线数据** |

`ePrev` 是「上一帧辐照度图集」的采样值 ⟹ 这是一个**自我维持的环**：图集脏 → `ePrev` 脏 →
射线数据脏 → `sum` 脏 → 写回更脏，并被 `kHysteresis = 0.97` 钉住（每帧只换 3%）。

🔴 **环的种子未定位**，本刀不装懂。已排掉的候选：首帧回读未初始化的 hist（只保留
「首帧不回读 hist」这一处改动时，均值仍是 38.0402 = 红 ⟹ 它不是种子）。剩下的候选
= 距离图集喂给 `chebyshev`/`weight` 的未初始化值（§8.12 末条已经登记过「距离 0 ⟹ 可见性权重
贴 0.05 保底」这条相邻事实）、以及 RGBA16F 溢出。要往下查需要一条**能看到符号的 GPU 读数**，
见下面「被撤回的仪器」。

**本刀的修法（两处，都是护栏）**：`ddgiSanitizeIrradiance`（`rgl/shaders/ddgi_volume.slang`，
CPU 孪生在 `rgl/ddgi_volume.cppm`）——先 `select(isfinite)` 再 `max(·, 0)`，**顺序是承重的**：
shader 的 `max(a,b)` 按 `b > a ? b : a` 展开，`a` 为 NaN 时返回 NaN 而不是 0。装在
① `ddgi_blend_irradiance` 写回处（根因侧）与 ② `ddgi_irradiance_core` 返回处（消费端兜底）。
**曾加过又撤的两处**：「首帧不回读 hist」零贡献（上表）；「让跳过路径也无条件写 `g_out`」
把均值推到 96.4472（比出厂 sh9 的 82.9364 还亮，方向更可疑）。两条都在注释里留了「为什么撤」。

**判据（硬，且不退化成「E 非负」）**：`DDGI 臂帧 64 均值 > 67.1083`。
为什么不能用「数负值个数」：钳位是**冗余**的（只留写回钳位 = 70.3519、只留消费端钳位 =
92.6155，各自都能让「非负」成立），一个只查非负的判据在「护栏盖住症状」与「种子被修掉」
两个世界里给同样的绿 = 恒绿。方向判据能分开它们。

```bash
# 判据两臂（同一构建，各自独立进程）
python3 tools/smoke.py shot --name j_ddgi --start-frame 64 --set 'rtgi.gi_source="ddgi"'
# 参照臂：把 ddgi_sample.slang 的 return 临时改成 float3(0.0,0.0,0.0)，just reflect && just build
#   → 记均值；改完必须还原并重跑 just gates（这是临时构建，不进提交）
```

| 读数 | 值 |
|---|---|
| 修前（HEAD，= 债-187 修完态） | 38.0402，pixel `644816696e533be2`，与 sh9 比 **0.4587** |
| 「采样恒 0」参照 | **67.1083** |
| 修后（本刀） | **94.1316**，pixel `fa4d2735f7161263`，与 sh9 比 **1.1350** |
| 出厂 sh9 | 82.9364，pixel `d9b0fadb725f36f3`；锚文件 sha256 `a7f66306a94ffb6e…` ×2 |
| `just test` | 1166 例 / 502683 断言（新增 `ddgiSanitizeIrradiance` 一条 71 断言） |

🔴 **被撤回的仪器（别再照抄）**：本刀一度用「把采样返回值画成二值掩码」数负值/NaN 占比，
报过 `E<0 18.27%` / `坏点 33.789%` / `33.795%` 三个数——**全部作废**。该掩码的「好」值取
`float3(-1e4)`，实测并没有把画面刷黑（出图仍是正常场景），说明它报的百分比不是符号占比。
另有一条相关限制：`/shot` 的附件回读落 8-bit PNG，负值与 0 都落 0，**看不到符号**；
`ddgi_distance`（RG16F）更是直接 `capture_sink: unsupported capture format 83` 拒捕。
下一刀要查种子，先解决「怎么读到带符号的原字节」这件事。

🔴 **本刀新暴露、未处理**：修后 DDGI 臂在**钉帧 64** 下三次独立进程给出
92.0684 / 93.1017 / 94.0477，三个不同 pixel_sha256（修前三次逐位相同）
⟹ §6 的确定性判据在修后是红的。量级约 2 LSB 均值，不影响本判据（阈值余量 27），
但它意味着 M1-B/M1-C 重跑时「同命令两独立进程逐位相同」这一条**大概率过不了**，
先记在这里，别到验收时当成新回归。

## 9. M1-C：直接光与递归（命中着色）

> 🔴 **本节全部读数作废，本刀未重跑**（四臂对照 / 96 帧静止稳定性 / 确定性 / `--sync` /
> 能量一致性都在下一刀）。作废原因见篇首与 §8.1 的说明——**不是**空间口径，是 §8.13 的
> 写回负值。
> ⚠ 与本节直接相关的一条新事实：M1-C 的**递归项就是负值的入口**（§8.13 的表：只钳 `ePrev`
> 让均值从 38.0402 跳到 81.6783，只钳 `direct` 或天空都是零变化）。本节把「直接光 + 递归」
> 当成 M1-C 的两块地基，而今天实测说：直接光那一块是干净的，递归那一块在往图集里回灌脏值。
> 本刀只在写回与消费两端各加一道钳位**止住**它，**没有**修环的种子（未定位）。
> 判据 = §8.13 的「DDGI 帧 64 均值 > 67.1083」，实测修后 94.1316。

M1-C 2026-11-07 落地，未提交。§4 第 1 条承诺的两项（直接光 + 递归）在这里做完，
§8.3 那条"本刀都没做"随之作废。**本节是现场口径**：公式、取值理由、实测读数、以及仍然没做的部分。

### 9.1 公式与能量口径

命中点出射辐亮度（`ddgi_trace.comp.slang`，只算正面命中）：

```
L_hit = albedo·(1−metallic)/π · Σ_i  color_i · max(0, N·L_i) · atten_i · shadow_i     // 直接光
      + min(albedo, 0.9)/π · E_prev(P + N·normalBias, N)                                // 递归
```

- **能量口径逐字同 `pbr.slang::shadeLight` 的漫反射半边**：`diffuse = albedo·(1−metallic)/π`、
  单灯贡献 = `atten · radiance · NdotL · diffuse`。specular 整项不要——探针存的是漫反射辐照度。
- **灯的面**逐字同 `shadeLights`：`gl.params.y < 0.5` = 定向光（`L = −direction`、无衰减），
  否则点光（`atten = saturate(1 − dist/range)`）；`readLightCount() == 0` 回落 scene header
  的头单灯。回落分支不是防御性废话：出厂 bistro 走的就是它（`lightCount = 0`），
  不写这条 = 直接光整条静默消失而 errors=0。
- **`min(albedo, 0.9)`** = 参考实现 `RtgiShading` 对探针入射反照率的夹（数值出处
  `ddgi_volume.cppm::kAlbedoEnergyCap`，走 push）。它撑的不是数值而是**性质**：递归
  `L = albedo/π · E_prev` 在 `albedo = 1` 时半球积分恰好守恒 ⟹ 数值误差只进不出、图集单调爬升。
  单测因此钉的是 `0 < cap < 1`（性质）而不只是 `== 0.9`（数值）——见 §9.6 的变异 M28。
- **metallic 恒 0、emissive 不加**：实例表（`RtgiProbeGridInstance`：顶点地址/步长/objectIndex）
  与颜色表（`RtgiProbeGridColor`：rgb + pad）**都没有可用通道**。接它们要动烘焙的资产面，
  不是这一刀顺手的事。shader 里写成具名常量 `kHitMetallic = 0.0` 而不是把 `(1.0 − 0.0)` 消掉，
  是为了让"这里本该有个通道而今天没有"留在代码里。
- **命中几何法向**取法逐字同 `rtgi_surface_probe.comp.slang:85-103`（顶点 BDA +
  `primitiveIndex·3·stride` 解三顶点 → 叉积 → 乘 `CommittedObjectToWorld3x4` 的线性部分 →
  翻向射线来向）。退化三角形/奇异实例矩阵**返回 (0,0,0) 而不是 NaN**：NaN 顺着 `N·L` 污染
  整条射线，而它不进 VVL。这是全仓第三处同种取法，没抽共享的理由写在该文件头
  （前两处各自带落盘锚，纯搬移要逐位证明无损，而本刀已带着一条渲染语义变更——两件事混了
  红了分不清是谁）。**这笔账挂着**：见 §9.7。

### 9.2 阴影射线：TMin / TMax 的取值理由

`shadow_i` = 从 `P + N·shadowNormalBias` 朝 `L` 发一条 `RayQuery`，命中 = 0、未命中 = 1。
TLAS 用的是**探针射线同一枚**（烘焙持有），不另建。

| 量 | 值 | 为什么是这个数 |
|---|---|---|
| `shadowNormalBias` | 0.01（`kShadowNormalBias`） | 太小 ⟹ 命中点就在几何表面上，射线打到自己（自阴影条纹）；太大 ⟹ 薄几何不再挡光（阴影漏）。取主射线地板的 10 倍、探针间距（0.155）的 1/15。**与采样面的 `kNormalBias = 0.1` 刻意不同值**：那枚治成片贴面自遮挡，本枚治射线贴面自交，复用一枚 = 改一个病动另一个 |
| `shadowTMin` | 0.001（`kShadowRayTMin`） | 与烘焙 `kGridTMin`、实时链 `kTraceTMin` 同一个 1mm 口径（权威位图在 `rtgi_probe.comp.slang` 文件头） |
| `shadowTMaxDir` | 3.5224 = **体积 AABB 的体对角线**（`ddgiShadowRayTMaxDir`） | 定向光没有"到灯的距离"可给。体对角线是盒内任意两点距离的上界；拿 1e27 当远界会让驱动的包围盒遍历退化（`tMax−tMin` 参与层级剔除的数值比较），而实时链那条占位值已经为这件事记过一笔债。**⚠ 不彻底**：命中点不一定在盒内（屋顶之上、地面之下），那种点朝灯的距离可以超过它 ⟹ 该挡的没挡。彻底做法是按 `SceneBounds.radius` 给，与 `kDdgiTraceTMaxPlaceholder` 同一条债，M2 一起定 |
| 点光 TMax | 到灯的距离（shader 内现算） | 灯**之后**的遮挡与这条射线无关 |

不做 alpha-test：与 M1-B 的探针射线同一条简化（烘焙的 `rtgi_probe_grid` 对 MASK 材质会 discard，
本文件两条射线都不 discard）。**两条一致比一条精确更重要**——树叶在两张表上要么都挡要么都不挡。

### 9.3 递归读 history 的依据（以及为什么不能读别的）

递归项读的是 `ddgi_irradiance_hist` / `ddgi_distance_hist`——**帧末 `ddgi_commit_*` 写入的那两张**：

- 读本帧正在被 blend 写的那两张 = UAV 自读，而本机 RGBA16F/RG16F **不报**
  `VK_FORMAT_FEATURE_2_GENERAL_READ_BIT`（§8.5 实测）⟹ 规范下的未定义行为；
- 跨 pass 读"本帧的图集"则依赖调度次序，是时域污染；
- 图装饰因此给 `ddgi_trace` 补了两条 `sampleRead` 输入（M1-B 时它一条图输入都不声明）。
  帧内次序是 trace 读 hist → … → 帧末 commit 写 hist ⟹ **本帧读不到本帧写入的部分**，
  不存在"本帧读本帧"的 hazard。形态逐字同 `rtgi_temporal` 读 `rtgi_hist`。
- **首帧 / 换代帧 `historyValid = 0` ⟹ 递归项整项按 0**。判据与 blend 同一条
  （`frameIndex > 0` 且两张 hist 的 generation 都没变），但**两张各自记**：它们是两次 ensure
  拿到的两个附件，共用一个读数会漏判"只重建了一张"。为什么必须丢历史而不是读未初始化字节：
  垃圾值会被 hysteresis 以 0.97 的权重留在图集里 ~33 帧，"暗一帧"变"暗一秒"。

**取数面**：trace 是 compute shader object，`makeMappedCompute` 只烘 resource heap 的槽
（sampler 描述符在另一座堆、步长不同），所以递归项用**手动双线性**（4 次 `Load`，REPEAT 语义
与共享 sampler 逐字同）。先例 = `rtgi_history_fix`（同一条限制、同一处置）。
🔴 **三线性 / wrap shading / 切比雪夫那套公式没有抄第二份**：它搬进了新的共享模块
`ddgi_irradiance_core.slang`，两侧各实现一个 `IDdgiAtlasFetch`（硬件 `SampleLevel` / 手动 `Load`）。
搬移无损的机械证明 = 去注释去空行后逐行对拍，差异**只有申报过的四处**（签名、偏置外提到调用方、
`biasedP`→`biasedPRt`、三处取数改走接口），算术一位未动。

### 9.4 实测读数（本机 AMD Radeon 8060S / RADV STRIX_HALO）

**门禁与锚**（全部来自同一个二进制，改后重跑）：

| 判据 | 命令 | 读数 |
|---|---|---|
| 结构/契约 | `just build` / `just test` / `just checks --strict` | exit 0（0 style 警告）/ **1162 passed 0 failed**（502517 断言）/ exit 0 且 0 警告 |
| 出厂逐位不变 | `python3 tools/smoke.py shot --name m1c_anchor_N --start-frame 64` ×4 个独立进程 | 四次均 `a7f66306a94ffb6e…`（= 既有锚，改前两次 + 改后两次） |
| 门关冒烟 | `just smoke` | PASS errors=0 warnings=0，attachments=21 |
| 门开冒烟 | `python3 tools/smoke.py smoke --set 'gi_source="ddgi"'` | PASS errors=0 warnings=0，attachments=26，三条 pass 日志在（trace 那行新增「实例 1591 条 / 阴影偏置 0.01 远界 3.5224 / 能量上限 0.9」） |
| 确定性 | 同一条命令两个独立进程，绝对帧 32 / 绝对帧 64 | 帧 32 两遍均 `5c6098a0a38f691a`；帧 64 两次均 `dc8dccd627609c09` |

⚠ **同步验证档（`--sync`）本刀是 10 条 `WRITE_AFTER_WRITE` hazard**，但**出厂 sh9 臂同样 10 条、
同一枚 `VkImage 0xd000000000d`（深度附件）** ⟹ 非本刀引入，是既有的深度布局问题，
`--sync` 在两条臂上都红。本刀的口径因此是：默认档 errors=0 + `--sync` 与对照臂**同数**。

**能量（第 64 帧，绝对锚 `--start-frame 64`，同机位）**：

| 臂 | 配置 | 文件 sha256（前 16） | 全帧均值 luma | ddgi/sh9 |
|---|---|---|---|---|
| 出厂 sh9 | 默认 | `a7f66306a94ffb6e` | 82.9364 | — |
| ddgi（本刀前 = M1-B） | `gi_source="ddgi"` | `cbd39e2b7e2128fc` | 74.7569 | 0.9014 |
| ddgi（本刀后 = M1-C） | `gi_source="ddgi"` | `dc8dccd627609c09` | 74.7720 | **0.9016** |

**🔴 均值亮度比 0.9014 → 0.9016：直接光进了探针，但它没有把这一臂抬起来。**
任务书预期"上升"，实测只动了 0.0002。原因不是接线错，是**旧的近似恰好量级正确**：
M1-B 的命中辐亮度是 `baseColor = 1.0`（全场景纯白，债-169），而本刀算出来的
`direct + recursive` 在同一批命中点上是同一个量级（§9.5 的消融给出两侧的实际差）。
区域读数也支持这一点：

| 区域（线性域） | 本刀前 | 本刀后 | 变化 |
|---|---|---|---|
| `plaza_shadow` (980,210)-(1260,330) 朝上·阴影 | 0.031265 | 0.031265 | **逐位不变** |
| `canal_water` (120,400)-(400,540) 朝上 | 0.075107 | 0.075107 | 逐位不变 |
| `sunlit` (1040,440)-(1240,520) 朝上·日晒 | 0.263856 | 0.263856 | 逐位不变 |
| `wall` (512,192)-(576,256) **竖直** | 0.130935 | 0.133231 | **+1.75%** |

`sunlit / plaza_shadow` 线性比：本刀前 8.4393 → 本刀后 8.4394（**没有"明显更亮"**）。

**为什么变亮的不是朝上表面**（这条是本刀最有信息量的读数）：消费者查的是探针图集里
`octEncode(N)` 那一枚 texel，`N = 上` 查到的就是探针**上半球**的余弦加权均值——在室外那几乎
只有天空，命中项（地面/墙）落在掠射方向、余弦权重本来就小。所以「直接光进探针」在成片上
表现为**墙面**（查水平方向 texel，那里命中占大头）变亮 1~2.6 LSB，而不是地面变亮。
按 tile 扫两臂差（32×32，取每块 mean|Δ|）排下来是：
(544,224) 2.57 / (544,192) 2.53 / (864,320) 2.35 / (512,224) 1.80 …，前 20 名的**朝上占比
全在 0.02~0.11**（= 竖直面）。这不是判据失败，是「拿全帧均值和朝上表面去量一个主要作用于
竖直方向的项」这个量具选错了——量具的修正见 §9.5。

**静止稳定性（绝对帧 32..127 连拍 96 帧，`/tmp/opencode/m1c_m1c/curve_m1c.txt`）**：

| 判据 | M1-B 256 射线基线（§8.12） | 本刀 |
|---|---|---|
| 单帧 \|Δ\| > 0.2 LSB 次数 | 0 | **0** ✅ 没退化 |
| 尾段逐帧 \|Δ\| | ≤ 0.016（一处 0.110） | 0.110 / 0.013 / 0.016 / 0.014 / 0.014 / 0.006 / 0.007 / 0.000（同形态） |
| 最大单帧 \|Δ\| | — | 0.186 |
| 末帧 − 首帧 | —（96 帧窗口未报） | **+3.848**（仍在收敛热身段，与 §8.12「约 90 帧进入 ≤0.02」以及 192 帧窗口 3.958 同形） |

**读数落盘物**：`build/rgl/screenshots/m1c_{anchor_1..4,ddgi,ddgi_f64,0_ddgi_before}.png`、
消融片（`build/rgl/screenshots/` 下 `m1c_diag_*.png`、`m1c_diag5_*.png`）、曲线
`/tmp/opencode/m1c_m1c/curve_m1c.txt`、
能量表 `/tmp/opencode/m1c_energy_after.txt`、门开日志 `/tmp/opencode/m1c_final_smoke_ddgi.log`。
量具（临时，不入仓）：`/tmp/opencode/m1c_energy.py`（区域线性/字节域 + 比值）、
`/tmp/opencode/m1c_scan.py`（按 tile 扫响应并按法向分类）、`/tmp/opencode/m1c_heat.py`（差异热图）、
`/tmp/opencode/m1c_diag.py` 与 `/tmp/opencode/m1c_diag2.py`、`/tmp/opencode/m1c_diag3.py`、
`/tmp/opencode/m1c_diag4.py`（逐项消融，跑完自动 `just reflect && just build` 还原）、
`/tmp/opencode/m1c_movediff.py`（搬移无损对拍）、`/tmp/opencode/m1c_mutate.py`（变异自检，内置构建重试）。

### 9.5 「直接光确实进了探针」是怎么证的

成片几乎不动 ⟹ "看起来对"这一类，必须用消融而不是用比值证。四个变体只改最后写出的那一行
（`float4(direct + recursive, hitT)` → 逐项摘掉），同一机位同帧号出图：

| 变体 | 命中辐亮度 | `wall` 区域线性 | 相对「命中全黑」 |
|---|---|---|---|
| `no_both` | 0 | 0.128703 | 0 |
| 本刀前 | `baseColor` = 1.0 | 0.130935 | +0.002232 |
| `no_direct` | 只递归 | 0.129124 | +0.000421 |
| `no_recursive` | 只直接光 | 0.133107 | +0.004404 |
| `both`（交付） | 直接光 + 递归 | **0.133231** | +0.004528 |

两条独立证据：

1. **摘掉直接光，墙面掉 3.2%**（0.133231 → 0.129124）；摘掉递归只掉 0.09%。
   两项都活着（递归的贡献小是因为它自己就是被上一帧喂出来的量，与直接光在同一个反馈环里，
   不能按加法拆账——所以这里读"谁在场"，不读"各占几成"）。
2. **符号判据**：把太阳翻到地平线下方（`--set 'scene:light.direction={ 0.5, 0.75, -0.45 }'`，
   配置覆写、不改代码），`both − no_direct` 从 **+0.004107 塌到 +0.000041**（100 倍）。
   ⟹ 探针里的这笔能量**来自太阳**且吃 `max(0, N·L)` 的正确符号——
   写成 `abs(N·L)` 或把 `L = −direction` 的负号丢掉，这一条当场红。
   （同一次实验里 `both` 变体在还原后与未打补丁的构建**逐位相同** `a428f229f570a4e5`
   ⟹ 消融工装自身的 patch/restore 是无损的。）

**递归项的量级**用另一条读出来：把命中辐亮度整个换成 `ePrev`（不乘 100、不除 π），墙面
0.129986，对照「`L = 1.0`」的 0.130935 与「`L = 0`」的 0.128703 ⟹ `ePrev ≈ 0.57`，
即 `recursive = 0.9/π · 0.57 ≈ 0.16`，与 direct 同一量级。它不是 0。

### 9.6 单测（`tests/test_ddgi_volume.cppm`，+2 用例 / +290 断言）

新增三格判据，全部零设备：

- **`ddgiShadowRayTMaxDir`**：非对称盒的解析期望（`sqrt(216)`）+「≥ 最长边」+
  「盒内 256 对随机点（Lcg 写死种子 0x44474931）的距离 ≤ 它」+ 出厂网格的**跨域**不变式
  「> 2 × 场景世界半径 1.1626」（半径出处 = `configs/runtime.lua` 的债-168 那段，与本模块无依赖）。
- **`kAlbedoEnergyCap`**：`== 0.9` 之外另钉 `0 < cap < 1`（性质，见 §9.1）。
- **两枚偏置的相对量级**：`kShadowNormalBias > kShadowRayTMin` 且 `< kNormalBias`。
  🔴 踩过的坑记在这里：原本写的 `kShadowNormalBias >= 10.0f * kShadowRayTMin`（设计点恰是 10 倍）
  **在现值下是假的**——float 的 0.001 是 0.001000000047…，乘 10 得 0.01000000047 > 0.01f。
  恰好落在设计点上的等式断言会被舍入判红，而"改断言让它绿"人人做得到 ⟹ 只留两侧各有
  数量级余量的两条。

**变异自检**（`/tmp/opencode/m1c_mutate.py`，五条全红、每条还原后基线全绿）：
M27a 远界取分量 → 红；M27b 远界 ×0.01 → 红；M28 上限改 1.0 → 红；
M29 偏置退化成地板 → 红；M30 偏置大于采样偏置 → 红。
（M27b 一开始写成"换成 `length(d.spacing)`"，结果 `extent` 变未使用变量被 `-Werror` 拦下，
拿到的是编译失败而不是判据红——变异本体要保留变量使用，同 skill 的谓词变异那条纪律。）

### 9.7 本刀**没做**的（逐条，别读成已做）

1. **多体积 / relocation / classification / variability / 滚动体积**：一行没动。探针数据仍恒
   `(0,0,0,ACTIVE)`，trace 仍不读它的偏移（只在采样核心里读 state）。
2. **性能读数**：一条都没量。本刀把每条命中射线从「读一个 float3」换成「解法向 + 每灯一条
   阴影射线 + 一次 8 角三线性（64 次 `Load`）」，出厂档是 524288 线程/帧——**成本显著上升而
   我没有数**。M2 的前置仍是那句「先修量具再谈预算」（`just cpu` 对 compute pass 读 0.000 ms
   的仪器缺口，§6 表已记）。
3. **metallic / emissive 通道**：实例表与颜色表里没有，见 §9.1。
4. **阴影射线的 alpha-test**：不做（与探针射线一致），树叶挡光两侧都不挡。
5. **定向光远界的彻底解**：现在给的是体积体对角线，盒外命中点会不够长（§9.2 那条 ⚠）。
6. **命中法向取法的三处副本**：`rtgi_probe_grid.comp.slang`（读 UV）/ `rtgi_surface_probe`
   （读位置+法向）/ 本刀 trace。抽共享要做成纯搬移并逐位证明两处锚不变，是独立的一刀。
7. **`--sync` 的深度附件 hazard**：本刀未引入也未修（对照臂同数，见 §9.4）。
8. **收敛速度**：§6 表里"改太阳后每帧变化衰减到 <1 LSB 的帧数"仍未量（§8.7 那条债原样在）。
   本刀至少让"改太阳"这件事**第一次有了可观察的后果**——§9.5 的符号判据就是它的雏形，
   缺的只是回读量具。
