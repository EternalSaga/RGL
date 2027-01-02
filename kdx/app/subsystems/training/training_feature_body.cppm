module;
/**
 * training_feature_body —— `training` 子系统的**图内训练节点体登记**模块（app 子系统实现；
 * 阶段 4b 自 `main:fsr_node` 迁出，编入 `kdxsub_training` SHARED）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * `main_fsr_node::registerFsrBody` 原把训练分支与上采样分支写在一起（import `training_pass` /
 * `training_dataset` / `TrainingConfig`）。阶段 4b 把训练特权全部移到 `kdxsub_training`：
 *   - `prepareTrainingFeatureSharedStates`：由 `rendererFeatureHooks` 的 `upscale.train` 表项
 *     （在 `registerFsrBody` 调用之前执行）调用——训练激活且图有 `upscale_prepare_inputs`
 *     时构造 `UpscaleFrameParityState` / `UpscaleOptimizerState` 并写进 registry ctx（两者是
 *     kdxbase 纯类型，随后 `registerFsrBody` 取同一份交给前向 8 节点体）。
 *   - `registerTrainingFeatureBodiesForGraph`：由装配层在 `registerFsrBody` 之后调用（app 侧
 *     薄包装 `main:subsystems::registerTrainingFeatureBodiesAfterUpscale`）——训练运行时
 *     依赖前向 `upscale_own` 先建好 `upscale_param_buffer` 句柄（见 `training_pass:runtime`
 *     的 `setupParamBufferSlot` 判据 ⟹ 不能在前向之前构造）；本函数读 registry ctx 的共享
 *     状态 + `TrainingConfig`、按 `loss` 加载 GT 帧并调 `registerTrainingBodies`；非激活时
 *     仍调用它以保留「图有训练 pass 而配置缺失」的硬失败。
 *
 * 拆成独立模块（而非塞进 `subsystem_training`）的判据 = import 闭包预算：`subsystem_training`
 * 描述符模块闭包已贴 60，本模块只含节点体登记（闭包 60 亦在预算内）。
 *
 * imports 刻意最小（训练配置/数据集/节点体 + 图/设备/资源 + upscale 纯值类型）；
 * 本模块不 import `main:*` 分区（跨 `.so` 不可），不 import `runtime_config` 的训练符号。
 */
export module training_feature_body;
import kdxentt;
import kdxstd;
import kdxvk;
import subsystem_identity;  // SubsystemConfigs / SubsystemConfigBlob（registry ctx 中性配置仓储）
import training_config;     // TrainingConfig
import training_dataset;    // GT 单帧/窗口/输入帧唯一加载入口
import training_pass;       // registerTrainingBodies（训练 loss+反向段节点体）
import upscale_types;       // UpscaleFrameParityState / UpscaleOptimizerState（含 TrainingOptimizerKind）
import compute_registry;
import render_target_cache;
import render_graph;        // CompiledRenderGraph / graphHasPassState / kUpscale*State / kTrainingGtUploadPassName
import pass_vocabulary;     // kUpscalePrepareInputsState
import vk_device;
import vk_resources;
import vkerror;             // Error

