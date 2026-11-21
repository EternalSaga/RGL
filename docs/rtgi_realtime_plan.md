# RTGI 实时路径（形式 2）：设计与落地状态

> **状态**：`现行（实现中）`（2026-11-05 立；同日 trace / 时域 / 去噪三刀落地，门默认关）。
> 上游：`docs/rtgi_plan.md` §8（三种写法），`docs/compute_调研.md` §2 / §6 D1（compute
> 进入渲染图的挂账与触发条件），`docs/rtgi_gt_参考路径追踪.md` §5.5（表面探针读数、已有
> 仪器、离线 bin 的五条前置约束）。
>
> 前半（§0–§4）是设计与图扩展，后半（§5–§7）是**已落地状态 + 读数 + 下一刀**。
> 读当前实现先看 §5/§6；读设计理由看 §0–§4。

## 0. 结论

1. **当前烘焙逻辑不能逐帧跑**，但它不是全部作废。可复用的是加速结构、命中着色、世界空间探针场
   （作为时域历史修复的先验）、以及 GT 参考通路；不能复用的是「每枚探针 1024 条射线、一次算完、
   结果存成 SH9」这套调度与数据形态。
2. 实时路径的数据产品是**半分辨率、逐像素的累积信号**：每帧每像素 1–2 条射线，先时域累积，
   再空间去噪，最后**全分辨率联合双边上采样**（2026-11-05 落地；消费者采 `rtgi_diffuse_full`）。
   它和现在的 SH9 探针场是两种东西，不能互相替代。
3. 它作为渲染图的节点存在。第一刀已落地：`RgPassKind::compute` + 图像 storage 读写 +
   `ComputeRegistry` + 执行器 dispatch 分支（2026-11-05）。`docs/compute_调研.md` §6 D1 里
   「执行器分发明确不做」那句是当时的**推迟**，推迟条件（形式 2/3 开工）已成立；**barrier
   发射权仍未交给图**（plan-only 不变，buffer 侧仍走模块）。
4. 图的扩展量是有限的，而且大部分机器已经在了：半分辨率附件（SSR 已有）、跨帧历史附件（TAA 已有）、
   渲染目标缓存跨 resize 的稳定槽号（已有）、`makeMappedCompute` 与描述符堆（已有）、
   逐 pass GPU 计时（已有）。当时真正缺的三样——compute 档、图像 storage 用法、compute 条的
   录制入口——**2026-11-05 都已落地**（见 §3.2 / §6）。
5. **先测吞吐，再写全链（已测）**。现在烘焙的射线吞吐（约 4–8 M ray/s）不能外推到实时形状：
   烘焙是「少量线程、每线程 1024 条串行射线」，实时是「每像素一个线程、1–2 条射线」。
   两者并行度差几个量级。第一刀 = 半分辨率 1 spp 的单 pass 吞吐测量，实测 **0.594 ms**
   （后来 trace pass 的 p50 0.609–0.618 ms），是链内大头；后续链按目标帧率口径展开（不设固定
ms 预算，见 §5）。

## 1. 当前烘焙能复用什么

| 能力 | 现状 | 实时路径怎么办 |
|---|---|---|
| TLAS / BLAS 生命周期 | 启动建一次，实例表可由 CPU 直写 | **原样复用**。⚠ **当前 trace 仍用启动期 TLAS**：动态实例进 TLAS 尚未落地（`docs/rtgi_plan.md` §8.1 钩子 1 的下一步），所以"动态参与"目前只是目标语义 |
| 命中着色（实例色、天空表、alpha-test） | `rgl/shaders/rtgi_probe_grid.comp.slang` 里按射线累加 | 实时 trace 目前只**复用颜色表/天空表**；命中着色尚未抽成可 import 的公共函数（探针烘焙与 GT 各一份，待还） |
| 世界空间探针场（体 / 表面） | 体网格 = **当前出厂 GI 的消费源**（`rtgi.enabled` 默认 on）；表面探针 = 门默认关的离线臂 | 体网格是历史修复的先验候选（**尚未接**）；不作为逐帧计算的主体 |
| GT 参考（`rtgi.direct_gt`） | 逐像素真值渲染，已有 2AFC 与辐照度域对照 | **原样当验收对岸**。实时结果的收敛值要和它比，而不是和探针场比 |
| 每探针 1024 条射线的调度 | 一次性、SH9、CPU 读回 | **不复用**。实时是每帧少量样本、结果留在显存、不读回 |
| SH9 表示 | 每探针 9 系数 | **不复用**。逐像素存 RGB 辐照度即可；去噪域里不需要 SH |

## 2. 数据流与 pass 表

逐像素实时 GI 的量是**接收点的入射辐照度 E**（不是出射颜色）。这正好是现在 `rtgiIrradiance`
返回的量，所以合成公式不用改：`color += E / π · albedo · (1 − metallic)`。

⚠ **trace 的输出口径（已落地）**：余弦加权 1 spp 的无偏估计量是 `E = π · mean(L)`，trace
直接把沿射线的辐亮度 `L` 写进 `rtgi_signal`（`a=1` 表面、`a=0` 天空）；temporal 累积的也是
`L`；**π 的唯一乘处在消费者 `rtgi.slang::rtgiIrradiance` 的实时分支**。两处只能选一处，不许
两边各乘一次。实测（bistro、同机位、8-bit 字节域）：删 π 时实时/探针亮度比从 0.9613 掉到
0.8641、π 乘两次升到 1.1138——判据是**方向 + 幅度**，不是等于某个闭式因子（出图过 ACES+sRGB）。

用户列的六步在「只有漫反射 GI」这个范围里这样对应：

| 用户说的步骤 | 在本设计里的形态 |
|---|---|
| demodulate | **不是单独一个 pass**。只要时域缓冲里存的是 E、不是乘过接收体 albedo 的颜色，这一步就成立；合成时才乘 albedo。将来加镜面 GI 才需要拆成 diffuse/specular 两路 |
| temporal | 重投影 + 指数累积，输出累积 E 与历史长度 |
| history-fix | 历史长度低（新露出、遮挡变化）的像素，用邻域有效历史 + 世界空间探针场补一个初值 |
| variance | 从时域累积的一阶/二阶矩算逐像素方差 |
| atrous | 边缘感知的小波滤波，3–5 轮，步长逐轮加倍；深度/法向/方差做边缘停 |
| upsample | 半分辨率 → 全分辨率，联合双边上采样（深度/法向引导），写 `rtgi_diffuse` |

建议的图节点（名字是建议值，落地时以常量为准）：

| pass | 种类 | 分辨率 | 读 | 写 | 跨帧历史 |
|---|---|---|---|---|---|
| `rtgi_trace` | compute | 1/2 | depth、gbuffer_normal、scene data、TLAS | `rtgi_signal`（rgb=E，a=命中距离） | 否 |
| `rtgi_temporal` | compute | 1/2 | signal、depth、normal、`hist_acc`、`hist_mom`、`hist_depth` | `rtgi_acc`（rgb=E，a=历史长度）、`rtgi_mom`（rg=E²,权重） | 读历史 |
| `rtgi_history_fix` | compute | 1/2 | acc、mom、depth、normal、探针场（9 张 3D 纹理） | `rtgi_fixed_acc`、`rtgi_fixed_mom` | 否 |
| `rtgi_variance` | compute | 1/2 | fixed_mom | `rtgi_variance`（r16f） | 否 |
| `rtgi_atrous_0…N-1` | compute | 1/2 | 上一轮颜色、variance、depth、normal | 下一轮颜色（A/B 轮换） | 否 |
| `rtgi_upsample` | compute | 全 | 末轮颜色、depth、normal | `rtgi_diffuse`（rgba16f） | 否 |
| `rtgi_commit` | compute | 1/2 | acc、mom、depth | `hist_acc`、`hist_mom`、`hist_depth` | **写**历史 |

上表是**完整设计**（含 history-fix / variance / atrous / upsample）。**2026-11-05 实际落地**
（五刀，门默认关）是它的一个更简起点：

| pass | 种类 | 分辨率 | 读 | 写 | 跨帧历史 |
|---|---|---|---|---|---|
| `rtgi_trace` | compute | 1/2 | depth、gbuffer_normal、TLAS、scene data | `rtgi_signal`（rgb=L，a=表面/天空） | 否 |
| `rtgi_temporal` | compute | 1/2 | signal、hist、hist2、全分辨率 depth、scene TAA `prevViewProj` | `rtgi_accum`（rgb=L，a=历史长度）、`rtgi_accum2`（rgb=L²，rgba32f） | 读历史 |
| `rtgi_history_fix` | compute | 1/2 | accum、accum2、depth、normal、**世界空间探针场**（9 张 SH9 3D 图） | `rtgi_fixed` / `rtgi_fixed2`（低 `len` 像素填探针先验；其余逐字节拷贝） | 否 |
| `rtgi_atrous0/1/2` | compute | 1/2 | fixed、fixed2、上一轮、depth、normal | `rtgi_atrous_a` / `rtgi_atrous_b` / `rtgi_diffuse` | 否 |
| `rtgi_upsample` | compute | **全** | `rtgi_diffuse`、全分辨率 depth / normal | **`rtgi_diffuse_full`**（消费者 binding 52） | 否 |
| `rtgi_commit` / `rtgi_commit2` | **blit** | 1/2 | fixed / fixed2（transfer） | hist / hist2（transfer） | **写**历史 |

