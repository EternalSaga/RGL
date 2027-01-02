module;
// 入口模块 main 的**烘焙后光追槽解析**分区实现单元（module main:shadow_slots;）。
// 【为什么从 main:impl 拆出来】main_impl.cppm 实测 489/500 代码行，本刀要给前向点光硬阴影
// 加第三枚蕴含判点（point_shadows = "rt" 要 TLAS）会顶破上限。上限不是要绕的，
// 是要找缝的。缝在这里：本单元的每个函数都回答同一条问题——"**烘焙之后、Renderer 装配之前**，
// 这一条 RT 依赖的光照通道该消费哪一枚 TLAS 槽，或者蕴含不满足就抛"。它们共享同一条时序
// 契约（traceSlots() 只在 runRtgiStartupPasses 之后有值；必须在 move(graphResult) 之前落局部量），
// 而 main:impl 剩下的部分回答"进程怎么从零活起来"。失效形态不同轴：本单元坏 = 蕴含判点指错门
// 或槽号取早；main:impl 坏 = 启动顺序。判据是**生命周期阶段 + 输入输出类型**（吃图事实/配置档 +
// 烘焙产物，吐 TLAS 槽或异常），不是按行数切的。
// 可见性：声明在 main.cppm（export），main() 所在的 main:impl 经主接口可见本单元定义。
//
// 【阶段 3b 新增职责】shadow 系图内节点体静态登记（装配期接线）：原 main_scene.cppm 的三个
// 匿名函数 `registerEvssmMoments` / `registerIzbPasses` / `registerPointEvssmPasses` 原样搬入
// 本分区（函数体/注释/throw 文案逐字未改），并新增三个 `RgFeatureBodyCtx` 包装（声明见
// `main:contract_pass_registration`）供 `kRendererFeatureHooks[]` 静态表按表序调用。
// 搬的判据 = 同一族 shadow 图内节点体的装配期登记，与原分区的「烘焙后槽解析」同属 shadow 特性
// 接线；行为/日志/错误串逐位不变（纯搬移）。
module main:shadow_slots;
import :contract_graph_types;
import :contract_tlas_slots;
import :contract_pass_registration;

import kdxstd;
import rtgi_bake;      // RtgiBake / RtgiTraceSlots（TLAS 槽的唯一来源 = traceSlots()）
import shadow_config;  // ContactShadowMode / PointShadowMode / activeShadowFormPlan / shadowConfig()
import :contract_common;
import render_graph;   // CompiledRenderGraph / RgPassKind / graphHasPassState / ensureShadowMapSlot
import render_graph_rt_slots;  // 运行期 RT 槽装配（ensure*Slot；阶段 4c 拆出）
import pass_vocabulary;  // kEvssmMomentsState / kIzbCreateState / kIzbMaskState / kPointEvssm*State
import compute_registry;
import graphics_registry;
import izb_service;
import shader_registry;
import vk_device;
import vk_resources;
import render_target_cache;
import scene_data;
import offgraph_sync;
import evssm_moments_body;
import izb_pass_bodies;
import point_evssm_shadow;
import point_evssm_bodies;

