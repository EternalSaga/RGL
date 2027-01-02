module;

// 入口模块 main 的分区实现单元（module main:ssgi;）——**SSGI 链三个节点体的登记**
// （`gi` 单生产者槽的屏幕空间实现：trace + 时域/空间滤波，docs/ssgi_gtao_plan.md 阶段 3/4）。
//
// 缝 = 职责边界（与 main_ao / main_material_debug / main_vfx 同一条拆法）：本单元只回答
// 「`gi.ssgi` 落图后 `SsgiTraceBody` / `SsgiTemporalBody` / `SsgiSpatialBody` 怎么登记」
// （图事实判据 + 按名领槽 + velocity 槽 + 两张 history generation 基准），失效形态是
// 「图上有 ssgi_* pass、注册表没有条目」与「槽不在场 = 描述符指错图」，与 main:scene 的
// 「按依赖序装配对象」不同轴。全屏 apply 条目与 SSGI RT 双槽的装配留在 main_scene.cppm
// （不引入 shader_registry，本新单元闭包守预算）。触发条件 = 批 3B 接线写进 main_scene.cppm
// 会顶破 500 行红线，按项目硬规矩以职责缝拆出（不压行数）。
module main:ssgi;

import :contract_common;
import :contract_pass_registration;

import kdxstd;
import kdxvk;               // vk::Extent2D
import render_graph;        // kSsgi* / kHiZName / kSceneHdrName / kGBufferNormalName / kVelocityName /
import render_graph_rt_slots;  // 运行期 RT 槽装配（ensure*Slot；阶段 4c 拆出）
                            // ensureSsgiRawSlot / ensureSsgiTemporalSlots / graphHasPassState
import pass_vocabulary;     // kSsgiTraceState / kSsgiTemporalState / kSsgiSpatialState
import compute_registry;    // ComputeRegistry（登记三个 Ssgi*Body）
import scene_data;          // SceneDataService（sceneHeader / irradiance / ssr / rtgi 子区）
import vk_device;           // DeviceContext
import vk_resources;        // Resources（rtgiGrid / emissiveGrid 槽 + depth 采样槽）
import render_target_cache; // RenderTargetCache（heapSlot / storageSlot）
import ssgi_body;           // SsgiTraceBody
import ssgi_temporal_body;  // SsgiTemporalBody / SsgiSpatialBody

