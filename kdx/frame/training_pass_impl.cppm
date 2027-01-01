module;
module training_pass:impl;

/**
 * training_pass:impl —— 阶段 3B-2a/3B-2b-1/3B-2b-2b/阶段 4 切片 2 dev-only 训练图特性
 * （`upscale.train`）的**逐帧节点体录制与登记面**（kdxframe；只在训练子系统声明且训练模式
 * 激活时由 `registerFsrBody` 调用）。
 *
 * ## 缝 = 生命周期阶段（已拆出 `:runtime`）
 *
 * 构造期装配（GT/prev GT/velocity 校验 + buffer + 槽 + 14/19 图附件 ensure + 采样器 +
 * shader object 烘焙）住 `training_pass_runtime.cppm`（`training_pass:runtime` 接口分区）与
 * `training_pass_shaders.cppm`（`training_pass:shaders` 接口分区），主接口不 re-export ⟹
 * 公开面零增长；切片 3a 的三枚时间维 warp 转置 pass 节点体独立住
 * `training_pass_prev_out.cppm`（`training_pass:prev_out`，旁路数据流，主动拆到有余量）；
 * 本分区留逐帧录制（12 条 `ComputePassBody`：l2 9 条 + l2_temporal 追加 prev GT/velocity 上传
 * 与 temporal dloss 3 条；+ 帧末 commit blit 无 body）与 `registerTrainingBodies` 的图事实
 * 判据/形态对账/登记。拆出触发 = 3B-2b-2b 加 pass7 adjoint 后原单文件 494→越过 500
 * 代码行护栏。
 *
 * ## 门关 = 零构造
 *
 * 终图里没有训练 pass 时本模块首行返回，不分配 buffer/槽、不 ensure RT、不建 shader
 * object（交付 `aa=fsr` 图零影响）。
 *
 * ## 布局/同步纪律
 *
 *  · 图属附件的布局转换与 buffer barrier 全由图的 barrier 计划发；host 写 `training_gt_buffer`
 *    → `training_gt_upload` 读的 hostWrite→computeRead 屏障由图计划派生（`planTrainingGtBufferBarrier`），
 *    节点体不私下发训练 buffer 屏障；
 *  · 无 clear 动作：`training_loss` / `training_rcas_adjoint` / `training_accum_adjoint` /
 *    `training_accum_lr_adjoint` / `training_instability_adjoint` /
 *    `training_reactivity_adjoint` 每帧全量覆写各自被归约的块槽位与像素，
 *    `training_loss_reduce` / `training_dparams_reduce` 每帧全量覆写标量槽位
 *    （无 float 原子、无残留）。
 *  · 相位/常量共享：`training_rcas_adjoint` / `training_accum_adjoint` /
 *    `training_accum_lr_adjoint` / `training_instability_adjoint` /
 *    `training_reactivity_adjoint` 读同一份 `UpscaleFrameParityState`
 *    （写者 = 前向 `buildFrameIfNeeded`；不重推 frameId）。
 */

import training_pass;  // 分区实现单元必须显式 import 主接口
import :runtime;       // TrainingRuntime（构造期装配面）
import :shaders;       // buildTrainingShaders（shader object 烘焙分区）
import :prev_out;      // registerTrainingPrevOutBodies（切片 3a 时间维 warp 转置三 pass）
import VmaRaii;        // VmaBuffer（优化器梯度源失效转发）
import kdxstd;
import kdxvk;
import kdxglm;                 // TrainingAccumAdjointPush 的 glm::ivec2/vec2 字段
import vk_device;             // DeviceContext
import vk_resources;          // Resources
import render_target_cache;   // RenderTargetCache
import render_graph;          // kTraining*PassName / kUpscale*State / graphFsrInputs
import compute_registry;      // ComputePassBody
import compute_push_types_generated;  // Training*Push（含 TrainingAccumAdjointPush）
import runtime_config;        // TrainingConfig
import upscale_types;         // UpscaleFrameParityState（相位 + 常量快照）

