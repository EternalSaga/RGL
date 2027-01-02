module;
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
//
// sensitivity_report —— 数学视图阶段 2：训练梯度附件的**纯值敏感度分类**（kdxbase，零设备、
// 零文件 IO）。
//
// ## 为什么独立成模块（拆的判据 = 职责边界，不是文件余量）
//
// 分类只回答一个问题：**「结构性零梯度声明 × 图可达性 × 实测梯度」三者对起来，每个首期
// 参数的梯度该是什么状态？** 输入全是内存里的值（12 float readout、6 旋钮 tunables、图 pass
// 名集合、反向完备性声明表），输出一份纯读数。它不读 `/readback` 文件、不解析 JSON、不认
// 路径——那些是 `tools/imgqa` 的 `sensitivity-report` 仪器层（同一缝先例 = `seq_metrics` 的
// 口径层 vs 仪器层）。因此单测可注入改坏的声明表（正反锚）而不用起引擎/造磁盘产物。
//
// ## 分类唯一口径（顺序固定，先命中先返回）
//
//   1) `gradFieldIndex` 无效（`>= 12` / `kUpscaleGradFieldUnset`）或声明中任一非空
//      forward/adjoint/seed pass 不在 `graphPasses` → `unreachable`（violation=true；
//      缺失 pass 逐条点名进 `missingPasses`）。
//   2) 否则若 readout 原值或语义梯度非有限 → `nonFinite`（violation=true）。
//   3) 否则若 `structuralZero != none`：语义梯度 == 0 → `structuralZero`；
//      否则 → `declaredZeroButNonzero`（violation=true，声明说结构性零却量到非零）。
//   4) 否则（声明非结构零）：语义梯度 == 0 → `undeclaredZero`（violation=true）。
//      ⚠ 它可能是**公式/接线错**，也可能是**未声明的条件零**（如 `min_disocclusion_accumulation`
//      在静止夹具上无 disocclusion 像素），必须结合夹具判断，**不能当结构性零**。
//      否则 → `active`。
//   5) `readoutTailZero`（`readout[6..11]` 全 0，含 padding）为 false 计入 `ok=false`，
//      不另造状态（报告层可见，不静默）。
//
// 本模块不复制 `UpscaleTunables` 默认值、不复制注册表声明、不复制链式因子公式：语义梯度直接
// 调 `upscaleTrainableParamsFromTunables` / `upscaleTrainableParamSemanticGrads`（与优化器
// 消费的是同一份实现）。`sensitivityParamStatusName` 是状态词表的单一来源（穷尽 switch 无
// default）。
//
// ## 变异红线（哪个变异让我红）
//   · 分类顺序把「结构性零」判在「不可达」之前 → `unreachable` 用例红（图删 pass 后结构零
//     参数仍须报不可达，不能因声明说零就放过）；
//   · 把 `undeclaredZero` 当 `structuralZero` 或反之 → 反锚 1/2 红；
//   · 不读 `readoutTailZero`（或只查 `[9..11]` padding 不查 `[6..8]`）→ tailZero 用例红；
//   · 语义梯度绕开链式因子（sharpness 直接取 readout[5]）→ sharpness 闭式用例红；
//   · 图可达性只查 forward 不查 adjoint/seed → 删 `training_reactivity_adjoint` 的用例红。

export module sensitivity_report;

import kdxstd;
import upscale_param_registry;
import upscale_trainable_params;
import upscale_types;

