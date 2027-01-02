module;
/**
 * main:subsystems —— 通用**子系统生命周期挂点**分区（模块 main 的分区实现单元）。
 *
 * ## 这条缝是什么
 * 主路径（main:scene_world / main:wiring / main:scene_host / main:impl / main:assets /
 * main:rtgi_boot）只按固定阶段调用中性挂点函数，不再 import 任何子系统实现；本分区是
 * **唯一**遍历子系统静态描述符表的地方：
 *   - 唯一静态表 `subsystemHooksTable()` 汇总受支持子系统的 `SubsystemHooks`（cellmap /
 *     shader_playground / training（仅 `KDX_TRAINING=ON`）/ audio；表序显式、无全局构造自注册）；
 *   - 是否分发完全由 registry ctx 的 `ActiveSubsystems`（来自 subsystems.lua 声明）决定：
 *     轨迹 = 按表遍历 × `ActiveSubsystems::contains(h.id)` × 回调非空 → 调用；
 *   - 不再写任何子系统名字符串 `if`；各子系统在自己的 `kdx/app/subsystems/<id>/` 导出
 *     描述符（阶段 4 迁 shared library 时连同描述符一起走）。
 *
 * 启动期 profile 选择先经 `validateSubsystemHookIds(supportedSubsystems(), 表id集合)` 做
 * manifest ↔ hooks 集合对账（缺/重/未知响亮失败），再按表遍历找 `startupProfile` 回调。
 *
 * 失效形态 = 声明了子系统却没分发（挂错名字/挂点时序错），或没声明却被分发；两者都由
 * `ActiveSubsystems::contains` 的单一判据决定，不在主路径各处写 `if`。
 *
 * ## 阶段 3b：registry zone 的第二张静态表
 * 本分区（registry zone 唯一实现文件）今同时持两张静态表：
 *   ① `subsystemHooksTable()` —— 子系统生命周期挂点（上节，按 `ActiveSubsystems` 分发）；
 *   ② `rendererFeatureHooks()` —— 渲染特性节点体登记 hooks（对应 `main:contract_pass_registration`
 *      声明的 `RendererFeatureHooks`；`main:scene` 的 `assembleBackEnd` 在构造 `Renderer` 之前的
 *      固定阶段按表遍历调用 `registerBodies`）。
 * 两表均**显式表序驱动、无全局构造自注册**；registry zone 不 import 任何 feature 实现分区
 * （回调函数指针由 contract 声明、各 feature 分区定义）。
 */
module main:subsystems;
import kdxentt;
import kdxstd;
import kdxvk;             // vk::Extent2D（阶段 4b 训练节点体登记形参）
import subsystem_identity;  // ActiveSubsystems / StartupProfileSelection / SubsystemConfigs
import config_path;        // configDir（启动 profile 回调入参）
import subsystem_hooks;    // SubsystemHooks 静态描述符 / LoadConfigFn
import subsystem_manifest; // supportedSubsystems / validateSubsystemHookIds / SubsystemSelection
import vkerror;            // Error / ErrorCode

import :subsystem_contract;   // resolveSubsystemStartupProfile / loadSubsystemConfigs 声明（定义在本分区）
import :contract_subsystems;  // 通用阶段挂点与查询声明
import :contract_pass_registration;  // 阶段 3b/4b：RendererFeatureHooks / RgFeatureBodyCtx / 训练节点体登记声明
import scene_config;  // SceneConfig
import asset_table;   // AssetTable
import vk_device;     // DeviceContext
import vk_resources;  // Resources
import environment;   // Environment
import vk_renderer;   // Renderer（后端阶段挂点形参类型，回调签名不消费）
import shader_registry;  // ShaderRegistry（同上）
import compute_registry;     // ComputeRegistry（阶段 4b 训练节点体登记形参）
import render_target_cache;  // RenderTargetCache（同上）
import render_graph;         // CompiledRenderGraph（同上）
import :cell_map;     // cellMapSubsystemHooks
import subsystem_playground;   // playgroundSubsystemHooks（阶段 4a 独立模块/kdxsub_playground）
#if KDX_TRAINING_ENABLED
import subsystem_training;    // trainingSubsystemHooks（阶段 4b 独立模块/kdxsub_training）
import training_feature_body; // 训练节点体登记（kdxsub_training）
#endif
import :audio;        // audioSubsystemHooks

