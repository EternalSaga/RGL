module;
/**
 * test_offgraph_sync —— 图外同步的申报即发射（批次 B1b → git:docs/compute_调研.md §7.2–§7.6）
 *
 * 被测 = `kdx/offgraph_sync.cppm`（kdxgfx 成员）里**零设备**的那三面：usage 词表（掩码物化）、
 * 边表（命令流的唯一来源）、发射账（`recordEmission` / `checkEmission`）。`emit` 本体要
 * `CommandBuffer` ⟹ 不进本文件，由真程序变异覆盖（口径见文末）。
 *
 * ## 为什么值得测
 *
 * 这一层的卖点是「barrier 参数由词表物化，模块不写 mask 字面量」。这句话本身**就是一次语义
 * 改写**——迁移时只要有一个 bit 抄错，画面可能今天不变、换个驱动/换台机器才变。所以本文件的
 * 主要职责不是"测逻辑"，而是**钉死"迁移没改语义"**。
 *
 * ## 期望值的出处（不抄被测码）
 *
 * 全部掩码期望值 = **迁移前**各模块代码里 barrier 调用点的字面量：EVSSM 三处 =
 * `kdx/evssm_shadow_impl.cppm` 的 `stageBarrier(...)`；IZB 十三处 = `kdx/izb_shadow_impl.cppm`
 * 的 `bufferBarrier(...)`（两处 helper 现已删除，git 可查）；GpuCull 八处 =
 * `kdx/gpu_cull_impl.cppm` 的 `recordCullPass` / `recordFanoutDispatch` 里就地手写的八个
 * `vk::MemoryBarrier2` / `vk::BufferMemoryBarrier2` 现场（本就没有 helper，现已删除，git 可查）。
 * 应发次数同理：`mipLevels − 1` 来自 EVSSM ③ 那个循环的圈数（`level = 1; level < mipLevels`）。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *   1. **词表改一位**：`computeReadWrite` 的 access 去掉 `eShaderWrite`、或
 *      `priorAccessWideGfx` 补上 `eComputeShader`
 *      （把两条宽档并成一条）→ 「词表逐位」与「边物化出的掩码对」两条同时红。
 *   2. **边的 src/dst 互换**：`evssm_moments_chain` 的 src/dst 对调 → 边表用例红。
 *   3. **边挂错门**：`izb_dump_head` 的 gate 从 `izbDump` 改成 `izb` → 边表用例红 +
 *      「子门关着却发」那条红（后者是 §7.5 第 1 条"条件边写两条边各挂各的门"的机器判据）。
 *   4. **对账少半边**：删 `active && got != want` → 「门开少发」红；删 `!active && got != 0`
 *      → 「门关却发」红（后者守逐位不变红线：门关必须零命令）。
 *   5. **只比"有没有"不比次数**：把 `got != want` 弱化成 `got == 0` → 「门开多发」那条红。
 *      它保证 L1 真的是**次数**账，而不是 B1a 那个布尔账的复制品。
 *   6. `beginFrame` 不清账 → 跨帧那条红（第二帧少发必须红）。
 *   7. `expectCount` 不生效（或 `expected` 初值被 `beginFrame` 一起清掉）→ 「构造期申报 7 次」
 *      那组里的两条红（发 7 次反而报违规 / 发 1 次就绿）。
 *   8. 门位表长度不校验 → 「长度不符」那条红（新增门而帧末没跟上 = 静默漏对账）。
 *   9. 词表养闲原子（加了没人用的条目）→ 「每个原子都被某条边用到」那条红。
 *  10. IZB 十三条里漏一条（发射点删掉而边表没删）→ 「IZB 门开着发够」那条红并点名漏的边。
 *  11. GpuCull 八条里漏一条 → 「cull 八条边全发够」那条红并点名漏的边；把 `cull_seq_fanout_chain`
 *      的 gate 从 `cullFanout` 改成 `cull`（子门并父门）→ 边表用例 + 「子门关着却发」那条同时红。
 *  12. 三个 `priorAccess*` 宽档并成一个（让 `priorAccessSceneData` 直接返回 Cs 那对掩码）→
 *      「词表逐位」里那条 **access 不等式**变回等式 ⟹ 红（scene data 的源侧没有 ShaderWrite、
 *      却有另一个写者的 TransferWrite，方向不同 = 不是同一件事）。
 *  13. **B2-4② meshlet 四条**：漏一条（`recordDispatch` 里删一次 `sync.emit`）→ 「meshlet 四条
 *      边全发够」那条红并点名漏的那条；门关（服务为空 / itemCount=0）却发 → 「门关着却发了边」
 *      那条红；`meshlet_scene_copy_to_compute` 的 gate 从 `meshlet` 改成任何子门 → 边表用例红
 *      （= 把 §7.8 那条"不要把 bug 藏进护栏里"的裁决改回去了）；`computeReadWithHeap` 少
 *      `eResourceHeapReadEXT` 一位 → 「词表逐位」的**不等式**（与窄档 computeRead 比）变等式 ⟹ 红。
 *
 * 🔴 **本文件测不到的**（说清楚，别把"全绿"读成"同步对了"）：`emit` 里有没有忘调
 * `recordEmission`，以及"该发 barrier 的地方根本没写边"。前者由真程序变异覆盖（删一次
 * `sync.emit` ⟹ 帧末必须红，门开配方见 §7.1）；后者是 L2 的活，本层明确不做（§7.3）。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来
#include <string_view>

export module test_offgraph_sync;

import kdxstd;
import kdxvk;  // vk::PipelineStageFlagBits2 / vk::AccessFlagBits2（期望值字面量要用）
import offgraph_sync;
import vkerror;  // Error（expected 的失败侧）

namespace Knodax {
namespace {

using Stage = vk::PipelineStageFlagBits2;
using Acc = vk::AccessFlagBits2;

/** 一帧的门位现场（默认全关 = 只有被点名的门开着）。 */
struct Gates {
	bool evssm = false;
	bool izb = false;
	bool izbDump = false;
	bool izbMask = false;
	bool cull = false;
	bool cullFanout = false;
	bool meshlet = false;
	bool tlasRefit = false;
	bool skinnedBlas = false;
	bool pointEvssm = false;
	bool vfx = false;
	bool hiZ = false;
	bool diTile = false;
};

/** 门位数组（顺序 = `RgSyncGate` 声明序；帧末真实现场用**具名赋值**，见 §7.5）。 */
constexpr std::array<bool, kSyncGateCount> gates(const Gates& g) {
	return {g.evssm, g.izb, g.izbDump, g.izbMask, g.cull, g.cullFanout, g.meshlet, g.tlasRefit,
		g.skinnedBlas, g.pointEvssm, g.vfx, g.hiZ, g.diTile};
}

/** 失败消息（绿 = 空串）；口径同 `test_offgraph_contract`。 */
std::string messageOf(const std::expected<void, Error>& result) {
	return result.has_value() ? std::string{} : result.error().message;
}

/** 发 N 次某条边（不碰命令缓冲：判据核经 `recordEmission` 驱动，见接口注释）。 */
void emitTimes(OffGraphSync& sync, RgSyncEdgeId edge, uint32_t times = 1) {
	for (uint32_t i = 0; i < times; ++i) sync.recordEmission(edge);
}

/** IZB 全部 13 条边（「IZB 门开着发够」那条按它逐个发；漏一个就是漏一条判据）。 */
constexpr RgSyncEdgeId kIzbEdges[] = {
	RgSyncEdgeId::izbHeadPriorToClear, RgSyncEdgeId::izbHeadClearToCreate,
	RgSyncEdgeId::izbHeadCreateToPrime, RgSyncEdgeId::izbNodesCreateToPrime,
	RgSyncEdgeId::izbMaskPriorToClear, RgSyncEdgeId::izbMaskClearToPass,
	RgSyncEdgeId::izbDumpHead, RgSyncEdgeId::izbDumpNodes, RgSyncEdgeId::izbDumpMask,
	RgSyncEdgeId::izbDumpStagingToHost, RgSyncEdgeId::izbHeadToMaskPass,
	RgSyncEdgeId::izbNodesToMaskPass, RgSyncEdgeId::izbMaskToLight,
};

/**
 * GpuCull 全部 8 条边（含挂在**子门** `cullFanout` 上的那条扇出边）。
 * 「cull 门开着发够」那条按它逐个发；「全发够」的现场门位因此是 `{.cull = true, .cullFanout = true}`。
 */
constexpr RgSyncEdgeId kCullEdges[] = {
	RgSyncEdgeId::cullHeapHostToReads, RgSyncEdgeId::cullScenePriorToCopy,
	RgSyncEdgeId::cullSceneCopyToReads, RgSyncEdgeId::cullSeqUploadToCreate,
	RgSyncEdgeId::cullSeqWriteToReadback, RgSyncEdgeId::cullCountWriteToReadback,
	RgSyncEdgeId::cullReadbackToHost, RgSyncEdgeId::cullSeqFanoutChain,
};

