# compute 现状调研：图外 compute、渲染图边界、队列归属

> **2026-12-30 阶段 1 更新**：FSR 上采样也纳图了——`aa.fsr` 现为图内 `upscale` compute 节点
> （`FsrPassBody`）+ 图属 RT `upscale_out`（extentBase=swapchain），`externalConsumers` 与
> `kWorkFsrUpscale` 退役；图外工作申报只剩 `rtgi_tlas_refit`（TLAS 逐帧 refit/copy），图外 compute
> 客户只剩 TLAS refit 与 IZB/EVSSM 内部仍保留的模块侧同步。下文 §0/§1/§2 的 FSR/图外清单是历史快照。

> **2026-12-22 收口更新**：本篇 §0/§1/§2 的图外清单是历史快照；方向光 EVSSM 矩链、
> IZB（create compute + mask graphics）、点光 EVSSM（face graphics + moments compute）已全部
> 收进渲染图（新增 `RgAttachmentKind::externalImage` 与 `RgPassKind::graphics`/`GraphicsRegistry`），
> 图外 compute 只剩 TLAS 逐帧 refit/copy（AS build/copy，走 `RgOffGraphWorkDecl` 图外写申报 + 图产
> barrier；FSR 阶段 1 起也已纳图）。现行清单读 `kdx/scene/render_graph/render_graph_features_catalog.cppm`
> 与 `kdx/scene/render_graph/render_graph_feature_compiler_plans*.cppm`，别把下文旧表当现状。

> **2026-12-29 压缩**：原 §7.1–§7.21 的批次落地记录（约 1300 行）已删，原文见
> `git log --all -- docs/compute_调研.md`；本文只留定案、边界、负知识与 §7.22 收尾。
>
> 本篇 = 图外 compute 的事实基线 + 扩渲染图形态的定案载体。**读之前先读 §7.22**（现行切刀表与
> 「还剩什么」）；形态定案 = §2.1 / §6（扩资源词表 + plan-only），§5.2 那条历史否决仍然有效。
> 队列/设备数字绑本机，跨机先复测。

---

## 0. 怎么复算本篇的清单（反抄名单口径）

本篇的枚举是**快照**。口径给全，别信副本，要用的时候现跑：

| 清单 | 真相源 / 复算命令 | 快照值 |
|---|---|---|
| 引擎 compute 全集 | `ls kdx/shaders/*.comp.slang` | 9 枚 |
| 提交落点全集 | `grep -rn vkQueueSubmit kdx/*.cppm` | 14 处，**全部** `getGraphicsQueue()` |
| 图能表达什么 | `RgAttachmentKind` / `RgUsage` / `RgPassKind` 三个枚举本体（`kdx/scene/render_graph/render_graph.cppm`） | 见 §2 |
| 队列族现场 | `vulkaninfo \| grep -E "queueFlags\|queueCount"` | 见 §3 |
| 图外同步的对账管辖面 | `kdx/gfx/sync/offgraph_sync_impl.cppm` 的 `kComputeHazardEdges` + `kAttachmentSyncEdges` 两张表本体（**别信任何"已对账/零对账"的摘要**） | 快照 2026-10-15：compute↔compute 5 条 + 图附件 1 条已进机器管辖，其余归人工（管辖面与四类残留 = 债-119 行；原债-75 已结案） |
| 图属 transient 资源的生命周期机器在哪 | `RenderTargetCache` 本体（`ensure` 幂等 / `generation` 漂移 / `heapSlot` 跨 resize 复用三条语义看它，别信摘要）+ `pending_evictions`（延迟逐出台账） | 已建好，**RT 缓存只管 image**（§2.1）；buffer 附件的资源归模块、图侧只有按名注册的字节数（`git:docs/compute_调研.md` §7.17） |

---

## 1. 图外 compute 全景 —— 以及「为什么在图外」的**真实**原因

| shader | 录制函数 | 帧内位置 | 在图外的**真实原因** |
|---|---|---|---|
| `mip_gen.comp` | `MipGen::recordChain` | **启动期**（`texture_upload_*`） | **A 类：不逐帧** |
| `env_prefilter.comp` | `EnvPrefilter::recordPrefilter` | **启动期**（`texture_upload_cubemap`） | **A 类：不逐帧** |
| `cull.comp` | `GpuCull::recordCullPass` | 帧首，**独立 CB** | **B 类：提交模型** |
| `stream_fanout.comp` | `GpuCull::recordFanoutDispatch` | 同上，**独立 CB** | **B 类：提交模型** |
| `meshlet_cull.comp` | `MeshletCullService::recordDispatch` | 主 CB，`recordFixedDataPath` 后、pass 循环前 | **C 类：图表达不了依赖面** |
| `izb_create.comp` | `IzbShadow::recordCreateDispatch` | 主 CB，sandwich 在 shadow0 前后 | **C 类** |
| `izb_prime.comp` | `IzbShadow::recordPrimeDispatch` | 启动期一次性 | A + C 混合 |
| `evssm_moments.comp` | `EvssmShadow::recordFrame` | 主 CB，shadow0 之后 | **C 类** |
| `evssm_downsample.comp` | 同上（同一次 `recordFrame` 内） | 同上 | **C 类** |
| —（vendor FSR） | `FsrUpscaler::recordFrame` | 主 CB，tonemap pass 前 | **D 类：vendor 黑盒**（一次调用录完全部 job，无 per-pass 录制 API） |

**这个四分类是本篇最重要的一条结论**，因为「compute 该不该在图外」这个问题在历史上被回答错，
错就错在把 A 类和 B 类当成了 C 类的论据：

- **A 类（不逐帧）**：`mip_gen` / `env_prefilter` 的调用方是 `texture_upload_*`（资产上传路径）。
  它们**永远不可能**进帧图——帧图描述的是每帧的工作。**用它们当「逐帧 compute 该在图外」的先例是范畴错误。**
- **B 类（提交模型）**：`cull` 走 `cullCommandBuffers[frameSlot]`——独立命令缓冲 + 独立提交 +
  fence 读回。它在图外的原因是**它不在主命令缓冲上**，与「它是 compute」无关。**同样是范畴错误。**
