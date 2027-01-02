module;
#include <doctest/doctest.h>
/**
 * test_sim_control —— 会话级模拟控制（T2a，kdx/base/sim/sim_clock.cppm）的**无设备判据**。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 全部闭式手写，不读被测实现的算式：fixed = 1/60（float 域）；dt = 1/60 时 speed=1 跑 1 步、
 * speed=2 跑 2 步且 dtSeconds 翻倍；dt=1/10、speed<=0 ⟹ 0 步且累积器一字不动。
 * 状态初值一律 REQUIRE 回读（阳性锚点先回读），否则「恒 0」会假绿。
 *
 * ## 变异红线
 *
 * M1 `applySimControl` 恢复时不清 pending / step 不置 paused → 「恢复清 pending」「step 置暂停」
 *    两条红；
 * M2 deterministic 不拒绝 speed → 「deterministic speed 拒绝」红；
 * M3 `advanceSim` 单步不消费 pending（永远 1 步）→ 「step(3) 每帧 1 步」红；
 * M4 暂停帧仍算墙钟 dt / 碰累积器 → 「暂停 0 步」红。
 */
export module test_sim_control;

import kdxstd;
import sim_config;   // SimTuning / SimMode
import sim_clock;    // SimClockState / SimControl / SimControlEdit / applySimControl / advanceSim

