export module offgraph_sync;

import kdxstd;
import kdxvk;
import vkerror;
import compute_access_log;  // B2-2：RgComputeHazardClass（kdxbase 派生的 hazard，本层只做对账）

namespace Knodax {

/**
 * **图外同步的申报即发射**（批次 B1b 第一刀 → `git:docs/compute_调研.md` §7.2 / §7.3）。
 *
 * ## 这一层解决什么
 *
 * 图外 compute 各自手发 buffer / global barrier（实测逐帧 33 条目 / 31 条命令），而
 * **「缺 barrier 反正 VVL 会报」这个指望在本项目实测不成立**（同文 §4：syncval 对 shader 侧
 * buffer 访问 0 条，GPU-AV 连越界读都不报）。债-75 登记的就是这笔"零对账"。
 *
 * ## 🔴 为什么是「申报即发射」而不是「另写一份申报」
 *
 * 申报若是**另写一份**，就得到第二份命令流，两份事实必然漂，而漂了没人查的护栏比没有更坏。
 * 所以本层把三件事收进**同一次调用**：① 由 usage 词表**物化** barrier 参数 ② 发命令
 * ③ 记账。于是「申报了却没发」与「发了但挡错 mask」在写法上不可能。
 *
 * 同型先例（不是新发明）：`Renderer::transitionAndTrack` 的注释原话就是「两个独立字面量一旦
 * 分家，表就可能与真实布局脱钩，而**读表的护栏随之退化成同义反复**」；`usageInfo`
 * （`render_graph_impl.cppm`）则是「命令参数由查表物化」的现成形状。
 *
 * ## 🔴 本层**不**做什么
 *
 * - **只抓 compute ↔ compute 那部分的「忘写一条边」**（B2-2 起，见下方 hazard 表）。
 *   declare-by-emit 本身只保证**已发的**一致，没发的它看不见；补上那一格的是**访问对推导**
 *   （读写方向从 SPV 码流里反射出来，不是人抄）：`compute_access_log` 把「反射方向 ×
 *   `makeMappedCompute` 的堆槽绑定」相交成 hazard，本模块的 hazard 表拿它对账，未覆盖即
 *   **构造期抛**（挂点 = 工厂，它是唯一同时知道 (shader, param → 槽) 全事实的地方）。
 *   🔴 **射程边界**：两个参与者**都是 compute** 的访问对才看得见——反射的收录面只有
 *   `*.comp.slang` 的入口参数。非 compute 参与者（frag / mesh / 拷贝 / host）没有条目
 *   ⟹「矩链 compute 写 → light.frag 采样」这类边仍只由 `expectedPerFrame` 的应发次数守，
 *   hazard 表管不到它们。
 *   本层的 L1 仍是「应发次数」：忘发 / 少发 / 多发 / 门关却发。
 * - **不代发 barrier**（plan-only 红线，§5.2 仍有效的 14.4b B 档否决）：发射仍由模块发起，
 *   模块侧保留一行 `emit(...)`（一个边名，不是六个 mask 字面量）。这是红线的价格。
 * - **不认识任何具体模块**：边表按归属命名，但机制本身零模块知识（期望次数由模块构造期
 *   `expectCount` 供给，见 `EvssmShadow` 的用法）。hazard 表是**这张规则唯一的例外**——
 *   它的存在理由就是把「哪两枚 compute 经哪个 binding 共享资源」写成人能复核的申报，
 *   零模块知识在这里不是优点而是漏报。
 */

/**
 * 同步**原子 usage**：`{stage, access}` 的唯一来源。
 *
 * 🔴 **原子 = 语义角色，不是"观测到的掩码集合"**。后者会让"词表覆盖全部形态"变成恒真的废话
 * （18 个匿名掩码换个地方存而已）。
 *
 * **宽档必须单独命名并写明为什么宽**，否则就是静默的过度同步。本词表现有十二个宽档，
 * 宽的**原因**各不相同，这才是它们不能并成一个"随便一个宽档"的理由：
 *
 * | 宽档 | 为什么宽 |
 * |---|---|
 * | `allCommandsWrite` | 生产者是一条 **API 命令**（`vkCmdFillBuffer`），它没有"只写这一档"的窄 access 可给 |
 * | `priorAccessWideCs` / `Gfx` | **跨帧**依赖的源侧：上一帧最后访问点取决于当时的门（dump 开没开），拿不准的一律纳入 |
 * | `heapReadWide` | 消费者是 **EXT 描述符堆**——它是一个扩展对象、不是本层能命名句柄的 buffer ⟹ 表达不成 buffer 档，只能走无句柄执行序 |
 * | `priorAccessSceneData` | **跨帧 + 跨命令缓冲**依赖的源侧：scene data 单份跨 frames-in-flight 共享且每帧**两个写者**（主 CB 与 cull CB），本帧 copy 与"上一帧的读 / 另一 CB 的写"之间必须自建依赖 |
 * | `hostAndCopyWrite` | 一条序有**两个生产者**（heap 描述符的 host 写 + scene data 的 Transfer 写），而它们要挡的**消费者是同一个** dispatch ⟹ 拆成两条边会多付一条命令，合并的代价 = 两个源 mask 取并 |
 * | `computeReadWithHeap` | 上一条的 dst 半边：同一个 dispatch 既经 heap 读描述符、又直接读 buffer ⟹ 少 `ResourceHeapReadEXT` 那位就放过了描述符写，少 `ShaderRead` 那位就放过了拷贝写 |
 * | `priorAccessGfxCsReadWrite` | **跨帧**依赖的源侧，但方向是"读 + 写都要挡"：单份标志表上一帧被 mesh shader 读、被 compute 写，本帧 compute 写对两者分别是 WAR 与 WAW ⟹ 只给读会漏 WAW、只给写会漏 WAR |
 * | `computeReadAs` | 消费者是 **ray query**，而它跑在 compute shader 里 ⟹ 阶段只能给 CS：`RAY_TRACING_SHADER_BIT` 那一位要 `rayTracingPipeline` 特性（`VUID-VkMemoryBarrier2-dstStageMask-07946`），本路线只开 ray **query**（拍板 ⑤）。access 给 AS_READ 而不是 ShaderRead：射线读的是**加速结构本体**，不是普通 buffer |
 * | `asCopyRead` / `asCopyWrite` | AS copy 的 src/dst。阶段**不能**写 `ACCELERATION_STRUCTURE_COPY_BIT_KHR`：那一位要 `VK_KHR_ray_tracing_maintenance1` 特性（本机 RADV 未启用，实测 VVL 直接点名 `-03927/-03928` 之外那条 stage 要求）；而 AS_BUILD 只在**没有**该特性的设备上正确（有特性时 copy 跑在 AS_COPY 阶段，AS_BUILD 挡不住）。⟹ 唯一跨机器都正确的阶段是 AllCommands，代价是同步范围更宽 |
 *
 * 两条 `priorAccessWide*` 只差 compute 一档，**是刻意分开的**：head 被 compute 写过、mask 没有。
 * 合成一个"最宽的"确实更省事，但省掉的那一位正是"这个资源到底被谁碰过"这条信息本身。
 * 同理 `priorAccessSceneData` 也不是 `priorAccessWideCs` 的复制品——两者 stage 同宽，但 access
 * **方向不同**：scene data 只被 shader 读、被**另一条 CB** 拷写 ⟹ 少 `ShaderWrite` / `TransferRead`
 * 却多 `TransferWrite`（Cs 那一支的源侧没有"另一个写者"，因为 head 只有一个写者）。
 */
export enum class RgSyncUsage : uint8_t {
	computeWrite,      ///< compute 写 storage（CS / ShaderWrite）
	computeRead,       ///< compute 读（CS / ShaderRead）
	computeReadWrite,  ///< 下一个 dispatch **既读又写**同一资源（CS / ShaderRead|ShaderWrite）
	graphicsWrite,     ///< 图形阶段写（**AG** / ShaderWrite）——IZB mask frag 的 atomic 写
	graphicsRead,      ///< 图形阶段读（**AG** / ShaderRead）
	graphicsReadWrite, ///< 图形阶段既写又读（AG / ShaderRead|ShaderWrite）
	transferRead,      ///< 拷贝**读**它（作为拷贝源；TR / TransferRead）
	transferWrite,     ///< 拷贝**写**它（作为拷贝目的；TR / TransferWrite）
	hostRead,          ///< host 读 mapped 内存（Host / HostRead）
	hostWrite,         ///< host **写**它（本层唯一 host 写侧原子；cull 的 CPU 侧填 descriptor heap）
	allCommandsWrite,  ///< 宽档兜底：**任意阶段**的写（AllCommands / MemoryWrite）
	priorAccessWideCs, ///< 宽档兜底：上一帧「图形 + compute + 传输读」的全部访问（跨帧依赖）
	priorAccessWideGfx,///< 宽档兜底：同上但**不含 compute**（该资源不经 compute）
	heapReadWide,      ///< 宽档兜底：图形阶段读 **EXT 描述符堆**（AG / ResHeapRead|SamplerHeapRead|TransferRead|ShaderRead）
	priorAccessSceneData, ///< 宽档兜底：scene data 的跨帧 + 跨 CB 前序访问（AG|CS|TR / ShaderRead|TransferWrite）
	// —— 以下 3 条 = 批次 B2-4②（meshlet 逐簇剔除迁入）新增 ——
	hostAndCopyWrite,  ///< 宽档：host 写 **与** 拷贝写两个生产者共用一条序（Host|TR / HostWrite|TransferWrite）
	computeReadWithHeap, ///< 宽档：compute 读它 **且** 经描述符堆读（CS / ShaderRead|ResourceHeapReadEXT）
	priorAccessGfxCsReadWrite, ///< 宽档兜底：上一帧「图形读 + compute 写」的全部前序访问（AG|CS / ShaderRead|ShaderWrite）
	// —— 以下 4 条 = TLAS 逐帧 refit（门 `rtgi.dynamic_tlas`）新增 ——
	// 🔴 AS 那两个 access 与 stage 的**合法搭配**不是自由的，别照着别的原子"顺手加一位"：
	//    `ACCELERATION_STRUCTURE_WRITE` 只许配 AS_BUILD / AS_COPY / AllCommands
	//    （`VUID-VkMemoryBarrier2-srcAccessMask-03928`），而 `ACCELERATION_STRUCTURE_READ`
	//    在 rayQuery 启用时**额外**允许任意 `*_SHADER_BIT`（`-03927`）——`computeReadAs` 的
	//    CS 那一档就是靠这条才合法的（本路线只开 ray query，不开 rayTracingPipeline，
	//    所以 RAY_TRACING_SHADER 那位**给不了**：`-07946` 要特性）。
	asBuildWrite,      ///< AS 构建写它（dst AS / scratch）（AS_BUILD / AS_READ|AS_WRITE 的写半边）
	asBuildReadWrite,  ///< AS 构建**既读又写**它（scratch 复用：构建器读自己上一次的中间数据）（AS_BUILD / AS_READ|AS_WRITE）
	asBuildInputRead,  ///< AS 构建**读输入 buffer**（AS_BUILD / ShaderRead）——实例数组属这一档，见 `accelstructures.adoc`
	computeReadAs,     ///< 宽档：compute 里 ray query **读 AS**（CS / AS_READ）；与 `rt_assembly` 的 `emitBuildBarrier` 同一对掩码
	// —— 以下 2 条 = 骨骼动画 C2a previous TLAS copy ring（门 `rtgi.dynamic_tlas`）新增 ——
	// 🔴 合法搭配的出处与上面那四条同源：`access_mask_2_common.adoc` 的 `-03927/-03928`
	//    许可 AS_READ / AS_WRITE 配 AS_BUILD、AS_COPY 或 AllCommands。选 AllCommands 的理由
	//    = AS_COPY 阶段位要 rayTracingMaintenance1（本机 RADV 没有，VVL 会点名），而 AS_BUILD
	//    只在没有该特性的设备上覆盖 copy 的执行阶段；AllCommands 是跨机器唯一正确的那个。
	asCopyRead,        ///< AS copy **读源**（AllCommands / AS_READ）——`vkCmdCopyAccelerationStructureKHR` 的 src
	asCopyWrite,       ///< AS copy **写目的**（AllCommands / AS_WRITE）——同上命令的 dst（previous ring 槽）
	count,             ///< 原子数（单测遍历词表用，不是原子）
};

/** 一个 usage 原子物化出的 barrier 掩码对。 */
export struct RgSyncMasks {
	vk::PipelineStageFlags2 stage = {};
	vk::AccessFlags2 access = {};
};

/**
 * 中立访问语义原子（图侧 usage 与图外同步 usage 的并集去重）。
 *
 * 本模块同时服务图内 barrier 推导与图外同步：图侧 `usageInfo` 与图外 `syncUsageMasks`
 * 只把各自枚举映射到这些原子，`layout`/`stage`/`access` 的实际 Vulkan 取值只在
 * `offgraph_sync_semantics.cppm` 的单一映射表出现一次。`layout` 只对 image 访问有意义，
 * buffer/AS 原子返回 nullopt。
 */
export enum class VkAccessSemantic : uint8_t {
	colorWrite,
	depthWrite,
	sampleRead,
	transferRead,
	transferWrite,
	storageRead,
	storageWrite,
	storageImageRead,
	storageImageWrite,
	storageImageReadWrite,
	asRead,
	asBuildWrite,
	asCopyWrite,
	computeWrite,
	computeRead,
	computeReadWrite,
	graphicsReadWrite,
	hostRead,
	hostWrite,
	allCommandsWrite,
	priorAccessWideCs,
	priorAccessWideGfx,
	heapReadWide,
	priorAccessSceneData,
	hostAndCopyWrite,
	computeReadWithHeap,
	priorAccessGfxCsReadWrite,
	asBuildReadWrite,
	asBuildInputRead,
	asCopyRead,
};

/**
 * 一条 Vulkan 访问语义事实：目标布局、管线阶段、访问掩码。
 * `layout` 为 nullopt 表示该语义不作用在 image 布局链上（buffer/AS/图外原子）。
 */
export struct VkAccessSemantics {
	std::optional<vk::ImageLayout> layout;
	vk::PipelineStageFlags2 stage = {};
	vk::AccessFlags2 access = {};
};

/**
 * 访问语义 → Vulkan 事实的唯一映射表。
 * @param semantic 语义原子
 * @return 该原子的 layout/stage/access（实现见 offgraph_sync_semantics 分区）
 */
export VkAccessSemantics vkAccessSemantics(VkAccessSemantic semantic);

/**
 * usage 词表（唯一真相源，实现见 `offgraph_sync_impl.cppm`）。
 *
 * 期望值出处 = 迁移前各模块代码里的**字面量**（`tests/test_offgraph_sync.cppm` 逐位钉死），
 * 所以"词表没偷偷改语义"是被测出来的，不是被相信的。
 * @param usage 原子
 * @return 该原子的 stage / access 掩码
 */
export RgSyncMasks syncUsageMasks(RgSyncUsage usage);

/** 一条同步边覆盖的资源档。 */
export enum class RgSyncScope : uint8_t {
	executionOrder,  ///< 无 buffer 引用的全局执行依赖（`MemoryBarrier2`）
	buffer,          ///< 覆盖某个 buffer（`BufferMemoryBarrier2`，句柄由发射点给）
};

/** 一条边归属的**门**（帧末覆盖对账按它取启用位；口径同 B1a 的工作项门）。 */
export enum class RgSyncGate : uint8_t {
	evssm,          ///< 图里有 `evssm_moments` compute pass（方向光 EVSSM 矩链节点体在场）
	izb,            ///< 图里有 `izb_create` pass（IZB 自下一批收口第 2 刀起在图内；门 = 图事实）
	izbDump,        ///< 本帧是 izb 的 dump 帧（`shadow.lua` 的 `izb.dump_frame`）
	izbMaskSegment, ///< 本帧 shadow0 段非空 ⟹ mask pass 真的录了（段空 = 整段跳过，债-32）
	cull,           ///< GPU cull 数据通路本档要录 + 提交 cull CB（`CullDriver::gpuPassRuns()`）
	cullFanout,     ///< 且静态 DGC 流已建（`GpuCull::entryStreamsEnabled()`）——条件边挂自己的门
	meshlet,        ///< 逐簇剔除本档要录（服务在场 **且** 有剔除项；两个半边都是门/输入，见下方注释）
	tlasRefit,      ///< TLAS 逐帧 refit 在场（`Renderer::tlasRefit` 非空 = 门 `rtgi.dynamic_tlas` 开且已装配）
	skinnedBlas,    ///< 骨骼动画 C1：动态 BLAS 服务在场（`Renderer::skinnedBlas` 非空 = 动画门开 && RTGI 门开 && dynamic_tlas）
	pointEvssm,     ///< 点光 EVSSM 矩链要跑（图里有 `point_evssm_moments` compute pass **且**本帧有点光灯入选：两个半边都是门/输入，见 Renderer 的帧末门位表）
	vfx,            ///< VFX 特性在终图里（`vfx_sim` pass 在场）**且**本帧有活动实例（节点体真的录了：门 = 运行时本帧输出非空）
	hiZ,            ///< 共享 Hi-Z 深度金字塔在场（图里有 `hi_z` compute pass ⟹ HiZBody 已登记，每帧恒发 mip 级间链）
	diTile,         ///< 光栅直接光 Tiled 剔除在场（图里有 `di_tile_cull` compute pass ⟹ 节点体每帧恒发 `di_tile_lights` 写→读边）
};

/**
 * 门的数量（= 帧末 `checkEmission` 的 active 长度要求）。
 *
 * 🔴 **门之间不独立**：`izbDump ⊂ izb`、`izbMaskSegment ⊂ izb`、`cullFanout ⊂ cull`。帧末门位表
 * 必须自己带上这个包含关系（`izbOn && …` / `cullOn && …`），否则"运行中途把 IZB 关掉"会让 dump
 * 门按配置算成开、而 barrier 一条没发 ⟹ **假阳性**。这类"门位算错"由单测的门开/门关两条用例分别守。
 *
 * 🔴 **meshlet 只有道一门，刻意没有子门**（B2-4② 定案）。它四条边里 scene data 那条是条件发射
 * （`if (sceneBuffer.buffer != VK_NULL_HANDLE)`），给它挂一道"scene buffer 就绪没"的子门是**错的**：
 * 门位口径一旦变成"这个状态合法吗"，护栏就在状态坏掉的那一刻**主动闭嘴**，而那个状态本身是 bug
 * （dispatch 要从 scene data 读对象矩阵表，buffer 不存在 ⟹ 那一读在读垃圾）。同一条裁决的先例见
 * `git:docs/compute_调研.md` §7.8 对 `recordCullPass` 的处置（"不要把 bug 重新藏进护栏里"）。
 * 正确形态 = 四条边全挂父门 + else 侧无条件 `error` 日志点名根因：帧末读数此时是**症状**、
 * 那条日志是**根因**，两个都要出声，而不是让前者替后者消音。
 */
export constexpr uint32_t kSyncGateCount = 13;

/** 已登记的同步边（顺序 = 内部计数数组下标）。 */
export enum class RgSyncEdgeId : uint8_t {
	// 方向光 EVSSM 矩链只保留 mip 级间链边；跨 pass 边（shadow_map depth→compute 读、
	// moments compute→light 采样）已归图的布局链/barrier，不再有模块手发边。
	evssmMomentsChain,    ///< 矩链级间 compute→compute（**每帧 mipLevels−1 次**，构造期申报）
	// —— 以下 13 条 = IzbShadow（批次 B1b 第二刀；资源档全是 buffer）——
	izbHeadPriorToClear,   ///< ② head 清零**前**的跨帧依赖（宽档，见 usage 表）
	izbHeadClearToCreate,  ///< ② FillBuffer 写 → create dispatch 写
	izbHeadCreateToPrime,  ///< ③ create 写 → ⑤ prime 读（head）
	izbNodesCreateToPrime, ///< ④ 同上但资源是 nodes（与上一条 masks 全同、资源不同）
	izbMaskPriorToClear,   ///< ⑧ mask 清零前的跨帧依赖（含 dump 帧的 Transfer 读 = WAR）
	izbMaskClearToPass,    ///< ⑧ mask 清零 → mask pass 写 / light.frag 读（段空时靠它排序）
	izbDumpHead,           ///< ⑦ dump：head compute 写 → 拷出读
	izbDumpNodes,          ///< ⑦ dump：nodes compute 写 → 拷出读
	izbDumpMask,           ///< ⑦ dump：mask 图形写 → 拷出读
	izbDumpStagingToHost,  ///< ⑦ dump：staging 拷入 → host 读（mapped 内存）
	izbHeadToMaskPass,     ///< mask pass 开：head compute 写 → frag 读（跨 pass 边界）
	izbNodesToMaskPass,    ///< 同上但资源是 nodes
	izbMaskToLight,        ///< mask pass 收：frag atomic 写 → light.frag Load 读
	// —— 以下 8 条 = GpuCull（批次 B1b 第三刀；6 条 buffer 档 + 2 条无句柄执行序档）。
	// 序号 ①②③… 沿用 `recordCullPass` 里的注释序号，红了能直接对着那段代码读。
	cullHeapHostToReads,    ///< ① host 写 heap → 图形阶段读 heap（无句柄：heap 不是 buffer）
	cullScenePriorToCopy,   ///< ② scene data 拷贝**前**的跨帧 + 跨 CB 依赖（宽档，见 usage 表）
	cullSceneCopyToReads,   ///< ③ scene data 拷入 → 图形阶段读
	cullSeqUploadToCreate,  ///< ④ 序列 staging 拷入 → cull dispatch 写
	cullSeqWriteToReadback, ///< ⑤ cull dispatch 写 → 读回拷出（序列）
	cullCountWriteToReadback,///< ⑤ 同上但资源是 count（与上一条 masks 全同、资源不同）
	cullReadbackToHost,     ///< ⑥ 读回拷入 → host 读 mapped 内存（无句柄执行序）
	cullSeqFanoutChain,     ///< ⑤.5 序列 compute 写 → fanout dispatch 既读又写（静态 DGC 流才发）
	// —— 以下 4 条 = MeshletCullService（批次 B2-4②；3 条 buffer 档 + 1 条无句柄执行序档）。
	// 序号沿用 `MeshletCullService::recordDispatch` 里的 (a)(b)(c) 注释，红了能直接对着那段读。
	// 🔴 迁移把原本"一条 pipelineBarrier2 装三条"拆成了三条命令（命令流 2→4，见
	// `recordMeshletCullDispatch` 的 profiler 计数）——不变式是「一条边 = 一条命令」，
	// 合并档只合并**掩码语义**（`hostAndCopyWrite` 那种），不合并命令。
	meshletHeapSceneToCompute, ///< (a) heap 描述符 host 写 + scene data 拷写 → compute 读它俩（无句柄：heap 不是 buffer）
	meshletSceneCopyToCompute, ///< (b) scene data 拷入 → compute 读（条件发射，门位口径见 `RgSyncGate::meshlet`）
	meshletVisiblePriorToWrite,///< (c) 标志表写前依赖：上一帧图形读 + compute 写 → 本帧 compute 写（WAR/WAW）
	meshletVisibleWriteToMesh, ///< 标志表 compute 写 → mesh shader 读（缺它 = 边界簇闪烁 + BUFFER_SYNC hazard）
	// —— 以下 2 条 = TLAS 逐帧 refit（门 `rtgi.dynamic_tlas`）。序号沿用 `RtAssembly::recordTlasBuild`
	// 里的 ①② 注释，红了能直接对着那段读。🔴 hazard 派生**结构性看不见**这两条（反射的收录面只有
	// `*.comp.slang` 的入口参数，而 AS 构建是 API 命令、实例数组不是任何 shader 的 binding）⟹
	// 它们只由 `expectedPerFrame` 的应发次数守。先例同族 = cull/izb 的无句柄执行序那几条。
	// ⚠ 「本帧构建写 TLAS → compute 里 ray query 读它」那条**不在这里**：P3b 第一半起它的
	// 发射权归图/执行器（`RgMemoryBarrierPlan`，图知道首个 asRead 读者是谁），不再是一条图外边。
	tlasInstancesHostToBuild,  ///< ① host 直写实例数组 → AS 构建读它（无句柄：见边表行注释）
	tlasScratchPriorToBuild,   ///< ② 跨帧 scratch / dst AS 复用：上一帧构建的读写 → 本帧构建
	// —— 以下 2 条 = 骨骼动画 C2a previous TLAS copy ring（门 `rtgi.dynamic_tlas`，与 TLAS refit 同门）——
	// 本帧 build 完立刻 clone 一份进 `previous[frameSlot]`，供下一帧/本帧后续 ray query 读。
	// 🔴 两条**都是 executionOrder**：一次 AS copy 同时碰 src（主 TLAS）与 dst（previous 槽）
	// 两枚不同 AS，buffer 档给不出唯一句柄；src 掩码本身很窄（AllCommands/AS_READ 或 AS_WRITE），
	// 全局执行序不比真实访问宽。hazard 派生结构性看不见它们（copy 是 API 命令，不是 shader binding），
	// 只由 expectedPerFrame = 1/1 守（同上两条的口径）。
	tlasBuildToCopy,           ///< ③ 本帧 TLAS 构建写 → AS copy 读 src（缺它 = clone 读到上一帧内容）
	tlasCopyToCompute,         ///< ④ AS copy 写 previous 槽 → compute 里 ray query 读它（C2a 暂无读者，账先对）
	// —— 以下 3 条 = 骨骼动画 C1 动态 BLAS refit（门 `animation.enabled && rtgi.dynamic_tlas`）。
	// 与 TLAS 那三条同型，但**资源与队列序不同**：这里挡的是 host 写的 12B/顶点 position buffer
	// → per-instance BLAS 的 UPDATE 构建 → 后续 TLAS 构建 / ray query。三条都在帧首段录，
	// 且各自一条全局执行序（assembler 同时碰 position buffer / scratch / dst AS，给不出唯一句柄）。
	skinnedPosHostToBuild,     ///< ① host 直写蒙皮 positions → AS 构建读它（与 tlasInstancesHostToBuild 同型）
	skinnedBlasScratchPrior,   ///< ② 跨帧 scratch / dst AS 复用（上一帧 UPDATE → 本帧 UPDATE）
	skinnedBlasBuildToCompute, ///< ③ 本帧 UPDATE 写 BLAS → ray query / 后续 TLAS 构建读它
	// —— 点光 EVSSM 矩链（I2 Phase 3b）。与方向光 `evssmMomentsChain` 刻意**分开**：两条链
	// 各自独立构造（点光档与 shadow.mode 正交），共用一条边时「只有一条链在场」与「两条都在」
	// 的应发次数无法用同一个 expected 表达；且门位也不同（evssm vs pointEvssm）。
	pointEvssmMomentsChain,   ///< 点光矩链级间 compute→compute（每帧 mipLevels−1 次，构造期申报）
	// —— 以下 4 条 = VFX 粒子（门 `vfx`；P1/P2 实现层）。序号沿用 VfxSimBody::record 的注释序。
	vfxUploadToSim,        ///< ① 三张表 staging 拷贝（transfer write）→ spawn/simulate 读
	vfxParticlesPriorToSim,///< ② 粒子池跨帧写前依赖：上一帧 draw 读 + simulate 写 → 本帧 spawn 写
	vfxSpawnToSimulate,    ///< ③ spawn 写粒子 → simulate 读写（同 buffer 两 dispatch 之间）
	vfxParticlesToDraw,    ///< ④ simulate 写 → vfx_draw 的 task/mesh 读（同帧内）
	// —— 共享 Hi-Z 深度金字塔（批 1D；门 `hiZ` = 图里有 `hi_z` compute pass）——
	// 发射点 = `HiZBuilder::recordFrame` 的降采样循环：每级 dispatch 之前发一次，第一条
	// 同时挡「init 写 mip0 → 第一级读 mipSrc」。应发次数 = kHiZMipLevels−1，由 HiZBuilder
	// 构造期 expectCount 覆写（构造期申报，不是录制期）。
	hiZChain,              ///< Hi-Z 金字塔 mip 级间 compute→compute（每帧 kHiZMipLevels−1 次，构造期申报）
	// —— 光栅直接光 Tiled 光源剔除（docs/raster_di_plan.md 阶段 1 批 1B-1；门 `diTile`）——
	// `di_tile_cull` compute 写 `di_tile_lights` → `light` / `transparent` fragment 读。buffer 档
	// 对图是 plan-only（零 barrier 产物）⟹ 真实同步由 `DiTileCullBody` 每帧发这条边（批 1B-2）。
	diTileCullToReaders,   ///< di_tile_cull compute 写 → light/transparent fragment 读（buffer 档）
	count,
};

/** 一条边的静态描述（命令流由它 + 词表物化，模块侧不写 mask）。 */
export struct RgSyncEdgeDesc {
	std::string_view name;      ///< 日志归因名
	RgSyncScope scope = RgSyncScope::executionOrder;
	RgSyncUsage src = RgSyncUsage::computeWrite;
	RgSyncUsage dst = RgSyncUsage::computeRead;
	RgSyncGate gate = RgSyncGate::evssm;
	uint32_t expectedPerFrame = 1;  ///< 可被模块构造期 `expectCount` 覆写
};

/**
 * 边表（唯一真相源）。
 *
 * 新增一条边 = 在这里加一行 + 在归属模块里发一次 `emit`。**只加行不发射**会被帧末对账抓
 * （门开着却 0 次），**只发射不加行**编译不过（没有边名可发）。
 * @param id 边
 * @return 边的静态描述
 */
export const RgSyncEdgeDesc& syncEdgeDesc(RgSyncEdgeId id);

/** 边的下标（计数数组用；导出 = impl unit 也靠它，非导出名在 import 侧不可见）。 */
export constexpr uint32_t syncEdgeIndex(RgSyncEdgeId edge) {
	return static_cast<uint32_t>(edge);
}

/**
 * 一条 **compute ↔ compute hazard 的申报**（本刀唯一新增的人工半边）。
 *
 * ## 为什么这一张表是「人工半边」而不是又一份注释
 *
 * hazard 的**存在**由机器派生（`compute_access_log`：反射方向 × 工厂的堆槽绑定），本表只回答
 * 「这条 hazard 靠哪条边同步」。两侧缺一侧都不成立：只有表 = 注释（shader 改名/删 binding
 * 没人红），只有派生 = 不知道哪条边算覆盖。互锁由 `tests/test_compute_hazard.cppm` 的双源
 * 对账用例执行（每条声明的 writer 必须在生成物里 `writable`、reader 必须 `readable`）。
 *
 * ## 🔴 匹配是**对称**的（已知限制，别假装它管）
 *
 * 我们只有**方向**、没有**执行顺序**（反射不知道谁先跑，本层刻意不引入相位模型——见
 * `compute_access_log` 文件头），所以查表按 `(shader, param)` 的**无序对**：只要这一对之间
 * 存在任意一条申报边就**通过**。
 * ⟹ **边的 src/dst mask 是否与真实先后匹配，本判据不管**。那由两件事各自负责：模块自己的
 * 发射点（它知道顺序）+ 现有 `expectedPerFrame` 的应发次数对账（忘发/少发/多发/门关却发）。
 * `writer*` / `reader*` 的命名因此只是**给双源对账用的角色声明**（谁该 writable、谁该 readable），
 * 不参与匹配。
 *
 * ## 🔴 本表**没有**「不需要边」的豁免位
 *
 * 没有 reason 字段、没有「声明这条 hazard 无需同步」的口子。理由：一条「补一行带 reason 就绿」
 * 的登记表没有牙（本仓刚因此撤回过一条规则；判据 = 双相对账成立的前提是两个来源各自携带对方
 * 推不出的信息，而人写的 reason 不是第二个来源）。真出现不需要边的新 hazard 时，那是另一次
 * 设计讨论，不是在这里预留形状的地方。
 */
export struct RgComputeHazardEdge {
	std::string_view writerShader;  ///< 写侧 shader 文件名（"izb_create.comp.slang"）
	std::string_view writerParam;   ///< 写侧 binding 变量名（"head"）
	std::string_view readerShader;  ///< 读侧 shader 文件名
	std::string_view readerParam;   ///< 读侧 binding 变量名
	RgSyncEdgeId edge;              ///< 覆盖它的同步边
};

/**
 * hazard 表（唯一真相源的数据面在 `offgraph_sync_impl.cppm`，本函数是访问器）。
 *
 * 条目数由表本身给出（不另开一个 constexpr 计数——那会给「有人偷偷加了一条」多一个可以不动的
 * 地方；数量锚直接钉 `computeHazardEdges().size()`）。
 * @return 全部申报条目
 */
export std::span<const RgComputeHazardEdge> computeHazardEdges();

/**
 * 对账一条 hazard 类：它有没有被 hazard 表里的某条边覆盖。
 *
 * 🔴 **只在 shader object 创建期调用**（工厂内），不每帧重算——EVSSM / IZB 是首帧懒构造，
 * 对账就在那一刻发生，之后日志与表都不再变。
 * @param hazard 日志派生出的一条 hazard 类
 * @return 覆盖它的边；未覆盖 = Error（消息点名**两侧**的 shader + param + 槽号并指路表名）
 */
export std::expected<RgSyncEdgeId, Error> checkComputeHazard(const RgComputeHazardClass& hazard);

/**
 * 一条 **图附件共享的同步边申报**（批次 B2-4④′：双源对账的人工半边，与
 * `RgComputeHazardEdge` 同型但按**图附件名**索引）。
 *
 * ## 这一张表回答什么
 *
 * 图里一个 `kind=buffer` 附件同时出现「storageWrite 声明 × storageRead 声明」= 图**看见了**
 * 一次跨 pass 共享，但图对它**零产物**（storage usage 结构性不进 barrier 计划，B2-3 的
 * plan-only 护栏）——真实同步仍由模块经边表发。本表把「这份共享靠哪条边同步」写成
 * 机器可查的申报：图的声明面（`RgGraphDesc`）与这张表在 `dynamic_render_graph` 的
 * `reconcileAttachmentSyncEdges` 里对账，**缺边 = 启动期/声明期/重编译期点名抛错**。
 *
 * ## 🔴 匹配只看「有没有边」，不看 mask 方向（与 hazard 表同一条已知限制）
 *
 * 表里 `edge` 的 src/dst 是否与真实先后匹配，本判据**不管**——那是发射点（它知道顺序）与
 * `expectedPerFrame` 应发次数对账的账。把「方向谎报」变红的机制是**编译 fail-fast**：
 * 消费声明排在生产声明之前 = 读前置拒；同 pass 读写 = countRole 拒。两条各自红。
 *
 * ## 🔴 本表同样**没有**「不需要边」的豁免位（同 hazard 表：豁免位没有牙）
 */
export struct RgAttachmentSyncEdge {
	std::string_view attachment;  ///< 图附件名（kind=buffer；名字单一来源 = 归属模块的常量）
	RgSyncEdgeId edge;            ///< 覆盖这份共享的同步边
};

/**
 * 附件↔边 表（唯一真相源的数据面在 `offgraph_sync_impl.cppm`，本函数是访问器）。
 * @return 全部申报条目（条目数由表本身给出，不另开 constexpr 计数）
 */
export std::span<const RgAttachmentSyncEdge> attachmentSyncEdges();

/**
 * 查一个图附件名有没有被附件↔边 表覆盖。
 * @param name 图附件名（如 "meshletVisibleFlags"）
 * @return 覆盖它的边；未覆盖 = Error（消息点名附件并指路表名，口径同 `checkComputeHazard`）
 */
export std::expected<RgSyncEdgeId, Error> checkAttachmentSyncEdge(std::string_view name);

/**
 * AS 写覆盖的**纯判据**（P3a2b 第一刀 → P3b 第一半改用语义）：一条 AS 构建写要算
 * "真发过"，必须**两个半边都在**：
 *  - `buildToCopy > 0` = 构建命令真的录了（`tlasBuildToCopy` 紧跟在 build 之后；模块早退时
 *    它是 0）。它是"build 发生过"的证据，不是这条屏障本身；
 *  - `graphMemoryBarriers > 0` = 图产的那条 build→ray query 内存屏障真的被执行器发了
 *    （P3b 起发射权归图，`OffGraphSync` 的账里已经看不到它）。
 *
 * 为什么是"与"而不是旧的"或"：两个半边各挡一种失效，任一单独成立都不够——
 * 只 build 不挡读 = ray query 读到未完成的 AS；只有图计划而没有 build = 屏障挡了个空气
 * （计划是静态的，不管构建有没有发生）。旧判据把 build→compute 当图外边，所以能用"或"。
 *
 * 参数是**取数**（`OffGraphSync::emitted(edge)` 与执行器的图屏障计数），判据本身零设备、
 * 零全局状态：Renderer 只负责取数与出声，判断住在这里才可单测。只覆盖 AS 写这一格；
 * buffer/image 的完整期望账本是 P3a2c。
 * @param buildToCopy        `RgSyncEdgeId::tlasBuildToCopy` 本帧实发次数
 * @param graphMemoryBarriers 本帧执行器发出的图内存屏障条数（`RgPassPlan::memoryBarriers`）
 * @return true = build 发生过 **且** 图那条 build→读屏障真发过
 */
export constexpr bool asWriteCovered(uint32_t buildToCopy, uint32_t graphMemoryBarriers) {
	return buildToCopy > 0 && graphMemoryBarriers > 0;
}

/**
 * 图外写覆盖的**通用纯判据**（P3a2c2；`asWriteCovered` 是它在 build 写上的特例）：
 * 一条图外写要算"真发过"，先看它的证明边实发 > 0；若这条写的后继另有**图产内存屏障**
 * （`requiresGraphMemoryBarrier`，今天的 build→ray query 那条），图屏障计数也必须 > 0。
 *
 * 为什么 copy 写不要求图屏障：copy→compute 那条夹在 copy 命令之后、仍由模块经
 * `OffGraphSync` 发（`tlasCopyToCompute`），图插不进去。两个半边各自对应一种失效：
 * 证明边 0 = 写没发生（或没录）；图屏障 0 = 写了但对读者不可见。
 * @param requiresGraphMemoryBarrier 该写的后继是否另有图产内存屏障
 * @param proveEdgeEmitted 证明边本帧实发次数
 * @param graphMemoryBarriers 本帧执行器发出的图内存屏障条数
 * @return true = 写发生过，且（若需要）图屏障也发过
 */
export constexpr bool offGraphWriteCovered(bool requiresGraphMemoryBarrier,
	uint32_t proveEdgeEmitted, uint32_t graphMemoryBarriers) {
	return proveEdgeEmitted > 0 && (!requiresGraphMemoryBarrier || graphMemoryBarriers > 0);
}

/**
 * 帧内发射账（Renderer 持有一个实例，按引用传给各图外模块）。
 *
 * 判据形状与 B1a 的 `OffGraphSchedule::checkCoverage` **同构**（门开 ⟺ 发生过），差别只在
 * 这里比的是"次数"而不是"有没有"——因为一条边可以合法地每帧发 N 次（EVSSM 的 mip 链）。
 */
export class OffGraphSync {
   public:
	/** 边数（单测与诊断用）。 */
	static constexpr uint32_t kEdgeCount = static_cast<uint32_t>(RgSyncEdgeId::count);