namespace Knodax {

/**
 * RTAO 的**蕴含关系判点**（装配侧那一半；图侧一半在 `render_graph_feature_compiler` 的 `planRtao` / `adoptIntentSlot("ao")`）：
 * 图事实 `rtaoDecorated` 为真时，RTAO 的射线要有 TLAS 可追，而那枚 TLAS **只有一条来路** =
 * `RtgiBake::traceSlots()->tlas`（烘焙持有的那枚，与 `rtgi_trace` 同一枚）。不另建第二枚
 * （逐帧 refit 打进同一句柄，第二枚 = 第二个真相源、只在被追时读旧几何）。
 * @throw std::runtime_error rtao 档而 TLAS 不在场（消息点名三种来源，不静默回落 SSAO）
 */
std::optional<uint32_t> rtaoTlasSlotOrThrow(bool rtaoDecorated, const RtgiBake& rtgiBake) {
	if (!rtaoDecorated)
		return {};
	const auto slots = rtgiBake.traceSlots();
	if (!slots)
		throw std::runtime_error(
			"RTAO 落图但拿不到 TLAS 堆槽——射线追的是启动期烘焙持有的那枚 TLAS，与 rtgi_trace"
			"同一枚，不另建第二份（RTGI 是设备硬前置）。两种来源之一：RtgiBake::run 返回 Error"
			"（看启动日志 rtgi 那几行）；buildSceneTlas 没跑（TLAS 地址为 0）。静默回落成"
			"「没有 AO」会让同一份配置在不同机器上出两种画面而日志上看不出来，所以这里硬失败并点名");
	return slots->tlas;
}

/**
 * 接触阴影的**蕴含关系判点**（装配侧那一半；图侧一半在 `render_graph_feature_compiler` 的
 * `planContactShadowRt` / `adoptIntentSlot("contact_shadow")`）：
 * 只有光追档 `"rt"` 要 TLAS；`"ss"` 读本帧深度，不需要 TLAS ⟹ 返回 nullopt 而不抛。
 * TLAS 只有一条来路 = `RtgiBake::traceSlots()->tlas`，不另建（同 rtao 那条）。
 * @throw std::runtime_error `"rt"` 档而 TLAS 不在场。消息点名来源：`RtgiBake::run` 返回
 *         Error / `buildSceneTlas` 没跑 / 组合。
 */
std::optional<uint32_t> contactTlasSlotOrThrow(ContactShadowMode mode,
	const RtgiBake* rtgiBake) {
	if (mode != ContactShadowMode::rayTraced)
		return {};
	const auto slots = rtgiBake ? rtgiBake->traceSlots() : std::optional<RtgiTraceSlots>{};
	if (!slots)
		throw std::runtime_error(
			"shadow.contact_shadow = \"rt\" 但拿不到 TLAS 堆槽——射线追的是启动期烘焙持有的那枚"
			"TLAS，与 rtgi_trace / RTAO 同一枚，不另建第二份（RTGI 是设备硬前置）。两种来源之一："
			"① RtgiBake::run 返回 Error（看启动日志 rtgi 那几行）；② buildSceneTlas 没跑"
			"（TLAS 地址为 0）。静默回落成「没有接触阴影」会让同一份配置在不同机器上出两种画面"
			"而日志上看不出来，所以这里硬失败并点名。不依赖 RT 的另一档 = contact_shadow = \"ss\"");
	return slots->tlas;
}

/**
 * 前向点光阴影的**蕴含关系判点**（I2 Phase 1c：`off` 之外四档本阶段都要 TLAS）：
 * TLAS 只有一条来路 = `RtgiBake::traceSlots()->tlas`（与 rtao / contact shadow / 点光阴影同一枚，
 * 不另建）。off = nullopt、零设备调用。与 contact shadow 那条同形，但**消息点名的是
 * `shadow.point_shadows`**，不复用那条（指错门 = 排查方向被带走，这正是拆出两个 helper 的理由）。
 *
 * ## 为什么 evssm 本阶段也要 TLAS
 * EVSSM 后端本身不追射线，但 Phase 1c 里它与 RT 两档共用同一份 `point_shadow` SPV，而那份 SPV
 * 目前含 RayQuery。TODO(I2 Phase 3)：EVSSM 的 SPV 拆出来之后，这里只对 rt / rt_ssp / hybrid 要求
 * TLAS（目录里 `point_shadows.evssm` 的能力/常驻声明同批放开）。
 */
std::optional<uint32_t> pointShadowTlasSlotOrThrow(PointShadowMode mode,
	const RtgiBake* rtgiBake) {
	if (mode == PointShadowMode::off)
		return {};
	const auto slots = rtgiBake ? rtgiBake->traceSlots() : std::optional<RtgiTraceSlots>{};
	if (!slots) {
		const std::string modeName{pointShadowModeName(mode)};
		const std::string why = mode == PointShadowMode::evssm
			? "evssm 本阶段仍共用含 RayQuery 的 point_shadow SPV（Phase 3 拆出独立 EVSSM SPV "
			  "后才会去掉这条 RT 依赖）"
			: "rt / rt_ssp / hybrid 的可见度由光追后端采样（hybrid 的远景 EVSSM 层也共用这"
			  "同一份 SPV）";
		throw std::runtime_error("shadow.point_shadows = \"" + modeName
			+ "\" 但拿不到 TLAS 堆槽——**非 off 档本阶段都要 TLAS**（" + why
			+ "；射线追的是启动期烘焙那枚 TLAS，与 rtgi_trace / RTAO / contact_shadow_rt "
			  "同一枚，不另建；RTGI 是设备硬前置）。两种来源之一：① RtgiBake::run "
			  "返回 Error（看启动日志 rtgi 那几行）；② buildSceneTlas 没跑（TLAS 地址为 0）。"
			  "静默回落成「没有点光阴影」会让同一份配置在不同机器上出两种"
			  "画面而日志上看不出来，所以这里硬失败并点名。不需要 RT 的门写 point_shadows = "
			  "\"off\"");
	}
	return slots->tlas;
}

/**
 * 烘焙之后、Renderer 装配之前要查的四枚值（`wirePostBakeTlasSlots` 的返回载体），共享同一条
 * 时序契约（见文件头与本函数注释）。**类型定义住 `main.cppm` 的 export struct**——本分区
 * 只带定义；在此重复定义会与 import main 的导出面同名冲突（2026-11-26 全量构建实测）。
 */

/**
 * 烘焙之后、Renderer 装配之前的 TLAS 堆槽 + 两档阴影档位（一次查完）。
 *
 * ## 为什么是一句（拆的判据 = 四枚同源判据，不是 main() 的行数余量）
 *
 * 四枚共享同一条时序契约：① 判据是**烘焙事实**（traceSlots() 在 runRtgiStartupPasses 之前
 * 拿到 nullopt，把"配置对了"误抛成"烘焙没跑"）；② 必须在 `std::move(graphResult)` **之前**
 * 落成局部量（同一调用里既 move 又读成员 = 吃实参求值序未指定）；③ 四枚只被 assembleBackEnd
 * 的实参消费，中间无人读。收进一个函数体 = 契约从"两段必须同时读对的注释"变成"一个调用点"。
 *
 * ## 为什么本函数不判门
 *
 * 图事实来自图产物，档位来自 shadowFormPlan（与两个装饰器同一份决策表），各读一次就是各自
 * 那一个判点；本函数只取图事实 + 调三个 helper + 把档位一起带出，不新增第四个判点。
 */
PostBakeTlasSlots wirePostBakeTlasSlots(const CompiledGraphResult& graph,
	const RtgiBake& bake) {
	PostBakeTlasSlots slots{.rtao = rtaoTlasSlotOrThrow(graph.rtaoDecorated, bake)};
	const auto shadowPlan = activeShadowFormPlan();  // 一份装配事实，两处消费不各读一遍
	slots.contactShadow = shadowPlan.contactShadow;
	slots.contact = contactTlasSlotOrThrow(slots.contactShadow, &bake);
	slots.pointShadows = shadowPlan.pointShadows;
	slots.point = pointShadowTlasSlotOrThrow(slots.pointShadows, &bake);
	return slots;
}

namespace {

/**
 * EVSSM 矩链节点体的登记（下一批渲染图收口第 1 刀）。
 *
 * 判据 = **图事实**「终图里有 `evssm_moments` compute pass」（与 Renderer 帧末同步门同一个
 * 表达式），不是配置意图：plan 只在 `shadow.evssm` 生效时插它，两者今天等价，但吃图形态把
 * 「暂时等价」变成结构上不可能不等价（同 `waterDecorated` 那条纪律）。
 * 门关 = 不构造节点体 ⟹ 不构造 EvssmShadow ⟹ 零分配零命令，逐位红线不变。
 * @param registry      compute 条注册表（条目名 = kEvssmMomentsState）
 * @param graph         终图编译产物（pass 是判据）
 */
void registerEvssmMoments(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, OffGraphSync& sync, const CompiledRenderGraph& graph) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kEvssmMomentsState))
		return;
	// 两枚槽都是启动期资源：阴影图槽由 C1 无条件 ensure（这里幂等重取），矩图采样槽由
	// Resources 预发号（binding 15 已烘同号）。取不到 = 装配错，当场抛。
	const uint32_t shadowSlot = orThrow(
		ensureShadowMapSlot(rtCache, kShadowMapSize), "EVSSM 阴影图槽领取失败");
	const uint32_t momentsSlot = orThrow(
		resources.ensureEvssmSampleSlot(), "EVSSM 矩图采样槽发号失败");
	registry.add(std::make_unique<EvssmMomentsBody>(device, resources, rtCache, sync,
		shadowAtlasColumns(kActiveShadowCascades), kEvssmExponent, shadowSlot, momentsSlot),
		std::string{kEvssmMomentsState});
}

