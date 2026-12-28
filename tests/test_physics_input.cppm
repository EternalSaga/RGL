module;
#include <doctest/doctest.h>
#include <entt/entt.hpp>
export module test_physics_input;

/**
 * 物理输入翻译（被测 = kdx/scene/physics_scene_impl.cppm::physicsInputSystem，纯 CPU 零设备）。
 *
 * 它现在是「InputActions 的 physics.* 按下沿 → PhysicsActions」的一拍翻译，不再读遗留
 * InputEvents。判据的核心是**边沿而不是电平**：按住 F 的第二帧 pressed=false，必须不再置位。
 *
 * 变异红线：
 *  P-M1  把 pressed 改回 held（电平）→ 「held-only 不触发」用例红
 *  P-M2  删掉某条动作的 if（如 reset）→ 「三条动作各自对应」用例红
 *  P-M3  动作名拼错（physics.throw → throw）→ 名字不匹配用例红
 *  P-M4  缺 InputActions 时不解引用（直接 get）→ 「缺 ctx 安全 no-op」用例崩/红
 */

import kdxstd;
import input_types;
import physics_scene;
import physics_scene_types;

namespace Knodax {
namespace {

/** 一条处于按下沿的动作。 */
ActionValue pressed() {
	return ActionValue{.value = 1.0f, .held = true, .pressed = true};
}

/** 一条只按住、没有按下沿的动作（第二帧形态）。 */
ActionValue heldOnly() {
	return ActionValue{.value = 1.0f, .held = true, .pressed = false};
}

}  // namespace

TEST_CASE("physics_input：pressed 边沿置位，held-only 不触发") {
	entt::registry rg;
	auto& actions = rg.ctx().emplace<PhysicsActions>();
	auto& input = rg.ctx().emplace<InputActions>();
	input.set("physics.throw", pressed());
	physicsInputSystem(rg);
	CHECK(actions.throwBall);
	CHECK_FALSE(actions.pushTower);
	CHECK_FALSE(actions.reset);

	// 反向半边：同一动作按住但没有 pressed（第二帧）→ 不再置位
	rg.ctx().insert_or_assign<PhysicsActions>(PhysicsActions{});
	rg.ctx().insert_or_assign<InputActions>(InputActions{});
	auto& second = rg.ctx().get<InputActions>();
	second.set("physics.throw", heldOnly());
	second.set("physics.push", pressed());
	physicsInputSystem(rg);
	const PhysicsActions& after = rg.ctx().get<PhysicsActions>();
	CHECK_FALSE(after.throwBall);
	CHECK(after.pushTower);
	CHECK_FALSE(after.reset);
}

TEST_CASE("physics_input：三条动作各自对应，缺 ctx 时安全 no-op") {
	entt::registry rg;
	// 两个 ctx 都缺：不崩、不建 ctx
	physicsInputSystem(rg);
	CHECK_FALSE(rg.ctx().contains<PhysicsActions>());
	// 只有 PhysicsActions：不崩且保持零
	auto& actions = rg.ctx().emplace<PhysicsActions>();
	physicsInputSystem(rg);
	CHECK_FALSE(actions.throwBall);
	CHECK_FALSE(actions.pushTower);
	CHECK_FALSE(actions.reset);
	// 齐备后三条动作分别落到三个标志
	rg.ctx().emplace<InputActions>();
	auto& input = rg.ctx().get<InputActions>();
	input.set("physics.throw", pressed());
	input.set("physics.push", pressed());
	input.set("physics.reset", pressed());
	physicsInputSystem(rg);
	CHECK(actions.throwBall);
	CHECK(actions.pushTower);
	CHECK(actions.reset);
}

TEST_CASE("physics_input：动作名不匹配（旧键名 / 拼错）不置位") {
	entt::registry rg;
	auto& actions = rg.ctx().emplace<PhysicsActions>();
	auto& input = rg.ctx().emplace<InputActions>();
	input.set("throw", pressed());         // 旧/短名
	input.set("physicsThrow", pressed());  // 拼错
	input.set("physics.hold", pressed());
	physicsInputSystem(rg);
	CHECK_FALSE(actions.throwBall);
	CHECK_FALSE(actions.pushTower);
	CHECK_FALSE(actions.reset);
}

}  // namespace Knodax