namespace Knodax {

/** 首期参数的敏感度分类状态（`sensitivityParamStatusName` 是词表唯一来源）。 */
export enum class SensitivityParamStatus : uint8_t {
	active = 0,                 ///< 声明非结构零且实测语义梯度非零（图可达、有限）
	structuralZero = 1,         ///< 声明结构性零且实测语义梯度恰 0
	unreachable = 2,            ///< 图不可达（缺 pass）或 gradFieldIndex 无效
	declaredZeroButNonzero = 3, ///< 声明结构性零却量到非零梯度（violation）
	undeclaredZero = 4,         ///< 声明非结构零却量到 0（violation；可能公式错或未声明条件零）
	nonFinite = 5,              ///< readout 原值或语义梯度非有限（violation）
};

/**
 * 状态 → 固定词表串（`active` / `structuralZero` / `unreachable` /
 * `declaredZeroButNonzero` / `undeclaredZero` / `nonFinite`）。穷尽 switch 无 default。
 * @param status 分类状态
 * @return 词表串（JSON 与 stdout 共用）
 */
export constexpr std::string_view sensitivityParamStatusName(SensitivityParamStatus status) {
	switch (status) {
		case SensitivityParamStatus::active: return "active";
		case SensitivityParamStatus::structuralZero: return "structuralZero";
		case SensitivityParamStatus::unreachable: return "unreachable";
		case SensitivityParamStatus::declaredZeroButNonzero: return "declaredZeroButNonzero";
		case SensitivityParamStatus::undeclaredZero: return "undeclaredZero";
		case SensitivityParamStatus::nonFinite: return "nonFinite";
	}
	return "";
}

/**
 * 结构性零口径 → 固定词表串（`none` / `defaultZeroInput` / `k1NextFrameOnly`）。
 * 穷尽 switch 无 default：新增口径不补分支编译不过。
 * @param kind 结构性零口径
 * @return 词表串
 */
export constexpr std::string_view sensitivityStructuralZeroKindName(
	UpscaleStructuralZeroKind kind) {
	switch (kind) {
		case UpscaleStructuralZeroKind::none: return "none";
		case UpscaleStructuralZeroKind::defaultZeroInput: return "defaultZeroInput";
		case UpscaleStructuralZeroKind::k1NextFrameOnly: return "k1NextFrameOnly";
	}
	return "";
}

/**
 * 单条首期参数的敏感度分类结果（纯值）。
 *
 * 声明三个 pass 组的可达性只存布尔结果 + 缺失 pass 名（原始声明仍在
 * `upscaleBackwardCompletenessSpecs()`，这里不复制数组）。
 */
export struct SensitivityParamEntry {
	std::string_view name;  ///< 参数名（引用 `UpscaleBackwardCompletenessSpec::name`）
	uint8_t gradFieldIndex = kUpscaleGradFieldUnset;  ///< readout 槽位；0xff = 未声明
	UpscaleStructuralZeroKind structuralZero = UpscaleStructuralZeroKind::none;  ///< 结构零口径
	std::string_view reason;  ///< 结构零/条件零理由（来自声明表）
	bool hasRawGradient = false;  ///< false = gradFieldIndex 无效（rawReadoutGradient 记 0）
	float rawReadoutGradient = 0.0f;  ///< readout 原槽值（sharpness = `dL/d rcasConfig[0]`）
	float semanticGradient = 0.0f;  ///< `dL/d 语义参数`（sharpness 已乘链式因子）
	bool forwardReachable = false;  ///< 声明的 forward pass 全在 graphPasses
	bool adjointReachable = false;  ///< 声明的 adjoint pass 全在 graphPasses
	bool seedsReachable = false;    ///< 声明的 seed 链上游 pass 全在 graphPasses
	bool reachable = false;         ///< forward && adjoint && seeds（图可达性）
	std::vector<std::string> missingPasses;  ///< 声明里有、图里缺的 pass 名（顺序 = 声明序）
	SensitivityParamStatus status = SensitivityParamStatus::unreachable;  ///< 分类状态
	bool violation = false;  ///< true = 必须上报（unreachable/declaredZeroButNonzero/undeclaredZero/nonFinite）
};

/** 整份敏感度报告（参数顺序 = `upscaleBackwardCompletenessSpecs()` 顺序）。 */
export struct SensitivityReport {
	std::vector<SensitivityParamEntry> params;  ///< 逐参数分类（表序）
	std::array<float, 12> readout{};  ///< `training_dparams_readout` 原 12 float
	bool readoutTailZero = false;  ///< readout[6..11]（rcasConfigGrad[1..3] + padding）全 0
	uint32_t activeCount = 0;  ///< `active` 计数
	uint32_t structuralZeroCount = 0;  ///< `structuralZero` 计数
	uint32_t unreachableCount = 0;  ///< `unreachable` 计数
	uint32_t declaredZeroButNonzeroCount = 0;  ///< `declaredZeroButNonzero` 计数
	uint32_t undeclaredZeroCount = 0;  ///< `undeclaredZero` 计数
	uint32_t nonFiniteCount = 0;  ///< `nonFinite` 计数
	bool ok = false;  ///< 无 violation 且 readoutTailZero
};

namespace detail {

/** pass 名集合查找（小数组，线性即可）。 */
inline bool graphHasPass(std::span<const std::string_view> passes, std::string_view name) {
	return std::ranges::find(passes, name) != passes.end();
}

/** 收集一组声明 pass 里缺的那些，并返回是否全在。 */
inline bool collectMissingPasses(std::span<const std::string_view> declared,
	std::span<const std::string_view> graphPasses, std::vector<std::string>& missing) {
	bool all = true;
	for (const auto name : declared) {
		if (name.empty() || graphHasPass(graphPasses, name))
			continue;
		all = false;
		bool seen = false;
		for (const auto& existing : missing)
			seen = seen || std::string_view{existing} == name;
		if (!seen)
			missing.emplace_back(name);
	}
	return all;
}

/** 语义参数名 → 语义梯度字段（与 `upscaleTrainableParamSemanticGrads` 同源）。 */
inline float semanticGradientFor(std::string_view name,
	const UpscaleTrainableParamSemanticGrads& semantic, float raw) {
	if (name == "velocity_factor")
		return semantic.velocityFactor;
	if (name == "reactiveness_scale")
		return semantic.reactivenessScale;
	if (name == "shading_change_scale")
		return semantic.shadingChangeScale;
	if (name == "accumulation_added_per_frame")
		return semantic.accumulationAddedPerFrame;
	if (name == "min_disocclusion_accumulation")
		return semantic.minDisocclusionAccumulation;
	if (name == "sharpness")
		return semantic.sharpness;
	return raw;  // 未知名字（不应出现在真表）：退回原槽，由调用方状态分类暴露
}

/** readout[6..11] 是否全 0（含 rcasConfigGrad[1..3] 与 padding；NaN ≠ 0）。 */
inline bool readoutTailIsZero(const std::array<float, 12>& readout) {
	for (std::size_t i = 6; i < readout.size(); ++i)
		if (readout[i] != 0.0f)
			return false;
	return true;
}

/** 第 3/4 步：声明口径 ↔ 实测语义梯度（只处理有限值；顺序见文件头）。 */
inline SensitivityParamStatus classifyFinite(float semanticGradient,
	UpscaleStructuralZeroKind structuralZero, bool& violation) {
	const bool zero = semanticGradient == 0.0f;
	if (structuralZero != UpscaleStructuralZeroKind::none) {
		if (zero)
			return SensitivityParamStatus::structuralZero;
		violation = true;
		return SensitivityParamStatus::declaredZeroButNonzero;
	}
	if (zero) {
		violation = true;
		return SensitivityParamStatus::undeclaredZero;
	}
	return SensitivityParamStatus::active;
}

/** 第 1~4 步：图可达 / 有效性 → 非有限 → 声明口径分类。 */
inline SensitivityParamStatus classifyStatus(bool hasRawGradient, bool reachable, float raw,
	float semanticGradient, UpscaleStructuralZeroKind structuralZero, bool& violation) {
	if (!hasRawGradient || !reachable) {
		violation = true;
		return SensitivityParamStatus::unreachable;
	}
	if (!std::isfinite(raw) || !std::isfinite(semanticGradient)) {
		violation = true;
		return SensitivityParamStatus::nonFinite;
	}
	return classifyFinite(semanticGradient, structuralZero, violation);
}

/** 单条参数的全部派生字段（拆出保持 buildSensitivityReport 认知复杂度在护栏内）。 */
inline SensitivityParamEntry evaluateParam(const UpscaleBackwardCompletenessSpec& spec,
	const std::array<float, 12>& readout, const UpscaleTrainableParamSemanticGrads& semantic,
	std::span<const std::string_view> graphPasses) {
	SensitivityParamEntry e;
	e.name = spec.name;
	e.gradFieldIndex = spec.gradFieldIndex;
	e.structuralZero = spec.structuralZero;
	e.reason = spec.reason;
	e.forwardReachable = collectMissingPasses(spec.forwardPasses, graphPasses, e.missingPasses);
	e.adjointReachable = collectMissingPasses(spec.adjointPasses, graphPasses, e.missingPasses);
	e.seedsReachable = collectMissingPasses(spec.adjointSeedPasses, graphPasses,
		e.missingPasses);
	e.reachable = e.forwardReachable && e.adjointReachable && e.seedsReachable;
	e.hasRawGradient = spec.gradFieldIndex < readout.size()
		&& spec.gradFieldIndex != kUpscaleGradFieldUnset;
	e.rawReadoutGradient = e.hasRawGradient ? readout[spec.gradFieldIndex] : 0.0f;
	e.semanticGradient = semanticGradientFor(spec.name, semantic, e.rawReadoutGradient);
	e.status = classifyStatus(e.hasRawGradient, e.reachable, e.rawReadoutGradient,
		e.semanticGradient, e.structuralZero, e.violation);
	return e;
}

/** 按状态累加计数（穷尽 switch 无 default）。 */
inline void accumulateCount(SensitivityReport& report, SensitivityParamStatus status) {
	switch (status) {
		case SensitivityParamStatus::active: ++report.activeCount; break;
		case SensitivityParamStatus::structuralZero: ++report.structuralZeroCount; break;
		case SensitivityParamStatus::unreachable: ++report.unreachableCount; break;
		case SensitivityParamStatus::declaredZeroButNonzero:
			++report.declaredZeroButNonzeroCount;
			break;
		case SensitivityParamStatus::undeclaredZero: ++report.undeclaredZeroCount; break;
		case SensitivityParamStatus::nonFinite: ++report.nonFiniteCount; break;
	}
}

}  // namespace detail

/**
 * 构造整份敏感度报告（纯值，零设备/零 IO）。
 *
 * 分类口径按文件头 1)~5) 的固定顺序；`specs` 显式入参是为了让单测注入改坏的声明表
 * （生产调用方传 `upscaleBackwardCompletenessSpecs()`）。
 * @param readout `training_dparams_readout` 解码出的 12 float（行主序）
 * @param tunables 当前 6 旋钮（用于 sharpness 链式因子；enableSharpening 不参与）
 * @param graphPasses 图里实际存在的 pass 名集合（来源 = `/state.capabilities.passes[].name`）
 * @param specs 反向完备性声明表（顺序 = 报告参数顺序）
 * @return 报告（含逐参数分类、各状态计数与 ok）
 */
export SensitivityReport buildSensitivityReport(const std::array<float, 12>& readout,
	const UpscaleTunables& tunables, std::span<const std::string_view> graphPasses,
	std::span<const UpscaleBackwardCompletenessSpec> specs) {
	SensitivityReport report;
	report.readout = readout;
	report.readoutTailZero = detail::readoutTailIsZero(readout);
	const UpscaleTrainableParamGrads grads = upscaleTrainableParamGradsFromReadout(readout);
	const UpscaleTrainableParams params = upscaleTrainableParamsFromTunables(tunables);
	const UpscaleTrainableParamSemanticGrads semantic
		= upscaleTrainableParamSemanticGrads(grads, params);
	report.params.reserve(specs.size());
	for (const auto& spec : specs) {
		SensitivityParamEntry e = detail::evaluateParam(spec, readout, semantic, graphPasses);
		detail::accumulateCount(report, e.status);
		report.params.push_back(std::move(e));
	}
	report.ok = report.readoutTailZero && report.unreachableCount == 0
		&& report.declaredZeroButNonzeroCount == 0 && report.undeclaredZeroCount == 0
		&& report.nonFiniteCount == 0;
	return report;
}

}  // namespace Knodax
