module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <filesystem>
export module test_input_map;

/**
 * 动作映射契约（被测 = rgl/base/input_types.cppm + input_map.cppm，纯 CPU 零设备）。
 *
 * 变异红线（改哪一行会红，逐条自证）：
 *  M1  parseBinding 删掉前缀校验（任意前缀都放行）                 → 未知前缀用例红
 *  M2  parseBinding 的 keyFromName 改成恒成功                       → 未知键名用例红
 *  M3  gamepadButtonFromName 放行任意名字                           → 未知手柄按钮用例红
 *  M4  删掉 deadzone 值域检查                                       → 非法死区两例红
 *  M5  actions 非表时回落空表而不是失败                              → actions 非表用例红
 *  M6  删掉 duplicateActionKey 扫描                                 → 重复动作用例红
 *  M7  resolveActions 丢掉 `!wasHeld`（边沿变成恒 false）            → pressed 边沿用例红
 *  M8  bindingValue 丢掉 axis 的 sign 乘算                           → +/- 符号用例红
 *  M9  radialDeadzone 改成恒等（不做重标定）                         → 死区闭式用例红
 *  M10 loadInputMap 缺文件时不回默认表                              → 默认绑定复现用例红
 *  M11 beginInputFrame 改成整包赋值（清掉 level）                    → 跨帧持有用例红（另见 test_input_sdl）
 *  M12 resolveActions 改回每帧 parseBinding 且清空 compiled           → 编译表用例红
 *  M13 readDeadzone 把类型错当缺键回落                               → 死区类型错用例红
 *  M14 validateTopLevelKeys 删空                                    → 未知顶层键用例红
 *  M15 parseBinding 不再 lower                                      → 大小写不敏感用例红
 */

import rlstd;
import test_support;
import input_types;
import input_map;
import vkerror;

namespace RGL {
namespace {

constexpr const char* kValid = R"lua(
return {
  deadzone = 0.2,
  actions = {
    move = { "key:w", "pad:left_y-" },
    look = { "mouse:motion_x", "pad:right_x" },
    orbit = { "mouse:left", "pad:right_shoulder" },
    zoom = { "wheel:y", "pad:left_trigger+" },
    log = { "key:F1" },
  },
}
)lua";

template <typename F>
bool parseFailsWith(F source, const char* needle) {
	const auto r = parseInputMap(source, "test_input.lua");
	return !r.has_value() && r.error().code == ErrorCode::ConfigLoadFailed
		&& r.error().message.find(needle) != std::string::npos;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：Lua 解析正反（启动期点名失败，不静默回落）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("input_map 解析：合法表逐字段回读（死区 + 五类绑定前缀）") {
	// 阳性锚点：先确认这份源真的被解析（bindings.size() 与 deadzone 都取到），
	// 否则「所有反向用例都失败」也可能只是解析器恒失败。
	const auto r = parseInputMap(kValid, "test_input.lua");
	REQUIRE(r.has_value());
	CHECK(r->deadzone == doctest::Approx(0.2f));
	CHECK(r->bindings.size() == 5u);
	CHECK(r->bindings.at("move").size() == 2u);
	CHECK(r->bindings.at("zoom")[0] == "wheel:y");
	// 编译表在加载期就位：帧循环只读它，原文表仍保留供日志/对账
	CHECK(r->compiled.size() == 5u);
	CHECK(r->compiled.at("move").size() == 2u);
	CHECK(r->compiled.at("move")[0].kind == BindingKind::Key);
	CHECK(r->compiled.at("zoom")[0].kind == BindingKind::WheelY);
}

TEST_CASE("input_map 大小写不敏感：KEY:W / mouse:MOTION_X / PAD:LEFT_TRIGGER+ 都编译成功") {
	const auto r = parseInputMap(R"lua(return { actions = {
	  a = { "KEY:W" }, b = { "mouse:MOTION_X" }, c = { "PAD:LEFT_TRIGGER+" } } })lua",
		"test_case.lua");
	REQUIRE(r.has_value());
	CHECK(r->compiled.at("a")[0].kind == BindingKind::Key);
	CHECK(r->compiled.at("b")[0].kind == BindingKind::MouseMotionX);
	CHECK(r->compiled.at("c")[0].kind == BindingKind::GamepadAxis);
}

TEST_CASE("input_map 严格性：未知顶层键 / 死区类型错 / 死区非有限 / 死区越界都启动失败") {
	CHECK(parseFailsWith(R"lua(return { deadzone = 0.1, typo = 1, actions = { a = { "key:W" } } })lua",
		"未知顶层键"));
	CHECK(parseFailsWith(R"lua(return { deadzone = "0.1", actions = { a = { "key:W" } } })lua",
		"deadzone 类型错"));
	CHECK(parseFailsWith(R"lua(return { deadzone = 1/0, actions = { a = { "key:W" } } })lua",
		"非法死区"));
	CHECK(parseFailsWith(R"lua(return { deadzone = 1.0, actions = { a = { "key:W" } } })lua",
		"非法死区"));
}