/**
 * MeshletCullService 全部 4 条边（批次 B2-4②；出处 = 迁移前 `recordDispatch` 里手抄的
 * 四条 barrier：一条 global + 两条 buffer 合并在一次 `pipelineBarrier2`，加 dispatch 后一条）。
 * 🔴 四条**全挂父门** `meshlet`，没有子门——scene data 那条虽是条件发射，也不给它挂
 * "scene buffer 就绪没"的门（裁决与理由 → `RgSyncGate::meshlet` 的注释 + §7.8）。
 */
constexpr RgSyncEdgeId kMeshletEdges[] = {
	RgSyncEdgeId::meshletHeapSceneToCompute, RgSyncEdgeId::meshletSceneCopyToCompute,
	RgSyncEdgeId::meshletVisiblePriorToWrite, RgSyncEdgeId::meshletVisibleWriteToMesh,
};

/**
 * TLAS 逐帧 refit 的两条模块边（门 `rtgi.dynamic_tlas`；一次 refit 各发一条）。
 * build→ray query 那条自 P3b 第一半起不在这里：发射权归图/执行器（`RgMemoryBarrierPlan`），
 * 不再是 `OffGraphSync` 的边。
 */
constexpr RgSyncEdgeId kTlasRefitEdges[] = {
	RgSyncEdgeId::tlasInstancesHostToBuild, RgSyncEdgeId::tlasScratchPriorToBuild,
};

/** C2a previous TLAS copy ring 的两条边（同门 `tlasRefit`；一次 clone 各发一条，expected 1/1）。 */
constexpr RgSyncEdgeId kTlasCopyEdges[] = {
	RgSyncEdgeId::tlasBuildToCopy, RgSyncEdgeId::tlasCopyToCompute,
};

}  // namespace

