module;
/**
 * test_upscale_optimizer —— 阶段 3B-2b-4 dev-only host 优化器纯逻辑契约（kdxbase，零设备）。
 *
 * ## 被测
 *   `upscale_optimizer`：SGD/Adam 一步更新、注册表合法域 clamp（上下界取
 *   `UpscaleParamSpec` 单源）、结构性零梯度不动、步数上限、非有限梯度守卫、确定性、
 *   候选参数文本格式（6 个 snake_case 语义键 + 注释头 + 逐字节可复现）。
 *
 * ## 期望值出处（独立于被测实现）
 *   · SGD：直接按 `θ' = clamp(θ - lr·g)` 在测试内用 double 独立算 → 收窄 float 比对位；
 *   · Adam 首步/两步：离线用独立 double 脚本算出的 f32 位模式硬编码（0x3f666667 等），
 *     不是把被测公式再抄一遍；
 *   · 合法域：注册表 6 项 `domainMin/domainMax` 的字面期望（0/1、0/∞、0/1、-1/1、0/1）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1 SGD 符号写成 `θ + lr·g` → SGD 期望位红；
 *  M2 Adam 去掉 bias correction / β^t 递推错 → 硬编码首步/两步位红；
 *  M3 去掉域 clamp（或把 clamp 换成手抄常量换了来源）→ 域 clamp 用例红；
 *  M4 非有限梯度不归零 / clamp 后不守卫 → NaN 用例红；
 *  M5 结构性零梯度改了参数位 → 零梯度用例红；
 *  M6 steps 上限失效（多步/提前早退）→ 步数上限用例红；
 *  M7 候选文本漏键/键序变/数值不随参数变 → 候选文本用例红；
 *  M8 两次同输入步进结果不逐位一致 → 确定性用例红。
 */
#include <doctest/doctest.h>
#include <initializer_list>

export module test_upscale_optimizer;

import kdxstd;
import upscale_types;  // 含 export import 的 upscale_optimizer_contract（TrainingOptimizerKind）
import upscale_optimizer;
import upscale_param_registry;

