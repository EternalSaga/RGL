module;
#include <doctest/doctest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_sensitivity_report —— 数学视图阶段 2 第 1 步敏感度分类模块（kdxbase，零设备；`just test`）。
 *
 * ## 被测契约
 *  `buildSensitivityReport`（`kdx/base/debug/sensitivity_report.cppm`）把「结构性零梯度声明 × 图可达性
 *  × 实测 dParams readout」分类成 6 态，并给出 `ok`（无 violation 且 readoutTailZero）。
 *
 *  - **阳性**：真表 `upscaleBackwardCompletenessSpecs()` + 全部声明 pass 都在的 graphPasses +
 *    readout `{1.5,0,2.5,0,0.75,2.0,0,0,0,0,0,0}` + sharpness=0.2 → `ok=true`、6 条参数、
 *    4 active / 2 structuralZero；两条结构零名字/kind/reason 精确
 *    （`reactiveness_scale` defaultZeroInput、`accumulation_added_per_frame` k1NextFrameOnly）；
 *    sharpness 语义梯度 = raw × 2·ln2·exp2(2·0.2−2)（链式因子闭式）。
 *  - **反锚 1（错结构零声明）**：把 `reactiveness_scale` 的 structuralZero 改成 none（reason 空）
 *    → `undeclaredZero`；把 `shading_change_scale` 改成 defaultZeroInput（reason 非空）→
 *    `declaredZeroButNonzero`。
 *  - **反锚 2（坏 adjoint / tail）**：`shading_change_scale` readout 置 0 → `undeclaredZero`；
 *    `reactiveness_scale` 置非 0 → `declaredZeroButNonzero`；readout[6] 或 padding readout[11]
 *    置非 0 → `readoutTailZero=false` 且 `ok=false`（不冒充状态）。
 *  - **反锚 3（图不可达）**：从 graphPasses 删 `training_reactivity_adjoint` 或
 *    `upscale_prepare_reactivity` → 对应参数 `unreachable` 且 `missingPasses` 点名该 pass、
 *    `ok=false`。
 *  - **反锚 4（非有限 / 无效 gradFieldIndex）**：`readout[0]=NaN` → `nonFinite`；
 *    拷贝真表把 `gradFieldIndex` 改成 `kUpscaleGradFieldUnset` 或 `12` → `unreachable`、
 *    `hasRawGradient=false`。
 *
 * ## 变异红线（哪个变异让我红）
 *  M1. 分类顺序把结构性零判在不可达之前 → 反锚 3 红（删 pass 后结构零参数必须 unreachable）。
 *  M2. 把 `undeclaredZero` 与 `structuralZero` 混为一谈（或反之）→ 反锚 1/2 红。
 *  M3. 不查 readout[6..11]（或只查 padding）→ 反锚 2 tail 用例红。
 *  M4. sharpness 语义梯度直接取 readout[5] 不乘链式因子 → 阳性闭式用例红。
 *  M5. 图可达性只查 forward 不查 adjoint/seed → 删 `training_reactivity_adjoint` 的用例红。
 *  M6. 无效 gradFieldIndex 直接读 readout（越界/别名）→ 反锚 4 红。
 */
export module test_sensitivity_report;

import kdxstd;
import pass_vocabulary;
import training_pass_states;
import sensitivity_report;
import upscale_param_registry;
import upscale_trainable_params;
import upscale_types;

