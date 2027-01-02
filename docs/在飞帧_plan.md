# 在飞帧资源与后续三批（I → 债-194 → D）

> **状态**：现行 · **I 批已落地（2026-11-23）**；债-194 的 confidence 半停在两个待裁决岔口
>（§3.2，需用户拍板）；D 批 prepass 本体已落地实测，门关/非动画/回读地板/刚性激励阳性锚四项全绿（§4.1.3）。
> 顺序由用户拍板：**先修跨帧在飞（I）→ 再做债-194 的 confidence 链 → 最后做 D 逐物体运动矢量**。
> 前一项不完成不进下一项：194 和 D 都读上一帧资源，I 没修就等于在竞态上盖楼。
> 相关：`docs/骨骼动画_plan.md` §6（C1/C2a/C2b 已落地）· 台账债-194 / 债-35 / 债-209。

## 0. 一句话

`kFramesInFlight=2` 但**多数“每帧都会改”的 GPU 资源只有一份**：第 N 帧写它时，第 N−1 帧可能还在读。
VVL 与 syncval 都看不到跨提交的竞争，所以它不会红，只会偶发错像素/不可复现。
I 批要选一个**能证明正确、成本可量**的形态；推荐先做 **GPU 单飞（CPU 仍可记录两帧）**，
把资源环化留作“实测成本不可接受”时的备选。

## 1. 现状（2026-11-23 读码）

帧模型 = `FrameSession`（`kdx/frame/renderer/frame_session.cppm`，`kFramesInFlight=2`）：

- `beginFrame()` 只等**当前帧槽**的 inFlight + present fence（= 第 N−2 帧），⟹ 第 N−1 帧可能仍在 GPU 上跑。
- 每帧命令缓冲、scene staging、TLAS 实例数组/scratch、动态 BLAS 位置 buffer 都按帧槽分块；
  这些已经安全。
- **单份、每帧被改、又会被上一帧读**的资源：

| 资源 | 写者（每帧） | 上一帧是否读 | 现有保护 |
|---|---|---|---|
| `SceneDataService::sceneDataBuffer` | `vkCmdCopyBuffer`（staging[frameSlot] → 单 buffer） | 是（所有 shader） | 无 |
| `RtAssembly` 主 TLAS | `recordTlasBuild`（同句柄 `mode=eBuild`） | 是（所有 ray query） | 无 |
| `Resources::diLightBuffer` | CPU mapped 直写（`updateDiLightBuffer`） | 是（DI initial/temporal/spatial/final） | 无 |
| previous TLAS 环（C2a，2 枚） | 每帧 clone 到 `previous[frameSlot]` | 是（C2b 读**另一枚**） | 2 枚环，仍不够：N+1 会覆写 N 正在读的那枚 |
| 动态 BLAS（C1） | 每帧 `mode=UPDATE` 当前帧槽 | 是（TLAS 引用） | 已按帧槽双缓冲 |
| cull sequence / staging、meshlet 流等 | 各自帧槽 | 是 | 已按帧槽分块 |

C2b 的具体现场：temporal 读 `previous[(frameIndex+1)&1]`（上一帧几何），
而 frame N+1 会 clone 进同一枚——`beginFrame` 只等 N+1 自己那个 slot（= N−1）的 fence，
第 N 帧可能还在读它。这不是理论问题，是 C2b 已落地的代码路径。

## 2. I 批：在飞帧形态

### 2.1 方案比较

| 方案 | 做法 | 正确性 | 代价 | 结论 |
|---|---|---|---|---|
| **I-A GPU 单飞（推荐）** | timeline semaphore：submit N 等 N−1 的完成值、再 signal N；CPU 仍可记录 N+1 | 所有单份设备资源天然安全 | 失去 GPU 帧间重叠；CPU/GPU 仍可 pipelining | 先做，实测 |
| I-B 全 fence 等 | `beginFrame` 等**两枚** inFlight fence（等于 CPU 也串行） | 安全 | CPU 也等 GPU，通常更贵 | 只做诊断基线 / timeline 不可用时兜底 |
| I-C 资源环化 | scene data / 主 TLAS / DI 灯各自按帧槽一份，保留 GPU 重叠 | 安全 | 描述符与管线条目要按帧选择；动核心渲染循环与 shader 绑定 | **只在 I-A 实测超阈值时启动**，先做 spike |
| I-D 只环热资源 | 只给场景数据/ TLAS 做环，其余单飞 | 部分 | 介于两者 | 视 I-A 读数再裁 |

**推荐 I-A 的理由**：它把问题从“每份资源各自记得环化”变成一条全局时序保证；
核心改动集中在 `FrameSession` 的 submit 与一条 host 写资源的改道，不碰 descriptor heap /
pipeline mapping / 每个 shader 的 TLAS 绑定。代价是 GPU 帧间不再重叠，但 CPU 仍能提前录，
且本项目的帧时间主要不在“两帧 GPU 重叠”上——先量再判，不要凭感觉。

### 2.2 I-A 的实现形状

1. **`FrameSession` 加 timeline semaphore**（`VkSemaphoreType::eTimeline`）：
   - `submit(frame N)`：`waitSemaphore(frame-1, stage=ALL_COMMANDS)` + `signalSemaphore(N)`；
   - `beginFrame` 的 fence 逻辑保留（slot 复用 / present 仍需）；timeline 只负责“上一帧 GPU 完成”；
   - 设备不支持 timeline（Vulkan 1.0/1.1 未开特性）→ `beginFrame` 等上一帧的同 slot **和** 上一帧
     的 fence（I-B），并 warn 一次；不静默退回重叠。
2. **host 直写的单份资源改道**：`diLightBuffer` 目前 CPU mapped 直写，GPU 可能还在读上一帧。
   改为**每帧槽 staging ring + 帧内 `vkCmdCopyBuffer`**（与 scene data 同形），这样写入落在
   第 N 帧的 GPU 时间线上、天然排在 N−1 之后。I0 要把所有 `getMappedData()` 单份 buffer 过一遍，
   列“归谁写、是否每帧写、上一帧是否读”；漏一个就等于没修。
3. **单份设备资源不再需要环化**：scene data buffer、主 TLAS、previous 环、动态 BLAS 都靠
   GPU 单飞保证“N 开始时 N−1 已完成”。C2b 的 `prevTlasSlot` 语义不变。
4. **门**：`renderer.gpu_frame_overlap`（名字待定，默认先保持 true = 现行为），
   A/B 用 false 量成本；若采纳单飞为默认，门保留为诊断回退。门关 = 逐位不变。
5. **验收**：
   - 正确性：静态场景（出厂 bistro、`di_point`）与 `anim_fox` 同帧锚逐字节/SSIM 不变；
     `--sync` 不新增；VVL errors=0；previous/TLAS 日志地址轮换正常。
   - 性能：三档场景 × {overlap=true/false}，取 `just cpu`（p50）+ GPU timestamps / 帧时间 p95；
     阈值先写死：**p95 回归 ≤3% = 采纳单飞；3–10% = 用户裁决；>10% = 转 I-C**。
   - 确定性：同帧两次独立进程 PNG 逐字节相同。
6. **回滚**：门关 = 今天的 2 帧重叠；不改任何资源布局。

### 2.3 I-C 的启动条件与形状（先不实现）

只有 I-A 实测 >10% 才启动。届时要解决的核心不是“分配两份”，而是**描述符怎么按帧选**：

- scene data 被所有管线读，pipeline mapping 在创建期固定；每帧改同一个 heap 槽会在上一帧仍在读时
  写描述符（同一条跨提交竞争），所以需要**每帧槽独立的描述符槽 + 某种按帧选择**：
  候选 = 每帧独立的管线条目（条目数 ×2，代价要量）、或 `BindHeapInfoEXT` 的堆基址偏移
  （要确认映射偏移是相对还是绝对——先读 `docs/DESCRIPTOR_HEAP_SPEC.md` 与 `shader.cppm`，别猜）。
- TLAS 消费者（rtgi_trace / DI initial/final / probe / bake）各自按帧槽取 AS 描述符，同样要选。
- 这是一个**独立 spike**，不跟 I-A 混在一批；没有 I-A 的读数不启动。

## 3. 债-194 的剩余：confidence 梯度链

C1/C2a/C2b 已把 previous TLAS 和 ray-traced 模式落地（默认关，读数在骨骼动画计划 §6）。
剩余 = **confidence 梯度链**：标准实现在上一帧 BVH 上重着色上一帧样本，给每个样本一个置信度，
用于 temporal/spatial 的样本筛选/加权。它和 C2b 共用 previous TLAS，但语义是另一套（不是一条
可见性射线）。

计划：

1. **抄作业契约**：按 skill `kdx-copy-homework` 读标准实现的 confidence 文档/源码，写清
   “confidence 是什么、用哪些梯度、在哪些 pass 消费、默认档是什么”；许可证与净室边界先过。
   🔴 **用户 2026-11-23 拍板的边界**：上游实现副本还在本机（`~/program/RTXDI`），
   **只准看接口与规范**（头文件、公开 API、随附文档、论文），**实现由 worker 自行推导**；
   主 agent 同样只读接口，不把上游实现代码、常量表或函数体搬进仓。
2. **可选模式**：新键（暂名 `rtgi.di_confidence`，默认 false），默认档 Basic/Pairwise 逐位不变。
3. **依赖**：必须排在 I 之后（previous ring 的跨帧安全由 I 保证）；consumer 场景用
   `di_point` 或更简单的 `proc_ground` + 点光，不拉 bistro 复杂室内。
4. **验收**：默认 off 逐字节不变；on 无 NaN、VVL 0；用 GT/参考读数比较方差/偏差；没有 GT
   就只报“消费与方向”，不写“画质更好”。

### 3.1 参考实现的许可证边界（2026-11-23，开工前记录）

- 参考副本：`~/program/RTXDI` @ `a6efab9`（「3.1 Update」）。
- 许可证：根 `LICENSE.txt` = **NVIDIA RTX SDKs LICENSE**（专有 / source-available）；示例源码
  文件头 SPDX = `LicenseRef-NvidiaProprietary`（明写 without an express license agreement 禁止
  use / reproduction / distribution）。**按 skill `kdx-copy-homework` 的「专有」档处理。**
- **可读**（事实层）：`Doc/Confidence.md`（算法级描述：梯度定义、两相执行、空间/时域滤波的
  目的与形态）、A-SVGF 原论文（公开文献）、公开头文件里的参数**语义**。
- **不读/不抄**（表达层）：`Samples/.../Shaders/DenoisingPasses/*.hlsl` 的实现体、任何 `.cpp`、
  注释文本、文件/函数分解、结构体与位布局、它自己的调参默认值。
- 本仓的实现 = 按文档 + 论文自行推导，参数自定并在文档里标注「本仓自定」；仓内代码/注释
  不出现厂商名与它的文件名（收尾用 grep 自检）。

### 3.2 现状测绘后的两个拦路裁决（2026-11-23，**必须用户拍板才能开工**）

对照本仓现有链路（测绘结论见下），计划里「接一条 confidence 链」这句话掩盖了两个岔口：

**Q1：重着色的是哪条流？**
标准文档的前提是「时域重采样 pass 把**它用的那条样本的上一帧屏幕坐标**存下来」。本仓
**没有任何一条 pass 落盘过这个坐标**：GI 的 reservoir 存世界坐标 `hit.point`，DI 的 reservoir
存 `lightIndex + uvPacked`，两处都没有屏幕坐标；当年 DI 那条 `spatialDistance` 累计已随
可见性复用一起删除。于是有两种读法，代价差一个量级：

- **(a) 读上一帧的历史 reservoir**（现成：`rtgi_di_hist_res*` / `restir_hist*`）：「上一帧那
  一格选了谁」就是上一帧的样本。不需要新历史图，但**上一帧的灯数据没有历史**——`diLightBuffer`
  是单份、每帧覆盖，动了灯就没法在上一帧位置上重着色（本批刚把它改成帧内拷贝，同理没有旧值）。
- **(b) 重着色「本帧刚选中的那条样本」在上一帧几何上的表现**：需要样本身份（有，世界坐标）+
  上一帧材质。上一帧材质只有 GI 的 `restir_surface_hist2`（半分辨率、门 `rtgi.restir`）；
  DI 的 `rtgi_di_surf_hist*`（全分辨率、门 `rtgi.di`）**不带材质**。

**Q2：置信度接到哪个消费者？**
今天 confidence 唯一被用到的地方是 `rtgi_denoise_temporal` 的**慢历史帽**（`slowCap = slowHistory +
confidenceExtra·conf`），而且它被 **2026-11-18 的七臂矩阵裁决为「出厂别开」**：该机位下 conf
几乎恒 1、没有区分度（噪声只降 1.1–1.7%，`dcr_rms` 掉 3.5/5.2/7.3%，与「全局 slow_history=20」
逐项相等）。另外 `rtgi_denoise_shape.slang` 里明写两条**「不许重做」**的否决记录（2026-11-12
空间梯度、2026-11-14 时域梯度 A2）。所以：

- **(A) 接到现有 `slowCap`**：要说明「A-SVGF 的重着色梯度 ≠ 被否决的那两版」，并在**有光照
  变化**的场景重测区分度（当年那组读数的机位是静态的，conf 恒 1 是预期的）。
- **(B) 接到 DI 的 temporal/spatial 样本加权**（计划原文的读法）：这是一条**新消费者**，
  要改的归一化与源树锚点所在的区域重叠，且需要 Q1 的样本身份 —— 规模远大于「加两个 pass」。
- **(C) 另开消费者**（例如只用于 history 失效判定，不动 alpha/帽）：最便宜，但要先证明
  「失效判定」在当前画面上有可测收益。

**成本对比（按现有机制外推）**：1/3 分辨率过不去（`kRtgiSignalDownscale` 的 `static_assert`
只允许 1/2/4），梯度 pass 只能用 1/2 分辨率；空间滤波可复用 à-trous 的 step 机制；时域滤波
要新建一张短历史图。**新增两张半分辨率图 + 三个 pass + 一套调参**，属于一个新批次而不是「补齐」。

**主 agent 的建议**：先做 (A) 的**区分度实验**——不改渲染，只在现有 `conf` 通道上搭一个
「开/关灯 + 移动点光」的激励场景，量 `conf` 的直方图是否真的恒 1。若恒 1（说明消费者本身没
容量），直接转 (C)；若有区分度，再投 (A) 的两个 pass。**这件事必须先有人拍板，否则写出来的
pass 可能一个消费者都没有。**（本轮到此停下，不猜。）

### 3.3 激励场景与区分度实验（2026-11-23 用户提议：小灯光转圈圈）

不管最后选 (A)/(B)/(C) 哪条读法，第一步都是**先有激励、再谈实现**：没有逐帧变化的光照，
测量置信度是否"有活干"就无从谈起。做法分两层：

**① 激励**：场景档的点光加一个「按帧号绕圈」的可选参数（`orbit = { center, radius,
degrees_per_frame }`，帧号驱动 ⟹ 同一帧号同一位置，可做逐位锚）。场景 = `proc_ground` +
两个 `proc_box` + 一盏绕圈点光，机位静止。

**② 区分度**：同一个场景两档转速——`light_orbit`（6°/帧）对 `light_orbit_static`（≈0，
同几何同机位）。每档两臂：

- A 臂 = 出厂降噪（`slow_history=12` / `fast_history=6`，历史会累积）；
- B 臂 = `slow_history=1, fast_history=1`（历史只剩本帧 ⟹ 没有可累积的旧光照）。

同一帧号（`--start-frame` 钉死）各截一张，用 `imgqa diffstruct`（A 对 B）量差分像素占比与
`|Δ|` 分位数；两档转速之差 = **移动光照本身带来的历史残留**，而 static 档那组是地板
（纯噪声 + 历史深度的差别）。

判读规则（先写死）：**转速档的差分显著高于 static 档、且差值集中在光走过的区域** ⟹ 历史
确实把旧光照带进了当前帧，置信度链有活干，可以按 §3.2 选读法开工；两档差异在噪声带内 ⟹
当前这张图**没有**值得用一条新链去修的问题，直接转 (C) 或搁置。

⚠ 这一层只回答「有没有活干」，**不回答「画质更好」**（没有 GT）。也**不**拿 A 臂与 B 臂的
绝对差当判据——B 臂噪声更大，差值里必然混着噪声，所以必须有 static 档同一套作为地板。

#### 3.3.1 第一轮读数（2026-11-23；**已被 §3.3.2–§3.3.4 取代，保留作过程记录**）

最初用匀速绕圈做激励、用「同帧 orbit↔static 差分」当判据，得到过两组互相矛盾的结论
（「掉 3.6%」→「是测量错误」）。真正的答案在下面 §3.3.2–§3.3.4：**引擎帧号与光照帧号钟
逐帧相等**（所以第 120 帧确实是重合帧），但**单帧差分有 33% 的噪声地板**（§3.3.3），
于是「位置对齐了没有」这件事从差分上看不出来，我从一次 p95 扫描里推错了结论。
可用的读数是 p95（§3.3.4）：移动灯稳态下亮区尾部掉约 3.1%，两个相位都一样。

这一节保留的唯一价值：它记录了两个判断错误和纠正它们用的控制组，避免下一个人重走。

### 3.3.2 标定：引擎帧号 == 光照帧号钟（2026-11-23）

新增一条诊断输出（`diagnostics.frame_stats > 0` 时每 60 帧一行）：

```
frame clock: engine frame 60 / light clock 60
frame clock: engine frame 120 / light clock 120
```

⟹ 两者**逐帧相等**，截图锚点 `--start-frame N` 对应的就是光照帧号钟 N。这条标定是必须的：
本轮之前两次错误读数（"3.6% 是稳态损失" → "3.6% 是测量错误"）都是因为没确认这件事。

### 3.3.3 控制组：单帧差分在这条链上不可用

同一个**不动**的灯，只换帧号（90 对 120）—— 场景、机位、灯位全同，只有 DI 的逐帧采样序列
不同：

| 对照 | 差分像素 | p50 abs(Δ) |
|---|---|---|
| 静止灯 @90 vs 静止灯 @120 | **32.83%** | 0.0041 |

⟹ 在这条 DI 链上，**30–50% 的逐像素差分是正常噪声**（DI 从不收敛到零方差）。所以：
单帧 A/B 差分**不能**当判据；本实验只用**全图亮度分位数**（p50/p95，对整幅像素取分位，
逐帧稳定）。

### 3.3.4 验收读数（非匀速摆动 + 标定后的静止参照）

激励 = `light_swing.lua`（θ = φ + 0.9·sinφ ⟹ 角速度 0.1×..1.9×）。两个相位都取在
`sinφ = 0` 的位置，所以**灯位只由 φ 决定**、与速度无关：

- **快相位**：φ = 2πk（engine 帧 120），灯位 = 0°，对照 = `light_orbit_static.lua`；
- **慢相位**：φ = π(2k+1)（engine 帧 90），灯位 = 180°，对照 = `light_orbit_static_180.lua`。

