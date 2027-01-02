module;
#include <doctest/doctest.h>
/**
 * test_sim_clock —— 每帧调度器（kdx/base/sim/sim_clock.cppm）的**无设备判据**。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 所有期望都是本文件手写的闭式值，不读被测模块的任何算式、不读 sim.lua：
 *  - 60/120 Hz 在 dt=1/120：1/120 < 1/60 ⟹ 0 步；1/120 == 1/120 ⟹ 1 步；
 *  - dt=0.1、fixed=1/60（float 域，6·fixed 恰为 0.1f）⟹ 总需 6 步：
 *    max=1 跑 1 步丢 5、max=4 跑 4 步丢 2（floor(剩余 acc / fixed)）；
 *  - clamp 0.01/0.1 在 dt=0.5：0.01 < 1/60 ⟹ 0 步；0.1 ⟹ 跑满 4 步。
 * 第一次调用前的状态初值用 REQUIRE 回读（阳性锚点先回读），否则「恒 0」会假绿。
 *
 * ## 变异红线
 *
 * M1 deterministic 改成 0 步 → 「连续 10 帧 steps 恒 1」红；
 * M2 realtime 忽略 maxSubSteps（恒 4） → 「上限 1 vs 4」红；
 * M3 stepIndex 从 1 起 / 返回前多自增 → 「首帧 = 1」「连续 10 帧 1..10」红。
 */
export module test_sim_clock;

import kdxstd;
import sim_config;   // SimTuning / SimMode
import sim_clock;    // SimClockState / SimControl / SimStepPlan / advanceSim