namespace Knodax {

/**
 * SSGI 三节点体的登记（trace / temporal / spatial，docs/ssgi_gtao_plan.md 阶段 3/4）。
 *
 * 判据 = **图事实**「终图里有对应 `ssgi_*` compute pass」，不是配置意图。必须在
 * `registerHiZBody` **之后**调用：`g_hiZ` 绑共享 Hi-Z 金字塔的全 mip sampled 槽（HiZBuilder
 * 构造期 ensure）；`g_sceneHdr` 由 `assembleHdrAoChain` 的 `ensureSceneHdrSlot` 领；
 * SSGI 各附件槽由 `wireSsgiChain` 的 `ensureSsgiRawSlot` / `ensureSsgiTemporalSlots` 领。
 * `ssgi_temporal` 另要 `velocity` 采样槽（`wireSsgiChain` 的 `planVelocity`/装配层领）与两张
 * history 的 `RtgiHistoryTarget`（generation 作 `historyGenerationAdvanced` 基准）。
 * 门关 = 图里没有这些 pass = 不构造节点体 = 零分配零命令（逐位红线不变）。
 * @param registry          compute 条注册表（条目名 = kSsgi*State）
 * @param gridSamplerSlot   `rtgiGridSampler` 绑定 45 = 共享 LINEAR sampler 槽号
 * @param renderExtent      本帧渲染网格（保证半分辨率槽与图声明同口径）
 * @param graph             终图编译产物（pass 是判据）
 */
void registerSsgiTraceBody(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t gridSamplerSlot,
	vk::Extent2D renderExtent, const CompiledRenderGraph& graph) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kSsgiTraceState))
		return;
	const uint32_t depthSlot = orThrow(resources.ensureDepthSampleSlot(),
		"SSGI 深度采样槽分配失败");
	const auto sceneHdrSlot = rtCache.heapSlot(std::string{kSceneHdrName});
	if (!sceneHdrSlot)
		throw std::runtime_error(
			"SSGI trace 落图但 scene_hdr 采样槽不在场——assembleHdrAoChain 的 "
			"ensureSceneHdrSlot 必须先于 registerSsgiTraceBody");
	const auto hiZSlot = rtCache.heapSlot(std::string{kHiZName});
	if (!hiZSlot)
		throw std::runtime_error(
			"SSGI trace 落图但 hi_z 全 mip sampled 槽不在场——registerHiZBody 必须先于 "
			"registerSsgiTraceBody（SSGI 的层次深度步进读 g_hiZ）");
	const auto normalSlot = rtCache.heapSlot(std::string{kGBufferNormalName});
	if (!normalSlot)
		throw std::runtime_error(
			"SSGI trace 落图但 gbuffer_normal 采样槽不在场——SSGI 的 g_normal 在 "
			"gBufferSlotsAndLightEntry 之后");
	const auto ssgiRawStorageSlot = rtCache.storageSlot(std::string{kSsgiRawName});
	if (!ssgiRawStorageSlot)
		throw std::runtime_error(
			"SSGI trace 落图但 ssgi_raw 没有 STORAGE_IMAGE 槽——wireSsgiChain 的 "
			"ensureSsgiRawSlot 必须先于本节点体");
	const auto gridSlots = resources.ensureRtgiGridSlots();
	if (!gridSlots)
		throw std::runtime_error(fmt::format(
			"SSGI trace: rtgiGrid0..8 槽领取失败（ensureRtgiGridSlots）：{}",
			gridSlots.error().describe()));
	const auto emissiveSlots = resources.ensureRtgiEmissiveGridSlots();
	if (!emissiveSlots)
		throw std::runtime_error(fmt::format(
			"SSGI trace: rtgiEmissiveGrid0..8 槽领取失败（ensureRtgiEmissiveGridSlots）：{}",
			emissiveSlots.error().describe()));
	registry.add(std::make_unique<SsgiTraceBody>(device, resources, sceneData, *sceneHdrSlot,
		depthSlot, *hiZSlot, *normalSlot, *ssgiRawStorageSlot, *gridSlots, *emissiveSlots,
		gridSamplerSlot), std::string{kSsgiTraceState});

	const bool hasTemporal = graphHasPassState(graph.passes, RgPassKind::compute,
		kSsgiTemporalState);
	const bool hasSpatial = graphHasPassState(graph.passes, RgPassKind::compute,
		kSsgiSpatialState);
	if (!hasTemporal && !hasSpatial)
		return;
	const SsgiTemporalSlots slots = orThrow(ensureSsgiTemporalSlots(rtCache, renderExtent),
		"SSGI temporal/filter RT 创建失败");
	if (hasTemporal) {
		const auto ssgiRawSlot = rtCache.heapSlot(std::string{kSsgiRawName});
		if (!ssgiRawSlot)
			throw std::runtime_error(
				"SSGI temporal 落图但 ssgi_raw 采样槽不在场——ensureSsgiRawSlot 必须先于本节点体");
		const auto velocitySlot = rtCache.heapSlot(std::string{kVelocityName});
		if (!velocitySlot)
			throw std::runtime_error(
				"SSGI temporal 落图但 velocity 采样槽不在场——planSsgi 的 velocity 读边与 "
				"velocity 装配必须先于本节点体");
		registry.add(std::make_unique<SsgiTemporalBody>(device, resources, rtCache, sceneData,
			*ssgiRawSlot, depthSlot, *normalSlot, *velocitySlot, slots.temp.storage,
			slots.guide.storage, slots.hist, slots.guideHist), std::string{kSsgiTemporalState});
	}
	if (hasSpatial)
		registry.add(std::make_unique<SsgiSpatialBody>(device, resources, slots.temp.sampled,
			slots.guide.sampled, slots.filtered.storage), std::string{kSsgiSpatialState});
}

/**
 * gi.ssgi 的 SSGI trace/temporal/spatial 节点体静态登记包装（阶段 3b；声明见
 * contract_pass_registration；表项在 main:subsystems，排在 hi_z 之后）。
 * @param ctx 装配期窄服务上下文
 */
void registerSsgiTraceFeatureBodies(RgFeatureBodyCtx& ctx) {
	registerSsgiTraceBody(ctx.compute, ctx.device, ctx.resources, ctx.rtCache, ctx.sceneData,
		ctx.samplers.ensureShared(), ctx.renderExtent, ctx.graph);
}

}  // namespace Knodax
