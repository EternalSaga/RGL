module;

// 入口模块 main 的分区实现单元（module main:graph;）——**渲染图这一族在启动期的薄包装**。
//
// 【S5a 第一刀：组装搬家】原先本单元从 load render_graph.lua 到 compileRenderGraph 的整条链
// 已搬进 kdxscene 的 `render_graph_assembly`（纯函数 `assembleGraph`）。本单元现在只回答
// "**进程启动怎么把配置变成图产物**"：加载配置 → 造纯值 context → builtinIntent → 调纯组装
// → 把 RgGraphAssemblyResult 逐字段映射到 CompiledGraphResult → 把结构化拒绝转成启动期异常。
// 缝 = 生命周期阶段 + 副作用边界：这里读全局配置/诊断单例并抛异常，新模块只读值快照、吐图。
//
// 🔴 启动期硬失败契约（债-129 S3-C）随组装一起搬了，但**语义不变**：任何图错误 / 任何
// 「配置请求了本图接不了的能力」都是 `std::runtime_error` 拒启动，没有一处留 warn。
// 包装层只负责把 `RgRefusal` 翻回原文案：`featureRefused` 格式给特性层拒绝，
// `anchor == "compile"` 的那枚直接抛预写好的完整文案。
//
// 🔴 落图次序是判据而不是风格：shadow 无条件、其余特性（含 picking / highlight，§7 T8/T9b）
// 由目录 after/before 排序、变体 state 在 compileRenderGraph 之前——
// 全在 `assembleGraph` 里保持原序，本文件不再重复实现。
//
// 可见性同姊妹分区：声明在 main.cppm（export），定义在本单元（不带 export）。
module main:graph;
import kdxfmt;
import :contract_common;
import :contract_assets;
import :contract_graph_types;
import :contract_graph;

import kdxstd;
import render_graph;              // renderGraphSelfCheck / CompiledRenderGraph / 资源名注册表
import render_graph_config;       // loadRenderGraphConfig（configs/render_graph.lua → RgGraphDesc）
import render_graph_assembly;     // S5a：纯图组装（base + 意图 + 能力 → 图与报告）
import render_graph_features;     // builtinFeatureCatalog / builtinIntent / RgRefusal
import render_graph_feature_compiler;  // RgPlanProvider（W2b：外部 Lua plan）
import pass_vocabulary;           // kVfxSimState（VFX 落图事实的判据常量）
import lua_plan_provider;         // LuaPlanProvider（W2b：水面 plan 的生产实现）
import vk_resources;              // diLightBufferBytesFor / diTileLightBufferBytesFor（owner = Resources）
import vfx_graph_contracts;       // registerVfxGraphResources（VFX buffer 附件的唯一登记口径）
import runtime_config;            // RuntimeConfig（四枚图形态开关的唯一来源）
import shadow_config;             // shadowConfig()（装配期唯一读全局阴影配置的地方）
import diagnostics;               // diagnostics().picking（进程级注入）
import gate_lint;  // 门组合自检（runGateLint，早图阶段的一部分）
import vk_device;  // DeviceContext（门组合自检的能力事实）
import izb_service;  // registerIzbGraphAttachments（IZB buffer 附件的唯一登记口径）
import kdxlogger;