namespace Knodax {
namespace {

/** 显式构造（SimTuning 无成员初始化器 = 不许漏填）；每个用例自己写全四字段。 */
constexpr SimTuning tuning(SimMode mode, float hz, uint32_t maxSteps, float clamp) {
	return SimTuning{.mode = mode, .fixedHz = hz, .maxSubSteps = maxSteps,
		.frameDeltaClampSeconds = clamp};
}

}  // namespace

TEST_CASE("sim_clock：deterministic 连续 10 帧恒 1 步、步号 1..10、不丢步、不碰累积器") {
	SimClockState state;
	SimControl control(SimMode::deterministic);  // running / 1.0 / 0（T2a 默认）
	REQUIRE(!control.paused);
	REQUIRE(control.speed == 1.0f);
	REQUIRE(control.pendingSteps == 0u);
	// 阳性锚点先回读初值：步号 0、累积器 0、累计丢步 0。
	REQUIRE(state.stepIndex == 0u);
	REQUIRE(state.accumulator == 0.0f);
	REQUIRE(state.droppedTicks == 0u);
	// 预置一个非零累积器：deterministic 既不能把它清零也不能拿它折算步数。
	state.accumulator = 0.123f;
	const SimTuning sim = tuning(SimMode::deterministic, 60.0f, 4u, 0.1f);
	for (uint64_t frame = 1u; frame <= 10u; ++frame) {
		const SimStepPlan plan = advanceSim(state, sim, control, 1.0f / 240.0f);  // dt 被忽略
		CHECK(plan.stepsThisFrame == 1u);
		CHECK(plan.droppedThisFrame == 0u);
		CHECK(plan.dtSeconds == sim.fixedStepSeconds());  // T2a：表现层 dt = 固定步
		CHECK(plan.stepIndex == frame);  // 首帧 = 1（M3 红点）
		CHECK(state.stepIndex == frame);
		CHECK(state.accumulator == 0.123f);  // 不看墙钟、不消费累积器
		CHECK(state.droppedTicks == 0u);
	}
	CHECK(state.stepIndex == 10u);
}

TEST_CASE("sim_clock：deterministic 忽略负 dt / 大 dt / maxSubSteps") {
	SimClockState state;
	SimControl control(SimMode::deterministic);
	const SimTuning sim = tuning(SimMode::deterministic, 120.0f, 1u, 0.01f);
	auto p = advanceSim(state, sim, control, -5.0f);
	CHECK(p.stepsThisFrame == 1u);  // 与 realtime 的「负 dt = 0 步」相反
	CHECK(p.stepIndex == 1u);
	p = advanceSim(state, sim, control, 100.0f);
	CHECK(p.stepsThisFrame == 1u);  // 不看墙钟、不受上限 1 影响
	CHECK(p.stepIndex == 2u);
}

TEST_CASE("sim_clock：realtime 60/120 Hz 同 dt=1/120 → 0 步 vs 1 步") {
	const float dt = 1.0f / 120.0f;
	SimClockState slow;
	SimClockState fast;
	SimControl control(SimMode::realtime);
	REQUIRE(slow.stepIndex == 0u);
	REQUIRE(fast.stepIndex == 0u);
	const SimTuning hz60 = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
	const SimTuning hz120 = tuning(SimMode::realtime, 120.0f, 4u, 0.1f);
	const auto a = advanceSim(slow, hz60, control, dt);
	const auto b = advanceSim(fast, hz120, control, dt);
	CHECK(a.stepsThisFrame == 0u);
	CHECK(a.stepIndex == 0u);
	CHECK(b.stepsThisFrame == 1u);
	CHECK(b.stepIndex == 1u);
	// 低频档那一步的时间留在累积器里（不丢）：acc == dt。
	CHECK(slow.accumulator == dt);
	CHECK(fast.accumulator == 0.0f);
}

TEST_CASE("sim_clock：realtime 追步上限 1 vs 4 真承重（dt=0.1，dropped 5 vs 2）") {
	SimClockState one;
	SimClockState four;
	SimControl control(SimMode::realtime);
	REQUIRE(one.stepIndex == 0u);
	REQUIRE(four.stepIndex == 0u);
	const SimTuning t1 = tuning(SimMode::realtime, 60.0f, 1u, 0.1f);
	const SimTuning t4 = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
	const auto a = advanceSim(one, t1, control, 0.1f);
	const auto b = advanceSim(four, t4, control, 0.1f);
	CHECK(a.stepsThisFrame == 1u);
	CHECK(b.stepsThisFrame == 4u);
	// 闭式手算（float 域）：0.1f = 6 × (1/60)f；跑 1/4 步后剩余 5/2 个整步被清零。
	CHECK(a.droppedThisFrame == 5u);
	CHECK(b.droppedThisFrame == 2u);
	CHECK(a.stepIndex == 1u);
	CHECK(b.stepIndex == 4u);
	CHECK(one.accumulator == 0.0f);
	CHECK(four.accumulator == 0.0f);
	CHECK(one.droppedTicks == 5u);
	CHECK(four.droppedTicks == 2u);
}

TEST_CASE("sim_clock：realtime 安全夹 0.01 vs 0.1（dt=0.5 → 0 步 vs 4 步）") {
	SimClockState small;
	SimClockState normal;
	SimControl control(SimMode::realtime);
	const SimTuning c01 = tuning(SimMode::realtime, 60.0f, 4u, 0.01f);
	const SimTuning c1 = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
	const auto a = advanceSim(small, c01, control, 0.5f);
	const auto b = advanceSim(normal, c1, control, 0.5f);
	// 0.01 < 1/60 ⟹ 一步都跨不过；0.1 秒够 6 步，但上限 4 ⟹ 跑 4 丢 2。
	CHECK(a.stepsThisFrame == 0u);
	CHECK(a.stepIndex == 0u);
	CHECK(a.droppedThisFrame == 0u);
	CHECK(small.accumulator == c01.frameDeltaClampSeconds);  // 限幅后的值原样留着
	CHECK(b.stepsThisFrame == 4u);
	CHECK(b.droppedThisFrame == 2u);
}

TEST_CASE("sim_clock：realtime 负 dt / dt=0 → 0 步且状态一字不动") {
	SimClockState state;
	SimControl control(SimMode::realtime);
	state.accumulator = 0.05f;
	state.stepIndex = 7u;
	state.droppedTicks = 3u;
	const SimTuning sim = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
	for (const float dt : {-0.1f, 0.0f}) {
		const auto plan = advanceSim(state, sim, control, dt);
		CHECK(plan.stepsThisFrame == 0u);
		CHECK(plan.droppedThisFrame == 0u);
		CHECK(plan.stepIndex == 7u);
		CHECK(state.accumulator == 0.05f);
		CHECK(state.stepIndex == 7u);
		CHECK(state.droppedTicks == 3u);
	}
}

TEST_CASE("sim_clock：stepIndex 单调、u64、跨帧累加（含 2^32 以上）") {
	SimClockState state;
	SimControl control(SimMode::realtime);
	const SimTuning sim = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
	for (uint64_t frame = 1u; frame <= 5u; ++frame) {
		const auto plan = advanceSim(state, sim, control, 1.0f / 60.0f);
		CHECK(plan.stepsThisFrame == 1u);
		CHECK(plan.stepIndex == frame);
	}
	CHECK(state.stepIndex == 5u);
	// 空帧不回退步号。
	CHECK(advanceSim(state, sim, control, 0.0f).stepIndex == 5u);
	// u64：超过 2^32 仍逐次 +1（uint32 会在这里回绕）。
	state.stepIndex = (uint64_t{1} << 32) + 41u;
	const uint64_t big = state.stepIndex;
	const auto p = advanceSim(state, sim, control, 1.0f / 60.0f);
	CHECK(p.stepIndex == big + 1u);
	CHECK(state.stepIndex == big + 1u);
}

}  // namespace Knodax
