module;

/**
 * 入口模块 main 的分区（`main:fsr_node`）——**可替换上采样节点（阶段 1）的装配层接线**：
 *  ① `ensureUpscaleOutSlot`：tonemap 条目 binding 要先于 addTonemapEntry 拿到 `upscale_out`
 *     的 sampled 槽（规格 = 共享工厂 `upscaleOutAttachmentDesc`，extent = 上屏 extent）；
 *  ② `registerFsrBody`：默认 `aa.fsr` 终图有 `upscale_prepare_inputs`（自家 8 pass）时
 *     登记自家 8 条节点体；vendor 单节点 `upscale` 分支保留作显式对照（默认 plan 不产出）。
 *
 * ## 为什么是独立分区（判据 = 职责边界，不是行数）
 *
 * 这两件事只属于「上采样节点在装配层的接入」，与 `main:scene_fsr` 的「FSR 这一路接不接」
 * （生效判据 / 申报 / 抖动 / 时域互斥）不同轴；且 `main:scene_fsr` 被 `main:scene` import，
 * 把它导入面撑大会直接顶 `main_scene` 的 import 闭包预算。先例 = `main:hi_z` 的
 * `ensureLightHiZSlot` / `registerHiZBody`（声明放 `contract_render_backend`，本分区不被
 * `main:scene` 显式 import）。触发点 = 阶段 1 接入后 `main_scene_fsr` 闭包 44→63、
 * `main_scene` 191→192（按职责拆出，不压行数、不登记基线）。
 */
module main:fsr_node;

import kdxstd;
import kdxvk;
import vk_device;
import vk_resources;
import vkerror;
import render_graph;
import render_target_cache;
import graph_rt_spec;
import compute_registry;
import fsr_body;
import upscale_own;       // 阶段 3 自家 8 pass 节点体登记（默认 `aa.fsr` 实现）
import training_pass;     // 阶段 3B-2a dev-only 训练 loss 段节点体登记（upscale.train）
import pass_vocabulary;
import runtime_config;    // FsrTunablesLive / TrainingConfig（阶段 3B-2a 训练配置）
import upscale_types;     // 阶段 3B-2b-1：UpscaleFrameParityState（前向↔训练反向共享相位）

namespace Knodax {

/**
 * 启动期 ensure `upscale_out` 图属 RT 并取其 sampled 槽（阶段 1；参照 `ensureLightHiZSlot`）。
 * 规格 = 共享工厂 `upscaleOutAttachmentDesc` → `compiledAttachmentFromDesc` → `rtSpecFor`
 * （与执行器逐帧 `ensureOffscreenAttachments` 同一份转换）；extent = 上屏 extent（与图里
 * `extentBase=swapchain` 同源）。槽号必须先于 addTonemapEntry 烘进 mapping。
 * @param rtCache         RT 缓存
 * @param swapchainExtent 上屏 extent
 * @param fsrUsable       图事实：上采样节点生效（false = 不 ensure、返回 nullopt）
 * @return `upscale_out` 的 SAMPLED_IMAGE 堆槽；未生效 = nullopt
 */
std::optional<uint32_t> ensureUpscaleOutSlot(RenderTargetCache& rtCache,
	vk::Extent2D swapchainExtent, bool fsrUsable) {
	if (!fsrUsable)
		return {};
	const RgCompiledAttachment compiled = compiledAttachmentFromDesc(upscaleOutAttachmentDesc());
	const RtAttachmentSpec spec = rtSpecFor(compiled);
	const vk::Format format = resolveRgFormat(std::string{kUpscaleFormat}, vk::Format::eUndefined);
	const std::string name{kUpscaleOutName};
	if (auto r = rtCache.ensure(name, swapchainExtent, format, spec); !r)
		throw std::runtime_error(
			"upscale_out RT 创建失败（tonemap 色输入提前领槽）: " + r.error().describe());
	const auto slot = rtCache.heapSlot(name);
	if (!slot)
		throw std::runtime_error("upscale_out 落图但 sampled 槽不在场（规格缺采样描述符）");
	return slot;
}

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
 */
void registerFsrBody(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, const CompiledRenderGraph& graph, vk::Extent2D renderExtent,
	vk::Extent2D upscaleExtent, bool temporal,
	std::shared_ptr<FsrTunablesLive> fsrTunablesLive, const TrainingConfig* training) {
	if (graphHasPassState(graph.passes, RgPassKind::compute, kUpscalePrepareInputsState)) {
		auto frameParity = std::make_shared<UpscaleFrameParityState>();
		registerUpscaleOwnBodies(registry, device, resources, rtCache, graph, renderExtent,
			upscaleExtent, temporal, std::move(fsrTunablesLive), frameParity);
		// 阶段 3B-2a/3B-2b-1：dev-only 训练 loss+反向段（图里没有 training_* pass 时首行早退 = 零构造）。
		registerTrainingBodies(registry, device, resources, rtCache, graph, renderExtent,
			upscaleExtent, training, std::move(frameParity));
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