namespace Knodax {

/** 渲染图编译器自检（失败项逐条日志；false = 启动期报错退出）。 */
bool checkRenderGraphSelfCheck() {
	auto failures = renderGraphSelfCheck();
	if (failures.empty())
		return true;
	auto* logger = KDXLogger::getInstance();
	for (const auto& f : failures)
		if (logger) logger->error("RenderGraph self-check: {}", f);
	return false;
}

/**
 * 特性层（S1）启动失败：把 `RgRefusal` 原样带进异常，不让消息退化成一句“图不支持”。
 * 判据 = `refusal.code`（结构化拒绝码），修法 = `refusal.message`（计划函数给的人话）。
 * @param requested 配置键/能力与请求值（如 `velocity`）
 * @param refusal 计划的拒绝
 * @return 只为能被 `throw` 用
 */
std::runtime_error featureRefused(std::string_view requested, const RgRefusal& refusal) {
	return std::runtime_error(fmt::format("{} 已请求，但特性计划拒绝落图 ⟹ 启动失败（不降级）。"
		"拒绝码 = {}，特性 = {}，锚点 = {}。{}", requested, refusalCodeName(refusal.code),
		refusal.feature, refusal.anchor, refusal.message));
}

/**
 * 编译图之前的跨模块资源名注册（声明与理由见 main.cppm）。
 *
 * 三个名字全是「图按名认识、句柄归 owner」的声明面：
 *  - `scene_tlas` / `scene_tlas_prev`：owner = `RtAssembly`（主 TLAS 与 2 槽 previous ring）；
 *    previous ring 只在 `rtgi.dynamic_tlas` 时分配，但**名字注册与 ring 是否已建无关**。
 *  - DI 灯 buffer：owner = `Resources`，字节数取 `diLightBufferBytes()`（与门无关；门关时
 *    这个注册无人引用，无害）。
 *  - 光栅直接光 Tiled 剔除列表 `di_tile_lights`：owner = `Resources`，字节数 =
 *    `diTileBufferWordCount(renderExtent) × sizeof(DiTileWord)`（图内 buffer 档 plan-only）。
 *  - IZB 的 head/nodes/mask：owner = `IzbService`，字节数公式在 `izb_shadow` 接口。首编译
 *    之前必须已注册（`shadow.izb` 的 plan 会把它们声明成图附件）；resize 后由服务同名
 *    替换。门关时无人引用，无害。
 *  - VFX 的粒子池 / 生成指令 / emitter 参数 / 曲线 LUT：owner = 下一批的 GPU 粒子池，
 *    容量与字节数公式在 `vfx_graph_contracts`（图侧只登记名字与字节数，句柄由 owner 注册）。
 *    门关时无人引用，无害。
 * 注册表进程级、幂等 ⟹ 运行期编辑器重编译吃同一份。
 * @param lightCapacity 前向灯容量（DI 灯 buffer 字节数）
 * @param renderExtent  渲染网格（IZB nodes/mask 字节数；extent 漂移由 IzbService 重注册）
 */
void registerGraphResourceNames(uint32_t lightCapacity, vk::Extent2D renderExtent) {
	registerAccelerationStructure(kSceneTlasResourceName);
	registerAccelerationStructure(kSceneTlasPrevResourceName);
	registerBufferAttachment(kDiLightBufferResourceName,
		[lightCapacity] { return diLightBufferBytesFor(lightCapacity); });
	// 光栅直接光 Tiled 剔除：di.tile_lights 归 Resources 持有（图内 di_tile_cull 写、light/
	// transparent 读；buffer 档 plan-only），字节数公式住 vk_resources:di_tile（与 ensure 同源）。
	registerBufferAttachment(kDiTileBufferResourceName,
		[renderExtent] { return diTileLightBufferBytesFor(renderExtent); });
	registerIzbGraphAttachments(renderExtent, shadowConfig().izbGrid);
	registerVfxGraphResources();
	// 阶段 3B-1：自家上采样可训练参数缓冲（buffer 档；尺寸 = 生成契约 sizeof，owner = upscale_own）。
	registerUpscaleParamBufferAttachment();
}

/**
 * 门组合自检（gate_lint 批 §3-C，git:docs/archive/gate_lint_plan.md）：启动期跑一次全量表。
 * 门在进程内不可变（setDiagnostics 全仓仅此一处运行期调用）→ 结论对全程权威。
 * 时序契约 = compileGraphOrThrow 之后（要图事实）、GPU 大对象装配之前（findings
 * 早于一切渲染日志，先于问题现场）。lint **不阻止启动**（诊断门不该让程序起不来）。
 * （自 main:impl 搬入：它是早图编译阶段的一部分，与 compileEarlyGraph 同生共死。）
 * @param runtime runtime.lua 产物（headless 消费前提 + meshlet 块生效值，债-106）
 * @param device 设备上下文（staticGraphicsIndirect 能力事实）
 * @param graphResult 编译图产物（passes = 图事实；2026-10-18 刀② 起 lint 只吃图事实）
 */
void runGateLint(const RuntimeConfig& runtime, const DeviceContext& device,
	const CompiledGraphResult& graphResult) {
	GateEnv gateEnv;
	gateEnv.headless = runtime.headless;
	gateEnv.staticGraphicsIndirect = device.getDgcSupport().staticGraphicsIndirect;
	// device fault 的 masked 上报是否**真的启用了**（探测事实，fault_poll 的生效前置）
	gateEnv.deviceFaultMasked = device.getDeviceFaultSupport().reportMasked;
	gateEnv.printfBufferSet = printfBufferEnabled();  // 债-140 A2 自证的生效前置（口径在 diagnostics）
	// 三份配置各带一份出厂默认（第二份 = 「只报偏离出厂值的门」的比对基准）；
	// shadow 侧与 diagnostics 侧同为「启动期单例」口径（loadAllConfigs 已回灌），
	// runtime 侧的基准 = `RuntimeConfig{}`（meshlet 块出厂态 assets + shadow_lod = 5，债-106）。
	const auto findings = lintDiagnosticsGates(diagnostics(), DiagnosticsConfig{},
		shadowConfig(), ShadowConfig{}, runtime, RuntimeConfig{},
		graphResult.graph.passes, gateEnv);
	const uint32_t errors = logGateFindings(findings);
	if (auto* logger = KDXLogger::getInstance())
		logger->info("gate_lint: {} findings ({} error)", findings.size(), errors);
}

/**
 * 早图编译的装配段（runEngine 的一个生命周期阶段）：资源名注册 → Lua plan provider →
 * `compileGraphOrThrow`（早图，不含 cull pass）→ 门组合自检。
 *
 * 为什么收成一步：main() 顶在 120 代码行上限（AGENTS 红线），P2b 的透射判据与资产前移让这段
 * 变成一个完整的阶段；先例 = main:startup 的各 phase helper。定义在 main:graph = 「启动期
 * 渲染图这一族」，与 compileGraphOrThrow 的包装层同处。
 * @param runtime 运行配置（water/vfx 门 + 图形态开关）
 * @param capability 设备/装配能力快照
 * @param device 设备上下文（门组合自检的事实来源）
 * @param assets 已上传资产（P2b：透射自动激活判据来自它）
 * @param renderExtent 渲染网格（IZB buffer 附件启动期登记；resize 后由 IzbService 重注册）
 * @return 早图产物；任何图错误 = 抛 std::runtime_error（语义同 compileGraphOrThrow）
 */
CompiledGraphResult compileEarlyGraph(const RuntimeConfig& runtime,
	const RgCapability& capability, DeviceContext& device, const UploadedAssets& assets,
	uint32_t lightCapacity, vk::Extent2D renderExtent, vk::Extent2D outputExtent,
	bool trainingActive, bool trainingTemporalLoss) {
	registerGraphResourceNames(lightCapacity, renderExtent);
	// 阶段 3B-2a/阶段 4 切片 2：训练图的 buffer 附件字节数在首编译之前登记（门关 = 不登记）；
	// 输出分辨率 = 上屏 extent（GT 帧／loss/dL 全与它同尺寸）；velocity 缓冲 = render 网格。
	if (trainingActive)
		registerTrainingGraphAttachments(outputExtent, renderExtent);
	// 生产 plan 走 Lua。全部门关 = provider 为空（不读脚本）；任一门开但脚本装载失败 =
	// 拒启动，不回落 C++（一个特性只能有一个 plan owner）。
	auto planProvider = loadPlanProviderOrThrow(runtime, trainingActive);
	auto graphResult = compileGraphOrThrow(configPath("render_graph.lua").c_str(), runtime,
		capability, /*includeMeshletCull=*/false, std::move(planProvider),
		sceneNeedsTransmission(assets), trainingActive, trainingTemporalLoss);
	runGateLint(runtime, device, graphResult);
	return graphResult;
}

/**
 * 按 runtime 的门装载 Lua plan provider（各自 `data/plans/<feature>_plan.lua`）：
 * water / vfx（`water.enabled` / `vfx.enabled`）+ 自家上采样前向（`aa == fsr` → `aa.fsr`，
 * 阶段 3A 起生产 owner = `upscale_own_plan.lua`）。
 *
 * 一个 provider 持多台 host（一个 feature 一台，D 批已支持）；全部门关 = 返回空
 * （不读脚本）。任一门开而装载失败 = 返回空 + error 点名 feature 与路径（调用方拒启动）。
 * @param runtime 运行配置（只读 water.enabled / vfx.enabled / aa）
 * @param error 失败消息（多枚失败时逐条累积）
 * @return provider（全部门关或任一失败时为空）
 */
std::shared_ptr<const RgPlanProvider> loadPlanProvider(const RuntimeConfig& runtime,
	std::string& error, bool trainingActive) {
	error.clear();
	const bool upscaleOwn = runtime.aa == AaMode::fsr;
	// 阶段 3B-2a：训练图特性只在训练子系统声明且训练模式激活、且 `aa.fsr` 生效时装载
	// 它的 Lua plan owner（`upscale_train_plan.lua`）；门关 = 不读脚本。
	const bool trainingPlan = upscaleOwn && trainingActive;
	if (!runtime.water.enabled && !runtime.vfx.enabled && !upscaleOwn && !trainingPlan)
		return {};
	auto provider = std::make_shared<LuaPlanProvider>();
	const auto loadOne = [&](std::string_view feature, std::string_view file) {
		std::string one;
		if (provider->load(feature, luaPlanScriptPath(file), one))
			return true;
		if (!error.empty())
			error += "；";
		error += std::string{feature} + " (" + luaPlanScriptPath(file) + "): " + one;
		return false;
	};
	bool ok = true;
	if (upscaleOwn)
		ok = loadOne("aa.fsr", "upscale_own_plan.lua") && ok;
	if (trainingPlan)
		ok = loadOne("upscale.train", "upscale_train_plan.lua") && ok;
	if (runtime.water.enabled)
		ok = loadOne("water", "water_plan.lua") && ok;
	if (runtime.vfx.enabled)
		ok = loadOne("vfx", "vfx_plan.lua") && ok;
	return ok ? provider : nullptr;
}

/**
 * 装配版本：任一特性门开而脚本装载失败 = 抛启动错误（不回落 C++ plan）。
 * @param runtime 运行配置
 * @return provider（全部门关时为空）
 */
std::shared_ptr<const RgPlanProvider> loadPlanProviderOrThrow(const RuntimeConfig& runtime,
	bool trainingActive) {
	std::string error;
	auto provider = loadPlanProvider(runtime, error, trainingActive);
	const bool upscaleOwn = runtime.aa == AaMode::fsr;
	const bool trainingPlan = upscaleOwn && trainingActive;
	if ((runtime.water.enabled || runtime.vfx.enabled || upscaleOwn || trainingPlan) && !provider)
		throw std::runtime_error(
			"water/vfx/aa.fsr/upscale.train 特性门已开，但 Lua plan 装载失败：" + error);
	return provider;
}

/**
 * 启动期图组装薄包装：load config → 纯值 context → builtinIntent → assembleGraph →
 * 逐字段映射到 CompiledGraphResult。图规模日志留在这里（纯组装不认识"启动日志"）。
 * @param path   render_graph.lua 的路径（调用点给 `configPath(...)`）
 * @param runtime 已解析的 runtime 配置（四枚开关的唯一来源）
 * @param capability 设备/装配能力快照
 * @param includeMeshletCull 终图标志（早图 false / 终图 true）
 * @param planProvider 可选外部 plan provider（W2b：Lua plan；随 context 进 seed 保活）
 * @return 编译图 + 各装饰是否落图；任何拒绝都抛与搬前同形态的 std::runtime_error
 */
CompiledGraphResult compileGraphOrThrow(const char* path, const RuntimeConfig& runtime,
	const RgCapability& capability, bool includeMeshletCull,
	std::shared_ptr<const RgPlanProvider> planProvider, bool sceneHasTransmission,
	bool trainingActive, bool trainingTemporalLoss) {
	// 显式选路（preset / graph）：空表/缺文件/旧 attachments/passes 数据表 = 启动期报错。
	auto selection = loadRenderGraphConfig(path);
	if (!selection)
		throw std::runtime_error(selection.error().describe());

	RgGraphAssemblyContext context;
	// base 图源 = Lua base/stylized provider（每次 assembleGraph 按 state.preset 重新求值；
	// 不缓存启动拷贝，失败 = 结构化拒绝，不回落 C++ oracle 图）。
	context.basePlanProvider = std::make_shared<LuaBasePlanProvider>();
	context.catalog = builtinFeatureCatalog();
	context.capability = capability;
	context.runtime = runtime;
	context.shadow = shadowConfig();
	context.diagnosticsPicking = diagnostics().picking;
	context.diagnosticsMaterialDebug = diagnostics().materialDebug != MaterialDebugView::off;
	context.planProvider = std::move(planProvider);
	const RgGraphState featureState =
		builtinIntent(runtime, context.shadow, context.diagnosticsPicking,
			sceneHasTransmission, context.diagnosticsMaterialDebug, trainingActive,
			trainingTemporalLoss, selection->key());
	auto assembled = assembleGraph(context, featureState, includeMeshletCull, {});
	if (!assembled) {
		const RgRefusal& refusal = assembled.error();
		if (refusal.anchor == "compile")
			throw std::runtime_error(refusal.message);  // 完整文案已在纯组装里写好
		// 恢复搬前的 requested 标签。picking/highlight 都由 compileFeatures 落图、共用同一个门，
		// 拒绝文案里的 feature 是各自 plan 的 id（`diagnostics.picking` /
		// `diagnostics.highlight`），启动文案统一写成配置口径的 `diagnostics.picking = true`，
		// 与搬前逐字相同。
		const std::string_view requested =
			refusal.feature == "diagnostics.picking" || refusal.feature == "diagnostics.highlight"
			? "diagnostics.picking = true" : "render graph features";
		throw featureRefused(requested, refusal);
	}

	RgGraphAssemblyResult& a = *assembled;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("RenderGraph: {} attachments / {} passes compiled",
			a.graph.attachments.size(), a.graph.passes.size());
	// 目录的 base 名字来自本次实际求值的 base desc：连同 context 一起进 seed（服务只读面
	// `/graph/catalog` 与 provenance 同源；不在服务里另抄 oracle 名单）。
	context.catalog = std::move(a.catalog);
	// S5a 第三刀：在 move `a.desc` 之前把**同一次组装**的七枚事实拷进 seed——服务基线复用
	// 这一份，不再为建服务跑第二遍 assembleGraph。context 是本函数局部量，move 进去；
	// featureState 是 const，拷贝；其余五枚在下面的整体构造 move a.desc 之前拷出。
	// S5b 第一刀：末位 residency 是装配层真正建好的常驻快照（应用侧在 assembleBackEnd 后补齐）。
	RgGraphServiceSeed seed{std::move(context), featureState, a.desc, a.resolution, a.report,
		a.provenance, a.residency, {}};
	// 先读图事实再 move：聚合初始化按声明序求值，`std::move(a.graph)` 在前会把 passes 搬空。
	const bool vfxDecorated = graphHasPassState(a.graph.passes, RgPassKind::compute,
		kVfxSimState);
	return CompiledGraphResult{std::move(a.graph), std::move(a.desc), a.deferredMode,
		a.taaDecorated, a.velocityDecorated, a.aoApplyDecorated, a.ssrDecorated,
		a.waterDecorated, a.bloomDecorated, vfxDecorated, a.transmissionDecorated,
		a.materialDebugDecorated, a.trainingDecorated,
		a.rtgiTraceDecorated,
		a.rtgiDiDecorated,
		a.diRasterDecorated,
		a.hiZDecorated,
		a.rtaoDecorated, a.gtaoDecorated, a.ssgiDecorated, a.contactShadowDecorated,
		a.pointShadowDecorated,
		std::move(a.highlightPlan), std::move(a.offGraphWork), std::move(seed)};
}
}  // namespace Knodax
