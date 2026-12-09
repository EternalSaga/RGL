module;
#include <fmt/format.h>
/**
 * render_graph_assembly:impl —— 启动期图组装的纯实现（从 main:graph 搬来，行为逐字等价）。
 *
 * 缝见主接口头注：本单元只吃值、吐图与报告，不碰 registry / 设备 / 窗口。
 * 搬移保持三条硬契约：① 落图次序（shadow 基础图 → compileFeatures（含 picking / highlight，
 * §7 T8/T9b）→ 变体 state → compileRenderGraph）；
 * ② 失败一律拒启动，不降级为 warn；
 * ③ 图事实布尔从 `applied` 取，不从配置意图重算。
 * 🔴 ①的次序判据：highlight 的图位置 = 目录 `before` 五枚 + `after` picking，由
 * `checkAdoptionOrder`/拓扑序承担（不再有「配方必须先在装配层算」那条手写次序）；picking 的
 * 图位置同样由 `planDiagnosticsPicking` 的锚点（首个 opaque + depthWrite 的 drawMesh pass）决定。
 */
module render_graph_assembly:impl;

import render_graph_assembly;
import rlstd;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_runtime_plan;
import offgraph_contract;
import offgraph_sync;  // syncUsageMasks：AS build→ray query 屏障掩码的唯一来源（见派生函数）
import runtime_config;
import shadow_config;
import scene_data;  // kShadowMapSize / kShadowMapFormat / kActiveShadowCascades（base finalize 日志）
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

/**
 * base 图 finalize（不是装饰、不是可开关特性，长程计划 §3「无条件 base 图」）：
 * reserved 附件 + 无条件 shadow 段。shadow 永远在图里（光照片条目无条件把阴影图的描述槽
 * 烘进去，缺图/缺布局链 = 开关时采样报 VVL），可开关的是**渲染侧**的投影体清单
 * （`configs/shadow.lua` 的 mode），不是图构造。
 */