TEST_CASE("offgraph_sync: usage 词表逐位钉死（期望值 = 迁移前各模块 barrier 字面量）") {
	// —— EVSSM 级间链（出处：evssm_shadow_impl.cppm 的 recordFrame 级间 barrier）——
	CHECK(syncUsageMasks(RgSyncUsage::computeRead).stage == Stage::eComputeShader);
	CHECK(syncUsageMasks(RgSyncUsage::computeRead).access == Acc::eShaderRead);
	// 级间 src：`eComputeShader, eShaderWrite`
	CHECK(syncUsageMasks(RgSyncUsage::computeWrite).stage == Stage::eComputeShader);
	CHECK(syncUsageMasks(RgSyncUsage::computeWrite).access == Acc::eShaderWrite);
	// 级间 dst：`eComputeShader, eShaderRead | eShaderWrite`（**两个位都要在**）
	CHECK(syncUsageMasks(RgSyncUsage::computeReadWrite).stage == Stage::eComputeShader);
	CHECK(syncUsageMasks(RgSyncUsage::computeReadWrite).access ==
		(Acc::eShaderRead | Acc::eShaderWrite));

	// —— IZB（出处：izb_shadow_impl.cppm 的 bufferBarrier 十三处调用点）——
	// 图形阶段三个原子：AG/SW（mask frag 写）、AG/SR（frag 读）、AG/SW|SR（清零后两侧都要）
	CHECK(syncUsageMasks(RgSyncUsage::graphicsWrite).stage == Stage::eAllGraphics);
	CHECK(syncUsageMasks(RgSyncUsage::graphicsWrite).access == Acc::eShaderWrite);
	CHECK(syncUsageMasks(RgSyncUsage::graphicsRead).stage == Stage::eAllGraphics);
	CHECK(syncUsageMasks(RgSyncUsage::graphicsRead).access == Acc::eShaderRead);
	CHECK(syncUsageMasks(RgSyncUsage::graphicsReadWrite).stage == Stage::eAllGraphics);
	CHECK(syncUsageMasks(RgSyncUsage::graphicsReadWrite).access ==
		(Acc::eShaderRead | Acc::eShaderWrite));
	// 传输与 host 三原子（dump 链：compute/frag 写 → 拷出读 → host 读 mapped 内存）
	CHECK(syncUsageMasks(RgSyncUsage::transferRead).stage == Stage::eTransfer);
	CHECK(syncUsageMasks(RgSyncUsage::transferRead).access == Acc::eTransferRead);
	CHECK(syncUsageMasks(RgSyncUsage::transferWrite).stage == Stage::eTransfer);
	CHECK(syncUsageMasks(RgSyncUsage::transferWrite).access == Acc::eTransferWrite);
	CHECK(syncUsageMasks(RgSyncUsage::hostRead).stage == Stage::eHost);
	CHECK(syncUsageMasks(RgSyncUsage::hostRead).access == Acc::eHostRead);
	// FillBuffer 那条的 dst：AllCommands / MemoryWrite
	CHECK(syncUsageMasks(RgSyncUsage::allCommandsWrite).stage == Stage::eAllCommands);
	CHECK(syncUsageMasks(RgSyncUsage::allCommandsWrite).access == Acc::eMemoryWrite);
	// 两条跨帧宽档：只差 compute 一档，**这一位就是"资源被谁碰过"这条信息本身**
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessWideCs).stage
		== (Stage::eAllGraphics | Stage::eComputeShader | Stage::eTransfer));
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessWideCs).access
		== (Acc::eShaderWrite | Acc::eShaderRead | Acc::eTransferRead));
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessWideGfx).stage
		== (Stage::eAllGraphics | Stage::eTransfer));
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessWideGfx).access
		== (Acc::eShaderWrite | Acc::eShaderRead | Acc::eTransferRead));
	// 阳性对照：两条宽档**必须**不同（并档变异在这里也红，且红得能看懂为什么）
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessWideCs).stage
		!= syncUsageMasks(RgSyncUsage::priorAccessWideGfx).stage);

	// —— GpuCull（出处：迁移前 gpu_cull_impl.cppm 的 recordCullPass 七处 + recordFanoutDispatch
	// 一处现场）——
	// heapBarrier 的 src：旧代码 `eHost, eHostWrite`（本层唯一 host **写**侧原子）
	CHECK(syncUsageMasks(RgSyncUsage::hostWrite).stage == Stage::eHost);
	CHECK(syncUsageMasks(RgSyncUsage::hostWrite).access == Acc::eHostWrite);
	// heapBarrier 的 dst：四个 access **一个都不能少**——少哪一位，那种读法就失去排序
	CHECK(syncUsageMasks(RgSyncUsage::heapReadWide).stage == Stage::eAllGraphics);
	CHECK(syncUsageMasks(RgSyncUsage::heapReadWide).access
		== (Acc::eResourceHeapReadEXT | Acc::eSamplerHeapReadEXT | Acc::eTransferRead
			| Acc::eShaderRead));
	// preBarrier 的 src：AG|CS|TR / SR|TW（scene data 只被 shader 读、被另一条 CB 拷写）
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessSceneData).stage
		== (Stage::eAllGraphics | Stage::eComputeShader | Stage::eTransfer));
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessSceneData).access
		== (Acc::eShaderRead | Acc::eTransferWrite));
	// 阳性对照（变异 12）：三条宽档**不许并成一个**。sceneData 与 Cs 的 stage 恰好同宽，但
	// access 方向不同（少 SW|TR、多 TW）——那几位之差正是"谁碰过它、往哪个方向碰"本身。
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessSceneData).access
		!= syncUsageMasks(RgSyncUsage::priorAccessWideCs).access);
	CHECK(syncUsageMasks(RgSyncUsage::heapReadWide).access
		!= syncUsageMasks(RgSyncUsage::graphicsRead).access);
	// —— MeshletCullService（出处：迁移前 meshlet_cull_service_impl.cppm 的 recordDispatch
	// 里手抄的 barrier 字面量，一次 pipelineBarrier2 装了「一条 global + 两条 buffer」）——
	// (a) 的 src：`eHost | eTransfer` / `eHostWrite | eTransferWrite`（两个生产者：heap 描述符
	// 的 host 写 + scene data 的拷贝写）。**两个位都要在**——少 Host 那位 = 放过描述符的 host 写，
	// 后果是 compute 拿旧描述符去读（读错地址），比读旧数据坏一档。
	CHECK(syncUsageMasks(RgSyncUsage::hostAndCopyWrite).stage
		== (Stage::eHost | Stage::eTransfer));
	CHECK(syncUsageMasks(RgSyncUsage::hostAndCopyWrite).access
		== (Acc::eHostWrite | Acc::eTransferWrite));
	// (a) 的 dst：`eComputeShader` / `eShaderRead | eResourceHeapReadEXT`。与窄档 computeRead
	// 的**唯一**差别就是 heap 那一位 ⟹ 阳性对照钉"这一位不许被顺手抹掉"。
	CHECK(syncUsageMasks(RgSyncUsage::computeReadWithHeap).stage == Stage::eComputeShader);
	CHECK(syncUsageMasks(RgSyncUsage::computeReadWithHeap).access
		== (Acc::eShaderRead | Acc::eResourceHeapReadEXT));
	CHECK(syncUsageMasks(RgSyncUsage::computeReadWithHeap).access
		!= syncUsageMasks(RgSyncUsage::computeRead).access);
	// (c) 的 src：`eAllGraphics | eComputeShader` / `eShaderRead | eShaderWrite`（跨帧 WAR + WAW）。
	// 与两条 priorAccessWide* 的差别是**两处**：stage 少 Transfer（标志表不被拷出读）、
	// access 少 TransferRead 但**多 ShaderWrite**（上一帧的 compute 写也要挡）。
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessGfxCsReadWrite).stage
		== (Stage::eAllGraphics | Stage::eComputeShader));
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessGfxCsReadWrite).access
		== (Acc::eShaderRead | Acc::eShaderWrite));
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessGfxCsReadWrite).stage
		!= syncUsageMasks(RgSyncUsage::priorAccessWideCs).stage);
	CHECK(syncUsageMasks(RgSyncUsage::priorAccessGfxCsReadWrite).access
		!= syncUsageMasks(RgSyncUsage::priorAccessWideCs).access);
	// —— TLAS 逐帧 refit（门 `rtgi.dynamic_tlas`）新增 4 枚 ——
	// 期望值出处 = `accelstructures.adoc` 的三段 must（scratch / src|dst AS / 其它输入 buffer）
	// + `VUID-VkMemoryBarrier2-{src,dst}AccessMask-03927/-03928` 的合法搭配，**不是**抄被测码。
	// 🔴 三条"少一位就错"的对照各自钉住一个静默失效，缺任一条另一条就是摆设：
	//  · asBuildWrite 与 asBuildReadWrite 差 READ 一位 → 放过 scratch 的 WAR（构建器读自己上次的中间数据）；
	//  · asBuildInputRead 用 ShaderRead 而**不是** AS_READ → 挡的是一类根本不发生的访问，
	//    host 写实例数组那条序静默不存在（这是四条里最容易写错、也最不会响的一条）。
	CHECK(syncUsageMasks(RgSyncUsage::asBuildWrite).stage
		== Stage::eAccelerationStructureBuildKHR);
	CHECK(syncUsageMasks(RgSyncUsage::asBuildWrite).access
		== Acc::eAccelerationStructureWriteKHR);
	CHECK(syncUsageMasks(RgSyncUsage::asBuildReadWrite).stage
		== Stage::eAccelerationStructureBuildKHR);
	CHECK(syncUsageMasks(RgSyncUsage::asBuildReadWrite).access
		== (Acc::eAccelerationStructureReadKHR | Acc::eAccelerationStructureWriteKHR));
	// scratch 那两条的**差别就是 READ 一位**（写成一样就等于没有写前依赖）。
	CHECK(syncUsageMasks(RgSyncUsage::asBuildWrite).access
		!= syncUsageMasks(RgSyncUsage::asBuildReadWrite).access);
	CHECK(syncUsageMasks(RgSyncUsage::asBuildInputRead).stage
		== Stage::eAccelerationStructureBuildKHR);
	CHECK(syncUsageMasks(RgSyncUsage::asBuildInputRead).access == Acc::eShaderRead);
	// 阳性对照：输入档**不许**是 AS_READ（那是"被追的 AS + scratch"那一档，规范分得很清）。
	CHECK(syncUsageMasks(RgSyncUsage::asBuildInputRead).access
		!= Acc::eAccelerationStructureReadKHR);
	// 宽档：ray query 读 AS ⟹ 阶段只能 CS（RAY_TRACING_SHADER 那一位要 rayTracingPipeline 特性，
	// 本路线只开 ray query）。合法性的正面依据 = `-03927` 里"rayQuery 启用时任意 *_SHADER_BIT 皆可"。
	CHECK(syncUsageMasks(RgSyncUsage::computeReadAs).stage == Stage::eComputeShader);
	CHECK(syncUsageMasks(RgSyncUsage::computeReadAs).access
		== Acc::eAccelerationStructureReadKHR);
	// 与窄档 computeRead 的**唯一**差别就是 AS_READ/ShaderRead 这一位（同 heap 那两条的口径）。
	CHECK(syncUsageMasks(RgSyncUsage::computeReadAs).access
		!= syncUsageMasks(RgSyncUsage::computeRead).access);
	// —— C2a previous TLAS copy ring 新增 2 枚（出处 = `access_mask_2_common.adoc` 的
	// -03927/-03928：AllCommands 同时许可 AS_READ 与 AS_WRITE）。stage 特意不是 AS_COPY：
	// 那一位要 rayTracingMaintenance1 特性（本机 RADV 未启用，实测 VVL 直接点名）。
	CHECK(syncUsageMasks(RgSyncUsage::asCopyRead).stage == Stage::eAllCommands);
	CHECK(syncUsageMasks(RgSyncUsage::asCopyRead).access == Acc::eAccelerationStructureReadKHR);
	CHECK(syncUsageMasks(RgSyncUsage::asCopyWrite).stage == Stage::eAllCommands);
	CHECK(syncUsageMasks(RgSyncUsage::asCopyWrite).access == Acc::eAccelerationStructureWriteKHR);
	// 两条只差 access 一位（读 src / 写 dst）。并成一条 = 漏掉任一侧都看不出来。
	CHECK(syncUsageMasks(RgSyncUsage::asCopyRead).access
		!= syncUsageMasks(RgSyncUsage::asCopyWrite).access);
	// 与 AS_BUILD 那一档的**阶段**必须不同：copy 走 AllCommands（跨设备唯一合法），build 走 AS_BUILD。
	CHECK(syncUsageMasks(RgSyncUsage::asCopyWrite).stage
		!= syncUsageMasks(RgSyncUsage::asBuildWrite).stage);
	// 词表规模（守的变异 = 「加/删原子却没动本文件」：数字对不上立刻红，逼后来者为新原子补
	// 上面那组逐位断言，而不是只往枚举里塞一行就完事）
	CHECK(static_cast<uint32_t>(RgSyncUsage::count) == 24);

	// 变异 9：词表不养闲原子——每个原子至少被某条边的某一侧用到。加原子而没人用 = 白占一个
	// "看起来已覆盖"的名额，后面铺客户时会被当成现成的档乱用。
	for (uint32_t u = 0; u < static_cast<uint32_t>(RgSyncUsage::count); ++u) {
		const auto usage = static_cast<RgSyncUsage>(u);
		bool used = false;
		for (uint32_t e = 0; e < OffGraphSync::kEdgeCount; ++e) {
			const auto& desc = syncEdgeDesc(static_cast<RgSyncEdgeId>(e));
			used = used || desc.src == usage || desc.dst == usage;
		}
		CHECK_MESSAGE(used, "usage 原子未被任何边使用（要么接上客户，要么删掉这条）");
	}
}