	/** 帧首（drawFrame 开场）：清本帧发射计数（期望次数是启动期事实，跨帧保留）。 */
	void beginFrame();

	/**
	 * 记账：本帧这条边发过一次。
	 *
	 * 🔴 **由 `emit` 调用，也是单测驱动判据核的入口**——`emit` 要 `CommandBuffer`（设备级），
	 * 对账逻辑本身却零设备，所以两者必须能分开测。代价说清楚：单测测不到"`emit` 里有没有
	 * 忘调本函数"，那一条由**真程序变异**覆盖（删一次 `emit` ⟹ 帧末必须红，口径同 §7.1）。
	 * @param edge 边
	 */
	void recordEmission(RgSyncEdgeId edge) { ++counts[syncEdgeIndex(edge)]; }

	/**
	 * 启动期覆写某条边的应发次数（模块构造期调用）。
	 *
	 * 为什么放在**构造期**而不是录制期：录制期申报 = 模块自己出题自己答，那条判据就自证了。
	 * 构造期申报的是"我的循环跑 `mipLevels-1` 次"这种**关于模块结构**的事实，
	 * 而"本帧真的跑了这么多次吗"仍然是独立检查（把 barrier 挪出循环立刻红）。
	 * @param edge 边
	 * @param expected 每帧应发次数
	 */
	void expectCount(RgSyncEdgeId edge, uint32_t expected_);