void finalizeBaseGraph(RgGraphDesc& desc) {
	appendReservedAttachments(desc);
	buildShadowBasePasses(desc, kShadowMapSize);
	if (auto* logger = RLLogger::getInstance())
		logger->info("shadow: base finalize depth-only 阴影 pass（{}² {}，{} 级；投影体清单由 "
			"shadow.lua 的 mode 门控（形态表 drawAtlas），mode = \"none\" 时段内零 draw = 画面逐位不变）",
			kShadowMapSize, kShadowMapFormat, kActiveShadowCascades);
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

/** @return desc 里第一个以 `asRead` 读某 AS 的 pass；没有读者 = nullptr。 */
const RgPassDesc* firstAsReadPass(const RgGraphDesc& desc, const std::string& asName) {
	for (const RgPassDesc& pass : desc.passes)
		for (const RgPassAttachment& in : pass.inputs)
			if (in.attachment == asName && in.usage == RgUsage::asRead)
				return &pass;
	return nullptr;
}

/** @return 目录申报的 `rtgi_tlas_refit` 是否写了某 AS 的 `asBuildWrite`（工作项缺位 = false）。 */
bool refitDeclaresAsWrite(std::span<const RgOffGraphWorkDecl> offGraphWork,
	const std::string& asName) {
	const auto work = std::ranges::find_if(offGraphWork,
		[](const RgOffGraphWorkDecl& decl) { return decl.name == kWorkTlasRefit; });
	return work != offGraphWork.end()
		&& std::ranges::any_of(work->writes, [&](const RgOffGraphResourceUse& use) {
			return use.resource == asName && use.usage == RgUsage::asBuildWrite;
		});
}

/**
 * build→ray query 那条外部内存屏障：锚点 = 首个读者 pass，掩码**直接取**
 * `OffGraphSync::syncUsageMasks` 的 `asBuildWrite` → `computeReadAs` 两档（唯一来源）。
 */
RgExternalMemoryBarrier asBuildToReadBarrier(const std::string& asName,
	std::string_view readerPass) {
	const RgSyncMasks build = syncUsageMasks(RgSyncUsage::asBuildWrite);
	const RgSyncMasks read = syncUsageMasks(RgSyncUsage::computeReadAs);
	return RgExternalMemoryBarrier{
		.beforePass = std::string{readerPass},
		.plan = RgMemoryBarrierPlan{
			.srcStage = build.stage,
			.srcAccess = build.access,
			.dstStage = read.stage,
			.dstAccess = read.access,
			.reason = fmt::format(
				"AS build→ray query: '{}/asBuildWrite' → 首个 asRead 读者 '{}'",
				asName, readerPass),
		}};
}

/**
 * AS 写声明覆盖预言机 + 图内内存屏障派生（P3a2b 第一刀 → P3b 第一半；纯函数：不发命令、
 * 不碰设备）。
 *
 * 一次扫描、两个产物：
 *
 * **① 校验**（P3a2b，语义不变）：
 *  - 每个 `accelerationStructure` 附件至少有一个 `asRead` 图内读者。零读者 = 悬空声明：
 *    没人读它，既没有 barrier 可对账，也说不清它为什么在图里（拼错名字 / 删了消费者都长这样）
 *    ⟹ 拒绝，不静默。
 *  - 该 AS 有读者、且 `rtgi.dynamic_tlas` 生效时，`rtgi_tlas_refit` 申报必须写它
 *    （`asBuildWrite`）。refit 每帧重建它而申报不写 = 声明与图不一致。
 *    `rtgi.dynamic_tlas` 不生效时（出厂默认）AS 是**静态 resident**：启动期在 `RtAssembly`
 *    里建好、图内只读，不要求图外写申报——合法形态，不是漏声明。
 *
 * **② 派生**（P3b 第一半）：refit 生效时，为每个被申报写的 AS 产一条
 * `RgExternalMemoryBarrier`，锚点 = `desc.passes` 里**第一个** `asRead` 读它的 pass。
 * build→ray query 这条的发射权已从 `RtAssembly` 切给图/执行器：消费者是图内 pass，锚点只有
 * 图知道。掩码**不在这里重抄**——直接取 `OffGraphSync::syncUsageMasks` 的
 * `asBuildWrite` / `computeReadAs` 两档（唯一来源；本模块在 rlscene，向下 import rlgfx 合法，
 * 反向才是禁止的）。
 *
 * 为什么校验与派生同一函数：两者要的恰好是同一次扫描（读者是谁、申报写没写）。拆成两个函数
 * 会出现「检查说行、派生却找到 0 个读者」这种只有一半信息的状态，而那种状态正是要防的。
 *
 * 🔴 只覆盖 AS 写这一格；buffer/image/AS 的完整期望账本是 P3a2c。
 *
 * @param desc 终图声明（featureCompile 之后、compileRenderGraph 之前）
 * @param offGraphWork 目录声明的图外工作（不按 active 过滤，与装配产物同源）
 * @param activeFeatures 本次解析的生效特性 id
 * @return 交给 compileRenderGraph 的外部内存屏障（静态 AS 档 = 空）；失败 = 结构化拒绝
 *         （anchor = AS 名，消息点名缺的是哪一边）
 */
std::expected<std::vector<RgExternalMemoryBarrier>, RgRefusal> planAccelerationStructureWrites(
	const RgGraphDesc& desc, std::span<const RgOffGraphWorkDecl> offGraphWork,
	std::span<const std::string> activeFeatures) {
	const bool refitActive = std::ranges::any_of(activeFeatures,
		[](const std::string& id) { return id == "rtgi.dynamic_tlas"; });
	std::vector<RgExternalMemoryBarrier> barriers;
	for (const RgAttachmentDesc& att : desc.attachments) {
		if (att.kind != RgAttachmentKind::accelerationStructure)
			continue;
		const RgPassDesc* firstReader = firstAsReadPass(desc, att.name);
		if (firstReader == nullptr)
			return std::unexpected(RgRefusal{.code = RgRefusalCode::missingRole,
				.feature = att.name, .anchor = att.name,
				.message = fmt::format("AS 附件 '{}' 已声明，但图里没有任何 pass 以 asRead 读它"
					"（声明了却没人读 = 悬空声明；给消费者加 asRead 输入，或删掉这枚附件）",
					att.name)});
		if (!refitActive)
			continue;  // 静态 resident AS：启动期建好、图内只读，不产帧内屏障（见函数头 ①）
		if (!refitDeclaresAsWrite(offGraphWork, att.name))
			return std::unexpected(RgRefusal{.code = RgRefusalCode::missingRole,
				.feature = "rtgi.dynamic_tlas", .anchor = att.name,
				.message = fmt::format("AS '{}' 有图内 asRead 读者，且 'rtgi.dynamic_tlas' 生效"
					"（逐帧 refit 重建它），但图外申报 '{}' 的 writes 里没有 '{}/asBuildWrite'"
					"（声明与图不一致；不做逐帧 refit 就关掉 dynamic_tlas，它会退回静态 resident）",
					att.name, kWorkTlasRefit, att.name)});
		barriers.push_back(asBuildToReadBarrier(att.name, firstReader->name));
	}
	return barriers;
}

/** @return desc 里第一个以 `storageRead` 读某 buffer 的 pass；没有读者 = nullptr。 */
const RgPassDesc* firstStorageReadPass(const RgGraphDesc& desc, const std::string& bufferName) {
	for (const RgPassDesc& pass : desc.passes)
		for (const RgPassAttachment& in : pass.inputs)
			if (in.attachment == bufferName && in.usage == RgUsage::storageRead)
				return &pass;
	return nullptr;
}

/**
 * DI 灯 buffer 的 **copy→shader read** 屏障派生（P3b-BUF 第一刀；纯函数，不发命令、不碰设备）。
 *
 * 这条边的生产者 = 帧首 `Resources::recordDiLightCopy` 的 `vkCmdCopyBuffer`（图外、pass 循环
 * 之前），消费者 = 图内第一个 `storageRead` 读 `di_light_buffer` 的 pass。锚点只有图知道
 *（pass 是特性装饰器插的），所以发射权从模块切给图/执行器。
 *
 * 🔴 **pre barrier 不搬**：上一帧 DI 读者 → 本帧 copy 的那条跨越帧边界，图看不到上一帧的
 * 读者，仍由模块在 copy 前发。本函数只负责 copy 之后的写→读。
 *
 * 掩码**不在这里重抄**：直接取 `OffGraphSync::syncUsageMasks` 的 `transferWrite` 与
 * `graphicsRead` / `computeRead` 两档（与模块被切走前那条 post barrier 逐位相同；本模块在
 * rlscene，向下 import rlgfx 合法）。
 *
 * 门关（`rtgi.di` 不生效）= 零条；灯 buffer 附件不在图里 = 零条（自定义图没这条边）。
 * 附件在而没有任何 `storageRead` 读者 = 拒绝：灯表拷进去却没人读，屏障无处可挂，
 * 静默跳过只会留下一个偶发数据竞争。
 *
 * @param desc 终图声明（featureCompile 之后、compileRenderGraph 之前）
 * @param activeFeatures 本次解析的生效特性 id
 * @return 交给 compileRenderGraph 的外部 buffer 屏障（门关 = 空）；失败 = 结构化拒绝
 */
std::expected<std::vector<RgExternalBufferBarrier>, RgRefusal> planDiLightBufferBarrier(
	const RgGraphDesc& desc, std::span<const std::string> activeFeatures) {
	const bool diActive = std::ranges::any_of(activeFeatures,
		[](const std::string& id) { return id == "rtgi.di"; });
	if (!diActive)
		return std::vector<RgExternalBufferBarrier>{};
	const std::string bufferName{kDiLightBufferResourceName};
	const bool attached = std::ranges::any_of(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == bufferName; });
	if (!attached)
		return std::vector<RgExternalBufferBarrier>{};
	const RgPassDesc* reader = firstStorageReadPass(desc, bufferName);
	if (reader == nullptr)
		return std::unexpected(RgRefusal{.code = RgRefusalCode::missingRole,
			.feature = "rtgi.di", .anchor = bufferName,
			.message = fmt::format("DI 灯 buffer '{}' 已进图，但没有任何 pass 以 storageRead 读它"
				"（copy→shader read 的屏障没有锚点可挂；给 DI pass 补读边，或把附件摘掉）",
				bufferName)});
	const RgSyncMasks copyWrite = syncUsageMasks(RgSyncUsage::transferWrite);
	const RgSyncMasks gfxRead = syncUsageMasks(RgSyncUsage::graphicsRead);
	const RgSyncMasks csRead = syncUsageMasks(RgSyncUsage::computeRead);
	return std::vector<RgExternalBufferBarrier>{RgExternalBufferBarrier{
		.beforePass = reader->name,
		.plan = RgBufferBarrierPlan{
			.buffer = bufferName,
			.srcStage = copyWrite.stage,
			.srcAccess = copyWrite.access,
			.dstStage = gfxRead.stage | csRead.stage,
			.dstAccess = gfxRead.access | csRead.access,
			.reason = fmt::format(
				"DI lights copy→shader read: '{}/transferWrite' → 首个 storageRead 读者 '{}'",
				bufferName, reader->name),
		}}};
}