TEST_CASE("beginInputFrame：只清冲量，level（键/鼠标/手柄/绝对坐标）逐项保留") {
	InputSnapshot snap;
	snap.keys[static_cast<size_t>(Key::W)] = true;
	snap.mouseButtons[static_cast<size_t>(MouseButton::Left)] = true;
	snap.gamepadButtons[static_cast<size_t>(GamepadButton::South)] = true;
	snap.gamepadAxes[static_cast<size_t>(GamepadAxis::LeftX)] = 0.7f;
	snap.mousePos = {123.0f, 456.0f};
	snap.mouseMotion = {8.0f, -3.0f};
	snap.wheelY = 2.0f;
	beginInputFrame(snap);
	CHECK(snap.keys[static_cast<size_t>(Key::W)]);
	CHECK(snap.mouseButtons[static_cast<size_t>(MouseButton::Left)]);
	CHECK(snap.gamepadButtons[static_cast<size_t>(GamepadButton::South)]);
	CHECK(snap.gamepadAxes[static_cast<size_t>(GamepadAxis::LeftX)] == doctest::Approx(0.7f));
	CHECK(snap.mousePos.x == doctest::Approx(123.0f));
	CHECK(snap.mouseMotion.x == 0.0f);
	CHECK(snap.mouseMotion.y == 0.0f);
	CHECK(snap.wheelY == 0.0f);
	// 失焦只清键鼠 level，手柄保留
	clearKeyboardMouseLevel(snap);
	CHECK_FALSE(snap.keys[static_cast<size_t>(Key::W)]);
	CHECK_FALSE(snap.mouseButtons[static_cast<size_t>(MouseButton::Left)]);
	CHECK(snap.gamepadButtons[static_cast<size_t>(GamepadButton::South)]);
}

TEST_CASE("input_map 解析失败：未知前缀 / 未知键名 / 未知手柄按钮各点名") {
	CHECK(parseFailsWith(R"lua(return { actions = { a = { "bogus:W" } } })lua", "未知绑定前缀"));
	CHECK(parseFailsWith(R"lua(return { actions = { a = { "key:QWERTY" } } })lua", "未知键名"));
	CHECK(parseFailsWith(R"lua(return { actions = { a = { "pad:turbo" } } })lua", "未知手柄按钮"));
}

