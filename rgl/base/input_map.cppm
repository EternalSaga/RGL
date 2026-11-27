module;
#include <fmt/format.h>
export module input_map;

/**
 * input_map —— Lua 动作映射的**解析 + 求解**（rlbase，纯 CPU，零 SDL / 零设备）。
 *
 * ## 为什么这是一条缝
 *
 * 输入形态 = 「configs/input.lua 源文件（或内置默认表）」，输出 = 「按名字索引的 InputActions」。
 * 与 input_types 的分工：那边是设备的**值**，这边是「值 → 语义动作」的**规则**，失效形态不同轴
 * （设备翻译错了 = 键没进快照；规则错了 = 快照有了但动作不对），故分两个模块。
 * 与 camera 的分工：内核只认动作 id，不认 `interact` / `party.step` 这类玩法语义（设计稿 §2）。
 *
 * 错误策略（设计稿 §3）：未知前缀 / 未知键名 / 未知手柄按钮 / 非法死区 / actions 非表 /
 * 重复动作 / 空动作 = 解析失败并点名文件与动作，**不静默回落默认**；只有「文件不存在」才
 * 回落到内置默认表并 warn 一次（QA 配置目录不必各自复制 input.lua）。
 */

import rlstd;
import input_types;
import lua_config;
import vkerror;
import rllogger;