namespace Knodax {

namespace {

/** registry ctx 的声明表里是否含某子系统（ctx 缺表 = 未声明任何子系统）。 */
[[nodiscard]] bool subsystemActive(entt::registry& registry, std::string_view name) {
	const auto* active = registry.ctx().find<ActiveSubsystems>();
	return active != nullptr && active->contains(name);
}

/** 声明名列表里是否含某子系统（换场预检没有 registry，直接读 globals.subsystems）。 */
[[nodiscard]] bool declaredInList(const std::vector<std::string>& activeSubsystems,
	std::string_view name) {
	for (const std::string& declared : activeSubsystems)
		if (declared == name)
			return true;
	return false;
}

/**
 * 子系统静态 hooks 唯一表（函数内 static const，无全局构造自注册）。
 *
 * 表序契约（顺序显式，不靠 manifest 顺序）：
 *  - FrameBoundary：cellmap 必须排在 audio 前（保持「play postCamera 先于 audio」：
 *    同帧玩法事件 → 音频消费）；
 *  - AfterRenderer：playground / training 无 ctx 交集（谁先谁后不影响结果）；
 *  - manifest 的默认清单顺序（audio, cellmap, shader_playground, training）只用于
 *    列出受支持子系统，不等于本遍历表序。
 * @return 静态表视图（含受支持子系统描述符；training 视 `KDX_TRAINING_ENABLED`）
 */
[[nodiscard]] std::span<const SubsystemHooks> subsystemHooksTable() {
	static const SubsystemHooks kHooks[] = {
		cellMapSubsystemHooks(),
		playgroundSubsystemHooks(),
#if KDX_TRAINING_ENABLED
		trainingSubsystemHooks(),
#endif
		audioSubsystemHooks(),
	};
	return kHooks;
}

}  // namespace

/** 启动期 profile 选择挂点（契约见 subsystem_identity 声明处；按静态表遍历分发）。 */
std::expected<std::optional<StartupProfileSelection>, Error> resolveSubsystemStartupProfile(
	const SubsystemSelection& selection) {
	const std::span<const SubsystemHooks> hooks = subsystemHooksTable();
	std::vector<std::string_view> hookIds;
	hookIds.reserve(hooks.size());
	for (const SubsystemHooks& hook : hooks)
		hookIds.push_back(hook.id);
	if (auto error = validateSubsystemHookIds(supportedSubsystems(), hookIds))
		return std::unexpected(std::move(*error));
	for (const SubsystemHooks& hook : hooks) {
		if (!selection.contains(hook.id) || hook.startupProfile == nullptr)
			continue;
		const SubsystemEntry* entry = selection.find(hook.id);
		return hook.startupProfile(*entry, configDir());
	}
	return std::optional<StartupProfileSelection>{};
}

/** 通用子系统配置装载挂点（契约见 main:subsystem_contract 声明处；阶段 4b）。 */
std::expected<SubsystemConfigs, Error> loadSubsystemConfigs(const SubsystemSelection& selection) {
	SubsystemConfigs configs;
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.loadConfig == nullptr || !selection.contains(hook.id))
			continue;
		const SubsystemEntry* entry = selection.find(hook.id);
		auto loaded = hook.loadConfig(*entry, configDir());
		if (!loaded)
			return std::unexpected(std::move(loaded.error()));
		if (loaded->has_value())
			configs.entries.push_back(SubsystemConfigEntry{.id = std::string{hook.id},
				.blob = std::move(**loaded)});
	}
	return configs;
}

/** 实体注册之后、物理场景接线之前的通用子系统阶段挂点（契约见 contract_subsystems 声明处）。 */
void wireSubsystemsAfterEntities(entt::registry& registry, const SceneConfig& scene,
	const AssetTable& assets, DeviceContext* device, Resources* resources,
	Environment* environment) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.afterEntities == nullptr || !subsystemActive(registry, hook.id))
			continue;
		hook.afterEntities(registry, scene, assets, device, resources, environment);
	}
}

