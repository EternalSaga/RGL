module;
#include <doctest/doctest.h>

/**
 * test_frame_perf —— 引擎侧高频性能测量源的**纯 CPU 判据**（被测 = kdx/base/core/frame_perf.cppm）
 *
 * 期望值出处（独立于被测实现的手算闭式值）：
 * - 16 ms/帧 → frameMs = 16、fps = 1000/16 = 62.5。
 * - 窗口 600、灌入 1..605 ms → 仅留最近 600（6..605）：
 *   frameMs = (6+605)/2 = 305.5，fps = 1000/305.5，lastFrameMs = 605；
 *   最慢 6 帧 = 600..605 → 1% low 均值 = 602.5、1000/602.5。
 * - 100 样本 99×10 + 1×100 → 总时长 1090、frameMs = 10.9、fps = 1000/10.9；
 *   slowCount = max(1, ceil(100×0.01)) = 1 → 1% low = 100 ms / 10 fps。
 * - 600 样本 594×10 + 6×94 → 总时长 6504、frameMs = 10.84、fps = 1000/10.84；
 *   slowCount = 6 → 1% low = 94 ms / 1000/94 fps。
 * - 150 样本 148×10 + 1×40 + 1×80 → slowCount = ceil(1.5) = 2 →
 *   最慢两帧 (80+40)/2 = 60 ms / 1000/60 fps（钉住 ceil，floor 会给出 80 ms）。
 *
 * 变异红线（改坏被测实现后逐条点名红，还原后绿）：
 * - M1 去掉环形覆盖（只保留最旧 / 越界写）→ 「窗口 600 灌入 605」用例红
 *   （sampleFrames / lastFrameMs / frameMs / 1% low 四处同时错位）。
 * - M2 1% low 用**最快**而非最慢，或去掉 ceil / max(1, ...) → 100 样本阳性锚点、
 *   600 混合慢帧、150 样本 ceil 三用例红。
 * - M3 样本不足仍标 valid（删掉 100 下限）→ 「99 样本反向」用例红。
 * - M4 fps 不取窗口平均帧时长的倒数（直接抄 frameMs 或逐帧 fps 平均）→
 *   「16ms→62.5」与「100 样本→10 fps」用例红。
 * - M5 忽略 std::isfinite / >0 检查 → 「非法输入」用例红。
 * - M6 recordFrameTimeNs 倒退时推进基准 → 「时钟倒退」用例红（下一帧 delta 不再是 16ms）。
 */
export module test_frame_perf;

import kdxstd;
import frame_perf;

