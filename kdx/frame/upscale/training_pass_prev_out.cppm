module;
/**
 * training_pass:prev_out —— 阶段 4b 编入 `kdxsub_training` SHARED（文件仍住 frame/upscale zone）。
 * 阶段 4 切片 3a dev-only 训练图特性（`upscale.train`）的**时间维
 * warp 转置 adjoint 三 pass 的节点体录制分区**（kdxframe；`training_pass:impl` 在
 * `registerTrainingBodies` 末尾调 `registerTrainingPrevOutBodies` 登记）。
 *
 * ## 缝 = 职责边界（数据流的独立支路）
 *
 * 三枚 pass（clear / adjoint / finalize）形成一条**只产 K>1 历史 seed、不改 K=1 反向链**的旁路：输入 =
 * `training_temporal_diff` + velocity + `training_loss_readout`，输出 =
 * `training_prev_out_dgrad` + 定点累加缓冲；K=1 下 dgrad 无消费者、不进 dParams/优化器
 * （K>1 TBPTT 历史 seed）。它与 `:impl` 的 K=1 反向段（dloss→adjoint→dParams）输入输出
 * 类型/生命周期都不同轴；拆出触发 = 切片 3a 三阶段录制加进 `:impl` 会逼近 500 代码行上限
 * （主动拆到有余量，不压行数）。
 *
 * ## 确定性/派生
 *
 * clear/adjoint 是 bodyOwned（组数按 runtime 输出分辨率逐帧算：`ceil(W/16) × ceil(H/16)`，
 * 不缓存启动期尺寸）；finalize 是 imageExtent（`sizeFrom = training_prev_out_dgrad`）。
 * 三 pass 之间的 buffer 同步由训练扩展的 externalBufferBarriers 回调（`training_buffer_barriers`）
 * 派生，本分区不私下发 barrier。数学/量程推导 → `training_math_temporal.slang` 头注释。
 */

export module training_pass:prev_out;

import kdxstd;
import kdxvk;
import :runtime;  // TrainingRuntime（槽号/输出分辨率/temporalActive 所需字段）
import render_graph;      // RgPassPlan
import training_graph_attachments;  // kTrainingTemporalPrevOut*PassName（Stage 5 训练自持）
import compute_registry;  // ComputePassBody / ComputeRegistry
import training_compute_push_types_generated;  // Stage 6：TrainingTemporalPrevOut*Push（训练归属）

namespace Knodax {

namespace {

/** 装配/录制失败统一出口（前缀 = `training_pass: `，与 `:impl` 同一 grep 入口）。 */
[[noreturn]] void refusePrevOut(std::string message) {
	throw std::runtime_error("training_pass: " + std::move(message));
}

/** 绑一份 shader object + 推一份 push + 发 dispatch。 */
template <typename Push>
void bindPushDispatch(vk::raii::CommandBuffer& cmd, const vk::raii::ShaderEXT& shader,
	const Push& push, uint32_t gx, uint32_t gy, uint32_t gz) {
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(gx, gy, gz);
}

/** 本帧时域项是否激活（与 `:impl` 的 temporalActive 同口径：仅 l2_temporal 且非首帧）。 */
[[nodiscard]] uint32_t temporalActive(const TrainingRuntime& runtime) {
	if (!runtime.temporalLoss)
		return 0u;
	if (!runtime.frameParity)
		refusePrevOut("l2_temporal 训练 pass 缺共享帧相位/首帧标志（UpscaleFrameParityState 为空）");
	return runtime.frameParity->isFirstFrame ? 0u : 1u;
}

}  // namespace

/** 时间维 warp 转置 adjoint 三 pass 的节点体（按 stage 选 shader/push/dispatch）。 */
class TrainingPrevOutBody final : public ComputePassBody {
  public:
	/** 角色（clear / adjoint scatter / finalize 定标写图）。 */
	enum class Stage : uint8_t { clear = 0, adjoint, finalize };

	/**
	 * 构造一条转置段节点体。
	 * @param runtime 训练运行时（与 K=1 节点体共享同一份槽号/时域状态）
	 * @param stage 本节点体负责哪一步
	 */
	TrainingPrevOutBody(std::shared_ptr<TrainingRuntime> runtime, Stage stage)
		: runtime(std::move(runtime)), stage(stage) {}

	/** clear/adjoint 是 bodyOwned（组数按输出分辨率算）；finalize 由执行器按 imageExtent 算。 */
	bool ownsDispatch() const override {
		return stage == Stage::clear || stage == Stage::adjoint;
	}