顺序：`geometry → ao → rtgi_trace → rtgi_temporal → rtgi_history_fix → rtgi_atrous0/1/2 →
rtgi_upsample → light → transparent → … → tonemap → rtgi_commit/commit2`（两条 commit 在图尾，
所有对 fixed/fixed2 的读都先于它们）。`light` / `transparent` 的 binding 52 采
**`rtgi_diffuse_full`**（全分辨率联合双边上采样的稳定输出名）；`rtgi.slang::rtgiIrradiance`
的实时分支是唯一读取点，π 的唯一出处 = `rtgi_units.slang`（`toIrradiance` / `toRadiance` /
`lambertOutgoing`）。
**未落地**：temporal / à-trous 的深度判据仍是相对深度域（世界距离闭式已在上采样/先验两处落地）；
动态实例进 TLAS。
`rtgi_atrous0/1/2` 的接线表 = `render_graph.cppm` 导出的 `kRtgiAtrousStages`（2026-11-05 结构收口：
装饰器 / 节点体 / 装配层三处消费同一份，`static_assert` 挂词表；加一轮只改表 + 词表）。
RTGI 的 storage 附件句柄化成 `RtgiStorageTarget`（采样槽 + storage 槽 + generation 一次返回），
节点体不再二次查 `storageSlot()`；历史附件同理走 `RtgiHistoryTarget`。

## 3. 和渲染图结合

### 3.1 插在哪

内建 deferred 图的顺序是 `geometry → ao → light → transparent → tonemap`。实时链必须插在
`light` **之前**，因为 light 要采样 `rtgi_diffuse`；同时必须插在 `geometry` **之后**，因为
trace 要读 G-buffer 与 depth。`ao` 只读 depth，与实时链没有依赖，放前放后都行；建议放在 `ao`
之后，保持「depth 先转成采样布局，再给两个消费者共用」。

装饰器的锚点 = 图里 `kind == drawLight && state == "light"` 的 pass；找不到 = 拒启动（不静默跳过）。
这与 `decorateSsrPass` / `decorateTaaPass` 的 `decorationRefused` 纪律一致。G-buffer 契约表
（`kGBufferAttachments`）必须完整，否则也拒启动——实时 GI 是 deferred-only，和 SSR 同一条边界。

⚠ **当前 trace 的 TLAS 是启动期那一枚**（`RtgiBake::traceSlots` 借来的）；动态实例进 TLAS
还没有做。因此"实时"目前响应的是相机、太阳/环境变化和屏幕内容，**不是**"刚走进门洞的人"。
这是形式 2 的下一步，不是本链的 bug。

### 3.2 图缺什么

按 `docs/compute_调研.md` §2 的施工图，逐条：

1. **`RgPassKind` 加 `compute`**。`kindName` 是穷尽 switch，加档会编译不过，逼着逐处回答。
   执行器的 `validateRenderGraphForExecutor` 也要加一档 state 校验。
2. **`RgUsage` 加图像 storage 读/写**。现在 `storageRead` / `storageWrite` 的 `layout` 是
   `nullopt`，并且 `validatePassRef` 有一条双向规则：**非 buffer 附件用 storage 档直接拒**。
   图像 storage 不能用现在的 storage 档表达，否则就是「声明我不转布局」的静默漏同步。
   建议新增 `storageImageRead` / `storageImageWrite`，`usageInfo` 给
   `eGeneral` + `ComputeShader` + `ShaderRead/Write`；`isWriteUsage` / `isReadUsage` 同步。
   `validatePassRef` 的双向规则改成「buffer 档只认 buffer 附件，图像 storage 档只认非 buffer
   附件」，两条各配一条单测。
   **2026-11-05 已落地**（`storageImageRead/Write`）。同一刀补了原计划没写的一环：compute
   写图不仅需要 usage 词表，还需要**图属 RT 的描述符能是 `STORAGE_IMAGE`**——默认规格只有
   sampled 一项、image usage 不含 STORAGE，storage view 直接非法。通路 =
   `RgAttachmentDesc::storageImage` → `RtAttachmentSpec::storageImage`（ensure 自动追加
   `eGeneral` 的 storage 项）→ `RenderTargetCache::storageSlot()` 取槽。
3. **`precheckPass` 加 compute 分支（2026-11-05 已落地）**：至少一个图像写；不许 colorWrite /
   depthWrite；读只准 `sampleRead` / `storageImageRead`；`state` 必须在新的 compute 词表里。
4. **`pass_vocabulary` 加 compute state 词表（2026-11-05 已落地）**：落成**独立于 StateKit** 的
   `kComputePassStates`（`rtgi_trace` / `rtgi_temporal` / `rtgi_atrous0-2`），没有并进
   `kAllPassStates`——compute 没有图形动态状态，并表会逼着给 StateKit 造无用条目。
5. **`RgPassPlan` 加 dispatch 信息（2026-11-05 已落地）**。落地形态 =
   `RgComputeDesc{workgroup, size_from}` + `RgPassPlan{computeWorkgroup, computeSizeSource}`
   + 纯函数 `computeDispatchGroups`；图只记「从哪个附件取尺寸」，组数由执行器现算。
6. **执行器 pass 循环加 compute 分支（2026-11-05 已落地）**。位置 = `slots.emitBarriers` 之后、
   `beginPassRendering` 之前，录完 `continue`——和 `blit` 分支同形。
7. **compute 条的录制入口（2026-11-05 已落地）**。`shader_registry` 的条目类型是图形
   `RenderPipeline`，硬塞第三种条目会把 861 行的接口再撑大；实际落地为**独立的**
   `compute_registry` 模块：`ComputePassBody`（`record(cmd, pass, groups)`）+ `ComputeEntry`
   + `ComputeRegistry`（按 state 名查，重名与 null body 当场抛）。图负责节点的位置、
   附件、布局转换与校验；节点体只负责绑 shader object、填 push、发 dispatch，dispatch
   组数由执行器按 `sizeFrom` 附件的 extent 与 `computeWorkgroup` 算好传进来（口径 =
   `computeDispatchGroups`，节点体不再算一遍）。
   这样「模块仍然知道自己真实发了什么」，`layoutDrift` 那类对账不会变成恒真——barrier 的
   发射权仍然没有被图拿走，图只发它本来就负责的图像布局转换。

### 3.3 附件、历史和乒乓

- **半分辨率**：`RgAttachmentDesc::extentScale = 0.5`，SSR trace 已经是这个形态，
  `SlotResolver::renderRectFor` 会给出正确的 viewport / dispatch 尺寸。不需要新机制。
- **跨帧历史**：`RgAttachmentDesc::history = true`，TAA 已经是这个形态。帧首 barrier 会把
  src 提到 `AllCommands / MemoryWrite`，覆盖跨 submission 的 RAW 依赖。
- **历史附件必须在帧内被某个 pass 写过**（编译期校验）。这条规则直接堵死了「A/B 两块历史
  缓冲按帧奇偶轮换」：某一帧只写其中一块，另一块没写，图编不过。
  第一版建议照 TAA 的写法：**当前缓冲 + 历史缓冲 + 帧末提交 pass**，用一个 `rtgi_commit`
  compute pass 一次拷三张（acc / mom / depth）。半分辨率三张每帧约 2.7 MB，带宽可以接受。
  以后要省这笔拷贝，再把历史规则放宽成「允许只读的历史源」，那是另一刀，别在第一版做。
- **历史内容的有效性**：首帧、resize、相机跳切时 `historyValid = 0`，shader 直接只用当前帧
  样本。TAA 的 `historyValid` 是同一套语义，照抄。`RenderTargetCache` 的 generation 变化
  是 resize 的判据，装配层要在那一帧把 `historyValid` 清零。

### 3.4 描述符与堆槽

- 图属附件的图像/视图由 `RenderTargetCache` 持有，槽号跨 resize 稳定（generation+1，槽号复用）。
  计算条的 shader object 在启动期用 `makeMappedCompute` 烘死槽号——SSR 的 `ensureSsrTraceSlot`
  已经是这个先例。新增一组 `ensureRtgiRealtimeSlots`，名字/格式/缩放与装饰器里的常量**共用
  同一份 constexpr**，不许两处各写一遍。
- TLAS、实例表、探针场 3D 纹理都是模块持有的资源，以描述符堆槽的形式绑进 `makeMappedCompute`，
  图不需要认识它们。⚠ 这些资源的布局必须在进入 compute pass 之前就是对的：图只转换它声明的
  附件。探针场烘焙后一直是只读采样布局，所以不需要每帧转换；如果将来它要每帧被写，就必须
  改成图附件，或者由模块在节点外自己发 barrier。
- `makeMappedCompute` 带的 `computeAccessLog` 会与 `offgraph_sync` 的 hazard 表对账，
  未申报就构造期抛。新增的每条 compute 边都要在那张表里申报，不能绕过。

### 3.5 同步：谁发 barrier

这是这件事里唯一需要正式拍板的结构问题。建议的边界：

- **图声明的图像附件**：布局转换由图发。这和现在所有渲染 pass 的做法完全一样，
  `usageInfo` 是唯一推导点，`planBarrier` 是唯一物化点。图本来就是这些资源的拥有者。
- **模块持有的资源**（buffer、探针场纹理、实例表）：仍然由模块发 barrier，走 `offgraph_sync`
  的边名。图不代发，模块返回真实布局/真实发出的命令。`docs/compute_调研.md` §5.2 那条
  「声明不能替代发 barrier 的人返回真相」继续有效。