namespace Knodax {

namespace {

/** 装配失败统一出口（消息前缀点名本模块）。 */
[[noreturn]] void refuseTraining(std::string message) {
	throw std::runtime_error("training_pass: " + std::move(message));
}

/** 图里落地的训练基础 loss/反向段 pass 数量（0..9；用于「全会聚/缺一即拒」判据）。 */
[[nodiscard]] uint32_t countTrainingPasses(const CompiledRenderGraph& graph) {
	const auto has = [&](std::string_view name) {
		return graphHasPassState(graph.passes, RgPassKind::compute, name) ? 1u : 0u;
	};
	return has(kTrainingGtUploadPassName) + has(kTrainingLossPassName)
		+ has(kTrainingLossReducePassName) + has(kTrainingRcasAdjointPassName)
		+ has(kTrainingAccumAdjointPassName) + has(kTrainingAccumLrAdjointPassName)
		+ has(kTrainingInstabilityAdjointPassName) + has(kTrainingReactivityAdjointPassName)
		+ has(kTrainingDparamsReducePassName);
}

/** 梯度映射失效转发（`VmaBuffer::invalidate`；上下文 = 训练运行时的 dparams VmaBuffer*）。 */
bool invalidateDparamsTrampoline(void* context) {
	return static_cast<VmaBuffer*>(context)->invalidate();
}

/** 阶段 3B-2b-4：训练运行时把 `training_dparams` 映射源挂到 host 优化器共享上下文。 */
void attachOptimizerGradientSource(TrainingRuntime& rt,
	const std::shared_ptr<UpscaleOptimizerState>& optimizer) {
	if (!optimizer)
		return;
	const auto bytesOpt = bufferAttachmentBytes(kTrainingDparamsBufferName);
	if (!bytesOpt || *bytesOpt == 0)
		refuseTraining("优化器挂接 training_dparams 时字节数未登记");
	optimizer->dparamsMapped = rt.dparamsBuffer.getMappedData();
	optimizer->dparamsBytes = *bytesOpt;
	optimizer->invalidateDparams = &invalidateDparamsTrampoline;
	optimizer->invalidateContext = &rt.dparamsBuffer;
}

/** 领取并写入训练 pass7 adjoint 的线性 clamp sampler（= 前向 `s_LinearClamp`）。 */
void setupTrainingLinearClampSampler(TrainingRuntime& rt) {
	auto slot = rt.resources->claimSamplerSlot("sampler.trainingAccumClamp");
	if (!slot)
		refuseTraining("训练线性 clamp sampler 槽分配失败: " + slot.error().describe());
	rt.linearClampSamplerSlot = *slot;
	auto& samplerHeap = rt.resources->getSamplerHeap();
	auto slotAddr = samplerHeap.getSlotCpuAddress(rt.linearClampSamplerSlot);
	if (!slotAddr)
		refuseTraining("训练线性 clamp sampler 槽地址失败: " + slotAddr.error().describe());
	vk::SamplerCreateInfo info{};
	info.magFilter = vk::Filter::eLinear;
	info.minFilter = vk::Filter::eLinear;
	info.mipmapMode = vk::SamplerMipmapMode::eLinear;
	info.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	info.anisotropyEnable = false;
	info.compareEnable = false;
	info.minLod = 0.0f;
	info.maxLod = 1000.0f;
	info.unnormalizedCoordinates = false;
	info.borderColor = vk::BorderColor::eIntTransparentBlack;
	rt.linearClampSamplerInfo = info;
	rt.samplerDescriptorSize = static_cast<uint32_t>(samplerHeap.getDescriptorSize());
	rt.device->getDevice().writeSamplerDescriptorsEXT(rt.linearClampSamplerInfo,
		vk::HostAddressRangeEXT{*slotAddr, samplerHeap.getDescriptorSize()});
}

/** 阶段 4 切片 2/3a：图里的时域段 pass 数量（0..7：2 上传 + temporal_dloss + 转置三 pass +
 *  prev-out commit）。 */
[[nodiscard]] uint32_t countTemporalTrainingPasses(const CompiledRenderGraph& graph) {
	const auto hasCompute = [&](std::string_view name) {
		return graphHasPassState(graph.passes, RgPassKind::compute, name) ? 1u : 0u;
	};
	// blit pass 没有 state（pass.state 为空），按 pass.name 查（water_commit 同款约定）。
	const auto hasCommit = [&](std::string_view name) {
		return std::ranges::any_of(graph.passes, [&](const RgPassPlan& p) {
			return p.kind == RgPassKind::blit && p.name == name;
		}) ? 1u : 0u;
	};
	return hasCompute(kTrainingPrevGtUploadPassName) + hasCompute(kTrainingVelocityUploadPassName)
		+ hasCompute(kTrainingTemporalDlossPassName)
		+ hasCompute(kTrainingTemporalPrevOutClearPassName)
		+ hasCompute(kTrainingTemporalPrevOutAdjointPassName)
		+ hasCompute(kTrainingTemporalPrevOutFinalizePassName)
		+ hasCommit(kTrainingPrevOutCommitPassName);
}

/** 校验训练图 pass 计数与 `config->loss` 形态一致（不完整/不符 = refuse）。@return 是否时域图形态 */
[[nodiscard]] bool requireTrainingGraphShape(const CompiledRenderGraph& graph,
	const TrainingConfig& config) {
	if (countTrainingPasses(graph) != 9u)
		refuseTraining("训练图 loss/反向段不完整（training_gt_upload / training_loss / "
			"training_loss_reduce / training_rcas_adjoint / training_accum_adjoint / "
			"training_accum_lr_adjoint / training_instability_adjoint / "
			"training_reactivity_adjoint / training_dparams_reduce 必须同时落图）");
	const uint32_t temporalCount = countTemporalTrainingPasses(graph);
	if (temporalCount != 0u && temporalCount != 7u)
		refuseTraining("训练图时域段不完整（training_prev_gt_upload / training_velocity_upload / "
			"training_temporal_dloss / training_temporal_prev_out_clear / "
			"training_temporal_prev_out_adjoint / training_temporal_prev_out_finalize / "
			"training_prev_out_commit 必须同批落图）");
	const bool temporalGraph = temporalCount == 7u;
	const bool temporalLoss = config.loss == "l2_temporal";
	if (temporalLoss != temporalGraph)
		refuseTraining(std::string{"训练图形态与 TrainingConfig.loss 不一致（loss="}
			+ config.loss + (temporalGraph ? "，但图是 l2_temporal 形态" : "，但图是 l2 形态")
			+ "；检查 builtinIntent 的 upscale.train loss 参数/图装配）");
	if (temporalLoss && config.frameIndex == 0u)
		refuseTraining("loss='l2_temporal' 需要上一帧 GT（frame_index 必须 >= 1），当前 frame_index=0");
	return temporalGraph;
}

/** pass7 adjoint 的链头色输入从图事实单源解析（不硬编码 ao_applied）；缺 = 结构化拒绝。 */
[[nodiscard]] std::string resolveTrainingColorName(const CompiledRenderGraph& graph,
	const std::shared_ptr<UpscaleFrameParityState>& frameParity) {
	if (!frameParity)
		refuseTraining("training_accum_adjoint 落图但缺共享帧相位/常量状态");
	const RgFsrInputs inputs = graphFsrInputs(graph.attachments);
	if (!inputs.color)
		refuseTraining("training_accum_adjoint 落图但图事实缺链头色输入（graphFsrInputs.color 空）");
	return graph.attachments[static_cast<size_t>(inputs.color->slot)].name;
}

}  // namespace

/** 9 条训练段节点体共用一个类，按 stage 选 shader / push / dispatch。 */
class TrainingPassBody final : public ComputePassBody {
public:
	/** 训练段节点体的角色（决定 shader / push / dispatch 归属）。 */
	enum class Stage : uint8_t {
		upload = 0,
		loss,
		reduce,
		rcasAdjoint,
		accumAdjoint,
		accumLrAdjoint,
		instabilityAdjoint,
		reactivityAdjoint,
		dparamsReduce,
		prevGtUpload,
		velocityUpload,
		temporalDloss
	};

