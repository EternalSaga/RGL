module;
#include <fmt/format.h>
/**
 * mesh_cell_map_io:style_parse —— P4 CellMap v2 `style` 基础风格段的**读取分区**。
 *
 * 从 `:parse` 拆出的判据 = 主解析文件代码行护栏（加 style 后 620 > 500）；本分区只读
 * 可选 `style` 表（environment/light/exposure/ao/cutaway/camera），字段类型/空组/未知键/值域
 * 校验全部走 `validateCellMapStyle` 单一真相源。对外入口 `readCellMapStyle(root, map)`
 * 由 `:parse` 在表头之后调用。
 */
module mesh_cell_map_io:style_parse;

import mesh_cell_map_io;
import kdxstd;
import vkerror;
import lua_config;
import mesh_cell_map;

namespace Knodax {
namespace {

/** style 解析统一错误（cell_map 前缀）。 */
Error styleError(std::string_view message) {
	return Error{ErrorCode::ConfigLoadFailed, fmt::format("cell_map: {}", message)};
}

/** style 嵌套表白名单 lint（未知/非字符串键 = Error）。 */
std::optional<Error> lintStyleKeys(const LuaTable& table,
	std::span<const std::string_view> keys, std::string_view where) {
	for (auto&& kv : table.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || std::ranges::find(keys, std::string_view{*key}) == std::end(keys)) {
			return Error{ErrorCode::ConfigLoadFailed, fmt::format("cell_map: {} 未知键 '{}'", where,
				key ? std::string_view{*key} : std::string_view{"<非字符串键>"})};
		}
	}
	return std::nullopt;
}

/** style 可选标量字段：缺键 = 不覆盖；类型错 = Error。 */
template <typename T, typename Parse>
std::optional<Error> readScalar(const LuaTable& table, std::string_view key,
	std::string_view where, std::optional<T>& out, Parse parse, std::string_view want) {
	const LuaValue v = table[key];
	if (!v.valid())
		return std::nullopt;
	auto parsed = parse(v);
	if (!parsed)
		return styleError(fmt::format("{}.{} 必须是{}", where, key, want));
	out = *parsed;
	return std::nullopt;
}

/** LuaValue → 有限 double；非数/NaN/Inf = nullopt。 */
std::optional<double> finiteDoubleOf(const LuaValue& v) {
	const auto n = v.asDouble();
	if (!n || !std::isfinite(*n))
		return std::nullopt;
	return n;
}

/** style 三维向量字段（{x,y,z}）：缺键 = 不覆盖；形态/类型错 = Error。 */
std::optional<Error> readVec3(const LuaTable& group, std::string_view key,
	std::string_view where, std::optional<std::array<double, 3>>& out) {
	const LuaValue v = group[key];
	if (!v.valid())
		return std::nullopt;
	const LuaTable vec = LuaTable::fromValue(v);
	if (!vec.valid())
		return styleError(fmt::format("{}.{} 必须是 {{x,y,z}} 表", where, key));
	const std::string full = fmt::format("{}.{}", where, key);
	if (auto e = lintStyleKeys(vec, kStyleVec3Keys, full); e)
		return e;
	double xyz[3] = {0.0, 0.0, 0.0};
	const char* names[3] = {"x", "y", "z"};
	for (int i = 0; i < 3; ++i) {
		const LuaValue item = vec[names[i]];
		const auto n = item.valid() ? item.asDouble() : std::optional<double>{};
		if (!n || !std::isfinite(*n))
			return styleError(fmt::format("{}.{} 必须是有限数字", full, names[i]));
		xyz[i] = *n;
	}
	out = std::array<double, 3>{xyz[0], xyz[1], xyz[2]};
	return std::nullopt;
}

/** 读 style.environment 子表（hdr/hdr_size/intensity）。 */
std::optional<Error> readEnvironment(const LuaValue& value, CellMapStyle& style) {
	const LuaTable env = LuaTable::fromValue(value);
	if (!env.valid())
		return styleError("style.environment 必须是表");
	if (auto e = lintStyleKeys(env, kStyleEnvironmentKeys, "style.environment"); e)
		return e;
	if (auto e = readScalar(env, wire_keys::Hdr, "style.environment", style.environmentHdr,
			[](const LuaValue& v) -> std::optional<std::string> { return v.asString(); },
			"字符串"); e)
		return e;
	if (auto e = readScalar(env, wire_keys::HdrSize, "style.environment",
			style.environmentHdrSize,
			[](const LuaValue& v) -> std::optional<uint32_t> { return v.asUint32(); },
			"非负整数"); e)
		return e;
	if (auto e = readScalar(env, wire_keys::Intensity, "style.environment",
			style.environmentIntensity, finiteDoubleOf, "有限数字"); e)
		return e;
	if (!style.environmentHdr && !style.environmentHdrSize && !style.environmentIntensity)
		return styleError("style.environment 不能为空表");
	return std::nullopt;
}

/** 读 style.light 子表（direction/color/intensity/ambient）。 */
std::optional<Error> readLight(const LuaValue& value, CellMapStyle& style) {
	const LuaTable light = LuaTable::fromValue(value);
	if (!light.valid())
		return styleError("style.light 必须是表");
	if (auto e = lintStyleKeys(light, kStyleLightKeys, "style.light"); e)
		return e;
	if (auto e = readVec3(light, wire_keys::Direction, "style.light", style.lightDirection); e)
		return e;
	if (auto e = readVec3(light, wire_keys::Color, "style.light", style.lightColor); e)
		return e;
	if (auto e = readScalar(light, wire_keys::Intensity, "style.light", style.lightIntensity,
			finiteDoubleOf, "有限数字"); e)
		return e;
	if (auto e = readVec3(light, wire_keys::Ambient, "style.light", style.lightAmbient); e)
		return e;
	if (!style.lightDirection && !style.lightColor && !style.lightIntensity
		&& !style.lightAmbient)
		return styleError("style.light 不能为空表");
	return std::nullopt;
}

/** 读 style.ao 子表（strength）。 */
std::optional<Error> readAo(const LuaValue& value, CellMapStyle& style) {
	const LuaTable ao = LuaTable::fromValue(value);
	if (!ao.valid())
		return styleError("style.ao 必须是表");
	if (auto e = lintStyleKeys(ao, kStyleAoKeys, "style.ao"); e)
		return e;
	if (auto e = readScalar(ao, wire_keys::Strength, "style.ao", style.aoStrength,
			finiteDoubleOf, "有限数字"); e)
		return e;
	if (!style.aoStrength)
		return styleError("style.ao 不能为空表");
	return std::nullopt;
}

/** 读 style.cutaway.hidden_groups（字符串数组；升序规范化；重复/空串 = Error）。 */
std::optional<Error> readHiddenGroups(const LuaTable& cutaway, CellMapStyle& style) {
	const LuaValue v = cutaway[wire_keys::HiddenGroups];
	if (!v.valid())
		return std::nullopt;
	const LuaTable arr = LuaTable::fromValue(v);
	if (!arr.valid())
		return styleError("style.cutaway.hidden_groups 必须是字符串数组");
	std::vector<std::string> groups;
	groups.reserve(arr.size());
	for (size_t i = 0; i < arr.size(); ++i) {
		const auto text = arr[static_cast<int>(i)].asString();
		if (!text || text->empty())
			return styleError(fmt::format(
				"style.cutaway.hidden_groups[{}] 必须是非空字符串", i));
		groups.push_back(*text);
	}
	std::ranges::sort(groups);
	for (size_t i = 1; i < groups.size(); ++i)
		if (groups[i - 1] == groups[i])
			return styleError(fmt::format("style.cutaway.hidden_groups 重复 '{}'", groups[i]));
	style.cutawayHiddenGroups = std::move(groups);
	return std::nullopt;
}

/** 读 style.cutaway 子表（enabled/auto/hidden_groups）。 */
std::optional<Error> readCutaway(const LuaValue& value, CellMapStyle& style) {
	const LuaTable cut = LuaTable::fromValue(value);
	if (!cut.valid())
		return styleError("style.cutaway 必须是表");
	if (auto e = lintStyleKeys(cut, kStyleCutawayKeys, "style.cutaway"); e)
		return e;
	if (auto e = readScalar(cut, wire_keys::Enabled, "style.cutaway", style.cutawayEnabled,
			[](const LuaValue& v) -> std::optional<bool> { return v.asBool(); },
			"布尔值"); e)
		return e;
	if (auto e = readScalar(cut, wire_keys::Auto, "style.cutaway", style.cutawayAuto,
			[](const LuaValue& v) -> std::optional<bool> { return v.asBool(); },
			"布尔值"); e)
		return e;
	if (auto e = readHiddenGroups(cut, style); e)
		return e;
	if (!style.cutawayEnabled && !style.cutawayAuto && !style.cutawayHiddenGroups)
		return styleError("style.cutaway 不能为空表");
	return std::nullopt;
}

/** 读 style.camera.follow 子表（enabled/height/distance/yaw/pitch/rotate）。 */
std::optional<Error> readFollow(const LuaValue& value, CellMapCameraOverride& camera) {
	const LuaTable follow = LuaTable::fromValue(value);
	if (!follow.valid())
		return styleError("style.camera.follow 必须是表");
	if (auto e = lintStyleKeys(follow, kStyleFollowKeys, "style.camera.follow"); e)
		return e;
	CellMapFollowCamera out;
	if (auto e = readScalar(follow, wire_keys::Enabled, "style.camera.follow", out.enabled,
			[](const LuaValue& v) -> std::optional<bool> { return v.asBool(); },
			"布尔值"); e)
		return e;
	if (auto e = readScalar(follow, wire_keys::Height, "style.camera.follow", out.height,
			finiteDoubleOf, "有限数字"); e)
		return e;
	if (auto e = readScalar(follow, wire_keys::Distance, "style.camera.follow", out.distance,
			finiteDoubleOf, "有限数字"); e)
		return e;
	if (auto e = readScalar(follow, wire_keys::Yaw, "style.camera.follow", out.yaw,
			finiteDoubleOf, "有限数字"); e)
		return e;
	if (auto e = readScalar(follow, wire_keys::Pitch, "style.camera.follow", out.pitch,
			finiteDoubleOf, "有限数字"); e)
		return e;
	if (auto e = readScalar(follow, wire_keys::Rotate, "style.camera.follow", out.rotate,
			[](const LuaValue& v) -> std::optional<bool> { return v.asBool(); },
			"布尔值"); e)
		return e;
	if (!out.hasAny())
		return styleError("style.camera.follow 不能为空表");
	camera.follow = std::move(out);
	return std::nullopt;
}

/** 读 style.camera 子表（mode + 可选 follow）。 */
std::optional<Error> readCamera(const LuaValue& value, CellMapStyle& style) {
	const LuaTable camera = LuaTable::fromValue(value);
	if (!camera.valid())
		return styleError("style.camera 必须是表");
	if (auto e = lintStyleKeys(camera, kStyleCameraKeys, "style.camera"); e)
		return e;
	CellMapCameraOverride out;
	if (auto e = readScalar(camera, wire_keys::Mode, "style.camera", out.mode,
			[](const LuaValue& v) -> std::optional<std::string> { return v.asString(); },
			"字符串"); e)
		return e;
	if (const LuaValue follow = camera[wire_keys::Follow]; follow.valid())
		if (auto e = readFollow(follow, out); e)
			return e;
	if (!out.hasAny())
		return styleError("style.camera 不能为空表");
	style.camera = std::move(out);
	return std::nullopt;
}

/** 读 style 表内各可选字段（缺键 = 不覆盖；表类字段统一走 readTable 降低分支嵌套）。 */
std::optional<Error> readStyleFields(const LuaTable& table, CellMapStyle& style) {
	const auto readTable = [&table, &style](std::string_view key,
		auto read) -> std::optional<Error> {
		const LuaValue value = table[key];
		if (!value.valid())
			return std::nullopt;
		return read(value, style);
	};
	if (auto e = readTable(wire_keys::Environment, readEnvironment); e)
		return e;
	if (auto e = readTable(wire_keys::Light, readLight); e)
		return e;
	if (auto e = readScalar(table, wire_keys::Exposure, "style", style.exposure,
			finiteDoubleOf, "有限数字"); e)
		return e;
	if (auto e = readTable(wire_keys::Ao, readAo); e)
		return e;
	if (auto e = readTable(wire_keys::Cutaway, readCutaway); e)
		return e;
	if (auto e = readTable(wire_keys::Camera, readCamera); e)
		return e;
	return std::nullopt;
}

}  // namespace

/** 读可选 style 段并校验（供 :parse 调用；缺键 = 不覆盖）。 */
std::optional<Error> readCellMapStyle(const LuaTable& root, CellMap& map) {
	const LuaValue styleValue = root[wire_keys::Style];
	if (!styleValue.valid())
		return std::nullopt;
	const LuaTable table = LuaTable::fromValue(styleValue);
	if (!table.valid())
		return styleError("字段 'style' 必须是表");
	if (auto e = lintStyleKeys(table, kStyleKeys, "style"); e)
		return e;
	CellMapStyle style;
	if (auto e = readStyleFields(table, style); e)
		return e;
	if (auto e = validateCellMapStyle(style); e)
		return styleError(*e);
	map.style = std::move(style);
	return std::nullopt;
}

}  // namespace Knodax