TEST_CASE("offgraph_sync: 边表逐条钉死 = 旧代码 barrier 调用的等价形态") {
	struct Expect {
		RgSyncEdgeId id;
		std::string_view name;
		RgSyncScope scope;
		RgSyncGate gate;
		vk::PipelineStageFlags2 srcStage;  // 用 Flags<> 而非位枚举：`a | b` 物化出的就是 Flags<>
		vk::AccessFlags2 srcAccess;
		vk::PipelineStageFlags2 dstStage;
		vk::AccessFlags2 dstAccess;
	};
	using enum RgSyncGate;
	using enum RgSyncScope;
	// 逐字段出处：迁移前 evssm_shadow_impl.cppm 的 ①/③/④ 与 izb_shadow_impl.cppm 的 ②③④⑤⑦⑧
	// + beginMaskPass / endMaskPass 三处调用点，以及 gpu_cull_impl.cppm 的 recordCullPass
	// 七处（heap / scene 前后 / 序列上传 / 序列+count 读回 / host 读回）+ recordFanoutDispatch 一处。
	constexpr Expect expects[] = {
		// EVSSM 只余 mip 级间链边；depth→compute / compute→light 两条已归图的布局/barrier 计划。
		{RgSyncEdgeId::evssmMomentsChain, "evssm_moments_chain", executionOrder, evssm,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eComputeShader,
			Acc::eShaderRead | Acc::eShaderWrite},
		{RgSyncEdgeId::izbHeadPriorToClear, "izb_head_prior_to_clear", buffer, izb,
			Stage::eAllGraphics | Stage::eComputeShader | Stage::eTransfer,
			Acc::eShaderWrite | Acc::eShaderRead | Acc::eTransferRead,
			Stage::eAllCommands, Acc::eMemoryWrite},
		{RgSyncEdgeId::izbHeadClearToCreate, "izb_head_clear_to_create", buffer, izb,
			Stage::eAllCommands, Acc::eMemoryWrite, Stage::eComputeShader, Acc::eShaderWrite},
		{RgSyncEdgeId::izbHeadCreateToPrime, "izb_head_create_to_prime", buffer, izb,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eComputeShader, Acc::eShaderRead},
		{RgSyncEdgeId::izbNodesCreateToPrime, "izb_nodes_create_to_prime", buffer, izb,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eComputeShader, Acc::eShaderRead},
		{RgSyncEdgeId::izbMaskPriorToClear, "izb_mask_prior_to_clear", buffer, izb,
			Stage::eAllGraphics | Stage::eTransfer,
			Acc::eShaderWrite | Acc::eShaderRead | Acc::eTransferRead,
			Stage::eAllCommands, Acc::eMemoryWrite},
		{RgSyncEdgeId::izbMaskClearToPass, "izb_mask_clear_to_pass", buffer, izb,
			Stage::eAllCommands, Acc::eMemoryWrite, Stage::eAllGraphics,
			Acc::eShaderWrite | Acc::eShaderRead},
		{RgSyncEdgeId::izbDumpHead, "izb_dump_head", buffer, izbDump,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eTransfer, Acc::eTransferRead},
		{RgSyncEdgeId::izbDumpNodes, "izb_dump_nodes", buffer, izbDump,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eTransfer, Acc::eTransferRead},
		{RgSyncEdgeId::izbDumpMask, "izb_dump_mask", buffer, izbDump,
			Stage::eAllGraphics, Acc::eShaderWrite, Stage::eTransfer, Acc::eTransferRead},
		{RgSyncEdgeId::izbDumpStagingToHost, "izb_dump_staging_to_host", buffer, izbDump,
			Stage::eTransfer, Acc::eTransferWrite, Stage::eHost, Acc::eHostRead},
		{RgSyncEdgeId::izbHeadToMaskPass, "izb_head_to_mask_pass", buffer, izbMaskSegment,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eAllGraphics, Acc::eShaderRead},
		{RgSyncEdgeId::izbNodesToMaskPass, "izb_nodes_to_mask_pass", buffer, izbMaskSegment,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eAllGraphics, Acc::eShaderRead},
		{RgSyncEdgeId::izbMaskToLight, "izb_mask_to_light", buffer, izbMaskSegment,
			Stage::eAllGraphics, Acc::eShaderWrite, Stage::eAllGraphics, Acc::eShaderRead},
		// —— GpuCull 八条（出处：迁移前 gpu_cull_impl.cppm 的 recordCullPass 七处 +
		// recordFanoutDispatch 一处，逐条对应当时的字面量）——
		{RgSyncEdgeId::cullHeapHostToReads, "cull_heap_host_to_reads", executionOrder, cull,
			Stage::eHost, Acc::eHostWrite, Stage::eAllGraphics,
			Acc::eResourceHeapReadEXT | Acc::eSamplerHeapReadEXT | Acc::eTransferRead
				| Acc::eShaderRead},
		{RgSyncEdgeId::cullScenePriorToCopy, "cull_scene_prior_to_copy", buffer, cull,
			Stage::eAllGraphics | Stage::eComputeShader | Stage::eTransfer,
			Acc::eShaderRead | Acc::eTransferWrite, Stage::eTransfer, Acc::eTransferWrite},
		{RgSyncEdgeId::cullSceneCopyToReads, "cull_scene_copy_to_reads", buffer, cull,
			Stage::eTransfer, Acc::eTransferWrite, Stage::eAllGraphics, Acc::eShaderRead},
		{RgSyncEdgeId::cullSeqUploadToCreate, "cull_seq_upload_to_create", buffer, cull,
			Stage::eTransfer, Acc::eTransferWrite, Stage::eComputeShader,
			Acc::eShaderRead | Acc::eShaderWrite},
		{RgSyncEdgeId::cullSeqWriteToReadback, "cull_seq_write_to_readback", buffer, cull,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eTransfer, Acc::eTransferRead},
		// 与上一条四条掩码**逐位相同**（旧代码就是 `cntBarrier = seqBarrier` 只换 buffer），
		// 但资源不同 ⟹ 刻意两条边（漏发时点名资源），先例 = izb_nodes_create_to_prime
		{RgSyncEdgeId::cullCountWriteToReadback, "cull_count_write_to_readback", buffer, cull,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eTransfer, Acc::eTransferRead},
		{RgSyncEdgeId::cullReadbackToHost, "cull_readback_to_host", executionOrder, cull,
			Stage::eTransfer, Acc::eTransferWrite, Stage::eHost, Acc::eHostRead},
		// 唯一挂**子门**的一条：`recordFanoutDispatch` 只在 nEntryStreams>0 时被调
		{RgSyncEdgeId::cullSeqFanoutChain, "cull_seq_fanout_chain", buffer, cullFanout,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eComputeShader,
			Acc::eShaderRead | Acc::eShaderWrite},
		// —— MeshletCullService 四条（出处：迁移前 meshlet_cull_service_impl.cppm 的
		// recordDispatch 里手抄的四条 barrier，逐位对应当时的字面量）——
		// (a) 合并档：一条 global 同时挡 heap 描述符的 host 写与 scene data 的拷贝写。
		// 它只能是 executionOrder —— dst 里的 ResourceHeapReadEXT 作用在堆对象上，给不了句柄。
		{RgSyncEdgeId::meshletHeapSceneToCompute, "meshlet_heap_scene_to_compute",
			executionOrder, meshlet, Stage::eHost | Stage::eTransfer,
			Acc::eHostWrite | Acc::eTransferWrite, Stage::eComputeShader,
			Acc::eShaderRead | Acc::eResourceHeapReadEXT},
		// (b) scene data 拷入 → compute 读（旧代码 size 写 kSceneDataBytes，与 WHOLE_SIZE 等价）
		{RgSyncEdgeId::meshletSceneCopyToCompute, "meshlet_scene_copy_to_compute", buffer,
			meshlet, Stage::eTransfer, Acc::eTransferWrite, Stage::eComputeShader,
			Acc::eShaderRead},
		// (c) 标志表写前依赖（跨帧 WAR/WAW）。与下一条同资源、不同方向 ⟹ 刻意两条
		{RgSyncEdgeId::meshletVisiblePriorToWrite, "meshlet_visible_prior_to_write", buffer,
			meshlet, Stage::eAllGraphics | Stage::eComputeShader,
			Acc::eShaderRead | Acc::eShaderWrite, Stage::eComputeShader, Acc::eShaderWrite},
		// compute 写标志 → mesh shader 读（dst 是 AG 而不是 FS：MeshShaderStage 含在 AG 里）
		{RgSyncEdgeId::meshletVisibleWriteToMesh, "meshlet_visible_write_to_mesh", buffer,
			meshlet, Stage::eComputeShader, Acc::eShaderWrite, Stage::eAllGraphics,
			Acc::eShaderRead},
		// —— TLAS 逐帧 refit 两条（门 `rtgi.dynamic_tlas`；出处 = `accelstructures.adoc` 的三段
		// must + `-03927/-03928` 的合法搭配，**不是**抄被测码。两条全是 executionOrder：
		// 一次 AS 构建同时碰实例数组 / scratch / dst AS 三种资源，buffer 档给不出唯一句柄，
		// 而 src 掩码本身就窄（只有 Host 写 / 只有 AS_BUILD），全局序**不比真实访问宽**。
		// ⚠ build→ray query 那条已切给图（P3b 第一半），不在本表——它的掩码由图计划用例钉。——
		// ① host 直写实例数组 → AS 构建读输入（dst 是 ShaderRead 而不是 AS_READ，见 usage 用例）
		{RgSyncEdgeId::tlasInstancesHostToBuild, "tlas_instances_host_to_build",
			executionOrder, tlasRefit, Stage::eHost, Acc::eHostWrite,
			Stage::eAccelerationStructureBuildKHR, Acc::eShaderRead},
		// ② 跨帧 scratch / dst AS 复用（src 与 dst 同宽是刻意的：构建器对 scratch 既读又写）
		{RgSyncEdgeId::tlasScratchPriorToBuild, "tlas_scratch_prior_to_build", executionOrder,
			tlasRefit, Stage::eAccelerationStructureBuildKHR,
			Acc::eAccelerationStructureReadKHR | Acc::eAccelerationStructureWriteKHR,
			Stage::eAccelerationStructureBuildKHR,
			Acc::eAccelerationStructureReadKHR | Acc::eAccelerationStructureWriteKHR},
		// C2a previous TLAS copy ring 两条：③ build 写 → copy 读 src；④ copy 写 dst → ray query 读。
		// copy 那一侧阶段 = AllCommands（AS_COPY 位要 rayTracingMaintenance1，本机无；见 usage 用例）。
		{RgSyncEdgeId::tlasBuildToCopy, "tlas_build_to_copy", executionOrder, tlasRefit,
			Stage::eAccelerationStructureBuildKHR, Acc::eAccelerationStructureWriteKHR,
			Stage::eAllCommands, Acc::eAccelerationStructureReadKHR},
		{RgSyncEdgeId::tlasCopyToCompute, "tlas_copy_to_compute", executionOrder, tlasRefit,
			Stage::eAllCommands, Acc::eAccelerationStructureWriteKHR,
			Stage::eComputeShader, Acc::eAccelerationStructureReadKHR},
		// C1 动态 BLAS refit 三条：与 TLAS 三条**掩码逐位相同**，但资源与门不同（自己的服务在场）。
		{RgSyncEdgeId::skinnedPosHostToBuild, "skinned_pos_host_to_build", executionOrder,
			skinnedBlas, Stage::eHost, Acc::eHostWrite,
			Stage::eAccelerationStructureBuildKHR, Acc::eShaderRead},
		{RgSyncEdgeId::skinnedBlasScratchPrior, "skinned_blas_scratch_prior", executionOrder,
			skinnedBlas, Stage::eAccelerationStructureBuildKHR,
			Acc::eAccelerationStructureReadKHR | Acc::eAccelerationStructureWriteKHR,
			Stage::eAccelerationStructureBuildKHR,
			Acc::eAccelerationStructureReadKHR | Acc::eAccelerationStructureWriteKHR},
		{RgSyncEdgeId::skinnedBlasBuildToCompute, "skinned_blas_build_to_compute",
			executionOrder, skinnedBlas, Stage::eAccelerationStructureBuildKHR,
			Acc::eAccelerationStructureWriteKHR, Stage::eComputeShader,
			Acc::eAccelerationStructureReadKHR},
		// 点光矩链级间（I2 Phase 3b）：与 evssm_moments_chain **掩码逐位相同**，但门不同
		//（pointEvssm vs evssm）——两条链各自独立构造，共用一个数组元素就分不开应发次数。
		{RgSyncEdgeId::pointEvssmMomentsChain, "point_evssm_moments_chain", executionOrder,
			pointEvssm, Stage::eComputeShader, Acc::eShaderWrite, Stage::eComputeShader,
			Acc::eShaderRead | Acc::eShaderWrite},
		// VFX 四条（P1/P2 实现层）：① 上传（TR 写 → CS 读，全局执行序；三张表一条 barrier）
		// ② 粒子池跨帧写前（上一帧 AG|CS 读写 → 本帧 CS 写）③ spawn 写 → simulate 读写
		// ④ simulate 写 → draw 的 AG 读。
		{RgSyncEdgeId::vfxUploadToSim, "vfx_upload_to_sim", executionOrder, vfx,
			Stage::eTransfer, Acc::eTransferWrite, Stage::eComputeShader, Acc::eShaderRead},
		{RgSyncEdgeId::vfxParticlesPriorToSim, "vfx_particles_prior_to_sim", buffer, vfx,
			Stage::eAllGraphics | Stage::eComputeShader,
			Acc::eShaderRead | Acc::eShaderWrite, Stage::eComputeShader, Acc::eShaderWrite},
		{RgSyncEdgeId::vfxSpawnToSimulate, "vfx_spawn_to_simulate", buffer, vfx,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eComputeShader,
			Acc::eShaderRead | Acc::eShaderWrite},
		{RgSyncEdgeId::vfxParticlesToDraw, "vfx_particles_to_draw", buffer, vfx,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eAllGraphics, Acc::eShaderRead},
		// 共享 Hi-Z 金字塔级间链（批 1D）：掩码与 evssm_moments_chain **逐位相同**，但门
		// 不同（hiZ）——金字塔独立构造，共用一个数组元素就分不开应发次数。
		{RgSyncEdgeId::hiZChain, "hi_z_chain", executionOrder, hiZ,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eComputeShader,
			Acc::eShaderRead | Acc::eShaderWrite},
		// 光栅直接光 Tiled 剔除（阶段 1 批 1B-1）：compute 写 di_tile_lights → light /
		// transparent fragment 读（AG/ShaderRead；fragment stage 含在 AllGraphics 里）。
		{RgSyncEdgeId::diTileCullToReaders, "di_tile_cull_to_readers", buffer, diTile,
			Stage::eComputeShader, Acc::eShaderWrite, Stage::eAllGraphics, Acc::eShaderRead},
	};
	// 边数也要钉：加边不写用例 = 新边没人验（这条红比"某条边写错"更常见）。
	REQUIRE(std::size(expects) == OffGraphSync::kEdgeCount);

	for (const auto& want : expects) {
		INFO("edge #" << static_cast<int>(want.id) << " = " << want.name);
		const auto& desc = syncEdgeDesc(want.id);
		CHECK(desc.name == want.name);
		CHECK(desc.scope == want.scope);
		// 变异 3：挂错门在这里红（EVSSM 三条挂 evssm；IZB 的 recordFrame 六条挂 izb、
		// dump 四条挂 izbDump、mask pass 三条挂 izbMaskSegment）
		CHECK(desc.gate == want.gate);
		// 🔴 判据本体：边**物化出的四条掩码** == 旧代码那四条。不是只钉"边指向哪两个原子"——
		// 那还要再经过一次词表，红了得两处对照才知道哪一处错。
		CHECK(syncUsageMasks(desc.src).stage == want.srcStage);
		CHECK(syncUsageMasks(desc.src).access == want.srcAccess);
		CHECK(syncUsageMasks(desc.dst).stage == want.dstStage);
		CHECK(syncUsageMasks(desc.dst).access == want.dstAccess);
	}
}