- 一个 compute pass 只能声明**图属附件**；它需要的模块资源通过描述符堆绑进去，不进入图的
  依赖图。这样「图代发」和「模块自己发」的边界是资源的归属，不是 pass 的种类，不会出现
  同一个 pass 一半一半的情况。

### 3.6 门、默认值、逐位不变

- 新门建议 `rtgi.realtime`，默认 `false`。关 = 装饰器不调用 = 图里根本没有这些 pass，
  出厂图逐位不变。这一条和 SSR / TAA / 表面探针的门是同一套纪律。
- 门开但图里没有 light pass、没有完整 G-buffer、或者 `enabled=false` = **启动期硬失败并点名
  缺的是哪一条**，不静默回落。现有 `decorationRefused` 与表面探针的「两枚门」检查是直接可用的。
- `rtgi.slang` 里新增的分支必须是运行时 flag，不能改门关路径的浮点算式顺序；`readRtgiRealtime`
  与 `readRtgiSurfaceEnabled` / `readRtgiDirectGt` 放在同一个读取面上。
- 🔴 **门开的逐位锚不能沿用 `just shot` 的哈希锚——但门开态本身照样有逐位锚**（2026-11-06 转正时
  实测修正，原话只说对了一半）。带时域历史的路径项目已有口径：「带时域历史的档不做位比」。
  实测确认 `just shot`（轮询 `frame >= N` 取实际收单帧号 = 墙钟决定）采出厂实时档**连跑 6 次出
  4 种哈希** ⟹ 那句话对 `/shot` 成立。但它把「采集口径不可复现」误讲成了「时域档不可逐位锚」：
  改用 `just shot --start-frame 64`（= `POST /shotburst {"start_frame": N}`，债-89 的绝对帧号锚点）
  后**逐位相同**（当代锚 `a7f66306a94ffb6e…` = 噪声修复后两次独立进程；转正那一代 `40fc6a8d96c18496…` = 当时五次）
  ⟹ 「逐位相同」这条硬要求**不需要**为时域档让路，
  要改的只是「锚必须写明第几帧」。门开的补充验收仍保留：固定帧数 + 固定相机 + 固定太阳下的
  收敛值对 GT、`just regress burst` 量周期、`imgqa temporal-residual-*` 量游动/拖尾。
  `just gates` 第五步（`rtgi-gate-on`）2026-11-06 已纳入实时门：**判据没有从「哈希相同」降级**，
  换成的是「哈希相同（钉绝对帧号）+ 实时链在图里的两条 grep」，所以不构成当初担心的
  「判据体系改动」（见 §7.6 结案）。**2026-11-05 现状**：三臂量具（probe / rt / gt）
  仍是 build 目录里的一次性脚本（`build/rgl/rtgi_tools/`），尚未沉淀成 `imgqa` 常驻子命令；
  `rtgi.realtime` 也还没纳入 `just gates` 第五步。读数已经稳定，但"常驻判据"仍是欠账。

### 3.7 每个 pass 的计时和读数

放在图里的一个直接好处：pass 循环已经对每个 pass 打 `gpuProfilerBegin/End(pass.name)`，
新 pass 自动获得逐 pass GPU 时间，不用另建仪器。启动汇总行要打印：分辨率、spp、历史缓冲
字节数、上采样目标格式、`historyValid` 首帧策略；退出时打印：各 pass 的平均耗时、
历史长度分布、history-fix 命中比例、方差分布的分位数。

## 4. 每个阶段的验收

每一阶段都必须能单独量出「这一步有没有用」，不能只量端到端。

| 阶段 | 要回答的问题 | 怎么量 |
|---|---|---|
| 吞吐 spike | 半分辨率 1 spp 的 trace 一帧多少毫秒 | 单 pass，空场景 + bistro 各一次；固定帧数，看逐 pass GPU 时间 |
| 单帧正确性 | 1 spp 的 L 是否无偏（消费者乘 π） | 同机位、同太阳，1 spp 平均 N 帧 vs 探针场 E；固定相机下均值应收敛，偏差随 N 下降 |
| 时域 | 重投影对不对、有没有拖影 | `just regress burst` 量周期；`imgqa temporal-residual-*` 量游动/拖尾；相机静止时历史应逐帧收敛 |
| history-fix | 新露出像素有没有黑洞 | 阳性对照：强制 `historyValid=0`，图像应回到「只有当前帧样本」的噪声形态，且没有整块黑 |
| variance | 方差能不能区分噪声与边缘 | 合成阶跃场景，方差在平坦区高、边缘两侧不应跨界 |
| atrous | 滤波有没有保边、有没有掉能量 | 滤波前后均值比（能量守恒）、边缘梯度比、对 GT 的误差随轮数下降 |
| upsample | 半分辨率到全分辨率有没有光晕 | 深度/法向不连续处的色差；与全分辨率参考（同一帧 4×spp 直接渲）比。**2026-11-05 实测**：对齐修正使 2.600 → 2.570 LSB；引导项本身在全局 LSB 上不可分辨（见 §5 判据拆分） |
| 端到端 | 收敛后是否比现在好 | 与 `rtgi.direct_gt` 的逐像素差（8-bit 字节域）。**2026-11-05 实测**：1 spp 4.223 → 时域 2.730 → 去噪 **2.600 LSB**（静态探针 2.577；预热 64 帧） |

**不要发明感知指标**。现有仪器够用：`imgqa` 的 `temporal-residual` 家族、`gi-ab` 2AFC、
`just analytic` 的闭式解探针、`just regress` 的逐位/地板读数。加新指标要先证明它抓到了
现有指标抓不到的东西。

## 5. 开销

已知读数：

- 当前交付帧在 720p 下 GPU 约 **5.578 ms**（2026-11-05 交付机位 p50；表面探针消费端 +0.59 ms 是旧格宽下的读数）。
- 体探针烘焙的吞吐约 **8 M ray/s**（2048 探针 × 256 射线 / 78 ms）；
  表面探针约 **3.7 M ray/s**（36.8M 射线 / 10 s）。两者都是「少量线程 × 长串行循环」，
  **不能**直接换算成实时吞吐。
- 720p 半分辨率 = 640×360 = 230,400 像素；1 spp = 0.23 M 射线/帧，2 spp = 0.46 M。

所以第一件事是测实时形状的吞吐。**这里不设"绝对毫秒预算"**（2026-11-05 拍板）：GPU 时间绑
场景、相机、分辨率和机器，换一个场景/机位就作废，写死一个 ms 数反而会挡住优化空间。判据应当是
**目标帧率**——实时 GI 只是整帧里的一项，它分到多少时间 = 目标帧时间 − 其余渲染成本，按
「够不够 60 / 120 fps」判，不按某个写死的链长判。

- 单帧目标（示例）：60 fps ⇒ 16.67 ms；120 fps ⇒ 8.33 ms。当前交付帧 5.578 ms（720p、bistro、
  本机）只是**一个样本**，不是所有场景的预算。
- 逐 pass 读数（trace / temporal / à-trous / upsample）是**优化权重**：看链内谁占大头
  （trace），不当作"超过 X ms 就失败"的门槛。
- 降级触发：目标帧率不达标时，先看实时 GI 在整帧里的份额，再降分辨率 / spp；换场景或换机器
  **必须重测**。

**2026-11-05 第一刀实测（bistro 出厂场景，AMD Radeon 8060S / RADV STRIX_HALO）**：
640×360、1 ray/pixel、workgroup 8×8、硬件 ray query，`rtgi_trace` **p50 0.594 ms / mean
0.595 / p95 0.629**（59 帧，独立复现三次），约 **388 Mray/s**；同帧其余 pass 里 geometry
2.32 ms、single shadow cascade 0.36–0.99 ms，trace 约占整帧 GPU 的 10%。CPU 侧同名 zone
0.006 ms（提交开销可忽略）。⚠ 这个数**偏保守**：`tMax` 当前是 1000 米的占位值，小场景里
miss 射线会跑满整条遍历；换成场景包围半径后应下降。**它不是硬门槛**：trace 占整帧 GPU 的
约 10%（本机、本场景样本），是否可接受由目标帧率决定。

如果 trace 一项就让目标帧率不达标，先降级：四分之一分辨率、隔像素、或 0.5 spp 棋盘格；
降级后仍要能对 GT 收敛，否则这套实时路径在当前机器上没有意义。

**2026-11-05 时域第一刀实测**（同一台机器、bistro、预热 64 帧、VVL 开）：`rtgi_temporal`
p50 **0.010 ms**、`rtgi_commit` **0.009 ms**（合计 0.019 ms）；`rtgi_trace` 0.609 ms。
时域臂 vs GT **2.730 LSB / RMS 7.563 / corr +0.9935**（1 spp 臂是 4.223 / 11.749 / +0.9836）；
预热后相邻帧残差 **0.3335 LSB**（修复前 4.09 = 基本没累积）；空间噪声比 rt/probe **0.996**
（1 spp 臂 1.267）；亮度比 rt/probe **0.9659**。时域这一档只占链内 0.019 ms，不是瓶颈
（是否够用仍按目标帧率判）。

**2026-11-05 去噪第一刀实测**（同一台机器、bistro、预热 64 帧、VVL 开）：方差 + 3 轮半分辨率
à-trous 后，vs GT **2.600 LSB / RMS 7.094 / corr +0.9944**（时域臂 2.730 / 7.563 / +0.9935）；
预热后相邻帧残差 **0.1245 LSB**（时域臂 0.3335，↓63%）；空间噪声比 rt/probe **0.981**
（时域臂 0.996）；亮度比 0.9660。逐 pass p50：trace 0.618 / temporal 0.022 / commit 0.010 /
commit2 0.018 / atrous0 0.067 / atrous1 0.055 / atrous2 0.045 ms——**整链 0.835 ms**，
去噪段 0.217 ms。

