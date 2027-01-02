module;
/**
 * upscale_optimizer_contract —— 上采样 host 优化器策略的**中性纯值契约**（kdxbase core，零设备）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * `TrainingOptimizerKind` 原先声明在 `runtime_config`（与 `training.lua` 解析同居）。
 * 阶段 4b 把训练配置迁出核心（`training_config` 编进 `kdxsub_training`）后，仍有两条
 * 中性路径消费这个枚举：
 *   - `upscale_optimizer`（kdxbase）与 `upscale_types::UpscaleOptimizerState` 的字段类型；
 *   - `upscale_own_core` / `upscale_own:optimizer`（kdxframe）判 `optimizer != none` 的写者
 *     互斥与帧边界步进。
 * 这两侧都不允许反向 import 训练子系统模块（`training_config`）⟹ 枚举下沉到本模块
 * （base/core zone tier 0，`training_config`、`upscale_types` 与 frame 侧同时可 import；
 * 也避免 config zone 反向 import upscale_training zone 的越级边）。
 *
 * ## 对外面
 * `TrainingOptimizerKind`（none/sgd/adam）+ `trainingOptimizerKindName`（策略名唯一映射，
 * 日志/候选文件注释单源）。`upscale_types` 用 `export import` 重新导出，既有
 * `import upscale_types` 的消费者零改动。
 */
export module upscale_optimizer_contract;
import kdxstd;

namespace Knodax {

/**
 * dev-only 训练子系统 host 优化器策略（阶段 3B-2b-4；`training.lua` 的 `optimizer` 键）。
 * `none` = 关（交付/默认零改动）；`sgd` / `adam` = host 一步策略（GPU 优化器 pass 未做）。
 */
export enum class TrainingOptimizerKind : uint8_t {
	none = 0,  ///< 关闭（默认；参数写者仍是 `fsr.tunables` 活值同步）
	sgd = 1,   ///< host SGD：θ ← clamp(θ − lr·g)
	adam = 2,  ///< host Adam：m/v/β1=0.9/β2=0.999/ε=1e-8 + step 计数（确定性）
};

/**
 * `TrainingOptimizerKind` → `training.lua` 策略名（日志/候选文件注释单源）。
 * @param kind 优化器策略
 * @return "none" / "sgd" / "adam"
 */
export inline constexpr std::string_view trainingOptimizerKindName(TrainingOptimizerKind kind) {
	switch (kind) {
		case TrainingOptimizerKind::none: return "none";
		case TrainingOptimizerKind::sgd: return "sgd";
		case TrainingOptimizerKind::adam: return "adam";
	}
	return "none";
}

}  // namespace Knodax