- **C 类（图表达不了）**：这才是真原因——但**"表达不了"分两半，2026-10-28 只余下一半成立**：
  - ~~依赖面没有词汇~~ **已作废**：B2-3 给词表加了 `buffer` 档 + `storageRead/Write`，
    `MeshletCullService` 的两张表（`registerBufferAttachment`）与 IZB 的 head/nodes
    （`Renderer::syncIzbGraphAttachments`）**都已注册成图附件**。
    ⟹ 图**能表达**这些 dispatch 的依赖（谁产谁消 / 写上界对账），**只是不能调度它们**
    （`RgPassKind` 无 compute 档）。原句"图没有描述 buffer 的词汇"是 B2-3 之前的状态。
  - **位置表达不了（仍成立，但只对 IZB/EVSSM）**：它们的 sandwich 录在 pass 循环内、
    `beginRendering` **之前**（"barrier 已发射、renderpass 未开始"的缝隙），而图的节点是 pass。
    最硬的例子：`EvssmShadow` **连 `VkImage` 句柄都没有**（阴影图归 RT 缓存，本模块只有 heap 槽），
    它的依赖靠一条**全局 stage barrier**（`stageBarrier`，无句柄、纯执行依赖）表达——
    这种形态在「attachment + layout」模型里**根本写不出来**。
  - ⚠ meshlet_cull 与 FSR **不继承**这条借口：两者都落在干净的帧边（前者在 pass 循环之前，
    后者 `fsrTonemapPassPre` 在 tonemap pass 之前）。**别把 IZB/EVSSM 的特殊位置当全类理由**——
    那正是本节点名的"把 A/B 类当 C 类论据"的同一个错，只是换了两个类。
- **D 类（vendor）**：FSR 是黑盒，图连"它内部有几个 pass"都不知道，谈不上纳图。

---

## 2. 渲染图的真实边界

三个枚举本体（**图的全部词汇表**）：

- `RgPassKind` = `drawMesh` / `blit` / `drawLight` —— **仍无 compute 档**（图因此**不能调度** compute）
- `RgUsage` = `colorWrite` / `depthWrite` / `sampleRead` / `transferRead` / `transferWrite` /
  **`storageRead` / `storageWrite`**（buffer 档）+ **`storageImageRead` / `storageImageWrite` /
  `storageImageReadWrite`**（image 档；readwrite = 同一引用内节点体同时读+写，eGeneral，
  仅 compute/graphics，2026-12-30 为 FSR ping-pong 双槽补的最小 parity 语义）—— storage 读写
  **已由批次 B2-3 加入**，⟹ 图**已经能表达** compute 的依赖面（谁产谁消 / 写上界对账）
- `RgAttachmentKind` = `swapchain` / `depth` / `offscreen` / `depthOffscreen` / **`buffer`** ——
  buffer 档**已由 B2-3 加入**（首发客户 = `MeshletCullService` 的两张表；IZB 的 head/nodes
  同样已注册，见 `Renderer::syncIzbGraphAttachments`）。图对 buffer 档**不产生布局链**，
  只产生**校验**（枚举注释自己写明"三条差别都是机制而非细节"）

⚠ 本清单 2026-10-28 前写的是「`RgUsage` 无 storage 读写」「`RgAttachmentKind` 无 buffer kind」
两条——**那是 B2-3 落地前的旧状态，方向是低估**（本篇 §0 的规矩是"名单口径读枚举本体"，
结果这份名单自己过期了而没人拦：文档检查只查悬空指针，不查枚举成员）。

图的产出 = 每 attachment 的**最终 layout** + `beginRendering` 的 layout 条目 + `RgBarrierPlan`
（pass 间 barrier）。`usageInfo`（`render_graph_usage.cppm`，B2-3 起是兄弟分区 `render_graph:usage`）
 是 usage → {layout, stage, access}
的**唯一推导点**——加 compute 必改它（配套的两个角色判据 `isWriteUsage` / `isReadUsage` 同改）。

⚠ **kind 的校验落点分两处，别记成一处**（2026-10-14 实测，先前本行写「`precheckPass` 按 kind
查词表，未知 kind 直接抛」是把两处混了）：

| 校验 | 位置 | 形态 |
|---|---|---|
| **附件级**（格式 / extent / extentScale / history 四张 kind 白名单） | `registerAttachment` 调的四个 `validateAttachment*`（`render_graph_impl.cppm`，**行号会漂故不写**） | 返回 `std::unexpected(RenderGraphInvalid)`，**不抛** |
| **pass 级** | `precheckPass`（同文件） | 只按 `pass.kind` **三路分派**，不查任何 kind 词表 |
| **执行器构造期**（state 按 kind 分档、段名查词表） | `validateRenderGraphForExecutor`（`vkrenderer_impl.cppm`） | `throw std::runtime_error` |

⟹ **当年（B2-3 落地前）加 buffer 档要改的是第一行那四处 + 三个 kind 谓词**（`aspectOf` /
`isRtBackedKind` / `isDepthKind`，同文件 `render_graph.cppm` 的四个 kind 谓词段），而 `aspectOf`
对未知 kind **回落 `eColor`** = 一个静默的错方向，新 kind 必须显式给出取值而不是靠回落。
（这段留作**加下一档时的施工图**，B2-3 已按它做过一遍。）

🔴 **「compute 不进渲染图」是伪结论（owner 2026-10-28 拍板）。**

它历史上被换成过两个说法，**两个现在都不成立**：

1. 「图只跟 image attachment 的布局链」——**已被 B2-3 自己打破**（buffer 档 + storage 读写都进了词表，
   meshlet_cull 与 IZB 的表都已注册成图附件）。图**能表达** compute 的依赖面，只是**不能调度**它。
2. 「图没有 compute 的词汇」——同上，词汇有了，缺的是 `RgPassKind` 的 compute 档。
   **那是"没扩"，不是"不能扩"。**

**唯一仍然成立的结构性理由**（2026-10-28 实测执行序，`vkrenderer_passrec.cppm` 的 pass 循环）：

```
emitBarriers(pass.barriers)     ← 图的 barrier 已发射
izbLightPassPre(...)  /  evssmLightPassPre(...)     ← sandwich 住在这个缝隙
beginPassRendering(...)         ← renderpass 才开始
```

IZB / EVSSM 的 barrier 位置在 **renderpass 寿命之内**（"barrier 已发射、renderpass 未开始"），
而**图的节点是 pass**——表达不了 pass 内部。⟹ 就算给 `RgPassKind` 加 compute 档，这两位也住不进去。

⚠ **但这条不适用于落在帧边的 compute**：meshlet_cull（pass 循环之前）、以及 RT 线要加的逐帧 RT pass
都不继承这个借口。**别拿 IZB/EVSSM 的特殊位置当"全图外"的理由**——那正是 §1 四分类点名的
"把 A/B 类当 C 类论据"的同一个错，只是换了两个类。

