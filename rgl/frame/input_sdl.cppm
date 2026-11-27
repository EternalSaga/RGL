module;
#include <SDL3/SDL.h>
#include <glm/glm.hpp>
export module input_sdl;

/**
 * input_sdl —— 唯一的 SDL 设备翻译层（rlframe；本模块之外内核不认识 SDL）。
 *
 * ## 为什么这是一条缝
 *
 * 输入输出类型：本模块吃 SDL 事件 / gamepad 句柄，吐 input_types 的规范化快照与遗留
 * `InputEvents`。生命周期：手柄打开/关闭与窗口同作用域（RAII），每帧在 eventSystem 内
 * 轮询一次。换 wx 前端只换这一层，动作层与相机零改动（设计稿 §2）。
 *
 * 🔴 rlbase 的 input_types / input_map 不 import 本模块、不出现任何 SDL 类型或键码常量；
 *   `SDL_Event` 只在本 TU 的 GMF 里可见。
 */

import rlstd;
import rllogger;
import camera;         // InputEvents / InputEvent（物理 F/G/R 的遗留只读流）
import input_types;

namespace RGL {

/** SDL 扫描码 → 规范化 Key（扩展键码走 SDL 常量；字母/数字走 ASCII 语义）。 */
export [[nodiscard]] std::optional<Key> sdlKeyToKey(uint32_t code) {
	if (const auto ascii = keyFromAscii(code))
		return ascii;
	if (code == SDLK_SPACE) return Key::Space;
	if (code == SDLK_RETURN || code == SDLK_KP_ENTER) return Key::Enter;
	if (code == SDLK_ESCAPE) return Key::Escape;
	if (code == SDLK_UP) return Key::Up;
	if (code == SDLK_DOWN) return Key::Down;
	if (code == SDLK_LEFT) return Key::Left;
	if (code == SDLK_RIGHT) return Key::Right;
	if (code >= SDLK_F1 && code <= SDLK_F12)
		return static_cast<Key>(static_cast<int>(Key::F1) + static_cast<int>(code - SDLK_F1));
	return std::nullopt;
}

/** 规范化 Key → SDL 键码（脚本化探针注入合成事件时用；不支持的键返回 0）。 */
export [[nodiscard]] uint32_t keyToSdlKey(Key key) {
	switch (key) {
		case Key::Space: return SDLK_SPACE;
		case Key::Enter: return SDLK_RETURN;
		case Key::Escape: return SDLK_ESCAPE;
		case Key::Up: return SDLK_UP;
		case Key::Down: return SDLK_DOWN;
		case Key::Left: return SDLK_LEFT;
		case Key::Right: return SDLK_RIGHT;
		case Key::Count: case Key::Unknown: return 0;
		default: break;
	}
	if (const int ordinal = static_cast<int>(key); ordinal >= static_cast<int>(Key::A)
		&& ordinal <= static_cast<int>(Key::Z))
		return 'a' + static_cast<uint32_t>(ordinal - static_cast<int>(Key::A));
	if (const int ordinal = static_cast<int>(key); ordinal >= static_cast<int>(Key::D0)
		&& ordinal <= static_cast<int>(Key::D9))
		return '0' + static_cast<uint32_t>(ordinal - static_cast<int>(Key::D0));
	if (const int ordinal = static_cast<int>(key); ordinal >= static_cast<int>(Key::F1)
		&& ordinal <= static_cast<int>(Key::F12))
		return SDLK_F1 + static_cast<uint32_t>(ordinal - static_cast<int>(Key::F1));
	return 0;
}

/**
 * 手柄轴的纯规范化（无 SDL，测试可直调）：raw 下标 = GamepadAxis 枚举序。
 * 🔴 摇杆按**一对** (x,y) 做一次径向死区——逐轴各扣一次 dz 会改变方向且压小幅度；
 * 扳机不套径向死区，只 clamp 到 [0,1]。
 */
export void normalizeGamepadAxes(const std::array<float, static_cast<size_t>(GamepadAxis::Count)>& raw,
	float deadzone, std::array<float, static_cast<size_t>(GamepadAxis::Count)>& out) {
	constexpr auto ix = static_cast<size_t>(GamepadAxis::LeftX);
	constexpr auto iy = static_cast<size_t>(GamepadAxis::LeftY);
	constexpr auto rx = static_cast<size_t>(GamepadAxis::RightX);
	constexpr auto ry = static_cast<size_t>(GamepadAxis::RightY);
	constexpr auto lt = static_cast<size_t>(GamepadAxis::LeftTrigger);
	constexpr auto rt = static_cast<size_t>(GamepadAxis::RightTrigger);
	const auto stick = [&](size_t x, size_t y) {
		const glm::vec2 v{std::clamp(raw[x], -1.0f, 1.0f), std::clamp(raw[y], -1.0f, 1.0f)};
		const glm::vec2 z = radialDeadzone(v, deadzone);
		// dz>0 时重标定系数 >1，长度>1 的输入会把分量顶出 [-1,1]；出口再夹一次
		out[x] = std::clamp(z.x, -1.0f, 1.0f);
		out[y] = std::clamp(z.y, -1.0f, 1.0f);
	};
	stick(ix, iy);
	stick(rx, ry);
	out[lt] = std::clamp(raw[lt], 0.0f, 1.0f);
	out[rt] = std::clamp(raw[rt], 0.0f, 1.0f);
}

namespace {

/** SDL 手柄按钮 → 规范化枚举（无对应 = nullopt）。 */
[[nodiscard]] std::optional<GamepadButton> sdlButton(SDL_GamepadButton b) {
	using B = SDL_GamepadButton;
	switch (b) {
		case B::SDL_GAMEPAD_BUTTON_SOUTH: return GamepadButton::South;
		case B::SDL_GAMEPAD_BUTTON_EAST: return GamepadButton::East;
		case B::SDL_GAMEPAD_BUTTON_WEST: return GamepadButton::West;
		case B::SDL_GAMEPAD_BUTTON_NORTH: return GamepadButton::North;
		case B::SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return GamepadButton::LeftShoulder;
		case B::SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return GamepadButton::RightShoulder;
		case B::SDL_GAMEPAD_BUTTON_LEFT_STICK: return GamepadButton::LeftStick;
		case B::SDL_GAMEPAD_BUTTON_RIGHT_STICK: return GamepadButton::RightStick;
		case B::SDL_GAMEPAD_BUTTON_START: return GamepadButton::Start;
		case B::SDL_GAMEPAD_BUTTON_BACK: return GamepadButton::Back;
		case B::SDL_GAMEPAD_BUTTON_DPAD_UP: return GamepadButton::DpadUp;
		case B::SDL_GAMEPAD_BUTTON_DPAD_DOWN: return GamepadButton::DpadDown;
		case B::SDL_GAMEPAD_BUTTON_DPAD_LEFT: return GamepadButton::DpadLeft;
		case B::SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return GamepadButton::DpadRight;
		default: return std::nullopt;
	}
}

/** SDL 手柄轴 → 规范化枚举。 */
[[nodiscard]] std::optional<GamepadAxis> sdlAxis(SDL_GamepadAxis a) {
	using A = SDL_GamepadAxis;
	switch (a) {
		case A::SDL_GAMEPAD_AXIS_LEFTX: return GamepadAxis::LeftX;
		case A::SDL_GAMEPAD_AXIS_LEFTY: return GamepadAxis::LeftY;
		case A::SDL_GAMEPAD_AXIS_RIGHTX: return GamepadAxis::RightX;
		case A::SDL_GAMEPAD_AXIS_RIGHTY: return GamepadAxis::RightY;
		case A::SDL_GAMEPAD_AXIS_LEFT_TRIGGER: return GamepadAxis::LeftTrigger;
		case A::SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return GamepadAxis::RightTrigger;
		default: return std::nullopt;
	}
}

}  // namespace

/**
 * SDL 手柄生命周期 + 事件/轴翻译。移动语义 = 独占一个 SDL_Gamepad*，与窗口同作用域；
 * P1 只取第一个连接的手柄（设计稿 §8 开放问题 3）。
 */
export class SdlInputDevice {
   public:
	/** 构造：初始化 gamepad 子系统并打开第一只已连接手柄（无手柄 = 空设备）。 */
	SdlInputDevice() {
		SDL_InitSubSystem(SDL_INIT_GAMEPAD);
		int count = 0;
		SDL_JoystickID* ids = SDL_GetJoysticks(&count);
		if (ids) {
			for (int i = 0; i < count; ++i) {
				if (open(ids[i]))
					break;
			}
			SDL_free(ids);
		}
	}

