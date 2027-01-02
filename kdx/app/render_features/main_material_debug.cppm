module;
// 入口模块 main 的分区实现单元（module main:material_debug;）——A3d-1 材质标定 debug 视图的
// 启动期装配。
//
// 缝 = 职责边界（与 main_vfx 同款）：这里回答「material_debug 的图事实 → RT 双槽 →
// MaterialDebugPass 节点体登记」这一件可受门关闭的事，与 main:scene 主干按依赖序装配后处理链
// 不同轴；同时让 main_scene.cppm 回到 500 代码行红线内（不压行数，按职责搬）。
module main:material_debug;
import :contract_common;
import :contract_pass_registration;

import kdxstd;
import vk_device;
import vk_resources;
import scene_data;
import render_target_cache;
import render_graph;
import render_graph_rt_slots;  // 运行期 RT 槽装配（ensure*Slot；阶段 4c 拆出）
import compute_registry;
import material_debug_pass;
import pass_vocabulary;

namespace Knodax {

/**
 * A3d-1 材质标定 debug 视图的装配（声明/契约见 main.cppm 同名导出）。
 * @param registry     compute 注册表（登记 MaterialDebugPass 节点体）
 * @param device       设备层
 * @param resources    资源层（depth 采样槽）
 * @param rtCache      RT 缓存（ensure material_debug 双槽）
 * @param sceneData    scene data 服务（binding 54 材质扩展表）
 * @param gbSlots      G-buffer 5 槽（图事实 materialDebugDecorated 时必非空）
 * @param renderExtent 渲染网格
 * @param decorated    图事实：material_debug 是否落图（false = 零设备调用）
 * @param viewCode     标定视图 push 编码（0=off；1..4）
 * @throw std::runtime_error 门开时 G-buffer 槽缺席 / material_debug RT 创建失败
 */
void registerMaterialDebugPass(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	const std::optional<std::array<uint32_t, 5>>& gbSlots, vk::Extent2D renderExtent,
	bool decorated, uint32_t viewCode) {
	if (!decorated)
		return;  // 门关 = 不领 RT、不建 shader object（图里也没有 material_debug pass）
	if (!gbSlots)
		throw std::runtime_error("material_debug: G-buffer 槽表不在场（图形态不自洽）");
	(void)orThrow(ensureMaterialDebugSlot(rtCache, renderExtent),
		"material_debug RT 创建失败");
	registry.add(std::make_unique<MaterialDebugPass>(device, resources, rtCache, sceneData,
		(*gbSlots)[0], (*gbSlots)[3], (*gbSlots)[2], renderExtent, viewCode, true),
		std::string{kMaterialDebugState});
}

/**
 * diagnostics.material_debug 节点体的静态登记包装（阶段 3b；声明见 contract_pass_registration；
 * 表项在 main:subsystems）。
 * @param ctx 装配期窄服务上下文
 */
void registerMaterialDebugFeatureBodies(RgFeatureBodyCtx& ctx) {
	registerMaterialDebugPass(ctx.compute, ctx.device, ctx.resources, ctx.rtCache, ctx.sceneData,
		ctx.gbSlots, ctx.renderExtent, ctx.materialDebugDecorated, ctx.materialDebugViewCode);
}

}  // namespace Knodax
