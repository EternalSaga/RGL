module;
module training_pass:impl;

/**
 * training_pass:impl —— 阶段 3B-2a/3B-2b-1/3B-2b-2b dev-only 训练图特性（`upscale.train`）
 * 的**逐帧节点体录制与登记面**（kdxframe；只在训练子系统声明且训练模式激活时由
 * `registerFsrBody` 调用）。
 *
 * ## 缝 = 生命周期阶段（已拆出 `:runtime`）
 *
 * 构造期装配（GT 读取校验/三枚 buffer + 槽/14 图附件 ensure/采样器/13 个 shader object）住
 * `training_pass_runtime.cppm`（`training_pass:runtime` 接口分区，主接口不 re-export ⟹ 公开面
 * 零增长）；本分区只留逐帧录制（9 条 `ComputePassBody`：按 stage 选 shader / 填 push / 发
 * dispatch）与 `registerTrainingBodies` 的图事实判据/登记。拆出触发 = 3B-2b-2b 加 pass7
 * adjoint 后原单文件 494→越过 500 代码行护栏。
 *
 * ## 门关 = 零构造
 *
 * 终图里没有训练 9 条 pass 时本模块首行返回，不分配 buffer/槽、不 ensure RT、不建 shader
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

/** 图里落地的训练 loss/反向段 pass 数量（0..9；用于「全会聚/缺一即拒」判据）。 */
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

}  // namespace

/** 9 条训练段节点体共用一个类，按 stage 选 shader / push / dispatch。 */
class TrainingPassBody final : public ComputePassBody {
public:
	/** 9 条训练段节点体的角色（决定 shader / push / dispatch 归属）。 */
	enum class Stage : uint8_t {
		upload = 0,
		loss,
		reduce,
		rcasAdjoint,
		accumAdjoint,
		accumLrAdjoint,
		instabilityAdjoint,
		reactivityAdjoint,
		dparamsReduce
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

	/** 录 training_loss（dL/dout + 块部分和，16×16）。 */
	void recordLoss(vk::raii::CommandBuffer& cmd, const std::array<uint32_t, 3>& groups,
		vk::Extent2D sizeExtent) {
		runtime->lastOutputExtent = sizeExtent;
		const TrainingLossPush push{.width = sizeExtent.width, .height = sizeExtent.height};
		bindPushDispatch(cmd, *runtime->lossShader, push, groups[0], groups[1], groups[2]);
	}

	/** 录 training_loss_reduce（1×1 bodyOwned 固定顺序归约）。 */
	void recordLossReduce(vk::raii::CommandBuffer& cmd) {
		vk::Extent2D extent = runtime->lastOutputExtent;
		if (extent.width == 0 || extent.height == 0)
			extent = runtime->upscaleExtent;
		const TrainingLossReducePush push{.width = extent.width, .height = extent.height};
		bindPushDispatch(cmd, *runtime->reduceShader, push, 1u, 1u, 1u);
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

/**
 * 登记训练 loss+反向段的 9 条图内 compute 节点体（契约见文件头）。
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
 * @throw std::runtime_error 图有训练 pass 但配置缺失/GT 读不到/尺寸不符/非有限/槽缺失
 */
void registerTrainingBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, const TrainingConfig* config,
	std::shared_ptr<UpscaleOptimizerState> optimizer,
	std::shared_ptr<UpscaleFrameParityState> frameParity, std::vector<float> gtPixels,
	uint32_t gtWidth, uint32_t gtHeight) {
	const bool hasAccumAdjoint
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingAccumAdjointPassName);
	const uint32_t passCount = countTrainingPasses(graph);
	if (passCount == 0u) {
		// 阶段 3B-2b-4：配置声明了优化器但图里没有训练反向段 ⟹ 梯度源永远不存在，响亮拒绝
		// （不静默退化成"训练模式开着但优化器空跑"）。
		if (config != nullptr && config->enabled
			&& config->optimizer != TrainingOptimizerKind::none)
			refuseTraining(
				"TrainingConfig 启用 optimizer 但终图里没有训练 loss/反向段（缺 upscale.train 图特性）");
		return;  // 门关：交付图无训练 pass ⟹ 零分配零构造
	}
	if (passCount != 9u)
		refuseTraining("训练图 loss/反向段不完整（training_gt_upload / training_loss / "
			"training_loss_reduce / training_rcas_adjoint / training_accum_adjoint / "
			"training_accum_lr_adjoint / training_instability_adjoint / "
			"training_reactivity_adjoint / training_dparams_reduce 必须同时落图）");
	if (config == nullptr || !config->enabled)
		refuseTraining("图里有训练 loss/反向段但训练子系统未激活（TrainingConfig 缺失或 enabled=false）");
	// 阶段 3B-2b-2b：pass7 adjoint 的链头色输入从图事实单源解析（不硬编码 ao_applied）；
	// 图事实缺色输入 = 结构化拒绝（与 Lua plan 的 missingRole 同判据）。
	std::string colorName;
	if (hasAccumAdjoint) {
		if (!frameParity)
			refuseTraining("training_accum_adjoint 落图但缺共享帧相位/常量状态");
		const RgFsrInputs inputs = graphFsrInputs(graph.attachments);
		if (!inputs.color)
			refuseTraining("training_accum_adjoint 落图但图事实缺链头色输入（graphFsrInputs.color 空）");
		colorName = graph.attachments[static_cast<size_t>(inputs.color->slot)].name;
	}
	if (config->optimizer != TrainingOptimizerKind::none && optimizer == nullptr)
		refuseTraining("TrainingConfig 启用 optimizer 但未传 UpscaleOptimizerState（装配漂移）");
	auto runtime = std::make_shared<TrainingRuntime>(device, resources, rtCache, renderExtent,
		upscaleExtent, std::move(gtPixels), gtWidth, gtHeight, std::move(frameParity),
		std::move(colorName), std::move(optimizer));
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::upload),
		std::string{kTrainingGtUploadPassName});
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::loss),
		std::string{kTrainingLossPassName});
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::reduce),
		std::string{kTrainingLossReducePassName});
	registry.add(
		std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::rcasAdjoint),
		std::string{kTrainingRcasAdjointPassName});
	registry.add(
		std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::accumAdjoint),
		std::string{kTrainingAccumAdjointPassName});
	registry.add(
		std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::accumLrAdjoint),
		std::string{kTrainingAccumLrAdjointPassName});
	registry.add(std::make_unique<TrainingPassBody>(
					runtime, TrainingPassBody::Stage::instabilityAdjoint),
		std::string{kTrainingInstabilityAdjointPassName});
	registry.add(std::make_unique<TrainingPassBody>(
					runtime, TrainingPassBody::Stage::reactivityAdjoint),
		std::string{kTrainingReactivityAdjointPassName});
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::dparamsReduce),
		std::string{kTrainingDparamsReducePassName});
}

}  // namespace Knodax
