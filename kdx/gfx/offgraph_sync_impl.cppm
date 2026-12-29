module;
#include <vulkan/vulkan.h>  // VkBuffer / VK_WHOLE_SIZE
module offgraph_sync:impl;
import kdxfmt;

import offgraph_sync;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :edges;      // 边表数据面（唯一真相源）；emit / checkEmission 经 syncEdgeDesc 消费
import kdxstd;
import kdxvk;
import vkerror;
import compute_access_log;  // B2-2：RgComputeHazardClass（hazard 对账的入参；import 不传递）

namespace Knodax {

namespace {

/** 统一错误构造：`ErrorCode::RenderGraphInvalid` + message（同 B1a 的 `offgraph_contract`）。 */
Error syncError(std::string message) {
	return Error{ErrorCode::RenderGraphInvalid, std::move(message)};
}

}  // namespace

RgSyncMasks syncUsageMasks(RgSyncUsage usage) {
	using Stage = vk::PipelineStageFlagBits2;
	using Acc = vk::AccessFlagBits2;
	switch (usage) {
	case RgSyncUsage::computeWrite:
		return {Stage::eComputeShader, Acc::eShaderWrite};
	case RgSyncUsage::computeRead:
		return {Stage::eComputeShader, Acc::eShaderRead};
	case RgSyncUsage::computeReadWrite:
		return {Stage::eComputeShader, Acc::eShaderRead | Acc::eShaderWrite};
	case RgSyncUsage::graphicsWrite:
		return {Stage::eAllGraphics, Acc::eShaderWrite};
	case RgSyncUsage::graphicsRead:
		return {Stage::eAllGraphics, Acc::eShaderRead};
	case RgSyncUsage::graphicsReadWrite:
		return {Stage::eAllGraphics, Acc::eShaderRead | Acc::eShaderWrite};
	case RgSyncUsage::transferRead:
		return {Stage::eTransfer, Acc::eTransferRead};
	case RgSyncUsage::transferWrite:
		return {Stage::eTransfer, Acc::eTransferWrite};
	case RgSyncUsage::hostRead:
		return {Stage::eHost, Acc::eHostRead};
	case RgSyncUsage::hostWrite:
		// host 侧**写**：descriptor heap 的条目由 CPU 侧 `writeResourceDescriptorsEXT` 填进 heap
		// （`GpuCull::writeHeapDescriptors`）。本层此前只有 hostRead（dump 读 mapped 内存），
		// host 写侧是 cull 那条 heap 序才需要的第一个原子。
		return {Stage::eHost, Acc::eHostWrite};
	case RgSyncUsage::allCommandsWrite:
		// 宽档：生产者是一条 `vkCmdFillBuffer`（IZB 的 head/mask 每帧清零）。清零是 API 命令、
		// 不是 shader 访问，dst 侧要覆盖"接下来谁都可能先碰它"，所以 stage 给 AllCommands。
		return {Stage::eAllCommands, Acc::eMemoryWrite};
	case RgSyncUsage::priorAccessWideCs:
		// 宽档（跨帧）：head 是**单份跨 frames-in-flight 共享**的 buffer，本帧的 FillBuffer
		// 与上一帧对它的 compute 写 / mask pass frag 读 / dump 拷读之间必须有声明过的执行依赖
		// （债-30 方案 C 暴露）。src 三档全给 = 上一帧最后的访问点取决于 dump 门开没开，
		// 拿不准的一律纳入；代价 = 每帧一条 barrier，换"不靠上一帧恰好排空了"。
		return {Stage::eAllGraphics | Stage::eComputeShader | Stage::eTransfer,
			Acc::eShaderWrite | Acc::eShaderRead | Acc::eTransferRead};
	case RgSyncUsage::priorAccessWideGfx:
		// 同上，但 mask 位图**不经 compute**（frag 写 + 拷出读）⟹ 少 CS 一档。
		// 这两条刻意分开：省掉的那一位正是"这个资源到底被谁碰过"。
		return {Stage::eAllGraphics | Stage::eTransfer,
			Acc::eShaderWrite | Acc::eShaderRead | Acc::eTransferRead};
	case RgSyncUsage::heapReadWide:
		// 宽档（dst 侧）：消费者是 **VK_EXT_descriptor_heap** 的堆对象。它是一个扩展对象、
		// 不是本层能命名句柄的 buffer ⟹ 这条序**表达不成 buffer 档**，只能走无句柄执行序
		// （`RgSyncScope::executionOrder`）。四个 access 各对应 heap 的一种读法：资源堆读 /
		// 采样器堆读 / 把 heap 当拷贝源读 / 着色器经 heap 地址读——少给一位 = 那种读法失去排序。
		return {Stage::eAllGraphics,
			Acc::eResourceHeapReadEXT | Acc::eSamplerHeapReadEXT | Acc::eTransferRead
				| Acc::eShaderRead};
	case RgSyncUsage::priorAccessSceneData:
		// 宽档（跨帧 + 跨命令缓冲）：scene data 是**单份**跨 frames-in-flight 共享的 buffer，
		// 而每帧有**两个写者**（主 CB 的 recordFixedDataPath 与 cull CB 本处）⟹ 本帧 copy 与
		// "上一帧对它的 shader 读 / 另一条 CB 的 TransferWrite"之间必须自建依赖。与
		// `priorAccessWideCs` 的差别在 access 的**方向**：scene data 不被 shader 写、也不被
		// 拷出读，但会被另一条 CB 拷写 ⟹ 少 SW|TR、多 TransferWrite。
		return {Stage::eAllGraphics | Stage::eComputeShader | Stage::eTransfer,
			Acc::eShaderRead | Acc::eTransferWrite};
	case RgSyncUsage::hostAndCopyWrite:
		// 宽档（src 侧，两个生产者）：meshlet 的 dispatch 之前，heap 描述符由 host 侧
		// `writeResourceDescriptorsEXT` 写、scene data 由 `recordFixedDataPath` 的拷贝写，而
		// 它们要挡的消费者是**同一个** dispatch ⟹ 一条序带两个源。为什么上游那两条 barrier 挡不住：
		// 它们的 dstStageMask 只到 `eAllGraphics`，**不含 `eComputeShader`**（原注释逐字记着这件事）。
		// 宽的代价 = host 写与拷贝写互相失去区分；换到的是"少一条命令"，这笔账写在边表行注释里。
		return {Stage::eHost | Stage::eTransfer, Acc::eHostWrite | Acc::eTransferWrite};
	case RgSyncUsage::computeReadWithHeap:
		// 上一条的 dst 半边：同一个 compute dispatch 既经描述符堆拿描述符、又直接读 buffer。
		// 少 `ResourceHeapReadEXT` = 放过描述符的 host 写（读到旧描述符 = 读错地址，比读旧数据坏）；
		// 少 `ShaderRead` = 放过 scene data 的拷贝写（读到未初始化显存）。两位各挡一个源，不可并。
		return {Stage::eComputeShader, Acc::eShaderRead | Acc::eResourceHeapReadEXT};
	case RgSyncUsage::priorAccessGfxCsReadWrite:
		// 宽档（跨帧）：可见标志表是**单份**跨 frames-in-flight 复用，上一帧被 mesh shader 读
		// （binding 21 早退）也被 compute 写，本帧的 compute 写对这两者分别是 WAR 与 WAW
		// ⟹ access 必须**同时**含读与写。与 `priorAccessWideCs` 的区别正是这个方向：那条只挡写与
		// 拷读（head 只有一个写者、且被拷出读），这条要挡的是"上一帧的读"。
		// pipeline barrier 的 first 作用域含同队列更早提交的命令（跨 submission），故一条补齐两帧。
		return {Stage::eAllGraphics | Stage::eComputeShader,
			Acc::eShaderRead | Acc::eShaderWrite};
	// —— 以下 4 条 = TLAS 逐帧 refit（门 `rtgi.dynamic_tlas`）。掩码与 stage 的合法搭配见接口注释。
	case RgSyncUsage::asBuildWrite:
		// AS 构建**写** dst 加速结构 / 写 scratch。access 只给 WRITE：它是"生产者写完"那一侧，
		// 给上 READ 就等于承认同一句里既是源又是汇，那条信息在源侧没有对应访问。
		return {Stage::eAccelerationStructureBuildKHR, Acc::eAccelerationStructureWriteKHR};
	case RgSyncUsage::asBuildReadWrite:
		// scratch 复用：构建器**读**自己上一次留下的中间数据、也**写**它（`accelstructures.adoc`
		// 的 [[acceleration-structure-scratch]] 明确要求 READ|WRITE 两个一起给）。少 WRITE 就是
		// 放过一次 scratch 竞争，而它只在"下一次构建读到上一次的中间数据"时表现为随机坏 AS。
		return {Stage::eAccelerationStructureBuildKHR,
			Acc::eAccelerationStructureReadKHR | Acc::eAccelerationStructureWriteKHR};
	case RgSyncUsage::asBuildInputRead:
		// AS 构建**读输入 buffer**。🔴 这里**不是** AS_READ：规范把输入侧（vertexData / indexData /
		// transformData / aabbs / **instances.data**）单独归一档，用 `SHADER_READ`；AS_READ 那两位
		// 只管"被追的加速结构 + scratch"（`accelstructures.adoc` 三段连排的那三条 must）。
		// 写成 AS_READ 不报错也不响——它挡住的是一类根本不发生的访问，于是 host 写实例数组那条序
		// **静默不存在**。
		return {Stage::eAccelerationStructureBuildKHR, Acc::eShaderRead};
	case RgSyncUsage::computeReadAs:
		// 宽档（dst 侧）：建好的 TLAS 对**调用 ray query 的那个 compute shader**可见。
		// 阶段给 CS 而不是 RAY_TRACING_SHADER 的理由 = `-07946` 要 rayTracingPipeline 特性，
		// 本路线只开 ray query（拍板 ⑤）；CS 这一档合法靠 `-03927` 里"rayQuery 启用时任意
		// *_SHADER_BIT 皆可"那一句。与 `rt_assembly` 的 `emitBuildBarrier` 同一对掩码（那边
		// 启动期一次性构建用它，本原子是同一件事进发射账的那一份）。
		return {Stage::eComputeShader, Acc::eAccelerationStructureReadKHR};
	// —— 以下 2 条 = C2a previous TLAS copy ring。access 逐字来自 `access_mask_2_common.adoc`
	// 的 `-03927/-03928`；stage 选 AllCommands（不是 AS_COPY）的理由逐字写在接口词表的宽档表里。
	case RgSyncUsage::asCopyRead:
		// copy 的 src 是被读的加速结构（本处 = 本帧主 TLAS）。不能拿 `transferRead` 顶替——
		// AS copy 不在 Transfer 阶段，那条 barrier 什么都不挡；也不能写 AS_COPY 阶段位
		// （本机 RADV 没启用 rayTracingMaintenance1，VVL 实测直接点名）。
		return {Stage::eAllCommands, Acc::eAccelerationStructureReadKHR};
	case RgSyncUsage::asCopyWrite:
		// copy 的 dst（previous ring 槽）。与 asCopyRead 只差 access 一位，刻意分两条边：
		// 漏掉写侧会让"copy 完对后续 ray query 可见"这条序静默不存在。
		return {Stage::eAllCommands, Acc::eAccelerationStructureWriteKHR};
	default:
		// 只可能是 `count`（遍历哨兵）。写出来而不是留空：新增原子忘了配掩码时，
		// 这里会静默给出 eTopOfPipe/eNone = 一条**什么都不挡**的 barrier，那种错必须靠
		// 单测「词表逐位」那条红抓住，而不是靠编译器（编译器只会给个 -Wswitch 警告）。
		return {Stage::eTopOfPipe, Acc::eNone};
	}
}

namespace {

/**
 * hazard 表（人工半边；数据面在此，契约与「为什么是对称匹配」见 `offgraph_sync.cppm`）。
 *
 * 内容 = 「8 处产品调用点的 (shader, binding 名 → heap 槽) 与反射方向相交后，共享同一 heap 槽
 * 且至少一方写的跨 dispatch 访问对」的**全集**，一条不多一条不少。不成为 hazard 的（写侧有但
 * compute 读者无 / 两侧都只读 / 写者是图形阶段或拷贝因而反射看不见）刻意**不**登记——登记了
 * 就是给未来的真 hazard 占掉一个"看起来已申报"的位置。
 *
 * 顺序无意义（查表是线性扫 + 无序对比较），但每条都写**为什么这条边覆盖它**：红了要能就地判断
 * 是「漏申报」还是「这条 hazard 本就不该存在」，而不是再去读一遍两个模块的录制代码。
 */
constexpr std::array<RgComputeHazardEdge, 9> kComputeHazardEdges = {
	// EVSSM 矩链第一跳：moments dispatch 把矩写进 mip0（mipSlots[0]，storage image），
	// 第一级 downsample 的 mipSrc 读同一个槽。覆盖边 = evssm_moments_chain：recordFrame 的
	// ③ 循环在**每次** downsample dispatch 之前发它一次，第一条正好夹在 moments 写之后；
	// 应发次数 mipLevels−1 由 EvssmShadow 构造期 expectCount 钉死（少发一条当场红）。
	RgComputeHazardEdge{
		.writerShader = "evssm_moments.comp.slang",
		.writerParam = "moments",
		.readerShader = "evssm_downsample.comp.slang",
		.readerParam = "mipSrc",
		.edge = RgSyncEdgeId::evssmMomentsChain,
	},
	// EVSSM 矩链级间：第 L 级把结果写进 mipSlots[L]（mipDst），第 L+1 级把同一个槽当 mipSrc 读。
	// 还是那条 chain 边——它排在每次 downsample 之前，天然覆盖「上一级写 → 本级读」；该边的
	// dst 是 computeReadWrite（既读又写），正是因为本级对 mipSrc 读、对 mipDst 写，窄一档就漏。
	RgComputeHazardEdge{
		.writerShader = "evssm_downsample.comp.slang",
		.writerParam = "mipDst",
		.readerShader = "evssm_downsample.comp.slang",
		.readerParam = "mipSrc",
		.edge = RgSyncEdgeId::evssmMomentsChain,
	},
	// 点光 EVSSM 矩链第一跳（I2 Phase 3b）：`point_evssm_moments` 把矩写进点光图集 mip0
	//（storage image），第一级 downsample 的 mipSrc 读同一个槽。覆盖边 =
	// point_evssm_moments_chain：`PointEvssmShadow::recordMomentsChain` 在**每次** downsample
	// dispatch 之前发它一次，第一条正好夹在 moments 写之后；应发次数 mipLevels−1 由
	// PointEvssmShadow 构造期 expectCount 钉死（少发一条当场红）。
	// 级间 (mipDst → mipSrc) **不另立一行**：类身份 = (shader, param) 无序对、与槽号无关，
	// 上面那条 evssm_downsample 的申报已覆盖同一类（点光链只是它的另一组实例；再写一行
	// 重复声明会让「表 ⊆ 派生集合」的对账永远对不上）。
	RgComputeHazardEdge{
		.writerShader = "point_evssm_moments.comp.slang",
		.writerParam = "pointEvssmMomentsMip0",
		.readerShader = "evssm_downsample.comp.slang",
		.readerParam = "mipSrc",
		.edge = RgSyncEdgeId::pointEvssmMomentsChain,
	},
	// IZB head：create dispatch 用 InterlockedExchange 压链（写 headSlot），prime dispatch 走链
	// 要先 Load head（读同一个槽）。izb_head_create_to_prime 是 buffer 档、句柄就是 headBuffer，
	// 发射点夹在 ③ create 与 ⑤ prime 两个 dispatch 之间。
	RgComputeHazardEdge{
		.writerShader = "izb_create.comp.slang",
		.writerParam = "head",
		.readerShader = "izb_prime.comp.slang",
		.readerParam = "head",
		.edge = RgSyncEdgeId::izbHeadCreateToPrime,
	},
	// IZB nodes：同一条链的第二条资源（create 按 16B/像素写节点，prime 沿 next 指针读）。
	// 刻意不与 head 那条并成 expected=2：并了以后「漏了 nodes 那条」只会报"少发一次"，
	// 分开两条直接点名是哪个资源（边表里同款取舍见 izb_nodes_create_to_prime 的行注释）。
	RgComputeHazardEdge{
		.writerShader = "izb_create.comp.slang",
		.writerParam = "nodes",
		.readerShader = "izb_prime.comp.slang",
		.readerParam = "nodes",
		.edge = RgSyncEdgeId::izbNodesCreateToPrime,
	},
	// cull 序列：cull dispatch 写 sequences（readWrite：先读 CPU 基值、再覆盖 meshCmd.x），
	// fanout dispatch 读它逐条展开成 streams。cull_seq_fanout_chain 挂自己的子门 cullFanout
	// （只有静态 DGC 流建了才发），发射点 = recordFanoutDispatch 的 dispatch 之前。
	RgComputeHazardEdge{
		.writerShader = "cull.comp.slang",
		.writerParam = "sequences",
		.readerShader = "stream_fanout.comp.slang",
		.readerParam = "sequences",
		.edge = RgSyncEdgeId::cullSeqFanoutChain,
	},
	// VFX：spawn dispatch 写粒子池（RW），simulate dispatch 又读又写同一个池。覆盖边 =
	// vfx_spawn_to_simulate：VfxSimBody::record 在两个 dispatch 之间发它一次。
	RgComputeHazardEdge{
		.writerShader = "vfx_spawn.comp.slang",
		.writerParam = "particles",
		.readerShader = "vfx_simulate.comp.slang",
		.readerParam = "particles",
		.edge = RgSyncEdgeId::vfxSpawnToSimulate,
	},
	// Hi-Z 金字塔第一跳（批 1D）：`hi_z_init` 把主深度写进 mip0（`g_hiZMip0`），第一级
	// downsample 的 `g_mipSrc` 读同一个槽。覆盖边 = hiZChain：`HiZBuilder::recordFrame`
	// 在**每次** downsample dispatch 之前发它一次，第一条正好夹在 init 写之后；应发次数
	// kHiZMipLevels−1 由 HiZBuilder 构造期 expectCount 钉死（少发一条当场红）。
	RgComputeHazardEdge{
		.writerShader = "hi_z_init.comp.slang",
		.writerParam = "g_hiZMip0",
		.readerShader = "hi_z_downsample.comp.slang",
		.readerParam = "g_mipSrc",
		.edge = RgSyncEdgeId::hiZChain,
	},
	// Hi-Z 级间：第 L 级把结果写进 mipSlots[L]（`g_mipDst`），第 L+1 级把同一个槽当
	// `g_mipSrc` 读。还是那条 chain 边（排在每次 downsample 之前）；dst = computeReadWrite
	// 的理由同 evssm_moments_chain（本级读 mipSrc、写 mipDst）。
	RgComputeHazardEdge{
		.writerShader = "hi_z_downsample.comp.slang",
		.writerParam = "g_mipDst",
		.readerShader = "hi_z_downsample.comp.slang",
		.readerParam = "g_mipSrc",
		.edge = RgSyncEdgeId::hiZChain,
	},
};

}  // namespace

std::span<const RgComputeHazardEdge> computeHazardEdges() {
	return kComputeHazardEdges;
}

/**
 * checkComputeHazard 定义（契约见接口注释）。
 *
 * 匹配按**无序对**：`forward` 是「表里 writer 落在 hazard 的 A 侧」，`backward` 是反过来。
 * 两个方向都通过 = 刻意（我们只有方向、没有执行顺序），限制逐字写在接口注释里。
 */
std::expected<RgSyncEdgeId, Error> checkComputeHazard(const RgComputeHazardClass& hazard) {
	for (const auto& e : kComputeHazardEdges) {
		const bool forward = e.writerShader == hazard.shaderA && e.writerParam == hazard.paramA
			&& e.readerShader == hazard.shaderB && e.readerParam == hazard.paramB;
		const bool backward = e.writerShader == hazard.shaderB && e.writerParam == hazard.paramB
			&& e.readerShader == hazard.shaderA && e.readerParam == hazard.paramA;
		if (forward || backward)
			return e.edge;
	}
	// 两侧都点名（shader + param + 槽号）+ 指路表名：这条消息是构造期抛出的，现场只有日志。
	return std::unexpected(syncError(fmt::format(
		"off-graph sync: 未申报的 compute hazard——'{}.{}'（heap 槽 {}）与 '{}.{}'（heap 槽 {}）"
		"共享同一个 descriptor heap 槽且至少一方写，但 hazard 表里没有覆盖它的同步边"
		"（表 = kdx/offgraph_sync_impl.cppm 的 kComputeHazardEdges，现 {} 条）。"
		"RAW/WAR/WAW 三种 hazard 都要 barrier（判据与执行顺序无关）⟹ 要么在表里补一条 "
		"(shader,param)↔RgSyncEdgeId 申报并在归属模块发那条边，要么这条共享本身就是错的",
		hazard.shaderA, hazard.paramA, hazard.slot, hazard.shaderB, hazard.paramB, hazard.slot,
		kComputeHazardEdges.size())));
}

namespace {

/**
 * 附件↔边 表（人工半边；契约与「为什么不查 mask 方向」见 `offgraph_sync.cppm`）。
 *
 * 条目 = 「图里 storageWrite×storageRead 双声明的 buffer 附件」的**全集**（对账判据的
 * 正向半边逐附件查这张表；反向半边逐表行查图）。名字写**字面量**而不是 import 归属模块的
 * 常量：本模块在 kdxgfx，归属模块在 kdxscene，逆向 import 立刻被 `rules_layers.py` 点名
 * ——名字的一致性由单测钉死（`tests/test_attachment_sync.cppm` 断言表行 ==
 * `kMeshletVisibleFlagsAttachment`，两侧任何一侧改名都红）。
 *
 * ⚠ 图属 image（EVSSM 矩图/深度图集）**不在这张表里**：本表只记 buffer 档的共享；
 * image 的写→读共享由图的布局链/barrier 直接物化（表只收 kind=buffer 的附件）。
 */
constexpr std::array<RgAttachmentSyncEdge, 6> kAttachmentSyncEdges = {
	// meshlet 可见标志表：compute 写（帧首 prologue，图侧以 pass 0 为生产者锚点）→
	// mesh shader 读（binding 21 早退，图侧以首个 drawSource=opaque 的 drawMesh pass 为
	// 消费者锚点）。覆盖边 = meshlet_visible_write_to_mesh；跨帧写前依赖是另一条边
	// （meshlet_visible_prior_to_write），它挡的是**上一帧**的访问，不在图的本帧视野里。
	RgAttachmentSyncEdge{
		.attachment = "meshletVisibleFlags",
		.edge = RgSyncEdgeId::meshletVisibleWriteToMesh,
	},
	// 下一批收口第 2 刀：IZB 纳图后它的三枚 buffer 在图内有写×读共享
	// （create 写 head/nodes → mask 读；mask 写 mask → light 读），真实同步仍由
	// IzbShadow 在 mask pass 的开合处发（beginMaskPass/endMaskPass 的 OffGraphSync 边）。
	// 图对 buffer 只做逻辑排序与校验，不发 barrier（plan-only 红线）。
	RgAttachmentSyncEdge{
		.attachment = "izb_head",
		.edge = RgSyncEdgeId::izbHeadToMaskPass,
	},
	RgAttachmentSyncEdge{
		.attachment = "izb_nodes",
		.edge = RgSyncEdgeId::izbNodesToMaskPass,
	},
	RgAttachmentSyncEdge{
		.attachment = "izb_mask",
		.edge = RgSyncEdgeId::izbMaskToLight,
	},
	// VFX：粒子池在 `vfx_sim`（storageWrite）与 `vfx_draw`（storageRead）之间共享；覆盖边 =
	// vfx_particles_to_draw（sim 末尾发）。表行是字面量（kdxgfx 不 import kdxscene 的常量），
	// 与 kVfxParticlesBufferName 的一致性由 tests/test_attachment_sync.cppm 钉死。
	RgAttachmentSyncEdge{
		.attachment = "vfx_particles",
		.edge = RgSyncEdgeId::vfxParticlesToDraw,
	},
	// 光栅直接光 Tiled 剔除（批 1B-1）：`di_tile_cull`（storageWrite）→ `light` / `transparent`
	// （storageRead）共享 `di_tile_lights`；覆盖边 = di_tile_cull_to_readers（批 1B-2 节点体发）。
	RgAttachmentSyncEdge{
		.attachment = "di_tile_lights",
		.edge = RgSyncEdgeId::diTileCullToReaders,
	},
};

}  // namespace

std::span<const RgAttachmentSyncEdge> attachmentSyncEdges() {
	return kAttachmentSyncEdges;
}

std::expected<RgSyncEdgeId, Error> checkAttachmentSyncEdge(std::string_view name) {
	for (const auto& e : kAttachmentSyncEdges)
		if (e.attachment == name)
			return e.edge;
	// 消息点名附件 + 表名（这条错在启动期/声明期抛出，现场只有日志；口径同 hazard 侧）。
	// 措辞按「会被对账判据核带 pass 名包装后转发」设计：本句是核心，包装句只补归因。
	return std::unexpected(syncError(fmt::format(
		"附件↔边 表里没有覆盖图附件 '{}' 的同步边（表 = kdx/offgraph_sync_impl.cppm 的 "
		"kAttachmentSyncEdges，现 {} 条）。buffer 档对图是 plan-only（零 barrier 产物）⟹ 真实"
		"同步只在这张表里记账：要么补一条 (附件名)→RgSyncEdgeId 申报并在归属模块发那条边，"
		"要么这份共享本身是错的",
		name, kAttachmentSyncEdges.size())));
}

void OffGraphSync::beginFrame() {
	counts.fill(0);
}

void OffGraphSync::expectCount(RgSyncEdgeId edge, uint32_t expected_) {
	expected[syncEdgeIndex(edge)] = expected_;
}

void OffGraphSync::emit(vk::raii::CommandBuffer& cmd, RgSyncEdgeId edge) {
	const auto& desc = syncEdgeDesc(edge);
	const auto src = syncUsageMasks(desc.src);
	const auto dst = syncUsageMasks(desc.dst);
	vk::MemoryBarrier2 barrier{};
	barrier.srcStageMask = src.stage;
	barrier.srcAccessMask = src.access;
	barrier.dstStageMask = dst.stage;
	barrier.dstAccessMask = dst.access;
	vk::DependencyInfo dep{};
	dep.setMemoryBarriers(barrier);
	cmd.pipelineBarrier2(dep);
	recordEmission(edge);  // 记账与发射同一行距离 = 「申报了却没发」写不出来
}

void OffGraphSync::emit(vk::raii::CommandBuffer& cmd, RgSyncEdgeId edge, vk::Buffer buffer) {
	const auto& desc = syncEdgeDesc(edge);
	const auto src = syncUsageMasks(desc.src);
	const auto dst = syncUsageMasks(desc.dst);
	vk::BufferMemoryBarrier2 barrier{};
	barrier.srcStageMask = src.stage;
	barrier.srcAccessMask = src.access;
	barrier.dstStageMask = dst.stage;
	barrier.dstAccessMask = dst.access;
	barrier.buffer = buffer;
	barrier.size = VK_WHOLE_SIZE;  // 整块（口径出处见接口注释）
	vk::DependencyInfo dep{};
	dep.setBufferMemoryBarriers(barrier);
	cmd.pipelineBarrier2(dep);
	recordEmission(edge);  // 同上：buffer 档同样不可分割
}

std::expected<void, Error> OffGraphSync::checkEmission(std::span<const bool> gateActive) const {
	if (gateActive.size() != kSyncGateCount)
		return std::unexpected(syncError(fmt::format(
			"off-graph sync: 对账的 gateActive 长度 {} ≠ 门数 {}（新增门必须同步帧末门位表）",
			gateActive.size(), kSyncGateCount)));
	for (uint32_t i = 0; i < kEdgeCount; ++i) {
		const auto& desc = syncEdgeDesc(static_cast<RgSyncEdgeId>(i));
		const bool active = gateActive[static_cast<size_t>(static_cast<uint8_t>(desc.gate))];
		const uint32_t got = counts[i];
		const uint32_t want = expected[i];
		if (active && got != want)
			return std::unexpected(syncError(fmt::format(
				"off-graph sync: 边 '{}' 门开着却发了 {} 次，应发 {} 次"
				"（少发 = 漏同步 = 未定义行为；多发 = 白付同步成本；两种都要当场红）",
				desc.name, got, want)));
		if (!active && got != 0)
			return std::unexpected(syncError(fmt::format(
				"off-graph sync: 边 '{}' 门关着却发了 {} 次 = 破逐位不变红线（门关必须零命令）",
				desc.name, got)));
	}
	return {};
}

}  // namespace Knodax