| 档（灯位相同、只有历史速度不同） | p50 | p95 |
|---|---|---|
| 静止灯 @120（0° 参照） | 176.5 | **192.6** |
| 静止灯 @90（180° 参照） | 176.5 | **192.6** |
| 摆动灯 @120（快相位，1.9×） | 176.3 | **186.6** |
| 摆动灯 @90（慢相位，0.1×） | 178.4 | **186.7** |

读数：

1. **两个静止参照的 p95 完全相同（192.6），且跨帧号稳定** ⟹ p95 是这条链上可用的统计量。
2. **移动灯在两个相位都掉约 6 LSB（3.1%）**：快 186.6、慢 186.7。慢相位已经只有 0.6°/帧，
   差距没有变小 ⟹ 这不是"越快越糟"，而是**只要灯动过、DI 时域复用的历史就不再是同一盏灯
   位置的历史**，稳态下就少这一截能量（亮区尾部分布变窄）。
3. 机制对得上：`diLightIdentityHash` 刻意只 hash 颜色/范围/类型、**不含位置**，而
   `historyValid` 吃这个 hash ⟹ 灯移动不会让历史作废。跳变实验（下文，已降级为诊断）给出
   了时间尺度：旧灯的历史要 180 帧以上才衰减到 2%。

⟹ **验收标准（可直接进 A/B）**：静止档 p95 保持 192.6 不动；摆动灯的两个相位
（engine 90 / 120）p95 从 186.6–186.7 升到接近 192.6（缺口 6 LSB / 3.1%）。判据用 p95，
不用逐像素差分（噪声地板 33%，见 §3.3.3）。

### 3.3.5 跳变实验（诊断工具，不作验收）

`light_step.lua`（帧号钟 120 时瞬移 90°）+ `light_step_ref.lua`（灯一开始就在新位置）。
用户指出瞬移不是常见效果、不适合验收，故降级为诊断。读数（step 档 vs ref 档的差分像素）：

| 帧（相对跳变） | 开 DI | 关 DI |
|---|---|---|
| 跳变前 | 53.1% | 53.2% |
| +2 | 23.0% | **0.00%（逐字节相同）** |
| +10 | 11.9% | 0.00% |
| +42 | 5.9% | 0.00% |
| +182 | 1.95% | — |

关 DI 那一列是这条实验的阳性锚（两场景除灯换位置外完全一致，直接光没有历史）。开 DI 时旧灯
的影子要 180 帧以上才衰减到 2%，而名义时域窗长只有 `maxHistoryLength = 20`。

### 3.3.5b 和「confidence 梯度链」是什么关系（2026-11-23 用户问）

**同一个意图，不是同一套机制。** 两者都问「历史还能不能信」，但：

- 标准那条 confidence 链的前提是**不知道光照变了什么**，所以只能拿「同一条灯样本在上一帧
  几何上重新着色」反推梯度——这也是它硬性要上一帧 BVH 的原因。
- 我们这里**灯的状态是 CPU 精确知道的**（每帧位置/颜色/范围 + 确定的帧号钟）。判「灯动了
  没有」直接比较两帧灯状态就够，精确、免费、零 GPU 成本，不需要射线重着色。
- 消费者也不同：标准 confidence 喂**降噪器**的历史重置；我们测到的缺口在 **DI reservoir**
  自己的 `historyValid` 那条路上，不吃降噪器的 confidence 通道。
- 激励性质也不同：梯度是给**事件**用的（开关/跳变）；而实测在**慢相位 0.1×** 时缺口一样
  大 ⟹ 问题是「灯动过之后历史一直不对」，不是「这一帧变化太猛」，梯度表达不了这个形态。

⟹ 记成两件事：

- **194 剩余 = confidence 梯度链**：仍没开工。依赖（previous TLAS）已有，消费者是 GI 降噪尾；
  但**我们的 GI 信号不吃点光**，所以它连激励都还没有。要动它，前提是点光先进入 GI。
- **新的一项 = DI 时域不复位灯位变化**：验收 = §3.3.4 的 p95 表（186.6 → 192.6，静止档不动）。
  修法用自己的精确灯状态，不搬标准那套梯度链。

### 3.3.6 第一版修法：灯位位移参与历史有效性（2026-11-23）

`Resources` 在 `updateDiLightBuffer` 里逐槽比较灯位置，任何一个位移超过 1 mm 就把
`diLightsMoved` 置位；`RtgiDiTemporal` 的 `historyValid` 从
`histSameImage && !lightsChanged` 改成再加一条 `&& !lightsMoved`。

**为什么和身份 hash 分开**：那个 hash 的语义是「索引还指着同一盏灯吗」（本仓没有灯索引翻译
表，只能丢一帧历史），而这条的语义是「同一盏灯换了位置」。两者混在一起会让"只是挪了一下"
和"灯集合换人了"共用一条日志与一个阈值，调一个就动另一个。

读数（与 §3.3.4 同一张表）：

| 档 | p95 修前 | p95 修后 | 静止参照 |
|---|---|---|---|
| 摆动灯 @120（快相位 1.9×） | 186.6 | **192.6** | 192.6 |
| 摆动灯 @90（慢相位 0.1×） | 186.7 | **187.8** | 192.6 |
| 静止灯 @120 | 192.6 | 192.6 | — |
| 出厂锚（`--start-frame 64`） | `649ede97…` | `649ede97…` | — |

- **快相位缺口完全补上**（+6.0 LSB），静止档与出厂锚逐位不变。
- **慢相位只补回 1.1 LSB（187.8）**：0.1× 已经是 1.7 cm/帧，超过 1 mm 阈值 ⟹ 也是每帧重置、
  DI 没有时域复用了。剩下的 4.8 LSB 更可能是「单帧估计 vs 收敛估计」的分位数差（无历史的
  估计更噪），不是灯位偏置——但**这一条没拆开**，需要「同灯位、单帧估计」的对照臂。
- 噪声不是代价：快相位的 PNG 从 745 KB 降到 697 KB（重置后反而更干净——旧历史同时带来
  偏置与方差）。

⟹ 已知边界：这一版是**整段作废**，任何超过 1 mm/帧的移动都会让 DI 失去时域复用。移动灯
因此变噪（本激励下没量到变差）。

#### 3.3.6b 为什么"按位移加权衰减"这一版不管用（同日实测，已回退）

先把想法试成了「把 `maxHistoryLength` 按位移缩下来」——灯几乎不动照旧、扫得快只剩两帧。
读数：

| 档 | p95（整段作废版） | p95（把窗长按位移缩到 ~3 帧） |
|---|---|---|
| 摆动灯 @120 快 | 192.6 | **186.6**（回到未修的原值） |
| 摆动灯 @90 慢 | 187.8 | 187.7 |

两档几乎逐位复现"未修"的数。原因不在阈值：`historyLimit = maxHistoryLength · cur.M`，而
`cur.M` 是**候选数**（含空槽，量级 16）⟹ 把"帧数"从 20 缩到 3 得到的上限仍远大于 reservoir
实际累积的 `M`，等于没缩。

**更有价值的是它顺带证明的事**：只要**还有**一点旧灯位的样本，亮区尾部就掉回 6 LSB。
⟹ 缺口不是「历史太长」，而是「混用了在别的 target 下选出的样本」——这是 RIS 权重本身的问题，
不是靠缩短窗口能调的。所以中间档不存在：要么不复用（本版），要么把历史样本的权重改对
（重新按当前 target 归一化整段历史，而不是只修被选中的那一条）。

⟹ 真正的下一版 = **给历史一个按灯位移算的置信权重**（新 push 字段，乘进 `prevM`），
逐像素连续衰减，而不是整段作废或缩窗长。这与 194 提到的 confidence 在**意图**上一致
（§3.3.5b），但算它不需要重着色梯度：灯的状态是精确已知的。

#### 3.3.6c 置信权重版（2026-11-23，已落地）

`RtgiDiTemporalPush` 末尾加 `float historyWeight`（32B，`just reflect` 生成），shader 在
M 钳制之后、合并之前 `hist.M *= clamp(historyWeight, 0, 1)`；C++ 侧按
`weight = clamp(1 − 最大灯位位移 / 0.20 m, 0, 1)` 每帧算。缩放**合并前**的 M ⟹ 选择概率与
`piSum` 的历史项同时按比例缩，归一化保持自洽。

读数（同一张表；0.20 m 参考距离下：快相位位移 0.167 m ⟹ 权重 0.17，慢相位 0.017 m ⟹ 0.92）：

| 档 | 整段作废版 | **权重版** | 权重强制 0（单帧估计） |
|---|---|---|---|
| 摆动灯 @120（0°，快） | 192.6 | **192.6** | 192.6 |
| 摆动灯 @90（180°，慢） | 187.8 | **187.6** | **187.8** |
| 静止灯 @120 | 192.6 | 192.6 | — |
| 出厂锚 `--start-frame 64` | `649ede97…` | `649ede97…` | — |

🔴 **慢相位那 4.8 LSB 不是残留偏置，是分位数指标本身的地板**：把权重强制成 0（等于完全不用
历史、单帧估计）p95 仍是 187.8 ⟹ 在 180° 这个灯位上，"单帧估计 vs 收敛估计"的 p95 差就是
4.8 LSB（噪声分布不同造成的分位差）。所以：
- 快相位（0°）的验收线 = 192.6，**已达标**；
- 慢相位（180°）的验收线应改成 **187.8**（单帧地板），当前 187.6 已在线上；
- 真正的"能量"判据需要换一个方差无关的量（区域均值），p95 只能当"尾部塌没塌"的代理。

⟹ 这一版保留：语义正确（连续衰减、灯越快越不信历史）、静止档与出厂锚逐位不变、移动灯不再
被一刀切成无复用。

#### 3.3.6d 方差无关的量具（`imgqa meandiff`）与重测

新增 `imgqa meandiff --a A.png --b B.png [--core 0.05] [--out heat.png]`：全图平均线性亮度
+ 亮区平均（亮区 = B 的最亮 core 分位），Δ = A − B，只出数不判决；`--out` 写 A−B 热图
（按最大差归一化、居中 128）供目检。自比读数恒 0.0000（阳性锚）。

重测（快相位 0°；**修前**用 fix 之前那次运行的出图）：

| 档 | 全图平均 Δ | 亮区平均 Δ（最亮 5%） |
|---|---|---|
| 修前：摆动 @120 vs 静止 @120 | **−2.87%** | **−5.89%** |
| 修后：同上一对 | **+0.03%** | **−0.02%** |
| 修后：摆动 @90（180°）vs 静止 180° @90 | −1.48% | **−14.15%** |

- 🔴 **"能量损失"是真的，而且权重版把它补掉了**：修前亮区 −5.89%，修后 −0.02%。此前用 p95
  判成"部分是方差"是因为拿错了参照（180° 那组比的是 0° 的静止图）。
- 🔴 **慢相位那 −14% 是我造错了参照场景，不是残留**：`lightOrbitPosition` 算的是
  `center + radius·(cos,sin)`，**不看 `position` 字段**（它只当缺 center 时的默认值）；而
  `light_orbit_static_180.lua` 照抄了 0° 对照组的 `center=(0,1.2,0)/radius=1.6` ⟹ 灯其实落在
  **+1.6（0°）**，于是"180° 慢相位"比的仍是两个不同灯位。改成 `center=(-1.6,1.2,0)` +
  半径极小后重测：慢相位 全图 **−0.01%** / 亮区 **−0.12%**。
  ⟹ 两个相位都补平了（快 −0.02% / 慢 −0.12%），`kDiLightMotionRange = 0.20 m` 暂不改。
  这条错误同时说明：**参照场景的位置必须由 center/radius 表达，`position` 字段在 orbit 在场时无效**。
- 已知边界：`--core` 取的是"最亮 5%"，它本身对光位很敏感；跨场景比较前先确认两边灯位一致
  （这一轮就是靠 §3.3.2 的标定才没再比错）。

#### 3.3.6e 用户目检抓出的真 bug：**DI 射线起点没搬进 TLAS 空间**（2026-11-23）

**症状**（用户窗口模式）：相机一移动，地面上浮出一块**大菱形淡影**（盒子的点光阴影整体
平移了几米），静止不动时看不出来。

**复现**（窗口模式，`KDX_CONFIG_DIR` 指向 `scene_profile="light_swing"` 的副本）：
启动后用 RPC `POST /camera` 把相机从配置机位逐步移到用户机位；对照 = 同一机位**冷启动**。
判据 = 第 N 帧（60 的倍数 ⟹ 灯位同相）两张图应当一致。

**根因**（读码 + 像素证据）：`worldFromDepth` 给的是**渲染相对空间**的点，而 `g_tlas` 的实例
矩阵住在 `rtOrigin`（启动机位）空间。全仓只有 `contact_shadow_rt` / `point_shadow` /
`探针追踪 pass` 三处加了 `rtgiGridShift`；DI 的四处**样本有效性 / final visibility / 邻居 / 上一帧面**
射线都是 `rd.Origin = P`（少了 `rtgiGridShift`）。静止机位下 `rtgiGridShift` 只有几厘米（原点吸附
粒度），所以一切读数看起来都对；相机离开启动机位 X 米，射线起点就偏 X 米。

**修法**：`scene.slang` 新增唯一换算函数 `sceneToRtSpace(p) = p + readRtgiParams().rtgiGridShift.xyz`
（方向量平移不变，**只搬起点**）；`rtgi_di_initial/final/spatial/temporal` 的 `rd.Origin` 全部
过它；四条管线的绑定表补 `{"rtgiParams", sceneData.rtgiSlot()}`（声明了不映射 = 启动期
VUID 当场炸，所以 shader 与 C++ 必须同改）。

**读数**（窗口模式，`di=true`，第 60 倍数帧，`imgqa meandiff` 亮区 = 最亮 5%）：

| 档 | 全图平均 Δ | 亮区平均 Δ |
|---|---|---|
| 修前：会话内移机位 vs 冷启动同机位 | +0.54% | **−1.41%** |
| 修后：同一对 | +0.60% | **−0.10%** |
| 修后 DI 三相位表（快 0° / 慢 180°） | +0.03% / −0.01% | −0.02% / −0.13% |
| 出厂锚 `--start-frame 64` | `649ede97…` | **逐位不变**（DI 出厂关 ⟹ 这条链不在图里） |

目检：菱形淡影消失（修后图与冷启动图肉眼一致）。

### 3.3.6f 债-210 收尾：同一根因的**剩余消费者已扫**（2026-11-23）

**范围与约定**：`rtao.frag`（AO 起点 = `sceneToRtSpace(P) + N·lift`）、`rtgi_trace.comp` /
`rtgi_skynee.comp`（起点过 `sceneToRtSpace(P)`）、ReSTIR 四条 pass + `restir_gi.slang`。
ReSTIR 的**空间约定**写进 `restir_gi.slang` 文件头并逐站点对账：射线几何与 reservoir 样本
位置住 RT 空间（TLAS 命中点天然在此，天空假点 = `P_rt + dir·tMax`）；primary 接收面
（surface0/1/2）保持渲染空间（`sceneViewDepth` / `prevViewProj` 重投影要它）；纯函数在取样本
时把接收面过 `sceneToRtSpace` 再相减——`restirGiSampleRay` / `SampleDir` / `Jacobian` /
`TargetPdf` / `Final*` 的 receiverPos 全部吃 RT 点。这样修的不只是 `rd.Origin`：样本可见性、
天空方向、Jacobian 测度比、final MIS 的 BRDF 与 `hitDist = |sample − P_rt|` 同时回到一个空间。
七枚 SPV（rtao + trace + skynee + restir 四条 + init）都新增 binding 35，C++ 绑定表逐条补
`{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}}`（rtao 本来就由 `fillSceneRegionSlots` 恒带）。

**读数**（全部 headless，bistro 出厂场景，`ao.mode=rtao` / `ao.strength=0.5` 经启动日志确证；
`rtgi.di=false` 隔离 DI；第 1800 帧钉帧；相机从配置机位 (110,75,105) 分 30 步平移 +3m 到
(113,75,105)，对照臂以该机位冷启动。`imgqa meandiff` 亮区 = B 的最亮 5%；控制组两次冷启动
逐位相同）：

| 档 | 全图平均 Δ | 亮区平均 Δ | diffstruct 差分像素 | \|Δ\| p90 |
|---|---|---|---|---|
| 修前：会话内移机位 vs 冷启动 | **+5.00%** | −0.01% | 228542（24.80%） | 0.122 |
| 修后：同一对 | **−0.00%** | 0.00% | 300（0.03%） | 0.0024 |
| 控制 ①：两次冷启动同机位（修前 / 修后） | 0.00% / 0.00% | 0.00% / 0.00% | 0 / 0 | — |
| 控制 ②：同会话同机位隔 600 帧（修前 / 修后） | −0.00% / −0.00% | 0.00% / 0.00% | — | — |

修后核心臂的 300 个差分像素就是「会话内移动 + 冷启动」残余的 TAA 历史差，与噪声地板同量级；
修前的 24.8% 全幅差是 AO 随相机滑走的直接证据。采集脚本 `/tmp/opencode/ps_bistro_headless.py`
（单进程串行、每臂后 `pkill -x kdx` 并确认 0），原始读数 `/tmp/opencode/pre_readings.txt` /
`post_readings.txt`，启动日志 `/tmp/opencode/ps_bh_{pre,post}_*.log`。

**出厂锚没有换代——上一版文档在这里的猜测被实测推翻**：`--start-frame 64` 的
sha256 前 16 位修前/修后同为 `649ede97e5f6d2f7`。原因是出厂 bistro 的启动日志
「TLAS/光栅对账」明写渲染原点 == RT 原点 == (110,75,105)，`rtgiGridShift` 恰为 0，
`p + 0` 逐位等于 `p`；所以这七枚 SPV 的改动在出厂图上构造性地是 no-op，
不需要换锚、也不需要 `just regress ab` 的 SSIM 换代证据。

**判过但决定不改**（启动期烘焙类）：`rt_gt_*.trace.slang`、`rt_gt_sky.trace.slang`、
`rtgi_probe*.comp.slang`、`rtgi_surface_probe.comp.slang`、探针 GI 重定位.comp.slang 的
起点来自 CPU 传的记录（`r.origin*` / `p`）或 `centerRt`，C++ 装配层已用 `toRelative(·, rtOrigin)`
搬进 RT 空间，不再过 `sceneToRtSpace`（否则会重复平移）；已删除的探针追踪着色器 / 接触阴影 rt 档 /
`point_shadow` 上一轮已经改对，保持原样。

⚠ `light_swing_repro.lua` 是这条复现用的**固定机位版**（相机 = 用户抓 bug 时那台），
不是新激励场景；验收仍用 `light_swing` / `light_orbit_static*`。

### 3.3.6g 跳点帧可见亮边：时域 GI/NRD 消费点漏乘 `readTaaMotion()`（2026-11-23）