/** highlight 装饰失败的完整启动文案已随旧配方退场（T9b）：highlight 现在由 compileFeatures
 *  落图，拒绝走特性层 `RgRefusal`（main:graph 把它翻成启动文案）。 */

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
	finalizeBaseGraph(desc);
	RgGraphState effectiveState = state;
	if (!includeMeshletCull)
		suppressMeshletCullForEarlyGraph(effectiveState);

	RgFeatureCompileResult featureCompile =
		compileFeatures(desc, context.catalog, effectiveState, context.capability, overrides);
	logFeatureResolution(featureCompile.resolution);
	if (featureCompile.refusal.refused())
		return std::unexpected(featureCompile.refusal);
	desc = featureCompile.desc;
	const RgResidency residency = applyRuntimeVariantStates(desc,
		featureCompile.resolution.activeFeatures, context.diagnosticsPicking);

	// P3a2b 第一刀 + P3b 第一半：AS 写声明的覆盖预言机与图内屏障派生（帧末半边在
	// Renderer::offGraphEndFrame）。放在 compileRenderGraph 之前：声明与图不自洽时先给
	// 结构化拒绝，不让它漂成编译错误；派生出的屏障随图编译进 pass 计划。
	std::vector<RgOffGraphWorkDecl> offGraphWork = offGraphWorkDecls(context.catalog);
	auto externalMemoryBarriers = planAccelerationStructureWrites(desc, offGraphWork,
		featureCompile.resolution.activeFeatures);
	if (!externalMemoryBarriers)
		return std::unexpected(std::move(externalMemoryBarriers.error()));
	// P3b-BUF 第一刀：DI 灯 buffer 的 copy→shader read 屏障（锚点 = 首个 storageRead 读者）。
	// 与上面同一条时机（编译图之前派生、随图编译进 pass 计划）；门关 = 零条。
	auto externalBufferBarriers = planDiLightBufferBarrier(desc,
		featureCompile.resolution.activeFeatures);
	if (!externalBufferBarriers)
		return std::unexpected(std::move(externalBufferBarriers.error()));

	const GraphFlags flags = flagsFromApplied(featureCompile.applied);
	auto compiledGraph = compileRenderGraph(desc, featureCompile.externalConsumers,
		*externalMemoryBarriers, *externalBufferBarriers);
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
	out.highlightPlan = std::move(featureCompile.highlightPlan);
	out.offGraphWork = std::move(offGraphWork);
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
