/**
 * test_config_reload_hook —— 帧边界挂点的**组合追加**契约（纯 CPU，零设备）。
 *
 * 被测 = `kdx/frame/ecs.cppm` 的 `appendConfigReloadHook`。它存在的理由是一条实测 bug：
 * `wireHotReload` 先挂编辑器 doc drain，末尾再用 `ctx().emplace<ConfigReloadHook>` 挂文件
 * 热重载；而 entt 的 `registry_context::emplace` 走 `dense_map::try_emplace`——同类型已存在
 * 时**不替换**、返回旧对象 ⟹ 文件热重载整条没进链，日志照样打「hot_reload: 已启动」，
 * 但改 `scene.lua` / `camera.lua` 永不触发（假绿）。反过来把 doc 放后面也一样会丢。
 *
 * 判据形态：
 *   · 装配序 = 执行序（三条动作按 A/B/C 追加，调用一次得 "ABC"）；
 *   · 空动作不建钩子（否则 `configReloadTick` 的「钩子存在但 poll 为空」从没接线变成接了没跑）；
 *   · 已有钩子但 poll 为空时，新动作能补上（不丢、不 bad_function_call）；
 *   · 不做去重（同一动作追加两次就该跑两次——调用方自己负责只加一次）。
 *
 * 变异红线（改源码哪一行，照抄即可重放）：
 *   M1 把 `appendConfigReloadHook` 改回无条件 `ctx().emplace` → 「装配序」用例的 log 只剩 "A"
 *      （try_emplace 吞掉后两条），红；
 *   M2 把 `prev(); next();` 改成 `next(); prev();` → 同一用例的 log 变成 "CBA" 红；
 *   M3 删掉 `if (!poll) return;` → 「空动作不建钩子」用例的 `find == nullptr` 红；
 *   M4 在「已有钩子但 poll 为空」分支也走 `prev()` → 该用例 `std::bad_function_call` 红；
 *   M5 给追加加去重（同函数指针只留一份）→ 「同一动作追加两次跑两次」用例红。
 */
module;
#include <doctest/doctest.h>
#include <entt/entt.hpp>  // entt 非模块化（被测模块同款 GMF include）

export module test_config_reload_hook;

import kdxstd;
import ecs;

using namespace Knodax;

namespace {

/** 追加一条只往日志里写一个字符的动作（字符序 = 调用序，便于一眼看出覆盖/乱序）。 */
void appendTag(entt::registry& rg, std::string& log, char tag) {
	appendConfigReloadHook(rg, [&log, tag] { log.push_back(tag); });
}

}  // namespace

TEST_CASE("appendConfigReloadHook 空 registry：新建钩子，调用几次跑几次") {
	entt::registry rg;
	// 阳性锚点先自证：追加之前 ctx 里确实没有钩子（否则“新建”那半边从没跑到）
	CHECK(rg.ctx().find<ConfigReloadHook>() == nullptr);

	int calls = 0;
	appendConfigReloadHook(rg, [&calls] { ++calls; });
	auto* hook = rg.ctx().find<ConfigReloadHook>();
	REQUIRE(hook != nullptr);
	REQUIRE(static_cast<bool>(hook->poll));
	CHECK(calls == 0);  // 追加只入链，不执行
	hook->poll();
	CHECK(calls == 1);
	hook->poll();
	CHECK(calls == 2);
}

TEST_CASE("appendConfigReloadHook 装配序 = 执行序：后追加的动作排在链尾，旧链一条不丢") {
	entt::registry rg;
	std::string log;
	appendTag(rg, log, 'A');
	appendTag(rg, log, 'B');
	appendTag(rg, log, 'C');
	CHECK(log.empty());  // 阳性锚点：追加阶段一次都没跑（不是边加边执行）

	auto* hook = rg.ctx().find<ConfigReloadHook>();
	REQUIRE(hook != nullptr);
	hook->poll();
	CHECK_MESSAGE(log == "ABC",
		"log 实得 '" << log << "'——M1（无条件 emplace + try_emplace）只剩 'A'，M2（先 next 后 prev）是 'CBA'");
}

TEST_CASE("appendConfigReloadHook 空动作：不建钩子，也不截断已有链") {
	entt::registry bare;
	appendConfigReloadHook(bare, {});
	CHECK_MESSAGE(bare.ctx().find<ConfigReloadHook>() == nullptr,
		"空动作建了钩子 ⟹ configReloadTick 会看到“已接线”却什么都不跑（M3）");

	std::string log;
	appendTag(bare, log, 'A');
	appendConfigReloadHook(bare, {});  // 链已存在，空动作不许把 A 换掉
	auto* hook = bare.ctx().find<ConfigReloadHook>();
	REQUIRE(hook != nullptr);
	hook->poll();
	CHECK(log == "A");
}

TEST_CASE("appendConfigReloadHook 已有钩子但 poll 为空：新动作补进去，不丢也不崩") {
	entt::registry rg;
	rg.ctx().emplace<ConfigReloadHook>(ConfigReloadHook{});
	std::string log;
	appendTag(rg, log, 'B');
	auto* hook = rg.ctx().find<ConfigReloadHook>();
	REQUIRE(hook != nullptr);
	REQUIRE(static_cast<bool>(hook->poll));
	CHECK_NOTHROW(hook->poll());  // M4（对空 prev 调 ()）会在这里 bad_function_call
	CHECK(log == "B");
}

TEST_CASE("appendConfigReloadHook 不做去重：同一动作追加两次就执行两次") {
	entt::registry rg;
	int calls = 0;
	auto action = [&calls] { ++calls; };
	appendConfigReloadHook(rg, action);
	appendConfigReloadHook(rg, action);
	auto* hook = rg.ctx().find<ConfigReloadHook>();
	REQUIRE(hook != nullptr);
	hook->poll();
	CHECK_MESSAGE(calls == 2, "去重会吞掉第二个装配点（M5）——由调用方保证只加一次");
}

TEST_CASE("appendConfigReloadHook 按 registry 隔离：两条链互不串") {
	entt::registry a;
	entt::registry b;
	std::string log;
	appendTag(a, log, 'a');
	appendTag(b, log, 'b');

	REQUIRE(a.ctx().find<ConfigReloadHook>() != nullptr);
	REQUIRE(b.ctx().find<ConfigReloadHook>() != nullptr);
	a.ctx().find<ConfigReloadHook>()->poll();
	CHECK(log == "a");
	b.ctx().find<ConfigReloadHook>()->poll();
	CHECK(log == "ab");
}