	/** 析构：关闭手柄并退出 gamepad 子系统（与窗口同作用域）。 */
	~SdlInputDevice() {
		close();
		SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
	}

	/** 不可拷贝（独占 SDL_Gamepad 句柄，拷贝 = 双重关闭）。 */
	SdlInputDevice(const SdlInputDevice&) = delete;
	/** 不可赋值（同上）。 */
	SdlInputDevice& operator=(const SdlInputDevice&) = delete;

	/** 事件翻译：手柄热插拔日志 + 键/鼠标写入规范化快照与遗留事件流。 */
	void handleEvent(const SDL_Event& event, InputSnapshot& snapshot, InputEvents& legacy) {
		switch (event.type) {
			case SDL_EVENT_GAMEPAD_ADDED: {
				if (!gamepad && open(event.gdevice.which))
					log("gamepad connected");
				break;
			}
			case SDL_EVENT_GAMEPAD_REMOVED: {
				// 🔴 只比打开时存下的 id：拔出后句柄可能已失效，不能再从句柄反查
				if (gamepad && event.gdevice.which == joystickId) {
					log("gamepad disconnected");
					close();
				}
				break;
			}
			case SDL_EVENT_WINDOW_FOCUS_LOST: {
				// 失焦收不到 KeyUp/MouseButtonUp，主动清 level；手柄物理状态仍在，保留
				clearKeyboardMouseLevel(snapshot);
				break;
			}
			case SDL_EVENT_KEY_DOWN:
			case SDL_EVENT_KEY_UP: {
				const bool down = event.type == SDL_EVENT_KEY_DOWN;
				if (const auto key = sdlKeyToKey(event.key.key))
					snapshot.keys[static_cast<size_t>(*key)] = down;
				legacy.events.push_back(InputEvent{.type = down ? InputEvent::Type::KeyDown
					: InputEvent::Type::KeyUp, .key = event.key.key});
				break;
			}
			case SDL_EVENT_MOUSE_BUTTON_DOWN:
			case SDL_EVENT_MOUSE_BUTTON_UP: {
				const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
				const auto button = sdlMouseButton(event.button.button);
				if (button)
					snapshot.mouseButtons[static_cast<size_t>(*button)] = down;
				legacy.events.push_back(InputEvent{.type = InputEvent::Type::MouseButton,
					.button = static_cast<uint8_t>(event.button.button), .pressed = down,
					.pos = {event.button.x, event.button.y}});
				break;
			}
			case SDL_EVENT_MOUSE_MOTION: {
				snapshot.mouseMotion += glm::vec2{static_cast<float>(event.motion.xrel),
					static_cast<float>(event.motion.yrel)};
				snapshot.mousePos = {event.motion.x, event.motion.y};
				legacy.events.push_back(InputEvent{.type = InputEvent::Type::MouseDelta,
					.delta = {static_cast<float>(event.motion.xrel),
						static_cast<float>(event.motion.yrel)},
					.pos = {event.motion.x, event.motion.y}});
				break;
			}
			case SDL_EVENT_MOUSE_WHEEL: {
				snapshot.wheelY += static_cast<float>(event.wheel.y);
				legacy.events.push_back(InputEvent{.type = InputEvent::Type::Wheel,
					.amount = static_cast<float>(event.wheel.y)});
				break;
			}
			default: break;
		}
	}

