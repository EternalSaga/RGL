module;
#include <fmt/format.h>

// 入口模块 main 的分区实现单元（module main:graph;）——**渲染意图图这一族**：读
// configs/render_graph.lua → 按配置请求的能力装饰图 → compileRenderGraph 出可执行图。
//
// 【为什么从 main:impl 拆出来】main:impl 已顶在「单文件代码行 ≤ 500」上限（实测 499/500），
// 而它里面 `main()` 一个函数就占 120 行（上限也是 120）——**下一个启动步骤已经加不进去了**。
// 上限不是要绕的，是要找缝的。缝在这里：这一族回答的是"**这张渲染图长什么样**"（配置 →
// 装饰 → 编译），而 main:impl 剩下的部分回答的是"**进程怎么从零活起来**"（配置加载 → 建窗 →
// registry context → RAII 对象声明序 → 帧循环）。判据是**输入输出**：本单元的每个函数要么吃
// `RgGraphDesc&`（图描述本体）要么吐 `CompiledGraphResult`，**一次都不碰 registry、不碰设备、
// 不碰窗口**；main:impl 侧则反过来。缝在类型上，不是按行数切的。
//
// 🔴 本单元带着一条**启动期硬失败契约**（债-129 S3-C）：任何装饰 / 特性计划失败出口
//   （picking / highlight 在本单元的 compileGraphOrThrow 内；其余已迁移特性——含 RTGI
//   trace/DI——统一在特性层 `compileFeatures` 的 plan/ops 拒绝出口）全部是「配置请求了该
//   能力而本图接不了 ⟹ 抛 std::runtime_error 拒启动」，没有一处留 warn。理由与逐条未命中
//   判据 → decorationRefused / featureRefused 的注释。搬动这条链时**别把任何一格改回 warn**：
//   装饰器返回 false 的图 compileRenderGraph 照样编得过（能力没落图不是布局错误），warn +
//   继续跑 = 「配了能力却静默拿到出厂图」，而画面照出、smoke 也照绿。
//
// 🔴 装饰**次序**是判据而不是风格：已迁移特性的顺序由目录的 after/before 决定（`compileFeatures`
//   拓扑排序，见 `render_graph_features_catalog.cppm` 各条目）；picking / highlight / shadow 仍按
//   本文件调用序。挪错序的形态是"图合法、布局合法、像素静默错"，目录次序 + `checkAdoptionOrder`
//   把它从不可观测变成可观测失败（拒启动）。
//
// 可见性同姊妹分区：声明在 main.cppm（export），定义在本单元（不带 export）。
module main:graph;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import render_graph;
import render_graph_config;  // loadRenderGraphConfig（configs/render_graph.lua → RgGraphDesc）
import runtime_config;  // RuntimeConfig（四个图形态开关的唯一来源）
import render_graph_features;  // builtinFeatureCatalog / builtinIntent / resolve（S1 特性层）
import render_graph_feature_compiler;  // adoptFeature / adoptIntentSlot（S1 plan/ops）
import offgraph_contract;  // RgOffGraphWorkDecl（S4a：图外申报随编译产物带出）
import shadow_config;   // shadowConfig() / activeShadowFormPlan()（接触阴影的门：configs/shadow.lua 顶层 contact_shadow）
import scene_data;      // kActiveShadowCascades（阴影装饰日志的级联数读数）
import diagnostics;     // diagnostics().picking（object_id / highlight 装饰门）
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

/** 渲染图配置加载 + compileRenderGraph（校验 + barrier 布局链推导，错误抛 std::runtime_error）+ deferredMode 求值。
 *  Phase 10 批 10.5：diagnostics.picking（默认关）= 编译前 decoratePickingPass 装饰
 *  object_id pass（D10 编译图期门控——默认关不调用 = 图逐位同 diff0）。
 *  🔴 债-129 S3-C：六个装饰失败出口（本函数内的 picking / highlight，与三枚 decorateXxxOrThrow
 *  包装层里的 ssr / velocity / taa / ao_apply）全部改成「抛 std::runtime_error 拒启动」，
 *  与 compile 本身同一形态，没有一处留 warn。 */
