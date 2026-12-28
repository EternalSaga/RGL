module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
/**
 * test_editor_ticket —— 跨所有权边界的一次性操作票据（kdxeditor，纯 CPU、零设备）。
 *
 * 被测 = kdx/game/editor/editor_ticket.cppm + editor_camera_pose.cppm：
 *  - TicketChannel 恰好一次、严格 FIFO、容量 8 满即拒、退场取消、二次 poll 为空；
 *  - submit/poll 任意线程、drain/cancelPending 仅 owner 线程（跨线程提交 + owner 守卫）；
 *  - 两个真实消费者：性能汇总查询只读 FramePerfTracker 唯一口径；F1 机位回执读取
 *    Camera 并保留历史 [camera_saved] 的 fps 假想 target 口径。
 *
 * 变异红线：
 *  T-M1 submit 不判容量 → 容量满用例红
 *  T-M2 drain 取队尾 / 乱序 → FIFO 用例红
 *  T-M3 poll 不删除结果 → 二次 poll 用例红
 *  T-M4 cancelPending 不结算 / 不标 cancelled → 取消用例红
 *  T-M5 去掉 owner 线程守卫 → 跨线程 drain 反向用例红
 *  T-M6 性能回执重算/不带 1% low → 性能汇总用例红
 *  T-M7 F1 fps target 只用原始 target（不取假想远点） → 机位 fps 用例红
 */
export module test_editor_ticket;

import kdxstd;
import editor_ticket;
import editor_camera_pose;
import frame_perf;
import camera;

