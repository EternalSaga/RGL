module;

/**
 * 入口模块 main 的分区（`main:fsr_node`）——**可替换上采样节点（阶段 1）的装配层接线**：
 *  ① `ensureUpscaleOutSlot`：已拆去 `main:fsr_node_ensure`（见该分区文件头）；
 *  ② `registerFsrBody`：默认 `aa.fsr` 终图有 `upscale_prepare_inputs`（自家 8 pass）时
 *     登记自家 8 条节点体；vendor 单节点 `upscale` 分支保留作显式对照（默认 plan 不产出）；
 *     训练激活时在装配层加载 GT（`training_dataset` 唯一入口）并交 `registerTrainingBodies`。
 *
 * ## 为什么是独立分区（判据 = 职责边界，不是行数）
 *
 * 这两件事只属于「上采样节点在装配层的接入」，与 `main:scene_fsr` 的「FSR 这一路接不接」
 * （生效判据 / 申报 / 抖动 / 时域互斥）不同轴；且 `main:scene_fsr` 被 `main:scene` import，
 * 把它导入面撑大会直接顶 `main_scene` 的 import 闭包预算。先例 = `main:hi_z` 的
 * `ensureLightHiZSlot` / `registerHiZBody`（声明放 `contract_render_backend`，本分区不被
 * `main:scene` 显式 import）。触发点 = 阶段 1 接入后 `main_scene_fsr` 闭包 44→63、
 * `main_scene` 191→192（按职责拆出，不压行数、不登记基线）。
 *
 * 阶段 3B-2b-2b：ensure 槽那一半再拆去 `main:fsr_node_ensure`（见该文件头），本分区只留
 * `registerFsrBody` + 装配层 GT 读取（`training_dataset` 唯一入口；数据解析不进
 * `training_pass` 闭包）。
 */
module main:fsr_node;

import kdxstd;
import kdxvk;
import vk_device;
import vk_resources;
import vkerror;
import render_graph;
import render_target_cache;
import compute_registry;
import fsr_body;
import upscale_own;       // 阶段 3 自家 8 pass 节点体登记（默认 `aa.fsr` 实现）
import training_pass;     // 阶段 3B-2a/3B-2b dev-only 训练 loss+反向段节点体登记（upscale.train）
import training_dataset;  // 阶段 3B-2b-2b：装配层 GT 帧唯一加载入口（传给 registerTrainingBodies）
import pass_vocabulary;   // 训练图 pass state 判据（kTrainingGtUploadState）
import runtime_config;    // FsrTunablesLive / TrainingConfig（阶段 3B-2a 训练配置）
import upscale_types;     // 阶段 3B-2b-1：UpscaleFrameParityState（前向↔训练反向共享相位）

namespace Knodax {

/**
 * 上采样节点体登记：默认 `aa.fsr` 图里有 `upscale_prepare_inputs`（自家 8 pass 骨架）⟹
 * 登记自家 8 条节点体；vendor 黑盒单节点 `upscale` 分支保留作显式对照（自定义/测试图仍
 * 可走）。判据 = 图事实（与执行器核对同一表达式）；门关 = 不构造（零分配零命令）。
 * 输入名与基空间标志从图事实查询面 `graphFsrInputs` 解析（与 plan 的链头选择同一个来源）。
 * @param registry       compute 条注册表（条目名 = kUpscale*State）
 * @param graph          终图编译产物（pass / 附件事实）
 * @param renderExtent   首建渲染分辨率
 * @param upscaleExtent  首建上屏分辨率
 * @param temporal       时域累积开关（resolveFsrTemporal 裁决后）
 * @param fsrTunablesLive 阶段 5：fsr 块五枚运行期旋钮活值载体（自家 8 pass 消费；vendor 分支不使用）
 * @param training       训练子系统配置（null 或 !enabled = 训练图不落/硬失败判据）
 */
void registerFsrBody(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, const CompiledRenderGraph& graph, vk::Extent2D renderExtent,
	vk::Extent2D upscaleExtent, bool temporal,
	std::shared_ptr<FsrTunablesLive> fsrTunablesLive, const TrainingConfig* training) {
	if (graphHasPassState(graph.passes, RgPassKind::compute, kUpscalePrepareInputsState)) {
		auto frameParity = std::make_shared<UpscaleFrameParityState>();
		// 阶段 3B-2b-4：dev-only host 优化器共享上下文（默认关 = nullptr，交付路径零影响）。
		// 同一 shared_ptr 交给自家上采样运行时（帧边界步进/写参数缓冲/写候选文件）与训练运行时
		// （构造期挂 training_dparams 映射源），形态同 UpscaleFrameParityState 单源模式。
		std::shared_ptr<UpscaleOptimizerState> optimizer;
		if (training != nullptr && training->enabled
			&& training->optimizer != TrainingOptimizerKind::none) {
			optimizer = std::make_shared<UpscaleOptimizerState>();
			optimizer->kind = training->optimizer;
			optimizer->learningRate = training->learningRate;
			optimizer->maxSteps = training->optimizerSteps;
			optimizer->candidatePath = training->candidatePath;
		}
		registerUpscaleOwnBodies(registry, device, resources, rtCache, graph, renderExtent,
			upscaleExtent, temporal, std::move(fsrTunablesLive), frameParity, optimizer);
		// 阶段 3B-2b-2b：装配层用 `training_dataset` 唯一入口加载 GT（训练图/配置未激活 =
		// 空传递，训练节点体首行早退）；GT 加载失败与 configure 期同样硬失败。
		std::vector<float> gtPixels;
		uint32_t gtWidth = 0u;
		uint32_t gtHeight = 0u;
		if (training != nullptr && training->enabled
			&& graphHasPassState(graph.passes, RgPassKind::compute, kTrainingGtUploadState)) {
			auto gt = loadTrainingGtFrame(training->dataset, training->frameIndex);
			if (!gt)
				throw std::runtime_error("training_pass: GT 加载失败: " + gt.error().message);
			gtPixels = std::move(gt->pixels);
			gtWidth = gt->width;
			gtHeight = gt->height;
		}
		// 阶段 3B-2a/3B-2b：dev-only 训练 loss+反向段（图里没有 training_* pass 时首行早退 = 零构造）。
		registerTrainingBodies(registry, device, resources, rtCache, graph, renderExtent,
			upscaleExtent, training, std::move(optimizer), std::move(frameParity),
			std::move(gtPixels), gtWidth, gtHeight);
		return;
	}
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kUpscaleState))
		return;
	const RgFsrInputs inputs = graphFsrInputs(graph.attachments);
	if (!inputs.complete())
		throw std::runtime_error(
			"upscale 落图但图事实输入不齐（graphFsrInputs 缺 color/velocity/depth）");
	const std::string colorName
		= graph.attachments[static_cast<size_t>(inputs.color->slot)].name;
	const std::string velocityName
		= graph.attachments[static_cast<size_t>(*inputs.velocity)].name;
	registry.add(std::make_unique<FsrPassBody>(device, resources, rtCache, renderExtent,
		upscaleExtent, colorName, velocityName, inputs.color->baseSpace, temporal),
		std::string{kUpscaleState});
}

}  // namespace Knodax