/**
 * 「配置请求了该能力，而本图接不了它」的启动失败异常（债-129 S3-C：warn → **拒启动**）。
 *
 * 为什么必须抛而不能留 warn：装饰器返回 false 的图 `compileRenderGraph` **照样编得过**——能力没
 * 落图不是布局错误（实测：offscreen 变体 + aa="taa" 插不出 taa pass，图能编能画、TAA 零效果），
 * 所以 S3-A 那招「删 skip 让 compile 接手」在这一格拿不到收益。而 warn + 继续跑 = 「配了能力却
 * 静默拿到出厂图」= 本债的病本体（§项目哲学 4）。抛出与 compile 失败同一条路：main 的 catch 打
 * 「错误: {}」并返回 -1 ⟹ smoke 的「引擎非零退出必须 FAIL」直接吃到（工具侧不必再钉文案）。
 * 消息三段 = ①哪枚配置键 ②**具体哪条判据**没命中（判据函数名，不是"图形态不支持"）③怎么修。
 * @param capability 配置键/能力与请求值（如 `ssr.enabled = true`）
 * @param why 未命中的判据本体（装饰器里那条 `return false` 的判据名 + 它的语义）
 * @param fix 怎么改配置才起得来（换 variant / 关该能力）
 * @return 只为能被 `throw` 用（调用点 `throw decorationRefused(…)`，永不返回正常值）
 */
