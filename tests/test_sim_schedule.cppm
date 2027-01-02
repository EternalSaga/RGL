module;
#include <doctest/doctest.h>
/**
 * test_sim_schedule —— 每帧调度环（kdx/base/sim/sim_schedule.cppm）的**无设备判据**。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 所有期望都是本文件手写的闭式值，不读被测模块的算式：把第 i 次 push 的 FrameTime
 * 填成 `frameId = 100+i`、`stepIndex = 1000+i`、`steps = i % 3`、`dropped = i % 2`，
 * 于是快照第 j 条应逐字段等于「第几次 push」经环形映射后的那一帧——闭式可算，
 * 不靠实现自己回读自己。覆盖用例同样手写第 6 条 / 第 kCapacity+5 条的四个字段。
 * 阳性锚点先回读初始 total / mode / droppedTicks（恒 0 的状态最容易让断言假绿），
 * 确认初值后再 push。
 *
 * ## 变异红线（哪个变异让我红）
 *
 * M1 环形覆盖索引用错（从旧端覆盖，槽写成 `kCapacity-1 - total%kCapacity`）或
 *    `snapshot` 不按「oldest..末尾 + 0..oldest-1」拼接 → 覆盖用例的首条/末条/
 *    逐条顺序红；
 * M2 `droppedTicks` 不累加（恒 0 / 取最后一帧）→ 「丢步累加」用例红；
 * M3 `total` 封顶成 `min(total, capacity)` → 「容量+5」用例的 total 断言红；
 * M4 `mode` 不回读构造参数（恒 realtime）→ deterministic 档的 mode 用例红。
 */
export module test_sim_schedule;

import kdxstd;
import sim_schedule;  // SimSchedule / SimScheduleEntry / kCapacity
import sim_config;    // SimMode
import frame_time;    // FrameTime

namespace Knodax {
namespace {

/** 第 index 次 push 的闭式输入：四字段都随序号变，避开退化值。 */
FrameTime frameAt(uint32_t index) {
	return FrameTime{
		.frameId = 100u + index,
		.dtSeconds = 0.016f,
		.stepIndex = 1000u + static_cast<uint64_t>(index),
		.stepsThisFrame = index % 3u,
		.droppedThisFrame = index % 2u,
	};
}

/** 快照第 slot 条应等于第 index 次 push；逐字段核对，不拿实现回读实现。 */
void checkEntry(const SimScheduleEntry& entry, uint32_t index) {
	CHECK(entry.frameId == 100u + index);
	CHECK(entry.stepIndex == 1000u + static_cast<uint64_t>(index));
	CHECK(entry.stepsThisFrame == index % 3u);
	CHECK(entry.droppedThisFrame == index % 2u);
}

}  // namespace

TEST_CASE("sim_schedule：初始快照空、total/dropped=0、mode 回读（阳性锚点先回读）") {
	SimSchedule realtime(SimMode::realtime);
	// 阳性锚点：被测动作还没发生时先回读初值，否则「恒 0」和「实现正确」长得一样。
	REQUIRE(realtime.total() == 0u);
	REQUIRE(realtime.droppedTicks() == 0u);
	REQUIRE(realtime.mode() == SimMode::realtime);
	REQUIRE(realtime.snapshot().empty());

	SimSchedule deterministic(SimMode::deterministic);
	REQUIRE(deterministic.total() == 0u);
	REQUIRE(deterministic.snapshot().empty());
	REQUIRE(deterministic.mode() == SimMode::deterministic);  // M4 红点
}

TEST_CASE("sim_schedule：连续 push 3 条 → 快照旧→新、逐字段") {
	SimSchedule schedule(SimMode::realtime);
	REQUIRE(schedule.total() == 0u);  // 阳性锚点先回读
	for (uint32_t i = 0u; i < 3u; ++i)
		schedule.push(frameAt(i));

	REQUIRE(schedule.total() == 3u);
	const auto entries = schedule.snapshot();
	REQUIRE(entries.size() == 3u);
	for (uint32_t i = 0u; i < 3u; ++i)
		checkEntry(entries[i], i);  // 旧→新，M2 在覆盖用例里另有红点
}

TEST_CASE("sim_schedule：push kCapacity+5 条 → 长度=容量、首条第 6 条、末条第 kCapacity+5 条") {
	SimSchedule schedule(SimMode::deterministic);
	const uint32_t n = SimSchedule::kCapacity + 5u;
	for (uint32_t i = 0u; i < n; ++i)
		schedule.push(frameAt(i));

	CHECK(schedule.total() == static_cast<uint64_t>(n));  // M3 红点：total 可超容量
	const auto entries = schedule.snapshot();
	REQUIRE(entries.size() == SimSchedule::kCapacity);
	// 覆盖从第 6 条（index=5）开始：写入槽 = index % capacity，最旧槽 = total % capacity = 5。
	checkEntry(entries.front(), 5u);         // M1/M2 红点
	checkEntry(entries.back(), n - 1u);      // 最新一条
	for (uint32_t j = 0u; j < SimSchedule::kCapacity; ++j)
		checkEntry(entries[j], 5u + j);      // 逐条顺序（M2 红点）
}

TEST_CASE("sim_schedule：droppedTicks 累加（0 与正值交错、含超过容量的覆盖）") {
	SimSchedule schedule(SimMode::realtime);
	REQUIRE(schedule.droppedTicks() == 0u);  // 阳性锚点先回读
	uint64_t expected = 0u;
	for (uint32_t i = 0u; i < SimSchedule::kCapacity + 3u; ++i) {
		const uint32_t dropped = (i % 4u == 1u) ? 3u : 0u;  // 交错：0,3,0,0,0,3,...
		FrameTime ft = frameAt(i);
		ft.droppedThisFrame = dropped;
		schedule.push(ft);
		expected += dropped;
		CHECK(schedule.droppedTicks() == expected);  // M3 红点：每帧都查，不只查末尾
	}
	CHECK(schedule.droppedTicks() == 387u);  // 515 帧里 129 帧各丢 3 步
}

TEST_CASE("sim_schedule：mode 回读 + total 逐次递增（与容量无关）") {
	SimSchedule schedule(SimMode::deterministic);
	CHECK(schedule.mode() == SimMode::deterministic);
	for (uint32_t i = 0u; i < 5u; ++i) {
		schedule.push(frameAt(i));
		CHECK(schedule.total() == static_cast<uint64_t>(i + 1u));
	}
	CHECK(schedule.mode() == SimMode::deterministic);  // push 不改策略
	REQUIRE(schedule.snapshot().size() == 5u);
	CHECK(schedule.snapshot().back().frameId == 104u);
}

}  // namespace Knodax