namespace RGL {

/** 绑定类别：level（键/鼠标按键/手柄按钮）或冲量（鼠标增量/滚轮/手柄轴）。 */
export enum class BindingKind {
	Key, MouseButton, MouseMotionX, MouseMotionY, WheelY, GamepadButton, GamepadAxis,
};

/** 一条绑定的编译形态：加载期解析一次，帧循环只读它（不再碰字符串）。 */
export struct CompiledBinding {
	BindingKind kind = BindingKind::Key;
	uint16_t index = 0;   ///< 枚举序号（key / mouse button / gamepad button / gamepad axis）
	float sign = 1.0f;    ///< 轴的 + / -（设计稿 §3 的 `pad:left_y-`）
	bool axisRectified = false;  ///< 绑定写了显式 + / - ⟹ 只取该半轴（另一半交给反向动作）
};

/**
 * 动作名 → 绑定原文 + 编译结果。`bindings` 保留给日志/测试/热重载对账；`compiled` 是帧循环
 * 唯一读取面——加载期一次 parseBinding，求值期不再解析字符串（也不再有"理论上会失败的分支"）。
 */
export struct InputMap {
	float deadzone = 0.15f;
	std::map<std::string, std::vector<std::string>, std::less<>> bindings;
	std::map<std::string, std::vector<CompiledBinding>, std::less<>> compiled;
};

/** 声明（定义在本文件下方）：内置默认表与 Lua 表都通过它产出帧循环读取的 compiled。 */
export [[nodiscard]] std::expected<void, Error> compileInputMap(InputMap& map,
	std::string_view chunkName);

namespace {

/** ASCII 小写归一（绑定语法大小写不敏感）：不靠 locale / cctype。 */
std::string lowerAscii(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (const char c : text)
		out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
	return out;
}

// 源码扫描只需 ASCII 字符类：本地判定，不给本 TU 的 GMF 引入 <cctype> 例外
/** ASCII 空白判定（源码扫描用）。 */
bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'
	|| c == '\f' || c == '\v'; }
/** ASCII 字母判定（键名首字符）。 */
bool isAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
/** ASCII 字母数字判定（键名后续字符）。 */
bool isAlnum(char c) { return isAlpha(c) || (c >= '0' && c <= '9'); }

/** 四种前缀各自的解析器（拆的判据 = 输入前缀不同、失败归因不同）。 */
[[nodiscard]] std::expected<CompiledBinding, std::string> parseKeyBinding(std::string_view name,
	std::string_view text) {
	const auto key = keyFromName(name);
	if (!key)
		return std::unexpected(fmt::format("未知键名 '{}'（绑定 '{}'）", name, text));
	return CompiledBinding{.kind = BindingKind::Key, .index = static_cast<uint16_t>(*key)};
}

/** 鼠标绑定：按键或 motion_x/motion_y 冲量。 */
[[nodiscard]] std::expected<CompiledBinding, std::string> parseMouseBinding(std::string_view name,
	std::string_view text) {
	if (const auto button = mouseButtonFromName(name))
		return CompiledBinding{.kind = BindingKind::MouseButton, .index = static_cast<uint16_t>(*button)};
	if (name == "motion_x")
		return CompiledBinding{.kind = BindingKind::MouseMotionX};
	if (name == "motion_y")
		return CompiledBinding{.kind = BindingKind::MouseMotionY};
	return std::unexpected(fmt::format("未知鼠标名 '{}'（绑定 '{}'）", name, text));
}

/** 滚轮绑定：只支持 wheel:y（垂直增量）。 */
[[nodiscard]] std::expected<CompiledBinding, std::string> parseWheelBinding(std::string_view name,
	std::string_view text) {
	if (name != "y")
		return std::unexpected(fmt::format("未知滚轮轴 '{}'（绑定 '{}'，只支持 wheel:y）", name, text));
	return CompiledBinding{.kind = BindingKind::WheelY};
}

/** 手柄绑定：轴（可带 +/-）与按钮按末位符号分家。 */
[[nodiscard]] std::expected<CompiledBinding, std::string> parsePadBinding(std::string_view name,
	std::string_view text) {
	std::string_view axisName = name;
	float sign = 1.0f;
	bool rectified = false;
	if (!axisName.empty() && (axisName.back() == '+' || axisName.back() == '-')) {
		sign = axisName.back() == '-' ? -1.0f : 1.0f;
		rectified = true;
		axisName.remove_suffix(1);
	}
	if (const auto axis = gamepadAxisFromName(axisName))
		return CompiledBinding{.kind = BindingKind::GamepadAxis,
			.index = static_cast<uint16_t>(*axis), .sign = sign,
			.axisRectified = rectified};
	if (sign != 1.0f)
		return std::unexpected(fmt::format("未知手柄轴 '{}'（绑定 '{}'）", axisName, text));
	if (const auto button = gamepadButtonFromName(name))
		return CompiledBinding{.kind = BindingKind::GamepadButton,
			.index = static_cast<uint16_t>(*button)};
	return std::unexpected(fmt::format("未知手柄按钮 '{}'（绑定 '{}'）", name, text));
}

/** 整条绑定字符串 → 编译形态；大小写不敏感（`KEY:W` / `mouse:MOTION_X` 都认）。 */
[[nodiscard]] std::expected<CompiledBinding, std::string> parseBinding(std::string_view raw) {
	const std::string text = lowerAscii(raw);
	const std::string_view lowered = text;  // string::substr 返回 string（临时）——必须显式转 view
	const auto colon = lowered.find(':');
	if (colon == std::string_view::npos)
		return std::unexpected(fmt::format("绑定 '{}' 缺少 '前缀:名字' 分隔符", raw));
	const std::string_view prefix = lowered.substr(0, colon);
	const std::string_view name = lowered.substr(colon + 1);
	if (prefix == "key") return parseKeyBinding(name, text);
	if (prefix == "mouse") return parseMouseBinding(name, text);
	if (prefix == "wheel") return parseWheelBinding(name, text);
	if (prefix == "pad") return parsePadBinding(name, text);
	return std::unexpected(fmt::format("未知绑定前缀 '{}'（绑定 '{}'）", prefix, text));
}

/** 内置默认表：与设计稿 §3 的 configs/input.lua 逐条等价（缺文件时使用）。 */
InputMap defaultInputMap() {
	InputMap map;
	map.deadzone = 0.15f;
	map.bindings["camera_forward"] = {{"key:w"}, {"key:up"}, {"pad:left_y-"}};
	map.bindings["camera_back"] = {{"key:s"}, {"key:down"}, {"pad:left_y+"}};
	map.bindings["camera_left"] = {{"key:a"}, {"key:left"}, {"pad:left_x-"}};
	map.bindings["camera_right"] = {{"key:d"}, {"key:right"}, {"pad:left_x+"}};
	map.bindings["look_x"] = {{"mouse:motion_x"}, {"pad:right_x"}};
	map.bindings["look_y"] = {{"mouse:motion_y"}, {"pad:right_y"}};
	map.bindings["orbit"] = {{"mouse:left"}, {"pad:right_shoulder"}};
	map.bindings["zoom"] = {{"wheel:y"}, {"pad:left_trigger+"}};
	map.bindings["debug_log_pose"] = {{"key:f1"}};
	map.bindings["interact"] = {{"key:e"}, {"pad:south"}};
	map.bindings["confirm"] = {{"key:enter"}, {"pad:south"}};
	map.bindings["cancel"] = {{"key:escape"}, {"pad:east"}};
	// 内置表也必须编译：缺文件走这条路，帧循环只读 compiled（不因来源不同而分叉）。
	const auto compiled = compileInputMap(map, "builtin-default");
	if (!compiled)
		if (auto* logger = RLLogger::getInstance())
			logger->error("[input] 内置默认动作表编译失败: {}", compiled.error().message);
	return map;
}

/**
 * 重复动作键探测：Lua 表对重复键是「后者覆盖前者」，值树里看不到重复；笔误因此会静默生效。
 * 这里在**源文件文本**上把 actions 块里的 `name =` 行逐行数一遍（先剥 `--` 注释），重复即失败。
 * 只认「行首标识符 + =」这一形态，与设计稿 §3 的排版一致，不做完整 Lua 语法树。
 */
/** 行注释：光标停在 `--` 上时跳到行尾（外层 for 的 ++i 负责跨过换行）。 */
void skipLineComment(std::string_view source, size_t& i) {
	if (source[i] == '-' && i + 1 < source.size() && source[i + 1] == '-')
		while (i < source.size() && source[i] != '\n')
			++i;
}

/** 行首的 `identifier =` → (键名, 标识符结束位)；不是键形态 = nullopt。 */
[[nodiscard]] std::optional<std::pair<std::string_view, size_t>> keyAt(std::string_view source,
	size_t i) {
	size_t j = i;
	while (j < source.size() && isSpace(source[j]))
		++j;
	if (j >= source.size() || !(isAlpha(source[j]) || source[j] == '_'))
		return std::nullopt;
	const size_t begin = j;
	while (j < source.size() && (isAlnum(source[j]) || source[j] == '_'))
		++j;
	size_t k = j;
	while (k < source.size() && isSpace(source[k]))
		++k;
	if (k >= source.size() || source[k] != '=')
		return std::nullopt;
	return std::pair{source.substr(begin, j - begin), j};
}

/** `actions = {` 的开括号位置；没有这个块 = nullopt。 */
[[nodiscard]] std::optional<size_t> actionsBlockStart(std::string_view source) {
	const size_t pos = source.find("actions");
	if (pos == std::string_view::npos)
		return std::nullopt;
	const size_t brace = source.find('{', pos);
	const size_t eq = source.find('=', pos);
	if (brace == std::string_view::npos || eq == std::string_view::npos || eq > brace)
		return std::nullopt;
	return brace;
}

/** 收集 actions 块深度 1 的行首键名（括号回到 0 = 块结束）。 */
[[nodiscard]] std::vector<std::string_view> collectActionKeys(std::string_view source,
	size_t start) {
	std::vector<std::string_view> keys;
	int depth = 0;
	for (size_t i = start; i < source.size(); ++i) {
		skipLineComment(source, i);
		if (i >= source.size())
			break;
		const char c = source[i];
		if (c == '{') { ++depth; continue; }
		if (c == '}') {
			if (--depth == 0)
				break;
			continue;
		}
		if (depth != 1 || !isSpace(c))
			continue;
		const auto key = keyAt(source, i);
		if (!key)
			continue;
		keys.push_back(key->first);
		i = key->second - 1;
	}
	return keys;
}

/** 键名列表里第一次重复（Lua 值树看不到重复，必须在源码层抓）。 */
[[nodiscard]] std::optional<std::string> firstDuplicate(
	const std::vector<std::string_view>& keys) {
	for (size_t i = 0; i < keys.size(); ++i)
		for (size_t j = 0; j < i; ++j)
			if (keys[i] == keys[j])
				return std::string(keys[i]);
	return std::nullopt;
}

/** 主流程：定位 actions 块 → 收集行首键名 → 首次重复即点名。 */
[[nodiscard]] std::optional<std::string> duplicateActionKey(std::string_view source) {
	const auto start = actionsBlockStart(source);
	return start ? firstDuplicate(collectActionKeys(source, *start)) : std::nullopt;
}

}  // namespace