**症状**（用户目检 + pair2 对拍）：`light_swing` 场景里，A 臂从远处匀速走到 P_MID（第 280 帧），
B 臂全程静止在 P_MID；两臂钉同一绝对帧、同一机位、同一灯位，A 臂裁图里盒底与地面交界处
浮出一条**纯白亮带**，B 臂没有。裁图 `x[0,360) y[500,780)` 3× 放大后 p90 = **0.873**。

**根因**：`taa.frag.slang:520` / `velocity.frag.slang:73` 在把本帧世界点喂给
`readTaaPrevViewProj()` **之前**先乘了 `readTaaMotion()`（= 渲染原点跳变 ΔO + 场景自旋的复合，
生产式 = `coordinate_rebase.cppm::motionWithOriginShift`）。prevViewProj 映射的是**上一帧
渲染空间**，而本帧点住在**本帧渲染空间**，两者差一个 ΔO；跳点帧天生错这一步。时域 GI / NRD
的四处重投影消费点漏了它，直接拿本帧渲染空间的 P 喂上一帧矩阵。可见亮边的直接来源 =
`rtgi_denoise_pack.comp.slang` 的 `prevViewZExpected`（mvZ 的预测量）——它错一个 ΔO 后把 NRD 的
深度置信度判据带偏，亮带沿边缘长出来。

**修法（四处，形状逐字对齐先例）**：`mulM(readTaaMotion(), float4(P, 1.0))` 先投到上一帧渲染
空间，再 `mulM(readTaaPrevViewProj(), …)`；各处原有的天空 / 无效早退与阈值一律保留，不对天空
乘 motion。
1. `kdx/shaders/rtgi_denoise_pack.comp.slang:268-274` —— `prevViewZExpected`（可见亮边的直接来源），
   `valid ? … : 0.0` 早退保留；顺手改掉错误注释（旧文说"逐字同 velocity.frag 那一族消费点"，
   但 velocity **是乘了 motion 的**，那句话正是漏乘的来源），并同步文件头 P3 段那句同样漏写
   motion 的描述。
2. `kdx/shaders/restir_temporal.comp.slang:233-236` —— 一阶 / 二阶矩重投影；天空在
   `d >= kFarDepth` 早退里已挡，不再重复判。
3. `kdx/shaders/rtgi_di_temporal.comp.slang:335-340` —— 单像素重投影 `prevPos`；天空在
   `temporalResample` 入口的 `d >= kFarDepth` 早退已挡。`sceneToRtSpace(prevP)` 那枚 DEBT 注释
   （:218-220）**保留不动**：prevP 是上一帧表面历史点，与本刀修的当前帧重投影输入无关，它的
   小量仍要用上一帧原点才消得掉。
4. `kdx/shaders/restir_temporal.comp.slang:378-384` —— `reprojectToHalf(cur0.pos)`；cur0.pos 是
   **本帧渲染空间**接收面点（:637 / :721 两处注释与调用点确认），不是上一帧空间，故必须补；
   天空 / 无效由调用方 `cur0.valid` 早退挡掉。

另改 `tests/test_restir_gi.cppm:5311-5318` 的源树锚点：旧锚写死
`mulM(readTaaPrevViewProj(), float4(P, 1.0)).w`（正是漏乘形态），改成新形状并加一条
`readTaaMotion()` 恰一处的计数锚（断言总数 535594 → **535595**）。

**读数**（全部 headless，`light_swing`、frame 280、A 走到 P_MID / B 全程静止 P_MID；
裁图 `x[0,360) y[500,780)` 3× NEAREST；`imgqa meandiff` / `imgqa diffstruct` 同一口径）：

| 档 | meandiff 全图平均 Δ | 差分像素占比 | \|Δ\| p90 |
|---|---|---|---|
| 修前 base（A 运动 vs B 静止） | +156.83%（0.2840 vs 0.1106） | 98.67%（895149） | **0.873** |
| 修后 base（同一对） | +5.18%（0.1163 vs 0.1106） | 91.80%（832851） | **0.016** |
| 参照：上一轮 denoise_off（本刀未动） | +18.84% | 98.05% | 0.044 |

修后 p90 落到 denoise_off 地板以下，白亮带在裁图里消失；残余 5.18% 是同帧同机位下的 TAA 历史 /
灯相位噪声，量级不高于 denoise_off。原始读数与裁图路径：
`/tmp/opencode/halo_fix_{BEFORE,AFTER}.txt`；
`build/kdx/screenshots/HALO_{BEFORE,AFTER}_crop_base_{move,still}.png`（全分辨率
`HALO_{BEFORE,AFTER}_full_base_{move,still}.png`）。采集脚本在 /tmp/opencode 目录，文件名是
halo_pair2.py 与 halo_crop_pair2.py（ports 8822/8823，只按自己 Popen 的 PID 收尸，无 pkill）。

**锚与门禁**：
- 反向锚（静止 vs 静止，两进程同帧同机位，`halo_pair2.py base 280 0`）：**0 差分像素 / 0.00%**，
  两图 sha256 逐位相同（`9fdf12bce504f49…`）——修法没有在所有像素上都改一点。
- 出厂锚 `python3 tools/smoke.py shot --name anchor_halo --start-frame 64`：sha256 前 16 位
  **`649ede97e5f6d2f7`**（逐位不变；出厂 spin 关且原点不动 ⟹ motion 是单位阵，新增乘法是
  逐位 no-op，与 §3.3.6f 的 sceneToRtSpace 同型）。
- `just test` 535595 断言全过；`just checks --strict` 0 警告；`just gates` 五步逐条 RC=0
  （build / test / tools-check / checks --strict / rtgi-gate-on），聚合 RC=0。

**判过但没改**：
- `taa.frag.slang` / `velocity.frag.slang` —— 先例本身已经乘了 motion，保持原样。
- `rtgi_denoise_temporal.comp.slang` —— 不重建世界点（不 import scene），吃的是 pack 写出的 motion.z，
  没有第二处 prevViewProj 重投影，故不补。
- `rtgi_di_temporal` 的 `sceneToRtSpace(prevP)` DEBT 注释 —— 见上 ③，另一个小量，本刀不碰。
- 跨构建静止图差异：修前 / 修后的 B 臂静止图有 ~7% 小幅度像素差（p90≈0.005，集中在阴影），
  但同一构建内两静止进程逐位相同（反向锚 0），且 before/after 各自都是同一次运行内的
  move-vs-still 对比 ⟹ 那是运行间的灯相位漂移，不进本刀归因。

**台账**：本刀修的四点是"漏乘 ΔO"，已结案；**剩余的一小格记 债-211** —— 上一帧表面历史点
（`restir_temporal` 的 `sceneToRtSpace(hc.surface.pos)`、`rtgi_di_temporal` 的
`sceneToRtSpace(prevP)`）用的是**当前** `rtgiGridShift`，在原点跳变帧差一个跳变步长（本场景
6.25 cm）。它只影响那几帧的历史样本几何判据，肉眼不可见；正解要在 GPU 侧带一枚「上一帧
渲染原点」。细节 → 台账 债-211。
**补记（2026-12-22）**：债-211 已修并结案（从台账删除）——`RtgiParamsBlock` 增
`prevRtgiGridShift`（160B）、`scene.slang::prevSceneToScene` 把历史点按 ΔO 搬回本帧渲染空间，
`taa.payloadPrevOrigin` 携带上一帧原点（`taa.prevOrigin` 在 renderListSystem 之前已被推进）；
静止机位 ΔO = 0 时与改前逐位等价，出厂门开锚 `a90c7457c952edad` 逐位不变。

### 3.3.7 下一步

DI 这条线收尾（3.3.6 的权重版 + 3.3.6e 的射线空间）。下一批 = §4 的 D（逐物体运动矢量）；
债-194 的 confidence 链仍搁置（需先让点光进 GI 才有激励）。

## 4. D 批：逐物体运动矢量（债-35 ②）

现状：`velocity.frag` 只重建相机 + 全局 `SceneSpin`，没有任何实体/骨骼运动。蒙皮角色一动，
TAA/FSR 就拖影。

计划：

1. **历史调色板/矩阵环**：`animationSystem` 已经每帧算 palette；给 `SceneAnimation` 或
   `RenderListState` 加一份上一帧 palette 与对象矩阵（按帧槽/两帧环）。I 修完后这一步才安全。
2. **速度 prepass**：对蒙皮/节点动画对象，用**上一帧 palette** 与源顶点重算上一帧 clip 位置，
   写到速度附件；深度测试 EQUAL，只覆盖这些对象的像素；相机全屏 `velocity.frag` 保留。
3. 骨骼内部形变因此自动正确（不是只补根节点平移）；下游 TAA/FSR 输入口径不变。
4. **验收**：速度附件回读（`/readback` 或 imgqa）在角色掩膜内的中位速度 = 根节点屏幕位移的
   闭式解；骨骼内部像素给分布读数；TAA/FSR 开时边缘不拖影（区域差分 + 目检）；同帧确定性。

> **本批收尾（2026-11-24）**：实现与验收均已落地，收尾范围 / 成本读数 / 门禁接线 / 明确不做的
> 三项与重开条件 → §4.3。§4.1 / §4.2 是历史落地与复核记录，保留供归因。

## 4.5 I 批落地记录（2026-11-23）

### 形态（与 §2.2 的差异）

- `FrameSession` 多一枚 **timeline semaphore**（`gpu_frame_overlap=false` 才建；timeline 是
  `features_generated` 的必需特性，没有"设备不支持"的退化分支——写不出来的降级路径只会
  给"以为在单飞"留口子）。主提交：等 `imageAvailable`（图派生阶段）+ 等上一帧的 timeline 值
  （ALL_COMMANDS），信号 `renderFinished` + 本帧值。
- **cull CB 也挂同一条等待**（`CullDriver::runFrame` 新增两个参数）：它写的 sequence/count
  buffer 与主 CB 读的是同一份，跨帧同样会踩上一帧仍在跑的读；"同一队列的后续提交"本身
  不提供任何顺序保证。`cull_replay=cpu`（默认档）不提交 cull CB，这条只在两 GPU 档生效。
- **DI 灯 buffer 改道**：`updateDiLightBuffer` 不再 host 直写 device buffer，改写**每帧槽
  staging**（Renderer 的 `diLightStaging` ring，门开才分配）；真正写入 = `recordFixedDataPath`
  里的前 barrier + `vkCmdCopyBuffer` + 后 barrier（`Resources::recordDiLightCopy`）。
  用例外的坑：`createBufferWithAddress` 的映射指针从 `VmaAllocationInfo` 出参读（传 nullptr
  就是"分配成功但 pMappedData 为空"），且 usage 要带 `eShaderDeviceAddress`（它无条件查 BDA）。
- **门**：`diagnostics.lua` 的 `gpu_frame_overlap`，**默认 false = 单飞**；true = 诊断回退到
  两帧重叠（A/B 定价用）。门关=单飞=出厂路径，逐位不变。

### I0 清单（host 直写单份 buffer 的普查结果）

| buffer | 写者 | 单份？ | 处置 |
|---|---|---|---|
| `sceneDataBuffer` | 帧内 `vkCmdCopyBuffer`（staging 每帧槽） | 是（设备侧） | 靠 timeline 单飞 |
| `diLightBuffer` | 曾 host 直写 | 是 | **本批改**：每帧槽 staging + 帧内 copy |
| 主 TLAS / TLAS scratch | 主 CB `mode=eBuild` | 是（设备侧） | 靠 timeline 单飞 |
| previous TLAS 环（2 枚） | 主 CB clone 到 `previous[frameSlot]` | 环，但 N+1 会写 N 正在读的那枚 | 靠 timeline 单飞 |
| 动态 BLAS（每蒙皮实例） | 主 CB UPDATE，按帧槽 | 已按帧槽 | 无需改 |
| `gpu_cull` tableBuffer | 启动期 memcpy（静态表） | 是 | 只读，无需改 |
| `gpu_cull` seqStaging | CPU 每帧写本帧槽 | ring×2 | 已安全 |
| `prepareMdiShadowRows` | CPU 每帧写本帧槽（门关不跑） | ring | 已安全（原有注释即此契约） |
| `gpu_canary` | 诊断门，独立提交 + 自等 fence | — | 默认关，未改；开时与单飞无新增依赖 |

结论：**每帧被 host 直写的单份 buffer 只有 DI 灯一枚**，已改道；其余都是每帧槽或静态。

### 实测（AMD Radeon 8060S / RADV STRIX_HALO，1280×720，`just cpu --repeat 3`）

| 臂 | frame p50 (ms) | cpu.record | gpu.frame | 判定 |
|---|---|---|---|---|
| default（**已是单飞**） | 15.203 | 15.116 | 10.401 | — |
| `in-flight-on`（重叠） | 15.218 | 15.123 | 10.469 | 差 **+0.015ms / +0.10%** |
| `scale-half`（单飞，GPU÷4） | 14.972 | 14.841 | 7.519 | — |
| `scale-half-overlap` | 15.010 | 14.901 | 7.510 | 差 **+0.038ms / +0.25%** |

两档差值都落在同会话噪声带（0.09–0.46ms）内 ⟹ 按 §2.2 的 **≤3% 采纳单飞**，默认已翻。

### 机器证据（syncval）

`qa/configs` 与出厂档在 `--sync` 下：

- **重叠档**（`gpu_frame_overlap=true`）anim_fox 第 120 帧：**10 条 `WRITE_AFTER_WRITE`**
  （`vkCmdPipelineBarrier2` 的 image layout transition 撞上另一枚命令缓冲在 `vkCmdEndRendering`
  写的同一张 image，两枚 CB 交替）。这就是债-209 的现场。
- **单飞档**（默认）：同场景同帧 **0 条**；bistro + `rtgi.di=true`（DI 新拷贝路径）也 0 条。

### 图像锚

- 出厂静态帧（**钉帧** `--start-frame 64`，本仓的「门开锚」）：sha256 `649ede97…`，改动后
  与把 4 个源文件还原成改动前重建的 A/B 臂**逐位相同** ⟹ 单飞 + DI 灯改道对交付画面零影响。
  🔴 口径更正（2026-11-23 夜里发现）：早先记的 `2391da2b…` 来自**不钉帧**的 `just shot`
  （轮询到「≥8 帧」就收单），同一命令换个会话落帧会漂、哈希跟着变 ⟹ 那个数只能当"当时那张
  图"，当不了锚。凡是要逐字节比对的读数一律用 `--start-frame`。
- anim_fox `--start-frame 120`：单飞与重叠同哈希；单飞档连跑两次同哈希。
- 🔴 一条未结案的观察：`rtgi.di=true` 的 bistro 档在 `--start-frame 40` 下，5 次独立进程里
  有 1 次哈希不同（其余 4 次一致）。DI 是时域链，正常应有绝对帧锚；这次差异没有归因，
  已记在债-209 的备注里，不动 I 批的结论（单飞档 2/2 一致）。

### 4.1 D 批实现草案（2026-11-23 读码后落笔；**切片 1 已落地，prepass 本体未落地**）

形状仍按 §4：全屏 `velocity.frag` 保留（相机与自旋那部分它已经对了），**只给动画对象叠一个
prepass**，用上一帧的调色板/矩阵重算「上一帧这个顶点在哪」并覆盖那些像素。

已核实要改的地方：

- 调色板每帧在 `kdx/frame/ecs/ecs_impl.cppm::animationSystem` 重填（`state.jointPalettes` +
  `paletteOffsetBySlot`）⟹ **上一帧快照 = 在清空之前把这两份换到 `prev*`**，不要另建第二套采样。
- 光栅蒙皮吃 `kdx/shaders/skinning.slang` 的 binding 58/59（`jointPaletteTable` +
  `ObjectSkin` 表）；prepass 要**再读一份 previous 调色板表**，所以这张表必须有历史。
- 速度附件与 pass 名 = `kVelocityName` / `kVelocityPassName`（`render_graph_contracts.cppm`），
  全屏 pass 由 `planVelocity` 落图（`kdx/scene/render_graph/render_graph_feature_compiler_plans.cppm`，`state="velocity"`），CPU 闭式在
  `kdx/base/render_math/velocity_field.cppm`（10 组变异单测，改口径要同步它）。
- 口径（FSR 输入契约）：像素单位、`prev − cur`、y 向下、渲染分辨率网格（renderScale ≠ 1 时
  不是后缓冲网格）；全局 content shift 与 `motion` 矩阵那条只属于相机那部分。

#### 4.1.1 两个 spike 的裁决（2026-11-23，读数均从单一真相源现算）

**Spike 1：上一帧调色板/对象矩阵放哪 → 裁决 = 独立 storage buffer（DI 灯同型）**

| 项 | 现算读数（= `scene_data.cppm` 的 static_assert 常量） |
|---|---|
| joint palette 区（本帧） | (2048 + 1) × 64 B = **131136 B** |
| 对象矩阵区（本帧，`kSceneMatrixCapacity`） | (4096 + 1) × 64 B = **262208 B** |
| 上一帧两份合计（独立 buffer 容量） | **393344 B = 384.1 KiB** |
| 若改走 scene data 新区 | 1003584 → **1396928 B**（+393344 B / **+39.2%**） |
| Fox 实际用量 | 24 关节 × 64 = 1536 B palette + 1 × 64 = 64 B 对象矩阵 |

裁决理由：走 scene data 新区会同时改 `kSceneDataBytes`、反射区表、`kRegionSlotCount`、批 L
的 256B 对齐断言组、批 T0 的哨兵断言组（6 窗口 → 8）、`tests/test_scene_sentinel` 与每帧
staging 拷贝尺寸；而收益只是省一枚描述符。独立 buffer 的容量直接复用已有容量常量
（2048 / 4096），不引入新的容量真相源，且门关时零分配零命令（照 `ensureDiLightSlot` 的
构造性保证）。代价 = 每帧一次 **393344 B** 的 `vkCmdCopyBuffer`（staging 环 → 设备 buffer）
+ 1 枚描述符槽；单飞是默认档，跨提交竞态由 timeline 单飞保证，回退到重叠档时的风险与
DI 灯同型。常驻显存 = 393344 B（设备 buffer）+ 2 × 393344 B（帧槽 staging 环）= 1.125 MiB。

**Spike 2：prepass 画法与图内位置 → 裁决 = 独立 `velocity_skinned.mesh/frag` + `drawMesh` pass**

- **不**给 `skinning.slang` 加变体：它是被 4 条 mesh shader import 的非入口 helper，加一组
  prevClip varying 会让 4 条既有 SPV 的接口一起变；独立入口只影响新管线。
- mesh 档算两遍蒙皮：本帧 clip 用**当前**调色板 + `readObjectMvp`（= 写深度那份，保证
  `depth EQUAL` 命中），prevClip 用**上一帧**调色板 + 上一帧对象矩阵 + `readTaaPrevViewProj`；
  frag 按 `velocity.frag` 同式算基空间速度并覆盖。**prevModel 不再乘 `readTaaMotion()`**——
  它住在上一帧渲染空间，再乘就是把 ΔO 算两遍（§4.1.3 的反向用例已钉）。
