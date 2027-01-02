module;
#include <doctest/doctest.h>
#include <initializer_list>  // modules 环境坑：花括号列表不随 import 带进来
#include <cmath>             // std::fmod（闭式期望的独立来源，不抄被测实现）
/**
 * test_animation_state —— **逐实例**动画状态的时间数学判据（kdxbase，零设备）。
 *
 * 被测 = kdx/base/assets/animation.cppm 的 `sampleTime` / `instanceFrameTime` / `animationFinished`
 * （P3-play 新增）+ `wrapTime`（既有，作为循环臂的对照）。全部输入是浮点与步号，
 * 期望值写成闭式常量（手算的 0.35 / 1.0 / 0.0），不从被测函数反推。
 *
 * ## 为什么这三条值得单独钉
 * 它们是「宝箱开到一半就不会再动」「主角的 walk 从换 clip 那一步起算」这两件事的**全部**算术。
 * 帧循环侧（`animation:instance` 的 `resolveInstanceAnimation`）只做"读哪个字段、调哪个函数"，
 * 把算术提纯到这里 = 截图跑一次才能验的东西少一格。
 *
 * ## 变异红线（改哪个 → 哪条红）
 *  M1 `sampleTime` 的 `loop=false` 分支改回 `wrapTime(t, duration)` → 「一次性片段夹到末帧」红
 *     （t=1.7 / duration=1.0 会回卷成 0.7，宝箱盖从"全开"弹回"七分开"）。
 *  M2 `sampleTime` 的 `loop=true` 分支改成 `std::min(t, duration)` → 「循环臂回卷」红
 *     （主角 walk 走到 80 帧后卡住不动，而 M1 的变异不会让它红 = 两条臂互不掩盖）。
 *  M3 `duration <= 0` 的兜底删掉 → 「零时长 clip 恒 0」红（单帧 `base` clip 会走到 fmod/0 = NaN）。
 *  M4 `instanceFrameTime` 先各自 `static_cast<float>` 再相减 → 「步号差在整数域算」红
 *     （stepIndex 1e7 量级下 float 差被舍入成 0，帧驱动时间冻结）。
 *  M5 `animationFinished` 去掉 `!loop` 守卫 → 「循环片段永不 finished」红（idle 一帧就被判完）。
 *  M6 步号回退（stepIndex < startStep）不夹 0 → 「回退按 0 处理」红（返回负时间）。
 */
export module test_animation_state;

import kdxstd;
import animation;

namespace Knodax {
namespace {

constexpr float kEps = 1e-6f;

/** 采样时刻的闭式对照：循环臂自己用 fmod 算一遍，不叫被测函数。 */
float closedFormWrap(float t, float duration) {
	float r = std::fmod(t, duration);
	return r < 0.0f ? r + duration : r;
}

}  // namespace

TEST_CASE("sampleTime：loop=false 夹到末帧（一次性片段停在最后一帧）") {
	// 未到末帧：原值透传（不夹上界之外）。
	CHECK(std::abs(sampleTime(0.35f, 1.0f, false) - 0.35f) <= kEps);
	// 恰好末帧：等于 duration（夹取是闭区间，末帧是"开到位"这一帧）。
	CHECK(std::abs(sampleTime(1.0f, 1.0f, false) - 1.0f) <= kEps);
	// 越过末帧：停在 duration，**不**回卷（M1 的变异在这里红：wrapTime 会给 0.7）。
	CHECK(std::abs(sampleTime(1.7f, 1.0f, false) - 1.0f) <= kEps);
	CHECK(std::abs(sampleTime(39.0f, 1.0f, false) - 1.0f) <= kEps);
	// 负时间夹到 0（不许把负数喂进 applyClip 的关键帧查找）。
	CHECK(std::abs(sampleTime(-0.5f, 1.0f, false) - 0.0f) <= kEps);
}

TEST_CASE("sampleTime：loop=true 与 wrapTime 逐位同（循环臂一条算式都不换）") {
	for (const float t : {-0.1f, 0.0f, 0.3f, 1.0f, 2.5f, 121.9f})
		for (const float duration : {1.0f, 2.0f, 1.3333f}) {
			CHECK(sampleTime(t, duration, true) == wrapTime(t, duration));
			CHECK(std::abs(sampleTime(t, duration, true) - closedFormWrap(t, duration)) <= kEps);
		}
	// 整周期回到 0（M2 的变异在这里红：min 夹取会给 duration，主角/宝箱的循环姿态当场卡死）。
	CHECK(std::abs(sampleTime(1.0f, 1.0f, true) - 0.0f) <= kEps);
	CHECK(std::abs(sampleTime(2.5f, 1.0f, true) - 0.5f) <= kEps);
}

TEST_CASE("sampleTime：duration<=0 两条臂都恒 0（单帧 base clip / 脏时长）") {
	CHECK(sampleTime(0.5f, 0.0f, true) == 0.0f);
	CHECK(sampleTime(0.5f, 0.0f, false) == 0.0f);   // M3：删兜底 → NaN 或除零
	CHECK(sampleTime(-1.0f, -2.0f, false) == 0.0f);
	CHECK(sampleTime(1e6f, 0.0f, true) == 0.0f);
}

TEST_CASE("instanceFrameTime：步号差在整数域算，时间 = 差 × frameSeconds × speed") {
	constexpr float kFrame = 1.0f / 60.0f;
	CHECK(instanceFrameTime(10u, 10u, kFrame, 1.0f) == 0.0f);  // 换 clip 当帧 = 0
	CHECK(std::abs(instanceFrameTime(40u, 10u, kFrame, 1.0f) - 0.5f) <= kEps);
	CHECK(std::abs(instanceFrameTime(40u, 10u, kFrame, 2.0f) - 1.0f) <= kEps);
	// M4：先转 float 再相减时，1e7 量级步号的差会被舍入掉（ULP(1e7f) = 1.0）。
	const uint64_t big = 10'000'000ull;
	CHECK(std::abs(instanceFrameTime(big + 30u, big, kFrame, 1.0f) - 0.5f) <= kEps);
	CHECK(instanceFrameTime(big, big, kFrame, 1.0f) == 0.0f);
	// M6：步号回退（装配/回卷写错）按 0，不返回负时间。
	CHECK(instanceFrameTime(5u, 9u, kFrame, 1.0f) == 0.0f);
}

TEST_CASE("animationFinished：只有 loop=false 且真越过末帧才算播完") {
	CHECK(animationFinished(1.0f, 1.0f, false) == true);
	CHECK(animationFinished(1.7f, 1.0f, false) == true);
	CHECK(animationFinished(0.9f, 1.0f, false) == false);
	CHECK(animationFinished(0.0f, 1.0f, false) == false);
	CHECK(animationFinished(99.0f, 1.0f, true) == false);  // M5：循环片段永不 finished
	CHECK(animationFinished(99.0f, 0.0f, false) == false);  // 零时长不算"播完"，它恒在 0
}

}  // namespace Knodax
