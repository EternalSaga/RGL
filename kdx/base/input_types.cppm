module;
#include <glm/glm.hpp>
export module input_types;

import kdxstd;

/**
 * input_types —— 规范化输入值层（kdxbase，零 SDL / 零设备 / 零窗口）。
 *
 * ## 为什么这是一条缝
 *
 * 数据流方向 = 「设备后端（SDL / 未来的 wx）→ 本层 → 动作映射 → 消费者」。本模块只吐**值**：
 * 键/鼠标/手柄的枚举与每帧快照，不认识任何前端的键码常量、不调用任何系统 API。原相机控制器
 * 直接读 `SDLK_*` / `SDL_BUTTON_LEFT`，换前端就要重写相机；归一后两端各自翻译，动作层只吃这里
 * 的类型（设计稿 docs/输入与相机控制_设计.md §2）。
 *
 * `keyFromAscii` 只认 ASCII 单字节（'a'..'z' / '0'..'9'），它是字符语义而不是 SDL 语义——
 * 工具/探针里的单字符键配置用它做纯转换，SDL 的扩展键码（方向键/F1）由 SDL 设备层翻译。
 */

namespace Knodax {

/** 键盘键（前端无关）。取值连续，0 = Unknown，末位 Count 仅作数组尺寸。 */
export enum class Key {
	Unknown = 0,
	A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
	D0, D1, D2, D3, D4, D5, D6, D7, D8, D9,
	Space, Enter, Escape, Up, Down, Left, Right,
	F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
	Count,
};

/** 鼠标按键（前端无关）。 */
export enum class MouseButton {
	Left = 0, Right, Middle, X1, X2, Count,
};

/** 手柄按钮（Xbox 命名；SDL 与 wx 共用）。 */
export enum class GamepadButton {
	South = 0, East, West, North,
	LeftShoulder, RightShoulder, LeftStick, RightStick,
	Start, Back,
	DpadUp, DpadDown, DpadLeft, DpadRight,
	Count,
};

/** 手柄轴：摇杆 [-1,1]，扳机 [0,1]。 */
export enum class GamepadAxis {
	LeftX = 0, LeftY, RightX, RightY, LeftTrigger, RightTrigger, Count,
};

/** 单字符 ASCII → Key（仅字母/数字；大小写不敏感）。非 ASCII = nullopt。 */
export [[nodiscard]] std::optional<Key> keyFromAscii(uint32_t code) {
	if (code >= 'a' && code <= 'z')
		return static_cast<Key>(static_cast<int>(Key::A) + static_cast<int>(code - 'a'));
	if (code >= 'A' && code <= 'Z')
		return static_cast<Key>(static_cast<int>(Key::A) + static_cast<int>(code - 'A'));
	if (code >= '0' && code <= '9')
		return static_cast<Key>(static_cast<int>(Key::D0) + static_cast<int>(code - '0'));
	return std::nullopt;
}

namespace detail {

/** 配置名归一：大小写不敏感（设计稿 §3）；只处理 ASCII，不引入 STL 的 locale/cctype。 */
inline std::string lowerAscii(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (const char c : text)
		out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
	return out;
}

/** F1..F12 的名字（归一后）→ Key；其它串 = nullopt。 */
[[nodiscard]] inline std::optional<Key> functionKeyFromName(std::string_view name) {
	if (name.size() == 2 && name[0] == 'f' && name[1] >= '1' && name[1] <= '9')
		return static_cast<Key>(static_cast<int>(Key::F1) + (name[1] - '1'));
	if (name.size() == 3 && name[0] == 'f' && name[1] == '1' && name[2] >= '0' && name[2] <= '2')
		return static_cast<Key>(static_cast<int>(Key::F10) + (name[2] - '0'));
	return std::nullopt;
}

}  // namespace detail

/** 键名 → Key（大小写不敏感；单字母/数字 + 特殊名 + F1..F12）。 */
export [[nodiscard]] std::optional<Key> keyFromName(std::string_view raw) {
	const std::string name = detail::lowerAscii(raw);
	if (name.size() == 1)
		return keyFromAscii(static_cast<uint32_t>(static_cast<unsigned char>(name[0])));
	if (name == "space") return Key::Space;
	if (name == "enter" || name == "return") return Key::Enter;
	if (name == "escape" || name == "esc") return Key::Escape;
	if (name == "up") return Key::Up;
	if (name == "down") return Key::Down;
	if (name == "left") return Key::Left;
	if (name == "right") return Key::Right;
	return detail::functionKeyFromName(name);
}

/** 鼠标键名 → MouseButton（大小写不敏感）。 */
export [[nodiscard]] std::optional<MouseButton> mouseButtonFromName(std::string_view raw) {
	const std::string name = detail::lowerAscii(raw);
	if (name == "left") return MouseButton::Left;
	if (name == "right") return MouseButton::Right;
	if (name == "middle") return MouseButton::Middle;
	if (name == "x1") return MouseButton::X1;
	if (name == "x2") return MouseButton::X2;
	return std::nullopt;
}

namespace detail {

/** 面键（A/B/X/Y 与 Xbox 命名同义）。 */
[[nodiscard]] inline std::optional<GamepadButton> faceButtonFromName(std::string_view name) {
	if (name == "south" || name == "a") return GamepadButton::South;
	if (name == "east" || name == "b") return GamepadButton::East;
	if (name == "west" || name == "x") return GamepadButton::West;
	if (name == "north" || name == "y") return GamepadButton::North;
	return std::nullopt;
}

/** 肩键/摇杆按下/系统键。 */
[[nodiscard]] inline std::optional<GamepadButton> systemButtonFromName(std::string_view name) {
	if (name == "left_shoulder" || name == "lb") return GamepadButton::LeftShoulder;
	if (name == "right_shoulder" || name == "rb") return GamepadButton::RightShoulder;
	if (name == "left_stick" || name == "l3") return GamepadButton::LeftStick;
	if (name == "right_stick" || name == "r3") return GamepadButton::RightStick;
	if (name == "start") return GamepadButton::Start;
	if (name == "back" || name == "select") return GamepadButton::Back;
	return std::nullopt;
}

/** 十字键（带 dpad_ 前缀与无前缀两形）。 */
[[nodiscard]] inline std::optional<GamepadButton> dpadFromName(std::string_view name) {
	if (name == "dpad_up" || name == "up") return GamepadButton::DpadUp;
	if (name == "dpad_down" || name == "down") return GamepadButton::DpadDown;
	if (name == "dpad_left" || name == "left") return GamepadButton::DpadLeft;
	if (name == "dpad_right" || name == "right") return GamepadButton::DpadRight;
	return std::nullopt;
}

}  // namespace detail

/** 手柄按钮名 → GamepadButton（大小写不敏感；三组名字表互斥，分家的理由 = 各自动作语义）。 */
export [[nodiscard]] std::optional<GamepadButton> gamepadButtonFromName(std::string_view raw) {
	const std::string name = detail::lowerAscii(raw);
	if (const auto face = detail::faceButtonFromName(name))
		return face;
	if (const auto system = detail::systemButtonFromName(name))
		return system;
	return detail::dpadFromName(name);
}

/**
 * 手柄轴名 → GamepadAxis（大小写不敏感）。
 * 🔴 与按钮名的分界在这里裁决：`pad:right_shoulder` 是按钮，`pad:right_x` 是轴；
 *   `pad:left_trigger+` 是轴（带符号），`pad:south` 是按钮。名字表互斥，解析因此无歧义。
 */
export [[nodiscard]] std::optional<GamepadAxis> gamepadAxisFromName(std::string_view raw) {
	const std::string name = detail::lowerAscii(raw);
	if (name == "left_x" || name == "lx") return GamepadAxis::LeftX;
	if (name == "left_y" || name == "ly") return GamepadAxis::LeftY;
	if (name == "right_x" || name == "rx") return GamepadAxis::RightX;
	if (name == "right_y" || name == "ry") return GamepadAxis::RightY;
	if (name == "left_trigger" || name == "lt") return GamepadAxis::LeftTrigger;
	if (name == "right_trigger" || name == "rt") return GamepadAxis::RightTrigger;
	return std::nullopt;
}

/**
 * 键盘修饰键的**电平**状态（不是增量）：由设备层从 SDL3 事件的 `mod` 状态位写入，
 * 跨帧保留，失焦时由 clearKeyboardMouseLevel 清掉。
 */
export struct KeyModifiers {
	bool ctrl = false;
	bool shift = false;
	bool alt = false;
	bool gui = false;  ///< Super/Command（SDL 的 GUI 位）

