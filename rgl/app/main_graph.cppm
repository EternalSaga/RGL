module;
#include <fmt/format.h>

// 入口模块 main 的分区实现单元（module main:graph;）——**渲染图这一族在启动期的薄包装**。
//
// 【S5a 第一刀：组装搬家】原先本单元从 load render_graph.lua 到 compileRenderGraph 的整条链
// 已搬进 rlscene 的 `render_graph_assembly`（纯函数 `assembleGraph`）。本单元现在只回答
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

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import render_graph;              // renderGraphSelfCheck / CompiledRenderGraph / 资源名注册表
import render_graph_config;       // loadRenderGraphConfig（configs/render_graph.lua → RgGraphDesc）
import render_graph_assembly;     // S5a：纯图组装（base + 意图 + 能力 → 图与报告）
import render_graph_features;     // builtinFeatureCatalog / builtinIntent / RgRefusal
import render_graph_feature_compiler;  // RgPlanProvider（W2b：外部 Lua plan）
import lua_plan_provider;         // LuaPlanProvider（W2b：水面 plan 的生产实现）
import vk_resources;              // diLightBufferBytes（DI 灯 buffer 的注册字节数，owner = Resources）
import runtime_config;            // RuntimeConfig（四枚图形态开关的唯一来源）
import shadow_config;             // shadowConfig()（装配期唯一读全局阴影配置的地方）
import diagnostics;               // diagnostics().picking（进程级注入）
import rllogger;

namespace RGL {

/** 渲染图编译器自检（失败项逐条日志；false = 启动期报错退出）。 */
bool checkRenderGraphSelfCheck() {
	auto failures = renderGraphSelfCheck();
	if (failures.empty())
		return true;
	auto* logger = RLLogger::getInstance();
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
 * 注册表进程级、幂等 ⟹ 运行期编辑器重编译吃同一份。
 */
void registerGraphResourceNames() {
	registerAccelerationStructure(kSceneTlasResourceName);
	registerAccelerationStructure(kSceneTlasPrevResourceName);
	registerBufferAttachment(kDiLightBufferResourceName, [] { return diLightBufferBytes(); });
}

/**
 * W2b：按 runtime 的 water 门装载 Lua plan provider（`rgl/data/water_plan.lua`）。
 * 门关 = 返回空（不读脚本）；门开但装载失败 = 返回空 + error。
 * @param runtime 运行配置（只读 water.enabled）
 * @param error 失败消息
 * @return provider（可能为空）
 */
std::shared_ptr<const RgPlanProvider> loadWaterPlanProvider(const RuntimeConfig& runtime,
	std::string& error) {
	error.clear();
	if (!runtime.water.enabled)
		return {};
#ifdef RGL_SOURCE_ROOT
	const std::string path = std::string{RGL_SOURCE_ROOT} + "/data/water_plan.lua";
#else
	const std::string path = "data/water_plan.lua";  // 打包态：CWD = build/rgl，由 RglRuntimeAssets 拷贝
#endif
	auto provider = std::make_shared<LuaPlanProvider>();
	if (!provider->load("water", path, error))
		return {};
	return provider;
}

/**
 * W2b：装配版本——water 门开而脚本装载失败 = 抛启动错误（不回落 C++ plan）。
 * @param runtime 运行配置
 * @return provider（门关时为空）
 */
std::shared_ptr<const RgPlanProvider> loadWaterPlanProviderOrThrow(const RuntimeConfig& runtime) {
	std::string error;
	auto provider = loadWaterPlanProvider(runtime, error);
	if (runtime.water.enabled && !provider)
		throw std::runtime_error("water.enabled=true 但 Lua plan 装载失败：" + error);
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
	std::shared_ptr<const RgPlanProvider> planProvider) {
	auto graphConfig = loadRenderGraphConfig(path);
	if (!graphConfig)
		throw std::runtime_error(graphConfig.error().describe());

	RgGraphAssemblyContext context;
	context.baseDesc = std::move(*graphConfig);
	context.catalog = builtinFeatureCatalog();
	context.capability = capability;
	context.runtime = runtime;
	context.shadow = shadowConfig();
	context.diagnosticsPicking = diagnostics().picking;
	context.planProvider = std::move(planProvider);
	const RgGraphState featureState =
		builtinIntent(runtime, context.shadow, context.diagnosticsPicking);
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
	if (auto* logger = RLLogger::getInstance())
		logger->info("RenderGraph: {} attachments / {} passes compiled",
			a.graph.attachments.size(), a.graph.passes.size());
	// S5a 第三刀：在 move `a.desc` 之前把**同一次组装**的七枚事实拷进 seed——服务基线复用
	// 这一份，不再为建服务跑第二遍 assembleGraph。context 是本函数局部量，move 进去；
	// featureState 是 const，拷贝；其余五枚在下面的整体构造 move a.desc 之前拷出。
	// S5b 第一刀：末位 residency 是装配层真正建好的常驻快照（应用侧在 assembleBackEnd 后补齐）。
	RgGraphServiceSeed seed{std::move(context), featureState, a.desc, a.resolution, a.report,
		a.provenance, a.residency, {}};
	return CompiledGraphResult{std::move(a.graph), std::move(a.desc), a.deferredMode,
		a.taaDecorated, a.velocityDecorated, a.aoApplyDecorated, a.ssrDecorated,
		a.waterDecorated, a.rtgiTraceDecorated, a.rtgiDiDecorated, a.rtaoDecorated,
		a.contactShadowDecorated, a.pointShadowDecorated, std::move(a.highlightPlan),
		std::move(a.offGraphWork),
		std::move(seed)};
}
}  // namespace RGL
