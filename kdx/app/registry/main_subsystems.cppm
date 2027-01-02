module;
/**
 * main:subsystems —— 通用**子系统生命周期挂点**分区（模块 main 的分区实现单元）。
 *
 * ## 这条缝是什么
 * 主路径（main:scene_world / main:wiring / main:scene_host / main:impl / main:assets /
 * main:rtgi_boot）只按固定阶段调用中性挂点函数，不再 import 任何子系统实现；本分区是
 * **唯一**知道子系统名与实现对应关系的地方：
 *   - 是否分发完全由 registry ctx 的 `ActiveSubsystems`（来自 subsystems.lua 声明）决定；
 *   - 声明顺序/名字判断只在这里做，主路径只看固定阶段；
 *   - 子系统专属实现（CellMap 会话/风格/资产目录等）只在本分区按名分发时 import。
 *
 * 失效形态 = 声明了子系统却没分发（挂错名字/挂点时序错），或没声明却被分发；两者都由
 * `ActiveSubsystems::contains` 的单一判据决定，不在主路径各处写 `if`。
 */
module main:subsystems;
import kdxentt;
import :subsystem_contract;
import :contract_common;
import :contract_assets;
import :contract_subsystems;

import kdxstd;
import scene_config;  // SceneConfig
import asset_table;   // AssetTable
import vk_device;     // DeviceContext
import vk_resources;  // Resources
import environment;   // Environment
import subsystem_manifest;  // SubsystemSelection（启动期场景档挂点入参）
import vkerror;             // Error / ErrorCode（启动期场景档挂点返回值）
import vk_renderer;         // Renderer（后端阶段挂点形参类型）
import shader_registry;     // ShaderRegistry（同上）
import runtime_config;      // TrainingConfig（dev-only 训练子系统配置 ctx）
import kdxlogger;           // 训练子系统装配期回显
import :cell_map;           // wireCellMapStartup / wireCellMapDrain / precheckCellMapDoc
import :playground;         // resolvePlaygroundProfile / wirePlaygroundSubsystem（playground 子系统实现）
import :cell_style;         // captureCellStyleBaseline / installCellStyleVisibilityProjection 等
import :placement_catalog;  // buildPlacementCatalogFromSidecars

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

}  // namespace

/** 训练子系统装配期回显（定义在本文件末尾；前置声明供挂点转发）。 */
void wireTrainingSubsystem(entt::registry& registry);

/** 启动期 profile 选择挂点（契约见 main.cppm 声明处；唯一知道 shader_playground 名字的地方）。 */
std::expected<std::optional<StartupProfileSelection>, Error> resolveSubsystemStartupProfile(
	const SubsystemSelection& selection) {
	const SubsystemEntry* entry = selection.find("shader_playground");
	if (entry == nullptr)
		return std::optional<StartupProfileSelection>{};
	if (!entry->config.has_value())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			"subsystems manifest: subsystem 'shader_playground' requires key 'config'"});
	auto resolved = resolvePlaygroundProfile(configPath(entry->config->c_str()));
	if (!resolved)
		return std::unexpected(std::move(resolved.error()));
	return std::optional<StartupProfileSelection>{std::move(*resolved)};
}

/** 资产上传之后、实体注册之前的通用子系统阶段挂点（契约见 main.cppm 声明处）。 */
void wireSubsystemsAfterAssets(entt::registry& registry, const UploadedAssets& assets) {
	if (subsystemActive(registry, "cellmap"))
		buildPlacementCatalogFromSidecars(assets, registry);
}

/** 实体注册之后、物理场景接线之前的通用子系统阶段挂点（契约见 main.cppm 声明处）。 */
void wireSubsystemsAfterEntities(entt::registry& registry, const SceneConfig& scene,
	const AssetTable& assets, DeviceContext* device, Resources* resources,
	Environment* environment) {
	if (subsystemActive(registry, "cellmap"))
		captureCellStyleBaseline(registry, scene, assets, device, resources, environment);
}

/** 物理场景接线之后的通用子系统阶段挂点（契约见 main.cppm 声明处）。 */
void wireSubsystemsAfterPhysicsScene(entt::registry& registry) {
	if (subsystemActive(registry, "cellmap"))
		installCellStyleVisibilityProjection(registry);
}

