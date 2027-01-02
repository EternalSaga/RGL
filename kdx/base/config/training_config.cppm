module;
/**
 * training_config —— dev-only 训练子系统的独立配置文件 `training.lua` 的纯值类型与解析接口
 * （kdxbase，零设备零文件 IO 副作用；阶段 4b 自 `runtime_config` / `runtime_config:training`
 * 分区迁出）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 训练配置只由训练子系统读取（`subsystem_training` 的 `loadConfig` 回调）与训练相关测试消费；
 * 把它留在 `runtime_config` 会让每个 `import runtime_config` 的通用路径认识 `TrainingConfig`
 * （核心去训练化的反向边）。独立成模块后，核心只经 `SubsystemHooks::loadConfig` 得到不透明
 * `SubsystemConfigBlob`，不 import 本模块（`kdxsub_training` 编译本模块）。
 *
 * 解析实现住实现分区 `training_config:impl`（Lua 解析/键白名单的 import 不进本接口的
 * import 闭包 ⟹ `subsystem_training` 描述符模块守住闭包预算）；本接口只留纯值类型 + 声明。
 *
 * 策略枚举 `TrainingOptimizerKind` 是中性契约（住 `upscale_optimizer_contract`，被
 * `upscale_types` 重新导出，frame 的通用上采样路径也消费它）；本模块只 import 它，不反向
 * 拖训练实现。
 */
export module training_config;
import kdxstd;
import vkerror;                   // Error
import upscale_optimizer_contract;  // TrainingOptimizerKind

namespace Knodax {

/**
 * dev-only 训练子系统的独立配置文件 `training.lua`（阶段 3B-2a / 3B-2b-4）。
 *
 * 只在 `subsystems.lua` 声明 `training` 时才由启动期经 `SubsystemHooks::loadConfig` 装载；
 * 出厂 `subsystems.lua` 不声明 ⟹ 零注册/零缓冲/零帧钩子/零特性。训练子系统本身不新增
 * `fsr.tunables` 键（`sharpness` 是 3B-2b-1 rcas 链式法则夹具所需的运行期旋钮，默认 0.2
 * 不变）。
 * 字段：
 *  - `enabled`（bool，默认 false）：训练模式激活门；false = 声明了也不增强化/能力位。
 *  - `dataset`（string）：`gt-dynamic-seq-v1` 数据集目录（enabled=true 时必填非空）。
 *  - `frame_index`（int，默认 0）：取 manifest `frames[...]` 的 GT 帧。
 *  - `loss`（string，默认 "l2"）：loss 口径。`"l2"` = 线性 HDR RGB L2 占位原语（既有路径
 *    逐位不变）；`"l2_temporal"` = 空间 L2 + 时域 L1 warp（阶段 4 切片 2，K=1 prev-out
 *    detach；口径见 `docs/FSR纳入自身_规范.md §4` 与 `kdx/shaders/training_loss_temporal.comp.slang`）。
 *  - `temporal_weight`（number）：时域项权重 λ_T（仅 `loss="l2_temporal"` 合法；缺省 `0.05`；
 *    显式值必须有限且 ∈ `[0, 1e6]`；`loss="l2"` 时出现该键 = fail-fast）。
 *  - `optimizer`（string，默认 "none"）：host 优化器策略，合法 `none` / `sgd` / `adam`；
 *    非 none 时要求 `enabled=true` 且参数写者被优化器接管（训练中 `fsr.tunables` 热重载
 *    不静默覆盖，见 `upscale_own` 写者互斥口径）。
 *  - `learning_rate`（number）：SGD/Adam 学习率；合法域 `[0, 1e6]` 且必须有限，optimizer
 *    非 none 时必填且必须 `> 0`（缺省仅允许在 optimizer=none 下 = 0）。
 *  - `steps`（int，默认 0）：优化器总步数上限；`0` = 不限（每完成一帧可步进一次），正数 =
 *    达上限后停止更新（参数保持、不再改缓冲/不再写候选文件）。
 *  - `candidate_path`（string）：候选参数文本文件输出路径；optimizer 非 none 时必填非空，
 *    且文件名不得为 `runtime.lua`（绝不自动改配置/交付默认）。
 */
export struct TrainingConfig {
	bool enabled = false;      ///< 训练模式激活开关（声明子系统不等于激活）
	std::string dataset;       ///< gt-dynamic-seq-v1 目录路径
	uint32_t frameIndex = 0;   ///< 取哪一帧的 GT
	std::string loss = "l2";   ///< loss 口径："l2" | "l2_temporal"
	float temporalWeight = 0.0f;  ///< 时域项 λ_T（l2_temporal 缺省 0.05；l2 = 0）
	TrainingOptimizerKind optimizer = TrainingOptimizerKind::none;  ///< host 优化器策略（默认关）
	float learningRate = 0.0f; ///< 学习率（optimizer 非 none 时必填且 > 0）
	uint32_t optimizerSteps = 0;  ///< 总步数上限（0 = 不限）
	std::string candidatePath;    ///< 候选参数文件输出路径（optimizer 非 none 时必填）
};

/**
 * 读取并严格解析 `training.lua`（未知键/类型错/引用错 = ConfigLoadFailed，点名键）。
 * @param path 配置文件路径
 * @return 解析产物；失败 = ConfigLoadFailed
 */
export [[nodiscard]] std::expected<TrainingConfig, Error> loadTrainingConfig(
	std::string_view path);

}  // namespace Knodax
