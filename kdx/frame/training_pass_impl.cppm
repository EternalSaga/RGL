module;
module training_pass:impl;

/**
 * training_pass:impl —— 阶段 3B-2a/3B-2b-1/3B-2b-2b dev-only 训练图特性（`upscale.train`）
 * 的**逐帧节点体录制与登记面**（kdxframe；只在训练子系统声明且训练模式激活时由
 * `registerFsrBody` 调用）。
 *
 * ## 缝 = 生命周期阶段（已拆出 `:runtime`）
 *
 * 构造期装配（GT 读取校验/三枚 buffer + 槽/8 图附件 ensure/采样器/8 个 shader object）住
 * `training_pass_runtime.cppm`（`training_pass:runtime` 接口分区，主接口不 re-export ⟹ 公开面
 * 零增长）；本分区只留逐帧录制（6 条 `ComputePassBody`：按 stage 选 shader / 填 push / 发
 * dispatch）与 `registerTrainingBodies` 的图事实判据/登记。拆出触发 = 3B-2b-2b 加 pass7
 * adjoint 后原单文件 494→越过 500 代码行护栏。
 *
 * ## 门关 = 零构造
 *
 * 终图里没有训练 6 条 pass 时本模块首行返回，不分配 buffer/槽、不 ensure RT、不建 shader
 * object（交付 `aa=fsr` 图零影响）。
 *
 * ## 布局/同步纪律
 *
 *  · 图属附件的布局转换与 buffer barrier 全由图的 barrier 计划发；host 写 `training_gt_buffer`
 *    → `training_gt_upload` 读的 hostWrite→computeRead 屏障由图计划派生（`planTrainingGtBufferBarrier`），
 *    节点体不私下发训练 buffer 屏障；
 *  · 无 clear 动作：`training_loss` / `training_rcas_adjoint` / `training_accum_adjoint`
 *    每帧全量覆写各自被归约的块槽位与像素，`training_loss_reduce` / `training_dparams_reduce`
 *    每帧全量覆写标量槽位（无 float 原子、无残留）。
 *  · 相位/常量共享：`training_rcas_adjoint` 与 `training_accum_adjoint` 读同一份
 *    `UpscaleFrameParityState`（写者 = 前向 `buildFrameIfNeeded`；不重推 frameId）。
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

}  // namespace

/** 6 条训练段节点体共用一个类，按 stage 选 shader / push / dispatch。 */
class TrainingPassBody final : public ComputePassBody {
public:
	/** 6 条训练段节点体的角色（决定 shader / push / dispatch 归属）。 */
	enum class Stage : uint8_t {
		upload = 0,
		loss,
		reduce,
		rcasAdjoint,
		accumAdjoint,
		dparamsReduce
	};