/** 物理场景接线之后的通用子系统阶段挂点（契约见 contract_subsystems 声明处）。 */
void wireSubsystemsAfterPhysicsScene(entt::registry& registry) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.afterPhysicsScene == nullptr || !subsystemActive(registry, hook.id))
			continue;
		hook.afterPhysicsScene(registry);
	}
}

/** RTGI 启动 pass 之前的通用子系统阶段挂点（契约见 contract_subsystems 声明处）。 */
void wireSubsystemsBeforeRtgi(entt::registry& registry, const SceneConfig& scene) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.beforeRtgi == nullptr || !subsystemActive(registry, hook.id))
			continue;
		hook.beforeRtgi(registry, scene);
	}
}

/** RTGI 烘焙之后的通用子系统阶段挂点（契约见 contract_subsystems 声明处）。 */
void wireSubsystemsAfterRtgiBake(entt::registry& registry, bool rtgiSkyFrozen) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.afterRtgiBake == nullptr || !subsystemActive(registry, hook.id))
			continue;
		hook.afterRtgiBake(registry, rtgiSkyFrozen);
	}
}

/**
 * 渲染后端装配之后、帧循环之前的通用子系统阶段挂点（契约见 contract_subsystems 声明处）。
 * 按静态表遍历分发：shader_playground 装配 /camera 相机命令服务；training 只回显训练模式
 *（训练节点体/GT 缓冲由 upscale_own 装配期按图事实登记，未声明 training = 零挂载）。
 * Renderer / ShaderRegistry 参数保留给后续热重载挂点，当前回调签名收窄为
 * `void(*)(entt::registry&)`，不消费它们。
 */
void wireSubsystemsAfterRenderer(entt::registry& registry, Renderer&, ShaderRegistry&) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.afterRenderer == nullptr || !subsystemActive(registry, hook.id))
			continue;
		hook.afterRenderer(registry);
	}
}

/**
 * 帧边界装配阶段的通用子系统挂点（契约见 contract_subsystems 声明处）。
 * 按表序遍历：cellmap 的 wireCellMapDrain 先于 audio 挂载（同帧玩法事件 → 音频顺序不变）。
 */
void wireSubsystemsFrameBoundary(entt::registry& registry) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.frameBoundary == nullptr || !subsystemActive(registry, hook.id))
			continue;
		hook.frameBoundary(registry);
	}
}

/** 场景换场前的通用子系统 CPU 预检（契约见 contract_subsystems 声明处）。 */
std::optional<std::string> precheckSubsystemsScene(const SceneConfig& scene,
	const std::vector<std::string>& activeSubsystems) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.precheckScene == nullptr || !declaredInList(activeSubsystems, hook.id))
			continue;
		if (auto error = hook.precheckScene(scene, activeSubsystems))
			return error;
	}
	return std::nullopt;
}

/** 子系统对「当前生效环境来源」的只读投影（契约见 contract_subsystems 声明处）。 */
std::string subsystemEffectiveEnvSource(entt::registry& registry) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.effectiveEnvSource == nullptr || !subsystemActive(registry, hook.id))
			continue;
		return hook.effectiveEnvSource(registry);
	}
	return {};
}

/** 当前启动 profile 是否允许 shader 热重载（中性查询，契约见 subsystem_identity 声明处）。 */
bool subsystemShaderHotReloadAllowed(entt::registry& registry) {
	const auto* profile = registry.ctx().find<StartupProfileState>();
	return profile == nullptr || !profile->anchor;
}

/** 训练子系统能力位（契约见 contract_subsystems 声明处）：按表遍历 trainingActive 回调。 */
bool subsystemTrainingActive(entt::registry& registry) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.trainingActive == nullptr || !subsystemActive(registry, hook.id))
			continue;
		return hook.trainingActive(registry);
	}
	return false;
}

/** 训练图形态位（契约见 contract_subsystems 声明处）：按表遍历 trainingTemporalLoss 回调。 */
bool subsystemTrainingTemporalLoss(entt::registry& registry) {
	for (const SubsystemHooks& hook : subsystemHooksTable()) {
		if (hook.trainingTemporalLoss == nullptr || !subsystemActive(registry, hook.id))
			continue;
		return hook.trainingTemporalLoss(registry);
	}
	return false;
}