namespace Knodax {
namespace {

uint32_t bits(float v) { return std::bit_cast<uint32_t>(v); }

UpscaleOptimizerState makeState(TrainingOptimizerKind kind, float lr, uint32_t maxSteps) {
	UpscaleOptimizerState s;
	s.kind = kind;
	s.learningRate = lr;
	s.maxSteps = maxSteps;
	return s;
}

UpscaleOptimizerParamValues makeGrads(float velocity, float reactiveness,
	float shading, float accumulation, float minDisocc, float sharpness) {
	return {velocity, reactiveness, shading, accumulation, minDisocc, sharpness};
}

}  // namespace

TEST_CASE("upscale_optimizer：6 参数键名/顺序与注册表首期 6 项单源一致 + 合法域") {
	REQUIRE(kUpscaleOptimizerParamNames.size() == 6u);
	const std::array<double, 6> expectedLo{0.0, 0.0, 0.0, 0.0, -1.0, 0.0};
	const std::array<double, 6> expectedHi{1.0, std::numeric_limits<double>::infinity(),
		std::numeric_limits<double>::infinity(), 1.0, 1.0, 1.0};
	for (size_t i = 0; i < kUpscaleOptimizerParamNames.size(); ++i) {
		const UpscaleParamSpec* spec = findUpscaleParam(kUpscaleOptimizerParamNames[i]);
		REQUIRE(spec != nullptr);
		CHECK(spec->firstPhaseTrainable);
		CHECK(spec->domainMin == expectedLo[i]);
		CHECK(spec->domainMax == expectedHi[i]);
	}
	// 固定序与 UpscaleTunables 字段一致（用 distinct 值验证不串位）。
	UpscaleTunables t;
	t.velocityFactor = 0.11f;
	t.reactivenessScale = 0.22f;
	t.shadingChangeScale = 0.33f;
	t.accumulationAddedPerFrame = 0.44f;
	t.minDisocclusionAccumulation = 0.55f;
	t.sharpness = 0.66f;
	const auto arr = upscaleSemanticTunableArray(t);
	CHECK(arr[0] == 0.11f);
	CHECK(arr[1] == 0.22f);
	CHECK(arr[2] == 0.33f);
	CHECK(arr[3] == 0.44f);
	CHECK(arr[4] == 0.55f);
	CHECK(arr[5] == 0.66f);
	UpscaleTunables back;
	upscaleApplySemanticTunables(back, arr);
	CHECK(back.enableSharpening == t.enableSharpening);
	CHECK(upscaleSemanticTunableArray(back) == arr);
}

TEST_CASE("upscale_optimizer：SGD θ' = clamp(θ - lr·g) 逐位对拍 + 域 clamp + 零梯度不动") {
	UpscaleOptimizerState st = makeState(TrainingOptimizerKind::sgd, 0.5f, 0u);
	UpscaleTunables t;
	const UpscaleTunables initial = t;
	const auto grads = makeGrads(0.1f, -0.5f, 0.25f, 0.3f, -0.7f, 0.02f);
	CHECK(upscaleOptimizerStep(st, grads, t));
	CHECK(st.stepCount == 1u);
	// 独立 double 参考（期望值不抄实现）。
	const auto expect = [](double old, double lr, float grad) {
		const double g = static_cast<double>(grad);
		const double scaled = lr * g;
		return static_cast<float>(old - scaled);
	};
	CHECK(bits(t.velocityFactor) == bits(expect(1.0, 0.5, 0.1)));
	CHECK(bits(t.reactivenessScale) == bits(expect(1.0, 0.5, -0.5)));
	CHECK(bits(t.shadingChangeScale) == bits(expect(1.0, 0.5, 0.25)));
	CHECK(bits(t.accumulationAddedPerFrame)
		== bits(expect(static_cast<double>(initial.accumulationAddedPerFrame), 0.5, 0.3)));
	CHECK(bits(t.minDisocclusionAccumulation)
		== bits(expect(static_cast<double>(initial.minDisocclusionAccumulation), 0.5, -0.7)));
	CHECK(bits(t.sharpness) == bits(expect(static_cast<double>(initial.sharpness), 0.5, 0.02)));

	// 域 clamp：大 lr 推越界 → 落在注册表域边界（不越界、不静默）。
	UpscaleOptimizerState big = makeState(TrainingOptimizerKind::sgd, 1000.0f, 0u);
	UpscaleTunables t2;
	const auto clampGrads = makeGrads(1.0f, -1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
	CHECK(upscaleOptimizerStep(big, clampGrads, t2));
	CHECK(t2.velocityFactor == 0.0f);
	CHECK(t2.reactivenessScale > 0.0f);
	CHECK(t2.shadingChangeScale == 0.0f);
	CHECK(t2.accumulationAddedPerFrame == 0.0f);
	CHECK(t2.minDisocclusionAccumulation == -1.0f);
	CHECK(t2.sharpness == 0.0f);
	// 反方向推越界。
	UpscaleOptimizerState big2 = makeState(TrainingOptimizerKind::sgd, 1000.0f, 0u);
	UpscaleTunables t3;
	const auto clampGradsNeg = makeGrads(-1.0f, 1.0f, -1.0f, -1.0f, -1.0f, -1.0f);
	CHECK(upscaleOptimizerStep(big2, clampGradsNeg, t3));
	CHECK(t3.velocityFactor == 1.0f);
	CHECK(t3.reactivenessScale == 0.0f);
	CHECK(t3.shadingChangeScale > 0.0f);
	CHECK(t3.accumulationAddedPerFrame == 1.0f);
	CHECK(t3.minDisocclusionAccumulation == 1.0f);
	CHECK(t3.sharpness == 1.0f);

	// 结构性零梯度：6 字段全 0 → 参数位逐位不变，但 step 计数 +1。
	UpscaleOptimizerState zero = makeState(TrainingOptimizerKind::sgd, 500.0f, 0u);
	UpscaleTunables tz;
	const UpscaleTunables before = tz;
	CHECK(upscaleOptimizerStep(zero, makeGrads(0, 0, 0, 0, 0, 0), tz));
	CHECK(zero.stepCount == 1u);
	CHECK(bits(tz.velocityFactor) == bits(before.velocityFactor));
	CHECK(bits(tz.reactivenessScale) == bits(before.reactivenessScale));
	CHECK(bits(tz.shadingChangeScale) == bits(before.shadingChangeScale));
	CHECK(bits(tz.accumulationAddedPerFrame) == bits(before.accumulationAddedPerFrame));
	CHECK(bits(tz.minDisocclusionAccumulation) == bits(before.minDisocclusionAccumulation));
	CHECK(bits(tz.sharpness) == bits(before.sharpness));
}

TEST_CASE("upscale_optimizer：非有限梯度按 0 计 + 非有限结果保留旧值；steps 上限/kinds") {
	// NaN/Inf 梯度 → 按 0 处理，参数位不变。
	UpscaleOptimizerState st = makeState(TrainingOptimizerKind::sgd, 10.0f, 0u);
	UpscaleTunables t;
	const UpscaleTunables before = t;
	const float nanv = std::numeric_limits<float>::quiet_NaN();
	const float infv = std::numeric_limits<float>::infinity();
	CHECK(upscaleOptimizerStep(st, makeGrads(nanv, infv, -infv, nanv, 0.0f, nanv), t));
	CHECK(bits(t.velocityFactor) == bits(before.velocityFactor));
	CHECK(bits(t.reactivenessScale) == bits(before.reactivenessScale));
	CHECK(bits(t.shadingChangeScale) == bits(before.shadingChangeScale));
	CHECK(bits(t.accumulationAddedPerFrame) == bits(before.accumulationAddedPerFrame));
	CHECK(bits(t.sharpness) == bits(before.sharpness));

	// optimizer=none：不步进、不增计数、参数不变。
	UpscaleOptimizerState off = makeState(TrainingOptimizerKind::none, 1.0f, 0u);
	UpscaleTunables toff = before;
	CHECK_FALSE(upscaleOptimizerStep(off, makeGrads(1, 1, 1, 1, 1, 1), toff));
	CHECK(off.stepCount == 0u);
	CHECK(bits(toff.sharpness) == bits(before.sharpness));

	// steps 上限：maxSteps=2 执行两步，第三步早退（计数/参数都不动）。
	UpscaleOptimizerState capped = makeState(TrainingOptimizerKind::sgd, 0.1f, 2u);
	UpscaleTunables tc;
	const auto g = makeGrads(0.1f, 0.1f, 0.1f, 0.1f, 0.1f, 0.05f);
	CHECK(upscaleOptimizerStep(capped, g, tc));
	CHECK(upscaleOptimizerStep(capped, g, tc));
	CHECK(capped.stepCount == 2u);
	const UpscaleTunables afterTwo = tc;
	CHECK_FALSE(upscaleOptimizerStep(capped, g, tc));
	CHECK(capped.stepCount == 2u);
	CHECK(bits(tc.sharpness) == bits(afterTwo.sharpness));
	CHECK(upscaleOptimizerExhausted(capped));
}

TEST_CASE("upscale_optimizer：Adam 首步/两步硬编码位对拍 + 确定性") {
	// 期望值 = 离线独立 double 脚本（β1=0.9/β2=0.999/ε=1e-8/lr=0.1，默认 tunables，
	// grads=(0.1,-0.02,0.03,0,-0.04,0.005)）算出的 f32 位模式。
	UpscaleOptimizerState st = makeState(TrainingOptimizerKind::adam, 0.1f, 0u);
	UpscaleTunables t;
	const auto g = makeGrads(0.1f, -0.02f, 0.03f, 0.0f, -0.04f, 0.005f);
	CHECK(upscaleOptimizerStep(st, g, t));
	CHECK(st.stepCount == 1u);
	CHECK(bits(t.velocityFactor) == 0x3f666667u);
	CHECK(bits(t.reactivenessScale) == 0x3f8cccccu);
	CHECK(bits(t.shadingChangeScale) == 0x3f666667u);
	CHECK(bits(t.accumulationAddedPerFrame) == 0x3eaaaaabu);
	CHECK(bits(t.minDisocclusionAccumulation) == 0xbe6eeef1u);
	CHECK(bits(t.sharpness) == 0x3dcccce8u);
	CHECK(upscaleOptimizerStep(st, g, t));
	CHECK(st.stepCount == 2u);
	CHECK(bits(t.velocityFactor) == 0x3f4cccceu);
	CHECK(bits(t.reactivenessScale) == 0x3f999998u);
	CHECK(bits(t.shadingChangeScale) == 0x3f4cccceu);
	CHECK(bits(t.accumulationAddedPerFrame) == 0x3eaaaaabu);
	CHECK(bits(t.minDisocclusionAccumulation) == 0xbe08888cu);
	CHECK(bits(t.sharpness) == 0x34d75fbdu);

	// 确定性：同输入两跑逐位一致（含 Adam m/v/β^t 状态）。
	UpscaleOptimizerState s1 = makeState(TrainingOptimizerKind::adam, 0.05f, 0u);
	UpscaleOptimizerState s2 = makeState(TrainingOptimizerKind::adam, 0.05f, 0u);
	UpscaleTunables a;
	UpscaleTunables b;
	for (int i = 0; i < 3; ++i) {
		CHECK(upscaleOptimizerStep(s1, g, a));
		CHECK(upscaleOptimizerStep(s2, g, b));
	}
	CHECK(s1.stepCount == s2.stepCount);
	CHECK(s1.adamM == s2.adamM);
	CHECK(s1.adamV == s2.adamV);
	CHECK(s1.adamBeta1Pow == s2.adamBeta1Pow);
	CHECK(s1.adamBeta2Pow == s2.adamBeta2Pow);
	CHECK(upscaleSemanticTunableArray(a) == upscaleSemanticTunableArray(b));
}

TEST_CASE("upscale_optimizer：候选参数文本 6 键/值对账/确定性/随参数变") {
	UpscaleOptimizerState st = makeState(TrainingOptimizerKind::sgd, 12.5f, 0u);
	UpscaleTunables t;
	CHECK(upscaleOptimizerStep(st, makeGrads(0, 0, 0, 0, 0, -0.01f), t));
	const std::string text = upscaleTrainingCandidateText(t, st);
	CHECK(text.find("optimizer = sgd, step = 1, learning_rate = 12.5") != std::string::npos);
	for (const std::string_view key : kUpscaleOptimizerParamNames) {
		CHECK_MESSAGE(text.find(std::string{key} + " = ") != std::string::npos,
			"候选文本缺键: " << key);
	}
	CHECK(text.find("sharpness = 0.32499998807907104") != std::string::npos);
	// 确定性：同状态两次生成逐字节相同。
	CHECK(upscaleTrainingCandidateText(t, st) == text);
	// 参数变了文本跟着变（不是写死常量）。
	UpscaleTunables t2 = t;
	t2.sharpness = 0.5f;
	CHECK(upscaleTrainingCandidateText(t2, st) != text);
	CHECK(upscaleTrainingCandidateText(t2, st).find("sharpness = 0.5") != std::string::npos);
	// none 状态不产步进（候选文本只在步进后写）。
	UpscaleOptimizerState none = makeState(TrainingOptimizerKind::none, 0.0f, 0u);
	UpscaleTunables tn;
	CHECK_FALSE(upscaleOptimizerStep(none, makeGrads(1, 1, 1, 1, 1, 1), tn));
	CHECK(none.stepCount == 0u);
}

}  // namespace Knodax