**2026-11-05 全分辨率上采样实测**（同一台机器、bistro、预热 64 帧、VVL 开）：vs GT
**2.570 LSB / RMS 6.957 / corr +0.9946**（去噪臂 2.600 / 7.094 / +0.9944）；预热后相邻帧残差
0.1323 LSB（去噪臂 0.1245）；空间噪声比 rt/probe 0.980；亮度比 0.9664。`rtgi_upsample` 逐 pass
p50 **0.038 ms**，整链 **0.860 ms**（trace 0.607 / temporal 0.022 / commit 0.010 / commit2 0.018 /
à-trous 0.165 / upsample 0.038）。
判据拆分：把联合双边权重换成纯双线性（去掉深度/法向项）读数 **2.574 / 6.945 / +0.9946**
——**全局 LSB 分辨不出引导项的收益**（差 0.004 LSB 量级）；可测的收益来自**坐标对齐**
（上一代消费者 `pixel*scale+0.5` 与 trace 存储点差 0.5 全像素，2.600 → 2.570）。
逐像素比较（两版差 >4 LSB 的 2569 个像素）：双边版 **17291 个像素更接近 GT、14869 个更远**，
净 L1 改善 ≈ 9853/2764800 = 0.0036 LSB/通道。结论：引导项按设计保留（几何边缘正确性 +
未来动态场景），但它在本场景的全局指标上**不到一个读数分辨单位**，别拿它当画质论据。

**2026-11-05 时域历史有效性实测**（bistro、预热 64 帧、VVL 开）：世界距离遮挡 + **删除颜色夹取**后
vs GT **1.983 LSB / RMS 6.244 / corr +0.9953**（上采样臂 2.570 / 6.957 / +0.9946），
平均亮度比 rt/gt **0.9934**（上采样臂 0.9763），预热后相邻帧残差 **0.1472 LSB**（上采样臂
0.1323，仍是 1 spp 的 ~4%）。**颜色夹取的三种形态**（同构建、静态臂）：旧 min/max 2.570、
新 `mean±1.5σ` 2.622、不夹 **2.033**；`mean±1.5σ` 还把平均亮度压低 2%（81.59 vs 83.31，
GT 83.67）——重尾非负量的对称裁剪会系统性偏暗，故整段删除。
⚠ **去遮挡鬼影没有专用量具**（`imgqa temporal-motion` 绑的是 TAA 的 `taa_out`，不读 GI；
`/camera` 跳切又撞债-182）：本刀的判据 = 静态不回归 + 遮挡判据的阳性变异（`kRelDepthTol=0`
⟹ 历史全拒，实时臂回到 **4.717 / 13.334 / 0.9789**、残差 **5.0056 LSB** = 1 spp 形态）。
移动镜头下的鬼影要等一个读 `rtgi_diffuse_full` 的运动量具（或动态 TLAS 落地后一起做）。

**2026-11-05 运动量具落地**（`imgqa rtgi-motion`，只出数、无 GT、无画质阈值）：激励 =
`camera.lua frame_yaw`（0.2°/帧，帧号纯函数），采集 = `rtgi_diffuse_full` 的 16 帧绝对帧锚连拍。
A/A 自检（同配置两跑）实测 **0–1 个像素**差（一次逐位相同、一次 1 个饱和 firefly 15 LSB）
⟹ 引擎有极稀有的单像素非确定性；守卫按**噪声地板**（8 px / 全帧 meanD 0.01 LSB）判，不按
「必须逐位相同」判（否则守卫随机红）。A/B 正控（B = `rtgi.debug_emit_rgb_cycle=true`）：
changed 3,796,844 px、亮度比 0.822，证明确实能测到两臂差异。当前链的运动态基线（A/A，默认
`--warm 1288` = 一整圈回原位）：meanLuma≈78.5、spatialNoise≈1.95 LSB、temporalResidual≈3.99 LSB、
边缘带（p90）spatial≈21.4 / temporal≈27.3 LSB。⚠ temporalResidual 含「画面本身在动」的成分，
不是纯噪声；**只有 A/B 同帧对比才作数**。

**2026-11-05 探针先验 A/B 实测**（`imgqa rtgi-motion`，A = `history_fix=true`，B = false，同帧
同锚点）：changed **2,476,171 px / 16.9%**，changed 集上 spatialNoise **2.6 vs 8.0 LSB**、
temporalResidual **7.0 vs 16.0 LSB**，平均亮度比 **0.976**（先验在 changed 集上 +5%）。
与同机位静态收敛参考（`rtgi_diffuse_full`）比：motion-vs-static **RMS 12.56 vs 13.34 LSB**，
先验版更近但带 **+1.86 LSB** 系统偏亮（探针场的已知偏差）。静态臂上先验开/关对 GT
**1.9844 vs 1.9838 LSB**（6.6% 像素不同、平均 0.03 LSB）——静态无可测影响，门关四锚不变。
先验的价值是**去遮挡第一帧**，代价是探针场的偏亮；`trustLen=4` 让它约 3 帧内被实时样本替换。
逐 pass GPU p50（同机、预热 96 帧）：trace 0.599 / temporal 0.021 / **history_fix 0.016** /
à-trous 0.165 / upsample 0.037 / commit 0.011 / commit2 0.020 ms，**整链 0.869 ms**。

**2026-11-08 天空亮格 NEE 那一刀的开销指针**（不在这里重复读数表）：新增的 `rtgi_skynee` = **0.576 ms**
（半分辨率、1 根阴影射线/pixel，是 `rtgi_trace` 的 16.3%，后者 8 根），整帧 GPU 21.995 → 22.698
（**+0.703 ms**）。🔴 `rtgi_trace` 自己 3.548 → 3.536（噪声内）—— 换绑 B-only 天空表**没有**让 trace 变贵，
因为它的 SPV 一个字节都没改，只换了输入 buffer。表与判据 → §6 第 10 条。

## 6. 分刀

每一刀都独立可发布，门默认关；前一刀的读数不成立就不进下一刀。

1. ✅ **图的 compute 档（机制，2026-11-05 已落地）**：`RgPassKind::compute`、图像 storage
   读写、compute 预检、`computeDispatchGroups`、执行器 dispatch 分支、`ComputeRegistry`
   与 `rtgi_trace` 的 state 占位都在。验证方式从原计划的「搬运件」换成了：纯 CPU 单测钉
   编译期形状（eGeneral barrier、不产 beginRendering 条目、三方匹配、dispatch 闭式、历史
   附件规则、Lua 词表）+ 四枚截图锚逐位不变。执行器 `recordComputePass` 到真实 shader 的
   端到端录制已由后续三刀（trace / temporal / atrous）验证；门开路径有真消费者。
2. ✅ **吞吐 spike（2026-11-05 已落地，门默认关）**：`rtgi_trace` 半分辨率 1 spp，只写
   `rtgi_signal`，当时不接交付消费者（现在 signal 由 temporal 读）。实测 **p50 0.594 ms**
   （640×360、59 帧、硬件 ray query、bistro）。
   残余：`tMax=1000` 是占位值（偏保守）；输出存**辐亮度 L**，π 已在消费者 `rtgi.slang`
   落地（见 §2），trace/temporal/atrous 都不乘 π。
3. ✅ **单帧消费（2026-11-05 已落地，门默认关）**：`light` / `transparent` 直接双线性采
   半分辨率 `rtgi_signal`（**没有单独 upsample pass**，省掉一趟；上采样留到后续刀）。
   后续去噪刀把消费者改采 `rtgi_diffuse`（见刀 5），π 仍在 `rtgi.slang` 乘。实测实时臂 vs GT **4.223 / 11.749 / +0.9836**，亮度比 rt/probe
   0.9613，噪声比 1.267（1 spp 预期）。已知残余：半分辨率双线性把噪声带进交付图、trace 存
   块左像素导致 0.5 全像素的恒定偏移、天空 `a=0` 未消费。
4. ✅ **时域累积第一半（2026-11-05 已落地，门默认关）**：`rtgi_hist`（history）+ 当前
   `rtgi_accum` + 帧末 blit 提交；`prevViewProj` 重投影 + 当前深度在重投影点的遮挡校验 +
   3×3 临时夹取（**后于刀 6 整段删除**：世界距离遮挡 + 不夹取，实测更准）；`historyValid` =
   帧号 + hist generation 换代。实测 vs GT **2.730 / 7.563 /
   +0.9935**，相邻帧残差 **0.3335 LSB**，噪声比 0.996。🔴 **公式方向已纠正**：
   `alpha = max(1/(len+1), 0.05)` 是**当前帧**权重，必须 `lerp(hist, cur, alpha)`；写成
   `lerp(cur, hist, alpha)` 会让"历史越长越不信历史"，时域累积静默不存在（实测相邻帧残差
   4.09 LSB，与完全不累积同量级）。**history-fix 未做**：新露出像素直接取当前帧（无偏但有
   噪），下一刀用探针场补初值。