/**
 * IZB 两个图内节点体的登记（下一批收口第 2 刀）。
 *
 * 判据 = **图事实**（终图里有 `izb_create` / `izb_mask` pass），与 Renderer 帧首门同一个
 * 表达式：plan 只在 `shadow.izb` 生效时插它们，但吃图形态把「暂时等价」变成结构上不可能
 * 不等价。门关 = 不登记节点体 ⟹ 不构造任何东西（IzbShadow 仍由帧首懒构造）。
 * @param computeRegistry  compute 条注册表（条目名 = kIzbCreateState）
 * @param graphicsRegistry graphics 条注册表（条目名 = kIzbMaskState）
 * @param izbService       IZB 数据层生命周期（两个节点体共享）
 * @param pipelines        管线表（mask 重放按 vertex slot 反查条目）
 * @param graph            终图编译产物（pass 是判据）
 */
void registerIzbPasses(ComputeRegistry& computeRegistry, GraphicsRegistry& graphicsRegistry,
	IzbService& izbService, ShaderRegistry& pipelines, const CompiledRenderGraph& graph) {
	if (graphHasPassState(graph.passes, RgPassKind::compute, kIzbCreateState))
		computeRegistry.add(std::make_unique<IzbCreateBody>(izbService),
			std::string{kIzbCreateState});
	if (graphHasPassState(graph.passes, RgPassKind::graphics, kIzbMaskState))
		graphicsRegistry.add(std::make_unique<IzbMaskBody>(izbService, pipelines),
			std::string{kIzbMaskState});
}