🔴 **plan-only 那条边界约束的是"谁发 barrier"，不是"谁调度 pass"**（§5.2 B 档那条**仍然有效**的否决：
图代发 barrier ⟹ 模块无从返回真实布局 ⟹ `layoutDrift` 对账变恒真）。
（P3b 起的例外 = 经长程计划裁决的两条：① AS build→ray query，图产 `RgMemoryBarrierPlan`，
执行器在首个 `scene_tlas/asRead` 读者 pass 前发；② DI 灯 buffer copy→读者，图产
`RgBufferBarrierPlan`，句柄按名注册表解析、在首个 `di_light_buffer/storageRead` 读者前发。
模块侧的其余 AS/buffer 边不动。见 `git:docs/渲染图重构_长程计划 §P3`。）
**它推不出"不该有 compute pass 档"**——这两件事在本篇与 `offgraph_contract` 里被混用成一件了。

**定案（owner 2026-10-28）**：真正的渲染图化**推迟**到**逐帧实时**（`docs/rtgi_plan.md` §8 形式 2）
或**后台异步**（形式 3）开工时再裁。在此之前，图外那层照旧扩，但**每次扩面要记得这是在加深
债-16 ②「两套执行世界观」**，不是中性接线。

**2026-11-05：触发条件成立，第一刀已落地（机制）**：`RgPassKind::compute`、图像 storage 读写
（`storageImageRead/Write` → `eGeneral`）、compute 预检、`computeDispatchGroups`、执行器 compute
分支（pass 循环内、`emitBarriers` 之后、`beginRendering` 之前，录完 continue）与
`ComputeRegistry` 都已进仓；现行实时链 = **ReSTIR 生产段 + 共享 à-trous/上采样**（门
`rtgi.realtime`；legacy `rtgi_trace` / `rtgi_temporal` / `rtgi_history_fix` 已于 2026-12-09 退役，
旧设计稿删除）。同批把 `sampleRead` 的 stage 改宽为 `AllGraphics | ComputeShader`
——`ALL_GRAPHICS` 位不含 compute，不改宽就是 compute 采样 image 的静默漏同步。ReSTIR 规格 →
`docs/restir_spec.md`。

**图的边界之外、本来就不该进图的部分**（这些不是债，是设计）：descriptor/sampler heap 的
host-write barrier、scene data staging 拷贝、swapchain 信号量、帧槽 fence。
任何"扩图"方案都不该碰它们。⚠ `RgAttachmentKind` 一旦有 buffer 档，**最大的诱惑就是把 scene
data staging 塞进来**——这条拒绝要落进**附件级校验的失败分支**（`registerAttachment` 那条链，
🔴 不是 `precheckPass`，见 §2 的校验落点对照表），不能只写在这里。可执行形态 = 「buffer 档名
必须在 C++ 注册表里，未注册即拒」一条规则，五类诱惑一起杀掉。

### 2.1 但边界上的**机器**已经建好了（2026-10-14 重裁时实测）

拆墙的前提不是"重新设计一套"，而是下面三条已在场的既有事实：

1. **transient 生命周期已经是声明驱动的**。`RenderTargetCache` 已是完整的 transient 管理器：
   按名幂等 `ensure`、extent/format 漂移 → `waitIdle` 后重建 + `generation+1`、消费者按
   generation 重置布局追踪、`heapSlot` 首建领槽且**跨 resize 复用**（管线 baked 的槽号永久有效）。
   而它的驱动源就是编译图的附件表（`Renderer::ensureOffscreenAttachments` 逐帧遍历
   `CompiledRenderGraph::attachments`）。**"在声明图里管 transient 生命周期"这一半不是待建项。**
2. **图外 compute 已经在按图声明的身份与名字挂/取资源**。三个 sandwich 钩子的挂点判据就是图声明的
   pass 身份（`pass.kind` + `pass.state`），FSR 的两个图属输入也是按**编译图里的附件名**去 RT 缓存取
   （`vkrenderer_offgraph.cppm` 的 `fsrTonemapPassPre`，其注释还写了为什么不传句柄）。
   ⟹ **位置契约本来就是数据，只是它现在活在 C++ 的字符串比较里，不在图里。**
3. **词表缺失已经在制造形态扭曲**：velocity 是计算结果，因图无 compute 档而由全屏 `drawLight` 产
   （§5.3——注意它三条理由里"vertex 开销可忽略"那条**仍成立**，所以这条是"理由之一作废"，不是纯被迫）。

**模块侧的对照代价**（同一件事的更差做法，实测）：IZB 门开时若 extent 漂了，重建的是**整个模块对象**
（含 shader 与描述符）；RT 缓存做同一件事是"换一张图、槽号不变"。EVSSM 的矩图同理住模块里。
无 erase 路径的隐患另记 §8。

---

## 3. 队列归属：独立 compute 队列**从来没被拿到过**

> ⚠ 本节描述的是**处置前的现场**（那些成员现已删除，处置见 §3.1）；留着是因为**根因分析仍然有效**
> ——它解释的是"为什么独立队列这件事不能靠常驻句柄解决"。

本机队列族现场：

| family | flags | queueCount |
|---|---|---|
| 0 | GRAPHICS \| COMPUTE \| TRANSFER \| SPARSE | **1** |
| 1 | COMPUTE \| TRANSFER \| SPARSE（**无 graphics**） | **4** |
| 2 / 3 / 4 | video decode / video encode / sparse | 1 / 1 / 1 |

把 `QueueFamilyManager` 的选择逻辑跑一遍（规则原文见其类注释）：

| 角色 | 规则 | 落点 |
|---|---|---|
| Graphics | 首个带 eGraphics 的族 | family **0** |
| Compute | 首个带 eCompute 的族 | family **0**（family 0 就带 COMPUTE，先被扫到） |
| Transfer | 优先「仅 TRANSFER 不含 graphics/compute」的专用族 | family 1 有 COMPUTE ⟹ 排除；family 4 只有 SPARSE ⟹ 无专用族 ⟹ 回落 family **0** |

再由 `allocateQueues` 在 family 0（queueCount=**1**）上发号：Graphics 拿 index 0；
Compute 与 Transfer 走到 `else` 分支 `{familyIdx, maxAvailable - 1}` = **{0, 0}**。

⟹ **三个角色是同一条物理队列。** `DeviceContext` 的 `computeQueue` / `transferQueue` 两个成员
注释写「保留给未来使用，当前未用」，且**连 getter 都没有**（`grep getComputeQueue kdx/` 为空）
——不是"闲置"，是**从没被读过的死状态**。

