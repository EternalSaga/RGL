module;
/**
 * main:training —— `training`（dev-only 训练子系统）在 app 侧的**静态生命周期描述符**。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 训练子系统的装配与能力查询原先以字符串 `if (subsystemActive(registry, "training"))`
 * 散在 `main:subsystems`。阶段 3a 起本模块在自己的目录导出 `SubsystemHooks` 描述符：
 *   - `afterRenderer`：声明且 `enabled=true` 时回显一次装配日志（未声明/关档 = 零动作）；
 *   - `trainingActive`：训练能力位 = `TrainingConfig` ctx 存在且 `enabled=true`
 *     （`ActiveSubsystems` 过滤由 `main:subsystems` 统一做，回调不重复查）；
 *   - `trainingTemporalLoss`：图形态位 = 激活且 `loss == "l2_temporal"`。
 * 训练节点体/GT 缓冲仍由 `upscale_own` 装配期按图事实登记（本模块不 import 训练实现）。
 *
 * 对外面 = `trainingSubsystemHooks()`；消费方 = `main:subsystems` 的唯一静态表。
 * imports 刻意最小（kdxentt/kdxstd/kdxlogger/runtime_config/subsystem_hooks）⟹ 闭包预算内。
 */
export module main:training;
import kdxentt;
import kdxstd;
import kdxlogger;
import runtime_config;  // TrainingConfig（dev-only 训练子系统配置 ctx）
import subsystem_hooks;

namespace Knodax {

namespace {

/**
 * AfterRenderer 回调：训练子系统装配期回显（声明且 enabled 时一次；未声明/关档 = 零动作）。
 * 文案与旧 `wireTrainingSubsystem` 逐字一致（日志不可改）。
 */
void trainingAfterRendererHook(entt::registry& registry) {
	const auto* config = registry.ctx().find<TrainingConfig>();
	if (config == nullptr || !config->enabled)
		return;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("training: 已装配（dataset='{}' frame_index={} loss={}；loss 段在渲染图内，"
			"capability upscaleTraining=on）", config->dataset, config->frameIndex, config->loss);
}

/** 训练能力位：config ctx 存在且 enabled（ActiveSubsystems 门由分发表统一判）。 */
bool trainingActiveHook(entt::registry& registry) {
	const auto* config = registry.ctx().find<TrainingConfig>();
	return config != nullptr && config->enabled;
}

/** 训练图形态位：激活且 loss=="l2_temporal"（ActiveSubsystems 门由分发表统一判）。 */
bool trainingTemporalLossHook(entt::registry& registry) {
	const auto* config = registry.ctx().find<TrainingConfig>();
	return config != nullptr && config->enabled && config->loss == "l2_temporal";
}

}  // namespace

/**
 * training 子系统的静态生命周期描述符（id = manifest 的 "training"）。
 * @return 描述符（afterRenderer / trainingActive / trainingTemporalLoss 三个回调，其余 nullptr）
 */
export SubsystemHooks trainingSubsystemHooks() {
	return SubsystemHooks{
		.id = "training",
		.afterRenderer = &trainingAfterRendererHook,
		.trainingActive = &trainingActiveHook,
		.trainingTemporalLoss = &trainingTemporalLossHook,
	};
}

}  // namespace Knodax