/** RTGI 启动 pass 之前的通用子系统阶段挂点（契约见 main.cppm 声明处）。 */
void wireSubsystemsBeforeRtgi(entt::registry& registry, const SceneConfig& scene) {
	if (subsystemActive(registry, "cellmap"))
		wireCellMapStartup(registry, scene);
}

/** RTGI 烘焙之后的通用子系统阶段挂点（契约见 main.cppm 声明处）。 */
void wireSubsystemsAfterRtgiBake(entt::registry& registry, bool rtgiSkyFrozen) {
	if (subsystemActive(registry, "cellmap"))
		setCellStyleRtgiSkyFrozen(registry, rtgiSkyFrozen);
}

/** 渲染后端装配之后、帧循环之前的通用子系统阶段挂点（契约见 main.cppm 声明处）。
 *  按 ActiveSubsystems 声明顺序分发：shader_playground 装配 /camera 相机命令服务；
 *  training 只回显训练模式（训练节点体/GT 缓冲由 upscale_own 装配期按图事实登记，
 *  未声明 training = 本分支不进 = 零挂载）。Renderer / ShaderRegistry 参数留给后续热重载
 *  挂点，暂不消费。 */
void wireSubsystemsAfterRenderer(entt::registry& registry, Renderer&, ShaderRegistry&) {
	const auto* active = registry.ctx().find<ActiveSubsystems>();
	if (active == nullptr)
		return;
	for (const std::string& name : active->names) {
		if (name == "shader_playground")
			wirePlaygroundSubsystem(registry);
		else if (name == "training")
			wireTrainingSubsystem(registry);
	}
}

/** 帧边界装配阶段的通用子系统挂点（契约见 main.cppm 声明处）。 */
void wireSubsystemsFrameBoundary(entt::registry& registry) {
	if (subsystemActive(registry, "cellmap"))
		wireCellMapDrain(registry);
}

/** 场景换场前的通用子系统 CPU 预检（契约见 main.cppm 声明处）。 */
std::optional<std::string> precheckSubsystemsScene(const SceneConfig& scene,
	const std::vector<std::string>& activeSubsystems) {
	if (declaredInList(activeSubsystems, "cellmap"))
		return precheckCellMapDoc(scene.cellMapPath);
	return std::nullopt;
}

/** 子系统对「当前生效环境来源」的只读投影（契约见 main.cppm 声明处）。 */
std::string subsystemEffectiveEnvSource(entt::registry& registry) {
	if (subsystemActive(registry, "cellmap"))
		return cellStyleEnvSource(registry);
	return {};
}

/** 当前启动 profile 是否允许 shader 热重载（契约见 main.cppm 声明处）。 */
bool subsystemShaderHotReloadAllowed(entt::registry& registry) {
	const auto* profile = registry.ctx().find<StartupProfileState>();
	return profile == nullptr || !profile->anchor;
}

/** 训练子系统能力位（契约见 contract_subsystems.cppm 声明处）：声明 ∧ enabled。 */
bool subsystemTrainingActive(entt::registry& registry) {
	if (!subsystemActive(registry, "training"))
		return false;
	const auto* config = registry.ctx().find<TrainingConfig>();
	return config != nullptr && config->enabled;
}

/** 训练图形态位（契约见 contract_subsystems.cppm 声明处）：激活 ∧ loss="l2_temporal"。 */
bool subsystemTrainingTemporalLoss(entt::registry& registry) {
	if (!subsystemTrainingActive(registry))
		return false;
	const auto* config = registry.ctx().find<TrainingConfig>();
	return config != nullptr && config->loss == "l2_temporal";
}

/** 训练子系统装配期回显（声明且 enabled 时一次；未声明/关档 = 零动作）。 */
void wireTrainingSubsystem(entt::registry& registry) {
	if (!subsystemTrainingActive(registry))
		return;
	const auto& config = registry.ctx().get<TrainingConfig>();
	if (auto* logger = KDXLogger::getInstance())
		logger->info("training: 已装配（dataset='{}' frame_index={} loss={}；loss 段在渲染图内，"
			"capability upscaleTraining=on）", config.dataset, config.frameIndex, config.loss);
}

}  // namespace Knodax