	/** 至少按住一枚修饰键。 */
	[[nodiscard]] bool any() const { return ctrl || shift || alt || gui; }
	/** 逐字段相等（绑定求解按它判定）。 */
	bool operator==(const KeyModifiers&) const = default;
};

/**
 * 视口指针位置：同一入口同时给出**前端逻辑点**与**渲染像素点**。
 *
 * 两个坐标空间必须分开存：前端（wx Wayland / SDL / X11）给的是逻辑点，而点选回读、
 * Gizmo 命中、屏幕射线用的是渲染像素（renderScale ≠ 1 时两者还差一层比例）。消费者
 * 一律读 `pixel`，不再各自乘 WindowScale / RenderExtent。
 */
export struct Pointer {
	glm::vec2 logical{0.0f, 0.0f};  ///< 前端给的视口逻辑坐标（level，跨帧保留）
	glm::vec2 pixel{0.0f, 0.0f};    ///< 渲染像素坐标（由 logicalToRenderPixel 在入口换算一次）
	/** 逐字段相等。 */
	bool operator==(const Pointer&) const = default;
};

/**
 * 逻辑点 → 渲染像素的**唯一**共享换算（入口调一次，消费者不再各算一份）：
 * `logical × displayScale × (renderExtent / windowExtent)`。
 *
 * 任一分母 ≤ 0 时（无窗口 / headless / 尺寸未就绪）该轴比例回落 1.0，不产生 NaN/Inf；
 * `displayScale ≤ 0` 同样按 1.0 处理。用两个 extent 的比值而不是直接读 renderScale：
 * 比值取自实际分配出的网格，取整后比例仍精确。
 * @param logical 前端逻辑坐标
 * @param displayScale 窗口内容缩放（WindowScale，通常是 1 或分数缩放如 1.75）
 * @param windowExtent 窗口物理像素尺寸
 * @param renderExtent 渲染网格像素尺寸
 * @return 渲染像素坐标
 */
export [[nodiscard]] glm::vec2 logicalToRenderPixel(glm::vec2 logical, float displayScale,
	glm::vec2 windowExtent, glm::vec2 renderExtent) {
	const float scale = displayScale > 0.0f ? displayScale : 1.0f;
	const float sx = windowExtent.x > 0.0f ? renderExtent.x / windowExtent.x : 1.0f;
	const float sy = windowExtent.y > 0.0f ? renderExtent.y / windowExtent.y : 1.0f;
	return glm::vec2{logical.x * scale * sx, logical.y * scale * sy};
}

/**
 * 一帧规范化设备快照。**两类字段的生命周期不同**（P0 回归护栏）：
 *   · level（keys / mouseButtons / gamepadButtons / gamepadAxes / modifiers / pointer）=
 *     当前状态，跨帧保留——KeyDown 只在按下那一帧来一次，下一帧整体清零会让「按住 W」
 *     只动一帧；
 *   · impulse（mouseMotion / wheelY）= 本帧增量，每帧开头由 beginInputFrame 清零。
 * 设备层只在收到对应事件或每帧轮询时写 level，绝不整包赋值（否则又回到丢按键）。
 */
export struct InputSnapshot {
	std::array<bool, static_cast<size_t>(Key::Count)> keys{};
	std::array<bool, static_cast<size_t>(MouseButton::Count)> mouseButtons{};
	std::array<bool, static_cast<size_t>(GamepadButton::Count)> gamepadButtons{};
	std::array<float, static_cast<size_t>(GamepadAxis::Count)> gamepadAxes{};
	KeyModifiers modifiers{};          ///< 键盘修饰键（level）
	Pointer pointer{};                 ///< 视口指针（logical 由前端写，pixel 由入口换算）
	glm::vec2 mouseMotion{0.0f, 0.0f};  ///< 本帧相对增量（逻辑点；冲量）
	float wheelY = 0.0f;                ///< 本帧滚轮增量（冲量）

