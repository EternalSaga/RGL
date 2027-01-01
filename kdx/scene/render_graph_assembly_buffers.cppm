module;
/**
 * render_graph_assembly:buffers —— 装配层的**图外 buffer 屏障派生**分区（实现分区）。
 *
 * ## 为什么是一条独立缝（判据 = 输入输出类型 + 生命周期阶段，不是文件余量）
 *
 * 本分区只回答一件事：「图外的 buffer 生产者（DI 灯 copy / 上采样参数 host 写）→ 图内
 * 第一个 `storageRead` 读者」的 `RgBufferBarrierPlan` 怎么派生（读 `RgGraphDesc` + 生效特性，
 * 吐结构化拒绝或外部 buffer 屏障；不碰设备/命令/图布局链）。它与 `:impl` 的装配主流程
 * （落图次序、变体 state、账本汇总、调用 compileRenderGraph）失效形态不同轴：本分区错 =
 * 屏障锚点/掩码错（漏同步或挂错 pass），`:impl` 错 = 图组装的编排/拒绝面错。
 * 触发 = 阶段 3B-1 加可训练参数缓冲屏障后 `:impl` 去注释代码行 520 > 500 红线，按职责
 * 拆出（纯搬移 + 新增同族一条派生），不压行数。
 */
module render_graph_assembly:buffers;
import kdxfmt;

import render_graph_assembly;  // 主接口导出声明（本分区提供定义）
import kdxstd;
import render_graph;            // RgGraphDesc / RgExternalBufferBarrier / RgBufferBarrierPlan / 契约名
import render_graph_features;  // RgRefusal / RgRefusalCode
import offgraph_sync;          // syncUsageMasks：掩码唯一来源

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

}  // namespace

/**
 * DI 灯 buffer 的 **copy→shader read** 屏障派生（P3b-BUF 第一刀；纯函数，不发命令、不碰设备）。
 *
 * 这条边的生产者 = 帧首 `Resources::recordDiLightCopy` 的 `vkCmdCopyBuffer`（图外、pass 循环
 * 之前），消费者 = 图内第一个 `storageRead` 读 `di_light_buffer` 的 pass。锚点只有图知道
 *（pass 是特性装饰器插的），所以发射权从模块切给图/执行器。
 *
 * 🔴 **pre barrier 不搬**：上一帧 DI 读者 → 本帧 copy 的那条跨越帧边界，图看不到上一帧的
 * 读者，仍由模块在 copy 前发。本函数只负责 copy 之后的写→读。
 *
 * 掩码**不在这里重抄**：直接取 `OffGraphSync::syncUsageMasks` 的 `transferWrite` 与
 * `graphicsRead` / `computeRead` 两档（与模块被切走前那条 post barrier 逐位相同；本模块在
 * kdxscene，向下 import kdxgfx 合法）。
 *
 * 门关（`di.restir` 不生效）= 零条；灯 buffer 附件不在图里 = 零条（自定义图没这条边）。
 * 附件在而没有任何 `storageRead` 读者 = 拒绝：灯表拷进去却没人读，屏障无处可挂，
 * 静默跳过只会留下一个偶发数据竞争。
 *
 * @param desc 终图声明（featureCompile 之后、compileRenderGraph 之前）
 * @param activeFeatures 本次解析的生效特性 id
 * @return 交给 compileRenderGraph 的外部 buffer 屏障（门关 = 空）；失败 = 结构化拒绝
 */
std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal> planDiLightBufferBarrier(
	const RgGraphDesc& desc, std::span<const std::string> activeFeatures) {
	const bool diActive = std::ranges::any_of(activeFeatures,
		[](const std::string& id) { return id == "di.restir"; });
	if (!diActive)
		return std::vector<RgExternalBufferBarrier>{};
	const std::string bufferName{kDiLightBufferResourceName};
	const bool attached = std::ranges::any_of(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == bufferName; });
	if (!attached)
		return std::vector<RgExternalBufferBarrier>{};
	const RgPassDesc* reader = firstStorageReadPass(desc, bufferName);
	if (reader == nullptr)
		return std::unexpected(RgRefusal{.code = RgRefusalCode::missingRole,
			.feature = "di.restir", .anchor = bufferName,
			.message = fmt::format("DI 灯 buffer '{}' 已进图，但没有任何 pass 以 storageRead 读它"
				"（copy→shader read 的屏障没有锚点可挂；给 DI pass 补读边，或把附件摘掉）",
				bufferName)});
	const RgSyncMasks copyWrite = syncUsageMasks(RgSyncUsage::transferWrite);
	const RgSyncMasks gfxRead = syncUsageMasks(RgSyncUsage::graphicsRead);
	const RgSyncMasks csRead = syncUsageMasks(RgSyncUsage::computeRead);
	return std::vector<RgExternalBufferBarrier>{RgExternalBufferBarrier{
		.beforePass = reader->name,
		.plan = RgBufferBarrierPlan{
			.buffer = bufferName,
			.srcStage = copyWrite.stage,
			.srcAccess = copyWrite.access,
			.dstStage = gfxRead.stage | csRead.stage,
			.dstAccess = gfxRead.access | csRead.access,
			.reason = fmt::format(
				"DI lights copy→shader read: '{}/transferWrite' → 首个 storageRead 读者 '{}'",
				bufferName, reader->name),
		}}};
}