namespace Knodax {

namespace {

/** registry ctx 的中性配置仓储里取训练配置（blob → `TrainingConfig` cast）。 */
const TrainingConfig* trainingConfigOf(entt::registry& sceneRegistry) {
	const auto* configs = sceneRegistry.ctx().find<SubsystemConfigs>();
	if (configs == nullptr)
		return nullptr;
	const SubsystemConfigBlob* blob = configs->find("training");
	if (blob == nullptr || !blob->value)
		return nullptr;
	return static_cast<const TrainingConfig*>(blob->value.get());
}

/** 装配层已加载的训练帧数据（`training_dataset` 唯一入口；未激活时全空）。 */
struct TrainingFrameData {
	std::vector<float> gtPixels;
	uint32_t gtWidth = 0u;
	uint32_t gtHeight = 0u;
	std::vector<float> prevGtPixels;
	std::vector<float> velocityPixels;
	uint32_t velocityWidth = 0u;
	uint32_t velocityHeight = 0u;
};

/**
 * 按 `TrainingConfig.loss` 加载训练帧数据（阶段 3B-2b-2b / 阶段 4 切片 2；原样自
 * `main_fsr_node` 搬入）。
 * l2：只读当前 GT（`loadTrainingGtFrame`）⟹ 零额外 IO/资源；
 * l2_temporal：读 `[frame_index-1, frame_index]` 两帧 GT 窗口 + 当前帧输入（仅消费 velocity）。
 * @param training 训练配置（enabled 已由调用方确认）
 * @return 加载产物；任何缺/错/越界 = 抛 std::runtime_error（点名字段/原因）
 */
TrainingFrameData loadTrainingFrameData(const TrainingConfig& training) {
	TrainingFrameData out;
	if (training.loss != "l2_temporal") {
		auto gt = loadTrainingGtFrame(training.dataset, training.frameIndex);
		if (!gt)
			throw std::runtime_error("training_pass: GT 加载失败: " + gt.error().message);
		out.gtPixels = std::move(gt->pixels);
		out.gtWidth = gt->width;
		out.gtHeight = gt->height;
		return out;
	}
	if (training.frameIndex == 0u)
		throw std::runtime_error("training_pass: loss='l2_temporal' 需要上一帧 GT"
			"（frame_index 必须 >= 1），当前 frame_index=0");
	auto window = loadTrainingGtWindow(training.dataset, training.frameIndex - 1u, 2u);
	if (!window)
		throw std::runtime_error(
			"training_pass: GT 窗口加载失败（prev/current）: " + window.error().message);
	out.prevGtPixels = std::move((*window)[0].pixels);
	out.gtPixels = std::move((*window)[1].pixels);
	out.gtWidth = (*window)[1].width;
	out.gtHeight = (*window)[1].height;
	auto inputs = loadTrainingInputFrame(training.dataset, training.frameIndex);
	if (!inputs)
		throw std::runtime_error(
			"training_pass: 输入帧加载失败（velocity）: " + inputs.error().message);
	out.velocityPixels = std::move(inputs->velocity.pixels);
	out.velocityWidth = inputs->velocity.width;
	out.velocityHeight = inputs->velocity.height;
	return out;
}

}  // namespace

/**
 * 训练共享状态准备（`upscale.train` 静态钩子表项；在 `registerFsrBody` 之前跑）。
 * 训练激活且图有 `upscale_prepare_inputs` 时构造 `UpscaleFrameParityState`（前向/反向共享
 * 相位）与可选 `UpscaleOptimizerState`（`optimizer != none`）并放进 registry ctx，供
 * `registerFsrBody` 给前向 8 节点体取同一份；未激活/图无前向自家 pass = 零动作（交付路径
 * 由 `registerFsrBody` 自行创建 frameParity，行为不变）。
 * @param sceneRegistry 场景 registry（读 `SubsystemConfigs`；写共享状态 shared_ptr）
 * @param graph         终图编译产物（图事实判据）
 */
export void prepareTrainingFeatureSharedStates(entt::registry& sceneRegistry,
	const CompiledRenderGraph& graph) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kUpscalePrepareInputsState))
		return;
	const TrainingConfig* config = trainingConfigOf(sceneRegistry);
	if (config == nullptr || !config->enabled)
		return;
	if (sceneRegistry.ctx().contains<std::shared_ptr<UpscaleFrameParityState>>())
		return;
	auto frameParity = std::make_shared<UpscaleFrameParityState>();
	std::shared_ptr<UpscaleOptimizerState> optimizer;
	if (config->optimizer != TrainingOptimizerKind::none) {
		optimizer = std::make_shared<UpscaleOptimizerState>();
		optimizer->kind = config->optimizer;
		optimizer->learningRate = config->learningRate;
		optimizer->maxSteps = config->optimizerSteps;
		optimizer->candidatePath = config->candidatePath;
	}
	sceneRegistry.ctx().emplace<std::shared_ptr<UpscaleFrameParityState>>(std::move(frameParity));
	sceneRegistry.ctx().emplace<std::shared_ptr<UpscaleOptimizerState>>(std::move(optimizer));
}