TEST_CASE("offgraph_sync: 门开着 ⟺ 发够次数（L1 的两个半边）") {
	const auto on = gates({.evssm = true});
	OffGraphSync sync;

	// 阳性锚点：默认应发次数（边表全是 1）全发够 ⟹ 必须绿
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::evssmMomentsChain);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());

	// 半边 A：门开着少发 = 漏同步 = 未定义行为，必须当场红并点名边
	sync.beginFrame();
	const auto low = messageOf(sync.checkEmission(std::span<const bool>{on}));
	REQUIRE_FALSE(low.empty());
	CHECK(low.find("evssm_moments_chain") != std::string::npos);

	// 变异 5：把"次数"弱化成"有没有"，下面这条是唯一能抓住它的用例
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::evssmMomentsChain, 2);
	CHECK_FALSE(sync.checkEmission(std::span<const bool>{on}).has_value());
}

TEST_CASE("offgraph_sync: IZB 十三条边全发够才绿；漏一条就点名那条") {
	const auto on = gates({.izb = true, .izbDump = true, .izbMask = true});
	OffGraphSync sync;

	// 阳性锚点：IZB 三道门全开、13 条各发一次 ⟹ 绿（IZB 没有循环边，应发次数全是 1）
	sync.beginFrame();
	for (const auto edge : kIzbEdges) emitTimes(sync, edge);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());
	CHECK(std::size(kIzbEdges) == 13);

	// 变异 10：漏一条（发射点被删而边表还在）。逐条漏一遍 = 每条边都被判据覆盖过，
	// 而不是"有一条被覆盖了所以整表大概没问题"。
	for (const auto skip : kIzbEdges) {
		sync.beginFrame();
		for (const auto edge : kIzbEdges) {
			if (edge != skip) emitTimes(sync, edge);
		}
		const auto msg = messageOf(sync.checkEmission(std::span<const bool>{on}));
		REQUIRE_FALSE(msg.empty());
		INFO("漏掉的边：" << syncEdgeDesc(skip).name);
		CHECK(msg.find(syncEdgeDesc(skip).name) != std::string::npos);
	}
}

TEST_CASE("offgraph_sync: cull 八条边全发够才绿；逐条漏发各点名一条") {
	// 现场门位 = 两道门全开（八条里有 1 条挂在子门 cullFanout 上，见边表）
	const auto on = gates({.cull = true, .cullFanout = true});
	OffGraphSync sync;

	// 阳性锚点：cull 两道门全开、8 条各发一次 ⟹ 绿（cull 没有循环边，应发次数全是 1）
	sync.beginFrame();
	for (const auto edge : kCullEdges) emitTimes(sync, edge);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());
	CHECK(std::size(kCullEdges) == 8);

	// 变异 11：漏一条（发射点被删而边表还在）。逐条漏一遍 = 每条边都被判据覆盖过。
	for (const auto skip : kCullEdges) {
		sync.beginFrame();
		for (const auto edge : kCullEdges) {
			if (edge != skip) emitTimes(sync, edge);
		}
		const auto msg = messageOf(sync.checkEmission(std::span<const bool>{on}));
		REQUIRE_FALSE(msg.empty());
		INFO("漏掉的边：" << syncEdgeDesc(skip).name);
		CHECK(msg.find(syncEdgeDesc(skip).name) != std::string::npos);
	}
}

