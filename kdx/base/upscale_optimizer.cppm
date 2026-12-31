module;
// This file is part of the Knodax upscaler contract (阶段 3B-2b-4 K=1 host 优化器闭环).
//
// upscale_optimizer —— dev-only host 优化器纯逻辑层（kdxbase，零设备）。
//
// ## 为什么是一条独立缝（判据 = 输入输出类型 + 可测性，不是文件余量）
//
// 本模块只回答「语义梯度 + 当前语义参数 → 一步后的语义参数」与「候选参数文本长什么样」：
// 输入 = 6 个已换算语义梯度（`UpscaleOptimizerParamValues`）+ `UpscaleTunables`，输出 =
// 更新后的 6 语义标量 / 确定性文本。它不碰 Vulkan、不读 GPU 缓冲、不写文件、不认识帧边界
// —— 那些编排（waitIdle → invalidate → 读 `training_dparams` → 写参数缓冲 → 落候选文件）
// 住 kdxframe 的 `upscale_own:optimizer`。分开的直接收益 = 策略公式/域 clamp/结构性零/
// Adam 状态/候选文本能在 `just test` 里零设备逐位对拍（`tests/test_upscale_optimizer.cppm`）。
//
// ## 单一来源口径
//
//  · 合法域**不手抄**：6 个参数的名字与 `UpscaleTunables` 字段一一对应，clamp 上下界现取
//    `upscale_param_registry` 的 `UpscaleParamSpec::domainMin/domainMax`（注册表是唯一清单）；
//  · `sharpness` 链式因子仍走 `upscale_trainable_params::upscaleTrainableParamSemanticGrads`
//    （本模块只消费已换算好的语义梯度，不重算 exp2/log）；
//  · 候选参数文本只含 6 个语义标量（snake_case 配置键名）+ 一行注释头（策略/步数/学习率），
//    确定性逐字节可复现；绝不写 `runtime.lua` / 交付默认。
//
// ## 数值口径（确定性、可跨语言逐位复算）
//
//  · SGD：`θ' = clamp(θ − lr · g)`；Adam（可替换策略）：host 状态 m/v + β1=0.9/β2=0.999/
//    ε=1e-8 + step 计数；`β^t` 用递推（`betaPow *= beta`）避免 libm pow 末位歧义；
//  · 更新算式在 double 域做、结果收窄回 float 后按注册表域 clamp；非有限梯度按 0 计
//    （防 NaN/Inf 污染参数），clamp 后仍非有限则保留旧值（无静默破坏）。

export module upscale_optimizer;

import kdxstd;
import runtime_config;  // TrainingOptimizerKind
import upscale_types;   // UpscaleTunables / UpscaleOptimizerState
import upscale_param_registry;    // UpscaleParamSpec（合法域唯一来源）