namespace Knodax {
namespace {

struct TestOp {
	int value = 0;
};

struct TestResult {
	uint64_t ticket = 0;
	int value = 0;
	bool cancelled = false;
};

TestResult cancelTestResult(uint64_t ticket, const TestOp& op) {
	return TestResult{.ticket = ticket, .value = op.value, .cancelled = true};
}

}  // namespace

TEST_CASE("editor_ticket：每条票据恰好一次、严格 FIFO、二次 poll 为空") {
	TicketChannel<TestOp, TestResult> channel(&cancelTestResult);
	const auto first = channel.submit(TestOp{.value = 10});
	const auto second = channel.submit(TestOp{.value = 20});
	const auto third = channel.submit(TestOp{.value = 30});
	REQUIRE(first.has_value());
	REQUIRE(second.has_value());
	REQUIRE(third.has_value());
	CHECK(*first < *second);
	CHECK(*second < *third);

	std::vector<int> order;
	const size_t executed = channel.drain([&](uint64_t ticket, const TestOp& op) {
		order.push_back(op.value);
		return TestResult{.ticket = ticket, .value = op.value * 2, .cancelled = false};
	});
	CHECK(executed == 3);
	REQUIRE(order.size() == 3);
	CHECK(order[0] == 10);
	CHECK(order[1] == 20);
	CHECK(order[2] == 30);
	CHECK(channel.pending() == 0);

	const auto r1 = channel.poll(*first);
	const auto r2 = channel.poll(*second);
	const auto r3 = channel.poll(*third);
	REQUIRE(r1.has_value());
	REQUIRE(r2.has_value());
	REQUIRE(r3.has_value());
	CHECK(r1->ticket == *first);
	CHECK(r1->value == 20);
	CHECK(r2->ticket == *second);
	CHECK(r2->value == 40);
	CHECK(r3->ticket == *third);
	CHECK(r3->value == 60);
	CHECK_FALSE(channel.poll(*first).has_value());  // 二次 poll 必须为空
	CHECK_FALSE(channel.poll(*second).has_value());
	CHECK_FALSE(channel.poll(*third).has_value());
}

TEST_CASE("editor_ticket：容量 8 满即拒、不丢已有票据、drain 清空") {
	TicketChannel<TestOp, TestResult> channel(&cancelTestResult);
	std::vector<uint64_t> tickets;
	for (size_t i = 0; i < TicketChannel<TestOp, TestResult>::kCapacity; ++i) {
		const auto ticket = channel.submit(TestOp{.value = static_cast<int>(i)});
		REQUIRE(ticket.has_value());
		tickets.push_back(*ticket);
	}
	CHECK(channel.pending() == TicketChannel<TestOp, TestResult>::kCapacity);
	CHECK_FALSE(channel.submit(TestOp{.value = 999}).has_value());  // 第 9 条当场拒绝
	CHECK(channel.pending() == TicketChannel<TestOp, TestResult>::kCapacity);  // 拒绝不挤掉已有

	int drained = 0;
	CHECK(channel.drain([&](uint64_t ticket, const TestOp& op) {
		++drained;
		return TestResult{.ticket = ticket, .value = op.value};
	}) == static_cast<size_t>(channel.kCapacity));
	CHECK(drained == 8);
	// 队满被拒后、drain 后队空：下一条可以再进来（票据号继续单调）
	const auto next = channel.submit(TestOp{.value = 100});
	REQUIRE(next.has_value());
	CHECK(*next > tickets.back());
}

TEST_CASE("editor_ticket：退场取消结算未执行票据，已执行结果不受影响") {
	TicketChannel<TestOp, TestResult> channel(&cancelTestResult);
	const auto executedTicket = channel.submit(TestOp{.value = 1});
	REQUIRE(executedTicket.has_value());
	CHECK(channel.drain([](uint64_t ticket, const TestOp& op) {
		return TestResult{.ticket = ticket, .value = op.value};
	}) == 1);
	const auto cancelledA = channel.submit(TestOp{.value = 2});
	const auto cancelledB = channel.submit(TestOp{.value = 3});
	REQUIRE(cancelledA.has_value());
	REQUIRE(cancelledB.has_value());

	CHECK(channel.cancelPending() == 2);
	CHECK(channel.pending() == 0);
	CHECK(channel.cancelPending() == 0);  // 幂等
	int executedAfterCancel = 0;
	CHECK(channel.drain([&](uint64_t ticket, const TestOp& op) {
		++executedAfterCancel;
		return TestResult{.ticket = ticket, .value = op.value};
	}) == 0);
	CHECK(executedAfterCancel == 0);

	const auto done = channel.poll(*executedTicket);
	REQUIRE(done.has_value());
	CHECK_FALSE(done->cancelled);
	CHECK(done->value == 1);
	const auto ca = channel.poll(*cancelledA);
	const auto cb = channel.poll(*cancelledB);
	REQUIRE(ca.has_value());
	REQUIRE(cb.has_value());
	CHECK(ca->cancelled);
	CHECK(ca->ticket == *cancelledA);
	CHECK(ca->value == 2);
	CHECK(cb->cancelled);
	CHECK(cb->ticket == *cancelledB);
	CHECK(cb->value == 3);
	CHECK_FALSE(channel.poll(*cancelledA).has_value());
}

TEST_CASE("editor_ticket：跨线程 submit/poll 同一 API，非 owner drain 被守卫拒绝") {
	TicketChannel<TestOp, TestResult> channel(&cancelTestResult);
	constexpr size_t kCount = TicketChannel<TestOp, TestResult>::kCapacity;
	std::vector<uint64_t> tickets(kCount, 0);
	std::atomic<bool> producerOk{true};
	std::thread producer([&] {
		for (size_t i = 0; i < kCount; ++i) {
			const auto ticket = channel.submit(TestOp{.value = static_cast<int>(i)});
			if (!ticket) {
				producerOk = false;
				return;
			}
			tickets[i] = *ticket;
		}
	});
	producer.join();
	CHECK(producerOk.load());
	CHECK(channel.pending() == kCount);

	// 非 owner 线程调用 drain：必须抛 logic_error（不是静默执行）
	bool intruderThrew = false;
	std::thread intruder([&] {
		try {
			(void)channel.drain([](uint64_t ticket, const TestOp& op) {
				return TestResult{.ticket = ticket, .value = op.value};
			});
		} catch (const std::logic_error&) {
			intruderThrew = true;
		}
	});
	intruder.join();
	CHECK(intruderThrew);
	CHECK(channel.pending() == kCount);  // 被拒的 drain 不得消耗队列

	// owner 线程 drain（同一套 API）
	CHECK(channel.drain([](uint64_t ticket, const TestOp& op) {
		return TestResult{.ticket = ticket, .value = op.value + 100};
	}) == kCount);
	// 跨线程 poll：结果可从任意线程取，取完即空
	std::optional<TestResult> polled;
	std::thread consumer([&] { polled = channel.poll(tickets[0]); });
	consumer.join();
	REQUIRE(polled.has_value());
	CHECK(polled->ticket == tickets[0]);
	CHECK(polled->value == 100);
	CHECK_FALSE(channel.poll(tickets[0]).has_value());
}

TEST_CASE("editor_ticket：性能汇总查询只读 FramePerfTracker 唯一口径（含 1% low 与拒绝面）") {
	FramePerfTracker tracker;
	// 100 帧 = 99×10ms + 1×100ms：平均 10.9ms；最慢 1% = 1 帧 100ms
	for (int i = 0; i < 99; ++i)
		tracker.recordFrameIntervalMs(10.0);
	tracker.recordFrameIntervalMs(100.0);
	const auto op = EditorOp{.kind = EditorOpKind::QueryFramePerf};
	const EditorResult result = executeEditorPerfQuery(42, op, &tracker);
	CHECK(result.ok);
	CHECK_FALSE(result.cancelled);
	CHECK(result.ticket == 42);
	CHECK(result.kind == EditorOpKind::QueryFramePerf);
	CHECK(result.perf.sampleFrames == 100);
	CHECK(result.perf.frameMs == doctest::Approx(10.9));
	CHECK(result.perf.fps == doctest::Approx(1000.0 / 10.9));
	CHECK(result.perf.onePercentLowValid);
	CHECK(result.perf.onePercentLowSlowFrames == 1);
	CHECK(result.perf.onePercentLowFrameMs == doctest::Approx(100.0));
	CHECK(result.perf.onePercentLowFps == doctest::Approx(10.0));

	const EditorResult noTracker = executeEditorPerfQuery(43, op, nullptr);
	CHECK_FALSE(noTracker.ok);
	CHECK_FALSE(noTracker.cancelled);
	CHECK(noTracker.refusal.code == "perf.unavailable");
	const EditorResult wrongKind =
		executeEditorPerfQuery(44, EditorOp{.kind = EditorOpKind::LogCameraPose}, &tracker);
	CHECK_FALSE(wrongKind.ok);
	CHECK(wrongKind.refusal.code == "ticket.kind_mismatch");
}

TEST_CASE("editor_ticket：F1 机位回执读当前 Camera，保留历史 fps 假想 target 口径") {
	Camera camera;
	camera.mode = CameraMode::Trackball;
	camera.position = glm::dvec3{1.5, -2.0, 3.0};
	camera.target = glm::dvec3{4.0, 5.0, 6.0};
	// GLM_FORCE_RADIANS：radians() 是恒等，按项目约定手动换算。
	camera.fov = 45.0f * glm::pi<float>() / 180.0f;
	const auto op = EditorOp{.kind = EditorOpKind::LogCameraPose};
	const EditorResult trackball = executeEditorCameraPose(7, op, camera, nullptr);
	CHECK(trackball.ok);
	CHECK(trackball.ticket == 7);
	CHECK(trackball.kind == EditorOpKind::LogCameraPose);
	CHECK_FALSE(trackball.pose.fpsMode);
	CHECK(trackball.pose.position[0] == 1.5);
	CHECK(trackball.pose.position[2] == 3.0);
	CHECK(trackball.pose.target[0] == 4.0);
	CHECK(trackball.pose.target[1] == 5.0);
	CHECK(trackball.pose.target[2] == 6.0);
	CHECK(trackball.pose.fovDegrees == doctest::Approx(45.0));

	// fps 且 target==position：退化距离按 0.05 下限，target = position + forward*0.05
	camera.mode = CameraMode::Fps;
	camera.yaw = 0.0f;
	camera.pitch = 0.0f;
	camera.position = glm::dvec3{0.0, 0.0, 3.0};
	camera.target = camera.position;
	const EditorResult fps = executeEditorCameraPose(8, op, camera, nullptr);
	CHECK(fps.ok);
	CHECK(fps.pose.fpsMode);
	CHECK(fps.pose.target[0] == doctest::Approx(0.0));
	CHECK(fps.pose.target[1] == doctest::Approx(0.0));
	CHECK(fps.pose.target[2] == doctest::Approx(2.95));

	const EditorResult wrongKind = executeEditorCameraPose(
		9, EditorOp{.kind = EditorOpKind::QueryFramePerf}, camera, nullptr);
	CHECK_FALSE(wrongKind.ok);
	CHECK(wrongKind.refusal.code == "ticket.kind_mismatch");
}

}  // namespace Knodax