/**
 * 死区读取：缺键 = 默认 0.15；**键在场**但类型错/非有限/越界 = 启动失败点名。
 * 不能把类型错静默当缺键——那正是「改了配置没生效、日志还喊正常」的假绿形态。
 */
[[nodiscard]] std::expected<float, Error> readDeadzone(const LuaTable& root,
	std::string_view chunkName) {
	const LuaValue value = root["deadzone"];
	if (!value.valid())
		return 0.15f;
	if (value.get_type() != LuaType::Number)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("input config ({}): deadzone 类型错（要 number，实为 {}）",
				chunkName, luaTypeName(value.get_type()))});
	const auto dz = value.asDouble();
	if (!dz || !std::isfinite(*dz) || !(*dz >= 0.0 && *dz < 1.0))
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("input config ({}): 非法死区 {}（要有限数 0 <= deadzone < 1）",
				chunkName, dz ? *dz : 0.0)});
	return static_cast<float>(*dz);
}

/** 顶层只允许 deadzone / actions；未知键与 camera/scene 的未知键 lint 同口径：启动失败。 */
[[nodiscard]] std::expected<void, Error> validateTopLevelKeys(const LuaTable& root,
	std::string_view chunkName) {
	for (const auto& [key, value] : root.entries()) {
		const auto name = key.asString();
		if (!name || (*name != "deadzone" && *name != "actions"))
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("input config ({}): 未知顶层键 '{}'（只允许 deadzone / actions）",
					chunkName, name ? *name : "<非字符串键>")});
	}
	return {};
}