namespace Knodax {
namespace {

/** 显式构造（SimTuning 无成员初始化器 = 不许漏填）；每个用例自己写全四字段。 */
constexpr SimTuning tuning(SimMode mode, float hz, uint32_t maxSteps, float clamp) {
	return SimTuning{.mode = mode, .fixedHz = hz, .maxSubSteps = maxSteps,
		.frameDeltaClampSeconds = clamp};
}

}  // namespace

TEST_CASE("sim_control：暂停帧 0 步、dtSeconds=0、累积器与步号不动") {
	SimClockState state;
	SimControl control(SimMode::realtime);
	state.accumulator = 0.0123f;
	state.stepIndex = 9u;
	REQUIRE(!control.paused);
	REQUIRE(applySimControl(control, SimControlEdit{.paused = true}).has_value());
	CHECK(control.paused);
	const SimTuning sim = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
	for (uint32_t frame = 0u; frame < 5u; ++frame) {
		const auto plan = advanceSim(state, sim, control, 0.1f);
		CHECK(plan.stepsThisFrame == 0u);
		CHECK(plan.dtSeconds == 0.0f);  // 相机 WASD / 动画 / 灯吃这枚 0
		CHECK(plan.stepIndex == 9u);
	}
	CHECK(state.accumulator == 0.0123f);  // 暂停不消费也不清零累积器
	CHECK(state.stepIndex == 9u);
}

TEST_CASE("sim_control：step(3) 置暂停，每帧只消费 1 步，消费完仍停") {
	SimClockState state;
	SimControl control(SimMode::realtime);
	REQUIRE(control.pendingSteps == 0u);
	REQUIRE(applySimControl(control, SimControlEdit{.step = 3u}).has_value());
	CHECK(control.paused);              // M1：step 必须置暂停
	CHECK(control.pendingSteps == 3u);
	const SimTuning sim = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
	for (uint32_t i = 1u; i <= 3u; ++i) {
		const auto plan = advanceSim(state, sim, control, 0.1f);
		CHECK(plan.stepsThisFrame == 1u);
		CHECK(plan.dtSeconds == sim.fixedStepSeconds());
		CHECK(plan.stepIndex == i);
		CHECK(control.pendingSteps == 3u - i);  // M3：必须逐帧 --
	}
	CHECK(control.paused);  // 消费完仍停
	const auto after = advanceSim(state, sim, control, 0.1f);
	CHECK(after.stepsThisFrame == 0u);
	CHECK(after.dtSeconds == 0.0f);
	CHECK(after.stepIndex == 3u);
	CHECK(control.pendingSteps == 0u);
}

TEST_CASE("sim_control：paused=false 恢复运行并清空 pending") {
	SimControl control(SimMode::realtime);
	REQUIRE(applySimControl(control, SimControlEdit{.step = 5u}).has_value());
	REQUIRE(control.pendingSteps == 5u);
	REQUIRE(applySimControl(control, SimControlEdit{.paused = false}).has_value());
	CHECK(!control.paused);
	CHECK(control.pendingSteps == 0u);  // M1：恢复必须清 pending
	SimClockState state;
	const SimTuning sim = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
	const auto plan = advanceSim(state, sim, control, 1.0f / 60.0f);
	CHECK(plan.stepsThisFrame == 1u);   // 走 realtime 累积器，不是残留的单步
	CHECK(plan.dtSeconds == 1.0f / 60.0f);
}

TEST_CASE("sim_control：step 与 paused=false 互斥，拒绝后状态不变") {
	SimControl control(SimMode::realtime);
	const auto result = applySimControl(control, SimControlEdit{.paused = false, .step = 2u});
	REQUIRE(!result.has_value());
	CHECK(result.error() == "step and paused=false are mutually exclusive");
	CHECK(!control.paused);
	CHECK(control.pendingSteps == 0u);
}

TEST_CASE("sim_control：step / speed 会话安全边界（两端接受、越界拒绝且不留半截状态）") {
	{
		SimControl c(SimMode::realtime);
		CHECK(applySimControl(c, SimControlEdit{.step = 1u}).has_value());
		CHECK(c.pendingSteps == 1u);
	}
	{
		SimControl c(SimMode::realtime);
		CHECK(applySimControl(c, SimControlEdit{.step = 10000u}).has_value());
		CHECK(c.pendingSteps == 10000u);
	}
	for (const uint32_t bad : {0u, 10001u}) {
		SimControl c(SimMode::realtime);
		const auto r = applySimControl(c, SimControlEdit{.step = bad});
		CHECK(!r.has_value());
		CHECK(!c.paused);
		CHECK(c.pendingSteps == 0u);
	}
	{
		SimControl c(SimMode::realtime);
		CHECK(applySimControl(c, SimControlEdit{.speed = 0.1f}).has_value());
		CHECK(c.speed == 0.1f);
	}
	{
		SimControl c(SimMode::realtime);
		CHECK(applySimControl(c, SimControlEdit{.speed = 8.0f}).has_value());
		CHECK(c.speed == 8.0f);
	}
	for (const float bad : {0.09f, 8.1f}) {
		SimControl c(SimMode::realtime);
		const auto r = applySimControl(c, SimControlEdit{.speed = bad});
		CHECK(!r.has_value());
		CHECK(c.speed == 1.0f);
	}
}

TEST_CASE("sim_control：deterministic 拒绝 speed != 1，speed = 1 放行且不参与调度") {
	SimControl control(SimMode::deterministic);
	const auto refused = applySimControl(control, SimControlEdit{.speed = 2.0f});
	REQUIRE(!refused.has_value());  // M2：deterministic 必须响亮拒
	CHECK(refused.error() == "speed is not supported in deterministic mode");
	CHECK(control.speed == 1.0f);   // 拒绝不留半截状态
	REQUIRE(applySimControl(control, SimControlEdit{.speed = 1.0f}).has_value());
	CHECK(control.speed == 1.0f);
	// 即便有人绕过编辑直接塞了 speed，deterministic 分支也不读它。
	control.speed = 7.0f;
	SimClockState state;
	const SimTuning sim = tuning(SimMode::deterministic, 60.0f, 4u, 0.1f);
	const auto plan = advanceSim(state, sim, control, 1.0f);
	CHECK(plan.stepsThisFrame == 1u);
	CHECK(plan.dtSeconds == sim.fixedStepSeconds());
}

TEST_CASE("sim_control：空 edit 只读不改状态") {
	SimControl control(SimMode::realtime);
	control.paused = true;
	control.pendingSteps = 4u;
	control.speed = 3.0f;
	REQUIRE(applySimControl(control, SimControlEdit{}).has_value());
	CHECK(control.paused);
	CHECK(control.pendingSteps == 4u);
	CHECK(control.speed == 3.0f);
}

TEST_CASE("sim_control：realtime speed=2 的 dt 与步数翻倍（clamp 未触及）") {
	const float dt = 1.0f / 60.0f;
	SimClockState slow;
	SimClockState fast;
	SimControl c1(SimMode::realtime);
	SimControl c2(SimMode::realtime);
	REQUIRE(c1.speed == 1.0f);
	REQUIRE(applySimControl(c2, SimControlEdit{.speed = 2.0f}).has_value());
	const SimTuning sim = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
	const auto a = advanceSim(slow, sim, c1, dt);
	const auto b = advanceSim(fast, sim, c2, dt);
	CHECK(a.stepsThisFrame == 1u);
	CHECK(b.stepsThisFrame == 2u);
	CHECK(a.dtSeconds == dt);
	CHECK(b.dtSeconds == 2.0f * dt);
}

TEST_CASE("sim_control：speed <= 0 视为 0 步 / dt=0，不碰累积器也不崩") {
	for (const float speed : {0.0f, -2.0f}) {
		SimClockState state;
		SimControl control(SimMode::realtime);
		state.accumulator = 0.0123f;
		state.stepIndex = 7u;
		control.speed = speed;  // 绕过编辑的极端值：运行期也不许崩
		const SimTuning sim = tuning(SimMode::realtime, 60.0f, 4u, 0.1f);
		const auto plan = advanceSim(state, sim, control, 0.1f);
		CHECK(plan.stepsThisFrame == 0u);
		CHECK(plan.dtSeconds == 0.0f);
		CHECK(plan.stepIndex == 7u);
		CHECK(state.accumulator == 0.0123f);
	}
}

}  // namespace Knodax
