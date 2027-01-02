module;

// 入口模块 main 的分区实现单元（module main:di;）——**光栅直接光 Tiled 剔除节点体登记**
// （docs/raster_di_plan.md 阶段 1 批 1B-2）。
//
// 缝 = 职责边界（与 main_ao / main_ssgi / main_material_debug 同一条拆法）：本单元只回答
// 「`di.raster` 的 `di_tile_cull` pass 落图后 `DiTileCullBody` 怎么登记」（图事实判据 +
// 按名领 Hi-Z 槽），失效形态是「图上有 di_tile_cull pass、注册表没有条目」与「buffer/hi_z
// 槽不在场 = 描述符指错资源」，与 main:scene 的「按依赖序装配对象」不同轴。拆出 = 守住
// main_scene.cppm 500 行红线（不压行数）。
module main:di;

import :contract_pass_registration;

import kdxstd;
import render_graph;        // kHiZName / kDiTileCullPassName / graphHasPassState
import pass_vocabulary;     // kDiTileCullState
import compute_registry;    // ComputeRegistry（登记 DiTileCullBody）
import scene_data;          // SceneDataService（sceneHeader 子区）
import vk_device;           // DeviceContext
import vk_resources;        // Resources（diTileLight 槽 / active 态）
import render_target_cache; // RenderTargetCache（heapSlot）
import offgraph_sync;       // OffGraphSync（buffer 边发射账）
import di_tile_body;        // DiTileCullBody

namespace Knodax {

/**
 * `di_tile_cull` 节点体的登记（docs/raster_di_plan.md 阶段 1 批 1B-2）。
 *
 * 判据 = **图事实**「终图里有 `di_tile_cull` compute pass」（与 Renderer 帧末同步门同一个
 * 表达式），不是配置意图。必须在 `registerHiZBody` **之后**调用：`g_hiZ` 绑共享 Hi-Z 金字塔的
 * 全 mip sampled 槽（HiZBuilder 构造期 ensure）；`di_tile_lights` buffer 与槽由启动期
 * `ensureDiTileLightBuffer(di.raster, renderExtent)` 领（active=true = 设备本地实表）。
 * 门关 = 图里没有这条 pass = 不构造节点体 = 零分配零命令（逐位红线不变）。
 * @param registry compute 条注册表（条目名 = kDiTileCullPassName / kDiTileCullState）
 * @param device   设备层
 * @param resources 资源层（diTile 槽与 buffer 句柄）
 * @param rtCache  RT 缓存（hi_z 全 mip sampled 槽）
 * @param sceneData scene data 服务（binding 22 sceneHeader）
 * @param sync     图外同步发射账（dispatch 后发 di_tile_cull_to_readers）
 * @param graph    终图编译产物（pass 是判据）
 */
void registerDiTileCullBody(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	OffGraphSync& sync, const CompiledRenderGraph& graph) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kDiTileCullState))
		return;
	if (!resources.diTileLightActive())
		throw std::runtime_error(
			"di_tile_cull 落图但 di.tile_lights active buffer 未分配——"
			"ensureDiTileLightBuffer(di.raster=true) 必须先于 registerDiTileCullBody");
	const auto hiZSlot = rtCache.heapSlot(std::string{kHiZName});
	if (!hiZSlot)
		throw std::runtime_error(
			"di_tile_cull 落图但 hi_z 全 mip sampled 槽不在场——registerHiZBody 必须先于 "
			"registerDiTileCullBody（di_tile_cull 从共享 Hi-Z mip4 取 tile 深度上界）");
	registry.add(std::make_unique<DiTileCullBody>(device, resources, sceneData, sync, *hiZSlot),
		std::string{kDiTileCullPassName});
}

/**
 * di.raster 的 Tiled 剔除节点体静态登记包装（阶段 3b；声明见 contract_pass_registration；
 * 表项在 main:subsystems，排在 hi_z 之后）。
 * @param ctx 装配期窄服务上下文
 */
void registerDiTileCullFeatureBodies(RgFeatureBodyCtx& ctx) {
	registerDiTileCullBody(ctx.compute, ctx.device, ctx.resources, ctx.rtCache, ctx.sceneData,
		ctx.sync, ctx.graph);
}

}  // namespace Knodax