**根因是选族规则，不是"没需求"**：`Compute = 首个带 eCompute 的 family`，而**任何有图形队列的
桌面/APU 上 family 0 必然带 COMPUTE** ⟹ 注释里「Compute 无匹配时回落 graphics family」这条路径
**恒真** ⟹ 真正独立的 compute family（本机 family 1：**4 条** COMPUTE|TRANSFER 队列）**永远选不到**。
NV / Intel 同理。

**全部 14 处 `vkQueueSubmit` 都打 `getGraphicsQueue()`**（cull CB 也是——独立 CB ≠ 独立队列）。

### 3.1 处置（D3 定案 2026-10-14，已执行）：删，不是修

**删掉 `QueueFamilyRole` 三角色 + `computeQueue` / `transferQueue` 两个成员 + 两个白建的命令池**，
`QueueFamilyManager` 退化成"取首个带 eGraphics 的族、申请其 index 0 一条队列"。三条定案理由：

1. **删才是零行为变化，修才是引入差异的那一方**。`allocateQueues` 的 else 分支把 Compute/Transfer
   钳回 index 0 且**不再增长计数** ⟹ `vkCreateDevice` 现在要的就是 family 0 × 1 条队列，
   删掉两个角色后 create info **一字节不变**；反过来"Compute 优先不含 graphics 的族"会真的多要
   一个 family（本机 family 1），跨设备形态还不一致（Intel 单族 = 不变，NV / AMD = 变）。
2. **"独立 compute 队列"不是设备保证，是运行期查询结果**（很多设备的族是全功能的）。把它建模成
   常驻成员 ⟹ 在单族设备上 `computeQueue == graphicsQueue`，那个句柄永远半真半假、注释永远得挂
   着"可能与图形同一条"。**修选族规则修不掉这个误导，只有删能修掉。**
3. 修规则 + 加 getter 的**收益是 0**：B1/B2 不碰队列，D4 已定"不做"。而删的收益立刻兑现——
   误导消失、少两个成员、少两条同 family 上的 `VkCommandPool`。

**护栏（已落地 + 变异实测）**：`tests/test_device_primitives.cppm` 的 gpu 用例钉三件事——只申请一条
create info、只申请一条队列、family = 首个带 eGraphics 的族（测试里**独立重算**当第二实现）。
变异实测（2026-10-14）：把期望的 `queueCount` 改成 2 ⟹ **红**（断言非空转）。

⚠ **这条护栏的作用域要连着读，别当成全变异覆盖**：
- "取第一个还是最后一个 graphics 族"那一支**在本机测不出红**——本机只有一个 graphics 族
 （family 1 是 compute-only），"第一个"与"最后一个"是同一个值 ⟹ 那一支是**跨设备护栏**。
- "重新加回一个角色"在本机同样**不可区分**：旧版三角色在本机坍缩成一条 create info / 一条队列
 （这正是"删是零行为变化"的同一件事）⟹ 输出面区分不了新旧实现。
⟹ 本用例的真实价值 = 钉住"**不再多要队列**"这个决定 + 跨设备的选族正确性；它**不是**用来证明
"删除改了什么"——删除本来就不该改行为。真正防住"又长出常驻 compute 句柄"的是**编译器**
（成员已不存在，写 `getComputeQueue()` 直接编不过），测试只兜"多要队列 / 选错族"这一半。

**将来真要第二条队列时的形态（三条，缺一不做，同步写进 `QueueFamilyManager` 类注释）**：
① 能力查询返回 `optional` + **查不到就打日志出声**，禁再建常驻成员；② 提交面分叉的两个必要条件
= 查询真的拿到独立族 **且** 图派生的"本帧无消费者"集合非空（B2 批次的产物；记录 → `git:docs/compute_调研.md` §7）；③ 跨界资源的
queue-family 所有权转移要一并补（全仓现为 0 处）。**删掉的那两条"专用 transfer 族 / compute 回落"
分支正是"假装独立队列是通用能力"的地方——留着它，下次长回来的还是常驻句柄。**

---

## 4. 正确性现状：三处只靠录制顺序 + buffer 侧零对账

| dispatch | barrier 谁发 | 位置契约有无机器校验 |
|---|---|---|
| `MeshletCullService` | 服务自己（buffer 侧 `MemoryBarrier2`） | **无**——三条前置约束只活在 `recordMeshletCullDispatch` 的注释里 |
| `IzbShadow` | 模块自己（layout sandwich） | **有**——A 档 `layoutDrift` 对账（`recordFrame` 返回真实布局） |
| `EvssmShadow` | 模块自己（全局 stage barrier） | **无** |
| `FsrUpscaler` | vendor 内部 + 调用方手补 | **无** |

**债-75**：buffer 侧约 15 条逐帧手写 barrier，**零对账护栏**（图外布局对账只管 image）。
⚠ **本节是问题陈述**：这条债已由批次 B1 三刀还掉（2026-10-14 → `git:docs/compute_调研.md` §7.4 / §7.7 / §7.8），
残留缺口拆成 **债-117**（2026-10-15 并案入债-119：compute↔compute 漏登记已由 B2-2 构造期对账守住，剩余 = 非 compute 参与者 + 无句柄执行序边）。下面那段「VVL 实测不成立」的查证**仍然有效**
——它正是"为什么要立机制而不是指望层"的理由，不随债结案而失效。

**「缺 barrier VVL 会报」实测不成立**：descriptor heap 上的 buffer 访问，syncval **开不开都 0 条**。

最具体的一例（`vkrenderer_offgraph.cppm`，FSR 输出 → tonemap 采样读，代码注释原文要点）：

> ③ FSR 输出 → tonemap 采样读：**必须补执行依赖**（缺了是 UB，不是"可能慢一点"）。
> 为什么图属 barrier 覆盖不到：FSR 的输出图不是图附件（零拷贝烘采样槽），而本 pass 的全部图
> barrier 都物化在 `fsrTonemapPassPre` 之前。
> 🔴 **VVL 抓不到**：布局本身是对的（输出常驻 GENERAL，GENERAL 可采样），缺的只是
> compute-write → fragment-read 的**顺序**——「布局对、缺顺序」正是 syncval 的盲区。

⟹ 三处正确性**只靠录制顺序恰好正确**，且**没有机器能抓到它变错**。这是本次调研找到的最实的风险。

---

## 5. 历史裁决：三条，其中否决 1 已于 2026-10-14 重裁推翻