TEST_CASE("offgraph_sync: VFX 四条边全发够才绿；逐条漏发各点名一条") {
	// 现场门位 = 只开 vfx 一道门（门 = 图里有 vfx_sim pass，边由 VfxSimBody 每帧恒发）。
	const auto on = gates({.vfx = true});
	OffGraphSync sync;
	constexpr RgSyncEdgeId kVfxEdges[] = {RgSyncEdgeId::vfxUploadToSim,
		RgSyncEdgeId::vfxParticlesPriorToSim, RgSyncEdgeId::vfxSpawnToSimulate,
		RgSyncEdgeId::vfxParticlesToDraw};

	// 阳性锚点：门开着、4 条各发一次 ⟹ 绿（应发次数全是 1）。
	sync.beginFrame();
	for (const auto edge : kVfxEdges) emitTimes(sync, edge);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());
	CHECK(std::size(kVfxEdges) == 4);

	// 漏一条（发射点被删而边表还在）。③ 与 ④ 同资源不同方向、② 与 ③ 同资源不同窗口
	// ⟹ 必须点名到具体那条，红了才能直接对着 VfxSimBody::record 的序号读。
	for (const auto skip : kVfxEdges) {
		sync.beginFrame();
		for (const auto edge : kVfxEdges) {
			if (edge != skip) emitTimes(sync, edge);
		}
		const auto msg = messageOf(sync.checkEmission(std::span<const bool>{on}));
		REQUIRE_FALSE(msg.empty());
		INFO("漏掉的边：" << syncEdgeDesc(skip).name);
		CHECK(msg.find(syncEdgeDesc(skip).name) != std::string::npos);
	}

	// 门关却发 = 红（与其它族同一条红线）。
	const auto allOff = gates({});
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::vfxUploadToSim);
	CHECK_FALSE(sync.checkEmission(std::span<const bool>{allOff}).has_value());
}

TEST_CASE("offgraph_sync: meshlet 四条边全发够才绿；逐条漏发各点名一条") {
	// 现场门位 = 只开 meshlet 一道门。🔴 四条边**全挂父门**，所以这里没有"子门开/关"两半：
	// scene data 那条虽是条件发射，也**不**给它挂子门（裁决 → `RgSyncGate::meshlet` 注释）。
	// 于是本用例同时是那条裁决的机器判据：谁给那条边换了门，边表用例立刻红。
	const auto on = gates({.meshlet = true});
	OffGraphSync sync;

	// 阳性锚点：门开着、4 条各发一次 ⟹ 绿（应发次数全是 1：一次 dispatch 一条边）
	sync.beginFrame();
	for (const auto edge : kMeshletEdges) emitTimes(sync, edge);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());
	CHECK(std::size(kMeshletEdges) == 4);

	// 漏一条（发射点被删而边表还在）。逐条漏一遍 = 每条边都被判据覆盖过。
	// 这四条里 (b) 与 (c) 同资源不同方向、(a) 与 (b) 部分语义重叠 ⟹ "少发一次"必须
	// 能点名到具体哪条，否则红了分不清是漏了写前依赖还是漏了 dispatch 后的读序。
	for (const auto skip : kMeshletEdges) {
		sync.beginFrame();
		for (const auto edge : kMeshletEdges) {
			if (edge != skip) emitTimes(sync, edge);
		}
		const auto msg = messageOf(sync.checkEmission(std::span<const bool>{on}));
		REQUIRE_FALSE(msg.empty());
		INFO("漏掉的边：" << syncEdgeDesc(skip).name);
		CHECK(msg.find(syncEdgeDesc(skip).name) != std::string::npos);
	}
}

TEST_CASE("offgraph_sync: meshlet 门关着却发了边 = 红（门关零命令 = 逐位不变红线）") {
	// 现场：meshlet 门**关**（服务为空，或有服务但 itemCount = 0 ⟹ recordDispatch 第一行早退）。
	// 其余门全关，所以任何一条边出现都只可能来自 meshlet 那四条。
	const auto allOff = gates({});
	OffGraphSync sync;

	// 阳性锚点：门关且零发射 ⟹ 绿（不许反过来把"门关零发射"也判红）
	sync.beginFrame();
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{allOff})).empty());

	// 门关却发 ⟹ 逐条点名（= 门关路径多了一条 barrier = 破逐位不变）
	for (const auto edge : kMeshletEdges) {
		sync.beginFrame();
		emitTimes(sync, edge);
		const auto msg = messageOf(sync.checkEmission(std::span<const bool>{allOff}));
		REQUIRE_FALSE(msg.empty());
		INFO("门关却发的边：" << syncEdgeDesc(edge).name);
		CHECK(msg.find(syncEdgeDesc(edge).name) != std::string::npos);
	}
}

TEST_CASE("offgraph_sync: TLAS refit 两条边全发够才绿；逐条漏发各点名一条") {
	// 现场门位 = 只开 tlasRefit 一道门（= `Renderer::tlasRefit` 非空）。两条边**全挂这一道门**，
	// 刻意没有子门：CPU 半边失败时 `recordTlasUpdate` 两条一条都不发（根因另有 error 出声），
	// 帧末读数就是"门开着却发了 0 次"——那是**症状**，与那条 error 配对，不是给它挂子门的理由
	// （裁决同 `RgSyncGate::meshlet`：门位口径一旦变成"这个状态合法吗"，护栏就在状态坏掉时闭嘴）。
	const auto on = gates({.tlasRefit = true});
	OffGraphSync sync;

	// 阳性锚点：门开着、2 条各发一次 + C2a 两条 copy 边 ⟹ 绿（它们同挂 tlasRefit 门）
	sync.beginFrame();
	for (const auto edge : kTlasRefitEdges) emitTimes(sync, edge);
	for (const auto edge : kTlasCopyEdges) emitTimes(sync, edge);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());
	CHECK(std::size(kTlasRefitEdges) == 2);
	CHECK(std::size(kTlasCopyEdges) == 2);

	// 逐条漏一遍：两条各是一次独立的失效面（① host 写不可见 = 构建读上一帧的矩阵；
	// ② scratch/dst AS 跨帧竞争 = 随机坏 TLAS），红了必须能点名是哪一条。
	// （build→ray query 那条已切给图，它的漏发由图计划用例 + asWriteCovered 守）
	for (const auto skip : kTlasRefitEdges) {
		sync.beginFrame();
		for (const auto edge : kTlasRefitEdges) {
			if (edge != skip) emitTimes(sync, edge);
		}
		for (const auto edge : kTlasCopyEdges) emitTimes(sync, edge);
		const auto msg = messageOf(sync.checkEmission(std::span<const bool>{on}));
		REQUIRE_FALSE(msg.empty());
		INFO("漏掉的边：" << syncEdgeDesc(skip).name);
		CHECK(msg.find(syncEdgeDesc(skip).name) != std::string::npos);
	}
}

TEST_CASE("offgraph_sync: TLAS refit 门关着却发了边 = 红（门关零命令 = 逐位不变红线）") {
	const auto allOff = gates({});
	OffGraphSync sync;

	// 阳性锚点：门关且零发射 ⟹ 绿
	sync.beginFrame();
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{allOff})).empty());

	// 门 `rtgi.dynamic_tlas` 关着却出现任何一条 ⟹ 出厂命令流多了一条 barrier = 四枚截图锚的前提破了
	for (const auto edge : kTlasRefitEdges) {
		sync.beginFrame();
		emitTimes(sync, edge);
		const auto msg = messageOf(sync.checkEmission(std::span<const bool>{allOff}));
		REQUIRE_FALSE(msg.empty());
		INFO("门关却发的边：" << syncEdgeDesc(edge).name);
		CHECK(msg.find(syncEdgeDesc(edge).name) != std::string::npos);
	}
}