namespace Knodax {

TEST_CASE("frame_perf: 空 tracker 与 reset 后 summary 全 0、invalid") {
	FramePerfTracker tracker;
	const auto checkEmpty = [](const FramePerfSummary& s) {
		CHECK(s.sampleSequence == 0u);
		CHECK(s.sampleFrames == 0u);
		CHECK(s.windowFrames == kFramePerfWindowFrames);
		CHECK(s.windowFrames == 600u);
		CHECK(s.fps == 0.0);
		CHECK(s.frameMs == 0.0);
		CHECK(s.lastFrameMs == 0.0);
		CHECK_FALSE(s.onePercentLowValid);
		CHECK(s.onePercentLowFps == 0.0);
		CHECK(s.onePercentLowFrameMs == 0.0);
		CHECK(s.onePercentLowSlowFrames == 0u);
	};
	checkEmpty(tracker.summary());

	// 阳性锚点：先让窗口非空，再 reset 回出厂态（否则「空 tracker 全 0」可能只是空转）
	tracker.recordFrameIntervalMs(16.0);
	tracker.recordFrameIntervalMs(20.0);
	REQUIRE(tracker.summary().sampleSequence == 2u);
	tracker.reset();
	checkEmpty(tracker.summary());

	// reset 还要清时间戳基准：重新首帧仍不产样本
	tracker.recordFrameTimeNs(1000000000ull);
	checkEmpty(tracker.summary());
}

TEST_CASE("frame_perf: recordFrameTimeNs 首帧只建基准，随后固定 16ms → fps=62.5") {
	FramePerfTracker tracker;
	tracker.recordFrameTimeNs(1000000000ull);
	CHECK(tracker.summary().sampleSequence == 0u);
	CHECK(tracker.summary().sampleFrames == 0u);
	CHECK(tracker.summary().lastFrameMs == 0.0);

	tracker.recordFrameTimeNs(1016000000ull);  // +16ms
	tracker.recordFrameTimeNs(1032000000ull);  // +16ms
	tracker.recordFrameTimeNs(1048000000ull);  // +16ms
	const FramePerfSummary s = tracker.summary();
	CHECK(s.sampleSequence == 3u);
	CHECK(s.sampleFrames == 3u);
	CHECK(s.windowFrames == 600u);
	CHECK(s.frameMs == doctest::Approx(16.0).epsilon(1e-12));
	CHECK(s.fps == doctest::Approx(62.5).epsilon(1e-12));
	CHECK(s.lastFrameMs == doctest::Approx(16.0).epsilon(1e-12));
	CHECK_FALSE(s.onePercentLowValid);
	CHECK(s.onePercentLowFps == 0.0);
	CHECK(s.onePercentLowFrameMs == 0.0);
	CHECK(s.onePercentLowSlowFrames == 0u);
}

TEST_CASE("frame_perf: 窗口 600 灌入 605 个不同值 → 只保留最近 600") {
	FramePerfTracker tracker;
	for (uint32_t i = 1u; i <= 605u; ++i)
		tracker.recordFrameIntervalMs(static_cast<double>(i));

	const FramePerfSummary s = tracker.summary();
	CHECK(s.sampleSequence == 605u);
	CHECK(s.sampleFrames == kFramePerfWindowFrames);
	CHECK(s.windowFrames == 600u);
	CHECK(s.lastFrameMs == doctest::Approx(605.0).epsilon(1e-12));
	// 仅留 6..605：均值 (6+605)/2 = 305.5（若留最旧 1..600 则是 300.5）
	CHECK(s.frameMs == doctest::Approx(305.5).epsilon(1e-12));
	CHECK(s.fps == doctest::Approx(1000.0 / 305.5).epsilon(1e-12));
	// 最慢 6 帧 600..605 → 平均 602.5
	REQUIRE(s.onePercentLowValid);
	CHECK(s.onePercentLowSlowFrames == 6u);
	CHECK(s.onePercentLowFrameMs == doctest::Approx(602.5).epsilon(1e-12));
	CHECK(s.onePercentLowFps == doctest::Approx(1000.0 / 602.5).epsilon(1e-12));
}

TEST_CASE("frame_perf: 1% low 阳性锚点 100 样本 99×10ms + 1×100ms") {
	FramePerfTracker tracker;
	for (uint32_t i = 0u; i < 99u; ++i)
		tracker.recordFrameIntervalMs(10.0);
	tracker.recordFrameIntervalMs(100.0);

	const FramePerfSummary s = tracker.summary();
	CHECK(s.sampleSequence == 100u);
	CHECK(s.sampleFrames == 100u);
	CHECK(s.frameMs == doctest::Approx(10.9).epsilon(1e-12));
	CHECK(s.fps == doctest::Approx(1000.0 / 10.9).epsilon(1e-12));
	CHECK(s.lastFrameMs == doctest::Approx(100.0).epsilon(1e-12));
	REQUIRE(s.onePercentLowValid);
	CHECK(s.onePercentLowSlowFrames == 1u);
	CHECK(s.onePercentLowFrameMs == doctest::Approx(100.0).epsilon(1e-12));
	CHECK(s.onePercentLowFps == doctest::Approx(10.0).epsilon(1e-12));
}

TEST_CASE("frame_perf: 600 样本混 6 个 94ms 慢帧 → 最慢 6 帧平均") {
	FramePerfTracker tracker;
	for (uint32_t i = 0u; i < 600u; ++i)
		tracker.recordFrameIntervalMs((i % 100u == 0u) ? 94.0 : 10.0);

	const FramePerfSummary s = tracker.summary();
	CHECK(s.sampleSequence == 600u);
	CHECK(s.sampleFrames == 600u);
	CHECK(s.frameMs == doctest::Approx(6504.0 / 600.0).epsilon(1e-12));
	CHECK(s.fps == doctest::Approx(1000.0 / (6504.0 / 600.0)).epsilon(1e-12));
	CHECK(s.lastFrameMs == doctest::Approx(10.0).epsilon(1e-12));
	REQUIRE(s.onePercentLowValid);
	CHECK(s.onePercentLowSlowFrames == 6u);
	CHECK(s.onePercentLowFrameMs == doctest::Approx(94.0).epsilon(1e-12));
	CHECK(s.onePercentLowFps == doctest::Approx(1000.0 / 94.0).epsilon(1e-12));
}

TEST_CASE("frame_perf: 150 样本 slowCount=ceil(1.5)=2，取 80 与 40 的平均") {
	FramePerfTracker tracker;
	for (uint32_t i = 0u; i < 148u; ++i)
		tracker.recordFrameIntervalMs(10.0);
	tracker.recordFrameIntervalMs(40.0);
	tracker.recordFrameIntervalMs(80.0);

	const FramePerfSummary s = tracker.summary();
	REQUIRE(s.onePercentLowValid);
	CHECK(s.onePercentLowSlowFrames == 2u);
	CHECK(s.onePercentLowFrameMs == doctest::Approx(60.0).epsilon(1e-12));
	CHECK(s.onePercentLowFps == doctest::Approx(1000.0 / 60.0).epsilon(1e-12));
}

TEST_CASE("frame_perf: 样本不足反向 99 样本 → 1% low invalid 且字段为 0") {
	FramePerfTracker tracker;
	for (uint32_t i = 0u; i < 99u; ++i)
		tracker.recordFrameIntervalMs(10.0);

	const FramePerfSummary s = tracker.summary();
	CHECK(kFramePerfOnePercentMinSamples == 100u);
	CHECK(s.sampleSequence == 99u);
	CHECK(s.sampleFrames == 99u);
	CHECK(s.frameMs == doctest::Approx(10.0).epsilon(1e-12));
	CHECK(s.fps == doctest::Approx(100.0).epsilon(1e-12));
	CHECK_FALSE(s.onePercentLowValid);
	CHECK(s.onePercentLowFps == 0.0);
	CHECK(s.onePercentLowFrameMs == 0.0);
	CHECK(s.onePercentLowSlowFrames == 0u);
}

TEST_CASE("frame_perf: 0/负数/NaN/Inf 忽略且窗口不变") {
	FramePerfTracker tracker;
	tracker.recordFrameIntervalMs(10.0);
	const FramePerfSummary before = tracker.summary();
	REQUIRE(before.sampleSequence == 1u);
	REQUIRE(before.sampleFrames == 1u);
	REQUIRE(before.frameMs == doctest::Approx(10.0).epsilon(1e-12));

	const double bad[] = {
		0.0, -1.0, -0.0001,
		std::numeric_limits<double>::quiet_NaN(),
		std::numeric_limits<double>::infinity(),
		-std::numeric_limits<double>::infinity(),
	};
	for (double v : bad)
		tracker.recordFrameIntervalMs(v);

	const FramePerfSummary after = tracker.summary();
	CHECK(after.sampleSequence == before.sampleSequence);
	CHECK(after.sampleFrames == before.sampleFrames);
	CHECK(after.frameMs == doctest::Approx(before.frameMs).epsilon(1e-12));
	CHECK(after.lastFrameMs == doctest::Approx(before.lastFrameMs).epsilon(1e-12));

	// 非法样本不得占用环形槽：随后一个合法样本应正确替换/追加
	tracker.recordFrameIntervalMs(20.0);
	const FramePerfSummary next = tracker.summary();
	CHECK(next.sampleSequence == 2u);
	CHECK(next.sampleFrames == 2u);
	CHECK(next.frameMs == doctest::Approx(15.0).epsilon(1e-12));
	CHECK(next.lastFrameMs == doctest::Approx(20.0).epsilon(1e-12));
}

TEST_CASE("frame_perf: recordFrameTimeNs 倒退/相等不产样本且不推进基准") {
	FramePerfTracker tracker;
	tracker.recordFrameTimeNs(1000000000ull);  // 建基准，无样本
	tracker.recordFrameTimeNs(1016000000ull);  // +16ms
	tracker.recordFrameTimeNs(1032000000ull);  // +16ms
	REQUIRE(tracker.summary().sampleSequence == 2u);

	tracker.recordFrameTimeNs(1016000000ull);  // 倒退 16ms：忽略
	tracker.recordFrameTimeNs(1000ull);        // 大幅倒退：忽略且不把基准拉到 1000
	tracker.recordFrameTimeNs(1032000000ull);  // 相等：忽略
	CHECK(tracker.summary().sampleSequence == 2u);
	CHECK(tracker.summary().lastFrameMs == doctest::Approx(16.0).epsilon(1e-12));

	// 下一帧与上一个**受理**的 1032000000 求差 = 16ms，而非巨大 delta 或 0.000001ms
	tracker.recordFrameTimeNs(1048000000ull);
	const FramePerfSummary s = tracker.summary();
	CHECK(s.sampleSequence == 3u);
	CHECK(s.sampleFrames == 3u);
	CHECK(s.frameMs == doctest::Approx(16.0).epsilon(1e-12));
	CHECK(s.fps == doctest::Approx(62.5).epsilon(1e-12));
	CHECK(s.lastFrameMs == doctest::Approx(16.0).epsilon(1e-12));
}

}  // namespace Knodax