/**
 * 阶段 3B-1：自家上采样可训练参数缓冲的 **hostWrite→computeRead** 屏障派生（纯函数，不发
 * 命令、不碰设备）。
 *
 * 参数缓冲（`upscale_param_buffer`，resident buffer）由 owner 运行时在帧边界 host 写入
 *（交付/配置 `fsr.tunables` 活值同值更新），消费者 = 图内 3 个 compute pass 的
 * `storageRead`（prepare_reactivity / accumulate_sharpen / rcas）。这条边的生产者是图外
 * host 写、消费者是图内首个 storageRead 读者 ⟹ 图产 `RgBufferBarrierPlan`（复用现有
 * 外部 buffer 屏障注入路径），节点体不私下发训练/参数 buffer 屏障。
 *
 * 门关（`aa.fsr` 未生效）= 零条；附件不在图里（自定义图/旧档）= 零条；附件在图里却没有
 * 任何 storageRead 读者 = 结构化拒绝（屏障没有锚点，静默跳过会留数据竞争）。
 * @param desc           终图声明（compileFeatures 之后、compileRenderGraph 之前）
 * @param activeFeatures 本次解析的生效特性 id
 * @return 交给 compileRenderGraph 的外部 buffer 屏障（门关 = 空）；失败 = 结构化拒绝
 */
std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal>
planUpscaleParamBufferBarrier(const RgGraphDesc& desc,
	std::span<const std::string> activeFeatures) {
	const bool active = std::ranges::any_of(activeFeatures,
		[](const std::string& id) { return id == "aa.fsr"; });
	if (!active)
		return std::vector<RgExternalBufferBarrier>{};
	const std::string bufferName{kUpscaleParamBufferName};
	const bool attached = std::ranges::any_of(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == bufferName; });
	if (!attached)
		return std::vector<RgExternalBufferBarrier>{};
	const RgPassDesc* reader = firstStorageReadPass(desc, bufferName);
	if (reader == nullptr)
		return std::unexpected(RgRefusal{.code = RgRefusalCode::missingRole,
			.feature = "aa.fsr", .anchor = bufferName,
			.message = fmt::format("上采样参数缓冲 '{}' 已进图，但没有任何 pass 以 storageRead "
				"读它（hostWrite→shader 读的屏障没有锚点可挂；给 3 个消费 pass 补读边，或把附件"
				"摘掉）", bufferName)});
	const RgSyncMasks hostWrite = syncUsageMasks(RgSyncUsage::hostWrite);
	const RgSyncMasks csRead = syncUsageMasks(RgSyncUsage::computeRead);
	return std::vector<RgExternalBufferBarrier>{RgExternalBufferBarrier{
		.beforePass = reader->name,
		.plan = RgBufferBarrierPlan{
			.buffer = bufferName,
			.srcStage = hostWrite.stage,
			.srcAccess = hostWrite.access,
			.dstStage = csRead.stage,
			.dstAccess = csRead.access,
			.reason = fmt::format(
				"upscale params hostWrite→compute read: '{}/hostWrite' → 首个 storageRead 读者 '{}'",
				bufferName, reader->name),
		}}};
}

/**
 * 阶段 3B-2a/阶段 4 切片 2：训练宿主上传缓冲（GT / prev GT / velocity）的
 * **hostWrite→computeRead** 屏障派生。
 * 与参数缓冲同一条外部 buffer 屏障注入路径（复用 `RgBufferBarrierPlan`）；对三枚已进图的
 * 缓冲区逐枚锚定首个 storageRead 读者（`training_gt_upload` / `training_prev_gt_upload` /
 * `training_velocity_upload`）。门关（`upscale.train` 未生效）或附件不在图里 = 零条
 * （l2 形态只有 GT 一枚 ⟹ 逐位不变）；附件在而无 storageRead 读者 = 拒绝（屏障无锚点）。
 */
std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal> planTrainingGtBufferBarrier(
	const RgGraphDesc& desc, std::span<const std::string> activeFeatures) {
	const bool active = std::ranges::any_of(activeFeatures,
		[](const std::string& id) { return id == "upscale.train"; });
	if (!active)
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
				.feature = "upscale.train", .anchor = bufferName,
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
 * 阶段 4 切片 3a：时间维 warp 转置定点累加缓冲（`training_prev_out_dgrad_accum`）的三段外部
 * buffer 屏障派生（纯函数，不发命令、不碰设备）。
 *
 * 该缓冲是 GPU-only 图属 buffer（不进图布局链、图不自动产 barrier），三跳都只有图知道锚点：
 *   · clear 之前：上一帧 finalize 读（computeRead）→ 本帧 clear 写（computeWrite）跨帧 WAR，
 *     源档取 `priorAccessWideCs`（跨帧/跨命令缓冲兜底，先例 = IZB head 跨帧边）；
 *   · adjoint 之前：clear 写（computeWrite）→ adjoint 原子读写（computeReadWrite）；
 *   · finalize 之前：adjoint 原子写（computeWrite）→ finalize 读（computeRead）。
 * 门关（`upscale.train` 未生效）或附件不在图里（l2 形态）= 零条；附件在而三 pass/边不齐 =
 * 结构化拒绝（屏障无锚点，静默跳过会留数据竞争）。
 */
std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal> planTrainingPrevOutAccumBarriers(
	const RgGraphDesc& desc, std::span<const std::string> activeFeatures) {
	const bool active = std::ranges::any_of(activeFeatures,
		[](const std::string& id) { return id == "upscale.train"; });
	if (!active)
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
			.feature = "upscale.train", .anchor = bufferName,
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

}  // namespace Knodax
