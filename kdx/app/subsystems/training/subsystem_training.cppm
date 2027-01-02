module;
/**
 * subsystem_training —— `training`（dev-only 训练子系统）的**静态生命周期描述符模块**
 * （app 子系统实现；阶段 4b 自 `main:training` 分区独立，编入 `kdxsub_training` SHARED）。
 *
 * 描述符只做「id + 三个回调指针」的静态装配；回调本体（训练配置装载/回显、训练图扩展
 * 注册）住 `training_graph_extension` 模块（接口薄 + `:impl` 实现分区），描述符模块不
 * import 训练配置/日志/图特性编译器，守住 60 模块闭包预算。
 */
export module subsystem_training;

import subsystem_hooks;
import training_graph_extension;

namespace Knodax {

/**
 * training 子系统的静态生命周期描述符（id = manifest 的 "training"）。
 * @return 描述符（afterRenderer / loadConfig / registerGraphExtensions 三个回调，其余 nullptr）
 */
export SubsystemHooks trainingSubsystemHooks() {
	return SubsystemHooks{
		.id = "training",
		.afterRenderer = &trainingAfterRendererHook,
		.loadConfig = &trainingLoadConfig,
		.registerGraphExtensions = &registerTrainingGraphExtensions,
	};
}

}  // namespace Knodax