| 裁决 | 载体 | 现状 |
|---|---|---|
| **否决：render graph 增 compute pass kind** | `docs/还债总账.md` §3 | ✅ **2026-10-14 重裁：推翻**（原理由不成立，§5.1；触发条件已满足）。**形态 = 扩资源词表 + plan-only，定案见 §6 D1** |
| **否决：14.4b B 档（图外资源用 external-use 声明交图代发 barrier）** | `docs/phase14_plan.md` §1.21 六 | **理由成立**，其理由③是本任务的**硬约束**（§5.2）⟹ 它就是 §6 D1 的 plan-only 红线 |
| **定案：velocity 走全屏 `drawLight`，不新增 compute kind** | `docs/phase14_plan.md` §1.10 修正一 | 成立，但它的理由①已被 ★1-a2-i 部分推翻（§5.3） |

### 5.1 否决 1 的理由为什么不成立

原理由：「违背既有架构不变式（"compute 全在图外"，cull/mip_gen/env_prefilter 三处先例）」。
拆完这三处"先例"（§1 的 A/B 分类）：两处是**范畴错误**，剩下的四处逐帧主 CB compute
（IZB / EVSSM / meshlet_cull / FSR）**全是"图没有 compute kind"的结果而非理由** ⟹ 自我论证。

**触发条件也已满足**：否决时写「等出现第三个需要图内 compute 的新功能再做」，当时数到 2（IZB / EVSSM）；
此后新增 meshlet_cull（★1-a2-i）与 FSR upscaler 两枚。

### 5.2 仍然有效的硬约束（任何新方案绕不过）

B 档否决理由③：**barrier 改由图发 ⟹ 模块无从返回真实布局 ⟹ A 档 `layoutDrift` 对账失去断言输入。**

一般化成一句：**声明不能替代「发 barrier 的人返回真相」。**
这是本项目唯一一次为「护栏 vs 便利」做过正式裁决，判据是硬的（B 档的"少写代码"是收益，
但它把运行期断言换成了编译期声明）。任何"扩图"方案必须保住这个性质——
即形态必须是 **申报 + 对账（双向）**，不能是 **声明 + 代做**。

### 5.3 velocity 定案的理由①已失效（但定案本身不必翻）

当年三条理由：① 图无 compute kind ② 不碰闲置 computeQueue ③ 全屏 draw 的 vertex 开销可忽略。
① 已由 §6 D1 定案消掉（词表要扩了）；② 见 §3——那条队列**不存在**，"不碰它"不是成本而是**没得碰**；
③ 仍成立 ⟹ **D1 定案不要求 velocity 改形态**。它真正的待办不在本篇：闭式解（两条 spin 矩阵 + 深度）
在出现 per-entity 动画时先失效的是**正确性**不是开销，那笔账住 `docs/还债总账.md` **债-35**。

---

## 6. 决策点（D1–D6 **全部已定案**，无未决项；D5 / D6 = 2026-10-15）

- **D1 推翻否决 1 吗？→ ✅ 定案：推翻。形态 = 扩「资源词表」，且第一版 plan-only。**
  用户 2026-10-14 拍板。原三形态的处置：**(a) 保留**为这套形态的对账半边、**(b) 是它的产物**、
  **(c) 的"执行器分发"当时明确不做；2026-10-28 二次重裁把它挂到形式 2/3 触发，2026-11-05 已按
  该触发条件落地 `RgPassKind::compute` 档（§2），但 barrier 仍不交给图去发（plan-only 不变）**。
  定案形态四条：

  1. `RgAttachmentKind` 加 **buffer 档**、`RgUsage` 加 **storage 读/写**——**打的是 §2 当时那条范围限制**
     （图只跟 image attachment 的布局链），不是打"没有 compute pass kind"那个症状。依据 = §2.1。
     ⚠ 本条**已落地**（B2-3），而它打的那条限制**也随之作废**——现状与剩下的真限制见 §2。
  2. 🔴 **plan-only 红线**：图出**计划 + 校验**，节点体**仍由模块录、仍由模块返回真实布局 / 真实发出的
     barrier**，执行器现场核对。**第一版不许让图发 barrier**——一旦图代发 barrier，模块就无从返回真相，
     A 档 `layoutDrift` 那类对账对这类节点**变成恒真**，正是 §5.2 那条**仍然有效**的否决（B 档）的形态。
     落地形态因此很具体：pass 循环里那几个硬编码 sandwich 钩子改成**按图声明的节点表驱动**，
     **钩子内部一行不改**。等那批判据能红（记录 → `git:docs/compute_调研.md` §7），再单独裁"要不要让图发 barrier"。
  3. **尺寸与句柄由 C++ 按名注册，Lua 只声明"存在 + 谁产谁消"**。理由：buffer 的字节数是
     f(renderExtent)（IZB 的 nodes / mask）或 f(资产量)（meshlet 标志表），而算这个字节数的函数今天
     就在模块里——让 Lua 声明尺寸 = 给同一事实开第二份载体。**dispatch 实际写的上界必须与 ensure 出的字节数对账。**
  4. **拒绝面**：scene data staging / heap host-write / pushData / 信号量 / fence 一律不许声明成附件
     （§2 那五类），且拒绝要落进**附件级校验的失败分支**（= `registerAttachment` 那条链，
     🔴 **不是 `precheckPass`**——那是 pass 级、不查 kind 词表，落点见 §2 的三行对照表）。
     可执行的形态是一条**双向规则**：buffer 档附件名必须在 C++ 侧注册表里（注册 = 提供算尺寸的
     函数），**未注册即拒**——这一条同时杀掉那五类诱惑（它们都不在表里），而不是靠列黑名单。

  改动面以**符号本体**为准，本文不维护落点清单：三个枚举 + `usageInfo` + `precheckPass` +
  barrier 物化函数（现返回 image 形状）+ 执行器的逐附件布局追踪表（现按"每槽一个 image layout"建模）。
