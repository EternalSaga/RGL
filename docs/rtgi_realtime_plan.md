# RTGI 实时路径（形式 2）：和渲染图结合的设计

> **状态**：`调研`（2026-11-05 立）。上游：`docs/rtgi_plan.md` §8（三种写法），
> `docs/compute_调研.md` §2 / §6 D1（compute 进入渲染图的挂账与触发条件），
> `docs/rtgi_gt_参考路径追踪.md` §5.5（表面探针读数、已有仪器、离线 bin 的五条前置约束）。
>
> 本文只回答一个问题：**逐帧实时的 RTGI 怎么住进现有渲染图**。不写实现，写形状、代价、
> 必须新增的机制、必须先测的读数、需要拍板的点。

## 0. 结论

1. **当前烘焙逻辑不能逐帧跑**，但它不是全部作废。可复用的是加速结构、命中着色、世界空间探针场
   （作为时域历史修复的先验）、以及 GT 参考通路；不能复用的是「每枚探针 1024 条射线、一次算完、
   结果存成 SH9」这套调度与数据形态。
2. 实时路径的数据产品是**半分辨率、逐像素的辐照度**：每帧每像素 1–2 条射线，先时域累积，
   再空间去噪，最后上采样到全分辨率。它和现在的 SH9 探针场是两种东西，不能互相替代。
3. 它必须作为渲染图的节点存在。所以第一步不是写 RTGI，而是**给 `RgPassKind` 加 compute 档**。
   这件事在 `docs/compute_调研.md` §6 D1 里被明确推迟，推迟条件写的是「形式 2 或形式 3 开工」
   ——现在条件成立。旧文档里「执行器分发明确不做」那句话是**推迟**，不是永久否决。
4. 图的扩展量是有限的，而且大部分机器已经在了：半分辨率附件（SSR 已有）、跨帧历史附件（TAA 已有）、
   渲染目标缓存跨 resize 的稳定槽号（已有）、`makeMappedCompute` 与描述符堆（已有）、
   逐 pass GPU 计时（已有）。真正缺的只有三样：compute 档、图像 storage 用法、compute 条的录制入口。
5. **先测吞吐，再写全链**。现在烘焙的射线吞吐（约 4–8 M ray/s）不能外推到实时形状：
   烘焙是「少量线程、每线程 1024 条串行射线」，实时是「每像素一个线程、1–2 条射线」。
   两者并行度差几个量级。第一刀必须是半分辨率 1 spp 的单 pass 吞吐测量；如果它压不进预算，
   后面整条链的预算都不成立，要先降分辨率或降采样数。

## 1. 当前烘焙能复用什么

| 能力 | 现状 | 实时路径怎么办 |
|---|---|---|
| TLAS / BLAS 生命周期 | 启动建一次，实例表可由 CPU 直写 | **原样复用**。动态实例进 TLAS 是形式 2 的另一笔账（`docs/rtgi_plan.md` §8.1 的钩子 1），不阻塞第一刀 |
| 命中着色（实例色、天空表、alpha-test） | `rgl/shaders/rtgi_probe_grid.comp.slang` 里按射线累加 | **抽成可 import 的公共函数**，实时追与 GT 追共用。现在探针烘焙和 GT 各有一份，是待还的重复实现 |
| 世界空间探针场（体 / 表面） | 已烘焙，SH9，门默认关 | **当时域历史修复的先验**：新露出的像素先填这个值，再被实时样本替换。不作为逐帧计算的主体 |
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
（前三刀，门默认关）是它的一个更简起点：

| pass | 种类 | 分辨率 | 读 | 写 | 跨帧历史 |
|---|---|---|---|---|---|
| `rtgi_trace` | compute | 1/2 | depth、gbuffer_normal、TLAS、scene data | `rtgi_signal`（rgb=L，a=表面/天空） | 否 |
| `rtgi_temporal` | compute | 1/2 | signal、hist、hist2、全分辨率 depth、scene TAA `prevViewProj` | `rtgi_accum`（rgb=L，a=历史长度）、`rtgi_accum2`（rgb=L²，rgba32f） | 读历史 |
| `rtgi_atrous0/1/2` | compute | 1/2 | accum、accum2、上一轮、depth、normal | `rtgi_atrous_a` / `rtgi_atrous_b` / **`rtgi_diffuse`** | 否 |
| `rtgi_commit` / `rtgi_commit2` | **blit** | 1/2 | accum / accum2（transfer） | hist / hist2（transfer） | **写**历史 |