/** 一个动作 → 绑定原文数组；空动作/非字符串绑定点名动作。 */
[[nodiscard]] std::expected<std::vector<std::string>, Error> readActionList(
	const std::pair<std::string, LuaValue>& entry, std::string_view chunkName) {
	const auto name = entry.first;
	const LuaTable list = asTable(entry.second);
	if (!list.valid())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("input config ({}): 动作 '{}' 必须是绑定数组", chunkName, name)});
	if (list.size() == 0)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("input config ({}): 动作 '{}' 是空动作（无绑定）", chunkName, name)});
	std::vector<std::string> parsed;
	parsed.reserve(list.size());
	for (size_t i = 0; i < list.size(); ++i) {
		const auto text = list[static_cast<int>(i)].asString();
		if (!text)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("input config ({}): 动作 '{}' 的第 {} 条绑定不是字符串",
					chunkName, name, i)});
		parsed.push_back(*text);
	}
	return parsed;
}

/** actions 表 → 动作名到绑定原文的映射；未知动作名允许（消费方自己认）。 */
[[nodiscard]] std::expected<InputMap, Error> readActions(const LuaTable& root,
	std::string_view chunkName) {
	const LuaTable actions = root.getTable("actions");
	if (!actions.valid())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("input config ({}): actions 必须是表", chunkName)});
	InputMap map;
	for (auto&& kv : actions.entries()) {
		const auto name = kv.first.asString();
		if (!name)
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("input config ({}): actions 的键必须是字符串动作名", chunkName)});
		auto list = readActionList({*name, kv.second}, chunkName);
		if (!list)
			return std::unexpected(std::move(list).error());
		map.bindings[*name] = std::move(*list);
	}
	return map;
}

/**
 * 加载期把绑定原文编译进 `compiled`：解析期就点名动作，帧循环只读编译结果。
 * 幂等（重编译会覆盖同一动作），热重载换表后由调用方重新调用或整体替换 InputMap。
 */
export [[nodiscard]] std::expected<void, Error> compileInputMap(InputMap& map,
	std::string_view chunkName) {
	map.compiled.clear();
	for (const auto& [action, list] : map.bindings) {
		auto& out = map.compiled[action];
		out.reserve(list.size());
		for (const auto& text : list) {
			auto parsed = parseBinding(text);
			if (!parsed)
				return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
					fmt::format("input config ({}): 动作 '{}': {}", chunkName, action,
						parsed.error())});
			out.push_back(std::move(*parsed));
		}
	}
	return {};
}

/**
 * 解析一份 input.lua 源码（字符串入口，便于单测；文件入口见 loadInputMap）。
 * 未知动作名允许（消费方自己认）；空动作 / 非字符串绑定 / 解析失败均报错点名动作。
 */