/**
 * 训练 loss+反向段节点体登记（由装配层在 `registerFsrBody` 之后调用；原 `main_fsr_node`
 * 训练分支整体迁入）。图有 `upscale_prepare_inputs` 时：
 *  - 激活：取 ctx 的共享 frameParity/optimizer，按 `loss` 加载 GT 帧，调
 *    `registerTrainingBodies`（节点体登记 + 图形态/optimizer 配置硬失败检查）；
 *  - 未激活：仍调 `registerTrainingBodies`（`config` 原样传入），让「图里有训练 pass 但
 *    训练子系统未激活」的硬失败语义不变。
 * 图无 `upscale_prepare_inputs`（vendor 对照节点）或未激活且图无训练 pass = 零动作。
 * @param registry       compute 条注册表（条目名 = 训练 pass state）
 * @param sceneRegistry  场景 registry（读 `SubsystemConfigs` 与共享状态）
 * @param device         设备层
 * @param resources      资源层
 * @param rtCache        RT 缓存（训练图附件托管）
 * @param graph          终图编译产物（图事实判据 + 链头色输入解析）
 * @param renderExtent   首建渲染网格
 * @param upscaleExtent  首建上屏/输出分辨率（GT 必须与它同尺寸）
 * @throw std::runtime_error 图有训练 pass 但配置缺失/GT 读不到/尺寸不符/非有限/槽缺失/
 *        图形态与 `config->loss` 不一致/optimizer 配置与共享状态不符
 */
export void registerTrainingFeatureBodiesForGraph(ComputeRegistry& registry,
	entt::registry& sceneRegistry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, const CompiledRenderGraph& graph, vk::Extent2D renderExtent,
	vk::Extent2D upscaleExtent) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kUpscalePrepareInputsState))
		return;
	const TrainingConfig* config = trainingConfigOf(sceneRegistry);
	if (config == nullptr || !config->enabled) {
		// 非激活：保留硬失败（图里有训练 pass 而训练子系统未激活）——config 可为 nullptr/关档。
		registerTrainingBodies(registry, device, resources, rtCache, graph, renderExtent,
			upscaleExtent, config, nullptr, nullptr, {}, 0u, 0u, {}, {}, 0u, 0u);
		return;
	}
	std::shared_ptr<UpscaleFrameParityState> frameParity;
	if (const auto* shared = sceneRegistry.ctx().find<std::shared_ptr<UpscaleFrameParityState>>())
		frameParity = *shared;
	if (!frameParity)
		frameParity = std::make_shared<UpscaleFrameParityState>();
	std::shared_ptr<UpscaleOptimizerState> optimizer;
	if (const auto* shared = sceneRegistry.ctx().find<std::shared_ptr<UpscaleOptimizerState>>())
		optimizer = *shared;
	TrainingFrameData frameData;
	// 同值 state 名暂经契约 PassName 常量取（Stage 3 降闭包：本单元已贴 60 预算；
	// Stage 4/5 训练 state 消费面迁入训练时再换 training_pass_states 自持常量）。
	if (graphHasPassState(graph.passes, RgPassKind::compute, kTrainingGtUploadPassName))
		frameData = loadTrainingFrameData(*config);
	registerTrainingBodies(registry, device, resources, rtCache, graph, renderExtent,
		upscaleExtent, config, optimizer, frameParity, std::move(frameData.gtPixels),
		frameData.gtWidth, frameData.gtHeight, std::move(frameData.prevGtPixels),
		std::move(frameData.velocityPixels), frameData.velocityWidth, frameData.velocityHeight);
}

}  // namespace Knodax
