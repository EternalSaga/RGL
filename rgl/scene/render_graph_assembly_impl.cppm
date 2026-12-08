module;
#include <fmt/format.h>
/**
 * render_graph_assembly:impl —— 启动期图组装的纯实现（从 main:graph 搬来，行为逐字等价）。
 *
 * 缝见主接口头注：本单元只吃值、吐图与报告，不碰 registry / 设备 / 窗口。
 * 搬移保持三条硬契约：① 落图次序（highlight 的可逆配方 → shadow 基础图 →
 * compileFeatures（含 picking，§7 T8 起不再原位 adopt）→ 变体 state → compileRenderGraph）；
 * ② 失败一律拒启动，不降级为 warn；
 * ③ 图事实布尔从 `applied` 取，不从配置意图重算。
 * 🔴 ①里两件事别混：**adoption 次序**只对「插到哪条 pass 附近」承重（highlight 必须在链特性
 * 之前算配方，见下面那条注释）；**picking 的图位置不靠次序**，由 `planDiagnosticsPicking` 的
 * 锚点（首个 opaque + depthWrite 的 drawMesh pass）决定。
 */
module render_graph_assembly:impl;

import render_graph_assembly;
import rlstd;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_runtime_plan;
import offgraph_contract;
import runtime_config;
import shadow_config;
import scene_data;  // kShadowMapSize / kShadowMapFormat / kActiveShadowCascades（装饰日志）
import rllogger;