5. ✅ **方差 + 3 轮 à-trous（2026-11-05 已落地，门默认关）**：temporal 加二阶矩
   `rtgi_accum2`（rgba32f，L² 超 fp16）+ `rtgi_hist2` + `rtgi_commit2`；3 轮 5×5 à-trous
   （step 1/2/4，纯逐帧无 history），方差 `max(0, m2−m1²)` 做亮度边缘停止，第 3 轮写稳定名
   `rtgi_diffuse` 接消费者。实测 vs GT **2.600 / 7.094 / +0.9944**，残差 0.1245，噪声 0.981。
   同时把 `render_graph_decorate.cppm` 拆出 `:decorate_rtgi` / `:decorate_helpers`
   （425→326 代码行，纯搬移零行为变化）并删掉 signal/accum 两条死 fallback 分支。
   ✅ 随后的全分辨率联合双边上采样把消费者换成 `rtgi_diffuse_full`；à-trous 的 stage 映射已合并成
   `render_graph::kRtgiAtrousStages` 单一真相源（装饰器 / 节点体 / 装配层同表，词表由 static_assert 挂住）。
6. **history-fix（两半）**：
   - ✅ **时域自身的历史有效性（2026-11-05 已落地，门默认关）**：遮挡判据换成**世界距离**——
     当前世界点经 `prevViewProj` 投到上一帧的 NDC z 得到"应有深度"，与上一帧该像素实际深度
     各自换 `w = 1/(1−depth)` 比相对差（相机运动被 prevClip 消掉，测的是纯遮挡）。
     **3×3 颜色夹取整段删除**（不是换成方差区间——实测否决）：
     | 方案 | vs GT 均值/RMS | 亮度（luma） |
     |---|---|---|
     | 旧 min/max 盒 | 2.570 / 6.957 | 81.69 |
     | 新 `mean ± 1.5σ` | 2.622 / 7.081 | 81.59 |
     | **不夹** | **2.033 / 6.180** | **83.31**（GT 83.67） |
     原因：GI 的 L 是重尾非负量，对称裁剪截掉右尾 ⟹ 系统性偏暗；σ 盒跨边缘时还把亮侧拉向
     暗侧。鬼影职责改由上面那条精确的深度遮挡承担（两个机制叠着会让归因失效）。**不碰探针场、
     不碰 π**。
   - ✅ **探针场先验（2026-11-05 已落地，门 `rtgi.history_fix` 默认 true）**：独立
     `rtgi_history_fix` pass（temporal 与 à-trous 之间）读 `accum`/`accum2` + depth/normal +
     世界空间探针场（9 张 SH9 3D 图），对 `len` 低的像素用 `E→L` 补初值、其余逐字节拷贝，写
     `fixed`/`fixed2`；帧末 commit 改从它们拷进 `hist`/`hist2`。单位换算收进
     `rtgi_units.slang`（π 的唯一出处：`toIrradiance` / `toRadiance` / `lambertOutgoing`），
     temporal 仍然只写 L。**验收（`imgqa rtgi-motion` A/B，同帧同锚点、0.2°/帧）**：
     changed 约 16.9% 像素（去遮挡/边缘），changed 集上 **spatialNoise 2.6 vs 8.0 LSB、
     temporalResidual 7.0 vs 16.0 LSB**（先验 ≈3× / 2.3× 更稳）；代价 = changed 集平均亮度
     **+5%**（整体 rt 亮度比 0.976，探针场自身偏亮）。与**同机位静态收敛参考**比：
     motion-vs-static RMS **12.56 vs 13.34 LSB**（先验更近），但带 **+1.86 LSB 系统偏亮**。
     ⚠ 原设计写"静态逐位不变"——实测**不成立**：静态臂仍有约 6.6% 的 jitter 边缘像素
     `len` 低，先验生效；对 GT 1.9844 vs 1.9838 LSB（无可测影响），门关四锚仍逐位不变。
   - 仍欠：à-trous 的 `σ_d` 还是相对深度域（同一闭式可直接换，与本刀分开验收）。
6.5 ✅ **运动态量具（2026-11-05 落地）**：`imgqa rtgi-motion`——相机 `frame_yaw` 激励 +
`rtgi_diffuse_full` 绝对帧锚连拍，逐帧报 spatialNoise / temporalResidual（整帧 + p90 边缘带），
A/B 同帧报 d 的均值/p99/changed 占比与 changed 集上两臂的噪声/稳定性/亮度比。六道仪器守卫
（激励在场 / 实时链在场 / 两臂姿态对齐 / VVL 与 error 零行 / A/A 噪声地板 / 画面非退化）。
**只出数**：它不判「哪个变体更好」，探针先验那一刀的验收靠它做 A/B（同帧、同锚点）。
同时修掉一条共享代码回归：`imgqa` 的 `frame_yaw` 注入在债-140 把交付 `camera.lua` 改成真键
之后一直**插在真键之前**（Lua 同名键后者覆盖前者 ⟹ 相机从第 0 帧就不动），影响
`temporal-motion` / `temporal-flicker` / `temporal-homography` 三条 `--yaw` 量具；改为
「有真键就替换、没有才插行」，两条分支各有 selftest 锚点。
7. ✅ **全分辨率联合双边上采样（2026-11-05 已落地，门默认关）**：`rtgi_upsample` 读半分辨率
   `rtgi_diffuse` + 全分辨率 depth/normal，写 **`rtgi_diffuse_full`**（消费者 binding 52），
   同时修掉 trace 取块左像素造成的 0.5 全像素偏移（在 trace 的存储坐标系里插值）。实测
   **2.570 / 6.957 / +0.9946**，pass p50 0.038 ms。引导项权重用**世界距离代理**
   `1/(1−depth)` 的相对差（与场景尺度/相机远近无关）＋法向夹角；**未做**：temporal / à-trous
   两处同源的相对深度判据（见刀 6）。
7.5 ✅ **动态实例进 TLAS（2026-11-05 落地，门 `rtgi.dynamic_tlas` 默认关）**：
`RtAssembly` 在帧首段（逐簇剔除之后、`rtgi_trace` 之前）对**同一枚 TLAS 句柄**重发实例数组 +
`vkCmdBuildAccelerationStructuresKHR`（`mode=eBuild`，句柄/设备地址/尺寸全程不变——烘焙与 GT
已把它们烘进描述符）。实例数组与 refit scratch 按 `kFramesInFlight=2` 分槽（host 写 vs 上一帧
build 读的 WAR 修不了，只能 ring）、惰性分配；三条 barrier 走 `offgraph_sync` 的申报即发射
（AS 边 hazard 派生看不见，只靠应发次数守）。
- **判据（最强的一条）**：`spin_frame_angle≠0` 时，门关的对账残差 **6.474e-3** 且 WARN 响；
  门开前 4 帧残差 **1.192e-7**、WARN 消失（`rtgiTlasReconcile` 从"一辈子一次"改成门开连查 4 帧，
  覆盖两块实例数组各被 refit 一次）；两臂 VVL/error = 0。
- **成本**：CPU `drawFrame.tlasRefit` 门关无样本（zone 不进）、门开 p50 **0.063 ms**（n=9）；
  GPU 的 A/B 增量 +0.169~+0.864 ms，而对照臂自身抖动 0.274 ms ⟹ 只是**上界**，精确归因待
  `just cpu` 主口径重测。
- **静态零行为**：门关 = `Renderer::tlasRefit` 恒 nullptr ⟹ 帧首零命令零分配；四枚截图锚逐位不变。
- **没做**：拍板 ⑥ 的「RT 原点随相机走」（`rtOrigin` 全程固定，烘焙/网格/天空表都在那个空间）；
  per-entity 动画（激励只有 `SceneSpin`）；`RtgiTlasSnapshot::liveWorld` 的别名生命周期靠约定守
  （`tlasWorldBySlot` 逐格覆盖、不重分配），写不出机器判据。
8. **翻默认（2026-11-06 用户拍板：暂缓 → 同日转正）**：本条原写「等**真正引入动态内容**后再翻」，
   同日用户改拍「先看效果」，`configs/runtime.lua` 的 `rtgi.realtime` 已翻 `true`（**成员默认仍
   留 false**，与 `rtgi.enabled` 同一条裁决：`qa/configs/` 不写本键，翻成员默认会连带翻掉那些
   按门关标定的判据画面）。门开成为出厂路径后重立了截图锚，并**推翻了「时域档不能立逐位锚」这条
   前提**（见 §3.6 的更正）；`just gates` 第五步的判据已随之改形（不是降级，见 §7.6 的结案）。
   代价读数（更暗 −1.89 % 均值亮度 / 32.6 % 像素变化 / 帧间一直在长）→ `docs/还债总账.md` 开头的验收锚声明块。
