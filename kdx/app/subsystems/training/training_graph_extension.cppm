module;
/**
 * training_graph_extension —— 训练子系统图扩展 + 生命周期钩子的薄接口（Stage 2，债-242）。
 *
 * 接口只声明三个导出函数（由同模块 `:impl` 分区实现）：
 *   - `trainingAfterRendererHook` / `trainingLoadConfig`：子系统描述符的既有回调；
 *   - `registerTrainingGraphExtensions`：把训练自持图扩展描述符注册进图编译器。
 * 接口只依赖 kdxbase/app 契约类型，不 import 特性编译器/图契约；实现分区才拉那些闭包，
 * 描述符模块（`subsystem_training`）与组合根因此不必扩大 import 闭包。
 */
export module training_graph_extension;

import kdxentt;
import kdxstd;
import subsystem_identity;
import subsystem_manifest;
import vkerror;

namespace Knodax {

/**
 * 训练子系统 AfterRenderer 回调：激活时回显一次装配日志（未激活 = 零动作）。
 * @param registry 场景 registry
 */
export void trainingAfterRendererHook(entt::registry& registry);

/**
 * 训练子系统配置装载回调：按 manifest 路径严格解析 training.lua 并包装成不透明 blob。
 * @param entry manifest 条目
 * @param configDir 配置目录
 * @return 配置 blob；失败 = Error
 */
export std::expected<std::optional<SubsystemConfigBlob>, Error> trainingLoadConfig(
	const SubsystemEntry& entry, std::string_view configDir);

/**
 * 启动期注册训练图扩展（从 `SubsystemConfigs` 取 `"training"` 配置 blob）。
 * 未声明训练子系统/无配置 blob = 零注册（编译器看不到训练语义）。
 * @param configs 本次启动的子系统配置仓储
 */
export void registerTrainingGraphExtensions(const SubsystemConfigs& configs);

}  // namespace Knodax
