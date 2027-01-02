module;
/**
 * training_buffer_barriers —— dev-only 训练图（`upscale.train`）的**外部 buffer 屏障规则**
 * （Stage 5 债-242：自 `render_graph_assembly_buffers.cppm` 迁入训练自持，编入
 * `kdxsub_training` SHARED；文件住 app/subsystems/training）。
 *
 * ## 缝 = 职责边界（训练资源数据流 vs 中性图装配）
 *
 * 图装配层只提供中性注册面（`RgGraphExtensionDesc::externalBufferBarriers`，按注册序合并、
 * 失败原样拒绝）；「训练哪些 buffer 要什么屏障、锚到哪条 pass」全是训练语义，由训练扩展
 * 注册本模块的合并回调。两组规则各自回答一条数据流：
 *  1. 宿主上传缓冲（`training_gt_buffer` / `training_prev_gt_buffer` /
 *     `training_velocity_buffer`）的 hostWrite→computeRead（锚 = 首个 storageRead 读者）；
 *  2. 时间维 warp 转置定点累加缓冲（`training_prev_out_dgrad_accum`）的三跳
 *     （clear 前跨帧 WAR / adjoint 前 clear→原子加 / finalize 前原子写→读）。
 * 顺序固定 GT 上传 → accum 三跳（与迁移前装配层调用序逐位一致）。
 *
 * 门 = `activeFeatures` 含训练特性 id（`kTrainingGraphFeatureId`）或附件不在图里 = 零条；
 * 有附件无锚点 = 结构化拒绝（屏障无处可挂，静默跳过只会留下偶发数据竞争）。
 */

export module training_buffer_barriers;

import kdxfmt;  // fmt::format（拒绝/屏障 reason 文案）

import kdxstd;
import render_graph;  // RgGraphDesc / RgExternalBufferBarrier / RgBufferBarrierPlan / RgRefusal
import render_graph_features;  // RgRefusal / RgRefusalCode
import offgraph_sync;  // syncUsageMasks：掩码唯一来源
import training_graph_vocabulary;  // kTrainingGraphFeatureId（"upscale.train" 单源）
import training_graph_attachments;  // 训练附件/pass 名单源