	/** 逐字段相等（无输入路径的逐位不动判据用）。 */
	bool operator==(const InputSnapshot&) const = default;
};

/**
 * 每帧开头的唯一清零入口：**只清冲量**，level（含 modifiers / pointer）一律保留。
 * 🔴 变异红线：改成 `*snapshot = InputSnapshot{}` → 按住键第二帧丢失（跨帧测试红）。
 */
export void beginInputFrame(InputSnapshot& snapshot) {
	snapshot.mouseMotion = glm::vec2{0.0f, 0.0f};
	snapshot.wheelY = 0.0f;
}

/** 窗口失焦时收不到 KeyUp/MouseButtonUp，必须主动清掉键鼠 level 与修饰键（手柄可保留）。 */
export void clearKeyboardMouseLevel(InputSnapshot& snapshot) {
	for (bool& held : snapshot.keys)
		held = false;
	for (bool& held : snapshot.mouseButtons)
		held = false;
	snapshot.modifiers = KeyModifiers{};
}

/** 手柄摇杆的径向死区（纯函数，零 SDL）：|v| ≤ dz → 0，否则按 (|v|−dz)/(1−dz) 重标定。 */
export [[nodiscard]] glm::vec2 radialDeadzone(glm::vec2 v, float deadzone) {
	const float d = std::clamp(deadzone, 0.0f, 0.999f);
	const float length = glm::length(v);
	if (!(length > d) || !(length > 0.0f))
		return glm::vec2{0.0f, 0.0f};
	return v * ((length - d) / (length * (1.0f - d)));
}

/** 单个动作的求解结果。level 的 held = 按住；冲量的 held = 本帧增量非零。 */
export struct ActionValue {
	float value = 0.0f;
	bool held = false;
	bool pressed = false;
	bool released = false;
};

/**
 * 每帧动作集（按名字查询）。用 std::map 而非 unordered_map：求解结果需要可复现的遍历序
 * （日志/对账可读），而动作数量很小（十几个），O(log n) 与 O(1) 的差异不可测。
 */
export struct InputActions {
	std::map<std::string, ActionValue, std::less<>> values;

	/** 缺动作 = 全零（消费者不需要先判存在）。 */
	[[nodiscard]] const ActionValue& get(std::string_view name) const {
		static const ActionValue kZero{};
		const auto it = values.find(name);
		return it == values.end() ? kZero : it->second;
	}

	/** 写入一个动作的结果（求解侧与测试夹具共用）。 */
	void set(std::string name, ActionValue value) { values[std::move(name)] = value; }
};

}  // namespace Knodax