	/**
	 * 录一次 dispatch（buffer 屏障已由图 pass 计划发出）。
	 * @param cmd 本帧命令缓冲
	 * @param pass 编译 pass 计划（本节点体不读）
	 * @param groups 执行器算好的组数（bodyOwned 为占位，本节点体自算）
	 * @param sizeExtent finalize 的 sizeFrom 附件 extent（输出分辨率）；bodyOwned 档 = render 网格
	 * @param renderExtent 本帧渲染网格（本节点体不读）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D /*renderExtent*/) override {
		switch (stage) {
			case Stage::clear: recordClear(cmd); break;
			case Stage::adjoint: recordAdjoint(cmd); break;
			case Stage::finalize: recordFinalize(cmd, groups, sizeExtent); break;
		}
	}

  private:
	/** 输出分辨率（逐帧优先取前一条 loss/tloss 录到的 extent，resize 后不读启动期缓存）。 */
	[[nodiscard]] vk::Extent2D outputExtent() const {
		if (runtime->lastOutputExtent.width != 0u && runtime->lastOutputExtent.height != 0u)
			return runtime->lastOutputExtent;
		return runtime->upscaleExtent;
	}

	/** 录 clear（bodyOwned 16×16：清零定点累加缓冲）。 */
	void recordClear(vk::raii::CommandBuffer& cmd) {
		const auto& shader = runtime->prevOutClearShader;
		if (!shader)
			refusePrevOut("training_temporal_prev_out_clear 缺 shader object（构造期半态）");
		const vk::Extent2D extent = outputExtent();
		const TrainingTemporalPrevOutClearPush push{.width = extent.width,
			.height = extent.height};
		bindPushDispatch(cmd, *shader, push, (extent.width + 15u) / 16u,
			(extent.height + 15u) / 16u, 1u);
	}

	/** 录 adjoint scatter（bodyOwned 16×16：整数定点原子反投）。 */
	void recordAdjoint(vk::raii::CommandBuffer& cmd) {
		const auto& shader = runtime->prevOutAdjointShader;
		if (!shader)
			refusePrevOut("training_temporal_prev_out_adjoint 缺 shader object（构造期半态）");
		const vk::Extent2D extent = outputExtent();
		const TrainingTemporalPrevOutAdjointPush push{.width = extent.width,
			.height = extent.height, .velocityWidth = runtime->velocityWidth,
			.velocityHeight = runtime->velocityHeight,
			.temporalActive = temporalActive(*runtime),
			.temporalWeight = runtime->temporalWeight};
		bindPushDispatch(cmd, *shader, push, (extent.width + 15u) / 16u,
			(extent.height + 15u) / 16u, 1u);
	}

	/** 录 finalize（imageExtent = training_prev_out_dgrad：读累加单元写 dgrad）。 */
	void recordFinalize(vk::raii::CommandBuffer& cmd, const std::array<uint32_t, 3>& groups,
		vk::Extent2D sizeExtent) {
		const auto& shader = runtime->prevOutFinalizeShader;
		if (!shader)
			refusePrevOut("training_temporal_prev_out_finalize 缺 shader object（构造期半态）");
		const TrainingTemporalPrevOutFinalizePush push{.width = sizeExtent.width,
			.height = sizeExtent.height, .temporalActive = temporalActive(*runtime),
			.temporalWeight = runtime->temporalWeight};
		bindPushDispatch(cmd, *shader, push, groups[0], groups[1], groups[2]);
	}

	std::shared_ptr<TrainingRuntime> runtime;
	Stage stage;
};

/**
 * 登记切片 3a 的转置三 pass 节点体（仅 l2_temporal 形态）。
 * @param registry compute 注册表（条目名 = kTrainingTemporalPrevOut*State）
 * @param runtime 训练运行时（与 K=1 节点体共享）
 * @param temporalGraph 是否 l2_temporal 形态（false = 零登记）
 */
void registerTrainingPrevOutBodies(ComputeRegistry& registry,
	const std::shared_ptr<TrainingRuntime>& runtime, bool temporalGraph) {
	if (!temporalGraph)
		return;
	registry.add(std::make_unique<TrainingPrevOutBody>(runtime, TrainingPrevOutBody::Stage::clear),
		std::string{kTrainingTemporalPrevOutClearPassName});
	registry.add(
		std::make_unique<TrainingPrevOutBody>(runtime, TrainingPrevOutBody::Stage::adjoint),
		std::string{kTrainingTemporalPrevOutAdjointPassName});
	registry.add(
		std::make_unique<TrainingPrevOutBody>(runtime, TrainingPrevOutBody::Stage::finalize),
		std::string{kTrainingTemporalPrevOutFinalizePassName});
}

}  // namespace Knodax