9. ✅ **实时链噪声修复（2026-11-06，转正后用户报修）**：
   - **现象**：静止机位（相机、太阳都不动）下画面仍有**缓慢流动的波纹**，墙面/地面最明显。
   - **定位**：静态机位连拍的逐帧差分 + **空臂对照**（`--set rtgi.realtime=false` 连拍 8 帧，相邻帧**逐位相同**）
     ⟹ 抖动 100 % 来自实时链。另两条误判实测排除：湿面水膜**不随时间滑移**（「开湿面 − 关湿面」贡献图的互相关峰
     在零位移、corr 0.978）、屋顶斜条纹**是贴图**（实时链关闭时一模一样）。
   - **修法**（两枚常量，不加 pass、不加门）：`rtgi_trace` 1 → **8 ray/pixel**（R2 序号按 `frameIndex*8 + r`
     连号取 ⟹ 跨帧互补；行内平均保留无偏性，π 仍只在消费者乘）+ `rtgi_temporal` 的 α 地板 0.05 → **0.03**
     （等效窗 ~33 帧）。🔴 两侧是**一对**：trace 压单帧方差、temporal 拉长窗口，只调一边都宣布不了"噪声没了"。
   - **读数**（静态连拍 16 帧 / 绝对帧 128–143）：相邻帧 mean |Δluma| **0.145 → 0.064 LSB**、>4 LSB 像素
     **0.33 % → 0.07 %**、逐像素时序 std p99 **3.48 → 1.28**、低频（32×32 块均值）时序 std max **4.06 → 0.90**。
     出厂默认锚换代 `40fc6a8d…` → `a7f66306a94ffb6e…`（采集口径不变）；全表 + 中间档（4 ray）→ `docs/还债实测数据.md` §3.10。
   - ⚠ **`imgqa rtgi-motion` 对本题不敏感**（4 ray 与 8 ray 读数几乎相同 ⟹ 它量的是**真实运动**下的表现），
     别拿它当这条修复的判据。成本只有**解析估算**（8 spp ≈ 4.8 ms @ 720p 半分辨率，**非实测**）——
     `rtgi_trace` 那条 GPU 时间戳本身存疑（读成 0.000 ms，见 `docs/还债实测数据.md` §3.9 末），未查。
   - **未做**：更多 spp（16 / 32）与更强空间去噪（更宽 à-trous / 换引导核）的进一步对比；上面那个 trace 计时疑点。
10. ✅ **天空亮格 NEE（2026-11-08，门 `rtgi.sky_nee` 默认关）**：第 9 条把波纹压到「窄街机位仍看得见」的水平，
    本条治的是它没治掉的那一半 —— **天空表里那个重尾亮格**。
    - **问题现场**（用户窄街机位，绝对帧 128–143，量具 = `/shotburst` 绝对锚连拍 16 帧）：逐像素时序 std
      p99 **3.5246**、低频（32×32 块均值）时序 std max **1.2981**。
      🔴 **这两个数与第 9 条那组不可直接比**：第 9 条量在**出厂机位**（16 帧全窗 p99 1.82 / 低频 max 0.90，
      → `docs/还债实测数据.md` §3.10），本条量在**用户窄街机位**——同一构建换个机位 p99 就差一倍，
      所以「第 9 条说修到 1.28/0.90，第 10 条基线怎么是 3.52/1.30」不是回归，是**换了机位**。
      重尾的出处 = 烘焙汇总行那条既有读数：
      天空表 1280 面 **最大面均值 401.2 对平均辐亮度 0.78457 = 511×** ⟹ 同一个像素要么命中几何（L≈0.5）、
      要么打到那一格亮天空（L≈400）。8 spp 的余弦采样压住了**平均**方差，但那一格的样本仍只在「这一帧恰好
      有几条射线朝天」时才进来 ⟹ 时域 EMA 之后在大面积平墙上留下**空间相干的低频起伏**，眼睛读成流动的波纹。
      启动期实测：top-1 格吃掉全天空通量 **46.0%**，而它只占 Ω **0.011297 sr**（4π 的 0.09%）。
    - **实现（是一次划分，不是「找太阳」）**：启动期从 1280 个 `RtgiSkyCell` 按 `通量 = 亮度 × 分箱立体角`
      选 **top-1**（阈值 `fluxFraction ≥ 0.10`，不到就判「无集中亮源」自动禁用并**出声**）；复制一张
      **B-only 表**（top-1 的 `meanRGB` 置 0，三边平面逐字保留 ⟹ 两级查表仍定位得到它，只是查出来是 0）；
      🔴 **`rtgi_trace` 的 SPV 一字未改**，只把它的 `g_skyCells` 输入换绑到 B-only（方案 2 = 独立图内 pass，
      不是 shader 变体 —— 变体要重编 trace，逐位锚的前提就没了）；新增 `rtgi_skynee` compute pass
      （**trace 之后、temporal 之前**）对 A 格发**一根确定性阴影射线**，`E_A = L_A·cosθ·Ω_A` 过
      `rtgi_units::toRadiance` 换成链上的 L 加进 signal；temporal 改读 `rtgi_signal_nee`。门关 = 那条 pass
      与那张附件**都不在图里**、trace 仍绑**原**表（结构性旁路，不是运行时分支）。
      图声明层的判据 = `tests/test_render_graph.cppm` 那条「门开时 temporal **换名**吃新 signal」——
      它挡的是「插了 pass 但没人读它的输出」这种**图照编得过、画面照动、只是根本没接上**的形态。
    - **读数**（同一机位、同一构建，四行都是实测；全表 + 落盘物 → `docs/还债实测数据.md` §4.17）：

      | 指标 | 门关基线 | `rtgi.sky_nee=true` | 变化 |
      |---|---|---|---|
      | 逐像素时序 std p99 | 3.5246 | **0.3779** | 9.3× |
      | 32×32 块均值时序 std max（波纹本体） | 1.2981 | **0.0713** | 18.2× |
      | 相邻帧 mean\|Δluma\| | 0.3638 | **0.0245** | 14.9× |
      | 全帧均值 | 98.259 | 98.339 | **+0.081 LSB（+0.083%，~40σ）** |

    - 🔴 **排除「时域滤波变重」这个替代解释**（噪声变低有两种成因，不分开就是白说）：只把 A 格从余弦采样里
      拿走、**NEE 项不加回**（临时把 push 的 `sunEnabled` 写死 0，跑完还原）→ 全帧均值 **82.520**、
      p99 **0.3854**、低频 max **0.0579**；补回那根确定性射线 → 98.339 / 0.3779 / 0.0713。
      ⟹ **波纹整个来自那一格的样本**（拿走它就到位），而确定性那一项**加回零噪声**；时域参数一个没动
      也能到同样的水平。同一组数还给出 A 格值多少光：**15.74 LSB**（98.259 − 82.520，占全帧均值 16%）
      —— 下面那条残余的分母就是它。
    - **启动日志**（门开、出厂 env）：`天空亮格 NEE 启用 top-1 格 635 / 通量占比 46.0%（阈值 10%）/
      Ω 0.011297 sr / L (479.9313, 394.0383, 240.6429) / dir (0.5471, 0.4483, -0.7069)`。
      ⚠ 同一次启动还有一条 **WARN**：该亮格方向与 `configs/scene.lua` 的美术灯方向差 **104.7°**。
      NEE 的无偏性**不依赖**两者一致，但它说明这个 env 的亮源不是场景方向光指的那个方向 —— 属内容/一致性
      判断，不是本算法的缺陷。判据侧刻意**只出声不改数据**（静默覆盖美术是另一种错）。
    - **无偏性与鲁棒性**（判据 = `tests/test_rtgi_sky_nee_estimator.cppm` 的固定种子蒙特卡洛，对拍解析闭式）：
      把天空表**任意**切成 A / B 两半，一半交给确定性射线、一半交给余弦采样，**相加对任何 A 的选择都无偏**
      —— 「挑通量最大那一格」只是降方差启发式，不是正确性前提。三条实测：划分无偏（均值对闭式真值 100.75）、
      **故意选错格仍然无偏**（只是不降方差）、**均匀天空的余弦估计量方差恰好为 0**（⟹ 自动禁用不是妥协而是
      最优：对均匀天空做划分是**净亏**，把零方差变成非零方差）。四枚变异（忘零掉 A 格 / `>=` 改 `>` /
      删门关早退 / 漏 `toRadiance`）全部按预期行号红。
      ⟹ **换天空盒 / 体积云 / 多光源都不需要新逻辑**：重尾换位置就重算划分，最坏只**少赚降噪**，不会错图。
    - **残余**（→ 债-193，四条都没收）：① **+0.081 LSB 的系统性偏亮**（+0.083%；两臂各自 16 帧的均值漂移
      只有 ±0.012 / +0.006 ⟹ 约 40σ，**不在噪声里**）。机制（**不是读数**）：单格求积用 `skyCellCentroid`
      的方向，而精确量是 `L_A·∫_A max(0,N·ω)dω`；折算相对求积误差 0.081/15.74 = **0.51%**。
      🔴 **不是双计也不是漏计**（那两种形态的量级是 15.74 的整数倍，不是 0.5%）。精确球面三角形余弦积分 /
      面积重心未实现。② 上面那条 104.7° 内容不一致。③ 门**默认 false** ⟹ 出厂路径仍有波纹，开法 =
      `rtgi.sky_nee=true`；翻默认要重立出厂截图锚，属另一刀。④ `rtgi_skynee` **0.576 ms**、整帧
      **+0.703 ms**（§5 末有指针）；重尾拿掉之后 `rtgi_trace` 的 8 射线**可能可以降到 4**，**未测**。
    - **ReSTIR 是负结果，未提交**（改动在 `stash@{0}`，patch 在 `/tmp/opencode/restir_spike/saved/`）：
      低频 max 1.2981 → 1.3195（没动）、p99 3.5246 → **5.4943**（+56%）、均值 98.259 → 88.957（**−9.5%**）。
      🔴 **这不能证明 ReSTIR 无效**：那次 A/B 是「2 候选 + 复用」对「8 射线 + EMA」，K=2 本身就带 4 倍方差
      亏空，两个变量混在一起测不出算法性质；而 −9.5% 是 reservoir 的选中分布不按权重走（确定性「大者胜」）
      的 **bug**。**要再试的正确前置 = K=8 对齐采样率 + 先修选中分布**，否则测到的还是那个 bug。

