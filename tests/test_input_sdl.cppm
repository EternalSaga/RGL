module;
#include <doctest/doctest.h>
#include <SDL3/SDL.h>
#include <glm/glm.hpp>
export module test_input_sdl;

/**
 * SDL 设备层回归（被测 = rgl/frame/input_sdl.cppm + input_types 的帧边界）。
 *
 * 变异红线：
 *  P0-M1  把 beginInputFrame 改成整包赋值（eventSystem 的唯一清零入口）→ 跨帧持有例红；
 *         eventSystem 的调用点本身由代码 review 守（它不是可外部导入的分区函数）
 *  P0-M2  pollGamepad 无手柄时不清 level                              → 拔出残留例（代码路径）无覆盖，见说明
 *  P0-M3  handleEvent 删掉 FOCUS_LOST 分支                            → 失焦清键鼠例红
 *  P1-M1  normalizeGamepadAxes 逐轴各调一次 radialDeadzone            → 斜推闭式例红
 *  P1-M2  扳机套径向死区                                              → 扳机原值例红
 */

import rlstd;
import test_support;
import camera;        // InputEvents（遗留事件流）
import input_types;
import input_sdl;

namespace RGL {
namespace {

SDL_Event keyEvent(uint32_t code, bool down) {
	SDL_Event event{};
	event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
	event.key.key = code;
	return event;
}

SDL_Event focusLostEvent() {
	SDL_Event event{};
	event.type = SDL_EVENT_WINDOW_FOCUS_LOST;
	return event;
}

}  // namespace

TEST_CASE("P0 跨帧：KeyDown 只来一次，第二帧仍按住；KeyUp 后才清（不依赖窗口）") {
	SdlInputDevice device;
	InputSnapshot snap;
	InputEvents legacy;
	const auto w = static_cast<size_t>(Key::W);
	const auto first = keyEvent('w', true);
	device.handleEvent(first, snap, legacy);
	REQUIRE(snap.keys[w]);
	// 帧 2：设备层只清冲量，不重建 level
	beginInputFrame(snap);
	MESSAGE("【读数 P0-修后】KeyDown 后第 2 帧 keys[W] = ", snap.keys[w],
		"（修前整包清零会是 false）");
	CHECK(snap.keys[w]);
	// 帧 3：再清一次，仍未收到 KeyUp，还是按住
	beginInputFrame(snap);
	CHECK(snap.keys[w]);
	const auto up = keyEvent('w', false);
	device.handleEvent(up, snap, legacy);
	CHECK_FALSE(snap.keys[w]);
	// 遗留事件流仍收到两条（物理 F/G/R 的口径不变）
	CHECK(legacy.events.size() == 2u);
}

TEST_CASE("P0 失焦：清键鼠 level，手柄保留；鼠标绝对坐标不丢") {
	SdlInputDevice device;
	InputSnapshot snap;
	InputEvents legacy;
	snap.keys[static_cast<size_t>(Key::A)] = true;
	snap.mouseButtons[static_cast<size_t>(MouseButton::Left)] = true;
	snap.gamepadButtons[static_cast<size_t>(GamepadButton::South)] = true;
	snap.mousePos = {42.0f, 7.0f};
	device.handleEvent(focusLostEvent(), snap, legacy);
	CHECK_FALSE(snap.keys[static_cast<size_t>(Key::A)]);
	CHECK_FALSE(snap.mouseButtons[static_cast<size_t>(MouseButton::Left)]);
	CHECK(snap.gamepadButtons[static_cast<size_t>(GamepadButton::South)]);
	CHECK(snap.mousePos.x == doctest::Approx(42.0f));
}

TEST_CASE("P1 径向死区：斜推 (0.7,0.7) 与闭式一致；扳机走 clamp 不套死区") {
	std::array<float, static_cast<size_t>(GamepadAxis::Count)> raw{};
	std::array<float, static_cast<size_t>(GamepadAxis::Count)> out{};
	constexpr auto lx = static_cast<size_t>(GamepadAxis::LeftX);
	constexpr auto ly = static_cast<size_t>(GamepadAxis::LeftY);
	constexpr auto lt = static_cast<size_t>(GamepadAxis::LeftTrigger);
	raw[lx] = 0.7f;
	raw[ly] = 0.7f;
	raw[lt] = 0.4f;
	normalizeGamepadAxes(raw, 0.15f, out);
	const glm::vec2 want = radialDeadzone(glm::vec2{0.7f, 0.7f}, 0.15f);
	CHECK(out[lx] == doctest::Approx(want.x).epsilon(1e-5));
	CHECK(out[ly] == doctest::Approx(want.y).epsilon(1e-5));
	CHECK(out[lt] == doctest::Approx(0.4f));  // 死区 0.15 若套在扳机上会变成 0.294
	MESSAGE("【读数 P1 死区】raw (0.7,0.7) dz=0.15 → 两轴 ", out[lx], ",", out[ly],
		"（逐轴各扣一次会是 0.646152）; 扳机 0.4 → ", out[lt]);
	// 越界 raw 先 clamp 到 [-1,1]；扳机 clamp 到 [0,1]
	raw[lx] = 5.0f;
	raw[lt] = -2.0f;
	normalizeGamepadAxes(raw, 0.15f, out);
	CHECK(out[lx] == doctest::Approx(1.0f));
	CHECK(out[lt] == 0.0f);
}

}  // namespace RGL
