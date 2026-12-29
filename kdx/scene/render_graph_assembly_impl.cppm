module;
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
import kdxfmt;

import render_graph_assembly;
import kdxstd;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_runtime_plan;
import offgraph_contract;
import offgraph_sync;  // syncUsageMasks：AS build→ray query 屏障掩码的唯一来源（见派生函数）；
                       // P3a2c2 起另有 图外写账本 / 附件↔边 表
import dynamic_render_graph;  // reconcileAttachmentSyncEdges：buffer 双声明缺边的唯一判据（账本复用，不重写）
import runtime_config;
import shadow_config;
import scene_data;  // kShadowMapSize / kShadowMapFormat / kActiveShadowCascades（base finalize 日志）
import pass_vocabulary;  // kRtaoState / kGtaoTraceState / kGtaoUpsampleState（图事实判据）
import kdxlogger;

namespace Knodax {

namespace {

/** 启动期回显特性解析（只读消费者；从 main:graph 原位搬来，日志内容/次序不变）。 */
void logFeatureResolution(const RgResolutionReport& resolution) {
	auto* logger = KDXLogger::getInstance();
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
	if (auto* logger = KDXLogger::getInstance())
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
		// 点光 EVSSM 的两枚图节点体只在启动装配期登记（图事实判据）⟹ 启动图里没有它们时，
		// 运行期切到 evssm/hybrid 会被 requiresResidency 干净拒绝，而不是重编译后缺条目。
		residency.set(RgResidencyKey::pointEvssmModule,
			std::ranges::any_of(activeFeatures, [](const std::string& id) {
				return id == "point_shadows.evssm" || id == "point_shadows.hybrid";
			}));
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
	if (auto* logger = KDXLogger::getInstance()) {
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

/** @return 目录申报的 `rtgi_tlas_refit` 是否写了某资源的某档写（工作项缺位 = false）。 */
bool refitDeclaresWrite(std::span<const RgOffGraphWorkDecl> offGraphWork,
	const std::string& resource, RgUsage usage) {
	const auto work = std::ranges::find_if(offGraphWork,
		[](const RgOffGraphWorkDecl& decl) { return decl.name == kWorkTlasRefit; });
	return work != offGraphWork.end()
		&& std::ranges::any_of(work->writes, [&](const RgOffGraphResourceUse& use) {
			return use.resource == resource && use.usage == usage;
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
 * 一个 AS 附件的图外写申报覆盖（P3a2c2；从 `planAccelerationStructureWrites` 拆出 = 认知
 * 复杂度红线，判据一条没挪）：账本行按资源名回答它期望哪种写（build / copy），逐行要求
 * `rtgi_tlas_refit` 申报；需要图内存屏障的行顺带派生一条 `RgExternalMemoryBarrier`。
 * 账本对该资源一行都没有 = 无从对账，同样拒绝。
 * @param att 目标 AS 附件
 * @param firstReader 图里第一个以 asRead 读它的 pass（屏障锚点）
 * @param offGraphWork 目录申报的图外工作
 * @param barriers 图内存屏障的输出（原地追加）
 * @return 空值 = 申报齐全；否则结构化拒绝
 */
std::expected<void, RgRefusal> checkAsWritesForAttachment(const RgAttachmentDesc& att,
	const RgPassDesc& firstReader, std::span<const RgOffGraphWorkDecl> offGraphWork,
	std::vector<RgExternalMemoryBarrier>& barriers) {
	bool anyLedgerRow = false;
	for (const RgOffGraphWriteCoverage& row : offGraphWriteCoverages()) {
		if (row.resource != att.name)
			continue;
		anyLedgerRow = true;
		if (!refitDeclaresWrite(offGraphWork, att.name, row.usage))
			return std::unexpected(RgRefusal{.code = RgRefusalCode::missingRole,
				.feature = "rtgi.dynamic_tlas", .anchor = att.name,
				.message = fmt::format("AS '{}' 有图内 asRead 读者，且 'rtgi.dynamic_tlas' 生效"
					"（逐帧 refit / previous ring 拷贝它），但图外申报 '{}' 的 writes 里没有 "
					"'{}/{}'（{}）（声明与图不一致；不做逐帧 refit 就关掉 dynamic_tlas，"
					"它会退回静态 resident）",
					att.name, kWorkTlasRefit, att.name, rgUsageName(row.usage),
					row.usage == RgUsage::asBuildWrite
						? "TLAS 构建/refit 写" : "previous ring 的 copy 写")});
		if (row.requiresGraphMemoryBarrier)
			barriers.push_back(asBuildToReadBarrier(att.name, firstReader.name));
	}
	if (!anyLedgerRow)
		return std::unexpected(RgRefusal{.code = RgRefusalCode::missingRole,
			.feature = "rtgi.dynamic_tlas", .anchor = att.name,
			.message = fmt::format("AS '{}' 在图里且有读者，但图外写账本"
				"（offGraphWriteCoverages）没有它的行 = 无从对账（给这个 AS 登记一行）",
				att.name)});
	return {};
}

/**
 * AS 写声明覆盖预言机 + 图内内存屏障派生（P3a2b 第一刀 → P3b 第一半；纯函数：不发命令、
 * 不碰设备）。
 *
 * 一次扫描、两个产物：
 *
 * **① 校验**（P3a2b，语义不变；P3a2c2 起按附件名泛化）：
 *  - 每个 `accelerationStructure` 附件至少有一个 `asRead` 图内读者。零读者 = 悬空声明：
 *    没人读它，既没有 barrier 可对账，也说不清它为什么在图里（拼错名字 / 删了消费者都长这样）
 *    ⟹ 拒绝，不静默。
 *  - 该 AS 有读者、且 `rtgi.dynamic_tlas` 生效时，`rtgi_tlas_refit` 申报必须写它——
 *    写哪种 usage 由**图外写账本**（`offGraphWriteCoverages`）按资源名回答：`scene_tlas` =
 *    `asBuildWrite`（构建/refit）、`scene_tlas_prev` = `asCopyWrite`（previous ring clone）。
 *    refit 每帧重建/拷贝它而申报不写 = 声明与图不一致。账本没有该资源的行 = 也无法对账，
 *    同样拒绝。`rtgi.dynamic_tlas` 不生效时（出厂默认）AS 是**静态 resident**：启动期在
 *    `RtAssembly` 里建好、图内只读，不要求图外写申报——合法形态，不是漏声明。
 *
 * **② 派生**（P3b 第一半）：refit 生效时，为每个被申报写的 AS 产一条
 * `RgExternalMemoryBarrier`，锚点 = `desc.passes` 里**第一个** `asRead` 读它的 pass。
 * build→ray query 这条的发射权已从 `RtAssembly` 切给图/执行器：消费者是图内 pass，锚点只有
 * 图知道。只有账本行 `requiresGraphMemoryBarrier` 的写（今天的 build 写）需要它；copy 写→读者
 * 那条夹在 copy 命令之后，仍归模块（`tlasCopyToCompute`）。掩码**不在这里重抄**——直接取
 * `OffGraphSync::syncUsageMasks` 的 `asBuildWrite` / `computeReadAs` 两档（唯一来源；本模块在
 * kdxscene，向下 import kdxgfx 合法，反向才是禁止的）。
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
		if (auto r = checkAsWritesForAttachment(att, *firstReader, offGraphWork, barriers); !r)
			return std::unexpected(std::move(r).error());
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
 * kdxscene，向下 import kdxgfx 合法）。
 *
 * 门关（`di.restir` 不生效）= 零条；灯 buffer 附件不在图里 = 零条（自定义图没这条边）。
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
		[](const std::string& id) { return id == "di.restir"; });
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
			.feature = "di.restir", .anchor = bufferName,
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
	bool rtgiTrace = false, rtgiDi = false, ssgi = false, diRaster = false;
	bool contact = false, point = false, ssr = false, velocity = false;
	bool taa = false, aoApply = false, water = false, transmission = false;
	bool bloom = false;
	bool materialDebug = false;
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
	return GraphFlags{.rtgiTrace = has("gi.realtime"), .rtgiDi = has("di.restir"),
		.ssgi = has("gi.ssgi"), .diRaster = has("di.raster"),
		.contact = has("contact_shadow.ss") || has("contact_shadow.rt"),
		// I2 Phase 1c：四档非 off 的点光阴影实现共用同一条 point_shadow pass / 资源；
		// 只认旧 id 会让新档「pass 落了图、应用侧却没建 RT/绑定」。
		.point = has("point_shadows.rt") || has("point_shadows.rt_ssp")
			|| has("point_shadows.evssm") || has("point_shadows.hybrid"),
		.ssr = has("ssr"), .velocity = has("velocity"),
		.taa = has("aa.taa"), .aoApply = has("ao_apply"), .water = has("water"),
		.transmission = has("material.transmission"), .bloom = has("bloom"),
		.materialDebug = has("diagnostics.material_debug")};
}

// ── P3a2c2：启动期 image / buffer / AS 期望账本 ────────────────────────────────────────────
// 分工：本账本数覆盖面 + 补「零使用 / 缺账本行」这两种别处没有的拒绝；AS 零读者、
// buffer 双声明缺边这两条已各有唯一拒绝点（planAccelerationStructureWrites /
// reconcileAttachmentSyncEdges），这里只复用/统计，不复制同一条错误。

/** 附件名在 pass 声明面上的引用次数（inputs 或 outputs 一侧）。 */
uint32_t countPassRefs(const RgGraphDesc& desc, const std::string& name, bool inputSide) {
	uint32_t n = 0;
	for (const RgPassDesc& pass : desc.passes) {
		const auto& refs = inputSide ? pass.inputs : pass.outputs;
		n += static_cast<uint32_t>(std::ranges::count(refs, name, &RgPassAttachment::attachment));
	}
	return n;
}

/** 编译产物里针对某 slot 计划的布局转换条数（buffer/AS 结构性恒 0）。 */
uint32_t countSlotTransitions(const CompiledRenderGraph& compiled, RgAttachmentSlot slot) {
	uint32_t n = 0;
	for (const RgPassPlan& pass : compiled.passes)
		n += static_cast<uint32_t>(
			std::ranges::count(pass.barriers, slot, &RgBarrierPlan::attachment));
	return n;
}

/** 图里有没有针对某 buffer 的图产屏障（P3b-BUF：copy→首个读者那条）。 */
bool hasGraphBufferBarrier(const CompiledRenderGraph& compiled, const std::string& name) {
	for (const RgPassPlan& pass : compiled.passes)
		for (const RgBufferBarrierPlan& barrier : pass.bufferBarriers)
			if (barrier.buffer == name)
				return true;
	return false;
}

/** 附件↔边 表里某附件的行（没有 = nullptr）。 */
const RgAttachmentSyncEdge* attachmentSyncRow(std::string_view name) {
	const auto rows = attachmentSyncEdges();
	const auto it = std::ranges::find(rows, name, &RgAttachmentSyncEdge::attachment);
	return it == rows.end() ? nullptr : &*it;
}

/** 图外写账本里按资源名找第一行（条目覆盖来源用；精确 (resource, usage) 匹配在
 *  `findOffGraphWriteCoverage`）。 */
const RgOffGraphWriteCoverage* firstCoverageRowFor(std::string_view resource) {
	for (const RgOffGraphWriteCoverage& row : offGraphWriteCoverages())
		if (row.resource == resource)
			return &row;
	return nullptr;
}

/** 账本拒绝统一构造（feature = 归属，anchor = 资源名）。 */
RgRefusal ledgerRefusal(std::string feature, std::string anchor, std::string message) {
	return RgRefusal{.code = RgRefusalCode::missingRole, .feature = std::move(feature),
		.anchor = std::move(anchor), .message = std::move(message)};
}

/**
 * 一条附件条目：逐资源计数 + 覆盖来源 + 该 kind 的拒绝面（只有 image 零使用在这里拒）。
 * @param entry   原地填的条目（resource / kind / resident / reserved 已给）
 * @param desc    图声明（pass 引用计数）
 * @param compiled 编译产物（barrier / buffer 屏障反查）
 * @param slot    附件在编译产物里的下标
 * @return 空值 = 通过；否则结构化拒绝
 */
std::expected<void, RgRefusal> fillLedgerEntry(RgBarrierLedgerEntry& entry,
	const RgGraphDesc& desc, const CompiledRenderGraph& compiled, RgAttachmentSlot slot) {
	entry.graphReaders = countPassRefs(desc, entry.resource, /*inputSide=*/true);
	entry.graphWriters = countPassRefs(desc, entry.resource, /*inputSide=*/false);
	entry.imageTransitions = countSlotTransitions(compiled, slot);
	switch (entry.kind) {
		case RgAttachmentKind::swapchain:
		case RgAttachmentKind::depth:
		case RgAttachmentKind::offscreen:
		case RgAttachmentKind::depthOffscreen:
			// reserved = S4.5 预规划占位：它进图就是为了让变体条目绑槽，当前档可能没有任何
			// pass 引用（编译期 warning 同样跳过它）⟹ 不误拒。非 reserved 的零使用 = 声明
			// 了却没人碰：既没有 barrier 可对账，也说不清它为什么在图里 ⟹ 拒。
			if (!entry.reserved && entry.graphReaders + entry.graphWriters == 0)
				return std::unexpected(ledgerRefusal("image attachment", entry.resource,
					fmt::format("image 附件 '{}' 在图里但没有任何 pass 引用（input/output）"
						"= 零使用的悬空声明（reserved 占位除外）；给消费者挂引用，或删掉它",
						entry.resource)));
			entry.coverage = entry.imageTransitions > 0 ? RgLedgerCoverage::graphPlan
				: RgLedgerCoverage::none;
			return {};
		case RgAttachmentKind::buffer:
			// 双声明缺边由 reconcileAttachmentSyncEdges 唯一判；这里只记覆盖来源。
			if (const RgAttachmentSyncEdge* row = attachmentSyncRow(entry.resource)) {
				entry.coverage = RgLedgerCoverage::edge;
				entry.coverageEdge = std::string{syncEdgeDesc(row->edge).name};
			} else if (hasGraphBufferBarrier(compiled, entry.resource))
				entry.coverage = RgLedgerCoverage::graphPlan;
			return {};
		case RgAttachmentKind::accelerationStructure:
			if (const RgOffGraphWriteCoverage* row = firstCoverageRowFor(entry.resource)) {
				entry.coverage = RgLedgerCoverage::edge;
				entry.coverageEdge = std::string{syncEdgeDesc(row->proveEdge).name};
			}
			return {};
	}
	return {};
}

/** 汇总从条目派生（不另记一份）；图外写两枚计数由 buildBarrierLedger 补。 */
void deriveLedgerSummary(RgBarrierLedger& ledger) {
	for (const RgBarrierLedgerEntry& entry : ledger.entries) {
		switch (entry.kind) {
			case RgAttachmentKind::swapchain:
			case RgAttachmentKind::depth:
			case RgAttachmentKind::offscreen:
			case RgAttachmentKind::depthOffscreen:
				++ledger.summary.imageAttachments;
				ledger.summary.imageTransitions += entry.imageTransitions;
				break;
			case RgAttachmentKind::buffer:
				++ledger.summary.bufferAttachments;
				if (entry.coverage == RgLedgerCoverage::edge)
					++ledger.summary.bufferEdgeCovered;
				break;
			case RgAttachmentKind::accelerationStructure:
				++ledger.summary.asAttachments;
				ledger.summary.asReaders += entry.graphReaders;
				break;
		}
	}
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
		compileFeatures(desc, context.catalog, effectiveState, context.capability, overrides, {},
			context.planProvider.get(),
			RgPointEvssmPlanPolicy{
				.maxLights = context.shadow.pointShadowPolicy.evssmMaxLights,
				.faceResolution = context.shadow.pointShadowPolicy.evssmFaceResolution});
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

	// P3a2c2：启动期期望账本（image / buffer / AS / 图外写）。失败 = 现有 RgRefusal 通道拒启动；
	// 成功打一条汇总 + 无覆盖声明的条目。assembleGraph 只跑在启动/编辑器事务上，不进帧循环。
	auto barrierLedger = buildBarrierLedger(*compiledGraph, desc, offGraphWork);
	if (!barrierLedger)
		return std::unexpected(std::move(barrierLedger).error());
	if (auto* logger = KDXLogger::getInstance()) {
		const RgBarrierLedgerSummary& s = barrierLedger->summary;
		logger->info("barrier ledger: images={} transitions={} / buffers={} edgeCovered={} / "
			"AS={} readers={} / offgraphWrites={} covered={}",
			s.imageAttachments, s.imageTransitions, s.bufferAttachments, s.bufferEdgeCovered,
			s.asAttachments, s.asReaders, s.offGraphWrites, s.offGraphWriteCovered);
		for (const RgBarrierLedgerEntry& e : barrierLedger->entries)
			if (e.coverage == RgLedgerCoverage::none && !e.reserved)
				logger->info("barrier ledger: no coverage declared for '{}' (kind={} resident={} "
					"readers={} writers={} transitions={})", e.resource, kindName(e.kind),
					e.resident, e.graphReaders, e.graphWriters, e.imageTransitions);
	}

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
	out.diRasterDecorated = flags.diRaster;
	// 共享 Hi-Z 金字塔落图事实（与 Renderer 帧末同步门同一个图事实表达式）。
	out.hiZDecorated = graphHasPassState(out.graph.passes, RgPassKind::compute, kHiZState);
	// AO 单生产者槽的两条互斥实现：判据直接取**实际图形态**（pass state），不靠实现 id
	// 推导——`ao.gtao` 落的是 `gtao_trace`/`gtao_upsample`，绝不能把 `rtaoDecorated` 置真
	// （那会让装配层误建 RTAO 条目并强制 TLAS 蕴含判点）。
	out.rtaoDecorated = graphHasPassState(out.graph.passes, RgPassKind::drawLight, kRtaoState);
	out.gtaoDecorated = graphHasPassState(out.graph.passes, RgPassKind::compute, kGtaoTraceState)
		|| graphHasPassState(out.graph.passes, RgPassKind::drawLight, kGtaoUpsampleState);
	// SSGI（`gi.ssgi`）：图事实取 `applied` 的实现 id（与目录 `gi` 槽互斥单选同源）。
	out.ssgiDecorated = flags.ssgi;
	out.contactShadowDecorated = flags.contact;
	out.pointShadowDecorated = flags.point;
	out.waterDecorated = flags.water;
	out.bloomDecorated = flags.bloom;
	out.transmissionDecorated = flags.transmission;
	out.materialDebugDecorated = flags.materialDebug;
	return out;
}

std::span<const RgOffGraphWriteCoverage> offGraphWriteCoverages() {
	// 表行 = 「这条写申报靠哪条模块边证明」。边本身已存在（不许为账本新增边）：
	// build 后紧跟 clone（tlasBuildToCopy）、clone 后 copy→compute（tlasCopyToCompute）。
	static constexpr std::array<RgOffGraphWriteCoverage, 2> kRows{{
		{.resource = kSceneTlasResourceName, .usage = RgUsage::asBuildWrite,
			.proveEdge = RgSyncEdgeId::tlasBuildToCopy, .requiresGraphMemoryBarrier = true},
		{.resource = kSceneTlasPrevResourceName, .usage = RgUsage::asCopyWrite,
			.proveEdge = RgSyncEdgeId::tlasCopyToCompute, .requiresGraphMemoryBarrier = false},
	}};
	return kRows;
}

const RgOffGraphWriteCoverage* findOffGraphWriteCoverage(std::string_view resource, RgUsage usage) {
	for (const RgOffGraphWriteCoverage& row : offGraphWriteCoverages())
		if (row.resource == resource && row.usage == usage)
			return &row;
	return nullptr;
}

std::expected<RgBarrierLedger, RgRefusal> buildBarrierLedger(
	const CompiledRenderGraph& compiled, const RgGraphDesc& desc,
	std::span<const RgOffGraphWorkDecl> offGraphWork) {
	if (compiled.attachments.size() != desc.attachments.size())
		return std::unexpected(ledgerRefusal("barrier ledger", "",
			fmt::format("编译产物附件数 {} 与图声明附件数 {} 不一致（两者必须同源同序）",
				compiled.attachments.size(), desc.attachments.size())));
	// buffer 双声明缺边的判据只有一份（dynamic_render_graph 的对账），这里复用不重写。
	if (auto r = reconcileAttachmentSyncEdges(desc); !r)
		return std::unexpected(ledgerRefusal("buffer attachment", "",
			fmt::format("图内 buffer 共享与附件↔边 表对不上：{}", r.error().describe())));
	RgBarrierLedger ledger;
	ledger.entries.reserve(desc.attachments.size());
	for (size_t i = 0; i < desc.attachments.size(); ++i) {
		const RgAttachmentDesc& att = desc.attachments[i];
		RgBarrierLedgerEntry entry{.resource = att.name, .kind = att.kind,
			.resident = att.resident, .reserved = att.reserved};
		if (auto r = fillLedgerEntry(entry, desc, compiled, static_cast<RgAttachmentSlot>(i)); !r)
			return std::unexpected(std::move(r).error());
		ledger.entries.push_back(std::move(entry));
	}
	for (const RgOffGraphWorkDecl& work : offGraphWork)
		for (const RgOffGraphResourceUse& write : work.writes) {
			++ledger.summary.offGraphWrites;
			if (!findOffGraphWriteCoverage(write.resource, write.usage))
				return std::unexpected(ledgerRefusal(work.name, write.resource,
					fmt::format("图外工作项 '{}' 申报了写 '{}/{}'，但图外写账本"
						"（offGraphWriteCoverages）没有这一行 = 没有证明边可对账"
						"（加行并让模块发那条边，或删掉这条写申报）",
						work.name, write.resource, rgUsageName(write.usage))));
			++ledger.summary.offGraphWriteCovered;
		}
	deriveLedgerSummary(ledger);
	return ledger;
}

}  // namespace Knodax
