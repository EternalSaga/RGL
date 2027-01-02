module;
/**
 * subsystem_hooks —— 子系统**静态生命周期描述符**（app contracts zone，纯契约、零实现）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 阶段 3a：把 `main:subsystems` 里「按字符串 `if (subsystemActive(registry, "cellmap"))`
 * 分发到各子系统实现」换成「每子系统在自己的目录导出 `SubsystemHooks` 描述符 → 唯一静态表
 * 遍历 × `ActiveSubsystems::contains(h.id)`」。本模块只定义这张描述符的形状：
 * 全部是窄函数指针字段（无 `std::function`、无捕获、无全局构造函数自注册），
 * 相位对应固定生命周期（AfterEntities / AfterPhysicsScene / BeforeRtgi / AfterRtgiBake /
 * AfterRenderer / FrameBoundary / precheckScene / effectiveEnvSource / startupProfile /
 * loadConfig / registerGraphExtensions）。
 *
 * `id` = manifest id（`subsystem_manifest::supportedSubsystems()` 的 `name`），集合对账由
 * `tests/test_subsystem_hooks.cppm` 钉住；缺/重复由 `validateSubsystemHookIds` 拒绝。
 *
 * ## 为什么独立于 `main:subsystem_contract` / `main:contract_subsystems`
 *
 * `main:*` 分区不能被独立/外部模块 import，而子系统描述符必须由各子系统实现模块导出
 * （阶段 4 要迁 shared library）⟹ 描述符类型提升为独立契约模块。**不** import
 * uploaded_assets / vk_renderer / shader_registry / audio_config：
 *   - `afterRenderer` 收窄为 `void(*)(entt::registry&)`（现有两个消费者都不消费
 *     Renderer/ShaderRegistry；避免把渲染内核拽进契约）；
 *   - `AfterAssets` 相位已删除（`buildPlacementCatalogFromSidecars` 全仓无调用点 = 死代码，
 *     见阶段 3a 记录），不把 `UploadedAssets` 拉进闭包。
 */
export module subsystem_hooks;
import kdxentt;
import kdxstd;
import vkerror;              // Error / ErrorCode
import subsystem_manifest;  // SubsystemEntry
import subsystem_identity;  // StartupProfileSelection / SubsystemConfigBlob
// 只取纯值类型层 SceneConfig（scene_config 会再拖 scene_config 解析体/日志等 import；
// 本契约只需 `const SceneConfig&` 形参类型，阶段 4b 收窄到 scene_config_types 守闭包）。
import scene_config_types;  // SceneConfig
import asset_table;         // AssetTable
import vk_device;           // DeviceContext
import vk_resources;        // Resources
import environment;         // Environment