	/**
	 * 构造一条训练段节点体。
	 * @param runtime 9 条节点体共享的运行时
	 * @param stage 本节点体负责哪一步
	 */
	TrainingPassBody(std::shared_ptr<TrainingRuntime> runtime, Stage stage)
		: runtime(std::move(runtime)), stage(stage) {}

	/** reduce/dparamsReduce 是 bodyOwned（1×1 固定顺序归约）；其余由执行器按 sizeFrom 算组数。 */
	bool ownsDispatch() const override {
		return stage == Stage::reduce || stage == Stage::dparamsReduce;
	}

	/**
	 * 录一次 dispatch（布局/buffer 屏障已由图 pass 计划发出）。
	 * @param cmd 本帧命令缓冲
	 * @param pass 编译 pass 计划（本节点体不读）
	 * @param groups 执行器算好的组数（reduce 为 bodyOwned 占位，本节点体发 1×1×1）
	 * @param sizeExtent upload/loss/adjoint 的 sizeFrom 附件 extent（输出分辨率）
	 * @param renderExtent 本帧渲染网格（本节点体不读）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D /*renderExtent*/) override {
		switch (stage) {
			case Stage::upload: recordUpload(cmd, groups, sizeExtent); break;
			case Stage::loss: recordLoss(cmd, groups, sizeExtent); break;
			case Stage::reduce: recordLossReduce(cmd); break;
			case Stage::rcasAdjoint: recordRcasAdjoint(cmd, groups, sizeExtent); break;
			case Stage::accumAdjoint: recordAccumAdjoint(cmd, groups, sizeExtent); break;
			case Stage::accumLrAdjoint: recordAccumLrAdjoint(cmd, groups, sizeExtent); break;
			case Stage::instabilityAdjoint:
				recordInstabilityAdjoint(cmd, groups, sizeExtent);
				break;
			case Stage::reactivityAdjoint:
				recordReactivityAdjoint(cmd, groups, sizeExtent);
				break;
			case Stage::dparamsReduce: recordDparamsReduce(cmd); break;
			case Stage::prevGtUpload: recordPrevGtUpload(cmd, groups, sizeExtent); break;
			case Stage::velocityUpload: recordVelocityUpload(cmd, groups, sizeExtent); break;
			case Stage::temporalDloss: recordTemporalDloss(cmd, groups, sizeExtent); break;
		}
	}

private:
	/** 绑一份 shader object + 推一份 push + 发 dispatch（各 stage 共用的三步）。 */
	template <typename Push>
	static void bindPushDispatch(vk::raii::CommandBuffer& cmd,
		const vk::raii::ShaderEXT& shader, const Push& push, uint32_t gx, uint32_t gy,
		uint32_t gz) {
		const std::array<vk::ShaderStageFlagBits, 1> stages = {
			vk::ShaderStageFlagBits::eCompute};
		const std::array<vk::ShaderEXT, 1> handles = {shader};
		cmd.bindShadersEXT(stages, handles);
		cmd.pushDataEXT(
			vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch(gx, gy, gz);
	}

	/** 录 training_gt_upload（GT buffer→GT 图，8×8）。 */
	void recordUpload(vk::raii::CommandBuffer& cmd, const std::array<uint32_t, 3>& groups,
		vk::Extent2D sizeExtent) {
		const TrainingGtUploadPush push{.width = sizeExtent.width, .height = sizeExtent.height};
		bindPushDispatch(cmd, *runtime->uploadShader, push, groups[0], groups[1], groups[2]);
	}

	/** 本帧时域项是否激活（仅 l2_temporal 且非首帧：首帧 prev-out history 无有效前帧）。 */
	[[nodiscard]] uint32_t temporalActive() const {
		if (!runtime->temporalLoss)
			return 0u;
		if (!runtime->frameParity)
			refuseTraining("l2_temporal 训练 pass 缺共享帧相位/首帧标志（UpscaleFrameParityState 为空）");
		return runtime->frameParity->isFirstFrame ? 0u : 1u;
	}

	/** 录 training_loss（l2：dL/dout + 块和；l2_temporal：空间块和 + 时域块和 + temporal_diff）。 */
	void recordLoss(vk::raii::CommandBuffer& cmd, const std::array<uint32_t, 3>& groups,
		vk::Extent2D sizeExtent) {
		runtime->lastOutputExtent = sizeExtent;
		if (runtime->temporalLoss) {
			const auto& shader = runtime->lossTemporalShader;
			if (!shader)
				refuseTraining("training_loss 缺 temporal shader object（构造期半态）");
			const TrainingLossTemporalPush push{.width = sizeExtent.width,
				.height = sizeExtent.height, .velocityWidth = runtime->velocityWidth,
				.velocityHeight = runtime->velocityHeight, .temporalActive = temporalActive()};
			bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
			return;
		}
		const auto& shader = runtime->lossShader;
		if (!shader)
			refuseTraining("training_loss 缺 shader object（构造期半态）");
		const TrainingLossPush push{.width = sizeExtent.width, .height = sizeExtent.height};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_loss_reduce（1×1 bodyOwned 固定顺序归约；推 λ_T 与时域激活位）。 */
	void recordLossReduce(vk::raii::CommandBuffer& cmd) {
		vk::Extent2D extent = runtime->lastOutputExtent;
		if (extent.width == 0 || extent.height == 0)
			extent = runtime->upscaleExtent;
		const TrainingLossReducePush push{.width = extent.width, .height = extent.height,
			.temporalActive = temporalActive(), .temporalWeight = runtime->temporalWeight};
		bindPushDispatch(cmd, *runtime->reduceShader, push, 1u, 1u, 1u);
	}

	/** 录 training_prev_gt_upload（prev GT buffer→图，8×8；复用 gt upload SPV）。 */
	void recordPrevGtUpload(vk::raii::CommandBuffer& cmd, const std::array<uint32_t, 3>& groups,
		vk::Extent2D sizeExtent) {
		const auto& shader = runtime->prevGtUploadShader;
		if (!shader)
			refuseTraining("training_prev_gt_upload 缺 shader object（构造期半态）");
		const TrainingGtUploadPush push{.width = sizeExtent.width, .height = sizeExtent.height};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_velocity_upload（velocity buffer→图，8×8；复用 gt upload SPV）。 */
	void recordVelocityUpload(vk::raii::CommandBuffer& cmd,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent) {
		const auto& shader = runtime->velocityUploadShader;
		if (!shader)
			refuseTraining("training_velocity_upload 缺 shader object（构造期半态）");
		const TrainingGtUploadPush push{.width = sizeExtent.width, .height = sizeExtent.height};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_temporal_dloss（时域梯度 dL/dout，16×16）。 */
	void recordTemporalDloss(vk::raii::CommandBuffer& cmd,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent) {
		runtime->lastOutputExtent = sizeExtent;
		const auto& shader = runtime->temporalDlossShader;
		if (!shader)
			refuseTraining("training_temporal_dloss 缺 shader object（构造期半态）");
		const TrainingTemporalDlossPush push{.width = sizeExtent.width,
			.height = sizeExtent.height, .temporalActive = temporalActive(),
			.temporalWeight = runtime->temporalWeight};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_rcas_adjoint（相位选 internal_upscaled 实际输入，16×16）。 */
	void recordRcasAdjoint(vk::raii::CommandBuffer& cmd,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent) {
		runtime->lastOutputExtent = sizeExtent;
		const bool odd = runtime->frameParity && runtime->frameParity->isOddFrame;
		const auto& shader = runtime->rcasAdjointShaders[odd ? 1u : 0u];
		if (!shader)
			refuseTraining("training_rcas_adjoint 缺相位 shader object（构造期半态）");
		const TrainingRcasAdjointPush push{.width = sizeExtent.width, .height = sizeExtent.height};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_accum_adjoint（pass7 replay；velocity 部分和 + HR 局部梯度）。 */
	void recordAccumAdjoint(vk::raii::CommandBuffer& cmd,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent) {
		runtime->lastOutputExtent = sizeExtent;
		if (!runtime->frameParity)
			refuseTraining("training_accum_adjoint 缺共享帧常量（UpscaleFrameParityState 为空）");
		const bool odd = runtime->frameParity->isOddFrame;
		const auto& shader = runtime->accumAdjointShaders[odd ? 1u : 0u];
		if (!shader)
			refuseTraining("training_accum_adjoint 缺相位 shader object（构造期半态）");
		const auto& c = runtime->frameParity->constants;
		const TrainingAccumAdjointPush push{
			.width = sizeExtent.width, .height = sizeExtent.height,
			.renderSize = {c.renderSize[0], c.renderSize[1]},
			.upscaleSize = {c.upscaleSize[0], c.upscaleSize[1]},
			.previousFrameUpscaleSize
			= {c.previousFrameUpscaleSize[0], c.previousFrameUpscaleSize[1]},
			.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
			.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
			.downscaleFactor = {c.downscaleFactor[0], c.downscaleFactor[1]},
			.deltaPreExposure = c.deltaPreExposure, .frameIndex = c.frameIndex,
			.jitterPhaseCount = c.jitterPhaseCount};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_accum_lr_adjoint（pass7 低分辨率输入确定性 gather 转置）。 */
	void recordAccumLrAdjoint(vk::raii::CommandBuffer& cmd,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent) {
		runtime->lastRenderExtent = sizeExtent;
		if (!runtime->frameParity)
			refuseTraining("training_accum_lr_adjoint 缺共享帧常量（UpscaleFrameParityState 为空）");
		const auto& shader = runtime->accumLrAdjointShader;
		if (!shader)
			refuseTraining("training_accum_lr_adjoint 缺 shader object（构造期半态）");
		const auto& c = runtime->frameParity->constants;
		const TrainingAccumLrAdjointPush push{
			.width = sizeExtent.width, .height = sizeExtent.height,
			.renderSize = {c.renderSize[0], c.renderSize[1]},
			.upscaleSize = {c.upscaleSize[0], c.upscaleSize[1]},
			.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
			.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]}};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_instability_adjoint（pass6 图内 adjoint；相位选 luma/luma_history srv）。 */
	void recordInstabilityAdjoint(vk::raii::CommandBuffer& cmd,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent) {
		if (!runtime->frameParity)
			refuseTraining("training_instability_adjoint 缺共享帧常量（UpscaleFrameParityState 为空）");
		const bool odd = runtime->frameParity->isOddFrame;
		const auto& shader = runtime->instabilityAdjointShaders[odd ? 1u : 0u];
		if (!shader)
			refuseTraining("training_instability_adjoint 缺相位 shader object（构造期半态）");
		const auto& c = runtime->frameParity->constants;
		const TrainingInstabilityAdjointPush push{
			.width = sizeExtent.width, .height = sizeExtent.height,
			.renderSize = {c.renderSize[0], c.renderSize[1]},
			.previousFrameRenderSize
			= {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
			.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
			.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
			.previousFrameJitterOffset
			= {c.previousFrameJitterOffset[0], c.previousFrameJitterOffset[1]},
			.deltaPreExposure = c.deltaPreExposure};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_reactivity_adjoint（pass5 4 旋钮重放；相位选 accumulation srv）。 */
	void recordReactivityAdjoint(vk::raii::CommandBuffer& cmd,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent) {
		runtime->lastRenderExtent = sizeExtent;
		if (!runtime->frameParity)
			refuseTraining("training_reactivity_adjoint 缺共享帧常量（UpscaleFrameParityState 为空）");
		const bool odd = runtime->frameParity->isOddFrame;
		const auto& shader = runtime->reactivityAdjointShaders[odd ? 1u : 0u];
		if (!shader)
			refuseTraining("training_reactivity_adjoint 缺相位 shader object（构造期半态）");
		const auto& c = runtime->frameParity->constants;
		const TrainingReactivityAdjointPush push{
			.width = sizeExtent.width, .height = sizeExtent.height,
			.renderSize = {c.renderSize[0], c.renderSize[1]},
			.previousFrameRenderSize
			= {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
			.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
			.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
				c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
			.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
			.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_dparams_reduce（1×1 bodyOwned 固定顺序三段归约）。 */
	void recordDparamsReduce(vk::raii::CommandBuffer& cmd) {
		vk::Extent2D extent = runtime->lastOutputExtent;
		if (extent.width == 0 || extent.height == 0)
			extent = runtime->upscaleExtent;
		vk::Extent2D renderExtent = runtime->lastRenderExtent;
		if (renderExtent.width == 0 || renderExtent.height == 0)
			renderExtent = runtime->renderExtent;
		const TrainingDparamsReducePush push{.width = extent.width, .height = extent.height,
			.renderWidth = renderExtent.width, .renderHeight = renderExtent.height};
		bindPushDispatch(cmd, *runtime->dparamsReduceShader, push, 1u, 1u, 1u);
	}

	std::shared_ptr<TrainingRuntime> runtime;
	Stage stage;
};

namespace {

/** 登记基础 9 条（+ 时域 3 条 compute）节点体到注册表。 */
void addTrainingBodies(ComputeRegistry& registry,
	const std::shared_ptr<TrainingRuntime>& runtime, bool temporalGraph) {
	const auto add = [&](TrainingPassBody::Stage stage, std::string_view name) {
		registry.add(std::make_unique<TrainingPassBody>(runtime, stage), std::string{name});
	};
	add(TrainingPassBody::Stage::upload, kTrainingGtUploadPassName);
	if (temporalGraph) {
		add(TrainingPassBody::Stage::prevGtUpload, kTrainingPrevGtUploadPassName);
		add(TrainingPassBody::Stage::velocityUpload, kTrainingVelocityUploadPassName);
	}
	add(TrainingPassBody::Stage::loss, kTrainingLossPassName);
	add(TrainingPassBody::Stage::reduce, kTrainingLossReducePassName);
	if (temporalGraph)
		add(TrainingPassBody::Stage::temporalDloss, kTrainingTemporalDlossPassName);
	add(TrainingPassBody::Stage::rcasAdjoint, kTrainingRcasAdjointPassName);
	add(TrainingPassBody::Stage::accumAdjoint, kTrainingAccumAdjointPassName);
	add(TrainingPassBody::Stage::accumLrAdjoint, kTrainingAccumLrAdjointPassName);
	add(TrainingPassBody::Stage::instabilityAdjoint, kTrainingInstabilityAdjointPassName);
	add(TrainingPassBody::Stage::reactivityAdjoint, kTrainingReactivityAdjointPassName);
	add(TrainingPassBody::Stage::dparamsReduce, kTrainingDparamsReducePassName);
	registerTrainingPrevOutBodies(registry, runtime, temporalGraph);
}

}  // namespace

/**
 * 登记训练 loss+反向段的图内 compute 节点体（契约见文件头）。
 * @param registry       compute 条注册表（条目名 = kTraining*State）
 * @param device         设备层
 * @param resources      资源层
 * @param rtCache        RT 缓存（14 枚训练图附件托管）
 * @param graph          终图编译产物（图事实判据 + 链头色输入解析）
 * @param renderExtent   首建渲染网格
 * @param upscaleExtent  首建上屏/输出分辨率（GT 必须与它同尺寸）
 * @param config         训练子系统配置（null 或 !enabled 而图里有训练 pass = 硬失败）
 * @param optimizer      阶段 3B-2b-4：host 优化器共享上下文（透传 TrainingRuntime 挂梯度源）
 * @param frameParity    前向 ping-pong 相位 + 常量快照共享（rcas/accum/accumLr/reactivity adjoint 用）
 * @param gtPixels       装配层用 `training_dataset` 唯一入口加载好的 GT 像素（未激活时为空）
 * @param gtWidth/gtHeight GT 尺寸
 * @param prevGtPixels   阶段 4 切片 2：l2_temporal 的上一帧 GT 像素（l2 为空）
 * @param velocityPixels 阶段 4 切片 2：l2_temporal 的当前帧 velocity 像素（l2 为空）
 * @param velocityWidth/velocityHeight velocity 尺寸（必须 = render 网格）
 * @throw std::runtime_error 图有训练 pass 但配置缺失/GT 读不到/尺寸不符/非有限/槽缺失/
 *        图形态与 loss 不一致
 */
void registerTrainingBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, const TrainingConfig* config,
	std::shared_ptr<UpscaleOptimizerState> optimizer,
	std::shared_ptr<UpscaleFrameParityState> frameParity, std::vector<float> gtPixels,
	uint32_t gtWidth, uint32_t gtHeight, std::vector<float> prevGtPixels,
	std::vector<float> velocityPixels, uint32_t velocityWidth, uint32_t velocityHeight) {
	const bool anyTrainingPass
		= countTrainingPasses(graph) != 0u || countTemporalTrainingPasses(graph) != 0u;
	if (!anyTrainingPass) {
		// 阶段 3B-2b-4：配置声明了优化器但图里没有训练反向段 ⟹ 梯度源永远不存在，响亮拒绝
		// （不静默退化成"训练模式开着但优化器空跑"）。
		if (config != nullptr && config->enabled
			&& config->optimizer != TrainingOptimizerKind::none)
			refuseTraining(
				"TrainingConfig 启用 optimizer 但终图里没有训练 loss/反向段（缺 upscale.train 图特性）");
		return;  // 门关：交付图无训练 pass ⟹ 零分配零构造
	}
	if (config == nullptr || !config->enabled)
		refuseTraining("图里有训练 loss/反向段但训练子系统未激活（TrainingConfig 缺失或 enabled=false）");
	const bool temporalGraph = requireTrainingGraphShape(graph, *config);
	if (config->optimizer != TrainingOptimizerKind::none && optimizer == nullptr)
		refuseTraining("TrainingConfig 启用 optimizer 但未传 UpscaleOptimizerState（装配漂移）");
	// pass7 adjoint 的链头色输入从图事实单源解析（不硬编码 ao_applied）；缺 = 结构化拒绝。
	std::string colorName = resolveTrainingColorName(graph, frameParity);
	auto runtime = std::make_shared<TrainingRuntime>(device, resources, rtCache, renderExtent,
		upscaleExtent, std::move(gtPixels), gtWidth, gtHeight,
		config->loss == "l2_temporal", config->temporalWeight, std::move(prevGtPixels),
		std::move(velocityPixels), velocityWidth, velocityHeight, std::move(frameParity),
		std::move(colorName));
	attachOptimizerGradientSource(*runtime, optimizer);
	setupTrainingLinearClampSampler(*runtime);
	buildTrainingShaders(*runtime, device, resources);
	addTrainingBodies(registry, runtime, temporalGraph);
}

}  // namespace Knodax