TEST_CASE("input_map 解析失败：非法死区（负 / >=1）/ actions 非表 / 空动作 / 重复动作") {
	CHECK(parseFailsWith(R"lua(return { deadzone = -0.1, actions = { a = { "key:W" } } })lua", "非法死区"));
	CHECK(parseFailsWith(R"lua(return { deadzone = 1.0, actions = { a = { "key:W" } } })lua", "非法死区"));
	CHECK(parseFailsWith(R"lua(return { actions = 42 })lua", "actions 必须是表"));
	CHECK(parseFailsWith(R"lua(return { actions = { a = {} } })lua", "空动作"));
	CHECK(parseFailsWith(R"lua(return { actions = { a = { 42 } } })lua", "不是字符串"));
	CHECK(parseFailsWith(R"lua(return { actions = { a = { "key:W" }, a = { "key:S" } } })lua", "重复动作"));
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：求解（多绑定 OR / 设备类型 / 冲量与 level / 边沿 / 上一帧）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("resolve 多绑定 OR：键盘与手柄同为 1、鼠标与手柄取绝对值最大") {
	const auto map = parseInputMap(kValid, "test_input.lua");
	REQUIRE(map.has_value());
	InputSnapshot snap;
	snap.keys[static_cast<size_t>(Key::W)] = true;
	snap.gamepadAxes[static_cast<size_t>(GamepadAxis::LeftY)] = -1.0f;  // pad:left_y- → +1
	snap.mouseMotion.x = -12.0f;
	snap.gamepadAxes[static_cast<size_t>(GamepadAxis::RightX)] = 4.0f;  // 超出 [-1,1] 也按绝对值取大
	snap.gamepadButtons[static_cast<size_t>(GamepadButton::RightShoulder)] = true;
	const auto out = resolveActions(*map, InputActions{}, snap);
	MESSAGE("【读数】多绑定 OR：key:W=1 + pad:left_y- =1 → move=", out.get("move").value,
		"；mouse:motion_x=-12 + pad:right_x=4 → look=", out.get("look").value,
		"；pad:right_shoulder → orbit.held=", out.get("orbit").held);
	CHECK(out.get("move").value == doctest::Approx(1.0f));
	CHECK(out.get("move").held);
	CHECK(out.get("look").value == doctest::Approx(-12.0f));  // |−12| > |4|：取绝对值最大那条
	CHECK(out.get("orbit").held);
}

TEST_CASE("resolve 冲量 vs level：wheel 是本帧增量且 held=非零；level 键按住为 1") {
	const auto map = parseInputMap(kValid, "test_input.lua");
	REQUIRE(map.has_value());
	InputSnapshot snap;
	snap.wheelY = -2.0f;
	snap.keys[static_cast<size_t>(Key::F1)] = true;
	const auto out = resolveActions(*map, InputActions{}, snap);
	CHECK(out.get("zoom").value == doctest::Approx(-2.0f));
	CHECK(out.get("zoom").held);
	CHECK(out.get("log").value == doctest::Approx(1.0f));
	CHECK(out.get("log").held);
}

TEST_CASE("resolve 上一帧状态：pressed/released 边沿只在状态翻转的那一帧为真") {
	const auto map = parseInputMap(kValid, "test_input.lua");
	REQUIRE(map.has_value());
	InputSnapshot down;
	down.keys[static_cast<size_t>(Key::F1)] = true;
	const auto first = resolveActions(*map, InputActions{}, down);
	CHECK(first.get("log").held);
	CHECK(first.get("log").pressed);
	CHECK_FALSE(first.get("log").released);
	// 第二帧仍按住：pressed 必须变回 false（上一帧 held 参与了比较）
	const auto held = resolveActions(*map, first, down);
	CHECK(held.get("log").held);
	CHECK_FALSE(held.get("log").pressed);
	const auto up = resolveActions(*map, held, InputSnapshot{});
	CHECK_FALSE(up.get("log").held);
	CHECK_FALSE(up.get("log").pressed);
	CHECK(up.get("log").released);
}

TEST_CASE("手柄轴 ± 符号与径向死区：纯函数闭式 + 快照合成读数") {
	// radialDeadzone 闭式：|v|=0.55、dz=0.15 → 0.4/0.85≈0.470588
	const glm::vec2 z = radialDeadzone(glm::vec2{0.55f, 0.0f}, 0.15f);
	CHECK(z.x == doctest::Approx(0.470588f).epsilon(1e-4));
	CHECK(z.y == doctest::Approx(0.0f));
	CHECK(radialDeadzone(glm::vec2{0.1f, 0.0f}, 0.15f).x == 0.0f);  // 死区内归零
	const auto map = parseInputMap(kValid, "test_input.lua");
	REQUIRE(map.has_value());
	InputSnapshot snap;
	// 设备层已按 dz=0.2 做过径向死区，快照里是重标定后的 -0.35/0.8
	snap.gamepadAxes[static_cast<size_t>(GamepadAxis::LeftY)] =
		radialDeadzone(glm::vec2{0.0f, -0.55f}, 0.2f).y;
	const auto out = resolveActions(*map, InputActions{}, snap);
	// pad:left_y- 翻号 → 正值；这是「合成手柄快照能驱动相机」的读数来源
	CHECK(out.get("move").value > 0.0f);
	CHECK(out.get("move").value == doctest::Approx(0.35f / 0.8f));
	MESSAGE("【读数】合成手柄 left_y 原始 -0.55 → 径向死区(dz=0.2) ",
		radialDeadzone(glm::vec2{0.0f, -0.55f}, 0.2f).y,
		" → pad:left_y- 翻号 → move.value = ", out.get("move").value);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：缺文件 = 内置默认表，逐位复现 WASD / 左键轨道 / 滚轮
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("默认表：缺文件时回退，W/A/S/D + 左键 + 滚轮逐项生效") {
	// 不存在的路径（qa 配置目录常见形态）：只 warn 一次，返回内置默认表。
	const auto map = loadInputMap("/tmp/rgl_no_such_input_config_2026.lua");
	REQUIRE(map.has_value());
	CHECK(map->deadzone == doctest::Approx(0.15f));
	CHECK(map->bindings.at("camera_forward")[0] == "key:w");
	CHECK(map->bindings.at("orbit")[0] == "mouse:left");

	InputSnapshot w;
	w.keys[static_cast<size_t>(Key::W)] = true;
	CHECK(resolveActions(*map, InputActions{}, w).get("camera_forward").value == 1.0f);
	InputSnapshot left;
	left.mouseButtons[static_cast<size_t>(MouseButton::Left)] = true;
	CHECK(resolveActions(*map, InputActions{}, left).get("orbit").held);
	InputSnapshot wheel;
	wheel.wheelY = 1.0f;
	CHECK(resolveActions(*map, InputActions{}, wheel).get("zoom").value == 1.0f);
}

}  // namespace RGL