	/**
	 * 构造一条训练段节点体。
	 * @param runtime 6 条节点体共享的运行时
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
		const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		switch (stage) {
			case Stage::upload: {
				const std::array<vk::ShaderEXT, 1> handles = {**runtime->uploadShader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingGtUploadPush push{
					.width = sizeExtent.width, .height = sizeExtent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(groups[0], groups[1], groups[2]);
				break;
			}
			case Stage::loss: {
				runtime->lastOutputExtent = sizeExtent;
				const std::array<vk::ShaderEXT, 1> handles = {**runtime->lossShader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingLossPush push{
					.width = sizeExtent.width, .height = sizeExtent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(groups[0], groups[1], groups[2]);
				break;
			}
			case Stage::reduce: {
				vk::Extent2D extent = runtime->lastOutputExtent;
				if (extent.width == 0 || extent.height == 0)
					extent = runtime->upscaleExtent;
				const std::array<vk::ShaderEXT, 1> handles = {**runtime->reduceShader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingLossReducePush push{
					.width = extent.width, .height = extent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(1u, 1u, 1u);
				break;
			}
			case Stage::rcasAdjoint: {
				runtime->lastOutputExtent = sizeExtent;
				const bool odd = runtime->frameParity && runtime->frameParity->isOddFrame;
				const auto& shader = runtime->rcasAdjointShaders[odd ? 1u : 0u];
				if (!shader)
					refuseTraining("training_rcas_adjoint 缺相位 shader object（构造期半态）");
				const std::array<vk::ShaderEXT, 1> handles = {**shader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingRcasAdjointPush push{
					.width = sizeExtent.width, .height = sizeExtent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(groups[0], groups[1], groups[2]);
				break;
			}
			case Stage::accumAdjoint: {
				runtime->lastOutputExtent = sizeExtent;
				if (!runtime->frameParity)
					refuseTraining("training_accum_adjoint 缺共享帧常量（UpscaleFrameParityState 为空）");
				const bool odd = runtime->frameParity->isOddFrame;
				const auto& shader = runtime->accumAdjointShaders[odd ? 1u : 0u];
				if (!shader)
					refuseTraining("training_accum_adjoint 缺相位 shader object（构造期半态）");
				const auto& c = runtime->frameParity->constants;
				const std::array<vk::ShaderEXT, 1> handles = {**shader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingAccumAdjointPush push{
					.width = sizeExtent.width,
					.height = sizeExtent.height,
					.renderSize = {c.renderSize[0], c.renderSize[1]},
					.upscaleSize = {c.upscaleSize[0], c.upscaleSize[1]},
					.previousFrameUpscaleSize
					= {c.previousFrameUpscaleSize[0], c.previousFrameUpscaleSize[1]},
					.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
					.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
					.downscaleFactor = {c.downscaleFactor[0], c.downscaleFactor[1]},
					.deltaPreExposure = c.deltaPreExposure,
					.frameIndex = c.frameIndex,
					.jitterPhaseCount = c.jitterPhaseCount};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(groups[0], groups[1], groups[2]);
				break;
			}
			case Stage::dparamsReduce: {
				vk::Extent2D extent = runtime->lastOutputExtent;
				if (extent.width == 0 || extent.height == 0)
					extent = runtime->upscaleExtent;
				const std::array<vk::ShaderEXT, 1> handles = {**runtime->dparamsReduceShader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingDparamsReducePush push{
					.width = extent.width, .height = extent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(1u, 1u, 1u);
				break;
			}
		}
	}

private:
	std::shared_ptr<TrainingRuntime> runtime;
	Stage stage;
};

/**
 * 登记训练 loss+反向段的 6 条图内 compute 节点体（契约见文件头）。
 * @param registry       compute 条注册表（条目名 = kTraining*State）
 * @param device         设备层
 * @param resources      资源层
 * @param rtCache        RT 缓存（8 枚训练图附件托管）
 * @param graph          终图编译产物（图事实判据 + 链头色输入解析）
 * @param renderExtent   首建渲染网格
 * @param upscaleExtent  首建上屏/输出分辨率（GT 必须与它同尺寸）
 * @param config         训练子系统配置（null 或 !enabled 而图里有训练 pass = 硬失败）
 * @param frameParity    前向 ping-pong 相位 + 常量快照共享（rcas/accum adjoint 用）
 * @param gtPixels       装配层用 `training_dataset` 唯一入口加载好的 GT 像素（未激活时为空）
 * @param gtWidth/gtHeight GT 尺寸
 * @throw std::runtime_error 图有训练 pass 但配置缺失/GT 读不到/尺寸不符/非有限/槽缺失
 */
void registerTrainingBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, const TrainingConfig* config,
	std::shared_ptr<UpscaleFrameParityState> frameParity, std::vector<float> gtPixels,
	uint32_t gtWidth, uint32_t gtHeight) {
	const bool hasUpload
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingGtUploadPassName);
	const bool hasLoss = graphHasPassState(graph.passes, RgPassKind::compute, kTrainingLossPassName);
	const bool hasReduce
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingLossReducePassName);
	const bool hasAdjoint
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingRcasAdjointPassName);
	const bool hasAccumAdjoint
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingAccumAdjointPassName);
	const bool hasDparamsReduce
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingDparamsReducePassName);
	if (!hasUpload && !hasLoss && !hasReduce && !hasAdjoint && !hasAccumAdjoint
		&& !hasDparamsReduce)
		return;  // 门关：交付图无训练 pass ⟹ 零分配零构造
	if (!hasUpload || !hasLoss || !hasReduce || !hasAdjoint || !hasAccumAdjoint
		|| !hasDparamsReduce)
		refuseTraining("训练图 loss/反向段不完整（training_gt_upload / training_loss / "
			"training_loss_reduce / training_rcas_adjoint / training_accum_adjoint / "
			"training_dparams_reduce 必须同时落图）");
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
	auto runtime = std::make_shared<TrainingRuntime>(device, resources, rtCache, renderExtent,
		upscaleExtent, std::move(gtPixels), gtWidth, gtHeight, std::move(frameParity),
		std::move(colorName));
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
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::dparamsReduce),
		std::string{kTrainingDparamsReducePassName});
}

}  // namespace Knodax
