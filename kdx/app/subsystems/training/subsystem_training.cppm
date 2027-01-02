module;
/**
 * subsystem_training —— `training`（dev-only 训练子系统）的**静态生命周期描述符模块**
 * （app 子系统实现；阶段 4b 自 `main:training` 分区独立，编入 `kdxsub_training` SHARED）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 训练子系统在 app 侧的静态生命周期描述符：
 *   - `afterRenderer`：声明且 `enabled=true` 时回显一次装配日志（未声明/关档 = 零动作）；
 *   - `loadConfig`：阶段 4b 起经 `SubsystemHooks::loadConfig` 读 `training.lua` 并产出不透明
 *     `SubsystemConfigBlob`（核心不再 import `TrainingConfig`/`training_config`）；
 *   - `trainingActive`：训练能力位 = registry ctx 的 `SubsystemConfigs` 里 training blob
 *     存在且 `enabled=true`（`ActiveSubsystems` 过滤由 `main:subsystems` 统一做）；
 *   - `trainingTemporalLoss`：图形态位 = 激活且 `loss == "l2_temporal"`。
 * 训练节点体/GT 缓冲的特征体登记住同目标的 `training_feature_body` 模块（拆出守新单元
 * import 闭包 ≤60：本描述符模块闭包 60 = subsystem_hooks 57 + training_config + 自身）。
 * 本模块自身不再 import 训练实现（`training_pass`/`training_dataset` 全在 `training_feature_body`）。
 *
 * 对外面 = `trainingSubsystemHooks()`；消费方 = `main:subsystems` 的唯一静态表。
 * imports 刻意最小（kdxentt/kdxstd/kdxlogger/subsystem_identity/subsystem_hooks/
 * subsystem_manifest/vkerror/training_config）⟹ 闭包预算内。
 */
export module subsystem_training;
import kdxentt;
import kdxstd;
import kdxlogger;
import subsystem_identity;  // SubsystemConfigs（registry ctx 的中性配置仓储）
import subsystem_hooks;     // SubsystemHooks 静态描述符 / LoadConfigFn
import subsystem_manifest;  // SubsystemEntry（loadConfig 形参）
import vkerror;             // Error / ErrorCode
import training_config;     // TrainingConfig / loadTrainingConfig（dev-only 训练子系统配置）

namespace Knodax {

namespace {

/**
 * 从 registry ctx 的中性 `SubsystemConfigs` 取训练配置（blob → `TrainingConfig` cast）。
 * @param registry 场景 registry（读 `SubsystemConfigs`）
 * @return 训练配置指针；未声明/未加载 = nullptr（指针归 blob 所有，随 ctx 生命期有效）
 */
const TrainingConfig* trainingConfigOf(entt::registry& registry) {
	const auto* configs = registry.ctx().find<SubsystemConfigs>();
	if (configs == nullptr)
		return nullptr;
	const SubsystemConfigBlob* blob = configs->find("training");
	if (blob == nullptr || !blob->value)
		return nullptr;
	return static_cast<const TrainingConfig*>(blob->value.get());
}

/**
 * AfterRenderer 回调：训练子系统装配期回显（声明且 enabled 时一次；未声明/关档 = 零动作）。
 * 文案与旧 `wireTrainingSubsystem` 逐字一致（日志不可改）。
 */
void trainingAfterRendererHook(entt::registry& registry) {
	const auto* config = trainingConfigOf(registry);
	if (config == nullptr || !config->enabled)
		return;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("training: 已装配（dataset='{}' frame_index={} loss={}；loss 段在渲染图内，"
			"capability upscaleTraining=on）", config->dataset, config->frameIndex, config->loss);
}

/** 训练能力位：config blob 存在且 enabled（ActiveSubsystems 门由分发表统一判）。 */
bool trainingActiveHook(entt::registry& registry) {
	const auto* config = trainingConfigOf(registry);
	return config != nullptr && config->enabled;
}

/** 训练图形态位：激活且 loss=="l2_temporal"（ActiveSubsystems 门由分发表统一判）。 */
bool trainingTemporalLossHook(entt::registry& registry) {
	const auto* config = trainingConfigOf(registry);
	return config != nullptr && config->enabled && config->loss == "l2_temporal";
}

/**
 * 训练配置装载回调（阶段 4b）：按 `entry.config` 拼 `configDir/config` 严格解析 `training.lua`
 * 并包装成不透明 blob。失败文案与旧 `loadTrainingConfigForSelection` 逐字一致（路径由
 * `loadTrainingConfig` 自己写进错误；缺 config 路径同样响亮报错）。
 */
std::expected<std::optional<SubsystemConfigBlob>, Error> trainingLoadConfig(
	const SubsystemEntry& entry, std::string_view configDir) {
	if (!entry.config.has_value() || entry.config->empty())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			"training config: training subsystem declared without config path"});
	const std::string path = std::string{configDir} + "/" + *entry.config;
	auto config = loadTrainingConfig(path);
	if (!config)
		return std::unexpected(std::move(config.error()));
	if (auto* logger = KDXLogger::getInstance())
		logger->info("training: mode={} dataset='{}' frame_index={} loss={}", config->enabled
			? "on" : "off", config->dataset, config->frameIndex, config->loss);
	auto storage = std::make_shared<const TrainingConfig>(std::move(*config));
	return std::optional<SubsystemConfigBlob>{
		SubsystemConfigBlob{.value = std::move(storage)}};
}

}  // namespace

/**
 * training 子系统的静态生命周期描述符（id = manifest 的 "training"）。
 * @return 描述符（afterRenderer / loadConfig / trainingActive / trainingTemporalLoss 四个回调，其余 nullptr）
 */
export SubsystemHooks trainingSubsystemHooks() {
	return SubsystemHooks{
		.id = "training",
		.afterRenderer = &trainingAfterRendererHook,
		.loadConfig = &trainingLoadConfig,
		.trainingActive = &trainingActiveHook,
		.trainingTemporalLoss = &trainingTemporalLossHook,
	};
}

}  // namespace Knodax
