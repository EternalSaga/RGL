module;
module render_graph_config:impl;
import kdxfmt;

import render_graph_config;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import file_io;  // 文件 IO 唯一出口（探测器 / 整读）
import vkerror;
import render_graph;
import lua_config;
import lua_roles_generated;

namespace Knodax {

// loadRenderGraphConfig 定义（Lua 实现移出接口 TU；本单元是叶子边）。
// 阶段 3 P1：只解析显式选路（preset / graph），旧 attachments/passes 数据表、空表、缺文件
// 全部结构化失败，不回落 C++ 图；base plan 的装载/求值归 assembleGraph（每安全点重求值）。

namespace {

/** 正常选路的提示文案（多条失败路径共用）。 */
constexpr std::string_view kSelectionHint =
	"use Lua plan selection: return { preset = \"builtin_deferred\" } (plan base, "
	"kdx/data/plans/base/<preset>.lua) or return { graph = \"stylized/<name>\" } "
	"(plan stylized, kdx/data/plans/stylized/<name>.lua)";

/** 选路名段是否安全（只允许 [A-Za-z0-9_-]；拒绝路径分隔符与 `..`）。 */
bool validSelectionName(std::string_view name) {
	if (name.empty())
		return false;
	for (const char c : name)
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
				|| c == '_' || c == '-'))
			return false;
	return true;
}

/** 结构化配置错误（统一文案前缀）。 */
std::expected<RgGraphSelection, Error> selectionError(std::string_view path,
	std::string_view detail) {
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
		fmt::format("render graph config ({}): {}", path, detail)});
}

/** 拒绝已移除的旧图形态键（attachments/passes 数据表 / variant）。 */
std::optional<std::string> legacySelectionKeyDetail(const LuaTable& root) {
	if (root["attachments"].valid() || root["passes"].valid())
		return fmt::format("'attachments'/'passes' 数据表图形态已移除（图源统一 Lua plan）；{}",
			kSelectionHint);
	if (root["variant"].valid())
		return fmt::format("'variant' 键已删除（不再有 C++ 图变体）；{}", kSelectionHint);
	return std::nullopt;
}

/** 根键白名单（拼错 preset/graph = 响亮拒绝，不静默回落）。 */
std::optional<std::string> unknownRootKeyDetail(const LuaTable& root) {
	for (const auto& [key, value] : root.entries()) {
		const auto name = key.asString();
		if (name && (*name == "preset" || *name == "graph"))
			continue;
		const std::string shown = name ? *name : "<non-string-key>";
		return fmt::format("未知根键 '{}'（只允许 preset / graph 二选一）；{}", shown,
			kSelectionHint);
	}
	return std::nullopt;
}

/** 解析 `preset` 值（必须是安全标识符）。 */
std::expected<RgGraphSelection, Error> parsePresetValue(const LuaValue& value,
	std::string_view path) {
	const auto preset = value.asString();
	if (!preset)
		return selectionError(path, "'preset' 必须是字符串（plan base 预设名）");
	if (!validSelectionName(*preset))
		return selectionError(path, fmt::format(
			"preset '{}' 非法（只允许 [A-Za-z0-9_-]）", *preset));
	return RgGraphSelection{.stylized = false, .name = *preset};
}

/** 解析 `graph = "stylized/<name>"` 值。 */
std::expected<RgGraphSelection, Error> parseGraphValue(const LuaValue& value,
	std::string_view path) {
	const auto graph = value.asString();
	if (!graph)
		return selectionError(path, "'graph' 必须是字符串（形态 stylized/<name>）");
	constexpr std::string_view kStylizedPrefix = "stylized/";
	if (!graph->starts_with(kStylizedPrefix))
		return selectionError(path, fmt::format(
			"graph '{}' 必须形如 stylized/<name>（plan stylized 路径）", *graph));
	const std::string name{graph->substr(kStylizedPrefix.size())};
	if (!validSelectionName(name))
		return selectionError(path, fmt::format(
			"graph '{}' 的 <name> 非法（只允许 [A-Za-z0-9_-]）", *graph));
	return RgGraphSelection{.stylized = true, .name = name};
}

/** 解析显式选路表：只允许 preset 或 graph 恰好一枚键；其余键/旧形态逐条点名拒绝。 */
std::expected<RgGraphSelection, Error> parseSelection(const LuaTable& root,
	std::string_view path) {
	if (const auto legacy = legacySelectionKeyDetail(root))
		return selectionError(path, *legacy);
	if (const auto unknown = unknownRootKeyDetail(root))
		return selectionError(path, *unknown);
	const bool hasPreset = root["preset"].valid();
	const bool hasGraph = root["graph"].valid();
	if (!hasPreset && !hasGraph)
		return selectionError(path, fmt::format(
			"缺少显式选路（空表不再回落内建图）；{}", kSelectionHint));
	if (hasPreset && hasGraph)
		return selectionError(path, fmt::format(
			"'preset' 与 'graph' 只能出现一个；{}", kSelectionHint));
	return hasPreset ? parsePresetValue(root["preset"], path)
		: parseGraphValue(root["graph"], path);
}

}  // namespace

std::expected<RgGraphSelection, Error> loadRenderGraphConfig(std::string_view path) {
	if (!file_io::readable(path))
		return selectionError(path, fmt::format(
			"文件不存在（不再回落内建图）；{}", kSelectionHint));
	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	if (!loaded)
		return selectionError(path, loaded.error());
	return parseSelection(*loaded, path);
}

}  // namespace Knodax