/**
 * 渲染特性节点体登记静态表（阶段 3b；声明见 contract_pass_registration）。
 *
 * ## 表序契约（顺序显式，不是随意排列）
 * 此序 = 原 `main:scene` 中这批注册的相对顺序（`registerShadowGraphBodies` 聚合内
 * evssm → izb → point_evssm → hi_z → di → gtao → ssgi，加上树内 `material_debug` 与
 * `meshlet_cull` 两处内联登记）：**`hi_z` 必须排在 `di.raster` / `ao.gtao` / `gi.ssgi` 之前**
 * —— 三者按名领 `hi_z` 全 mip sampled 槽，违反会在各自 register 函数内 throw；
 * 图落图先后由 `RgFeatureCatalog` 的 after/before 管，本表只管装配期节点体登记
 * （固定阶段 P3c，全部在 Renderer 构造之前；与未迁的 legacy 注册无 preFrame 顺序依赖）。
 *
 * `point_shadows.hybrid` 与 `point_shadows.evssm` 共用同一两枚 body 状态 / 同一回调用
 * `registerPointEvssmPasses` 按图事实登记 ⟹ 表只挂一条 evssm provider（同回调挂两条 =
 * 第二次 add 重名 throw）；hybrid 复用该 provider，不重复登记。
 * @return 静态表视图（每条 = catalog implementation id + 节点体登记回调）
 */
std::span<const RendererFeatureHooks> rendererFeatureHooks() {
	static const RendererFeatureHooks kRendererFeatureHooks[] = {
		{.featureId = "meshlet_cull", .registerBodies = &registerMeshletCullFeatureBodies},
		{.featureId = "diagnostics.material_debug",
			.registerBodies = &registerMaterialDebugFeatureBodies},
		{.featureId = "shadow.evssm", .registerBodies = &registerEvssmFeatureBodies},
		{.featureId = "shadow.izb", .registerBodies = &registerIzbFeatureBodies},
		{.featureId = "point_shadows.evssm", .registerBodies = &registerPointEvssmFeatureBodies},
		{.featureId = "hi_z", .registerBodies = &registerHiZFeatureBodies},
		{.featureId = "di.raster", .registerBodies = &registerDiTileCullFeatureBodies},
		{.featureId = "ao.gtao", .registerBodies = &registerGtaoTraceFeatureBodies},
		{.featureId = "gi.ssgi", .registerBodies = &registerSsgiTraceFeatureBodies},
		// 阶段 4b：upscale.train 节点体登记（表尾；表循环本身在 registerFsrBody 之前跑 ⟹
		// 本回调先把共享 frameParity/optimizer 放进 ctx，registerFsrBody 取同一份给前向节点体）。
		// 训练节点体本体登记在 registerFsrBody 之后由 app 侧 wrapper 调 training .so 完成。
		// `KDX_TRAINING=OFF` 不挂本项（无训练库/模块，`upscale.train` 不落图）。
#if KDX_TRAINING_ENABLED
		{.featureId = "upscale.train", .registerBodies = &registerTrainingFeatureBodies},
#endif
	};
	return kRendererFeatureHooks;
}

#if KDX_TRAINING_ENABLED
/** upscale.train 静态钩子表项的 app 侧薄包装（阶段 4b；普通参数签名转调 kdxsub_training）。 */
void registerTrainingFeatureBodies(RgFeatureBodyCtx& ctx) {
	prepareTrainingFeatureSharedStates(ctx.registry, ctx.graph);
}
#endif

/** 阶段 4b：训练节点体登记（registerFsrBody 之后调用；OFF 构建空操作）。 */
void registerTrainingFeatureBodiesAfterUpscale(ComputeRegistry& registry,
	entt::registry& sceneRegistry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, const CompiledRenderGraph& graph, vk::Extent2D renderExtent,
	vk::Extent2D upscaleExtent) {
#if KDX_TRAINING_ENABLED
	registerTrainingFeatureBodiesForGraph(registry, sceneRegistry, device, resources, rtCache,
		graph, renderExtent, upscaleExtent);
#else
	(void)registry;
	(void)sceneRegistry;
	(void)device;
	(void)resources;
	(void)rtCache;
	(void)graph;
	(void)renderExtent;
	(void)upscaleExtent;
#endif
}

}  // namespace Knodax