/**
 * 点光 EVSSM 两枚节点体的登记（下一批收口第 3 刀）。
 *
 * 判据 = **图事实**（终图里同时有 `point_evssm_face` graphics pass 与
 * `point_evssm_moments` compute pass），与帧末同步门同一个表达式。两个节点体共享同一个
 * `PointEvssmShadow`（shared_ptr：随最后一个节点体析构，注册表先于设备/资源/RT 缓存/同步账
 * 销毁）。门关/rt/rt_ssp 档 = 图里没有这两条 pass = 不构造 = 零分配零命令（逐位红线）。
 * @param computeRegistry  compute 条注册表（条目名 = kPointEvssmMomentsState）
 * @param graphicsRegistry graphics 条注册表（条目名 = kPointEvssmFaceState）
 * @param sceneData        scene data 服务（binding 74 的子范围槽）
 * @param pipelines        管线表（face 重放映射）
 * @param graph            终图编译产物（pass 是判据）
 */
void registerPointEvssmPasses(ComputeRegistry& computeRegistry,
	GraphicsRegistry& graphicsRegistry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, OffGraphSync& sync,
	ShaderRegistry& pipelines, const CompiledRenderGraph& graph) {
	const bool faceInGraph
		= graphHasPassState(graph.passes, RgPassKind::graphics, kPointEvssmFaceState);
	const bool momentsInGraph
		= graphHasPassState(graph.passes, RgPassKind::compute, kPointEvssmMomentsState);
	if (!faceInGraph && !momentsInGraph)
		return;
	// plan 原子落两枚节点：半截图 = 装配错（不猜缺的那一半，也不静默只建一个）。
	if (faceInGraph != momentsInGraph)
		throw std::runtime_error(
			"point EVSSM: 终图只有 face/moments 之一（plan 应当原子落两枚）——装配错");
	const uint32_t momentsSlot = orThrow(resources.ensurePointEvssmSampleSlot(),
		"点光 EVSSM 矩图槽发号失败");
	const PointShadowPolicy& policy = shadowConfig().pointShadowPolicy;
	// 两枚节点体共享同一数据层：深度图集 + 矩图 + shader objects 只建一次，
	// `expectCount` 也只申报一次（构造期，不是录制期）。
	auto shadow = std::make_shared<PointEvssmShadow>(device, resources, rtCache, sceneData,
		policy.evssmMaxLights, policy.evssmFaceResolution,
		static_cast<float>(policy.evssmExponent), momentsSlot, sync);
	graphicsRegistry.add(std::make_unique<PointEvssmFaceBody>(shadow, pipelines),
		std::string{kPointEvssmFaceState});
	computeRegistry.add(std::make_unique<PointEvssmMomentsBody>(std::move(shadow)),
		std::string{kPointEvssmMomentsState});
}

}  // namespace

/**
 * shadow.evssm 的图内节点体登记包装（声明见 contract_pass_registration；表项在 main:subsystems）。
 * @param ctx 装配期窄服务上下文
 */
void registerEvssmFeatureBodies(RgFeatureBodyCtx& ctx) {
	registerEvssmMoments(ctx.compute, ctx.device, ctx.resources, ctx.rtCache, ctx.sync,
		ctx.graph);
}

/**
 * shadow.izb 的图内节点体登记包装（声明见 contract_pass_registration；表项在 main:subsystems）。
 * @param ctx 装配期窄服务上下文
 */
void registerIzbFeatureBodies(RgFeatureBodyCtx& ctx) {
	registerIzbPasses(ctx.compute, ctx.graphics, ctx.izbService, ctx.pipelines, ctx.graph);
}

/**
 * point_shadows.evssm / hybrid 的图内节点体登记包装（声明见 contract_pass_registration；
 * 表项在 main:subsystems；hybrid 复用同一回调）。
 * @param ctx 装配期窄服务上下文
 */
void registerPointEvssmFeatureBodies(RgFeatureBodyCtx& ctx) {
	registerPointEvssmPasses(ctx.compute, ctx.graphics, ctx.device, ctx.resources, ctx.rtCache,
		ctx.sceneData, ctx.sync, ctx.pipelines, ctx.graph);
}

}  // namespace Knodax
