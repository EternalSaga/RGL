module;
#include <doctest/doctest.h>
/**
 * test_game_events —— 中性语义事件队列的纯逻辑判据（kdxbase，零设备、毫秒级）。
 *
 * ## 变异红线
 *
 * G1 `push` 丢掉名字或 `hasPosition` →「带位置事件逐字段」红；
 * G2 `drain` 只拷贝不清空 →「drain 清空」红（第二帧会读到上一帧事件）；
 * G3 `pushAt` 接受空名字 / 非有限坐标 →「非法事件被丢弃」红；
 * G4 颠倒事件顺序 →「保持发出顺序」红；
 * G5 `clear` 不清空或 `empty/size` 反转 →「clear 与计数」红。
 */
export module test_game_events;

import kdxstd;
import game_events;

namespace Knodax {
namespace {

}  // namespace

TEST_CASE("game_events：带位置与无位置事件逐字段、保持顺序（G1/G4）") {
	GameEventQueue queue;
	CHECK(queue.empty());
	CHECK(queue.size() == 0u);

	queue.pushAt("play.footstep", 1.25, 2.5, -3.75);
	queue.push("play.ping");
	queue.pushAt("play.chest_opened", 4.0, 0.5, 2.0);
	REQUIRE(queue.size() == 3u);
	CHECK_FALSE(queue.empty());

	const auto events = queue.drain();
	REQUIRE(events.size() == 3u);
	CHECK(events[0].name == "play.footstep");
	CHECK(events[0].hasPosition == true);
	CHECK(events[0].x == 1.25);
	CHECK(events[0].y == 2.5);
	CHECK(events[0].z == -3.75);
	CHECK(events[1].name == "play.ping");
	CHECK(events[1].hasPosition == false);
	CHECK(events[1].x == 0.0);
	CHECK(events[1].y == 0.0);
	CHECK(events[1].z == 0.0);
	CHECK(events[2].name == "play.chest_opened");
	CHECK(events[2].hasPosition == true);
	CHECK(events[2].x == 4.0);
	CHECK(events[2].y == 0.5);
	CHECK(events[2].z == 2.0);
}

TEST_CASE("game_events：drain 取走后清空（G2），下一帧不串事件") {
	GameEventQueue queue;
	queue.pushAt("frame0", 1.0, 2.0, 3.0);
	const auto first = queue.drain();
	REQUIRE(first.size() == 1u);
	CHECK(queue.empty());
	CHECK(queue.size() == 0u);
	const auto second = queue.drain();  // 不清空时会在这里再拿到 frame0
	CHECK(second.empty());
}

TEST_CASE("game_events：空名字与非有限坐标被丢弃（G3）") {
	GameEventQueue queue;
	queue.push("");
	queue.pushAt("", 1.0, 2.0, 3.0);
	queue.pushAt("bad.nan", std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0);
	queue.pushAt("bad.inf", 0.0, std::numeric_limits<double>::infinity(), 0.0);
	queue.pushAt("bad.neginf", 0.0, 0.0, -std::numeric_limits<double>::infinity());
	CHECK(queue.empty());

	queue.pushAt("ok", 0.0, 0.0, 0.0);
	const auto events = queue.drain();
	REQUIRE(events.size() == 1u);
	CHECK(events[0].name == "ok");
	CHECK(events[0].hasPosition == true);
}

TEST_CASE("game_events：clear 丢弃全部事件（G5）") {
	GameEventQueue queue;
	queue.pushAt("a", 1.0, 2.0, 3.0);
	queue.push("b");
	REQUIRE(queue.size() == 2u);
	queue.clear();
	CHECK(queue.empty());
	CHECK(queue.drain().empty());
}

}  // namespace Knodax