## 7. 拍板与现状

六条都已定案（第 6 条 2026-11-06 结案，见下），本节不再有开放问题。

1. ✅ **compute 档现在就加**（已落地）。触发条件成立，异步形式 3 也用它；全屏 fragment
   原型没有采用——trace 的射线并行度、多输出、逐 pass 计时都更适合 compute 节点。
2. ✅ **trace 起步 = 半分辨率 1 spp**（已落地）。四分之一分辨率仍作为**目标帧率不达标**时的降级档。
3. ✅ **探针场 = 历史修复的先验**（已拍板，**未落地**）。不做"探针场 + 实时结果"的相加
   （双计且误差源混在一起）；history-fix 仍在 §6 刀 6。
4. ✅ **历史用「当前 + 历史 + 提交 blit」**（已落地）。没有采用 A/B 轮换——图的 `history`
   规则要求历史附件本帧被写，轮换会让"本帧只读的那块"没有写者而编不过。
5. ✅ **运动矢量 = 时域 pass 自己从 depth + 矩阵算重投影**（已落地）。不依赖 `velocity`
   附件（它只在 `aa="fsr"` 时存在且装饰在 light 之后）；per-object 动画仍等债-35。
6. ✅ **门开的验收口径（原「唯一未决」，2026-11-06 结案，未发生判据体系改动）**：担心的那个改动
   （逐位 → 「零 VVL + 图可分辨 + 收敛读数在容差内」）**没有发生**，因为它的前提是假的——
   「时域路径不能承诺逐位相同」混淆了「画面随帧变」与「同一帧不可复现」。实测：钉住绝对帧号
   （`--start-frame 64` → `/shotburst {"start_frame": N}`）后出厂实时档五次独立进程逐位相同。
   ⟹ `just gates` 第五步已纳入实时门，判据仍是**逐位相同**（外加两条 grep 守「实时链在图里」
   与「AO 通道是 rtao」）。零 VVL 由该步的 `just smoke` 继续守（并去掉了它的 `--set`，
   因为任何 `--set` 会让曝光带降级为只报不判）。口径细节与读数 → `docs/还债总账.md` 开头的验收锚声明块。

### 7.1 负知识：按下葫芦浮起瓢 = 路径歪了（2026-11-08）

静态水波纹修完（§6 第 9 条：8 spp + α 0.03）之后，用户窄街机位又报「推拉时门洞内闪烁」。
随后连续试了四组**局部旋钮**，每组都有读数、都能写报告，但整条序列是典型的「按下葫芦浮起瓢」：

- **α**（0.03 / 0.06 / 0.10）：只缩短「停下后还闪多久」；峰值 2.52→2.83→2.99（更差）、
  来向差 2.00→2.09→2.16（不降）、静止 p99 0.426→0.626→0.976（0.06 已超线）。
- **`kRelDepthTol`**（0.005 / 0.01 / 0.02 / 0.05 / 0.1）：收紧更差（链尾 +40% / +99%，被拒历史
  换回的是更贵的单帧 trace）；放宽到 0.05 拿到 −33% 但饱和，0.1 越过 shader 自己的「换面 >10%」
  边界；把门调到几乎不拒绝，仍有六成瞬态。
- **16 ray**（8→16）：静止地板 ×0.68（有效，符合 1/√2），运动瞬态 ×1.00、来向差 ×0.99（无效）。
- **`history_fix=false`**：峰值 +35%、来向差 +31% ⟹ 先验是帮忙的，不是来源。

直到**链中间量定位**才定案：瞬态生在 `rtgi_accum`（temporal 历史搬运），trace 输出
`rtgi_signal_nee` 里没有（0.7× 自身地板、与链尾相关 0.00）；历史长度 cut 后仍 49.3/64 ⟹
旧历史被**接受并搬运**，不是被拒绝重建。à-trous / 上采样不制造它，只把噪声压掉后让它显影。

**路径错在哪**：不是「参数没调对」，是**时间累积模型**（EMA + 深度-only 验证）本身不适配运动；
继续扫局部参数只会把错路走得更完整。标准答案是 ReSTIR GI（次级表面 + Jacobian + 可见性验证 +
temporal/spatial 重采样）；此前那个「天空-only、K=2、无空间复用」的 spike 不是标准算法，
负结果不算数。

**规则**（已进 AGENTS「给大模型」）：一个修复让另一个症状冒出来，先停；回到标准答案/根因测量，
判断是不是路径选错 / 撞帕累托边界；不要用更多局部旋钮把错路走完。

### 7.2 ReSTIR GI 实验（2026-11-08/09，门 `rtgi.restir` 默认关，不 dominance）

> 这是 §7.1 那条「路径歪了」的标准答案实验：把 EMA 的时间累积模型换成 ReSTIR GI 的
> reservoir 时空重采样。代码保留为**默认关的实验路径，不是产品链**；当前出厂仍是 EMA + 天空 NEE。

**实现**（4 条 compute pass + 半分辨率附件）：
- `restir_init`：K 个余弦候选（几何/天空）→ `MakeGIReservoir` + combine + 候选方差；写 3 张
  reservoir + 1 张 variance/meta，并写本帧 primary position/normal（`surface0/1`）。
- `restir_temporal`：上一帧 reservoir + 上一帧 primary G-buffer（`surface0/1` history）；
  重投影 + 表面匹配 + Jacobian + target PDF + 保守可见性 + combine + basic bias correction；
  `kMaxHistoryLength = 20u`、`kMaxReservoirAge = 1024u`。
- `restir_resolve`：`L = radiance · weightSum` + 方差 `L² + var` → 现有 à-trous/upsample。
- 门 `rtgi.restir` 默认 false；`rtgi.restir_candidates` 合法域 1..8、默认 4，越界拒启动；
  与 `sky_nee` 互斥（实验臂替换 trace/temporal/history_fix，天空 NEE 的输入不在链上）。

**读数（用户窄街机位；K=4，除注明）**：
- 静态能量：对单帧 8 射线 `rtgi_signal`，全帧 **+0.01%（K4）/ +0.07%（K8）**，四区 <1%；
  🔴 基准不能用收敛链——EMA + 先验自己把单帧均值移了 −1.39%。
- 方差：`fixed2 = L² + var`，à-trous 压制 12×，火点 0.132%→0.006%。
- 静态块均值时序 std（全帧）：EMA **0.00032**；K4 temporal 0.00125、K8 0.00122；无复用 K8 0.00325。
- 推拉瞬态（amp 0.04、5 位置、fwd+bwd；EMA 4.163 / 5.037）：
  - Stage 2（无上一帧 G-buffer）：K4 **18.00** / K8 16.34；接受率 100%，`J·qr` 偏置以 83% 权重压进来。
  - Stage 2.5（补 history `surface0/1`）：K4 **17.15** / K8 16.07；有符号 −2.24 → **−0.74**
    （EMA −0.77），`J·qr` 中位 0.9998、闭式偏置 ±0.5%，表面匹配在运动下确实拒 disocclusion
    （all-reject 0.2%、fallback 8.9%）。
  - **偏置修好了，幅度没降**：剩下的 17 是「合法旧样本被 20 帧权重拖住」的滞后，不是任何判据该拒的错。
- 窗长 Pareto（`kMaxHistoryLength` ∈ {0,4,8,12,20}，`kMaxReservoirAge=1024`；
  **判决线跑前写死**：瞬态 ≤ EMA 4.163 且 静止全帧块 std ≤ 0.00060）：

| M | 推拉瞬态 | 静止全帧块 std | 候选 |
|---|---|---|---|
| 0（k4n） | **2.947** | 0.00537 | 否（静态 9× 线） |
| 4 | 9.500 | 0.00303 | 否 |
| 8 | 12.628 | 0.00233 | 否 |
| 12 | 14.890 | 0.00173 | 否 |
| 20 | 17.079 | 0.00128 | 否（静态 2.1× 线，瞬态 4.1× EMA） |
| EMA | 4.163 | **0.00032** | — |

  **没有候选点**：两条轴同向单调、方向相反；ReSTIR 的新样本权重 `K/(K+M)`（M=20 约 17%）
  对 EMA 的 α=0.03（3%）结构上更短。判决 = **ReSTIR temporal 不 dominance，停止；不做 spatial**。

**Stage 3（k4n + spatial）实测否证（2026-11-09）**：交付面 p99 **47.32** / 32×32 块 std **9.92** /
推拉瞬态 **13.52**（EMA 2.75/2.21/4.16），只有全链 GPU **3.28 ms** 过线；机制 = spatial 把池子
合并到 M≈28，但方差通道 `.x` 仍是 init 的 K=4 候选方差，à-trous 看到更大的 L / 更小的相对噪声
⟹ 少混 ⟹ 逐帧噪声透到交付面。修它需要 **MIS 重算方差**，是新的算法工作，不是调邻居半径/阈值。
判决 = **ReSTIR 这条线停止，不做 spatial**；Stage 3 代码作为默认关实验保留（git 记录），
两个 bug（resolve 描述符映射、去噪尾下标）随分支修复并留档。

**Stage 4 门控修正（2026-11-09）**：用户手动 `rtgi.restir=true` 看到满屏黄色大斑块；
归因 Stage 3 `restir_spatial` 没有独立门，`restir=true` 被动带上它。拆成
`rtgi.restir_spatial` 默认 false + `rtgi.restir_history` 默认 0（k4n）；A/B/C/D 实测：