	/**
	 * 每帧轮询手柄：**每个**按钮/轴都写 true/false、写数值（不是只写 true——那会让松开的按钮
	 * 永久粘住）。无手柄时清空手柄 level（拔出后不留旧值）；轴口径见 normalizeGamepadAxes。
	 */
	void pollGamepad(InputSnapshot& snapshot, float deadzone) {
		if (!gamepad) {
			for (bool& held : snapshot.gamepadButtons)
				held = false;
			for (float& axis : snapshot.gamepadAxes)
				axis = 0.0f;
			return;
		}
		for (int b = static_cast<int>(SDL_GAMEPAD_BUTTON_SOUTH);
			b <= static_cast<int>(SDL_GAMEPAD_BUTTON_DPAD_RIGHT); ++b) {
			const auto button = sdlButton(static_cast<SDL_GamepadButton>(b));
			if (button)
				snapshot.gamepadButtons[static_cast<size_t>(*button)] =
					SDL_GetGamepadButton(gamepad, static_cast<SDL_GamepadButton>(b));
		}
		std::array<float, static_cast<size_t>(GamepadAxis::Count)> raw{};
		for (int a = static_cast<int>(SDL_GAMEPAD_AXIS_LEFTX);
			a <= static_cast<int>(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER); ++a) {
			const auto axis = sdlAxis(static_cast<SDL_GamepadAxis>(a));
			if (axis)
				raw[static_cast<size_t>(*axis)] = static_cast<float>(
					SDL_GetGamepadAxis(gamepad, static_cast<SDL_GamepadAxis>(a))) / 32767.0f;
		}
		normalizeGamepadAxes(raw, deadzone, snapshot.gamepadAxes);
	}

   private:
	/** SDL 鼠标按键 → 规范化（x1/x2 在 SDL3 是 SCANCODE 扩展常量，按号顺序对应）。 */
	[[nodiscard]] static std::optional<MouseButton> sdlMouseButton(uint8_t button) {
		if (button == SDL_BUTTON_LEFT) return MouseButton::Left;
		if (button == SDL_BUTTON_RIGHT) return MouseButton::Right;
		if (button == SDL_BUTTON_MIDDLE) return MouseButton::Middle;
		if (button == SDL_BUTTON_X1) return MouseButton::X1;
		if (button == SDL_BUTTON_X2) return MouseButton::X2;
		return std::nullopt;
	}

	/** 打开一只手柄；记下 id（拔出事件只比它，不在失效句柄上反查）；失败保持空设备。 */
	bool open(SDL_JoystickID id) {
		gamepad = SDL_OpenGamepad(id);
		if (gamepad) {
			joystickId = id;
			log("gamepad connected");
			return true;
		}
		return false;
	}

	/** 关闭当前手柄（幂等；id 一并清空）。 */
	void close() {
		if (gamepad)
			SDL_CloseGamepad(gamepad);
		gamepad = nullptr;
		joystickId = 0;
	}

	/** 连接/断开日志（点名打开时存下的 id，断开路径不碰失效句柄）。 */
	void log(const char* what) {
		if (auto* logger = RLLogger::getInstance())
			logger->info("[input] {} (id {})", what,
				static_cast<unsigned long long>(joystickId));
	}

	SDL_Gamepad* gamepad = nullptr;
	SDL_JoystickID joystickId = 0;
};

}  // namespace RGL