顺序：`geometry → ao → rtgi_trace → rtgi_temporal → rtgi_atrous0/1/2 → light → transparent →
… → tonemap → rtgi_commit/commit2`（两条 commit 在图尾，所有对 accum/accum2 的读都先于它们）。
`light` / `transparent` 的 binding 52 采 **`rtgi_diffuse`**（第 3 轮 à-trous 的稳定输出名）；
`rtgi.slang::rtgiIrradiance` 的实时分支是唯一读取点，π 只在那里乘一次。
**未落地**：history-fix（新露出像素用探针场补初值）、全分辨率联合双边上采样；
à-trous 是半分辨率，消费者仍用双线性放大。`rtgi_atrous0/1/2` 的接线表在装饰器
`kRtgiAtrousStages` 与节点体 `RtgiAtrousSlots` 各有一份映射（名字常量同源，但映射本身是两份）
——下一刀合并成 `render_graph` 的导出常量并加单测，否则加轮次时可能只改一边。

## 3. 和渲染图结合

### 3.1 插在哪

内建 deferred 图的顺序是 `geometry → ao → light → transparent → tonemap`。实时链必须插在
`light` **之前**，因为 light 要采样 `rtgi_diffuse`；同时必须插在 `geometry` **之后**，因为
trace 要读 G-buffer 与 depth。`ao` 只读 depth，与实时链没有依赖，放前放后都行；建议放在 `ao`
之后，保持「depth 先转成采样布局，再给两个消费者共用」。

装饰器的锚点 = 图里 `kind == drawLight && state == "light"` 的 pass；找不到 = 拒启动（不静默跳过）。
这与 `decorateSsrPass` / `decorateTaaPass` 的 `decorationRefused` 纪律一致。G-buffer 契约表
（`kGBufferAttachments`）必须完整，否则也拒启动——实时 GI 是 deferred-only，和 SSR 同一条边界。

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
3. **`precheckPass` 加 compute 分支**：至少一个图像写；不许 colorWrite / depthWrite；
   读只准 `sampleRead` / `storageImageRead`；`state` 必须在新的 compute 词表里。
4. **`pass_vocabulary` 加 `computePass` 类别**与各 compute state 名。`RgStateScope` 现在有
   meshPass / fullscreenPass / internal 三档，加第四档同样会逼着改动所有按 category 分派的地方。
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
- **门开的逐位锚不能沿用 `just shot` 的哈希锚**。带时域历史的路径，项目已经有明确口径：
  `just regress` 的文档里写了「带时域历史的档不做位比」。门开的验收要换成：
  固定帧数 + 固定相机 + 固定太阳 + 固定采样序列下的**收敛值对 GT**，加上 `just regress burst`
  量周期、`imgqa temporal-residual-*` 量游动/拖尾。`just gates` 第五步（`rtgi-gate-on`）
  如果以后要纳入实时门，判据要从「哈希相同」改成「零 VVL + 图可分辨 + 收敛读数在容差内」，
  这是一次判据体系的改动，需要单独拍板。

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
| 单帧正确性 | 1 spp 的 E 是否无偏 | 同机位、同太阳，1 spp 平均 N 帧 vs 探针场 E；固定相机下均值应收敛，偏差随 N 下降 |
| 时域 | 重投影对不对、有没有拖影 | `just regress burst` 量周期；`imgqa temporal-residual-*` 量游动/拖尾；相机静止时历史应逐帧收敛 |
| history-fix | 新露出像素有没有黑洞 | 阳性对照：强制 `historyValid=0`，图像应回到「只有当前帧样本」的噪声形态，且没有整块黑 |
| variance | 方差能不能区分噪声与边缘 | 合成阶跃场景，方差在平坦区高、边缘两侧不应跨界 |
| atrous | 滤波有没有保边、有没有掉能量 | 滤波前后均值比（能量守恒）、边缘梯度比、对 GT 的误差随轮数下降 |
| upsample | 半分辨率到全分辨率有没有光晕 | 深度/法向不连续处的色差；与全分辨率参考（同一帧 4×spp 直接渲）比 |
| 端到端 | 收敛后是否比现在好 | 与 `rtgi.direct_gt` 的逐像素差（8-bit 字节域），和表面探针的 5.42 LSB 比；同时报收敛帧数 |

**不要发明感知指标**。现有仪器够用：`imgqa` 的 `temporal-residual` 家族、`gi-ab` 2AFC、
`just analytic` 的闭式解探针、`just regress` 的逐位/地板读数。加新指标要先证明它抓到了
现有指标抓不到的东西。

## 5. 开销

已知读数：

- 当前交付帧在 720p 下 GPU 约 **5.04 ms**（表面探针消费端 +0.59 ms 是旧格宽下的读数）。
- 体探针烘焙的吞吐约 **8 M ray/s**（2048 探针 × 256 射线 / 78 ms）；
  表面探针约 **3.7 M ray/s**（36.8M 射线 / 10 s）。两者都是「少量线程 × 长串行循环」，
  **不能**直接换算成实时吞吐。
