module;
// main 接口分片（main:contract_subsystems）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_subsystems;
import kdxstd;
import kdxentt;
import scene_config;
import vk_device;
import vk_resources;
import environment;
import asset_table;
import shader_registry;
import vk_renderer;

namespace Knodax {


// ── 通用子系统生命周期挂点（定义在 main:subsystems；声明保持中性，不含任何子系统专属类型/名）──
// 主路径只调用这些固定阶段函数；是否分发到某子系统完全由 registry ctx 的 ActiveSubsystems
// （来自 subsystems.lua 声明）决定；main:subsystems 按静态 SubsystemHooks 表遍历分发，
// 不再写任何子系统名字符串 if。主路径不认识具体子系统实现。
//
// ⚠ 阶段 3a 删除了 `wireSubsystemsAfterAssets`（全仓无调用点 = 死代码；且会把 UploadedAssets
// 拖进独立契约 subsystem_hooks 导致闭包超预算）。`buildPlacementCatalogFromSidecars` 本体与
// 测试保留，当前无接线，留待后续单独接线并做 A/B 画面锚。


/**
 * 实体注册之后、物理场景接线之前的子系统阶段挂点。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可写 ctx）
 * @param scene 场景配置（子系统基线/默认来源）
 * @param assets 资产表（子系统投影读资产元数据）
 * @param device 设备上下文（可空：子系统只借指针，不持有；空 = 不接运行期重载）
 * @param resources 资源层（可空：同上）
 * @param environment 环境服务（可空：同上）
 */
export void wireSubsystemsAfterEntities(entt::registry& registry, const SceneConfig& scene,
	const AssetTable& assets, DeviceContext* device, Resources* resources,
	Environment* environment);


/**
 * 物理场景接线之后的子系统阶段挂点（帧循环之前一次；子系统在帧钩子上装投影）。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可挂帧钩子/写 ctx）
 */
export void wireSubsystemsAfterPhysicsScene(entt::registry& registry);


/**
 * RTGI 启动 pass 之前的子系统阶段挂点（子系统首版数据在此就地应用到场景）。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可写 ctx/实体组件）
 * @param scene 场景配置（子系统文档路径/data 来源）
 */
export void wireSubsystemsBeforeRtgi(entt::registry& registry, const SceneConfig& scene);


/**
 * RTGI 烘焙之后、后端装配之前的子系统阶段挂点。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可写 ctx）
 * @param rtgiSkyFrozen true = RTGI 烘焙已内嵌启动期天空表
 */
export void wireSubsystemsAfterRtgiBake(entt::registry& registry, bool rtgiSkyFrozen);


/**
 * 渲染后端装配之后、帧循环之前的子系统阶段挂点（`assembleBackEnd` 之后由 `main:scene_world`
 * 调一次）。按静态 `SubsystemHooks` 表遍历分发：`shader_playground` 装配 `/camera` 相机命令
 * 服务（`CameraRpcService` 写入 registry ctx）、`training` 回显训练装配。
 * `renderer` / `shaderRegistry` 保持形参以备后续热重载挂点，当前回调签名收窄为
 * `void(*)(entt::registry&)`，不消费这两个参数。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统写 ctx）
 * @param renderer 已装配的渲染器（调用序契约 = `assembleBackEnd` 之后）
 * @param shaderRegistry 已装配的管线表（同上）
 */
export void wireSubsystemsAfterRenderer(entt::registry& registry, Renderer& renderer,
	ShaderRegistry& shaderRegistry);


/**
 * 帧边界装配阶段的子系统挂点（插在 wireHotReload 之后，由 wireFrameBoundaryServices 调一次）。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可追加 ConfigReloadHook）
 */
export void wireSubsystemsFrameBoundary(entt::registry& registry);


/**
 * 场景换场前的子系统 CPU 预检（不碰 GPU；返回可读错误串则拒绝换场、保留旧场景）。
 * @param scene 目标场景配置（子系统配置来源）
 * @param activeSubsystems 本次启动声明的子系统名（保声明顺序）
 * @return nullopt = 通过；有值 = 第一个子系统的可读错误原因
 */
export std::optional<std::string> precheckSubsystemsScene(const SceneConfig& scene,
	const std::vector<std::string>& activeSubsystems);


/**
 * 子系统对「当前生效环境来源」的只读投影（空串 = 未装配/无覆盖）；供需要与
 * 子系统环境同源的启动期消费者使用，主路径不感知具体子系统语义。
 * @param registry 场景 registry（读 ActiveSubsystems 与子系统 ctx）
 * @return 生效来源路径；空串 = 回落场景配置
 */
export std::string subsystemEffectiveEnvSource(entt::registry& registry);

/**
 * 训练子系统能力位（装配期查询，唯一定义在 main:subsystems，按静态 SubsystemHooks 表遍历
 * 调用 trainingActive 回调）：本次启动声明了 `training` 且 `training.lua` 的 enabled=true
 * 才为真（声明子系统 ≠ 训练模式激活）。图能力快照
 * `RgCapabilityKey::upscaleTraining` 与训练图特性双闸共用这一条判据；未声明 = false
 * ⟹ 零注册/零缓冲/零帧钩子/零特性。
 * @param registry 场景 registry（读 ActiveSubsystems 与 TrainingConfig ctx）
 * @return true = 训练子系统已声明且训练模式激活
 */
export bool subsystemTrainingActive(entt::registry& registry);

/**
 * 训练图形态位（阶段 4 切片 2）：按静态 SubsystemHooks 表遍历调用 trainingTemporalLoss
 * 回调（`subsystemTrainingActive` 且 `training.lua` 的 `loss = "l2_temporal"` 才为真）。
 * 消费方 = 图装配（`builtinIntent` 的 `upscale.train` `loss` 参数）；
 * false = 既有 l2 形态（9 pass/17 附件逐位不变）。
 * @param registry 场景 registry（读 ActiveSubsystems 与 TrainingConfig ctx）
 * @return true = 训练图走 l2_temporal 形态
 */
export bool subsystemTrainingTemporalLoss(entt::registry& registry);

}  // namespace Knodax