- 深度状态：`depthTest = EQUAL`、`depthWrite = false`。EQUAL 保证只覆盖可见的蒙皮像素；
  不写深度保证 IZB / EVSM / 接触阴影读到的深度逐位不变。
- **图内顺序（核心）**：`… geometry → full-screen velocity（clear + store，写全部像素的
  相机/自旋基线）→ velocity_skinned（**load** + store，depth EQUAL，只覆盖蒙皮像素）→
  rtgi_denoise_pack → taa / fsr / ao_apply → tonemap`。prepass 必须在全屏 velocity **之后**
  （否则全屏 pass 的 clear 把 prepass 结果抹掉），且两者都在 `rtgi_denoise_pack` **之前**
  （pack 读速度场，理由见 `planVelocity` 的插入点注释）。loadOp 必须是 load，
  否则非蒙皮像素的相机速度被清成 0。

**验收（沿用 §4 第 4 条，补两条机器判据）**：

- 门关 = 速度附件逐字节不变（现有出厂锚不动）。
- 门开 = 角色屏幕掩膜内、深度 EQUAL 覆盖区的速度中位数 = 「根节点上一帧→本帧的屏幕位移」
  闭式解（用 `--spin 0` + 帧驱动动画固定帧号，`/shot {"attachment":"velocity"}` 回读）。
  骨内形变像素给分布读数（不改判据口径）。
- 顺带产出：`imgqa` 若没有「读一张附件 + 掩膜内中位/分位」的子命令，按 skill `kdx-diag`
  先给它加一条，别在临时目录里写一次性 Python。

#### 4.1.2 已落地（2026-11-23，本轮）

**历史 buffer 与快照**：`vk_resources:velocity_history` 领 393344 B 独立 storage buffer +
两枚描述符（binding 60 = prev palette / 61 = prev 对象矩阵），每帧槽 staging 环 +
`recordVelocityHistoryCopy`（DI 灯同型）；`animationSystem` 在清空**之前**把
`jointPalettes`/`paletteOffsetBySlot` 换到 `prev*`，并快照 `state.matrices` → `prevMatrices`
（animation 相位早于 renderlist，此刻两份都还装着上一帧的值）。`renderListSystem` 把它们
镜进 `FrameDrawList::sceneData.prev*`，staging 写端按**本帧** `ObjectSkin.paletteOffset`
把 prev palette 重排到同一下标（实例增删导致 offset 漂移也不会读错位）。

**prepass**：`velocity_skinned.mesh/frag`（独立入口，`skinning.slang` 一字未动）。mesh 用当前
调色板 + `readObjectMvp` 算 `SV_Position`（与写深度那份逐位一致 ⟹ depth EQUAL 命中），用
上一帧调色板 + 上一帧对象矩阵 + `readTaaPrevViewProj` 算 `prevClip`；frag 按 `velocity.frag`
同式算基空间速度。🔴 `.w` 恒 0（与全屏 pass 一致）——**生产附件不塞诊断标记**；掩膜分区一律走
object_id（`/shotburst {"attachment":"object_id"}` 的 r32_uint），不给 `.w==0` 的下游埋隐式契约。
`StateKit::velocitySkinnedState` = depth EQUAL / 不写深度 / 不剔。执行器按 `ObjectSkin.jointCount`
过滤 draw，非蒙皮对象零 draw。

**图内最终顺序**（`planVelocitySkinned` 实测插入位置）：
`geometry → full-screen velocity（clear+store）→ velocity_skinned（load+store，depth EQUAL，
只覆盖蒙皮像素）→ rtgi_denoise_pack → taa/fsr/ao_apply → tonemap`。
🔴 **发现的约束与处置**：本 pass 把 depth 当渲染附件，帧末留在 `DepthStencilAttachmentOptimal`，
而 FSR（图外步骤，挂在最终上屏的 tonemap pass 上）要求深度处于 `ShaderReadOnlyOptimal` 才肯自己
做布局转换；首跑实测 **78 条 `fsr: 深度附件布局漂移` VVL 错**（vendor 只在 `currentState !=
newState` 时才转换，申报错就跳过）。修法 = 给 tonemap（swapchain 消费者）**追加一条 depth 的
sampleRead 输入**，让编译图在 tonemap 之前插回一次布局转换——与 SSR / contact_shadow 往下游
pass 追加 sampleRead 的既有先例同型。`depthWrite=false`（StateKit）⟹ 这条边**只改布局、不改深度
字节**，下游 IZB / EVSM / 接触阴影读到的深度仍逐位不变。
**门关安全性**：这条输入由 velocity_skinned 的 plan 追加，而该特性只在
`velocity.object_motion=true` 时被调用；门关时整条装饰器不进 ⟹ tonemap 输入表不含这条 depth，
图少一条边、少一次布局转换，图的可执行性与出厂完全同形。门关出厂锚 `649ede97…` 逐位命中
（见 §4.1.3）就是这条"门关零副作用"的图像级证据。

**门**：`runtime.lua velocity.object_motion`（默认 false）。执行器侧是
`Renderer::velocityHistory` 裸指针（同 `setSkinnedBlasService`），非空 ⟺ 装配层领了槽；
采集侧 `SceneAnimation::velocityObjectMotion` 由装配层相邻两行从同一配置位写。门关 = 不建
buffer、不建克隆条目、图里没有这条 pass。

**量具**：`imgqa attachment-stats --vel <raw.bin> --mask <object_id.png> --mask-id N [--json …]`，
走既有 CLI 表 + `selftest`（+6 断言 / +1 测试）+ `check`；判据只吃 `/readback` 的精确 FP16
`.bin`，掩膜来自 `/shotburst` 的 object_id PNG（按 `convR32Uint` 的无损编码
`id = R + G*256 + B*65536` 选 id==N；`--mask-id<0` 退化为灰度阈值掩膜给手涂掩膜用）。
`velocity` 已加入 raw 回读白名单（第 15 枚，`.bin` 是判据、同帧 log 拉伸 PNG 只供人眼）。

#### 4.1.3 阳性锚：刚性激励与容差推导（2026-11-23 落地）

**激励选择**（§4.1 原文口径，不是放宽）：上一轮的 Walk 是骨骼形变、根关节平移恰 0，判据与
激励不匹配。本轮选代价小的方案 (a)：给实体加逐帧平移钩子（照 `Light::orbit` 先例），
`entities[].motion = {0.01,0,0}`（绝对层米/帧）→ `RigidMotion` 组件（注册时存 base，
`updateRigidMotions` 按帧号纯函数重算，不累加）；骨骼姿态由 `animation.speed=0` 冻结在 t=0
⟹ 形变速度恒 0、每个顶点世界位移相同。新场景档 `configs/scenes/rigid_fox.lua` 与 anim_fox
同资产同机位，只多这一条 motion。旧场景缺该键 = 不挂组件 = 逐位不变。
**没有做方案 (b)**（泛化 prepass 到「矩阵变化的非蒙皮槽」）：本轮激励用单实体平移，(a) 已经够，
(b) 还要额外检测矩阵变化并扩 draw 过滤。🔴 **这是一个真实缺口，不是「可选优化」**：现在
`replayVelocitySkinnedPass` 按 `objectSkins[slot].jointCount > 0` 过滤（`vkrenderer_draws.cppm:189`），
所以**被刚性搬动的非蒙皮对象**（物理球、脚本挪的箱子、以后带动画但没骨骼的资产）**仍然只有相机速度**
⟹ TAA/FSR/NRD 在它们身上照样拖影。记账 **债-212**；重开条件 = 用户在窗口里看到「非骨骼的动东西拖影」
（最省的重开激励 = 给 `proc_wall` / 盒子一条 `motion` 键，闭式 oracle 与容差推导这条链直接复用）。

**对象掩膜**：`/shotburst {"attachment":"object_id","start_frame":64}`，按 `id=1`（Fox，
`objectIndex+1`）取 26726 px；非动画区域 = 其余像素（地面 id=2 + 背景 id=0）。

| 项 | 读数 | 落盘物 |
|---|---|---|
| 门关出厂锚 | `python3 tools/smoke.py shot --name anchor_d3 --start-frame 64` → **649ede97e5f6d2f7** 逐位不变 | `build/kdx/screenshots/anchor_d3.png` |
| 门开冒烟 | 同配置 errors=0；velocity 1280×720 = 渲染网格 | `build/kdx/d2_rigid_vel_engine.log` |
| 非动画对象逐字节 | 按 object_id 分区：非 Fox **894874 px** 两臂 sha 同为 `f3fbfabd2dbdf3ae…`（**逐位相同**）；Fox **26726 px** sha `2a869f52…` ≠ `03c467ef…` | `build/kdx/d2_rigid{v,}off/v_velocity.bin` |
| 回读地板 | 两个独立进程、同帧 64、同配置：velocity `.bin` sha 同为 **0f9701633f3f8c75…**，object_id PNG sha 同为 **69dff0c40b565c6f…**（均逐位相同）⟹ 地板 = 0 | `build/kdx/d2_rigid/` 与 `d2_rigid2/` |
| 掩膜内中位数（刚性激励，gate on） | maskPx=26726；vel.x median **−4.199219**、vel.y median **−0.290527**；\|v\| p10 **3.060884** / p50 **4.223531** / p90 **4.803260** px | `imgqa attachment-stats`（`/tmp/opencode/d2_rigid_final.json`） |
| 闭式 oracle（同帧日志） | 根关节 dUv=(−0.0032587,−0.0017158)、cCur=(0,0.16667)、cPrev=(−0.4375,−0.38889) ⟹ 期望 = dUv×(1280,720)+(cCur−cPrev) = **(−3.7336, −0.6798)** px | `VELOCITY_ORACLE` 第 64 组 in `build/kdx/d2_rigid_vel_engine.log` |

**容差推导（不是试出来的）**：刚性平移下像素速度 ∝ 1/深度；Fox 资产 bounds radius =
85.61（资产单位）× scale 0.01 = **0.8561 m**；相机绝对机位 (0.9,1.2,2.2)，对象中心
≈(0,0.338,−0.036) ⟹ 相机距对象中心 **2.560 m**；深度跨度 z∈[2.560−0.856, 2.560+0.856]
= [1.704, 3.416] m。竖直 fov 45° ⟹ f = 720/(2·tan22.5°) = **869.12 px**；每帧 Δx=0.01 m
⟹ v(z)=f·Δx/z ∈ [2.544, 5.102] px。取半跨度 **(5.102−2.544)/2 = 1.279 px**；
fp16 在 4 px 量级的 ULP ≈ 0.005 px；**合计容差 = 1.284 px**。

**判定**：\|measured − oracle\| = \|(−4.1992,−0.2905) − (−3.7336,−0.6798)\| 的各轴
(0.4656, 0.3893) **均 < 1.284 px** ⟹ **阳性锚通过**。
**失效对照**：若 prepass 把速度写成 0（例如 prev 调色板快照漏掉），中位数会是 0，
\|0 − (−3.7336)\| = 3.7336 px > 1.284 px ⟹ 该判据对失效形态有区分度，不是恒真。

**Walk 组读数降级为报告值（不改判据）**：同机位、Walk clip + 帧驱动动画时，maskPx=30905，
vel.x/v.y 中位数 (0.885254, −3.242188)，\|v\| p10/p50/p90 = 1.167235/4.185606/11.818384 px。
这组反映**骨内形变分布**（顶点各骨权重不同、方向与幅度天然分散），不作为闭式锚，留作参考。

**上一轮"冻结动画"空掩膜 + FSR 告警的归因**：空掩膜是因为当时用速度 `.w` 当掩膜源，
而冻结姿态下骨骼顶点覆盖区的 `.w` 语义已被本轮改为恒 0（生产附件不留诊断标记）；改用
object_id 掩膜后掩膜非空（26726 px）。FSR 告警（rigidoff 臂 74 条）来自 `picking=true`
的 object_id pass 把 depth 留在 DepthStencilOptimal，与 velocity prepass 无关：gate on 臂
因 tonemap 的 depth sampleRead 交还布局而 errors=0，gate off 臂是既有 picking×fsr 交互。
velocity 附件在 FSR 之前已捕获，故不影响本轮读数。

采集脚本 `/tmp/opencode/d2_rigid.py`（一次性起引擎 + 钉帧采集，判据由 imgqa 出，不计入交付）。

#### 4.1.4 门禁

`just reflect` / `just build` / `just test`（1412 例 / 535664 断言全过）/ `just checks --strict`
（0 警告）逐条 RC=0，`just gates` 五步全绿。`imgqa selftest` 0 失败。D 批（债-35 ②）
的门关、非动画逐位、回读地板、阳性锚四项全部闭环。

## 4.2 债-212 结案 + 相机推拉光晕的根因（2026-11-23，ball_bounce 目检）

### 4.2.1 症状与复现

用户目检 `ball_bounce`：**球上方一道亮边**、**狐狸脚下一圈贴地亮环**，都在推拉相机时出现、停住消失。
静态证据由 `/tmp/opencode/halo2_harness.py` 产出（headless、端口 8841+、只按自己 Popen PID 收尸）：
`frame_dolly=0.1667 m/帧`（用户口径 speed=10 × 1 s），起点在终点后 100 m，第 **600** 帧（60 的倍数）
抵达配置机位；对照臂 cold-start 钉在终点、`frame_dolly=0`。两臂同绝对帧号。
`aa=fsr` + temporal（设计点）、`rtgi.di=true`、1400×1050。出图后由 `/tmp/opencode/halo2_crop.py` 裁
「狐狸脚下 (920,470)-(1100,620)」与「球上方 (600,320)-(820,510)」各 3×，imgqa `meandiff`/`diffstruct` 出读数。

🔴 **否掉的前提**：任务书假设「物理按帧号确定 ⟹ 两臂同帧 = 同一个球位置」——**不成立**。
`ecs_impl.cppm:893` 的 `dt = clamp((SDL_GetTicks()-prevTicks)/1000, 0, 0.1)` 是墙钟，
当时 `PhysicsWorld::step(dtSeconds)` 吃它；实测两臂同帧球位差 ~10 px。
（T1b-1 起：出厂 realtime 档的墙钟由 `sim_clock::advanceSim` 折算成步数、物理只执行
`stepFixed(n)`；QA deterministic 档固定 1 步/帧，设计见 `docs/确定性_讨论稿.md` §2 T1b-1。）
因此**球的颜色图 move-vs-still 对拍
有位置混杂**，球的 A/B 结论只走速度附件 + 闭式 oracle（与刚体激励同法）；狐狸是静态实体，
它的 move-vs-still 对拍不受此影响。

### 4.2.2 A/B 表（单次只翻一枚开关，其余不变；读数 = 裁图 meandiff 的 move−still 能量 Δ）

| 臂 | 狐狸 Δ | 狐狸亮区 Δ | 球 Δ | 球亮区 Δ | 结论 |
|---|---|---|---|---|---|
| base（fsr + restir + denoise + di + rtao） | **+23.26%** | +11.47% | +4.17% | −4.27% | 两处光晕都在 |
| `velocity.object_motion=true`（修前） | +23.26% | +11.45% | +12.88% | +1.22% | 狐狸无关；球无 prepass（见下） |
| `aa="off"` | **+36.62%** | +32.70% | +6.66% | −20.41% | 狐狸更糟 ⟹ **不是 FSR** |
| `denoise_shape=false + denoise_split_tail=false` | **+4.67%** | +1.27% | +52.51% | +0.93% | **狐狸光晕塌陷** |
| 只 `denoise_split_tail=false`（保留 shape） | **+6.05%** | +3.08% | +4.11% | −0.06% | 分通道尾是主因（23→6） |
| `rtgi.di=false` | +23.26% | +11.46% | −1.96% | −52.72% | 狐狸无关（DI 光栅链路） |
| `rtgi.restir=false`（带两枚 denoise 关） | −8.03% | −7.54% | −6.64% | −12.99% | GI 来源换了；denoise 键蕴含其中 |
| `ao.mode="ssao"` | +23.26% | +11.48% | −1.46% | −26.32% | 狐狸无关 |

**球**：`velocity.object_motion` 修前对球速度附件**零作用**——快照总门是
`anim->enabled && velocityObjectMotion`（`ecs_impl.cppm:161`），`ball_bounce` 的 `animation.enabled=false`
⟹ `prevMatrices` 恒空；且过滤只认 `jointCount>0`（`vkrenderer_draws.cppm:189`），球 jointCount=0
⟹ 物体位移进不了速度附件，FSR 沿相机速度拖球色 = 债-212 原样命中。修后 `on` 臂球掩膜出现
**6373 个运动像素**（中位 |v|=8.39 px），`off` 臂 0 个（max 0.0004 px）；
ball bbox 之外两臂速度 `.bin` **逐字节相同**（0 差分像素）。

**狐狸**：与 `aa` / DI / AO / object_motion 全无关；只随 `denoise_split_tail` 塌陷。附件链定位：
`rtgi_fixed`（ReSTIR resolve）+2.72% → `rtgi_denoise_radiance`（pack）+2.72%（恒等）
→ **`rtgi_denoise_accum`（NRD temporal）+10.48% / 亮区 +17.59%** → `rtgi_diffuse` +12.35% / +26.07%。
亮环在 `rtgi_denoise_temporal` **第一个时域累积 pass** 里被写进去，不是 ReSTIR、不是 pack、不是 FSR。

### 4.2.3 两处根因链（pass + 行 + 错的量）

- **球（代码已修；旧验收读数不可复现，根因补充见 §4.2.10）**：`kdx/frame/renderer/vkrenderer_draws.cppm::replayVelocitySkinnedPass` 旧第 189 行
  `if (skins[slot].jointCount == 0u) continue;` —— 错的量是**过滤条件**：把「有没有骨骼」当成
  「有没有物体运动」。非蒙皮刚体（物理球）jointCount=0，被排除在 prepass 之外，
  `velocity_skinned.mesh` 用 prev 对象矩阵算的 prevClip 永远没机会写进速度附件。
  连带 `ecs_impl.cppm:161` 的快照总门多乘了一个 `anim->enabled`，把没有动画的非蒙皮对象整体挡掉。