- 720p 半分辨率 = 640×360 = 230,400 像素；1 spp = 0.23 M 射线/帧，2 spp = 0.46 M。

所以第一件事是测实时形状的吞吐。建议的预算门槛（需要拍板）：

| 项 | 建议上限（720p，半分辨率，1 spp） |
|---|---|
| `rtgi_trace` | ≤ 1.5 ms |
| 时域 + history-fix + variance + 3 轮 atrous + 上采样 | 合计 ≤ 1.0 ms |
| 整条链 | ≤ 2.5 ms（当前帧 5.04 ms 的一半以内） |

**2026-11-05 第一刀实测（bistro 出厂场景，AMD Radeon 8060S / RADV STRIX_HALO）**：
640×360、1 ray/pixel、workgroup 8×8、硬件 ray query，`rtgi_trace` **p50 0.594 ms / mean
0.595 / p95 0.629**（59 帧，独立复现三次），约 **388 Mray/s**；同帧其余 pass 里 geometry
2.32 ms、single shadow cascade 0.36–0.99 ms，trace 约占整帧 GPU 的 10%。CPU 侧同名 zone
0.006 ms（提交开销可忽略）。⚠ 这个数**偏保守**：`tMax` 当前是 1000 米的占位值，小场景里
miss 射线会跑满整条遍历；换成场景包围半径后应下降。**trace 已低于建议上限（0.594 < 1.5），
剩下的预算留给时域 / 去噪 / 上采样。**

如果 trace 一项就超过 2 ms，先降级：四分之一分辨率、隔像素、或 0.5 spp 棋盘格；
降级后仍要能对 GT 收敛，否则这套实时路径在当前机器上没有意义。

**2026-11-05 时域第一刀实测**（同一台机器、bistro、预热 64 帧、VVL 开）：`rtgi_temporal`
p50 **0.010 ms**、`rtgi_commit` **0.009 ms**（合计 0.019 ms）；`rtgi_trace` 0.609 ms。
时域臂 vs GT **2.730 LSB / RMS 7.563 / corr +0.9935**（1 spp 臂是 4.223 / 11.749 / +0.9836）；
预热后相邻帧残差 **0.3335 LSB**（修复前 4.09 = 基本没累积）；空间噪声比 rt/probe **0.996**
（1 spp 臂 1.267）；亮度比 rt/probe **0.9659**。时域这一档对 ≤1.0 ms 的预算没有压力。

**2026-11-05 去噪第一刀实测**（同一台机器、bistro、预热 64 帧、VVL 开）：方差 + 3 轮半分辨率
à-trous 后，vs GT **2.600 LSB / RMS 7.094 / corr +0.9944**（时域臂 2.730 / 7.563 / +0.9935）；
预热后相邻帧残差 **0.1245 LSB**（时域臂 0.3335，↓63%）；空间噪声比 rt/probe **0.981**
（时域臂 0.996）；亮度比 0.9660。逐 pass p50：trace 0.618 / temporal 0.022 / commit 0.010 /
commit2 0.018 / atrous0 0.067 / atrous1 0.055 / atrous2 0.045 ms——**整链 0.835 ms**，
去噪段 0.217 ms。

## 6. 分刀

每一刀都独立可发布，门默认关；前一刀的读数不成立就不进下一刀。

1. ✅ **图的 compute 档（机制，2026-11-05 已落地）**：`RgPassKind::compute`、图像 storage
   读写、compute 预检、`computeDispatchGroups`、执行器 dispatch 分支、`ComputeRegistry`
   与 `rtgi_trace` 的 state 占位都在。验证方式从原计划的「搬运件」换成了：纯 CPU 单测钉
   编译期形状（eGeneral barrier、不产 beginRendering 条目、三方匹配、dispatch 闭式、历史
   附件规则、Lua 词表）+ 四枚截图锚逐位不变。**残余**：执行器 `recordComputePass` 到真实
   shader 的端到端录制还没有消费者，随下一刀（`rtgi_trace`）验证；在那之前任何图带
   compute pass 都会在执行器构造期被拒（缺 `ComputeRegistry` 条目，点名 state）。
2. ✅ **吞吐 spike（2026-11-05 已落地，门默认关）**：`rtgi_trace` 半分辨率 1 spp，只写
   `rtgi_signal`，不接消费者。实测 **p50 0.594 ms**（640×360、59 帧、硬件 ray query、bistro）。
   残余两条：`tMax=1000` 是占位值（偏保守）；输出当前存**辐亮度 L**、不是乘过 π 的辐照度 E
   ——归一化常数留到接消费者那一刀与合成公式一起定（见 §2）。