namespace Knodax {

namespace {

/** @return desc 里第一个以 `storageRead` 读某 buffer 的 pass；没有读者 = nullptr。 */
const RgPassDesc* firstStorageReadPass(const RgGraphDesc& desc, const std::string& bufferName) {
	for (const RgPassDesc& pass : desc.passes)
		for (const RgPassAttachment& in : pass.inputs)
			if (in.attachment == bufferName && in.usage == RgUsage::storageRead)
				return &pass;
	return nullptr;
}

/** 训练特性是否在本次生效特性列表里（唯一门 = 训练特性 id 常量）。 */
bool trainingActive(std::span<const std::string> activeFeatures) {
	return std::ranges::any_of(activeFeatures,
		[](const std::string& id) { return id == kTrainingGraphFeatureId; });
}

/**
 * 阶段 3B-2a/阶段 4 切片 2：训练宿主上传缓冲（GT / prev GT / velocity）的
 * **hostWrite→computeRead** 屏障派生（逻辑/文案自 `render_graph_assembly_buffers.cppm`
 * 原样迁入）。对三枚已进图的缓冲区逐枚锚定首个 storageRead 读者
 * （`training_gt_upload` / `training_prev_gt_upload` / `training_velocity_upload`）。
 */
std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal> planTrainingGtBufferBarrier(
	const RgGraphDesc& desc, std::span<const std::string> activeFeatures) {
	if (!trainingActive(activeFeatures))
		return std::vector<RgExternalBufferBarrier>{};
	const std::array<std::string_view, 3> buffers{kTrainingGtBufferName,
		kTrainingPrevGtBufferName, kTrainingVelocityBufferName};
	const RgSyncMasks hostWrite = syncUsageMasks(RgSyncUsage::hostWrite);
	const RgSyncMasks csRead = syncUsageMasks(RgSyncUsage::computeRead);
	std::vector<RgExternalBufferBarrier> out;
	for (const std::string_view name : buffers) {
		const std::string bufferName{name};
		const bool attached = std::ranges::any_of(desc.attachments,
			[&](const RgAttachmentDesc& a) { return a.name == bufferName; });
		if (!attached)
			continue;
		const RgPassDesc* reader = firstStorageReadPass(desc, bufferName);
		if (reader == nullptr)
			return std::unexpected(RgRefusal{.code = RgRefusalCode::missingRole,
				.feature = std::string{kTrainingGraphFeatureId}, .anchor = bufferName,
				.message = fmt::format("训练上传缓冲 '{}' 已进图，但没有任何 pass 以 storageRead 读它"
					"（hostWrite→shader 读的屏障没有锚点可挂；给对应 upload pass 补读边，或把附件摘掉）",
					bufferName)});
		out.push_back(RgExternalBufferBarrier{
			.beforePass = reader->name,
			.plan = RgBufferBarrierPlan{
				.buffer = bufferName,
				.srcStage = hostWrite.stage,
				.srcAccess = hostWrite.access,
				.dstStage = csRead.stage,
				.dstAccess = csRead.access,
				.reason = fmt::format(
					"training upload hostWrite→compute read: '{}/hostWrite' → 首个 storageRead 读者 '{}'",
					bufferName, reader->name),
			}});
	}
	return out;
}

/**
 * 阶段 4 切片 3a：时间维 warp 转置定点累加缓冲（`training_prev_out_dgrad_accum`）的三段
 * 外部 buffer 屏障派生（逻辑/文案自 `render_graph_assembly_buffers.cppm` 原样迁入）。
 * 该缓冲是 GPU-only 图属 buffer（不进图布局链、图不自动产 barrier），三跳都只有图知道锚点：
 *   · clear 之前：上一帧 finalize 读（computeRead）→ 本帧 clear 写（computeWrite）跨帧 WAR，
 *     源档取 `priorAccessWideCs`（跨帧/跨命令缓冲兜底，先例 = IZB head 跨帧边）；
 *   · adjoint 之前：clear 写（computeWrite）→ adjoint 原子读写（computeReadWrite）；
 *   · finalize 之前：adjoint 原子写（computeWrite）→ finalize 读（computeRead）。
 */
std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal> planTrainingPrevOutAccumBarriers(
	const RgGraphDesc& desc, std::span<const std::string> activeFeatures) {
	if (!trainingActive(activeFeatures))
		return std::vector<RgExternalBufferBarrier>{};
	const std::string bufferName{kTrainingPrevOutDgradAccumName};
	const auto attached = std::ranges::any_of(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == bufferName; });
	if (!attached)
		return std::vector<RgExternalBufferBarrier>{};
	const auto findPass = [&](std::string_view name) -> const RgPassDesc* {
		for (const RgPassDesc& pass : desc.passes)
			if (pass.name == name)
				return &pass;
		return nullptr;
	};
	const RgPassDesc* clear = findPass(kTrainingTemporalPrevOutClearPassName);
	const RgPassDesc* adjoint = findPass(kTrainingTemporalPrevOutAdjointPassName);
	const RgPassDesc* finalize = findPass(kTrainingTemporalPrevOutFinalizePassName);
	const auto hasEdge = [&](const RgPassDesc* pass, bool input, RgUsage usage) {
		if (pass == nullptr) return false;
		const auto& list = input ? pass->inputs : pass->outputs;
		return std::ranges::any_of(list, [&](const RgPassAttachment& a) {
			return a.attachment == bufferName && a.usage == usage;
		});
	};
	const bool edgesOk = hasEdge(clear, false, RgUsage::storageWrite)
		&& hasEdge(adjoint, false, RgUsage::storageWrite)
		&& hasEdge(finalize, true, RgUsage::storageRead);
	if (!edgesOk)
		return std::unexpected(RgRefusal{.code = RgRefusalCode::missingRole,
			.feature = std::string{kTrainingGraphFeatureId}, .anchor = bufferName,
			.message = fmt::format("训练定点累加缓冲 '{}' 已进图，但 clear/adjoint/finalize 三 pass "
				"或它们的 storageWrite/storageRead 边不齐（外部 buffer 屏障没有锚点）",
				bufferName)});
	const RgSyncMasks priorRead = syncUsageMasks(RgSyncUsage::priorAccessWideCs);
	const RgSyncMasks csWrite = syncUsageMasks(RgSyncUsage::computeWrite);
	const RgSyncMasks csRead = syncUsageMasks(RgSyncUsage::computeRead);
	const RgSyncMasks csReadWrite = syncUsageMasks(RgSyncUsage::computeReadWrite);
	return std::vector<RgExternalBufferBarrier>{
		RgExternalBufferBarrier{.beforePass = clear->name,
			.plan = RgBufferBarrierPlan{.buffer = bufferName,
				.srcStage = priorRead.stage, .srcAccess = priorRead.access,
				.dstStage = csWrite.stage, .dstAccess = csWrite.access,
				.reason = fmt::format("训练累加缓冲跨帧 WAR: 上一帧 finalize 读 → '{}' 清零写",
					clear->name)}},
		RgExternalBufferBarrier{.beforePass = adjoint->name,
			.plan = RgBufferBarrierPlan{.buffer = bufferName,
				.srcStage = csWrite.stage, .srcAccess = csWrite.access,
				.dstStage = csReadWrite.stage, .dstAccess = csReadWrite.access,
				.reason = fmt::format("训练累加缓冲 clear→adjoint: '{}' 写 → '{}' 原子加",
					clear->name, adjoint->name)}},
		RgExternalBufferBarrier{.beforePass = finalize->name,
			.plan = RgBufferBarrierPlan{.buffer = bufferName,
				.srcStage = csWrite.stage, .srcAccess = csWrite.access,
				.dstStage = csRead.stage, .dstAccess = csRead.access,
				.reason = fmt::format("训练累加缓冲 adjoint→finalize: '{}' 原子写 → '{}' 读",
					adjoint->name, finalize->name)}}};
}

}  // namespace

/**
 * 训练扩展的外部 buffer 屏障合并回调（顺序 = GT 上传 → accum 三跳；与迁移前装配层
 * 调用序逐位一致）。门关/附件不在图里 = 空；任何一组失败 = 原样返回结构化拒绝。
 * @param desc           终图声明（featureCompile 之后、compileRenderGraph 之前）
 * @param activeFeatures 本次解析的生效特性 id
 * @param context        扩展上下文（本回调不使用；签名由中性注册面固定）
 * @return 外部 buffer 屏障；失败 = 结构化拒绝
 */
export std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal>
trainingExternalBufferBarriers(const RgGraphDesc& desc,
	std::span<const std::string> activeFeatures, const void* /*context*/);

/** 训练外部 buffer 屏障合并实现（顺序 GT → accum）。 */
std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal>
trainingExternalBufferBarriers(const RgGraphDesc& desc,
	std::span<const std::string> activeFeatures, const void* /*context*/) {
	auto barriers = planTrainingGtBufferBarrier(desc, activeFeatures);
	if (!barriers)
		return std::unexpected(std::move(barriers.error()));
	auto accum = planTrainingPrevOutAccumBarriers(desc, activeFeatures);
	if (!accum)
		return std::unexpected(std::move(accum.error()));
	barriers->insert(barriers->end(), accum->begin(), accum->end());
	return barriers;
}

}  // namespace Knodax