- **狐狸（新债，未修）**：`kdx/shaders/rtgi_denoise_temporal.comp.slang` 分通道档（`push.splitTail != 0`）
  的去遮挡判据。`:493` `prevPx = denoiseHalfTexelAt(prevUv, halfSize)` 落在**上一帧**屏幕坐标，
  但 `:517` `nTap = g_guides1.Load(int3(tap,0)).xyz` 读的是**本帧**法向图；`:525`
  `dot(nCur, nTap) >= kDenoiseNormalThreshold(0.9)` 因此比的是「本帧两个不同世界点的法向」，
  不是「历史那一格的法向」（文件头已注明「上一帧法向未接」）。同时 `:509-514` 的深度判据
  `|prevZ − (viewZCur+mvZ)| ≤ 0.1·max(...)`，10% 相对容差在狐狸 ~9 m 视深下 ≈ 0.9 m，
  大于狐狸身高 ~0.3 m ⟹ 刚露出的地面像素会接受上一帧落在狐狸亮毛上的历史。
  错的量 = **法向的帧归属**（本帧图喂给上一帧坐标）+ **深度容差过松**，合成贴地亮环。
  上一轮 `b34a4ad8` 修的是另一条（重投影漏 `readTaaMotion()` 的 ΔO），本条是它修完后的残差，
  形态同族、机制不同。正解需要一张历史法向图（或历史深度重建），已超出本批授权 ⟹ 单开债-215。

### 4.2.4 修法与验收

债-212 落地（4 文件，职责边界：快照在 animation 相位、判 moved 在 CPU 帧局部存储、过滤在绘制执行器）：
1. `kdx/scene/scene_runtime/render_list.cppm`：`RenderListState` 加 `prevAbsoluteMatrices` / `movedSlots`；
   **用 absolute 世界矩阵而不是相对矩阵判 moved**——相机推拉时渲染原点每 6.25 cm 跳一次，
   `toRelativeModel` 减原点 ⟹ 静态对象的相对矩阵也会跳，拿它比会把全场误标成 moved。
2. `kdx/frame/ecs/ecs_impl.cppm:161`：快照总门从 `anim->enabled && velocityObjectMotion` 改成只看
   `velocityObjectMotion`；在 physics 之后「先比后换」填 movedSlots（顺序反了恒判 false）。
3. `kdx/scene/scene_runtime/render_list_impl.cppm` / `frame_draw_list.cppm`：把 movedSlots 镜成 CPU-only span；
   `velocity_oracle.cppm` 加 `logMovedObjectVelocityOracle` 打非蒙皮槽的 dUv 闭式读数。
4. `kdx/frame/renderer/vkrenderer_draws.cppm:189`：过滤改成 `jointCount > 0 ∥ moved`。非蒙皮槽
   `skinning.slang::skinVertex` 首行早退走恒等，prevClip 用上一帧对象矩阵 ⟹ **同一条管线不用换**。

**读数（2026-11-24 复核：下面这段旧读数不成立，已按实测更正）**：原记的「`on` 球掩膜
6373 px / 中位 8.39 px ⟹ 已修」在自家落盘产物上**复现不出来**（moving=0，与 `off` 臂同）。
根因不是渲染代码，是**激励不确定**：物理内部把墙钟 dt 累积成 `kPhysicsFixedStep`（1/60 s）
的整数倍再交给 Jolt，每帧最多追 4 步且不做位姿插值（当时的 `kdx/base/physics/physics.cppm` /
`physics_scene.cppm`；T1b-1 起累积器已搬到 `sim_clock`，QA deterministic 档 1 步/帧，
见 `docs/确定性_讨论稿.md` §2 T1b-1）；本机 ~3.5 ms/帧 ⟹ 累积器约每 4–5 帧才跨过一步，只有跨步帧
写回 `tf.absolute` ⟹ `snapshotMovedObjects` 在非跨步帧判 `moved=0` ⟹
`replayVelocitySkinnedPass` 合法地零 draw；在固定帧号读速度就在「有值」和「0」之间随进程相位跳。
观测（不是机制）：逐帧 `VDRAW inv=N slot=1 moved=` 日志呈约 1/4 周期；同一二进制、同帧号三次
采集，一次中位 −2.90 px（跨步帧、draw 已发），两次 0.00005 px（非跨步帧）。
**因此旧结论「球已修 / 未修」都只是帧抽样结果，不能作为结案依据。**

修正后的验收用**帧号驱动的确定性激励**：新增 `configs/scenes/velocity_rigid_{up,down}.lua`
（`entities[].motion`，RigidMotion 按帧号重算 absolute，每帧 moved=1，同帧跨进程逐位同），
frame 64 两相位读数（脚本 `/tmp/opencode/t212_deterministic.py`，专用端口 8971+，
落盘 `/tmp/opencode/t212det_*.json` + `build/kdx/.t212det_*/v_velocity.bin`）：
- 上行 dy=+0.125 m/帧：球掩膜 **6963 px 全有效**，中位 **(0.4363, +13.6875)** px；
- 下行 dy=−0.125 m/帧：6963 px，中位 **(0.4363, −12.9766)** px（符号翻号 = 反向用例）；
- 同帧 `MOVED_ORACLE frame=64 slot=1`：上行 dUv.y=+0.018255085 ⟹ vy +12.8103 px，
  （T1b-1 起日志字段改 `step=64`：激励改吃步号，QA deterministic 档 1 步/帧，读数与此处一致；
  `tools/velocity_check.py` 已同步解析并显式给 staging 加 `sim:mode="deterministic"`，期望锚未动）；
  下行 dUv.y=−0.017423660 ⟹ vy −12.8784 px；Δvy = **+0.877 / −0.098**，均小于全视深
  跨度包络 **0.98 px**（推导见下一段，包络不是拟合）；
- 反向对照：`velocity.object_motion=false` 与球静止档均 0 个运动像素、max|v|=0.0002 px；
  on/off 速度 `.bin` 只在球 bbox 内有差异，**bbox 外 0 差分像素**。
vx 恒定偏 +0.436 px = −cCur.x，仍是**既有的 FSR 抖动量具口径差**（GPU 先 un-jitter、
CPU oracle 用抖动后 VP 直接算 uv 差），不影响 vy 判据，本批不修量具。
**容差推导（同 rigid_fox 那条，非试数）**：球半径 0.5 m、机位距球心 ~9.7 m ⟹ 深度跨度
z∈[9.2,10.2] m；`f = 720/(2tan22.5°) = 869.12 px`；每帧 Δ ≈ 0.125 m
⟹ v(z) ≈ [11.1, 12.3] px，半跨度 ~0.6 px + fp16@13px ULP 0.0078；再加「oracle 取球心，
掩膜中位数落在前半球（比球心浅 ~0.25–0.4 m）」的系统偏差——该偏差**没有独立闭式修正项**
（rigid_fox 那条同样存在，当时用半跨度 1.284 px 包住），故采用从 z=10.2 到 z=9.2 的
**全视深跨度包络 0.98 px** 作判据：两相位 Δvy 0.877 / 0.098 均 < 0.98 ✓、vx 0.436 < 0.98 ✓。
**出厂锚**：`python3 tools/smoke.py shot --name anchor_d3_after212 --start-frame 64` →
`649ede97e5f6d2f7` 逐位不变（门关时 movedSlots 空、零新增命令，构造性保证）。
**静态对象逐字节**：ball bbox 外两臂速度 `.bin` 0 差分像素。

狐狸那圈根因已定位到 NRD temporal 分通道档（§4.2.3），需要历史法向图，本批不修，记 债-215。

### 4.2.5 债-215 修复尝试与「否掉的前提」（2026-11-23，按用户新口径）

**用户新口径**：上一轮把「球上方亮边」归给债-212 是误读截图；真实症状 = **推拉时球身上和狐狸脚下同步出现光晕**，停住消失、现在快消失 = 历史接受/拒绝边缘态。债-212 那刀独立正确、保留，但不是这个现象。

**本批落地（两条，都验过编译/测试/锚）**：
1. **上一帧法向历史**：新增 `rtgi_denoise_guides1_hist`（第五张 NRD 跨帧历史，`kRtgiDenoiseHistNames` 末位），
   帧末第五条 blit 从 pack 的 `rtgi_denoise_guides1` 提交；`rtgi_denoise_temporal.comp.slang` 两条路径的
   历史侧法向判据（`nPrevTap` / `nPrev`）改读 `g_historyNormals`，与 `g_history` 同一 `tap`/`prevPx`
   同格同口径。改的是**法向的帧归属**，不是阈值。
2. **深度容差重算（尝试过，被锚否掉并回退）**：按用户口径先推导再动：半分辨率格=2 全像素，
   45° 面跨一格相对视深 ≈2/f≈2.3e-3(720p)；双线性 4-tap ×2 → 4.6e-3；fp16 三枚
   viewZ/mvZ ≈3·2⁻¹⁰=2.9e-3；矩阵项可忽略；最坏和 7.5e-3，留 ~2.7× 裕量取 **0.02**。
   **实测改成 0.02 后出厂锚从 `649ede97e5f6d2f7` 变成 `69340cfc1bf92bda`** —— 静止机位下
   也有超过 2% 相对视深的量化/测度残差，这条闭式推导低估了它。锚是硬判据，所以**回退 0.1**，
   不靠锚换代迁就推导。推导与反证都留在 `rtgi_denoise_shape.slang` 头注，没有把失败藏掉。

**验收读数（静态球为干净激励，物理球只目检；frame 600 推拉 vs 同机位冷启动；地板 = 两独立静止进程）**：

| 区 | 修前信号 | 修后（最终：仅历史法向，深度回退 0.1） | 地板 | 合格线 |
|---|---|---|---|---|
| 狐狸脚下 | +21.71% | **+21.65%** | 0.00% | ≤+6% ❌ |
| 静止球 | +31.57% | **+27.37%** | 0.00% | ≤+6% ❌ |
| 平地(噪声对照) | +0.03% | +0.03% | 0.00% | — |

（曾用 0.02 深度档量到狐狸 +21.62% / 静止球 +27.95%，与最终态同量级，读数在
`HALO2_AFTER2_*`。）裁图落 `build/kdx/screenshots/HALO2_{BEFORE,AFTER,AFTER2}_{fox,sphere,ground}_*.png`，
读数落 `/tmp/opencode/halo2_{BEFORE,AFTER,AFTER2}_*.log`；静止噪声/地板读数在同目录日志的
`## floor` 段（平地信号 +0.03% vs 地板 0.00%，没有把噪声顶上去）。
出厂锚最终态 `649ede97e5f6d2f7` 逐位不变。

**否掉了什么（关键，不能报成已修）**：
- 法向帧归属 + 深度容差**都不是本症状的承重瓶颈**：修完后 `rtgi_denoise_len`（历史长度）
  推拉/静止两臂**逐字节相同**（0 差分），说明两臂接受历史的**数量一致**，被接受的是「法向和深度都
  对得上」的地面样本，不是跨面漏进来的亮毛历史。附件链复测：`rtgi_fixed` +2.99% →
  `rtgi_denoise_fast` +7.74% → `rtgi_denoise_accum` +10.55%，光晕在**最快的一条时域支**就已经在。
- 诊断 1：把 `kDenoiseNormalThreshold` 临时设 2.0（拒绝全部历史）⟹ 狐狸 +21.6% → **+5.05%**
  （亮区 +9.96% → +1.43%），命中合格线。即：历史接受是必要条件，**但接受的是「合法」历史**。
- 诊断 2（决定性）：只把 ReSTIR 的历史窗关掉 `--set rtgi.restir_history=0`（NRD 历史照开）
  ⟹ 狐狸 +21.6% → **+0.47%**（亮区 −0.20%），与地板同量级；两臂整体亮度 0.459/0.451 相当，
  不是"画面变暗所以看不见"。裁图 `HALO2_RESTHIST0_fox_{move,still}_crop.png`。
- 因此真实链条是**两段**：① `restir_temporal` 的 reservoir 跨相机运动复用，使 `rtgi_fixed` 的
  GI 估计随视角产生瞬态偏差（+2.99%）；② NRD temporal 把这份偏差在空间上摊成亮环。
  ReSTIR temporal 的 `historySurfaceAt` **已经**读上一帧 G-buffer（法向/深度帧归属正确），
  所以本仓那条「本帧法向验收上一帧历史」的病在 ReSTIR 侧不存在——剩余的是 reservoir 复用
  本身的视角相关偏差，已超出「NRD 邻格判据」的授权范围。

**结论**：本批的两处 NRD 改动是**正确的结构性改进**（历史法向接上、深度容差有推导），
保留；但**债-215 的验收未达标**，不结案。「只修 NRD 邻格判据就能让光晕回地板」这个前提被
诊断 2 否掉。剩余项 = ReSTIR temporal 历史复用在相机运动下的视角相关偏差；重开/后续判据 =
同一组裁图（静止球 + 狐狸）能量差 ≤ +6% 且地板 ≤ 0.6%。下一步需主 agent 拍板：是否授权动
`restir_temporal` 的历史复用口径（那会碰规格 §3.2 的 Jacobian / historyWindow 语义）。

### 4.2.6 判据补严：瞬态 vs 偏置（2026-11-23，HALO3，不改渲染代码）

上一轮「推拉到达帧 vs 同机位冷启动帧」的判据有洞：后者在 P 上跑了 600 帧**已收敛**，
前者刚到、历史刚被大量拒收**未收敛**，差值里混着瞬态与收敛值。用户观察「停住就消失」
⟹ 先量化瞬态。本轮 A 臂 = frame_dolly 推拉抵达 P（frame 600）后用高频 `/camera` 写入
把机位钉在 P（写 `P − dir·DOLLY`，引擎每帧补一个 dolly 步；0.167 m 抖动远小于跳切阈值
0.25·radius）；B 臂 = 同机位冷启动。同绝对帧号，专用端口 8881+，只按自己 PID 收尸。

**衰减表**（A vs B，同帧；裁图 `build/kdx/screenshots/HALO3_{A,B}_{600,615,660,840,1200,1800}.png`
与 `HALO3_{fox,sphere,ground}_{A,B}_*_crop.png`；读数 `/tmp/opencode/halo3_decay.log`）：

| 等待帧 | 狐狸 能量Δ / 亮区Δ | 静止球 能量Δ / 亮区Δ | 平地 能量Δ |
|---|---|---|---|
| +0 (f600) | +21.65% / +9.99% | +26.41% / +0.28% | −0.88% |
| +15 (f615) | +17.48% / −0.05% | +23.23% / −0.14% | +0.01% |
| +60 (f660) | +8.90% / +0.71% | +3.83% / +0.03% | +4.86% |
| +240 (f840) | +4.00% / +1.28% | +4.37% / +0.14% | −4.61% |
| +600 (f1200) | +1.72% / −6.28% | +10.89% / −0.23% | +2.67% |
| +1200 (f1800) | +2.23% / +1.35% | +14.18% / +0.14% | +2.56% |

**读法：是瞬态，不是偏置。** 狐狸能量从 +21.65% 单调衰减到 +1.72%/+2.23%（量级 ≈ 地板），
亮区 Δ 在 +15 帧就回到 ≈0；半衰期约 **50–60 帧**（+60 帧时 +8.90% ≈ 峰值 41%，+240 帧 +4.00%）。
静止球能量在 +60..+1200 帧有 4–14% 的起伏，但它的**亮区 Δ 全程 ≤0.28%** —— 球面本身没变，
起伏来自冻住机位时 0.167 m 的写入/推进抖动在球周围造成的几何错位（实验装置残留，不是 GI 偏置）。
平地通道 ±5% 同为错位噪声，不承重。

**确定性**：两次独立 A 臂（同轨迹同帧 600）整图不逐位相同（运动球是墙钟物理，位置每轮不同），
但三块裁图的 meandiff 差 = 狐狸 **0.00%** / 静止球 **0.16%** / 平地 **0.53%**
（`/tmp/opencode/halo3_{A,A2}_600.png` 与裁图读数）。记为**判据尺度上的确定性瞬态**，
不谎称整图逐位相同；整图差异的来源已定位为运动球，不是随机 GI 噪声。

**收敛-收敛对照**：两独立冷启动进程在 P 上分别跑到 frame 600 与 frame 1200（都收敛）⟹
狐狸裁图能量 Δ **0.00%（0.01%）**（`HALO3_fox_b600_crop.png` vs `HALO3_fox_b1200_crop.png`）。
稳态无偏。A@1200 相对 B 仍留 ~2%，量级与冻住机位的 0.167 m 抖动同级，未发现非零平台。

**判据改准**：「到达帧 ≤+6%」这条线要求瞬态在到达那一刻就消失，不成立。改为
① **峰值**（到达帧能量差，当前 +21.65%）；② **半衰期**（当前 50–60 帧，目标 ≤15 帧）；
③ **+600 帧残差 ≤ 地板+1%**；④ 收敛-收敛差 ≈ 0（当前 0.01%）；⑤ 静态噪声不回归。

**提案（未落地，待拍板）**：照 DI 灯位的「按位移连续降权」形态，在 `restir_temporal.comp.slang`
的 `gatherHistory`（已有 `reproj` / `curHalf`）算屏幕位移 `d = length(prevPx − curPx)`
（半分辨率格），命中候选后把权重乘进 `hc.r.est.weight`（与 Jacobian 同一处：`acceptHistory`）。
🔴 **参考量 K 的推导（不许试）**：判据 =「亚像素位移无成本、≥1 个全分辨率像素才算换接收面」；
半分辨率格 = `kRtgiSignalDownscale = 2` 个全像素 ⟹ 1 全像素 = 0.5 半分辨率格。
取 `w = 1 − smoothstep(0.5px, 1.0px, d_full)`，`d_full = d·kRtgiSignalDownscale`，
K 上沿 = **1.0 全分辨率像素**（不同接收面的判据），下沿 = 0.5 px（半个像素 = 亚像素代价为零），
没有可自由调的旋钮；`w` 在静止机位恒 1（d=0）⟹ 出厂锚逐位不变。
**预计代价**：推拉档屏幕位移 ~16 全像素/帧 ≫ K ⟹ 历史权重近 0、退化为单帧估计，
运动帧 p95/局部方差按 √W（W=`rtgi.restir_history`=8）≈ 2.8× 上升；静止档不变。
**验收**：峰值 +21.65% → ≤+6%；半衰期 50–60 帧 → ≤15 帧；+600 帧残差 ≤ 地板+1%；
静止 p95/方差逐位不变；收敛值 0.01% 不变；门关锚 `649ede97…` 不变。
是否落地需主 agent 授权（会动规格 §3.2 的 reservoir 权重语义）。

### 4.2.7 压制方案研究（Pareto，2026-11-23；只研究，不落最终方案）

协议：HALO4 复用 HALO3 激励（ball_bounce + 静止球；推拉 10 单位/秒 ×1 s；同绝对帧号），
粗筛取 f600 峰值 + f660 衰减首点；噪声取远离球/狐狸的平地 `x[200,500) y[800,1000)` 的
5×5 局部残差 std（脚本 `/tmp/opencode/halo4_screen.py` / `/tmp/opencode/halo4_noise.py`）。
所有临时 shader 补丁已还原，`git diff -- kdx/` 为空；锚 `649ede97e5f6d2f7` 不变。

**Pareto 表**（运动/静止噪声列 = 相对 base 的倍数；收敛 = A/B 都到 f1200 后的裁图差）：