TEST_CASE("offgraph_sync: C2a previous TLAS copy 两条边 1/1，门关零命令") {
	// 门 = tlasRefit（clone 只在 rtgi.dynamic_tlas 开时录）。两条边各一条命令：
	// build→copy 在 clone 之前，copy→compute 在 clone 之后；缺任一条 = 上一帧几何的可见性无账。
	const auto on = gates({.tlasRefit = true});
	OffGraphSync sync;

	sync.beginFrame();
	for (const auto edge : kTlasCopyEdges) emitTimes(sync, edge);
	MESSAGE("【读数】previous TLAS copy 两边实发 = " << sync.emitted(kTlasCopyEdges[0]) << "/"
		<< sync.emitted(kTlasCopyEdges[1]) << "（应发 1/1）");
	CHECK(sync.emitted(kTlasCopyEdges[0]) == 1u);
	CHECK(sync.emitted(kTlasCopyEdges[1]) == 1u);
	// 与 TLAS refit 两条一起发才是完整的一帧（门相同，expected 全 1）
	for (const auto edge : kTlasRefitEdges) emitTimes(sync, edge);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());

	// 逐条漏发：必须点名是哪一条（build→copy 与 copy→compute 是两种完全不同的失效）
	for (const auto skip : kTlasCopyEdges) {
		sync.beginFrame();
		for (const auto edge : kTlasRefitEdges) emitTimes(sync, edge);
		for (const auto edge : kTlasCopyEdges)
			if (edge != skip) emitTimes(sync, edge);
		const auto msg = messageOf(sync.checkEmission(std::span<const bool>{on}));
		REQUIRE_FALSE(msg.empty());
		INFO("漏掉的边：" << syncEdgeDesc(skip).name);
		CHECK(msg.find(syncEdgeDesc(skip).name) != std::string::npos);
	}

	// 门关（dynamic_tlas=false）却发了边 = 出厂命令流多了 barrier，必须红
	const auto off = gates({});
	for (const auto edge : kTlasCopyEdges) {
		sync.beginFrame();
		emitTimes(sync, edge);
		const auto msg = messageOf(sync.checkEmission(std::span<const bool>{off}));
		REQUIRE_FALSE(msg.empty());
		CHECK(msg.find(syncEdgeDesc(edge).name) != std::string::npos);
	}
}

TEST_CASE("offgraph_sync: AS 写覆盖判据 asWriteCovered（P3a2b → P3b 新语义）") {
	// 判据 = 「build 发生过」∧「图那条 build→ray query 屏障真的发了」。P3b 起后者的发射权
	// 归图/执行器：OffGraphSync 的账里只剩 tlasBuildToCopy 能证明 build 命令录过
	// （它紧跟在 build 之后），图屏障条数由 recordPassLoop 的读数给。
	// 🔴 这里只喂读数（同本文件其余用例）：asWriteCovered 是纯判据，emit 本体要命令缓冲、
	//    图屏障要执行器，均由真程序变异覆盖。
	OffGraphSync sync;
	CHECK(sync.emitted(RgSyncEdgeId::tlasBuildToCopy) == 0u);
	CHECK_FALSE(asWriteCovered(sync.emitted(RgSyncEdgeId::tlasBuildToCopy), 0u));

	// 两个半边缺一不可（旧判据是"或"——这两条就是把它改红的变异）：
	CHECK_FALSE(asWriteCovered(1u, 0u));  // build 发生但图屏障没发 = ray query 读到未完成 AS
	CHECK_FALSE(asWriteCovered(0u, 1u));  // 图屏障发了但 build 没发生 = 屏障挡了个空气

	// 都成立才覆盖；判据是「有没有」，不是次数上限
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::tlasBuildToCopy);
	CHECK(asWriteCovered(sync.emitted(RgSyncEdgeId::tlasBuildToCopy), 1u));
	CHECK(asWriteCovered(2u, 3u));
}

TEST_CASE("offgraph_sync: 图外写通用判据 offGraphWriteCovered（P3a2c2，copy 写不要图屏障）") {
	// build 写 = asWriteCovered 的语义（两个半边都在）：见上一条；这里是它是特例的证明。
	CHECK(offGraphWriteCovered(true, 1u, 1u));
	CHECK_FALSE(offGraphWriteCovered(true, 0u, 1u));
	CHECK_FALSE(offGraphWriteCovered(true, 1u, 0u));
	// copy 写：证明边（tlasCopyToCompute）实发即可，图插不进 copy 命令之后那条边。
	CHECK_FALSE(offGraphWriteCovered(false, 0u, 0u));  // copy 没发生 = 红
	CHECK(offGraphWriteCovered(false, 1u, 0u));        // copy 发过 = 绿（不需要图屏障）
	CHECK(offGraphWriteCovered(false, 1u, 5u));        // 图屏障多少与它无关
}

TEST_CASE("offgraph_sync: C1 三条边一次包围 N 实例 —— expected 恒 1，与实例数无关") {
	// 编舞（recordSkinnedBlasUpdate）：pre 两条 → N 条 build（不进账）→ post 一条。
	// 主 agent 复核点：N=2 时这三条各仍只发 1 次，帧末 checkEmission 不该红。
	constexpr RgSyncEdgeId kSkinned[] = {
		RgSyncEdgeId::skinnedPosHostToBuild, RgSyncEdgeId::skinnedBlasScratchPrior,
		RgSyncEdgeId::skinnedBlasBuildToCompute,
	};
	const auto on = gates({.skinnedBlas = true});
	OffGraphSync sync;
	for (const uint32_t n : {1u, 2u, 3u}) {
		sync.beginFrame();
		emitTimes(sync, kSkinned[0]);  // pre: host 写 → AS_BUILD 读
		emitTimes(sync, kSkinned[1]);  // pre: scratch / dst AS 跨帧
		for (uint32_t i = 0; i < n; ++i) { (void)i; /* N 条 build，不进发射账 */ }
		emitTimes(sync, kSkinned[2]);  // post: build 写 → compute ray query 读
		MESSAGE("【读数】N=" << n << " 三边实发 = " << sync.emitted(kSkinned[0]) << "/"
			<< sync.emitted(kSkinned[1]) << "/" << sync.emitted(kSkinned[2]) << "（应发 1/1/1）");
		CHECK(sync.emitted(kSkinned[0]) == 1u);
		CHECK(sync.emitted(kSkinned[1]) == 1u);
		CHECK(sync.emitted(kSkinned[2]) == 1u);
		CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());
	}
	// 变异红：旧编舞逐实例发三条 → N=2 时实发 2，edge 表期望 1，帧末必须红。
	sync.beginFrame();
	for (uint32_t i = 0; i < 2u; ++i)
		for (const auto edge : kSkinned) emitTimes(sync, edge);
	CHECK(sync.emitted(kSkinned[0]) == 2u);
	CHECK_FALSE(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());
}

TEST_CASE("offgraph_sync: 子门 cullFanout 关着却发了 = 红（cull 侧的条件边）") {
	// 现场：cull 档在跑，但静态 DGC 流**没建**（`dgcStatic` 关 / NV 路 = 出厂常见形态）
	const auto parentOnly = gates({.cull = true});
	OffGraphSync sync;

	// 阳性锚点：只发 cull 门那 7 条 ⟹ 绿（子门关 = 扇出边必须零条）
	sync.beginFrame();
	for (const auto edge : kCullEdges) {
		if (edge != RgSyncEdgeId::cullSeqFanoutChain) emitTimes(sync, edge);
	}
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{parentOnly})).empty());

	// 子门关着却发了那条 ⟹ 红且点名（= 没建流的 cull 档命令流多了一条 barrier）
	sync.beginFrame();
	for (const auto edge : kCullEdges) emitTimes(sync, edge);
	const auto bad = messageOf(sync.checkEmission(std::span<const bool>{parentOnly}));
	REQUIRE_FALSE(bad.empty());
	CHECK(bad.find("cull_seq_fanout_chain") != std::string::npos);

	// 反向：子门开着却没发 ⟹ 同样红（流建了 = 那条边一条不能少）
	const auto withFanout = gates({.cull = true, .cullFanout = true});
	sync.beginFrame();
	for (const auto edge : kCullEdges) {
		if (edge != RgSyncEdgeId::cullSeqFanoutChain) emitTimes(sync, edge);
	}
	const auto low = messageOf(sync.checkEmission(std::span<const bool>{withFanout}));
	REQUIRE_FALSE(low.empty());
	CHECK(low.find("cull_seq_fanout_chain") != std::string::npos);
}