namespace Knodax {

/** Adam 超参（固定常量，单源住本模块；宿主持久状态在 `UpscaleOptimizerState`）。 */
export inline constexpr double kUpscaleAdamBeta1 = 0.9;
/** Adam 二阶矩指数衰减。 */
export inline constexpr double kUpscaleAdamBeta2 = 0.999;
/** Adam 分母稳定项。 */
export inline constexpr double kUpscaleAdamEpsilon = 1.0e-8;

/**
 * 优化器是否启用（kind != none）。
 * @param state 优化器共享状态
 * @return true = 优化器接管参数写者
 */
export inline bool upscaleOptimizerActive(const UpscaleOptimizerState& state) {
	return state.kind != TrainingOptimizerKind::none;
}

/**
 * 是否已达总步数上限（`maxSteps == 0` = 不限 ⟹ 恒 false）。
 * @param state 优化器共享状态
 * @return true = 达上限（停止更新；参数保持）
 */
export inline bool upscaleOptimizerExhausted(const UpscaleOptimizerState& state) {
	return upscaleOptimizerActive(state) && state.maxSteps > 0u
		&& state.stepCount >= state.maxSteps;
}

/**
 * `UpscaleTunables` → 6 语义标量数组（固定序，包含 sharpness 语义值本身，不展开 exp2）。
 * @param tunables 当前参数组
 * @return 6 语义标量
 */
export inline UpscaleOptimizerParamValues upscaleSemanticTunableArray(
	const UpscaleTunables& tunables) {
	return {tunables.velocityFactor, tunables.reactivenessScale, tunables.shadingChangeScale,
		tunables.accumulationAddedPerFrame, tunables.minDisocclusionAccumulation,
		tunables.sharpness};
}

/**
 * 6 语义标量数组 → 写回 `UpscaleTunables`（只写这 6 枚；`enableSharpening` 宿主硬门不动）。
 * @param tunables 目标参数组
 * @param values   6 语义标量（固定序）
 */
export inline void upscaleApplySemanticTunables(UpscaleTunables& tunables,
	const UpscaleOptimizerParamValues& values) {
	tunables.velocityFactor = values[0];
	tunables.reactivenessScale = values[1];
	tunables.shadingChangeScale = values[2];
	tunables.accumulationAddedPerFrame = values[3];
	tunables.minDisocclusionAccumulation = values[4];
	tunables.sharpness = values[5];
}

/**
 * 把值 clamp 到参数注册表的合法域（上下界唯一来源 = `UpscaleParamSpec`）。
 * @param name  注册表参数名（`kUpscaleOptimizerParamNames` 之一）
 * @param value 待 clamp 的 double 值
 * @return 落在 [domainMin, domainMax] 的值
 * @throw std::runtime_error 参数未登记（表与注册表漂移，程序错误）
 */
export inline double upscaleOptimizerClampToDomain(std::string_view name, double value) {
	const UpscaleParamSpec* spec = findUpscaleParam(name);
	if (spec == nullptr)
		throw std::runtime_error(
			"upscale_optimizer: 参数 '" + std::string{name} + "' 不在参数注册表（域 clamp 无来源）");
	if (value < spec->domainMin)
		value = spec->domainMin;
	if (value > spec->domainMax)
		value = spec->domainMax;
	return value;
}

namespace detail {

/** 单参数一步（SGD / Adam 在 double 域算，回窄 float 前按注册表域 clamp + 非有限守卫）。 */
[[nodiscard]] inline float optimizerStepOne(UpscaleOptimizerState& state, uint32_t index,
	double oldValue, double gradient) {
	const double g = std::isfinite(gradient) ? gradient : 0.0;
	const double lr = static_cast<double>(state.learningRate);
	double theta = 0.0;
	if (state.kind == TrainingOptimizerKind::sgd) {
		// 分句写：避免 -ffp-contract 把 lr*g 与减法合成 FMA（跨语言逐位复算的前提）。
		const double scaled = lr * g;
		theta = oldValue - scaled;
	} else {
		const double mTerm1 = kUpscaleAdamBeta1 * state.adamM[index];
		const double mTerm2 = (1.0 - kUpscaleAdamBeta1) * g;
		const double m = mTerm1 + mTerm2;
		const double gSquared = g * g;
		const double vTerm1 = kUpscaleAdamBeta2 * state.adamV[index];
		const double vTerm2 = (1.0 - kUpscaleAdamBeta2) * gSquared;
		const double v = vTerm1 + vTerm2;
		state.adamM[index] = m;
		state.adamV[index] = v;
		const double mHat = m / (1.0 - state.adamBeta1Pow);
		const double vHat = v / (1.0 - state.adamBeta2Pow);
		const double step = lr * mHat / (std::sqrt(vHat) + kUpscaleAdamEpsilon);
		theta = oldValue - step;
	}
	theta = upscaleOptimizerClampToDomain(kUpscaleOptimizerParamNames[index], theta);
	// 无界域（reactivenessScale/shadingChangeScale）下极端梯度可把 double 推成非有限：
	// 收窄 float 后仍非有限 = 本次参数保持旧值（不把 NaN/Inf 写进前向）。
	const float narrowed = static_cast<float>(theta);
	if (!std::isfinite(narrowed))
		return static_cast<float>(oldValue);
	return narrowed;
}

/** double → 最短可往返十进制字符串（`std::to_chars` 默认档；无 libm/格式库依赖）。 */
[[nodiscard]] inline std::string formatDouble(double value) {
	std::array<char, 64> buffer{};
	const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
	return std::string(buffer.data(), result.ptr);
}

/** 候选参数文本的单行 `key = value,`（值按 double 最短往返十进制写出）。 */
[[nodiscard]] inline std::string candidateLine(std::string_view key, float value) {
	return "    " + std::string{key} + " = " + formatDouble(static_cast<double>(value)) + ",\n";
}

}  // namespace detail

/**
 * 一步 host 优化器更新（SGD / Adam 可替换策略；确定性）。
 *
 * 判据：`kind == none` 或已达 `maxSteps` 上限 → 不更新、不增计数、返回 false；
 * 否则 `stepCount += 1`（Adam 同步递推 β^t），6 参数按固定序更新 + 按注册表域 clamp，
 * 回写 `tunables`（只写 6 语义字段）。结构零梯度（全 0 或个别 0）不改变对应参数位。
 * @param state    优化器共享状态（step 计数 / Adam m,v / β^t）
 * @param gradient 语义参数梯度（固定序 6 枚，dL/dθ；sharpness 已链式换算）
 * @param tunables 参数组（就地更新 6 语义标量）
 * @return true = 本次执行了一步（调用方应写参数缓冲与候选文件）
 */
export inline bool upscaleOptimizerStep(UpscaleOptimizerState& state,
	const UpscaleOptimizerParamValues& gradient, UpscaleTunables& tunables) {
	if (!upscaleOptimizerActive(state) || upscaleOptimizerExhausted(state))
		return false;
	const UpscaleOptimizerParamValues oldValues = upscaleSemanticTunableArray(tunables);
	state.stepCount += 1u;
	if (state.kind == TrainingOptimizerKind::adam) {
		state.adamBeta1Pow *= kUpscaleAdamBeta1;
		state.adamBeta2Pow *= kUpscaleAdamBeta2;
	}
	UpscaleOptimizerParamValues next{};
	for (uint32_t i = 0; i < kUpscaleOptimizerParamCount; ++i)
		next[i] = detail::optimizerStepOne(state, i, static_cast<double>(oldValues[i]),
			static_cast<double>(gradient[i]));
	upscaleApplySemanticTunables(tunables, next);
	return true;
}

/**
 * 候选参数文本（确定性；6 个语义标量以配置 snake_case 键写出，首行注释策略/步数/学习率）。
 * 只供人读与夹具对账——引擎不自动加载它、绝不写 `runtime.lua`。
 * @param tunables 更新后的参数组
 * @param state    优化器状态（只读 kind/stepCount/learningRate 写注释）
 * @return 完整文本内容
 */
export inline std::string upscaleTrainingCandidateText(const UpscaleTunables& tunables,
	const UpscaleOptimizerState& state) {
	std::string text;
	text += "-- knodax training candidate parameters (dev-only; never auto-loaded)\n";
	text += "-- optimizer = " + std::string{trainingOptimizerKindName(state.kind)}
		+ ", step = " + std::to_string(state.stepCount)
		+ ", learning_rate = " + detail::formatDouble(static_cast<double>(state.learningRate))
		+ "\n";
	text += "return {\n";
	text += detail::candidateLine("sharpness", tunables.sharpness);
	text += detail::candidateLine("velocity_factor", tunables.velocityFactor);
	text += detail::candidateLine("reactiveness_scale", tunables.reactivenessScale);
	text += detail::candidateLine("shading_change_scale", tunables.shadingChangeScale);
	text += detail::candidateLine(
		"accumulation_added_per_frame", tunables.accumulationAddedPerFrame);
	text += detail::candidateLine(
		"min_disocclusion_accumulation", tunables.minDisocclusionAccumulation);
	text += "}\n";
	return text;
}

}  // namespace Knodax