| 方案 | 组 | 机理一句话 | 狐狸峰值 能量/亮区 | 静止球峰值 | 运动噪声 | 静止噪声 | 收敛差 | 落地形态 |
|---|---|---|---|---|---|---|---|---|
| base | — | — | +21.64% / +9.98% | +27.32% | 1.00 | 1.00 | 0.01% | — |
| clip05 | A-proxy | clamp-to-fast γ 2→0.5（已有旋钮） | +25.70% / +16.27% | +28.26% | 1.38 | 1.54 | 未测 | 差 |
| **A_clamp3** | **A** | 历史颜色钳到本帧 3×3 mean±2σ（k=2 = 高斯 95%） | **+14.41% / +4.13%** | +24.64% | **0.98** | **0.97** | 未测 | shader patch |
| A_clamp5 | A | 同上但 5×5 | +17.15% / +6.21% | +27.07% | 1.00 | 1.00 | 未测 | 比 3×3 差 |
| conf12 | B-proxy | confidence_extra 0→12（已有旋钮） | +21.93% / +8.40% | +28.26% | 0.60 | 0.66 | 未测 | 几乎无效 |
| short_hist | B/C-proxy | slow 12→3、fast 6→2（已有旋钮） | +12.24% / +3.34% | +21.51% | 1.56 | 1.90 | 未测 | 代价大 |
| fast1 | C | fast 6→1，混合偏快历史 | +14.89% / +4.50% | +23.50% | 0.98 | 1.03 | 未测 | 中等 |
| **rh2** | **D** | ReSTIR 历史窗 8→2（已有旋钮） | **+3.49% / +0.26%** | +0.94% | **1.03** | **0.97** | **+0.69% / +0.94%** | **配置值** |
| rh0 | D | 历史窗 0（下界参照） | +0.48% / −0.19% | −0.07% | 1.00 | 0.96 | 未测 | 失去全部复用 |
| D_disp | D | 按重投影位移连续降权 w=1−smoothstep(0.5,1,d) | −1.80% / −2.38% | −1.04% | **2.81** | **2.10** | 未测 | 有副作用 |
| E_norm09 | E | ReSTIR 法向阈 0.6→0.9 | +21.76% / +10.67% | +26.27% | — | — | 未测 | 此路不通 |
| sig05 | F | à-trous sigma_luma 1→0.5（边缘停止收紧） | +20.42% / +11.15% | +24.18% | 0.98 | 0.98 | 未测 | 此路不通 |

**常数推导与设计裁决**：
- A 的 k=2：高斯残差 95.45% 落在 ±2σ，剪掉的是越界历史（不增方差）；窗口 3×3 优于 5×5
  （5×5 把更远的亮面纳入均值，钳制界变宽 → 压制变弱，实测 +17.15% vs +14.41%）。
- B/C 的 W 缩短映射：运动 0.167 m/帧、视深 ~9 m、f≈869 px ⟹ 屏幕位移 ~16 全像素/帧，
  接收面每帧都在换；历史窗 W 不该跨越「一个接收面」，故 W ∈ {1,2}。实测 W=2 是拐点：
  W=8 峰值 +21.64%、W=2 +3.49%、W=0 +0.48%。
- D 的 K=1 全像素：亚像素位移无成本、≥1 全像素才算换接收面；半分辨率格 = 2 全像素
  ⟹ 下沿 0.5 半格、上沿 1.0 半格。**实测 D_disp 静止噪声 ×2.10**：抖动（±0.5 全像素）
  也进了 d，静止机位被误降权 ⟹ 此形态不可直接落地，必须先按 content shift 抵消抖动。
- E 的 0.9：与 NRD 的 kDenoiseNormalThreshold 对齐；实测峰值不降反升 ⟹ 拒绝预算不是瓶颈，此路不通。

**推荐：rh2（ReSTIR 历史窗 8→2）**。理由：峰值 +21.64%→+3.49%（亮区 +9.98%→+0.26%）
已达地板量级；运动噪声 ×1.03、静止噪声 ×0.97（无代价挪移）；收敛差 +0.69%/+0.94%
（与移动球墙钟物理残差同级，未发现新平台）；唯一需要的修改是一行配置值，不引入新 shader
路径。若仍需进一步压制，可叠加 A_clamp3（额外把峰值降到 ~+14%→更低，噪声中性），但需独立验收。

**完整 patch（未提交）**：`configs/runtime.lua` 第 182 行 `restir_history = 8,` → `restir_history = 2,`
（把默认值从 8 改为 2；注释里的「窗长 8」等说明同步改为 2，并记入 §4.2.7 的推导）。
叠加 A 的临时 patch 见 `/tmp/opencode/rtgi_nrd_temporal.bak4` 的反向补丁记录（3×3 mean±2σ，
落在 splitTail 路径 `hClamped` 之后、`lerp` 之前）；本轮已还原，不在仓库里。

**此路不通（带证据）**：clip05（γ 收紧使峰值与噪声同时变差）、A_clamp5（窗口变大反而放宽钳制）、
E_norm09（法向阈值不降峰值）、sig05（à-trous 边缘停止不降峰值）、D_disp（压制强但静止噪声
×2.10，抖动未补偿）。confidence_extra（B-proxy）几乎不动峰值，说明「置信度加成」这条既有
结构在出厂 confidenceExtra=0 之外也不是承重旋钮。

### 4.2.8 运动自适应窗落地（2026-11-23，HALO6，债-215 主修）

**裁决**：全局把 `rtgi.restir_history` 8→2 会付 +16% 静止帧间闪烁（§4.2.7 前那段 GI 通道表），
不接受；按连续位移降权（D_disp）又把 TAA 抖动带进判据（静止噪声 ×2.10），也不接受。
最终形态 = **阶跃两档**：静止/慢速保留 8（逐位不变），重投影位移 ≥1 全像素时降到 2。

**单一真相源**（三处各只做一件事，没有第二处算位移）：
- 帧循环 `kdx/frame/ecs/restir_window_tick.cppm::updateRestirWindowLive`（systems 链之后 /
  drawFrame 之前，唯一能看到本帧与上一帧矩阵时点）算 `reprojectionPx` 并写进那份共享对象；
- `RestirHistoryLive`（`kdx/base/render_math/restir_window.cppm`，装配期 emplace 进 registry ctx 的
  shared_ptr，与 `RtgiDenoiseLive` 同型）是唯一存放处；静止档 = 配置 `rtgi.restir_history`，
  运动档 = min(静止档, 2)（配置 0/1 不会被抬高）；
- `RtgiRestirTemporal::record` 只读那份共享对象、调纯函数 `selectRestirHistoryWindow` 填 push。
  渲染器零 ECS 访问、零位移计算（`tests/test_restir_window.cppm` 的接线对账把这条钉死）。

**阈值推导与口径**：判据 =「亚像素位移无成本，≥1 全像素才算换接收面」。用**未抖**的
`projUnjittered / prevProjUnjittered` 避开 ±0.5 px 抖动；代表点先过 `taa.payloadMotion`
（含 ΔO 补偿，与 `restir_temporal.comp.slang:384` 逐字同形）再投 `prevVP`。代表点取
「与场景中心同视深、当前 NDC x=+0.5」处（纯 dolly 正对中心时中心点位移恒 0，不能用）。
闭式 = `0.25·W·Δ/(d+Δ)`：单测 @1400 宽 / fov45° / d=9 m / Δ=0.167 m = **6.376 px**；
HALO6 激励实测抵达帧 `reproj=4.5485 px → sel=2`，静止臂全程 `0.0000 px → sel=8`
（读数据自 `/tmp/opencode/halo6_A_600.log` / `halo6_B_600.log` 的 `restir window:` 行）。

**敏感度（同一机器、同一 harness，三个阈值各重建一次）**：

| 阈值 | 狐狸峰值 能量/亮区 | 运动帧噪声 std（halo4_noise 口径） | 静止闪烁（p99 / 块 max / 相邻 mean\|Δ\|） |
|---|---|---|---|
| 0.5 px | +3.54% / +0.26% | 0.000191（×1.03） | 0.6090 / 1.3424 / 0.1196 |
| **1.0 px（采纳）** | **+3.54% / +0.26%** | **0.000191（×1.03）** | **0.6090 / 1.3424 / 0.1196** |
| ∞（强制全静止档 = W8 基线） | +21.65% / +9.98% | 0.000186（×1.00） | 0.6090 / 1.3424 / 0.1196 |

三档静止读数逐位相同（静止机位位移恒 0，这是阶跃相对连续降权的本质优势）；
0.5 与 1.0 在推拉激励下也同档（实测位移最小 1.21 px，远离两档边界），所以取
**1.0 px = 一个接收面纹素**这条有语义的边界，不取 0.5（0.5 = 抖动幅度，落在
「亚像素无成本」的那一侧）。∞ 档精确复现改前 W=8 峰值，证明压制的确来自选窗而非别的改动。
（狐狸裁图对不同阈值稳健；球裁图受运动球墙钟物理位置混杂，敏感度只报狐狸。）

**四列读数**（HALO6 复用 HALO3 激励与裁图口径，裁图/全图 PNG 落
`build/kdx/screenshots/HALO6_*`，原始读数 `/tmp/opencode/halo6_decay_final.log`）：

- 峰值（推拉抵达 +0 帧）：**狐狸 +3.54% / 亮区 +0.26%**（目标 ≈+3.5%/+0.3% ✓）；
  静止球 +1.41% / +0.11%。W8 基线同口径 = +21.65% / +9.98%。
- 衰减曲线（A vs B，同绝对帧）：
  | 等待帧 | 狐狸 能量/亮区 | 静止球 能量/亮区 |
  |---|---|---|
  | +0 | +3.54% / +0.26% | +1.41% / +0.11% |
  | +15 | +3.66% / −6.14% | +3.10% / −0.25% |
  | +60 | +2.04% / +0.05% | +0.90% / +0.04% |
  | +240 | +0.88% / +0.01% | +0.21% / +0.13% |
  | +600 | +0.74% / +0.06% | −0.10% / +0.13% |
  （+15 亮区负值来自冻住机位时 0.167 m 写回/推进抖动，地面通道同相位 ±3%，非 GI 偏置。）
- 运动帧噪声：平地 `x[200,500) y[800,1000)` 的 5×5 残差 std = 0.000191，
  同机器强制 W8 档 = 0.000186 ⟹ **×1.03**（目标 ≤1.1 ✓）。
  ⚠ 另一个地面框 `x[400,800) y[700,950)` 会把运动球扫进来，读数被墙钟位置污染
  （同构建两次跑可差一个量级），不是本刀判据，勿拿它判噪声。
- 静止帧间闪烁：1280×720 / `rtgi_diffuse_full` / f600..647 / 48 帧，
  p99 **0.6090**、32×32 块 max **1.3424**、相邻帧 mean\|Δ\| **0.1196**、均值 41.4131
  ——与 W=8 档**逐项相同**（`/tmp/opencode/halo6_flick_final.log`、
  `halo5_flick_W8_rtgi_diffuse_full.txt`），没有 +16% 代价。
- 收敛差：A@1200 vs B@1200 狐狸裁图 **+0.74%**（>0.5% 目标），球面 −0.10%。
  **不是运动球墙钟物理残差**，证据三条：① 两个独立冷启动 B/B2 在 f1200 的球裁图差
  +49.37%（墙钟物理确实漂），但它们的狐狸裁图差 **0.00%（sha 逐位相同）**；
  ② 两独立 A/A2 狐狸裁图差 0.00%；③ A 臂冻住机位后 `reproj` 仍恒 4.5485 px
  （写回 FREEZE_POS 与引擎每帧补 dolly 形成 0.167 m 振荡），B 臂恒 0.0000 px。
  ⟹ 0.74% 是**实验装置**的「每帧 0.167 m 抖动 vs 真静止」系统差，不是 GI 收敛平台；
  剩余项如实记为口径限制，不冒充达标。

**门与锚**：静止路径逐位不变——出厂锚 `--start-frame 64` sha256 前 16 位
`649ede97e5f6d2f7`（`/tmp/opencode/halo6_anchor_final.log`）；`just test` 535708 断言全过
（新增 `test_restir_window` 的闭式/阶跃/接线对账）；五步门禁与 `imgqa selftest` 见本节末记录。

### 4.2.9 真冻结装置 + 「腿白」根因（2026-11-23，HALO7；装置前提修正）

**上一轮装置的洞（先修这个）**：HALO6 把 A 臂机位"冻"在 P 的办法是高频写
`FREEZE_POS = P − dir·DOLLY`，指望引擎每帧补一个 dolly 步落回 P。实际两件事在不同时点发生，
HTTP 落帧抖动 ⟹ 机位在 `[P−0.167 m, P]` 之间振荡，`reproj` 恒 4.5485 px 不再归零（§4.2.8
自己记的最后一条）。**是谁在改**：`kdx/base/model/camera.cppm::cameraSystem`（:634-651）每帧调
`applyFrameDrivenMotion` → `applyFrameDrivenDolly`（:586-601），后者按
`want(frameDolly, yawFrameIndex) − dollyApplied` 往 position/target 上叠步；`/camera` 写进来的
position 下一帧就会被再推一次。**不是**绕过它（不再写补偿位置），而是给诊断 RPC 加一枚
`frameDolly` 字段把门真正关掉：

- `kdx/rpc_schema.lua` 的 `/camera` 请求加 `frameDolly`（number）；`just reflect` 带出
  `rpc_schema_generated.cppm` / `.json` / `.md`；
- `kdx/app/subsystems/playground/subsystem_playground.cppm::rpcHandleCamera` 按 `rpc_field::camera::frameDolly` 写
  `Camera::frameDolly`（绝对 double 层，与 `camera_config_impl` 同类型）。写 0 后
  `applyFrameDrivenDolly` / `applyFrameDrivenMotion` 两处首行早退，机位再不被碰。

**装置（`/tmp/opencode/halo7_harness.py`，headless、8891 单端口串行、只按自己 Popen PID 收尸、无 pkill）**：
A 臂 `frame_dolly=0.1667 m/帧` 从 100 m 外推拉，watchdog 见 `/state.frame ≥ 599` 就发一次
`/camera {position:P, target:T, frameDolly:0}`；B 臂冷启动钉 P、`frame_dolly=0`，全程不写相机。
两臂 staging 副本里把 `ball_bounce` 的动态球 `motion="dynamic"` 改 `"static"`（源树不动），
该场景无 orbit 灯（已核对）。RPC 的 applier 在帧边界、system 链之前（
`debug_rpc_exec_impl.cppm:639-660`）⟹ 冻结当帧即生效。

**真冻结自证**（原始机位日志 `/tmp/opencode/halo7_*_cam.log`）：A 臂 `frame 599` 机位
`[5.3816,3.4629,8.0724]`（= P − 一步），`frame ≥ 601` 起**每一条** `/state` 都是
`[5.2,3.4,7.8]`，冻结后 `frame 600` 的 `restir window: reproj=0.0000px sel=8`；
B 臂全程只有 `{(5.2,3.4,7.8)}` 一个机位、`reproj=0.0000px`。
逐位：B 两独立进程 @600 sha256 前 16 位同为 **`760b91c82102c31e`**；
A 两独立进程（各自真冻结）@600 同为 **`af44db4ccabe1cc4`**。装置干净。

### 腿白：像素框与 A/B 表（frame 600，同帧同机位，一次一枚开关）

腿框 = 全分辨率 `(988,552)-(996,578)`（狐狸前腿核心，3× 放大见
`/tmp/opencode/halo7_leg_{A,B}_zoom.png`）；亮度 = 0.2126R+0.7152G+0.0722B（0..255）。
读数落 `/tmp/opencode/halo7_readings_final.txt`，裁图落 `build/kdx/screenshots/HALO7_*`。

| 档 | 腿 A | 腿 B | Δ | 判定 |
|---|---|---|---|---|
| base | 197.5 | 114.6 | **+72.36%** | 症状在 |
| `aa="off"` | 196.2 | 116.5 | +68.36% | **不是 FSR** |
| `denoise_shape=false + denoise_split_tail=false` | 177.3 | 120.9 | +46.72% | NRD 只放大一部分 |
| `rtgi.restir_history=0` | 119.3 | 114.9 | **+3.81%** | **塌陷到地板级** |
| `rtgi.di=false` | 197.5 | 114.6 | +72.36% | 无关 DI |
| `ao.mode="ssao"` | 197.5 | 114.6 | +72.36% | 无关 AO（且 GI 下 SSAO 本就无贡献）|
| `shadow.contact_shadow="off"` | 197.5 | 114.6 | +72.36% | 出厂已是 off，显式确认 |
| `shadow.contact_shadow="ss"`（反向档）| 184.1 | 94.0 | +95.93% | 两臂都变暗，非腿白来源 |

**地面亮环同口径复测**：裁 `(920,470)-(1100,620)` → 3× NEAREST → `imgqa meandiff`，
base A@600 vs B@600 = **+3.54% / 亮区 +0.26%**，与 HALO6 逐位相同（同一装置另跑一次
`HALO7_FREEZE_TRIGGER=602` 让 frame 600 的 `reproj=4.5485px sel=2`，读数仍 +3.54%）。
⟹ §4.2.8 的 +3.54% **不是**冻机位振荡伪影，真冻结装置下照样成立。
（⚠ 口径别混：全分辨率整图 meandiff 只有 +0.18%，那是被整幅地面稀释的另一把尺。）

**衰减**（A 真冻结 vs B 冷启动，同绝对帧）：腿 Δ = +72.36%(600) → +29.31%(615) →
+1.51%(660) → +0.23%(840) → −0.05%(1200)。按指数拟合半衰期约 10–12 帧，比 §4.2.6 振荡装置的
50–60 帧快得多——旧值被 0.167 m 抖动拖长了。

### 根因链（pass + 行 + 错的量）

附件链（半分辨率 700×525，腿框折算 `(494,276)-(498,289)`，`build/kdx/screenshots/HALO7_att_*`）：

| 附件 | A 亮度 | B 亮度 | Δ |
|---|---|---|---|
| `rtgi_fixed`（ReSTIR resolve）| 217.1 | 193.5 | **+12.2%** |
| `rtgi_denoise_radiance`（pack，恒等）| 217.1 | 193.5 | +12.2% |
| `rtgi_denoise_accum`（NRD temporal）| 231.1 | 191.3 | **+20.8%** |
| `rtgi_diffuse` | 229.1 | 189.0 | +21.2% |

偏置在 `rtgi_fixed` 就已经在，NRD temporal 再放大 ≈8 个点，最后经色调映射放大到 +72%。
必要且充分条件 = ReSTIR temporal 的历史复用（`restir_history=0` 把它压回 +3.81%）；
FSR / DI / AO / 接触阴影全无关（见上表）。