TEST_CASE("offgraph_sync: 子门（dump / mask 段）关着却发了 = 红（§7.5 条件边的机器判据）") {
	// 现场：IZB 本体开着，但本帧**不是** dump 帧、shadow0 段也空（= 出厂 IZB 档的常态）
	const auto parentOnly = gates({.izb = true});
	OffGraphSync sync;

	// 阳性锚点：只发 izb 门那 6 条 ⟹ 绿（子门关 = 子边必须零条，这正是"条件边写两条边"
	// 的形态：dump 边不靠"次数写 0/4"表达，而是挂在自己的门上）
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::izbHeadPriorToClear);
	emitTimes(sync, RgSyncEdgeId::izbHeadClearToCreate);
	emitTimes(sync, RgSyncEdgeId::izbHeadCreateToPrime);
	emitTimes(sync, RgSyncEdgeId::izbNodesCreateToPrime);
	emitTimes(sync, RgSyncEdgeId::izbMaskPriorToClear);
	emitTimes(sync, RgSyncEdgeId::izbMaskClearToPass);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{parentOnly})).empty());

	// 子门关着却发了一条 dump 边 ⟹ 红且点名那条边（= 门关时命令流多了一条 barrier）
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::izbHeadPriorToClear);
	emitTimes(sync, RgSyncEdgeId::izbHeadClearToCreate);
	emitTimes(sync, RgSyncEdgeId::izbHeadCreateToPrime);
	emitTimes(sync, RgSyncEdgeId::izbNodesCreateToPrime);
	emitTimes(sync, RgSyncEdgeId::izbMaskPriorToClear);
	emitTimes(sync, RgSyncEdgeId::izbMaskClearToPass);
	emitTimes(sync, RgSyncEdgeId::izbDumpHead);
	const auto bad = messageOf(sync.checkEmission(std::span<const bool>{parentOnly}));
	REQUIRE_FALSE(bad.empty());
	CHECK(bad.find("izb_dump_head") != std::string::npos);

	// 反向：子门开着却没发 ⟹ 同样红（dump 门开 = 四条一条不能少）
	const auto withDump = gates({.izb = true, .izbDump = true});
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::izbHeadPriorToClear);
	emitTimes(sync, RgSyncEdgeId::izbHeadClearToCreate);
	emitTimes(sync, RgSyncEdgeId::izbHeadCreateToPrime);
	emitTimes(sync, RgSyncEdgeId::izbNodesCreateToPrime);
	emitTimes(sync, RgSyncEdgeId::izbMaskPriorToClear);
	emitTimes(sync, RgSyncEdgeId::izbMaskClearToPass);
	CHECK_FALSE(sync.checkEmission(std::span<const bool>{withDump}).has_value());
}

TEST_CASE("offgraph_sync: 门关着必须零命令（逐位不变红线的同步侧）") {
	const auto off = gates({});  // 六道门全关
	OffGraphSync sync;
	// 门关 + 一条没发 = 唯一合法形态
	sync.beginFrame();
	CHECK(sync.checkEmission(std::span<const bool>{off}).has_value());

	// 门关却发了 = 门关时命令流多了一条 barrier = 破逐位不变
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::evssmMomentsChain);
	const auto bad = messageOf(sync.checkEmission(std::span<const bool>{off}));
	REQUIRE_FALSE(bad.empty());
	CHECK(bad.find("evssm_moments_chain") != std::string::npos);

	// IZB 侧同型（首发客户红过不代表别的客户也红）
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::izbMaskToLight);
	const auto bad2 = messageOf(sync.checkEmission(std::span<const bool>{off}));
	REQUIRE_FALSE(bad2.empty());
	CHECK(bad2.find("izb_mask_to_light") != std::string::npos);

	// cull 侧同型：`cull_replay=cpu` 档（出厂默认）整条 GPU 集不上 CB ⟹ 八条一条都不该发，
	// 发一条就是「门关时命令流多了一条 barrier」= 破逐位不变
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::cullReadbackToHost);
	const auto bad3 = messageOf(sync.checkEmission(std::span<const bool>{off}));
	REQUIRE_FALSE(bad3.empty());
	CHECK(bad3.find("cull_readback_to_host") != std::string::npos);
}

TEST_CASE("offgraph_sync: 构造期申报的次数跨帧生效，本帧计数每帧清零") {
	const auto on = gates({.evssm = true});
	OffGraphSync sync;
	// EVSSM 构造期那句 `expectCount(chain, mipLevels - 1)` 的等价现场（mipLevels = 8）
	sync.expectCount(RgSyncEdgeId::evssmMomentsChain, 7);

	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::evssmMomentsChain, 7);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());
	CHECK(sync.emitted(RgSyncEdgeId::evssmMomentsChain) == 7);

	// 变异 6：`beginFrame` 若不清账，第二帧会拿上一帧剩下的 7 被读成"够"
	sync.beginFrame();
	CHECK(sync.emitted(RgSyncEdgeId::evssmMomentsChain) == 0);
	emitTimes(sync, RgSyncEdgeId::evssmMomentsChain, 6);  // 循环少跑一圈（mip 数被改动）
	CHECK_FALSE(sync.checkEmission(std::span<const bool>{on}).has_value());

	// 变异 7：应发次数是**启动期**事实，若被 beginFrame 一起清回 1，这条会误判成绿
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::evssmMomentsChain);
	CHECK_FALSE(sync.checkEmission(std::span<const bool>{on}).has_value());
}

TEST_CASE("offgraph_sync: Hi-Z 级间链构造期申报 7 次（kHiZMipLevels−1），门关零命令") {
	// HiZBuilder 构造期那句 `expectCount(hiZChain, kHiZMipLevels − 1)` 的等价现场（8 级链）。
	// 发射点 = recordFrame 降采样循环每次 dispatch 之前一条；少一圈 = 漏同步，多一条 = 白付。
	const auto on = gates({.hiZ = true});
	OffGraphSync sync;
	sync.expectCount(RgSyncEdgeId::hiZChain, 7);

	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::hiZChain, 7);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());
	CHECK(sync.emitted(RgSyncEdgeId::hiZChain) == 7u);

	// 少一圈（mip 数被改动 / 循环漏发）→ 红且点名 hi_z_chain
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::hiZChain, 6);
	const auto low = messageOf(sync.checkEmission(std::span<const bool>{on}));
	REQUIRE_FALSE(low.empty());
	CHECK(low.find("hi_z_chain") != std::string::npos);

	// 多一条 → 同样红（次数账不是布尔账）
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::hiZChain, 8);
	CHECK_FALSE(sync.checkEmission(std::span<const bool>{on}).has_value());

	// 门关却发 → 红（逐位不变红线：门关必须零命令）
	const auto off = gates({});
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::hiZChain, 7);
	const auto bad = messageOf(sync.checkEmission(std::span<const bool>{off}));
	REQUIRE_FALSE(bad.empty());
	CHECK(bad.find("hi_z_chain") != std::string::npos);
}

TEST_CASE("offgraph_sync: 点光矩链与方向光矩链各自申报、互不覆写") {
	// 两条链可以同帧共存（shadow.mode = evssm 且 point_shadows = evssm/hybrid），各有各的
	// 门位与 expected 数组元素。共用同一条边（或同一个 expected）时，两链都在场会算出
	// 2×(mipLevels−1) 实发 vs (mipLevels−1) 应发 = 假阳性红。
	const auto on = gates({.pointEvssm = true});
	OffGraphSync sync;
	sync.expectCount(RgSyncEdgeId::pointEvssmMomentsChain, 7);  // 构造期申报（8 级链）

	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::pointEvssmMomentsChain, 7);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());

	// 两条链共存：各自 7 次都绿（点光的申报不覆盖方向光的）。
	sync.expectCount(RgSyncEdgeId::evssmMomentsChain, 7);
	const auto both = gates({.evssm = true, .pointEvssm = true});
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::evssmMomentsChain, 7);
	emitTimes(sync, RgSyncEdgeId::pointEvssmMomentsChain, 7);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{both})).empty());

	// 变异：点光链少跑一圈（mip 数被改动）→ 红且点名点光那条边，而不是方向光的。
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::evssmMomentsChain, 7);
	emitTimes(sync, RgSyncEdgeId::pointEvssmMomentsChain, 6);
	const auto bad = messageOf(sync.checkEmission(std::span<const bool>{both}));
	REQUIRE_FALSE(bad.empty());
	CHECK(bad.find("point_evssm_moments_chain") != std::string::npos);
}

TEST_CASE("offgraph_sync: 门位表长度不符即错（新增门而帧末没跟上 = 静默漏对账）") {
	const auto on = gates({.evssm = true});
	OffGraphSync sync;
	// 先造一个"次数全发够"的现场，好让下面两条红只可能来自长度这一件事。
	sync.beginFrame();
	emitTimes(sync, RgSyncEdgeId::evssmMomentsChain);
	CHECK(messageOf(sync.checkEmission(std::span<const bool>{on})).empty());

	// 多一位 = 新增了门而帧末门位表没扩。此时次数**是够的**，所以"删掉长度校验"这个变异
	// 会让下面这条变绿（gateActive[0] 仍读到 true）⟹ 它真的在守东西。
	const auto tooMany = [] {
		std::array<bool, kSyncGateCount + 1> a{};
		a[0] = true;
		return a;
	}();
	const auto bad = messageOf(sync.checkEmission(std::span<const bool>{tooMany}));
	REQUIRE_FALSE(bad.empty());
	// 消息必须点名**长度**，不能和"次数不符"共用一句——否则红了还得猜是哪种错
	CHECK(bad.find("gateActive") != std::string::npos);

	// 少一位同理（长度校验被删时这里会读越界 ⟹ 这条守的是"别静默"）
	const std::array<bool, kSyncGateCount - 1> tooFew{};
	CHECK_FALSE(sync.checkEmission(std::span<const bool>{tooFew}).has_value());
}

}  // namespace Knodax
