module;

// 入口模块 main 的分区实现单元（module main:meshlet_graph;）——S4b-3b 两段图编译的**终图阶段**。
//
// ## 缝 = 生命周期阶段（不是找到空位才拆）
// main() 已顶在 120 代码行上限（该文件头注释逐字记着这条红线），而这一族只回答一个问题：
// 「C1 拿早图用完之后，剔除服务与 items buffer 就绪了，怎么把终图换进去」。它的输入输出是
// (`RuntimeConfig`, 能力快照, registry, 剔除服务, 早图产物) → 原地替换终图或抛；不碰设备、
// 不碰窗口、不改 registry（只读 MeshletSwitchOn 生效事实），与 main:impl 的「按序装配各子系统」
// 失效形态不同轴。先例 = main:shadow_resolve / main:shadow_slots 按阶段拆分。
//
// 🔴 两段编译的硬判据：终图只允许「末尾追加 buffer 附件 + 图首插 meshlet_cull compute pass」。
// 早图在核对通过**之前**保持存活（graphResult 原地替换发生在最后一步），否则 slot 漂移就无从
// 对账——这正是本函数存在的理由：把「图悄悄变了」从不可观测变成启动期拒启动。

module main:meshlet_graph;
import kdxentt;
import kdxfmt;
import :contract_common;
import :contract_graph_types;
import :contract_graph;

import kdxstd;
import render_graph;             // CompiledRenderGraph / RgAttachmentKind
import render_graph_slot_compat; // checkImageSlotCompatibility（纯跨图核对）
import runtime_config;           // RuntimeConfig（meshlet 两道门）
import meshlet_ranges;           // MeshletSwitchOn（取代档生效事实，存在即生效）
import meshlet_cull_service;     // MeshletCullService::itemCount
import kdxlogger;

namespace Knodax {

/**
 * meshlet_cull 终图是否该生效（单一判据，构造期/调用点共用；与 `wireMeshletCull` 的
 * 「把服务交给 Renderer」同门，避免图里有 pass 而帧首没人录、或反过来录了却没 pass）。
 * 四个半边全是**门与输入的事实**，不是「刚才录过没有」：
 * ① 资产门；② cull 门；③ 服务在场（单产物/上传成功）；④ itemCount>0（有剔除项）；
 * ⑤ 消费者生效（mode=switch 且取代成功，registry ctx 里有 MeshletSwitchOn）。
 */
bool meshletCullFinalGraphNeeded(const RuntimeConfig& runtime, entt::registry& registry,
	const MeshletCullService* cullService) {
	return runtime.meshletAssets && runtime.meshletCull && cullService != nullptr
		&& cullService->itemCount() > 0 && registry.ctx().contains<MeshletSwitchOn>();
}

/**
 * 终图收口（契约见 main.cppm 同名声明）：门不满足时原地不动；满足则重编含图首 cull pass 的
 * 终图、核对早图图像 slot 与既有图事实，全部通过后才替换 `graphResult`。
 * @param runtime 运行配置（meshlet 两道门）
 * @param capability 与早图共用的能力快照
 * @param registry 场景 registry（只读 MeshletSwitchOn 生效事实）
 * @param cullService 剔除服务（可空；非空也不拥有）
 * @param graphResult 早图产物，成功时原地替换为终图
 * @throw std::runtime_error 终图编译失败或图像 slot / 图事实不兼容
 */
void finalizeMeshletCullGraph(const RuntimeConfig& runtime, const RgCapability& capability,
	entt::registry& registry, const MeshletCullService* cullService,
	CompiledGraphResult& graphResult) {
	if (!meshletCullFinalGraphNeeded(runtime, registry, cullService))
		return;  // 门关 / 无项 / 无消费者：早图即终图（逐位不变的构造性保证）

	// 保留早图的全部图事实到核对之后（C1 消费的那些字段不能被终图悄悄改掉）。
	const bool earlyRtgiTrace = graphResult.rtgiTraceDecorated;
	const bool earlyDeferred = graphResult.deferredMode;
	const std::vector<std::string> earlyApplied = graphResult.appliedFeatures;
	const size_t earlyPassCount = graphResult.graph.passes.size();

	CompiledGraphResult finalResult = compileGraphOrThrow(
		configPath("render_graph.lua").c_str(), runtime, capability, /*includeMeshletCull=*/true,
		// 与早图同一份门/装载口径：终图重编也必须带上 Lua plan provider，否则 water/vfx
		// 的 pass 会在终图里静默消失（早图有、终图没有，而图像 slot 核对只看附件不看 pass）。
		loadPlanProviderOrThrow(runtime), graphResult.transmissionDecorated);

	// 硬判据：图像附件名→slot 必须逐项相同。终图只准追加 buffer 附件 + 图首 compute pass。
	if (const auto compat = checkImageSlotCompatibility(graphResult.graph, finalResult.graph);
		!compat.compatible)
		throw std::runtime_error(fmt::format(
			"S4b-3b 两段图编译不兼容——cull 终图不能改变早图的图像附件/slot：{}", compat.detail));
	// 附带断言：cull 不应改变任何既有图事实；只多一条图首 pass、两张 buffer 附件与
	// `meshlet_cull` 扩展应用项（其余特性应用序必须一致）。
	auto stableApplied = [](std::vector<std::string> ids) {
		ids.erase(std::remove(ids.begin(), ids.end(), std::string{"meshlet_cull"}),
			ids.end());
		std::ranges::sort(ids);
		return ids;
	};
	if (finalResult.rtgiTraceDecorated != earlyRtgiTrace || finalResult.deferredMode != earlyDeferred
		|| stableApplied(finalResult.appliedFeatures) != stableApplied(earlyApplied))
		throw std::runtime_error(
			"S4b-3b 两段图编译不兼容——cull 改变了 RTGI trace / deferred / 特性应用集");
	if (finalResult.graph.passes.size() != earlyPassCount + 1u)
		throw std::runtime_error(fmt::format(
			"S4b-3b 两段图编译不兼容——终图 pass 数 {} != 早图 {} + 1（只允许图首追加 cull pass）",
			finalResult.graph.passes.size(), earlyPassCount));

	if (auto* logger = KDXLogger::getInstance())
		logger->info("RenderGraph: meshlet_cull 已纳图（图首 bodyOwned compute pass，{} buffer 附件，"
		             "items={}）——早图图像 slot 核对通过，终图替换完成",
			finalResult.graph.attachments.size() - graphResult.graph.attachments.size(),
			cullService->itemCount());
	graphResult = std::move(finalResult);
}

}  // namespace Knodax