export [[nodiscard]] std::expected<InputMap, Error> parseInputMap(std::string_view source,
	std::string_view chunkName) {
	if (const auto dup = duplicateActionKey(source))
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("input config ({}): 重复动作 '{}'", chunkName, *dup)});
	auto rootResult = parseLuaConfig(source, chunkName);
	if (!rootResult)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("input config ({}): {}", chunkName, rootResult.error())});
	if (auto keys = validateTopLevelKeys(*rootResult, chunkName); !keys)
		return std::unexpected(std::move(keys).error());
	auto deadzone = readDeadzone(*rootResult, chunkName);
	if (!deadzone)
		return std::unexpected(std::move(deadzone).error());
	auto map = readActions(*rootResult, chunkName);
	if (!map)
		return std::unexpected(std::move(map).error());
	if (auto compiled = compileInputMap(*map, chunkName); !compiled)
		return std::unexpected(std::move(compiled).error());
	map->deadzone = *deadzone;
	return map;
}

/** 文件入口：缺文件 = 内置默认 + warn 一次；其它错误 = ConfigLoadFailed（不回落默认）。 */
export [[nodiscard]] std::expected<InputMap, Error> loadInputMap(std::string_view path) {
	{
		std::ifstream probe{std::string(path)};
		if (!probe.is_open()) {
			static bool warned = false;
			if (!warned) {
				warned = true;
				if (auto* logger = RLLogger::getInstance())
					logger->warn("Input config not found ({}), using built-in defaults (WASD/左键/滚轮/F1)",
						std::string(path));
			}
			return defaultInputMap();
		}
	}
	std::ifstream in{std::string(path)};
	const std::string source{std::istreambuf_iterator<char>{in},
		std::istreambuf_iterator<char>{}};
	return parseInputMap(source, path);
}

/** 一条绑定在当前快照下的 (值, 是否激活)；冲量类的 held = 本帧增量非零。 */
[[nodiscard]] static std::pair<float, bool> bindingValue(const CompiledBinding& binding,
	const InputSnapshot& snapshot) {
	const int index = static_cast<int>(binding.index);
	switch (binding.kind) {
		case BindingKind::Key: {
			const bool h = snapshot.keys[index];
			return {h ? 1.0f : 0.0f, h};
		}
		case BindingKind::MouseButton: {
			const bool h = snapshot.mouseButtons[index];
			return {h ? 1.0f : 0.0f, h};
		}
		case BindingKind::MouseMotionX:
			return {snapshot.mouseMotion.x, snapshot.mouseMotion.x != 0.0f};
		case BindingKind::MouseMotionY:
			return {snapshot.mouseMotion.y, snapshot.mouseMotion.y != 0.0f};
		case BindingKind::WheelY:
			return {snapshot.wheelY, snapshot.wheelY != 0.0f};
		case BindingKind::GamepadButton: {
			const bool h = snapshot.gamepadButtons[index];
			return {h ? 1.0f : 0.0f, h};
		}
		case BindingKind::GamepadAxis: {
			const float raw = snapshot.gamepadAxes[index] * binding.sign;
			// 显式 + / - = 半轴动作：推反方向时本动作必须为 0，否则同一摇杆同时驱动
			// forward 与 back（fps 一次走双倍距离）。无符号的 look_x 等仍吃完整 [-1,1]。
			const float v = binding.axisRectified ? std::max(0.0f, raw) : raw;
			return {v, v != 0.0f};
		}
	}
	return {0.0f, false};  // 不可达（枚举穷尽）；满足编译器「非空返回」要求
}

/**
 * 每帧求解：动作 → ActionValue。多绑定取绝对值最大的那条（OR 语义），边沿由上一帧的
 * held 比出来。`prev` 传上一帧的 InputActions（由调用方在覆盖前留副本）。
 */
export [[nodiscard]] InputActions resolveActions(const InputMap& map, const InputActions& prev,
	const InputSnapshot& snapshot) {
	InputActions out;
	for (const auto& [name, bindings] : map.compiled) {
		float best = 0.0f;
		bool held = false;
		for (const auto& binding : bindings) {
			const auto [value, active] = bindingValue(binding, snapshot);
			if (active)
				held = true;
			if (std::abs(value) > std::abs(best))
				best = value;
		}
		const bool wasHeld = prev.get(name).held;
		out.set(name, ActionValue{.value = best, .held = held,
			.pressed = held && !wasHeld, .released = !held && wasHeld});
	}
	return out;
}

}  // namespace RGL