- **D2 第一个吃螃蟹的模块选谁？→ 改成 EVSSM 矩图**（原选 meshlet_cull，那是从"申报面"出发的排序，
  在定案形态下不成立）。新排序与理由：
  ① **EVSSM 矩图**——它是 **image** ⟹ 走**已有**的 RT 缓存路径；搬过去**删代码**（模块不再持
  私有 `VmaImage`、不再自领 8 个 Runtime 段 per-mip storage 槽）。
  ⚠ **2026-10-14 实测修正本行原文的三处过度承诺**（原文：「**零新机器**」「模块不再持私有图、
  **不再自己管重建**」「依赖从全局 stage barrier 变成**可声明的** storage-write → sample-read 边」）：
  - **不是零新机器**：矩图要 **8 个 per-mip storage 视图 + 1 个全 mip sampled 视图**，而 RT 缓存
    现在只支持「一个 image + 一个 view + 一个 `SAMPLED_IMAGE` 堆槽」（`RtAttachment` 的
    `hasSampleDescriptor` / `sampleViewCreate` 是**单个**描述符链）⟹ 得先给它长出**多描述符附件**
    能力。这一刀的真实内容 = 扩 RT 缓存 + 迁入，不是纯搬。
  - **「不再自己管重建」对 EVSSM 收益为零**：它本来就不重建（尺寸 = `kShadowMapSize` 与窗口解耦、
    构造门位早退）。判据 7 因此恒真，口径已就地改准（见 `git:docs/compute_调研.md` §7 判据 7）。
  - **「变成可声明的边」要说清是哪种可声明**：EVSSM 那 9 条全局 stage barrier 早在 B1b 就换成了
    3 个边名（`offgraph_sync`），而 plan-only 红线 ⟹ **图不代发 barrier** ⟹ 迁入的收益是
    「依赖变成图**可校验**的对象」（校验有没有未申报的写后读），**不是**「图替它发」。
    把它读成后者就会去动 B3。
  ② **meshlet_cull** = **buffer 档首发**（零 image、纯 buffer、位置契约最明确），要新 kind，第二刀。
  ③ **IZB 放最后**——sandwich + 已有 A 档护栏，动它必须保住既有对账（§5.2 的断言输入不能断）。
- **D3 `computeQueue` / `transferQueue` 怎么处置？→ ✅ 定案并执行：删**（2026-10-14，本仓一贯
  "宁删不留假能力"）。判据与"将来怎么拿第二条队列"的三条形态 → §3.1（本条不再重述）。
  连带删掉的还有 `applyRoleFallbacks` 里"专用 transfer 族 / compute 回落"那两条分支——
  **那段逻辑正是"假装独立队列是通用能力"的地方**。
- **D4 队列归属要不要一并做？** **不要。** 见 §9 N1。⚠ **扩词表不改变这条结论**：词表解决"依赖能不能被
  声明"，队列要的是"有没有可重叠的活"，两者正交。而且换队列新增的正是 §4 那类"布局对、缺顺序"的边
  （N3：syncval 抓不到）⟹ **在申报对账长出牙之前换队列 = 往唯一无护栏的风险类上加杠杆**。

- **D5 图允不允许运行期变？→ ✅ 定案（2026-10-15，用户拍板）：允许。图从「启动期产物」降级为
  「脏驱动的派生件」，逐步向真正的逐帧动态图进发。**

  **触发** = 三次撞墙：B2-4①「不升成图附件」、B2-4②「出厂图不含 buffer 附件」（诚实账 → `git:docs/compute_调研.md` §7.17）、
  IZB 的构造顺序更硬（extent 漂了换整个模块对象）。每次绕开单看都对（最小刀、不猜形状、不为机制
  改骨架），但累计效果 = **D1 第 3 条的 Lua 半边无消费者 + 债-119 的修法方向（「附件化后判据扩到
  compute → 图内」）永久不可达** = 看起来已完工的半吊子。**出路既不是把编译时机挪后（改骨架），
  也不是放弃图校验这条线，而是质疑那个从未被质疑的假设：「图编译一次就定死」。**

  **定案五条：**

  1. **图 = 派生件**：`CompiledRenderGraph = f(Lua 描述 + C++ buffer 注册表 + 场景构成)`，脏了在帧
     边界重编译。🔴 **自我修改 ≠ 原地打补丁**：不给 `CompiledRenderGraph` 开可变 API——增量 patch
     等于给每个校验（barrier 推导 / 游标 / store 完整性）写两遍判据，那是双源；重编译路径上**没有
     任何东西绕过编译器**，fail-fast、确定性（纯函数、无设备、毫秒级）、单一校验面全部免费保留。
     同形先例 = RT 缓存的幂等 `ensure`（规格失配才重建、`heapSlot` 跨重建稳定、判据 7 守着）——
     这次把 ensure 语义从单个附件升到整张图。
  2. **安全点纪律**：重编译只发生在 beginFrame 围栏等待之后、录制之前；吃编译图的派生物（B1a 相位表、
     执行器逐附件布局追踪表、`validateRenderGraphForExecutor`）在同一安全点重派生。**写成断言，
     不是注释。**
  3. **跨帧状态结转**：布局追踪表跨重编译**按名字结转**而非重置（它是布局的跨帧真相、A 档
     `layoutDrift` 的输入）；新附件给初始布局；被删附件必须证明无 in-flight 用户（frames-in-flight=2
     ⟹ 上一帧的 transition 可能还在 GPU 上跑）⟹ **延迟逐出**。新判据：「重建后布局表逐名等于重建
     前」+ 变异能红。
  4. **前置债**：原 §8.1（RT 缓存无 erase 路径）就此**转正为债-124**——原文「谁让图变成动态的，
     谁就先还这笔」，本条就是那个触发声明。
  5. **红线不变，且多一条新诱惑**：plan-only 不变（图仍只出计划 + 校验，模块仍发射）；**B3 维持
     否决，且本定案让它更容易复发**（「图现在什么都知道了，顺手代发 barrier 吧」——判据 6 继续守，
     重编译后其语义更强）；**「逐帧」是能力不是承诺**：判据 = 脏驱动、重建延迟 ≤1 帧，真逐帧结构性
     变化先拿 `just cpu` 量出重建成本再谈预付。**B2-5 落地读数（2026-10-15）**：pass 级开关的单次
     重编译实测中位数 **4.5µs**（10-pass 图，本机 AMD 8060S），72 帧连翻 = 71 次重编译——这条读数
     的用途是**否证「逐帧免费」**，不是支持它：成本随图规模而非「改了多少」涨，而真实开关是低频事件
     ⟹ 逐帧切换至今只是**判据最强的测试模态**（A→B→A′ 每帧都换），不是产品路径（→ `git:docs/compute_调研.md` §7.20）。

  **批次重切**：B2-4③ → **B2-4③′ IZB 动态性首发**（资源级动态：buffer 附件 + extent 漂移重建 +
  erase/结转，还债-124；A 档 `layoutDrift` 在重建后仍要有牙——IZB 是最硬的样本，形状由最硬迁入方定，
  与 D2 同理）；**B2-4④′ 升级存量**（meshlet 在试点后近乎免费；EVSSM 可选，其收益只有「依赖被图
  看见」）；**B2-5 pass 级动态**（运行期效果开关 = 本定案的独立收益；pass 出现/消失 → 相位表 /
  barrier 计划随重编译自动跟——这条才碰 B1a 的索引形态）。B3 仍不排期，准入门不变（判据 6 有牙）。

  **收益**：① 渲染器内部运行期切换效果（拍板动机）；② D1 第 3 条 Lua 半边活了；③ 债-119 修法方向
  恢复可达；④ 「注册 vs 编译」的构造顺序死结整体溶解——注册晚到 = 标脏，下个安全点自然吃到。