namespace Knodax {
namespace {

/** 真表全部非空 pass 名（去重、保持声明序）。 */
std::vector<std::string_view> allDeclaredPasses() {
	std::vector<std::string_view> out;
	auto add = [&out](std::string_view name) {
		if (name.empty())
			return;
		if (std::ranges::find(out, name) == out.end())
			out.push_back(name);
	};
	for (const auto& spec : upscaleBackwardCompletenessSpecs()) {
		for (const auto p : spec.forwardPasses)
			add(p);
		for (const auto p : spec.adjointPasses)
			add(p);
		for (const auto p : spec.adjointSeedPasses)
			add(p);
	}
	return out;
}

/** 从声明的 pass 集合里删掉一个名字（反锚 3 用）。 */
std::vector<std::string_view> passesWithout(std::string_view drop) {
	std::vector<std::string_view> out;
	for (const auto p : allDeclaredPasses())
		if (p != drop)
			out.push_back(p);
	return out;
}

const SensitivityParamEntry* entryNamed(const SensitivityReport& report, std::string_view name) {
	for (const auto& e : report.params)
		if (e.name == name)
			return &e;
	return nullptr;
}

UpscaleTunables tunablesWithSharpness(float sharpness) {
	UpscaleTunables t{};
	t.sharpness = sharpness;
	return t;
}

/** 基线 readout：4 个非结构零参数非零 + 2 个结构零参数零 + tail 全零。 */
std::array<float, 12> baselineReadout() {
	return {1.5f, 0.0f, 2.5f, 0.0f, 0.75f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
}

}  // namespace

TEST_CASE("sensitivity_report: 真表阳性锚（4 active / 2 structuralZero / ok=true）") {
	const auto specs = upscaleBackwardCompletenessSpecs();
	const auto passes = allDeclaredPasses();
	const auto readout = baselineReadout();
	const auto report = buildSensitivityReport(readout, tunablesWithSharpness(0.2f), passes, specs);
	REQUIRE(report.params.size() == 6);
	CHECK(report.ok);
	CHECK(report.readoutTailZero);
	CHECK(report.activeCount == 4);
	CHECK(report.structuralZeroCount == 2);
	CHECK(report.unreachableCount == 0);
	CHECK(report.declaredZeroButNonzeroCount == 0);
	CHECK(report.undeclaredZeroCount == 0);
	CHECK(report.nonFiniteCount == 0);
	// 参数顺序 = 声明表顺序
	for (std::size_t i = 0; i < specs.size(); ++i)
		CHECK(report.params[i].name == specs[i].name);

	const auto* vel = entryNamed(report, "velocity_factor");
	const auto* react = entryNamed(report, "reactiveness_scale");
	const auto* shading = entryNamed(report, "shading_change_scale");
	const auto* added = entryNamed(report, "accumulation_added_per_frame");
	const auto* minDis = entryNamed(report, "min_disocclusion_accumulation");
	const auto* sharp = entryNamed(report, "sharpness");
	REQUIRE(vel != nullptr);
	REQUIRE(react != nullptr);
	REQUIRE(shading != nullptr);
	REQUIRE(added != nullptr);
	REQUIRE(minDis != nullptr);
	REQUIRE(sharp != nullptr);
	CHECK(vel->status == SensitivityParamStatus::active);
	CHECK(shading->status == SensitivityParamStatus::active);
	CHECK(minDis->status == SensitivityParamStatus::active);
	CHECK(sharp->status == SensitivityParamStatus::active);
	CHECK(react->status == SensitivityParamStatus::structuralZero);
	CHECK(added->status == SensitivityParamStatus::structuralZero);
	CHECK(react->structuralZero == UpscaleStructuralZeroKind::defaultZeroInput);
	CHECK(added->structuralZero == UpscaleStructuralZeroKind::k1NextFrameOnly);
	CHECK(sensitivityStructuralZeroKindName(react->structuralZero) == "defaultZeroInput");
	CHECK(sensitivityStructuralZeroKindName(added->structuralZero) == "k1NextFrameOnly");
	CHECK(sensitivityStructuralZeroKindName(UpscaleStructuralZeroKind::none) == "none");
	CHECK(react->reason.find("upscale_default_reactivity_mask") != std::string_view::npos);
	CHECK(added->reason.find("history detach") != std::string_view::npos);
	for (const auto name : {"active", "structuralZero", "unreachable", "declaredZeroButNonzero",
		 "undeclaredZero", "nonFinite"}) {
		bool found = false;
		for (int s = 0; s < 6; ++s)
			found = found
				|| sensitivityParamStatusName(static_cast<SensitivityParamStatus>(s)) == name;
		CHECK_MESSAGE(found, "状态词表缺：" << name);
	}
	// 语义梯度：
	CHECK(vel->semanticGradient == readout[0]);
	CHECK(shading->semanticGradient == readout[2]);
	CHECK(minDis->semanticGradient == readout[4]);
	CHECK(sharp->rawReadoutGradient == readout[5]);  // 原槽 = dL/d rcasConfig[0]
	// sharpness 链式因子闭式：dL/dsharp = raw * 2*ln2 * exp2(2*0.2 - 2)
	const float expectedSharp = readout[5]
		* ((2.0f * std::log(2.0f)) * std::exp2(2.0f * 0.2f - 2.0f));
	CHECK_MESSAGE(std::abs(sharp->semanticGradient - expectedSharp)
			<= 1e-6f * std::max(1.0f, std::abs(expectedSharp)),
		"got " << sharp->semanticGradient << " expected " << expectedSharp);
	CHECK(sharp->semanticGradient != sharp->rawReadoutGradient);
}

TEST_CASE("sensitivity_report: 反锚 1（错结构零声明 → undeclaredZero / declaredZeroButNonzero）") {
	const auto specs = upscaleBackwardCompletenessSpecs();
	std::vector<UpscaleBackwardCompletenessSpec> bad(specs.begin(), specs.end());
	for (auto& spec : bad) {
		if (spec.name == "reactiveness_scale") {
			spec.structuralZero = UpscaleStructuralZeroKind::none;
			spec.reason = "";
		}
		if (spec.name == "shading_change_scale") {
			spec.structuralZero = UpscaleStructuralZeroKind::defaultZeroInput;
			spec.reason = "注入的结构零声明";
		}
	}
	const auto report = buildSensitivityReport(baselineReadout(), tunablesWithSharpness(0.2f),
		allDeclaredPasses(), bad);
	CHECK_FALSE(report.ok);
	const auto* react = entryNamed(report, "reactiveness_scale");
	const auto* shading = entryNamed(report, "shading_change_scale");
	REQUIRE(react != nullptr);
	REQUIRE(shading != nullptr);
	CHECK(react->status == SensitivityParamStatus::undeclaredZero);
	CHECK(react->violation);
	CHECK(shading->status == SensitivityParamStatus::declaredZeroButNonzero);
	CHECK(shading->violation);
	CHECK(report.undeclaredZeroCount == 1);
	CHECK(report.declaredZeroButNonzeroCount == 1);
}

TEST_CASE("sensitivity_report: 反锚 2（坏 adjoint 读数与 readout tail 非零）") {
	const auto specs = upscaleBackwardCompletenessSpecs();
	const auto passes = allDeclaredPasses();
	{
		auto readout = baselineReadout();
		readout[2] = 0.0f;   // shading_change_scale 声明非结构零却量到 0
		readout[1] = 0.25f;  // reactiveness_scale 声明结构零却量到非零
		const auto report
			= buildSensitivityReport(readout, tunablesWithSharpness(0.2f), passes, specs);
		CHECK_FALSE(report.ok);
		const auto* shading = entryNamed(report, "shading_change_scale");
		const auto* react = entryNamed(report, "reactiveness_scale");
		REQUIRE(shading != nullptr);
		REQUIRE(react != nullptr);
		CHECK(shading->status == SensitivityParamStatus::undeclaredZero);
		CHECK(shading->violation);
		CHECK(react->status == SensitivityParamStatus::declaredZeroButNonzero);
		CHECK(react->violation);
		CHECK(report.readoutTailZero);
	}
	for (const std::size_t tailIndex : {6u, 8u, 9u, 11u}) {
		auto readout = baselineReadout();
		readout[tailIndex] = 1e-3f;
		const auto report
			= buildSensitivityReport(readout, tunablesWithSharpness(0.2f), passes, specs);
		CHECK_FALSE(report.readoutTailZero);
		CHECK_FALSE(report.ok);
		// tail 非零不额外造状态：6 条参数仍按自身槽位分类（4 active / 2 structuralZero）。
		CHECK(report.activeCount == 4);
		CHECK(report.structuralZeroCount == 2);
	}
}

TEST_CASE("sensitivity_report: 反锚 3（图不可达 → unreachable + 缺失 pass 点名）") {
	const auto specs = upscaleBackwardCompletenessSpecs();
	const auto readout = baselineReadout();
	{
		const auto passes = passesWithout(kTrainingReactivityAdjointState);
		const auto report
			= buildSensitivityReport(readout, tunablesWithSharpness(0.2f), passes, specs);
		CHECK_FALSE(report.ok);
		const auto* react = entryNamed(report, "reactiveness_scale");
		const auto* vel = entryNamed(report, "velocity_factor");
		REQUIRE(react != nullptr);
		REQUIRE(vel != nullptr);
		CHECK(react->status == SensitivityParamStatus::unreachable);
		CHECK(react->violation);
		CHECK_FALSE(react->adjointReachable);
		CHECK(react->reachable == false);
		CHECK(std::ranges::find(react->missingPasses, std::string(kTrainingReactivityAdjointState))
			!= react->missingPasses.end());
		// 不声明 training_reactivity_adjoint 的参数仍 active（不是整表全红）。
		CHECK(vel->status == SensitivityParamStatus::active);
		CHECK(report.unreachableCount == 4);
	}
	{
		const auto passes = passesWithout(kUpscalePrepareReactivityState);
		const auto report
			= buildSensitivityReport(readout, tunablesWithSharpness(0.2f), passes, specs);
		CHECK_FALSE(report.ok);
		const auto* shading = entryNamed(report, "shading_change_scale");
		REQUIRE(shading != nullptr);
		CHECK(shading->status == SensitivityParamStatus::unreachable);
		CHECK_FALSE(shading->forwardReachable);
		CHECK(std::ranges::find(shading->missingPasses, std::string(kUpscalePrepareReactivityState))
			!= shading->missingPasses.end());
	}
}

TEST_CASE("sensitivity_report: 反锚 4（非有限 readout / 无效 gradFieldIndex）") {
	const auto specs = upscaleBackwardCompletenessSpecs();
	const auto passes = allDeclaredPasses();
	{
		auto readout = baselineReadout();
		readout[0] = std::numeric_limits<float>::quiet_NaN();
		const auto report
			= buildSensitivityReport(readout, tunablesWithSharpness(0.2f), passes, specs);
		CHECK_FALSE(report.ok);
		const auto* vel = entryNamed(report, "velocity_factor");
		REQUIRE(vel != nullptr);
		CHECK(vel->status == SensitivityParamStatus::nonFinite);
		CHECK(vel->violation);
		CHECK(report.nonFiniteCount == 1);
	}
	{
		auto readout = baselineReadout();
		readout[5] = std::numeric_limits<float>::infinity();
		const auto report
			= buildSensitivityReport(readout, tunablesWithSharpness(0.2f), passes, specs);
		CHECK_FALSE(report.ok);
		const auto* sharp = entryNamed(report, "sharpness");
		REQUIRE(sharp != nullptr);
		CHECK(sharp->status == SensitivityParamStatus::nonFinite);
		CHECK(sharp->violation);
	}
	for (const uint8_t invalidIndex : {static_cast<uint8_t>(kUpscaleGradFieldUnset),
			 static_cast<uint8_t>(12)}) {
		std::vector<UpscaleBackwardCompletenessSpec> bad(specs.begin(), specs.end());
		for (auto& spec : bad)
			if (spec.name == "velocity_factor")
				spec.gradFieldIndex = invalidIndex;
		const auto report = buildSensitivityReport(baselineReadout(), tunablesWithSharpness(0.2f),
			passes, bad);
		CHECK_FALSE(report.ok);
		const auto* vel = entryNamed(report, "velocity_factor");
		REQUIRE(vel != nullptr);
		CHECK(vel->status == SensitivityParamStatus::unreachable);
		CHECK(vel->violation);
		CHECK_FALSE(vel->hasRawGradient);
		CHECK(vel->rawReadoutGradient == 0.0f);
		CHECK(report.unreachableCount == 1);
	}
}

}  // namespace Knodax