std::runtime_error decorationRefused(std::string_view capability, std::string_view why, std::string_view fix) {
	return std::runtime_error(fmt::format("{} 已请求，但本图接不了它 ⟹ 启动失败（不降级：静默跳过 = 本次运行没有"
		"该能力，而画面照出、compile 也不报错）。未命中的判据：{}。修法：{}。", capability, why, fix));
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

// velocity / velocity_skinned 的图装饰已迁到特性层（S1）：两枚都带 plan，由
// `compileFeatures` 按目录的 after/before 排序落图。旧 `decorateVelocityPass` 仍留在
// render_graph 供等价性测试对拍，退场时机 = S2b 删旧链。

// ao_apply / taa / ssr / rtao / contact_shadow / point_shadows 的图装饰已迁到特性层
// （S1a / S2a）：全部由 `compileFeatures` 一次落图。旧装饰器仍留在 render_graph 供等价性
// 测试对拍，退场时机 = S2b 删旧链。

// S3c：RTGI trace / DI 的门裁决（`computeFeatureActivation`）与落图次序（目录 after/before
// + `compileFeatures`）都在特性层；main 不再手写蕴含检查，也不再指定两链的插入位置。

// `ao.mode = "rtao"` 的图装饰已迁到特性层（S2a）：语义槽 `ao` 的 `ao.rtao` 实现带 plan，
// 落图走 `adoptIntentSlot("ao")`。旧 `applyRtaoChannel` 仍留在 render_graph 供等价性测试对拍。

// contact_shadow / point_shadows 的图装饰已迁到特性层（S1）：两者都是 `builtinIntent` 里的
// 语义槽（off/screen/ray、off/ray），由 `compileFeatures` 统一落图。旧
// `decorateContactShadowPass` / `decoratePointShadowPass` 仍留在 render_graph 供等价性测试对拍，
// 退场时机 = S2 删旧链。

/**
 * 启动期回显特性解析（只读消费者）：组当前项 = 配置推导，面板/检视器 S5 再接管同一个 service。
 * @param resolution 解析报告
 */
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
 * S4b-3b：早图里把 `meshlet_cull` 这枚正交特性关掉（builtinIntent 按配置请求了它，但早图
 * 只服务 C1，而剔除服务/items 要等 C1 之后才建）。这里改的是**意图快照的副本**——纯值操作，
 * 不改配置单例；终图调用不进本函数，于是同一份配置在两个阶段解析出不同的图形态。
 * @param state 刚由 builtinIntent 算出的意图（原地改这一枚 feature）
 */
void suppressMeshletCullForEarlyGraph(RgGraphState& state) {
	for (auto& feature : state.orthogonal)
		if (feature.id == "meshlet_cull")
			feature.enabled = false;
}

/**
 * 加载 configs/render_graph.lua + `compileRenderGraph`（校验 + barrier 布局链推导）+
 * 按**图事实**求值 `deferredMode`（2026-10-18 刀②：原按配置层 variant，那枚枚举已删——
 * 装配路径消费图事实 `graphHasDeferredLight`，自定义图手写 light pass 也照样拿到装配）。
 *
 * 四个图形态开关全部由 `RuntimeConfig` 派生（`aaWantsTaa()` / `velocityField` / `aaWantsFsr()` /
 * `ssr.enabled`）——**单一真相源在 runtime_config**，调用点不逐项推导，省行也防漏传。
 *
 * 🔴 **失败即起不来**（债-129 S3-C，2026-10-17）：任何图错误**或任何「配置请求了本图接不了的能力」**
 * 都抛 `std::runtime_error`，由 `main` 的 catch 打 `错误: {}` 并返回 -1。后者取代了此前六个
 * 「warn + 继续启动」出口——静默跳过 = 本次运行没有该能力而画面照出，且 compile 不报错（图是**合法**
 * 的，只是没接线），正是本债的病。各出口的未命中判据见 picking / highlight 装饰点与
 * `compileFeatures` 的拒绝消息。
 *
 * @param path   render_graph.lua 的路径（调用点给 `configPath(...)`）
 * @param runtime 已解析的 runtime 配置（四个开关的唯一来源）
 * @param capability 设备/装配能力快照（特性 resolver 用；本函数不读设备）
 * @return 编译图 + 各装饰是否落图（`CompiledGraphResult`；抛异常时调用方拿不到它）
 */
CompiledGraphResult compileGraphOrThrow(const char* path, const RuntimeConfig& runtime,
	const RgCapability& capability, bool includeMeshletCull) {
	// 图形态开关的单一真相源仍是 RuntimeConfig：`builtinIntent` 把它们折成语义档，
	// 本函数不再逐项推导 bool（迁移后由 `compileFeatures` 从意图重算）。
	auto graphConfig = loadRenderGraphConfig(path);
	if (!graphConfig)
		throw std::runtime_error(graphConfig.error().describe());
	RgGraphDesc desc = std::move(*graphConfig);

	// S1 特性层：目录 → 艺术意图 → 解析报告。已迁移特性统一由 `compileFeatures` 按目录
	// 拓扑序一次落图（含 RTGI trace/DI）；highlight / shadow 仍走各自的图装饰点。
	// 解析报告进启动日志（组当前项 = 配置推导；面板/检视器 S5 再接管同一个 service）。
	// 解析是纯函数，且能力快照来自装配层（不在这里读设备）。
	const RgFeatureCatalog featureCatalog = builtinFeatureCatalog();
	// 诊断开关是进程级注入（不落盘），但图内归属/报告需要它进 state 的两枚正交项。
	const RgGraphState featureState = builtinIntent(runtime, shadowConfig(), diagnostics().picking);
	// S4b-3b 两段编译：早图（C1 用）不含 cull pass；终图才让这枚特性参与 compileFeatures。
	// 早图保持存活到 main 的 slot 兼容核对通过（核对之前绝不 move/覆盖）。
	RgGraphState effectiveState = featureState;
	if (!includeMeshletCull)
		suppressMeshletCullForEarlyGraph(effectiveState);
	// S1b：早取一份只读解析报告，只为下面 picking 的原位 adopt；compileFeatures 内部仍会
	// 再 resolve 一次（纯函数、同输入同结果，可接受）。
	const RgResolutionReport featureResolution = resolve(effectiveState, featureCatalog, capability);
	// 🔴 债-129 S3-C：装饰失败**不再出声了事**，改成抛 std::runtime_error 拒启动（与下面
	// compileRenderGraph 失败同一形态、同一层级——都在启动期、都不进帧循环）。理由：装饰器返回
	// false 的图 compile **照样编得过**（能力没落图不是布局错误），warn + 继续跑 = 配了能力却静默
	// 拿到出厂图 = 本债的病本体。消息必须点名「哪个配置键 / 哪条锚点判据没命中 / 怎么修」，
	// 让「为什么没插进去」不用读代码（旧 warn 已做到的那半保留）。两处同门 = diagnostics.picking：
	// object_id 的锚点内建图都有（缺它 = 自定义 passes 的事），高亮的锚点在 blit 上屏图必不命中
	// （blit 上屏 = 无 sampleRead 色消费者）——这两条事实从旧消息里挪到这里，消息本体保持短。
	// 🔴 S1b 唯一保留的原位 adopt：picking 必须排在 highlight **之前**落图。
	// 理由（不是风格）：`planHighlightDecoration` 用 `priorDepthWriter` 找插入点前的 depth
	// 写者，而 picking 正是今天那个写者；若交给 compileFeatures 排到末尾，补丁目标就从
	// picking 变成 geometry，自定义图上会写出不同的 RgStorePlan。等 highlight 配方重设计时
	// 一起收进统一排序。失败出口仍是拒启动，锚点/附件判据由 plan 的 missingAnchor/missingRole
	// 给（消息点名「opaque + depth」与怎么修），这里只抬成异常。
	if (diagnostics().picking) {
		if (const RgRefusal refusal = adoptFeature(desc, featureCatalog, effectiveState,
				featureResolution, "diagnostics.picking"); refusal.refused())
			throw featureRefused("diagnostics.picking = true", refusal);
	}
	// 批 10.7：高亮 pass 装饰（写既有 scene_hdr + depth，插图末；同门 = 默认关不调用）。
	// B2-5 起拆成 plan + apply 两步，且**计划无条件算**（纯函数、无副作用）：
	//  - 门开 → 落图，并把这张单子交给 Renderer 登记成「可撤回」；
	//  - 门关 → 不落图，但单子照样带出去当「从零插上它」的配方（RPC 打开关才有的可插）。
	// 为什么不能等运行期再算：撤回要还原的跨 pass 补丁**原值**只在「装饰落图之前」问得到
	// （见 RgStoreOpPatch::originalStoreOp），事后重算问到的已经是装饰后的值。
	CompiledGraphResult result;  // 只用来带 highlightPlan 出去（其余字段末尾聚合初始化）
	result.highlightPlan = planHighlightDecoration(desc);
	if (diagnostics().picking && !applyHighlightPlan(desc, result.highlightPlan)) {
		// 🔴 债-129 S3-C：这里原来还有一句 `result.highlightPlan = {};`（"没落图 = 没有可登记的
		// 东西"）—— 随 warn→throw 一起删：抛出去之后 result 整个作废，那句成了不可达的死码。
		throw decorationRefused("diagnostics.picking = true", "planHighlightDecoration 判不适用 = 图里没有「首个 sampleRead 场景色"
			"附件」的 pass（高亮要插在它之前、写同一张色附件叠加），或其前无 depth 写者可借；自定义 blit 上屏图 = 无色消费者",
			"删掉 render_graph.lua 的 attachments/passes 两键（回落内建 deferred 图），或 diagnostics.lua 的 picking = false");
	}
	// Phase 11 批 11.2：阴影 pass 装饰**无条件**（不再由 diagnostics 门控）。原因（实测驱动）：
	// 光照管线条目**无条件把阴影图的描述槽烘焙进去**，所以图里必须无条件地有这张图
	// 与其布局链（否则开关时描述绑定的图从未被任何 pass 转换布局 → 采样它就报 VVL）。
	// 门控改到渲染侧：关时阴影段**零 draw**（只清 4 MB 深度，近乎免费），图内全是
	// 1.0 = 无遮挡 → 采样结果恒为全亮 → 成片逐位不变。
	decorateShadowPass(desc, kShadowMapSize);
	if (auto* logger = RLLogger::getInstance())
		logger->info("shadow: 已装饰 depth-only 阴影 pass（{}² {}，{} 级；投影体清单由 "
			"shadow.lua 的 mode 门控（形态表 drawAtlas），mode = \"none\" 时段内零 draw = 画面逐位不变）",
			kShadowMapSize, kShadowMapFormat, kActiveShadowCascades);
	// S3c：RTGI trace / DI 的位置由 `compileFeatures` 的目录 after/before 决定（trace 在
	// velocity 之前，DI 跟在 trace 之后），main 只负责解析状态与统一落图，不再手写调用序。
	// S1b：picking 已在 highlight 之前原位 adopt 落图；skip 防止二次插 picking/object_id。
	const RgFeatureCompileResult featureCompile = compileFeatures(desc, featureCatalog,
		effectiveState, capability, {}, {"diagnostics.picking"});
	logFeatureResolution(featureCompile.resolution);
	if (featureCompile.refusal.refused())
		throw featureRefused("render graph features", featureCompile.refusal);
	desc = featureCompile.desc;
	const auto applied = [&](std::string_view id) {
		return std::ranges::any_of(featureCompile.applied,
			[&](const std::string& appliedId) { return appliedId == id; });
	};
	const bool rtgiTraceDecorated = applied("gi.realtime");
	const bool rtgiDiDecorated = applied("rtgi.di");
	const bool rtaoDecorated = applied("ao.rtao");
	const bool contactShadowDecorated =
		applied("contact_shadow.ss") || applied("contact_shadow.rt");
	const bool pointShadowDecorated = applied("point_shadows.rt");
	const bool ssrDecorated = applied("ssr");
	const bool velocityDecorated = applied("velocity");
	const bool taaDecorated = applied("aa.taa");
	const bool aoApplyDecorated = applied("ao_apply");
	// S2c / 债-213：把 active 实现的图外边界声明交给图编译器，在锚点 pass 前补图像布局转换。
	// 没有声明 = 没有这条需求（不兜底）；缺锚点/附件会在 compileRenderGraph 编译期拒。
	auto compiledGraph = compileRenderGraph(desc, featureCompile.externalConsumers);
	if (!compiledGraph)
		throw std::runtime_error(fmt::format("render graph compile failed: {}",
			compiledGraph.error().describe()));
	// deferredMode = **图事实**（刀②）：编译图里有没有人在跑 deferred 光照。装配层据此
	// 决定 G-buffer 槽 / light 条目 / HDR 链——消费图真值而非配置意图（旧 variant 双源
	// 及其对账 lint 已随 `git:docs/archive/图变体收敛_plan.md` §4 拆除）。
	const bool deferredMode = graphHasDeferredLight(compiledGraph->passes);
	// S4a：特性拥有的图外工作申报按目录序带出（不按 active 过滤，门位仍在 Renderer）；
	// Renderer 自己的两项在装配时合并。相位/覆盖机制完全不动。
	auto offGraphWork = offGraphWorkDecls(featureCatalog);
	// 图规模观测自 main() 原位搬来（main() 顶在 120 代码行红线，S4b-3b 还要加终图收口）。
	// 纯搬移：日志内容与相对次序不变（仍在 runGateLint 之前）。
	if (auto* logger = RLLogger::getInstance())
		logger->info("RenderGraph: {} attachments / {} passes compiled",
			compiledGraph->attachments.size(), compiledGraph->passes.size());
	return CompiledGraphResult{std::move(*compiledGraph), std::move(desc),
		deferredMode, taaDecorated, velocityDecorated, aoApplyDecorated, ssrDecorated,
		rtgiTraceDecorated, rtgiDiDecorated, rtaoDecorated, contactShadowDecorated,
		pointShadowDecorated, std::move(result.highlightPlan), std::move(offGraphWork)};
}
}  // namespace RGL