- **D6 plan-only 还坚持吗？→ ✅ 定案（2026-10-15，用户问"是不是麻烦比好处多"后裁）：红线坚持，
  但**buffer 附件层的收益改成有到期日的判据**（→ **债-127**）。**

  🔴 **先把两条红线拆开**（混起来谈是这条反复被重提的原因）：**image 侧图一直在发 barrier**
  （pass 间布局链 + `beginRendering` 条目），plan-only 从未管它。本条只管 **buffer / 图外 compute 侧**，
  而它的问题很具体：**要不要把 29 处 `sync.emit(cmd, RgSyncEdgeId::…)` 从四个模块搬进图**。

  **坚持的三条理由**（按可推翻难度排序）：
  1. **模块拥有录制这件事不可约**。IZB 的 13 条边夹在它自己的 `beginRendering` / dispatch / readback
     之间（`izb_shadow_impl.cppm` 的 `beginMaskPass` 自己开 render pass），FSR 是 vendor 黑盒一次调用
     录完全部 job ⟹ 图要代发就得**拥有整段录制**（把四个模块改写成图的回调），不是"顺手发一条 barrier"。
  2. **半发是最差解**。唯一图发得出来的是 `meshletVisibleFlags`（prologue 写 → opaque 读，位置明确）；
     IZB / EVSSM / FSR 发不出来 ⟹ "给 buffer 发 barrier"落地必然 = 一部分图发、一部分模块发
     = **两套发射模型并存**，比现状更糟。
  3. **撤掉的是唯一有牙的对账**。`layoutDrift` 的输入是"模块真实离开时的布局"；图代发 ⟹ 模块返回的
     就是图自己算的数 ⟹ 判据恒真。这条线抓到的三个真 bug（resize 描述符链 / 相位表吃旧图 / 门位说谎）
     **全部依赖两侧来源独立**，图代发的世界里三个都测不出来。

  **代价如实记**（"麻烦"不是错觉）：图对 buffer 附件**一条命令都不发**（`UsageInfo::layout = nullopt`
  结构性早退）⟹ 对 compute 参与者而言图是**校验器 + 类型化注册表**，不是调度器；对账全靠自建
  （N3：syncval 对 buffer 边实测 0 条，**没有外部兜底**）；每次加档 / 加附件交税（kind 加档 10 处静默点、
  Lua 词表、`mayBeAbsent`、相位表）。

  ⟹ **真正的裁决落在附件层不在红线**：buffer 档今天的收益只有两处（尺寸对账 + 依赖可见性，
  后者只收回 1 个附件），值不值这份税改写成一句可判的话 → **债-127**。
  B3 准入门（判据 6 有牙）不动——D5 之后"图现在什么都知道了，顺手代发吧"这条诱惑的复发概率是**上升**的。

---

## 7. 批次记录（原 §7.1–§7.21 已删）

> B1 / B1b 三刀、B2-1…B2-5、D5 的逐条落地记录（原 §7.1–§7.21，约 1300 行）已删，原文见
> `git log --all -- docs/compute_调研.md`；机制本体已在代码与测试里。
> 本文对 §7.x 的引用一律写作 `git:docs/compute_调研.md §7.x`。
> 下面留的是原 §7.22 的收尾结论：下一步从哪接、明确不做什么。

### 7.22 渲染图线收尾（2026-10-15）：四笔账 + **这条线到底还剩什么**

B2 五刀 + D5 之后，这条线剩下的不是机制而是**四笔小账**。本批全收，逐笔的落地细节在各自载体里，
本节只做两件事：**登记一个新锚**、**写清下次开工该往哪走**（含"明确不做"，免得有人重新发明）。

#### 四笔账（一行一笔，细节在指针里）

| 账 | 一句话 | 载体 |
|---|---|---|
| **债-128** | 申报面学会「锚点可缺席」（**逐条显式**）⟹ `--variant forward` / `offscreen` 起死回生 | `git:docs/compute_调研.md` §7.21 |
| **债-125** | RPC 路由 ↔ dispatch **双向集合相等**（两侧同为 404 形态，不留半边护栏） | `docs/风格检查规则.md` §10 |
| **债-120** | `dgc_static` 进配置 + 静态 DGC 路线立逐位锚（**键被读到 ≠ 路被走到**） | `git:docs/compute_调研.md` §7.14 末 ✅ 块 |
| **债-122 另一半** | 渲染图五张 Lua 词表 ↔ 枚举本体对账（口径 = **右值引用不是串**） | `docs/风格检查规则.md` §11 |

#### 本批的三条判据级知识（前两条是三笔护栏账的共同形态，第三条是债-120 的）

1. **护栏账的验收标准 = ERROR 必须点名「哪一侧缺」+ 带另一侧在册名单**，不是"有没有红"。
   三条新护栏（RPC 路由 / 词表对账 / 申报锚点）都按这条写：只报"不一致"的护栏会在半年后被
   读成"又是误报"，点名到侧与名字的才会被用来定位。
2. **失效必须出声**：三条都写成「扫描面读不到 / 扫出 0 条 = 本次未做任何对账」的 ERROR，
   并各配一条**失效注入**当判据（改文件名、改正则、清单里塞不存在的枚举名）。
   理由同 `rules_reflection` / `coverage_layers`：**"零警告"会被读成"对上了"**，而"没数"不是"相等"。
3. **配置键的可达性可能是多枚键的合取**（债-120）：单开 `dgc_static` 的截图哈希 = **出厂锚同一个**，
   因为 cpu 剔除档下 cull GPU 集整条不上 CB，execute 与 fanout 都不录。
   ⟹ 立锚时必须证明**阳性凭据在日志里出现**（`DGC static execute` / `+ streams`），
   否则立住的是一个"配置能起跑"的假锚。`gate_lint[cull_replay]` 早就把这条写成 warn——
   **先读 gate_lint 再设计验收配方**，能省掉一整次假绿。

#### 新锚登记（本机 AMD 8060S / RADV STRIX_HALO）

- **静态 DGC 全路径档** = `32d0c3c1a0947aa9…`
  （`--set diagnostics:dgc_static=true --set diagnostics:cull_replay='"gpu_sync"'`，floor 3/3、0 像素差）。
  与出厂锚差 = diffstruct 3 像素 ±1 LSB（spike 文档「跨条目 tie 深度 ±像素」预期同量级）；
  `gpu_sync` 单开 = `95edc8cc` ⟹ 差来自 execute 路本身。**引用它必须带这两枚键**，
  单开 `dgc_static` 得到的是出厂锚。