	/**
	 * 发射一条**全局执行序**边（`MemoryBarrier2`）：物化 + 发命令 + 记账，不可分割。
	 * @param cmd 录制中的命令缓冲
	 * @param edge 边（scope 必须是 `executionOrder`）
	 */
	void emit(vk::raii::CommandBuffer& cmd, RgSyncEdgeId edge);

	/**
	 * 发射一条 **buffer** 边（`BufferMemoryBarrier2`，整块覆盖）。
	 *
	 * 没有 `size` 参数不是偷懒：现场勘察里全部 buffer barrier 都是 `VK_WHOLE_SIZE`
	 * （`izb_shadow_impl.cppm` 的 `bufferBarrier` 写死整块），而 `VK_WHOLE_SIZE` 是 C 宏，
	 * 在接口单元里不可见——**宁可等真需要子区间时再加，也不在这里重述一个常量**。
	 *
	 * 🔴 **两个重载都不校验 `desc.scope` 与自身匹配**，这是有意的：错配的两个方向不对称。
	 * 把 buffer 档的边发给**全局**那个重载 = 得到一条 `VkMemoryBarrier2`（无句柄 = 覆盖全部
	 * 资源）= **过度同步**，白付成本但不会错；反方向要调用方**主动交出一个 buffer 句柄**，
	 * 手里没句柄就发不出来。所以错配的典型后果是"慢"而不是"漏同步"，不值得为它在录制热路径
	 * 上加分支、也不值得把边表拆成两份枚举（本仓不用 `assert`，Release 下等于没有）。
	 * 真出现"该窄的档发宽了"由谁抓？= B2 的依赖图与 L2（同文 §7.3），不是这里。
	 * @param cmd    录制中的命令缓冲
	 * @param edge   边（scope 必须是 `buffer`）
	 * @param buffer 覆盖的 buffer 句柄（句柄归模块所有，词表不持）
	 */
	void emit(vk::raii::CommandBuffer& cmd, RgSyncEdgeId edge, vk::Buffer buffer);

	/**
	 * @param edge 边
	 * @return 本帧该边已发次数（诊断与单测用）
	 */
	uint32_t emitted(RgSyncEdgeId edge) const { return counts[syncEdgeIndex(edge)]; }

	/**
	 * 帧末对账：实发次数 vs 应发次数，**两个半边各一条**。
	 *
	 * @param gateActive 与 `RgSyncGate` 同序的启用位（门关 = false）
	 * @return 空值 = 一致；否则 Error（首条违规，消息点名边 / 实发 / 应发）
	 */
	std::expected<void, Error> checkEmission(std::span<const bool> gateActive) const;

   private:
	/** 本帧发射计数（下标 = `RgSyncEdgeId`）。 */
	std::array<uint32_t, kEdgeCount> counts{};
	/** 应发次数（初值取边表，模块构造期可覆写）。 */
	std::array<uint32_t, kEdgeCount> expected = [] {
		std::array<uint32_t, kEdgeCount> table{};
		for (uint32_t i = 0; i < kEdgeCount; ++i)
			table[i] = syncEdgeDesc(static_cast<RgSyncEdgeId>(i)).expectedPerFrame;
		return table;
	}();
};

}  // namespace Knodax