具体一段 = `kdx/shaders/restir_temporal.comp.slang::temporalHistoryCandidate`（:531-563）
的 `historySurfaceAt` 几何判据 + `restir_gi.slang::restirGiSameReceiverSurface`（:1052-1058）。
半分辨率信号格（`kRtgiSignalDownscale=2`）把 2×2 全像素折成一个"上一帧表面"，狐狸前腿只有
1–2 全像素宽，那一格的代表面常常是**同一只狐狸的亮躯干 / 旁边地面**：法向（阈值 0.6）、
视深（相对容差 0.1，9 m 处 = 0.9 m，大于腿长几倍）、材质（同为狐狸毛）三道判据**全部放过**。
历史 reservoir 带着为"另一个接收面"算出的 `t̂_old` 被并进来，`t_new/t̂_old` 重加权的前提
（规格 §3.2 的"同一接收面"）被破坏 ⟹ 细边上出现亮色瞬态。

**否掉的一条（带读数，不藏在报告里）**：原本怀疑深度容差过松，临时把运动档
（`push.historyWindow<=2`）的深度阈从 0.1 收到 0.02（`just reflect` + `just build` 全绿），
腿 Δ **+72.37%——几乎逐位不变**。即被接受的历史并不是"深度差很大的别的面"，而是
**深度/法向/材质都在容差内的同一只狐狸的亮部位**。补丁已还原，仓库里没有残留
（`git diff -- kdx/ 只有诊断 RPC 那一处`）。所以"收紧深度阈"不是修法。

### 未修 + 重开判据（按任务书"不许用关掉某条链冒充修复"）

`restir_history=0` 是**诊断**，不是修复：它把全场 ReSTIR 时域复用都关掉，运动帧方差按 √W
（W=8）上升、静止档也失去复用，白噪声代价不可接受。真正的修法要让"同一接收面"在半分辨率
历史里可判：① 给细几何像素存**全分辨率**历史表面（或记录 2×2 块内的多表面情况），或
② 在 `temporalHistoryCandidate` 对当前全像素逐格校验历史面并拒掉多表面块。两者都改规格
§3.2 的 reservoir 权重语义 / 新增附件，**需主 agent 拍板授权**才动。
重开判据 = 本组同口径裁图：腿框 Δ ≤ +6% 且地面亮环 ≤ +6%、静止档出厂锚
`649ede97e5f6d2f7` 不变、运动帧噪声 ×≤1.1；未达标就不结案。

**门与锚**：诊断 RPC 改动不涉及渲染路径，出厂锚 `--start-frame 64` sha256 前 16 位
**`649ede97e5f6d2f7`**（`/tmp/opencode/halo7_anchor.png`）；五步门禁逐条 RC=0
（build / test / tools-check / checks --strict / rtgi-gate-on，日志
`/tmp/opencode/halo7_gate_*.log`），`just test` 535718 断言全过。

### 收账：候选 B「同一世界点」落地（2026-11-23，债-216 结案）

**语义 = 串联拒收**（`temporalHistoryCandidate` 在法向/视深/材质三道前先加一道），不是并联：
并联是"同点直接过、否则走原三道"= 原接受的**超集**，一条 false positive 都拒不掉，腿白照旧；
只有能拒的判据才修得了"历史面带着为另一接收面算的 t̂_old 进来"。运动不靠并联放行 ——
`readTaaMotion() = prevSpin·inverse(curSpin)` 含 ΔO 补偿（`scene_data.cppm:396`），把当前面精确
搬进上一帧渲染空间后"同一表面"不变量在推拉/自旋下都成立；被拒的是 2×2 代表面换掉的块。

**阈值推导与敏感度**：`cur.pos`/`s.pos` 都是各自半分辨率块的**块左上全分辨率纹素**的世界点，
按足迹推 1 texel = `2z/f`（f≈869、z=9 m ⟹ 2.07 cm）。**该推导值实测不成立**：k=1 时腿 Δ
+72.59%（几乎逐位不动）——错面的代表点就落在同一 2×2 块内（与当前点差 ≤ 1 texel），容差 1 texel
把它整个放进来了。逐档扫描（k = texel 倍数，A@600，端口 8901/8902，其余开关全 base）：

| k | 容差 @9 m | 腿 A | 腿 Δ vs 同机位 B |
|---|---|---|---|
| 0（逐位等）/ 0.1 / 0.2 | 0 / 0.2 / 0.4 cm | 119.3 / 119.4 / 119.4 | **+3.9%（拒全部历史的地板）** |
| **0.5（采纳）** | **1.04 cm = z/f** | **121.5** | **+5.86%** |
| 1.0（最初推导值） | 2.07 cm | 198.4 | +72.59%（未修） |

取 **k=0.5 = 半个半分辨率纹素 = z/f = 一个全分辨率纹素**：这是"代表面换了一个全像素"的
语义边界 —— 块左上纹素没变（静止机位、纯抖动）时两位置逐位相同照收，代表面挪到 2×2 块里
另一个全像素就拒。k=0.2 虽然腿更干净，但 0.4 cm < fp16 深度量化 + 重投影余量，属于靠过量
拒历史压症状，不取；k=1 是原推导值但实测放行错面。敏感度证明阈值不是兜出来的：三档跨越
+3.9% → +5.86% → +72.59% 两个数量级的跳变，落在 k∈(0.5,1.0) 的窄带。

**五列读数（全部同机同命令、落盘见 `/tmp/opencode/b1k05_*` / `build/kdx/screenshots/HALO7_b1k05*`）**：
- 腿框 (988,552)-(996,578)：A=121.5 / B=114.8 → **+5.86%**（修前 +72.36%，判据 ≤+6% ✓）。
- 地面亮环（狐狸框 3× NEAREST → imgqa meandiff，原口径）：全图 **+0.69%**、亮区 **−0.08%**
  （修前 +3.54%/+0.26%，判据 ≤+6% ✓）。
- 静止帧间闪烁（`halo5_flicker.py W8 rtgi_diffuse_full`，f600..647）：p99 0.5949 / 块 max
  1.2878 / 相邻 0.1560 / 均值 41.3271 —— 与 W8 基线（`halo5_flick_W8_rtgi_diffuse_full.txt`）
  **逐项逐位相同**（静止机位代表面不变 ⟹ 不新增拒收）。
- 运动噪声（平地 x[200,500) y[800,1000) 5×5 残差 std，A@590 推拉中）：修后 0.000284 /
  修前同机同命令 0.000282 → **×1.009**（判据 ≤1.1 ✓）。
- 收敛差（A@1200 vs B@1200 狐狸裁图）：全图 **−0.01%** / 亮区 −0.00%（无新平台）。

**附件链**（半分辨率腿框 (494,276)-(498,289)，确认修在源头）：`rtgi_fixed` +12.2%→**+8.55%**
→ pack 恒等 → `rtgi_denoise_accum` +20.8%→**+8.44%** → `rtgi_diffuse` +21.2%→**+9.08%**；
偏置在 ReSTIR resolve 那一端就已经被压掉，不是末端 NRD/色调映射的账。

**确定性 / 门 / 锚**：A 两独立进程 @600 sha `9b42fefe…`、B 两独立进程 `51271bd9…` 各自逐位同；
五步门禁逐条 RC=0（日志 `/tmp/opencode/b1_gate_*.log`），test **535718** 断言全过，`imgqa selftest`
0 失败；出厂锚 `--start-frame 64` **`649ede97e5f6d2f7`** 逐位不变。候选 A（全分辨率历史面副本）
**未上**：候选 B 已达标，按任务书"B 不达标才上 A"，不付那两枚全分辨率纹理的显存/带宽。
唯一的渲染改动 = `restir_temporal.comp.slang` 加一道判据 + `just reflect` 的 manifest SHA；
无新 binding / 契约 / 附件。

### 动画 / 运动刚体代价（2026-11-23 补测，判据：相邻帧差上升 ≤ 10%）

**风险**：串联判据比的是"`cur.pos` 经 `readTaaMotion()` 搬进上一帧空间"与 `s.pos` 的世界距离，
而 `readTaaMotion()` 只含相机 + 场景自旋、**不含物体自身运动**。会动的对象天然差一个"这一帧走了
多远"：Walk ≈ 1 cm/帧（贴在 1 cm 容差边界）、物理球远大于它 ⟹ 历史可能被全拒 = 把腿白换成角色
身上的 GI 噪声。必须量完再算结案。

**装置**：一次性脚本 halo7_movcost_capture.py（在 /tmp/opencode 下，端口 8911–8914、headless、只按自己 PID 收尸），
`rtgi_diffuse_full` + `object_id` 两张附件各一次 48 帧 burst、**同绝对帧同机位同场景**；
修前 = `kRestirHistorySamePointTexels=1e9`（判据恒不触发的等价代理，腿框 A=197.5 与提交前逐位同），
修后 = k=0.5。统计 = 一次性脚本 halo7_movcost_analyze.py，口径照 halo5_flicker.py（bytes 域 Rec.709 luma），
"掩膜内" = object_id 选目标 id（狐狸 id=1 / 动态球 id=2），相邻帧差取相邻两帧掩膜交集、
p99/块 max 取全序列掩膜交集。落盘 `build/kdx/screenshots/MOVCOST_{pre,post}_*`。

| 组（静止机位） | 相邻帧 mean\|Δ\| 修前→修后 | 上升 | p99 修前→修后 | 块 max 修前→修后 |
|---|---|---|---|---|
| `anim_fox` + Walk（frame_driven，逐帧掩膜 IoU=1.0） | 6.1558 → 6.0280 | **−2.1%** | 31.53→30.91 | 23.17→22.63 |
| `rigid_fox`（1 cm/帧刚性平移，掩膜 IoU=1.0） | 5.8278 → 5.6770 | **−2.6%** | 23.88→23.17 | 20.00→19.12 |
| `ball_bounce` 保留 dynamic 球（固定轨迹框 x[570,710] y[180,450]） | 4.2125 → 4.4548 | **+5.8%** | 57.59→56.98 | 46.78→47.37 |

**结论：可接受，不需要修**。三组相邻帧差全部未上升超过 10%（两组反而略降）；p99 / 块 max 同向。
`anim_fox` / `rigid_fox` 两臂 object_id 掩膜逐帧 **IoU=1.0000**（帧驱动 ⟹ 同帧同姿态），对照无条件
成立。

**必须如实记的两件事**：
1. **运动对象的 ReSTIR 历史事实上被全拒**。`restir_history=0` 阴性对照（日志 `sel=0` 证实在效）：
   狐狸相邻帧差 6.0277 / 球 4.1354，与修后 6.0280 / 4.4548 同档 —— 判据对自运动对象等价于关历史，
   正是本条要防的形态。但**代价实测为负**：狐狸掩膜内 5×5 残差 std 5.3333→5.0171（rh0 5.0036），
   空间噪声也略降 —— 旧历史带的是为上一帧姿态算的过期样本（ghosting），拒掉比留着更干净。
   这不是"按下一个又浮一个"，但**行为变化**要记账：自运动对象不再吃 ReSTIR 时域复用。
2. **球那组有装置口径限制**：物理球走墙钟 `dt`（非帧驱动），两臂同绝对帧的球位不同（object_id
   掩膜 IoU 仅 0.26–0.68），且 `adj` 被球的轮廓位移主导 —— 阴性对照 rh0 的球 adj 4.1354 反而低于
   修前 4.2125，证明这把尺对球不敏感。所以 +5.8% 不能全归因于历史拒收；用更灵敏的球框 5×5 残差
   std 复量：修前 5.9347 / 修后 5.8955 / rh0 5.9056 —— 三者同档，**无可见代价**。两组口径都报，
   不挑好看的那把。

**若将来要保留运动对象的历史（本次不落地，仅记方向）**：① 把逐物体/骨骼速度接进判据 —— 现成的
`velocity.object_motion`（债-212）有上一帧矩阵 + `velocity_skinned` prepass，但本 pass 当前**没有**
velocity binding，需新增附件 + `just reflect`，且该门默认关（开 = 多一次 prepass + 全分辨率速度
附件），代价明确；② 条件式判据（只在法向/深度贴近但世界点远离时拒）—— 半分辨率代表点把错面折进
同一 2×2 块后世界点也贴着（见上面 k=1 失效读数），这个特征在半分辨率上分不出来，此路已堵。
当前选择 = 接受该代价并显式记账：自运动对象的 GI 历史寿命下降，换细边无 ghosting。

### 4.2.10 债-212 复核：单/双 draw 与 slot 变量的分野、真根因（2026-11-24）

**为什么重开**：§4.2.4 那句「6373 px / 8.39 px ⟹ 已修」在自己落盘的产物上复现不出来
（moving=0、与门关臂逐字节同）。账实不符必须查到「哪个 pass、哪一行、错的量」。

**证据 → 判定（逐条，证据先给，判定后给）**：

1. **静态对账（不跑引擎）**：`spirv-dis model.mesh.spv` 与 `velocity_skinned.mesh.spv` 的 Binding
   清单逐项同号同 stride（objectDraw 26 / vertex 0 / objectSkin 58 / palette 59 / objectMvp 25，
   ObjectDraw 52B、ObjectSkin 16B、ObjectMatrix 64B）；后者多 60/61 与 sceneTaa 30。
   `addVelocitySkinnedEntries` 复制原条目 bindings 后只追加 60/61，未覆盖任何既有 extra 槽
   （最大 extra = 56）。⟹ **判定：不是克隆映射错位**。
2. **单/双 draw 与 slot 两个变量分离**（C++ 临时诊断门，env `KDX_DIAG212_MODE`，交付前已删）：
   同一真实 frag 下，`single` / `double`（每合格 draw 发两条）/ `slot0`（push objectIndex 改 0）/
   `slot0double` / `none`（零 draw）五臂，球掩膜中位速度全部 0.00005 px、max|v| 0.0002 px，
   逐位同。⟹ **判定：两个变量都不是分野**；上一轮「marker + 两条 draw 才出现」是把
   「draw 数」和「采样帧是否真的动了」混在了一起（见 3–4）。
3. **frag 中间值探针**（临时把 frag 改成写 `prevClip.w` 与 `(prevUv−baseUv)/texel.y`）：
   采到写入的那次，球掩膜 `prevClip.w` 中位 8.875 > 0、`vj.y` ≈ −2.68 px、B=1 ⟹
   **判定：mesh 的 prevClip、binding 60/61 对象矩阵表、depth EQUAL 与 frag 算法都正常**。
4. **复现性试验（决定性）**：同一探针二进制、同一 frame 64 连跑三次：一次中位 −2.90 px、
   两次 0.00005 px。逐帧 draw 日志给出分野：`VDRAW inv=60 slot=1 moved=true`、
   `inv=61..63 moved=false`、`inv=64 moved=true` —— **约 1/4 帧发 draw**。
   ⟹ **判定：根因在激励的时基，不在渲染链**。
5. **根因链（pass + 行 + 错的量）**：pass = `velocity_skinned` prepass；行 =
   `kdx/frame/ecs/ecs_impl.cppm:173` 调 `snapshotMovedObjects`（上游 `physics_scene.cppm:72` 的
   `dtSeconds` 只是本帧墙钟间隔）；错的量 = **用「本帧物理有没有跨过固定步」决定「本帧物体是否
   动了」**。**机制**：物理内部把墙钟 dt 累积成 `kPhysicsFixedStep`（1/60 s）的整数倍再交给
   Jolt，每帧最多追 4 步，且**不做位姿插值**（当时的 `kdx/base/physics/physics.cppm` /
   `physics_scene.cppm`；T1b-1 起调度归 `sim_clock`，QA deterministic 档 1 步/帧）；
   本机帧耗时 ~3.5 ms ⟹ 累积器约每 4–5 帧才跨过一步，
   只有跨步帧写回 `tf.absolute`。**观测**：第 4 条那条逐帧 `VDRAW` 日志里 `moved=true` 呈
   **约 1/4 帧一次**的周期（不是「每帧 dt=0」——3.5 ms 帧的毫秒差是 3~4，不会是 0）。
   ⟹ 非跨步帧 `moved[1]=0` ⟹ `replayVelocitySkinnedPass:197` 合法跳过该 draw
   ⟹ 该帧速度附件里球像素只有全屏 pass 的相机值（≈0）。**代码行为正确；错的是把「某个非跨步帧
   读到 0」当成「prepass 没实现」，以及用一个非确定激励做逐位/闭式验收。**
6. **修的形态**：**不改渲染代码、不上刚性专用入口**。退路（`velocity_rigid.mesh/frag` 只读对象
   矩阵表）在诊断点 1–3 已收敛后被排除：现有 `velocity_skinned` 管线对 jointCount=0 走
   `skinVertex` 恒等早退，同一条管线已正确产出刚体速度（上面两相位读数）。修复落在验收装置：
   新增帧号驱动的 `configs/scenes/velocity_rigid_{up,down}.lua`，读数见 §4.2.4。
7. **可见后果（③）—— 反事实臂未取得，本批不下可见性结论**：
   - 反事实臂（`velocity_rigid_up` + `velocity.object_motion=false`，球照动、只是速度附件为零）
     **未取得**：`aa="fsr" + object_motion=false` 在本机触发既有的 FSR 深度附件布局漂移
     （`vkrenderer_offgraph.cppm:383`，VVL layout 3/5 不符），图像不可比。
   - 已测的 `velocity_rigid_static`（球静止在 y=5）只能作「prepass 零 draw 时 FSR 仍正常出图」的
     **健全性对照**，**不能**作为「缺速度的可见性」证据：它与运动球连几何位移都不同，
     先前量到的 wake 带 0.776 vs 0.395 是「静止球 vs 运动球」的差，不是「零速度 vs 有速度」的差。
   - 因此本批对「缺速度是否肉眼可见」**不下结论**；债-212 的结案依据是 §4.2.4 那段
     **速度附件对闭式 oracle** 的读数（那段成立），不是可见性。
8. **临时诊断的处置**：所有 `DIAG212` 代码、探针 frag、env 门在交付前全部删除/`just reflect`
   还原；仓库只留三份确定性场景档与本文档更正。诊断证据落 `/tmp/opencode/t212_*.log/json`
   与 `build/kdx/.t212*/`。

### 4.2.11 三卡 NVIDIA 复测：wallhalo 机位推拉时墙面散落光晕（2026-11-24，只测量未改渲染）

**背景**：用户在三卡机（RTX 5090 + Arc Pro B50 + Raphael iGPU）窗口/HDR 下报「直接往前推摄像机，
墙上出现散落的光晕」。新机位入 `kBistroCams`：`wallhalo = pos(57.108686, 8.618424, 35.591082)
target(5.907354, 4.988186, 16.528036) fov 45`（`tools/imgqa/temporal_residual.h`）。

**装置（全离屏，不动屏幕）**：交付配置 + `frame_dolly = 0.1666667 m/帧`（≈10 m/s@60fps），
`/shot --start-frame 40` 采动态帧；静止参考 = 同一位姿、`frame_dolly=0`、从第 0 帧跑到第 40 帧
的图。两图位姿逐位相同（fps/off，无 TAA 抖动），差值只剩时域历史。指标 = 逐像素 RGB 最大
差（LSB）。