namespace RGL {

namespace {

/** 启动期回显特性解析（只读消费者；从 main:graph 原位搬来，日志内容/次序不变）。 */
void logFeatureResolution(const RgResolutionReport& resolution) {
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	for (const auto& entry : resolution.resolutions)
		logger->info("graph feature: {} -> {}（{}，{}）", entry.intentSlot,
			entry.implementation.empty() ? "unavailable" : entry.implementation,
			switchCostName(entry.switchCost),
			entry.status == RgResolutionStatus::resolved
				? "resolved" : refusalCodeName(entry.refusal.code));
}

/**
 * 早图里把 `meshlet_cull` 关掉（builtinIntent 按配置请求了它，但早图只服务 C1，
 * 剔除服务/items 要等 C1 之后才建）。改的是意图快照副本，不碰配置单例。
 */
void suppressMeshletCullForEarlyGraph(RgGraphState& state) {
	for (auto& feature : state.orthogonal)
		if (feature.id == "meshlet_cull")
			feature.enabled = false;
}

/** reserved 附件按资源表固定顺序进 base（同名同形状已被 base 声明则跳过）。 */
void appendReservedAttachments(RgGraphDesc& desc) {
	const RgRuntimeResourcePlan runtimePlan = builtinRuntimeResourcePlan();
	for (const auto& reserved : runtimePlan.attachments) {
		const bool exists = std::ranges::any_of(desc.attachments,
			[&](const RgAttachmentDesc& a) { return a.name == reserved.desc.name; });
		if (!exists)
			desc.attachments.push_back(reserved.desc);
	}
}

/** 当前装配的常驻快照（S4.5a-1/a-2 的规则原样搬来；不读全局配置）。 */
RgResidency residencyFor(bool deferredChains, std::span<const std::string> activeFeatures,
	bool pickingService) {
	RgResidency residency;
	// deferred 图事实由调用方从 desc.passes 判（activeFeatures 里没有 "light" 这枚 id）。
	if (deferredChains) {
		residency.set(RgResidencyKey::taaChain);
		residency.set(RgResidencyKey::ssrChain);
		residency.set(RgResidencyKey::aoApply);
		residency.set(RgResidencyKey::velocity);
		residency.set(RgResidencyKey::contactShadow);
		residency.set(RgResidencyKey::pointShadow);
		residency.set(RgResidencyKey::shadowVariants);
		residency.set(RgResidencyKey::izb,
			std::ranges::any_of(activeFeatures,
				[](const std::string& id) { return id == "shadow.izb"; }));
		residency.set(RgResidencyKey::evssmModule,
			std::ranges::any_of(activeFeatures,
				[](const std::string& id) { return id == "shadow.evssm"; }));
	}
	residency.set(RgResidencyKey::pickingService, pickingService);
	return residency;
}

/**
 * 按当前生效特性 + 常驻资源把 fullscreen pass 的 state 指到变体条目。
 * 只改 state，不改拓扑；自定义图没有 deferred light 时回落基础 state。
 * 🔴 顺手把**同一份**常驻快照交出去（S5b 第一刀）：以前这里算完就丢，装配产物里没有它，
 * 服务只能拿到一份现算的假快照。规则仍只有 `residencyFor` 一条，本函数不自造第二份。
 * @return 本次装配的常驻快照（应用侧还会补上它看不见的 tlas / fsr 等事实）
 */
[[nodiscard]] RgResidency applyRuntimeVariantStates(RgGraphDesc& desc,
	std::span<const std::string> activeFeatures, bool pickingService) {
	const bool deferredChains = std::ranges::any_of(desc.passes,
		[](const RgPassDesc& pass) { return pass.state == "light"; });
	RgResidency residency;
	if (deferredChains)
		residency = residencyFor(true, activeFeatures, pickingService);
	residency.set(RgResidencyKey::pickingService, pickingService);
	const RgVariantSelections selections = selectVariantStates(activeFeatures, residency);
	applyVariantStates(desc, selections);
	if (auto* logger = RLLogger::getInstance()) {
		if (selections.tonemap != "tonemap" || selections.taa != "taa"
			|| selections.aoApply != "ao_apply" || selections.light != "light"
			|| selections.contactShadow != "contact_shadow"
			|| selections.pointShadow != "point_shadow")
			logger->info("S4.5 条目变体：tonemap={} / taa={} / ao_apply={} / light={} / "
				"contact={} / point={}",
				selections.tonemap, selections.taa, selections.aoApply, selections.light,
				selections.contactShadow, selections.pointShadow);
	}
	return residency;
}

/** highlight 装饰失败的完整启动文案（折进 RgRefusal，启动包装层直接抛）。 */
RgRefusal decorationRefused() {
	return RgRefusal{.code = RgRefusalCode::missingRole,
		.feature = "diagnostics.picking = true",
		.anchor = "decoration",
		.message = "diagnostics.picking = true 已请求，但本图接不了它 ⟹ 启动失败（不降级：静默跳过 = 本次运行没有"
			"该能力，而画面照出、compile 也不报错）。未命中的判据：planHighlightDecoration 判不适用 = 图里没有「首个 sampleRead 场景色"
			"附件」的 pass（高亮要插在它之前、写同一张色附件叠加），或其前无 depth 写者可借；自定义 blit 上屏图 = 无色消费者"
			"。修法：删掉 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 diagnostics.lua 的 picking = false。"};
}

/** 编译失败的完整启动文案（同上；`describe()` 保持原样）。 */
template <class E>
RgRefusal compileRefused(const E& error) {
	return RgRefusal{.code = RgRefusalCode::compileFailed,
		.feature = "render graph compile",
		.anchor = "compile",
		.message = fmt::format("render graph compile failed: {}", error.describe())};
}

/** 随图事实布尔：只从 `applied` 读，不与配置意图重算（原 compileGraphOrThrow 的口径）。 */
struct GraphFlags {
	bool rtgiTrace = false, rtgiDi = false, rtao = false;
	bool contact = false, point = false, ssr = false, velocity = false;
	bool taa = false, aoApply = false;
};

/**
 * 从实际应用序取图事实布尔（不读配置意图）。
 * @param applied compileFeatures 的应用序（实现 id）
 * @return 九枚装饰标志
 */
GraphFlags flagsFromApplied(const std::vector<std::string>& applied) {
	const auto has = [&](std::string_view id) {
		return std::ranges::any_of(applied,
			[&](const std::string& appliedId) { return appliedId == id; });
	};
	return GraphFlags{.rtgiTrace = has("gi.realtime"), .rtgiDi = has("rtgi.di"),
		.rtao = has("ao.rtao"), .contact = has("contact_shadow.ss") || has("contact_shadow.rt"),
		.point = has("point_shadows.rt"), .ssr = has("ssr"), .velocity = has("velocity"),
		.taa = has("aa.taa"), .aoApply = has("ao_apply")};
}

}  // namespace

std::expected<RgGraphAssemblyResult, RgRefusal> assembleGraph(
	const RgGraphAssemblyContext& context, const RgGraphState& state, bool includeMeshletCull,
	std::span<const RgResolutionOverride> overrides) {
	RgGraphDesc desc = context.baseDesc;
	appendReservedAttachments(desc);
	RgGraphState effectiveState = state;
	if (!includeMeshletCull)
		suppressMeshletCullForEarlyGraph(effectiveState);

	// picking 与链上特性同批由 compileFeatures 落图（§7 T8：原位 adopt + skip 已删）。
	// 🔴 但 highlight 的**配方**必须仍在 compileFeatures 之前：`planHighlightDecoration` 锚的是
	// 「写 swapchain 且采色」那个 pass，链特性（taa / ssr / ao_apply）落图后会把它的色输入改走
	// `taa_out` 之类 ⟹ 配方虽不落链上 pass、算出来的插入点与借的 depth 却已错档。
	RgHighlightPlan highlightPlan = planHighlightDecoration(desc);
	if (context.diagnosticsPicking && !applyHighlightPlan(desc, highlightPlan))
		return std::unexpected(decorationRefused());

	// 阴影 pass 无条件装饰（depth-only 条目恒烘阴影图描述槽，图里必须有这张图）。
	decorateShadowPass(desc, kShadowMapSize);
	if (auto* logger = RLLogger::getInstance())
		logger->info("shadow: 已装饰 depth-only 阴影 pass（{}² {}，{} 级；投影体清单由 "
			"shadow.lua 的 mode 门控（形态表 drawAtlas），mode = \"none\" 时段内零 draw = 画面逐位不变）",
			kShadowMapSize, kShadowMapFormat, kActiveShadowCascades);

	const RgFeatureCompileResult featureCompile =
		compileFeatures(desc, context.catalog, effectiveState, context.capability, overrides);
	logFeatureResolution(featureCompile.resolution);
	if (featureCompile.refusal.refused())
		return std::unexpected(featureCompile.refusal);
	desc = featureCompile.desc;
	const RgResidency residency = applyRuntimeVariantStates(desc,
		featureCompile.resolution.activeFeatures, context.diagnosticsPicking);

	const GraphFlags flags = flagsFromApplied(featureCompile.applied);
	auto compiledGraph = compileRenderGraph(desc, featureCompile.externalConsumers);
	if (!compiledGraph)
		return std::unexpected(compileRefused(compiledGraph.error()));

	RgProvenance provenance = featureCompile.provenance;
	annotateReservedProvenance(provenance, builtinRuntimeResourcePlan(), context.catalog,
		featureCompile.resolution);
	RgGraphAssemblyResult out;
	out.graph = std::move(*compiledGraph);
	out.desc = std::move(desc);
	out.resolution = featureCompile.resolution;
	out.report = featureCompile.report;
	out.provenance = std::move(provenance);
	out.residency = residency;
	out.applied = featureCompile.applied;
	out.externalConsumers = featureCompile.externalConsumers;
	out.highlightPlan = std::move(highlightPlan);
	out.offGraphWork = offGraphWorkDecls(context.catalog);
	out.deferredMode = graphHasDeferredLight(out.graph.passes);
	out.taaDecorated = flags.taa;
	out.velocityDecorated = flags.velocity;
	out.aoApplyDecorated = flags.aoApply;
	out.ssrDecorated = flags.ssr;
	out.rtgiTraceDecorated = flags.rtgiTrace;
	out.rtgiDiDecorated = flags.rtgiDi;
	out.rtaoDecorated = flags.rtao;
	out.contactShadowDecorated = flags.contact;
	out.pointShadowDecorated = flags.point;
	return out;
}

}  // namespace RGL