#### 这条线明确**剩下**的（下次开工从这里接，别再从 §7 的表倒推）

| 事项 | 规模 | 现状 |
|---|---|---|
| **债-119** 剩余三类 + 无句柄执行序边（frag 采样 / 拷贝读回 / host 读） | M-L | 台账明写无排期；B2-4④′ 已收回「mesh shader 读」首例，**别读成"buffer 侧同步已对账"** |
| **债-127** buffer 附件层收益定价（**与债-119 同一次动阴影/材质时一起裁**） | S | 到期判据写在债-127 行；plan-only 红线**不在**本条射程（裁决 → §6 D6） |
| **`git:docs/compute_调研.md` §7.20 缺口①** IZB / EVSSM / FSR 三个 sandwich 钩子的运行期可撤 | M-L | 「那是另一刀」——要连模块对象生命周期一起裁；B2-5 只保证图内 pass 可开关 |
| **债-118** 「调用点必须指定初始化」文本护栏 | S-M | 裁决 = 先有阳性锚点再谈入册；编译器给不了这条已查证（`git:docs/compute_调研.md` §7.14 末） |
| 附件表 append-only（撤回不删附件、slot 不回收） | — | **红线不是缺口**，代价已写清（`git:docs/compute_调研.md` §7.20） |

**明确不做**（本批复核过，别重开）：B3 让图代发 barrier（§5.2 否决仍有效；批次表 → `git:docs/compute_调研.md` §7）、D4 队列归属（§9 N1/N4）、
EVSSM 矩图升图附件 = 第六档 storage-only image（`git:docs/compute_调研.md` §7.19 实测依据）、compute push 的 schema（`git:docs/compute_调研.md` §7.13）、
L3 外部工具拦截（`git:docs/compute_调研.md` §7.3）、给 L1 检查加严重度档（`git:docs/compute_调研.md` §7.3）、跨命令缓冲依赖进边表（`git:docs/compute_调研.md` §7.8）。

---

## 8. 待挂号（本批**未落**总账，等用户选处置）

1. ~~`RenderTargetCache` 没有 erase 路径~~ **已挂号 = 债-124**（2026-10-15 D5 裁决转正；原观察、
   触发条件与「谁让图变动态谁先还这笔」的原文 → 总账债-124 行 + §6 D5 第 4 条，本节不再承载副本）。

> 原第 1 条（`computeQueue` / `transferQueue` 的误导注释）已于 2026-10-14 结案：句柄与命令池**删掉**，
> 定案与判据在 §3.1，代码侧的形态三条住 `QueueFamilyManager` 类注释。

---

## 9. 负知识（**带失效条件**——别再重查，但也别被读宽）

**N1：独立 compute 队列在本机无可兑现收益。**
- **作用域**：本机 = APU（STRIX_HALO）+ 交付路径 GPU-bound；且当前**每一处** compute 的输出
  **本帧就要被消费**（cull 读回、IZB 建 mask、meshlet_cull 写标志给 mesh shader、FSR 输出给 tonemap）。
- **为什么**：family 1 那 4 条队列背后是**同一批 CU、同一份显存** ⟹ 独立队列不造吞吐，只在有气泡时填，
  而 GPU-bound 意味着气泡少。有依赖的活换队列也得等，只是把"同队列顺序"换成"跨队列信号 + 所有权转移"。
- **仍然要做**：队列归属与"compute 纳入渲染图"**正交**——后者的收益是**时序与同步的声明化**，不是吞吐。
- **什么实验推翻它**：① 在 dGPU + CPU-bound 的机器上复测；② 出现**错帧/异步** compute 消费者
  （`cull_replay = gpu_lagged` 那条臂是雏形——它不等本帧）。

**N2：「compute 进图能修 MDI 那条 GPU 净亏」——不成立。**
- **作用域**：`docs/mdi_plan.md` 的净亏在**命令发射/阴影段**，与 compute 的同步声明化无关。
- **什么推翻它**：净亏主因若被证明是 barrier 开销（而非 task/MDI 发射成本）。

**N3：「buffer 缺 barrier VVL 会报」——实测不成立。**
- **作用域**：descriptor heap 上的 buffer 访问，syncval 开不开都 0 条；「布局对、缺顺序」是 syncval 盲区。
- **什么推翻它**：换驱动（本机 = Mesa 26.2.3 / RADV）或 VVL 版本升级后复测。

**N4：「本机枚举得到独立 compute 族（family 1，4 条）」不等于「有独立执行资源」。**
- **作用域**：本条否的是**把枚举事实当收益证据**这一种推理，不是否"独立队列有时有用"。
- **为什么**：族存在是**枚举事实**（驱动愿意暴露几个入口），独立执行资源是**驱动/硬件事实**
  （那些入口背后是不是不同的 CU / 不同的队列引擎）。收益只取决于后者。本机 APU 上 family 1
  与 family 0 背后是同一批 CU、同一份显存（N1）；换到真独立引擎的机器上结论可能反过来。
- **仍然要做**：§3.1 的形态①（能力查询 + 出声回落）照做——**查询本身是免费的，被禁止的只是
  把查询结果预先固化成常驻成员**。
- **什么推翻它**：在"compute 族确实落在独立引擎"的设备上（部分 dGPU 的异步计算队列 / 部分
  移动 SoC）复测，且同时满足 N1 的失效条件②（存在错帧消费者）。两个条件**同时**成立才有收益。

---

## 10. 相关指针（别处已承载，本篇不重述）

- **债-75**（buffer 侧同步零对账）与两条否决原文 → `docs/还债总账.md` §2 / §3
- **A 档 vs B 档完整判据** → `docs/phase14_plan.md` §1.21 六；IZB A 档护栏原型 → `kdx/gfx/backends/izb_shadow_impl.cppm`
- **图外编舞分区**（`recordMeshletCullDispatch` / `izbLightPassPre` / `evssmLightPassPre` /
  `fsrTonemapPassPre` / `transitionAndTrack` / `layoutDrift` 调用点）→ `kdx/frame/renderer/vkrenderer_offgraph.cppm`
- **pass 循环（图内盲消费）** → `kdx/frame/renderer/vkrenderer_passrec.cppm` 的 `Renderer::drawFrame`
- **图编译判据形态（新 kind 的用例落点）** → `tests/test_render_graph.cppm`
- **验证流程与并行红线** → skill `kdx-verify`；**写测试硬纪律** → skill `kdx-test-discipline`