namespace Knodax {

/**
 * AfterEntities 相位回调：实体注册之后、物理场景接线之前的通用子系统挂点。
 * @param registry 场景 registry
 * @param scene 场景配置
 * @param assets 资产表
 * @param device 设备上下文（可空）
 * @param resources 资源层（可空）
 * @param environment 环境服务（可空）
 */
export using AfterEntitiesFn = void (*)(entt::registry& registry, const SceneConfig& scene,
	const AssetTable& assets, DeviceContext* device, Resources* resources,
	Environment* environment);

/**
 * 只用 registry 的通用相位回调（AfterPhysicsScene / AfterRenderer / FrameBoundary）。
 * @param registry 场景 registry
 */
export using RegistryPhaseFn = void (*)(entt::registry& registry);

/**
 * BeforeRtgi 相位回调：RTGI 启动 pass 之前。
 * @param registry 场景 registry
 * @param scene 场景配置
 */
export using BeforeRtgiFn = void (*)(entt::registry& registry, const SceneConfig& scene);

/**
 * AfterRtgiBake 相位回调：RTGI 烘焙之后、后端装配之前。
 * @param registry 场景 registry
 * @param rtgiSkyFrozen true = RTGI 烘焙已内嵌启动期天空表
 */
export using AfterRtgiBakeFn = void (*)(entt::registry& registry, bool rtgiSkyFrozen);

/**
 * 场景换场前 CPU 预检回调。
 * @return nullopt = 通过；有值 = 可读错误原因
 */
export using PrecheckSceneFn = std::optional<std::string> (*)(
	const SceneConfig& scene, const std::vector<std::string>& activeSubsystems);

/**
 * 当前生效环境来源的只读投影回调。
 * @return 生效来源路径；空串 = 未装配/回落场景配置
 */
export using EffectiveEnvSourceFn = std::string (*)(entt::registry& registry);

/**
 * 启动 profile 选择回调。
 * @param entry manifest 中该子系统的声明条目
 * @param configDir 配置目录（不带尾分隔符）
 * @return 启动 profile 信息；失败 = Error
 */
export using StartupProfileFn = std::expected<std::optional<StartupProfileSelection>, Error> (*)(
	const SubsystemEntry& entry, std::string_view configDir);

/**
 * 子系统配置装载回调（阶段 4b）：核心启动流（`main:subsystems::loadSubsystemConfigs`）遍历
 * 静态表，对**已声明**且有该回调的子系统调它；回调自行按 `entry.config` 拼路径、解析配置
 * 并返回不透明 blob（核心不 import 具体配置类型）。
 * @param entry manifest 中该子系统的声明条目（含相对配置路径 `config`）
 * @param configDir 配置目录（不带尾分隔符）
 * @return 空 optional = 该条目无配置对象；有值 = 成功产出的不透明配置 blob；失败 = Error
 *         （消息由回调点名路径/键，启动期透传并失败）
 */
export using LoadConfigFn = std::expected<std::optional<SubsystemConfigBlob>, Error> (*)(
	const SubsystemEntry& entry, std::string_view configDir);

/**
 * 子系统图扩展注册回调（中性：子系统在自己的模块里把自持的图扩展描述符注册进图编译器）；
 * 由 `main:subsystems::registerSubsystemGraphExtensions` 在启动期按静态表遍历调用一次。
 * @param configs 本次启动的子系统配置仓储（子系统按自己的 id 取 blob）
 */
export using RegisterGraphExtensionsFn = void (*)(const SubsystemConfigs& configs);

/**
 * 一个子系统的静态生命周期描述符。字段全为函数指针（默认 nullptr），`id` 必填；
 * 唯一消费点 = `main:subsystems` 的静态表遍历分发。
 */
export struct SubsystemHooks {
	std::string_view id;  ///< manifest id（subsystems.lua 的 name，须与 supportedSubsystems() 对账）

	AfterEntitiesFn afterEntities = nullptr;  ///< 实体注册后、物理场景接线前（cellmap 捕获风格基线）
	RegistryPhaseFn afterPhysicsScene = nullptr;  ///< 物理场景接线后（cellmap 装可见性投影）
	BeforeRtgiFn beforeRtgi = nullptr;  ///< RTGI 启动 pass 前（cellmap 应用首版 doc）
	AfterRtgiBakeFn afterRtgiBake = nullptr;  ///< RTGI 烘焙后（cellmap 冻结天空表标记）
	RegistryPhaseFn afterRenderer = nullptr;  ///< 后端装配后、帧循环前（playground/training 装配）
	RegistryPhaseFn frameBoundary = nullptr;  ///< 帧边界装配段（cellmap 追加 drain；audio 挂载）

	PrecheckSceneFn precheckScene = nullptr;  ///< 换场前 CPU 预检（cellmap doc 预检）
	EffectiveEnvSourceFn effectiveEnvSource = nullptr;  ///< 生效环境来源投影（cellmap 风格环境）

	StartupProfileFn startupProfile = nullptr;  ///< 启动 profile 选择（shader_playground）
	LoadConfigFn loadConfig = nullptr;  ///< 子系统配置装载（阶段 4b：training 的 training.lua）
	RegisterGraphExtensionsFn registerGraphExtensions = nullptr;  ///< 注册子系统自持的图扩展（启动期）
};

}  // namespace Knodax