3. ✅ **单帧消费（2026-11-05 已落地，门默认关）**：`light` / `transparent` 直接双线性采
   半分辨率 `rtgi_signal`（**没有单独 upsample pass**，省掉一趟；上采样留到去噪那一刀），
   在 `rtgi.slang` 乘 π。实测实时臂 vs GT **4.223 / 11.749 / +0.9836**，亮度比 rt/probe
   0.9613，噪声比 1.267（1 spp 预期）。已知残余：半分辨率双线性把噪声带进交付图、trace 存
   块左像素导致 0.5 全像素的恒定偏移、天空 `a=0` 未消费。
4. ✅ **时域累积第一半（2026-11-05 已落地，门默认关）**：`rtgi_hist`（history）+ 当前
   `rtgi_accum` + 帧末 blit 提交；`prevViewProj` 重投影 + 当前深度在重投影点的遮挡校验 +
   3×3 临时夹取；`historyValid` = 帧号 + hist generation 换代。实测 vs GT **2.730 / 7.563 /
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
   **未做**：全分辨率联合双边上采样（消费者仍双线性采半分辨率 `rtgi_diffuse`）；
   à-trous 的 stage 映射在装饰器与节点体各一份（下一刀合并）。
6. **history-fix（未做）**：新露出像素（`len` 低 / 遮挡拒）用探针场补初值；同刀把 temporal 的
   3×3 硬夹换成 `m1 ± k·sqrt(var)` 置信区间，并把相对深度遮挡判据换成世界空间距离 + 法向
   夹角（还 `kDepthTol` 与 à-trous `σ_d` 两条同源的债）。
7. **全分辨率联合双边上采样（未做）**：`rtgi_upsample` 读半分辨率 `rtgi_diffuse` + 全分辨率
   depth/normal，写新的全分辨率稳定名；顺手修掉 trace 取块左像素造成的 0.5 全像素偏移。
8. **翻默认**：门开成为出厂路径，重立截图锚（时域路径不承诺逐位相同，见 §3.6），
   更新 `just gates` 第五步的判据。
6. **翻默认**：门开成为出厂路径，重立截图锚（时域路径不承诺逐位相同，见 §3.6），
   更新 `just gates` 第五步的判据。

## 7. 需要拍板的点

1. **compute 档现在就加，还是先用全屏 fragment pass 做原型？**
   建议现在就加。触发条件已经成立，异步形式 3 也需要它；全屏 fragment 版本能更快出图，
   但 trace 的射线并行度、多个输出、逐 pass 计时都会别扭，最后大概率要重写一遍。
2. **trace 的分辨率与 spp 起步值。** 建议半分辨率 1 spp；四分之一分辨率作为预算不够时的降级档。
3. **探针场在实时路径里的角色。** 建议第一版只做「历史修复的先验」：新露出像素用探针场填初值，
   然后被实时样本替换。**不要**把探针场和实时结果相加——那会双计，而且两块误差源混在一起，
   读数无法归因。将来若要补屏幕外能量，再单独设计「按方向取探针场辐亮度」的回落项。
4. **历史用「当前 + 历史 + 提交拷贝」还是「A/B 轮换」。** 建议第一版照 TAA 的提交拷贝，
   不改图的 `history` 规则；省带宽的轮换留到有读数证明拷贝是瓶颈时再做。
5. **运动矢量。** 第一版在 GI 的时域 pass 里自己从 depth + 矩阵算重投影（和 TAA 同一套闭式），
   不依赖 `velocity` 附件——因为 `velocity` 现在只在 `aa="fsr"` 时存在，而且装饰在 light 之后，
   拿不到。等 per-object 动画（债-35）真正开工时，再把速度场提前成 geometry 之后的全员 pass。
6. **门开的验收口径。** 时域路径不能承诺逐位相同；`just gates` 第五步要不要纳入实时门、
   纳入后用什么判据，需要你定。这是判据体系的一次改动，不是实现细节。

## 8. 和异步形式 3 的关系

异步重烘（太阳变化、大范围动态）本质上是**把现在的烘焙逻辑按预算切块**：同一份命中着色、
同一份 TLAS、同一份 chunk 键（世界坐标区间），每帧只处理一部分脏块。它不是实时屏幕空间链的
替代，两者回答不同的问题：

- 实时链：这一帧屏幕上看到的像素，间接光是多少（含动态物体、含太阳刚变的近场）。
- 异步链：世界空间缓存里，那些这一帧没空重算的块，什么时候追上新的太阳/新的遮挡。

一旦图的 compute 档存在，异步链的调度形状就是「一个在帧首、按预算处理的 compute 节点」，
剩下的问题是数据形态（3D 纹理怎么声明成图附件、脏块表怎么表达、新旧缓存怎么按 confidence
混合），这些在 `docs/rtgi_plan.md` §8 与 §8.1 已有裁决，不在这里重复。第一版实时链不需要
等异步链，但两边的命中着色与 confidence 语义必须从第一天起共用，否则会变成两个实现。