| 臂（N=40，推进 6.67 m） | mean\|Δ\| | >8 LSB 像素 | p99 | max |
|---|---:|---:|---:|---:|
| 当前默认（运动窗 2） | **3.00** | **54,880** | 24 | 82 |
| `restir_history=0`（k4n） | 0.69 | 753 | 3 | 63 |
| `restir_history=1` | **1.23** | **998** | 5 | 93 |
| `restir=false` + `denoise_shape=false` + `denoise_split_tail=false`（旧 EMA 尾） | 1.01 | 16,701 | 12 | 66 |
| `denoise_split_tail=false`（其余默认） | 3.99 | 87,761 | 33 | 218 |

**判定**：残余来源 = **ReSTIR temporal history 复用**（`restir_history=0` 塌到地板；关 ReSTIR
换旧 EMA 尾降 2.9×）。**不是** NRD split tail（关它反而更差）、不是狐狸白脚候选 B 引入的回归
——候选 B 修的是「2×2 代表面换面」，墙面是连续表面，同点判据正确放行；剩下的是 reservoir
历史本身的运动偏差。`rtgi-dolly`（jump-settle）本机位 A/A 全绿，但它的动态行在 dwell 之后采，
抓不到连续运动；本表用 frame_dolly 才是对的口径。

**候选（本批不落）**：全局运动窗 2→1 在本机位把残差降 **2.4×**，同次 `rtgi-dolly` 的
全屏 spN 5.2304（rh1） vs 5.2401（rh2）不升、边缘 spN 29.5595 vs 29.5599 不升。但用户拍板
**不直接改全局默认**（怕按下葫芦浮起瓢；昨天刚在程序化场景测了骨骼动画/物理）。下一步 =
先在 `anim_fox` / `ball_bounce` / `rigid_fox` 同一装置上补读数；若全局不可取，改成**逐像素**
运动窗（用每像素重投影位移选 1/2，而不是全帧一个 `reprojectionPx`），把改动限制在真正动的
像素上。

**产物**：`/tmp/opencode/halo_f*.png`、`halo_true_static*.png`、`halo_rh0_*` / `halo_rh1_*`、
`/tmp/opencode/halo_dolly*`；本机离屏走 `just smoke`（NVIDIA surface-less）。复现：
`just shot --config-base <把 wallhalo 机位写进 scenes/bistro_exterior.lua 的副本>
--start-frame 40 --set 'camera:frame_dolly=0.1666667'`。

### 4.2.12 wallhalo 速度扫描 + 逐像素运动窗原型（2026-11-24，未落渲染）

**速度扫描**（固定 wallhalo 机位、第 40 帧；动态 = `frame_dolly=d`，静止 = 同一位姿第 40 帧；
逐像素 RGB 最大差 LSB）：

| 每帧位移 m | ≈px/帧@55m | mean\|Δ\| | >8 LSB | p99 | max |
|---:|---:|---:|---:|---:|---:|
| 0.005 | 0.08 | 0.87 | 1,464 | 4 | 64 |
| 0.02 | 0.32 | 1.24 | 4,454 | 6 | 207 |
| 0.05 | 0.79 | 1.55 | 3,520 | 6 | 77 |
| 0.10 | 1.59 | 1.97 | 18,932 | 12 | 68 |
| 0.166667 | 2.65 | **3.00** | **54,880** | 24 | 82 |
| 0.333333 | 5.30 | **11.85** | **203,953** | 125 | 187 |
| 0.666667 | 10.60 | 3.14 | 46,743 | 40 | 187 |

（0.667 档 mean 回落是换了取景内容，不能读成「更快更好」；0.333 档的 diff 图是成片亮斑。）
0.333 档的历史消融：`restir_history=1` → mean 3.05 / >8 70,819；`=0` → **0.70 / 698**。
高速档 1 帧历史也不够，但历史仍是唯一源头。

**逐像素启发式（screen + depth；已落工作树、未提交）**：每个像素两路输入，任一成立就把
M 上限压到 1，否则用 `push.historyWindow`（静止 = 8）：

- 屏幕项：`|prevUv − curGpix 全分辨率中心 uv| · fullSize ≥ 0.25 px`
- 深度项：`|prevViewDepth − cur0.viewDepth| / cur0.viewDepth ≥ 0.002`（0.2%）

🔴 参考 uv 必须用 `curGpix` 的全分辨率中心（与 `samePointTol` 同源），不能用半分辨率像素
中心——后者差约 0.5 全像素，静止机位会误开窗、静态锚漂（实测 `f90b1ab8…`；修正后精确帧 60
与默认逐位相同 `1f451ec5…`）。

**为什么必须是两路**（用户第二次报障机位 `wallhalo2 = pos(-8.483521,7.982813,6.138264)
target(-25.019378,8.910489,-10.124473)`）：屏幕项 1 px 时 halo2 只从 9.62 降到 5.11；
把屏幕阈值降到 0.25 px 也只到 2.55；加深度项（0.2%）才到 **1.47**。中心像素屏幕位移
小但 `ΔviewZ/viewZ ≈ 0.7%`，只看屏幕位移就是「用全局参数思维做逐像素」。

| 机位 / 每帧位移 | 默认 mean / >8 | 启发式 mean / >8 | 默认 p99 | 启发式 p99 |
|---|---:|---:|---:|---:|
| wallhalo 0.05 | 1.55 / 3,520 | **1.26 / 2,108** | 6 | 5 |
| wallhalo 0.166667 | 3.00 / 54,880 | **1.56 / 2,514** | 24 | **6** |
| wallhalo 0.333333 | 11.85 / 203,953 | **3.36 / 72,726** | 125 | **21** |
| **wallhalo2 0.166667** | **9.62 / 181,840** | **1.47 / 3,287** | 120 | **7** |

halo2 的全局 `restir_history=1` 只作**诊断下界**：1.24 / 2,118 / p99 6；它把静止像素历史
也压到 1，静态锚会变，所以不是候选。启发式在 halo2 的平坦区高频噪声代理与全局 rh1 **完全相同**
（flatHpStd 9.222 / mean 118.340 / p95 186；默认 9.984 / 126.291 / 216），wallhalo 也下降
（0.1667：6.491 vs 6.563；0.333：5.730 vs 6.095），没有拿噪声换光晕。

**自运动对象透明性**：`anim_fox`（Walk、帧驱动）与 `rigid_fox`（1 cm/帧刚体）第 64/65 帧
逐位比较，启发式与默认构建 **全图 0 像素差**（moving 物体历史本来就被同点判据拒收，
逐像素窗不触碰）。`ball_bounce` 是墙钟物理，跨构建不可确定性 A/B；等债-217 的帧驱动物理
落地后再补。

**状态**：启发式已落工作树（未提交），`just gates` 六步全绿。⚠ `just shot --frames 8` 的
**落帧**会随墙钟漂，静态锚若要逐位请用 `--start-frame`：本机 `--frames 8` 与
`--start-frame 60` 的静态图本来就不是同一张（不是本刀引入的）。

## 4.3 D 批收尾（2026-11-24，本批只做三件事）

用户拍板 D 批到此收尾。本批范围 = ① `velocity.object_motion` 默认语义「由 aa 蕴含」；
② 有运动蒙皮对象的 prepass 成本读数；③ `attachment-stats` 进 `just` 门禁。
**不做**透明段 / morph（顶点动画）/ 多骨骼资产，理由与重开条件见 §4.3.4。

### 4.3.1 ① 门默认语义：未显式配置 = 由 aa 蕴含

- 写入位置：`kdx/base/config/runtime_config_impl.cppm` 的 `readVelocityBlock` 只用
  `LuaValue::get_type() == LuaType::Boolean` 认「显式配置」，缺块 / 缺键 / 类型不匹配一律记作
  未配置；`deriveVelocityObjectMotion` 是唯一派生点（先例 = `deriveVelocityField` 的 aa 蕴含），
  未配置时 `velocityObjectMotion = aaWantsFsr()`。显式 true/false 仍然赢，A/B 臂能在 fsr 下关。
- 启动日志（每次启动恰好一行，落地在 `loadRuntimeConfig`）：
  `velocity.object_motion 生效值 = true/false（来源 = 配置/aa 蕴含）`。
  配置里写了而没人读的形态因此不可能静默：来源会当场印出来。
- `configs/runtime.lua` 写 `velocity = { object_motion = nil }`：Lua 语义等于缺键（交给 aa），
  但保留键行让 `tools/smoke.py --set runtime:velocity.object_motion=true/false` 的 `patch_lua`
  仍能命中（它要求键行恰好一次）。默认 aa=off ⟹ 门关 ⟹ 零分配零命令。
- 语义判据（同机同构建，落盘 `/tmp/opencode/d_sem_*_engine.log`）：

| 臂 | 生效值 / 来源 | 现场 |
|---|---|---|
| 出厂 aa=off | false / aa 蕴含 | `--start-frame 64` 锚 `649ede97e5f6d2f7` 逐位不变（`build/kdx/screenshots/anchor_d3_final.png`）；smoke errors=0 |
| aa=fsr（不写键） | true / aa 蕴含 | `velocity: 上一帧历史 buffer 393344B`（palette 131136 + matrix 262208）+ `clone[velocity_skinned]: 312 条管线克隆`；smoke errors=0 |
| aa=fsr + 显式 false | false / 配置 | 历史 buffer 日志消失；撞既有 债-213 深度布局漂移（22 条 error，已知，与本条无关） |

- 测试：`tests/test_scene_config.cppm` 新增 7 臂（缺键 off / fsr 蕴含 / taa 不蕴含 /
  显式 false 压 fsr / 显式 true 压 off / denoise_shape 不得顺带开 / 类型不匹配回落），
  变异红线写在用例头：删派生或改成恒 false → 蕴含臂红；改成无条件 aaWantsFsr → 显式臂红。

### 4.3.2 ② 成本读数（有运动蒙皮对象，同机同构建同机位同帧区间）

量具 = `just cpu --arms velocity-motion-on,velocity-motion-off --repeat 3`
（两臂新增在 `tools/cpu_baseline.py`，anim_fox + `animation.enabled/frame_driven=true` +
aa=fsr + 1400×1050 + no_vvl，只差一枚显式 `velocity.object_motion`）。
设备 = AMD Radeon 8060S / RADV STRIX_HALO；窗口 120 帧 / 热身 40 帧；读数落
`/tmp/opencode/d_velocity_cost.json` 与 `.log`，原始 stats 落 `build/kdx/profiles/stats_*.json`。

| 指标（3 次 repeat 的中位） | 门开 | 门关 | Δ（开−关） | 噪声带（开 / 关，spread） |
|---|---|---|---|---|
| frame p50 ms | 4.325 | 4.372 | **−0.047（开反而快 1.07%）** | 0.052 / 0.170（关臂带内不可 A/B） |
| frame p95 ms | 8.210 | 8.218 | −0.008（−0.10%） | 0.419 / 0.349 |
| cpu.record ms | 4.309 | 4.374 | −0.065（−1.49%） | 0.083 / 0.123 |
| gpu.frame ms | 4.256 | 4.233 | +0.023（+0.54%） | 0.061 / 0.033 |
| draw.count | 17 | 16 | **+1（prepass 那一条）** | 恒定 |
| vkcmd.count | 411 | 381 | +30 | 恒定 |
| `gpu:velocity_skinned` | 0.007 ms | 不存在 | 0.16% of frame | — |
| `cpu:velocity_skinned` | 0.004 ms | 不存在 | 0.09% of frame | — |
| `cpu:drawFrame.staging` | 0.016 ms | 0.007 ms | +0.009 ms（0.21% of frame，含 384 KiB 快照写 + copy 录制） | — |

判据与归因：可归因增量 ≈ 0.007（prepass GPU）+ 0.004（prepass CPU 录制）+ 0.009（staging/copy）
≈ **0.020 ms ≈ 0.46% 帧时**，各分量都 <1% 且不落在可 A/B 的窗口里；frame p50 那个 −1.07%
是**反向且被噪声盖住**的（关臂 spread 0.170 ms > 0.047 ms），不是门开更快的结论。
关臂另有 280 条 债-213 引擎侧 error（no_vvl 也照出，来自 `vkrenderer_offgraph.cppm:383`，
不是 VVL 日志），并少一次 tonemap depth sampleRead 布局转换——差值里含这枚既有副作用。
本批**不预设「应该很小」**：按实测 zone 拆，若真要归因，复制/快照（0.009 ms）比 prepass
的 draw（0.007 GPU + 0.004 CPU）略大，瓶颈在复制一侧，但两者都小于同会话噪声带。

### 4.3.3 ③ `velocity-check` 进门禁

- 新增 `tools/velocity_check.py` + Justfile 配方 `velocity-check`：确定性激励
  `velocity_rigid_up`（不显式写 object_motion，aa=fsr 蕴含开）、两个 headless 进程分别钉帧 64
  取 `/readback` 的 velocity raw 与 `/shotburst` 的 object_id（同一 endpoint 的绝对帧锚已过就
  409 拒、两 endpoint 互斥，所以必须两进程；帧号驱动保证跨进程同帧逐位同）；量具只认
  `imgqa attachment-stats --vel … --mask … --mask-id 2 --json …` 的 medY。
  （T1b-2a 后 `/readback` 的 `manifest.json` 另带 `stepIndex` + `simHash` 两字段，
  帧锚 64 那次读到 `64` / `68af6e83b2314822`（补 range/ambient 后同帧为
  `d0aba5a6344fe4a2`，摘要口径扩充所致）；字段只进文件、不进 RPC 回包，
  本门的 medY 判据与历史读数一字未改，详见 `docs/确定性_讨论稿.md` §T1b-2a。）
- **判据不是「跑通就算过」**：期望值取同帧 `MOVED_ORACLE step=64 slot=1` 的闭式（T1b-1 起
  `stepIndex` 是激励的唯一自变量；QA deterministic 档 1 步/帧，与旧 `frame=64` 读数逐位一致）
  `vy = dUv.y·H + (cCur.y − cPrev.y)`（H=720），PASS 条件 = |medY − vy| ≤ **0.98 px**，
  包络出处 §4.2.4（球视深 z∈[9.2,10.2] m、f=869.12 px、Δ≈0.125 m/帧的全视深跨度）。
- 实测（`/tmp/opencode/d_velocity_check_final.log`）：maskPx=6963 / validPx=6963，
  medY=**+13.687500 px**，oracle=**+12.810331 px**，|Δvy|=**0.877169 px ≤ 0.98 px ⟹ PASS（rc=0）**。
  变异验证：临时把门改显式 false → 无 `MOVED_ORACLE`、rc=2 FAIL；还原后重跑 PASS。
- 接线：`just gates` 从五步变**六步**，追加在 `checks --strict` 之后（build → test →
  tools-check → checks --strict → rtgi-gate-on → velocity-check），每步仍逐条取退出码。
  `just checks --strict` 0 警告。

### 4.3.4 明确不做（本批边界，含重开条件）

| 不做 | 理由（不是「还没来得及」） | 重开条件 |
|---|---|---|
| 透明段（alpha-blend 骨骼资产） | alphablend 骨骼资产极少见；现有 prepass 靠 depth EQUAL 选「唯一可见的蒙皮像素」，半透明没有唯一可见深度，要写成 OIT 式的多段累积已超出本批成本 | 仓库出现 alphablend 骨骼资产，且用户在窗口里看到它拖影 |
| morph / 顶点动画 | 当前资产管线没有 morph target / 顶点动画数据，没有可测激励；为一个不存在的资产写 prepass 分支 = 制造永不被测的路径 | 资产管线接入 morph/顶点动画，且该资产需要 TAA/FSR 时域抗锯齿 |
| 多骨骼资产 | 仓里只有 Fox（24 关节一套），单资产已把「上一帧调色板 + 对象矩阵」这条链验到底；多资产的增量只是槽位映射，不是新机制 | 引入第二套带骨骼资产并出现拖影，或槽位映射在真实多资产下翻车 |

## 5. 顺序、门与停止条件

- **I**：先量 I-A（timeline）与 I-B（双 fence）的成本；≤3% 采纳单飞；否则做 I-C spike。
  I 批的产物必须包含“哪些 host 写单份 buffer 被改道”的清单，不允许只改 DI 灯就宣布修完。
- **194**：I 绿后再动；默认关，Basic 逐位锚先立。
- **D**：194 之后；依赖上一帧 palette/矩阵环，不能提前。
- 每批收尾跑 `just gates`（**六步**逐条取退出码：build → test → tools-check → checks --strict →
  rtgi-gate-on → velocity-check；末尾两步见 §4.3.3）；不把“新增的门不在 gates 里”当默认。
- **停止条件**：I-A 成本 >10% 且 I-C 的描述符方案需要重写全部管线映射 → 停，回到用户裁决；
  194 的标准语义拿不到/许可证不清 → 停，不猜；D 的速度 prepass 与现有全屏 pass 顺序冲突
  且不能靠深度 EQUAL 收口 → 停，先改顺序设计。

## 6. 实现位置（下一批开工时直接按这里找）

- 帧时序 / fence / submit：`kdx/frame/renderer/frame_session.cppm` / `kdx/frame/renderer/frame_session_impl.cppm` /
  `kdx/frame/renderer/vkrenderer_passrec.cppm`。
- 单份资源：`kdx/scene/scene_runtime/scene_data.cppm`（scene data buffer）、`kdx/gfx/backends/rt_assembly*.cppm`
  （主 TLAS / previous ring / 动态 BLAS）、`kdx/gfx/resources/vkresources_di_lights.cppm`（DI 灯）、
  `kdx/frame/renderer/vkrenderer_scene_staging.cppm`（每帧 staging 写）。
- 同步账：`kdx/gfx/sync/offgraph_sync*.cppm`（新边/门必须进 `expectedPerFrame`）。
- 194：`kdx/frame/rtgi_di*` + `kdx/shaders/rtgi_di_*` + `docs/restir_di_plan.md`。
- D：`kdx/base/render_math/velocity_field.cppm`（CPU 闭式，无设备可单测）/ `kdx/shaders/velocity.frag.slang` /
  `kdx/frame/ecs/ecs_impl.cppm`（animationSystem 每帧重填 palette）/ `kdx/scene/scene_runtime/render_list_impl.cppm` /
  `kdx/scene/scene_runtime/frame_draw_list.cppm` / `kdx/shaders/skinning.slang`（binding 58/59 调色板表）。
  速度 pass 的图侧声明由 `planVelocity` 落图（`kdx/scene/render_graph/render_graph_feature_compiler_plans.cppm`，
  state="velocity" 全屏），名字契约在 `kdx/scene/render_graph/render_graph_contracts.cppm` 的
  `kVelocityName`/`kVelocityPassName`。
- 实测入口：`just cpu`（CPU 分布）、`just smoke` / `just shot --start-frame`（帧锚）、
  `imgqa diffstruct` / `just imgqa ssim`（图像）、`/readback`（raw 附件）。