module;
#include <doctest/doctest.h>

/**
 * test_frame_time —— 确定性 T0 的**纯函数判据**（被测 = kdx/base/core/frame_time.cppm）
 *
 * 期望值出处（独立于被测实现的手算值）：
 * - 首帧 now=1000、prev=1000 ⟹ 间隔 0 ⟹ dt=0、frameId=0（0 起）。
 * - 第二帧 now=1016.7 ⟹ 间隔 16.7 ms ⟹ dt≈0.0167（float 域，容差 1e-4）。
 * - 卡顿 500 ms 被限幅到显式给定的 maxDeltaSeconds（恰好，不取近似）；
 *   T1a 起该值由 sim.lua 填：0.1 与 0.05 两档各测一次。
 * - 时钟倒退 100 ms 夹到 0，不出现负数。
 *
 * 变异红线（改坏被测实现后逐条点名红，还原后绿）：
 * 1. 去掉上限 clamp（只夹下限） → 「上限」用例红：500 ms 不再是恰好 0.1。
 * 2. 去掉下限 clamp（只夹上限） → 「负增量」用例红：-100 ms 会变成负数。
 * 3. `nextFrameId` 移到 `FrameTime ft{...}` 之前自增 → 「正常推进」用例红：
 *    首帧 frameId 变成 1（本用例先钉初值再推进，是判据的阳性锚点）。
 * 4. **advanceFrame 忽略 clock.maxDeltaSeconds、硬编码 0.1** → 新增的 0.05 用例红：
 *    500 ms 输入必须恰好夹到 0.05（M2 红点）。
 *
 * 期望值出处：0.1 / 0.05 是测试自己写死的闭式限幅值，不从被测实现读取；
 * `FrameClock.maxDeltaSeconds` 无成员初始化器，每个用例都必须显式填写。
 *
 * 零行为变化说明：这些数就是改前 ecs_impl 帧循环里 `dt` 与 `frame` 的数值序列，
 * 算式逐字搬过来（float 域 + 同一运算顺序）。
 */
export module test_frame_time;

import kdxstd;
import frame_time;

namespace Knodax {

TEST_CASE("advanceFrame：首帧 dt=0 / frameId=0，第二帧 dt≈16.7ms（阳性锚点：先钉初值）") {
	FrameClock clock;
	clock.maxDeltaSeconds = 0.1f;
	// 🔴 阳性锚点：先证明起始状态就是设计值，再推进（否则「返回 0」可能只是空转）
	CHECK(clock.prevTicksMs == 0.0f);
	CHECK(clock.nextFrameId == 0u);
	CHECK(clock.maxDeltaSeconds == 0.1f);

	clock.prevTicksMs = 1000.0f;
	const FrameTime first = advanceFrame(clock, 1000.0f);
	CHECK(first.frameId == 0u);
	CHECK(first.dtSeconds == 0.0f);
	CHECK(clock.prevTicksMs == 1000.0f);   // 基准已推进到本帧采样
	CHECK(clock.nextFrameId == 1u);        // 下一帧号已出厂（返回前推进）

	const FrameTime second = advanceFrame(clock, 1016.7f);
	CHECK(second.frameId == 1u);
	CHECK(second.dtSeconds == doctest::Approx(0.0167f).epsilon(1e-4));
	CHECK(clock.prevTicksMs == 1016.7f);
	CHECK(clock.nextFrameId == 2u);
}

TEST_CASE("advanceFrame：卡顿 500ms 恰好限幅到显式给定的 0.1s") {
	FrameClock clock;
	clock.prevTicksMs = 1000.0f;
	clock.maxDeltaSeconds = 0.1f;
	const FrameTime ft = advanceFrame(clock, 1500.0f);
	CHECK(ft.dtSeconds == 0.1f);
	CHECK(ft.dtSeconds <= 0.1f);
	CHECK(clock.prevTicksMs == 1500.0f);
}

TEST_CASE("advanceFrame：限幅值来自 clock（0.05s 档，500ms 输入恰好夹到 0.05）") {
	FrameClock clock;
	clock.prevTicksMs = 1000.0f;
	clock.maxDeltaSeconds = 0.05f;
	// 阳性锚点：先回读被填进去的值，再让被测动作跑
	REQUIRE(clock.maxDeltaSeconds == 0.05f);
	const FrameTime ft = advanceFrame(clock, 1500.0f);
	CHECK(ft.dtSeconds == 0.05f);      // 逐位相等，不用 Approx
	CHECK(ft.dtSeconds < 0.1f);        // 反向：硬编码 0.1 的实现在这里必红
	CHECK(clock.prevTicksMs == 1500.0f);
}

TEST_CASE("advanceFrame：时钟倒退不产生负 dt") {
	FrameClock clock;
	clock.prevTicksMs = 1000.0f;
	clock.maxDeltaSeconds = 0.1f;
	const FrameTime ft = advanceFrame(clock, 900.0f);
	CHECK(ft.dtSeconds == 0.0f);
	CHECK(ft.dtSeconds >= 0.0f);
	CHECK(clock.prevTicksMs == 900.0f);   // 倒退也照记基准，不把旧值留下
}

TEST_CASE("advanceFrame：帧号从 0 起、逐帧 +1、单调连续") {
	FrameClock clock;
	clock.prevTicksMs = 100.0f;
	clock.maxDeltaSeconds = 0.1f;
	for (uint32_t i = 0; i < 12u; ++i) {
		const FrameTime ft = advanceFrame(clock, 100.0f + static_cast<float>(i) * 16.0f);
		CHECK(ft.frameId == i);
		CHECK(ft.dtSeconds >= 0.0f);
		CHECK(ft.dtSeconds <= 0.1f);
	}
	CHECK(clock.nextFrameId == 12u);
}

}  // namespace Knodax