| 臂 | 配置 | p99 | 块 std max | 相邻帧差 | 目视 |
|---|---|---|---|---|---|
| A | `restir=false`（EMA） | 2.7475 | 2.2102 | 0.1325 | 干净 |
| B | `spatial=false, history=0` | 6.3933 | 1.4567 | 0.9620 | 细密小点 |
| C | `spatial=false, history=20` | 46.7463 | 3.2562 | 1.1042 | 细密小点+亮火点 |
| D | `spatial=true, history=0` | 47.3245 | 9.9162 | 8.5393 | 大块斑驳（用户截图） |

大斑块 = D；B/C 无大斑块，只剩太阳格小点/亮火点（下一步 sky NEE 集成或 boiling filter）。
机制自证：`history=0` 时 M(init)=M(temporal)=4（透传），`history=20` 时 4→24；
`restir=false + restir_spatial=true` 拒启动。

**Stage 5 太阳格 NEE 集成（2026-11-09）**：ReSTIR 与 `sky_nee` 共存；`restir_init` 绑 B-only 表，
`restir_resolve` 加确定性 NEE（同一份 sun 数据/`rtgi_units`，无第二份 π）。读数：

| 臂 | 配置 | p99 | 32×32 块 std max | 全帧均值 | Δ均值 vs EMA |
|---|---|---|---|---|---|
| A | `restir=false`（EMA） | 2.75 | 2.21 | 121.22 | — |
| B | `restir=true, sky_nee=false` | 6.39 | 1.46 | 115.03 | **−5.10%** |
| C | `restir=true, sky_nee=true, history=0` | 5.90 | 0.817 | 121.99 | **+0.64%** |
| D | `restir=true, sky_nee=true, history=20` | 3.87 | **0.408** | 121.73 | +0.42% |

B 的 −5.10% 是缺失的太阳格能量；NEE 补回后 +0.64%。太阳格小点 15/24 → 7/24；剩余 9 个是
非太阳格、K=4 候选方差。D 是唯一过 0.5 低频线的臂（0.408），但推拉瞬态 17.1；C 的 k4n
推拉 2.95（唯一运动赢 EMA 4.16），静态 p99 5.90。boiling filter 未做（NEE 已够）。
`restir_resolve.comp.slang` 此前**从未注册进构建**（ninja 零 target，磁盘上是孤儿 SPV）；
手工编译 HEAD 与孤儿产物逐字节相同，旧读数仍有效，但改这个 shader 会静默不生效——已补
`rgl_shader(restir_resolve …)`。ReSTIR 仍不 dominance；`restir`/`sky_nee` 默认仍 false，
出厂 EMA 不变。

**Stage 6 默认臂修正（2026-11-09）**：用户手动 `restir=true` 默认拿到 k4n（history 0），
巨量噪点/高频闪烁（相邻帧 28.6× EMA）。改默认：`restir_history` 默认 **20**（k4n 改为显式 0），
`restir` 分支 `.skyNee = rtgiSkyNee || rtgiRestir`（一次划分；legacy 仍只吃 `sky_nee`），
所以 `restir=true` 默认 = D（history 20 + 天空 NEE）。用户新机位
`{0.099650,0.071208,0.114535}` / target `{-0.005821,0.048969,0.150963}`：

| 臂 | p99 | 32×32 块 std max | 相邻帧 | 均值 |
|---|---|---|---|---|
| EMA | 1.0973 | 0.6350 | **0.0228** | 104.716 |
| 默认 D | 1.9545 | **0.5242** | **0.1570**（6.9×） | 105.361（+0.62%） |
| 显式 k4n | 5.2530 | 1.0322 | 0.6519（28.6×） | 105.706（+0.95%） |

旧机位 D = p99 3.8738 / 块 0.4081 / 相邻 0.3959（3.0×）；默认 D 仍不 usable，k4n 只作运动对照。
出厂锚 `a7f66306…` 4/4；legacy `sky_nee` 路径逐位不变；`just test` 1205/516194。两道街景机位
有 1–15 像素的逐帧非确定性（EMA 也有），exact-hash 锚在这两个机位只有 ~78% 可复现；
出厂默认机位 4/4 稳定。`main_rtgi_boot.cppm` 450/500，下一刀加代码前应先按生命周期拆。

**Stage 7 门洞 ROI 复核（2026-11-09，诊断机位，非正常验收）**：用户先报“`restir_spatial=true`
下门洞几乎不闪，但量具说闪”，随后追加“**实际移动时门洞是最严重的闪烁区；
EMA + `sky_nee=true` 仍有大面积弱波纹**”。复核 = 同一 above-scene 机位 64 帧**静止**连拍，
把门洞、树冠、白屋顶、全图分开量（Rec.709 字节域；1 LSB = 1/255；64×64 块均值，8 帧滑动
平均后的 std max = 慢闪，压掉逐帧颗粒）：

| 区域 | EMA 无 NEE | EMA + NEE | ReSTIR D | D + spatial |
|---|---|---|---|---|
| 门洞 | 0.061 | **0.004** | 0.015 | 0.323 |
| 黄色树冠 | 0.470 | **0.023** | 0.030 | 0.223 |
| 右上白屋顶 | 0.014 | **0.014** | 0.043 | 0.617 |
| 全图 32×32 max（位置） | 1.398（树冠） | **0.067（街道）** | 0.410（街道/水边） | 2.597（白屋顶） |

结论（**仅静止**）：门洞慢闪在四臂都 ≤0.33 LSB（D+spatial 的未平滑 64×64 max 是 0.53，
刚过 0.5 线），所以静止机位下“门洞不闪”成立；量具的 2.6 在右上白屋顶，不在门洞。EMA 的
静止可见闪在树冠（0.470），`sky_nee=true` 把它压到 0.023；`restir_spatial` 的门洞 0.323
反而比 EMA 0.061 差，它的收益只在树冠/街道（相对无 NEE 的 EMA），代价是白屋顶 0.617。
而 D（无 spatial）在门洞/树冠/白屋顶是 0.015/0.030/0.043，均低于 D+spatial；spatial 不是
必要的。**全局 p99/块 max 是“全图最坏块”，不是门洞指标；以后门洞验收用 ROI 低频块指标，
不用全局 p99/块 max。** ⚠ 本表是静止 64 帧，**不覆盖移动**；用户实测移动时门洞最严重、
EMA + `sky_nee=true` 仍有大面积弱波纹，移动闪烁必须用运动路径/重投影量具另测，不能用本表
否定。这是诊断机位，正常验收仍用旧窄街机位；读数 `build/rgl/doorway_metric/`。

**保留原因**：这是标准 ReSTIR GI 在本链上的完整实验（偏置、Jacobian、上一帧 G-buffer、Pareto），
负知识比代码本身值钱；门默认关，出厂锚 `a7f66306…` 不变。`M=0`（k4n）是运动优先备选
（2.947、约 3.85 ms），但静态块噪声 0.00537 是 EMA 的 17 倍；「运动切 k4n / 静止切 EMA」
是未实现的新命题，不在本条。原始读数（未入库，`build/` 持久）→
`build/rgl/restir_gi/pareto/pareto.md`、`stage25/`、`stage2/`。

## 8. 和异步形式 3 的关系

> **2026-11-06 用户拍板：形式 3 暂缓**。触发条件 = **动态脚本**（脚本能驱动天空盒渐变/环境变化），
> 不是“有夜景资产”本身：工程里有一套**用户自备**的夜空（`build/rgl/skybox/nightSky/`，不是
> Bistro 包内资产），但引擎既没有渐变功能也没有脚本层，硬编码一个 20s 定时器 = 把产品节奏
> 写进引擎，不优雅。届时的第一版是「按桶整份重烘 +
> 双缓冲」（全局均匀变化，不做脏块）；天空表跟桶、探针网格可更粗。渲染图 compute 档已落地，
> 下面的调度形状仍成立。

异步重烘（太阳变化、大范围动态）本质上是**把现在的烘焙逻辑按预算切块**：同一份命中着色、
同一份 TLAS、同一份 chunk 键（世界坐标区间），每帧只处理一部分脏块。它不是实时屏幕空间链的
替代，两者回答不同的问题：

- 实时链：这一帧屏幕上看到的像素，间接光是多少（含动态物体、含太阳刚变的近场）。
- 异步链：世界空间缓存里，那些这一帧没空重算的块，什么时候追上新的太阳/新的遮挡。

一旦图的 compute 档存在，异步链的调度形状就是「一个在帧首、按预算处理的 compute 节点」，
剩下的问题是数据形态（3D 纹理怎么声明成图附件、脏块表怎么表达、新旧缓存怎么按 confidence
混合），这些在 `docs/rtgi_plan.md` §8 与 §8.1 已有裁决，不在这里重复。第一版实时链不需要
等异步链，但两边的命中着色与 confidence 语义必须从第一天起共用，否则会变成两个实现。

> **相关但独立的另一条线**：AO 双通道（SSAO / RTAO，`ao.mode = "ssao" | "rtao"`，默认
> `ssao`）→ `docs/rtao_plan.md`。RTAO 复用同一枚 TLAS/ray query，乘在 **GI 间接漫反射**上
> （成本样本 0.10 → 2.46 ms，4 ray/pixel）；SSAO 仍乘 IBL 漫反射（出厂 GI 下无贡献，属设计）。
> 旧键 `rtao.enabled` / `ao.in_lighting` 已删（债-184 结案）。接触阴影（债-178）另开，不与
> 本链混。
