module;
#include <fmt/format.h>
/**
 * mesh_cell_map_io 的规范化写出分区（`module mesh_cell_map_io:write;`）：
 * CellMap → 固定键序/缩进/RLE 合并/最短往返 double/Lua 字符串转义的 Lua 源码文本。
 *
 * 写出前先跑 `validateCellMap`：非法地图（含 NaN/Inf、坏派生列、非法 link 枚举）拒绝写出，
 * 不产出半份坏 doc。键名全部走主接口的 `wire_keys`，与解析侧同一份。判据 =
 * tests/test_mesh_cell_map_io.cppm（golden 字节、double 向量、拒绝分支）。
 */
module mesh_cell_map_io:write;

import mesh_cell_map_io;
import rlstd;
import vkerror;
import mesh_cell_map;

namespace RGL {
namespace {

/** 统一的 Error 构造（与解析分区同前缀，日志里统一按 cell_map 归因）。 */
Error writeError(std::string_view message) {
	return Error{ErrorCode::ConfigLoadFailed, fmt::format("cell_map: {}", message)};
}

/** link 排序键（元组，顺序与 validateCellMap 一致）。 */
auto linkKey(const CellLink& link) {
	return std::make_tuple(link.fromCell, link.fromLevel, link.toCell, link.toLevel,
		static_cast<uint8_t>(link.kind));
}

/** 枚举 → kind 字符串；越界枚举返回 nullopt（写出拒绝，不静默回落 ramp）。 */
std::optional<std::string_view> kindName(LinkKind kind) {
	switch (kind) {
		case LinkKind::Ramp: return "ramp";
		case LinkKind::Stairs: return "stairs";
		case LinkKind::Ladder: return "ladder";
		case LinkKind::Drop: return "drop";
		case LinkKind::Elevator: return "elevator";
	}
	return std::nullopt;
}

/** 浮点最短往返文本（整数形态补 ".0"；非有限拒绝）。 */
std::expected<std::string, Error> formatCanonicalDouble(double value, std::string_view field) {
	if (!std::isfinite(value))
		return std::unexpected(writeError(fmt::format(
			"字段 '{}' 不是有限数（NaN/Inf 拒绝写出）", field)));
	char buffer[64];
	const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
	if (result.ec != std::errc{})
		return std::unexpected(writeError(fmt::format(
			"字段 '{}' 的 double 无法格式化", field)));
	std::string text(buffer, result.ptr);
	if (text.find_first_of(".eE") == std::string::npos)
		text += ".0";
	return text;
}

/** 追加 `    key = <double>,\n`；失败上抛字段名。 */
std::expected<void, Error> appendDoubleLine(std::string& out, std::string_view key,
	std::string_view field, double value) {
	auto text = formatCanonicalDouble(value, field);
	if (!text)
		return std::unexpected(std::move(text).error());
	out += "    ";
	out += key;
	out += " = ";
	out += *text;
	out += ",\n";
	return {};
}

/** 追加 Lua 字符串字面量（固定转义；UTF-8 字节原样输出）。 */
void appendLuaString(std::string& out, std::string_view text) {
	out.push_back('"');
	for (const unsigned char c : text) {
		switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20 || c == 0x7f) {
					out.push_back('\\');
					out.push_back(static_cast<char>('0' + c / 100));
					out.push_back(static_cast<char>('0' + (c / 10) % 10));
					out.push_back(static_cast<char>('0' + c % 10));
				} else {
					out.push_back(static_cast<char>(c));
				}
				break;
		}
	}
	out.push_back('"');
}

/** 把 RLE 列追加成 `{ {值, 长度}, ... }`，相邻同值合并（全零地图 = 一个 run）。 */
void appendRuns(std::string& out, std::string_view key,
	const std::vector<uint8_t>& column) {
	out += "    ";
	out += key;
	out += " = {";
	bool first = true;
	for (size_t i = 0; i < column.size();) {
		const uint8_t value = column[i];
		size_t end = i + 1;
		while (end < column.size() && column[end] == value)
			++end;
		out += first ? "" : ",";
		out += " {";
		out += std::to_string(value);
		out += ", ";
		out += std::to_string(end - i);
		out += "}";
		first = false;
		i = end;
	}
	out += " },\n";
}

/** 追加一条 placement（固定字段序；可选 script 只在存在时写）。 */
std::expected<void, Error> appendPlacement(std::string& out, const Placement& p) {
	out += "        { id = ";
	out += std::to_string(p.id);
	out += ", asset = ";
	out += std::to_string(p.asset);
	out += ", x = ";
	out += std::to_string(p.cellX);
	out += ", z = ";
	out += std::to_string(p.cellZ);
	out += ", w = ";
	out += std::to_string(p.width);
	out += ", d = ";
	out += std::to_string(p.depth);
	out += ", level = ";
	out += std::to_string(p.level);
	out += ", yaw = ";
	out += std::to_string(p.yaw);
	out += ", scale = ";
	auto scale = formatCanonicalDouble(p.scale, "placements.scale");
	if (!scale)
		return std::unexpected(std::move(scale).error());
	out += *scale;
	if (p.script) {
		out += ", script = ";
		appendLuaString(out, *p.script);
	}
	out += " },\n";
	return {};
}

/** 追加一条 link（kind 闭集合；未知枚举拒绝写出）。 */
std::expected<void, Error> appendLink(std::string& out, const CellLink& link) {
	auto kind = kindName(link.kind);
	if (!kind)
		return std::unexpected(writeError(fmt::format(
			"link kind 枚举值 {} 非法，拒绝写出", static_cast<int>(link.kind))));
	out += "        { from = ";
	out += std::to_string(link.fromCell);
	out += ", from_level = ";
	out += std::to_string(link.fromLevel);
	out += ", to = ";
	out += std::to_string(link.toCell);
	out += ", to_level = ";
	out += std::to_string(link.toLevel);
	out += ", kind = ";
	appendLuaString(out, *kind);
	out += " },\n";
	return {};
}

/** 单行 vec3 `key = { x, y, z }`（定义在 style 段；portal spawn 也用）。 */
std::expected<void, Error> appendVec3(std::string& out, std::string_view key,
	std::string_view field, const std::array<double, 3>& v);

/** 追加一条 portal（固定字段序；spawn 只在有字段时写，内部同序）。 */
std::expected<void, Error> appendPortal(std::string& out, const Portal& portal) {
	out += "        { id = ";
	out += std::to_string(portal.id);
	out += ", cell = { x = ";
	out += std::to_string(portal.cellX);
	out += ", z = ";
	out += std::to_string(portal.cellZ);
	out += " }, level = ";
	out += std::to_string(portal.level);
	out += ", trigger = ";
	appendLuaString(out, portal.trigger);
	out += ", radius_m = ";
	auto radius = formatCanonicalDouble(portal.radiusM, "portals.radius_m");
	if (!radius)
		return std::unexpected(std::move(radius).error());
	out += *radius;
	out += ", target_scene = ";
	appendLuaString(out, portal.targetScene);
	if (portal.spawn.position || portal.spawn.target || portal.spawn.cameraMode) {
		out += ", spawn = {";
		bool first = true;
		const auto sep = [&out, &first]() {
			out += first ? " " : ", ";
			first = false;
		};
		if (portal.spawn.position) {
			sep();
			if (auto e = appendVec3(out, wire_keys::Position, "portals.spawn.position",
					*portal.spawn.position); !e)
				return std::unexpected(std::move(e).error());
		}
		if (portal.spawn.target) {
			sep();
			if (auto e = appendVec3(out, wire_keys::Target, "portals.spawn.target",
					*portal.spawn.target); !e)
				return std::unexpected(std::move(e).error());
		}
		if (portal.spawn.cameraMode) {
			sep();
			out += "camera_mode = ";
			appendLuaString(out, *portal.spawn.cameraMode);
		}
		out += " }";
	}
	out += " },\n";
	return {};
}

/** 追加一条 `    key = "<escaped>",\n`。 */
void appendStringLine(std::string& out, std::string_view key, std::string_view value) {
	out += "    ";
	out += key;
	out += " = ";
	appendLuaString(out, value);
	out += ",\n";
}

/** 追加 `key = true/false`（调用方拼标点）。 */
void appendBool(std::string& out, std::string_view key, bool value) {
	out += key;
	out += value ? " = true" : " = false";
}

/** 追加单行 vec3：`{ x = <d>, y = <d>, z = <d> }`（最短往返 double）。 */
std::expected<void, Error> appendVec3(std::string& out, std::string_view key,
	std::string_view field, const std::array<double, 3>& v) {
	out += std::string{key};
	out += " = { x = ";
	auto x = formatCanonicalDouble(v[0], std::string{field} + ".x");
	if (!x) return std::unexpected(std::move(x).error());
	out += *x;
	out += ", y = ";
	auto y = formatCanonicalDouble(v[1], std::string{field} + ".y");
	if (!y) return std::unexpected(std::move(y).error());
	out += *y;
	out += ", z = ";
	auto z = formatCanonicalDouble(v[2], std::string{field} + ".z");
	if (!z) return std::unexpected(std::move(z).error());
	out += *z;
	out += " }";
	return {};
}

/** style 里的缩进 double 行（组内 12 空格 / 顶层 8 空格），沿用 canonical double。 */
std::expected<void, Error> appendStyleDoubleLine(std::string& out, int indent,
	std::string_view key, std::string_view field, double value) {
	auto text = formatCanonicalDouble(value, field);
	if (!text)
		return std::unexpected(std::move(text).error());
	out += std::string(static_cast<size_t>(indent), ' ') + std::string{key} + " = " + *text
		+ ",\n";
	return {};
}

/** style.environment 子块（存在任一字段才写）。 */
std::expected<void, Error> appendStyleEnvironment(std::string& out, const CellMapStyle& style) {
	out += "        environment = {\n";
	if (style.environmentHdr) {
		out += "            hdr = ";
		appendLuaString(out, *style.environmentHdr);
		out += ",\n";
	}
	if (style.environmentHdrSize)
		out += "            hdr_size = " + std::to_string(*style.environmentHdrSize) + ",\n";
	if (style.environmentIntensity)
		if (auto e = appendStyleDoubleLine(out, 12, "intensity",
				"style.environment.intensity", *style.environmentIntensity); !e)
			return std::unexpected(std::move(e).error());
	out += "        },\n";
	return {};
}

/** style.light 子块（向量走 appendVec3；存在任一字段才写）。 */
std::expected<void, Error> appendStyleLight(std::string& out, const CellMapStyle& style) {
	out += "        light = {\n";
	if (style.lightDirection) {
		out += "            ";
		if (auto e = appendVec3(out, "direction", "style.light.direction",
				*style.lightDirection); !e)
			return std::unexpected(std::move(e).error());
		out += ",\n";
	}
	if (style.lightColor) {
		out += "            ";
		if (auto e = appendVec3(out, "color", "style.light.color", *style.lightColor); !e)
			return std::unexpected(std::move(e).error());
		out += ",\n";
	}
	if (style.lightIntensity)
		if (auto e = appendStyleDoubleLine(out, 12, "intensity", "style.light.intensity",
				*style.lightIntensity); !e)
			return std::unexpected(std::move(e).error());
	if (style.lightAmbient) {
		out += "            ";
		if (auto e = appendVec3(out, "ambient", "style.light.ambient", *style.lightAmbient); !e)
			return std::unexpected(std::move(e).error());
		out += ",\n";
	}
	out += "        },\n";
	return {};
}

/** exposure / style.ao 子块。 */
std::expected<void, Error> appendStyleScalars(std::string& out, const CellMapStyle& style) {
	if (style.exposure)
		if (auto e = appendStyleDoubleLine(out, 8, "exposure", "style.exposure",
				*style.exposure); !e)
			return std::unexpected(std::move(e).error());
	if (style.aoStrength) {
		out += "        ao = {\n";
		if (auto e = appendStyleDoubleLine(out, 12, "strength", "style.ao.strength",
				*style.aoStrength); !e)
			return std::unexpected(std::move(e).error());
		out += "        },\n";
	}
	return {};
}

/** style.cutaway 子块（enabled / auto / hidden_groups）。 */
void appendStyleCutaway(std::string& out, const CellMapStyle& style) {
	out += "        cutaway = {\n";
	if (style.cutawayEnabled) {
		out += "            ";
		appendBool(out, "enabled", *style.cutawayEnabled);
		out += ",\n";
	}
	if (style.cutawayAuto) {
		out += "            ";
		appendBool(out, "auto", *style.cutawayAuto);
		out += ",\n";
	}
	if (style.cutawayHiddenGroups) {
		out += "            hidden_groups = {";
		const auto& groups = *style.cutawayHiddenGroups;
		for (size_t i = 0; i < groups.size(); ++i) {
			if (i > 0)
				out += ", ";
			else if (!groups.empty())
				out += " ";
			appendLuaString(out, groups[i]);
		}
		out += groups.empty() ? "},\n" : " },\n";
	}
	out += "        },\n";
}

/** style.camera.follow 子块（固定序 enabled,height,distance,yaw,pitch,rotate）。 */
std::expected<void, Error> appendStyleFollow(std::string& out,
	const CellMapFollowCamera& follow) {
	out += "            follow = {\n";
	const auto doubleLine = [&out](std::string_view key, std::string_view field,
		std::optional<double> value) -> std::optional<Error> {
		if (!value)
			return std::nullopt;
		auto written = appendStyleDoubleLine(out, 16, key, field, *value);
		if (!written)
			return std::move(written).error();
		return std::nullopt;
	};
	if (follow.enabled) {
		out += "                ";
		appendBool(out, wire_keys::Enabled, *follow.enabled);
		out += ",\n";
	}
	if (auto e = doubleLine(wire_keys::Height, "style.camera.follow.height", follow.height); e)
		return std::unexpected(std::move(*e));
	if (auto e = doubleLine(wire_keys::Distance, "style.camera.follow.distance",
			follow.distance); e)
		return std::unexpected(std::move(*e));
	if (auto e = doubleLine(wire_keys::Yaw, "style.camera.follow.yaw", follow.yaw); e)
		return std::unexpected(std::move(*e));
	if (auto e = doubleLine(wire_keys::Pitch, "style.camera.follow.pitch", follow.pitch); e)
		return std::unexpected(std::move(*e));
	if (follow.rotate) {
		out += "                ";
		appendBool(out, wire_keys::Rotate, *follow.rotate);
		out += ",\n";
	}
	out += "            },\n";
	return {};
}

/** style.camera 子块（mode 在前、follow 在后；只写在场字段）。 */
std::expected<void, Error> appendStyleCamera(std::string& out,
	const CellMapCameraOverride& camera) {
	out += "        camera = {\n";
	if (camera.mode) {
		out += "            mode = ";
		appendLuaString(out, *camera.mode);
		out += ",\n";
	}
	if (camera.follow)
		if (auto e = appendStyleFollow(out, *camera.follow); !e)
			return std::unexpected(std::move(e).error());
	out += "        },\n";
	return {};
}

/** 追加完整 `style = { ... },` 段；只写实际在场的字段（canonical 键序）。 */
std::expected<void, Error> appendStyle(std::string& out, const CellMapStyle& style) {
	out += "    style = {\n";
	if (style.environmentHdr || style.environmentHdrSize || style.environmentIntensity)
		if (auto e = appendStyleEnvironment(out, style); !e)
			return std::unexpected(std::move(e).error());
	if (style.lightDirection || style.lightColor || style.lightIntensity || style.lightAmbient)
		if (auto e = appendStyleLight(out, style); !e)
			return std::unexpected(std::move(e).error());
	if (auto e = appendStyleScalars(out, style); !e)
		return std::unexpected(std::move(e).error());
	if (style.cutawayEnabled || style.cutawayAuto || style.cutawayHiddenGroups)
		appendStyleCutaway(out, style);
	if (style.camera)
		if (auto e = appendStyleCamera(out, *style.camera); !e)
			return std::unexpected(std::move(e).error());
	out += "    },\n";
	return {};
}

/** 追加一条 `    key = <uint>,\n`。 */
void appendUintLine(std::string& out, std::string_view key, uint64_t value) {
	out += "    ";
	out += key;
	out += " = ";
	out += std::to_string(value);
	out += ",\n";
}

/** version / style / provenance / 表头 / 三列 RLE 的规范写出（toLuaSource 的前半）。 */
std::expected<void, Error> appendMetadata(std::string& out, const CellMap& map) {
	appendUintLine(out, wire_keys::Version, kCellMapVersion);
	if (map.style)
		if (auto e = appendStyle(out, *map.style); !e)
			return std::unexpected(std::move(e).error());
	if (map.terrainMesh)
		appendStringLine(out, wire_keys::TerrainMesh, *map.terrainMesh);
	if (map.terrainMeshHash)
		appendStringLine(out, wire_keys::TerrainMeshHash, *map.terrainMeshHash);
	if (auto e = appendDoubleLine(out, wire_keys::UnitMeters, "unit_meters",
		map.unitMeters); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = appendDoubleLine(out, wire_keys::LevelHeight, "level_height",
		map.levelHeight); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = appendDoubleLine(out, wire_keys::OriginX, "origin_x",
		map.originX); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = appendDoubleLine(out, wire_keys::OriginZ, "origin_z",
		map.originZ); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = appendDoubleLine(out, wire_keys::BaseY, "base_y",
		map.baseY); !e)
		return std::unexpected(std::move(e).error());
	appendUintLine(out, wire_keys::Width, map.width);
	appendUintLine(out, wire_keys::Height, map.height);
	appendRuns(out, wire_keys::LevelRuns, map.level);
	appendRuns(out, wire_keys::FlagsRuns, map.flags);
	appendRuns(out, wire_keys::TerrainRuns, map.terrain);
	return {};
}

}  // namespace

/** CellMap → 规范化 Lua 源码文本（非法地图/非有限值/非法枚举拒写）。 */
std::expected<std::string, Error> toLuaSource(const CellMap& map) {
	if (auto validated = validateCellMap(map); !validated)
		return std::unexpected(writeError(fmt::format(
			"拒绝写出非法地图：{}", validated.error())));
	std::string out;
	out += "-- 网格编辑器 CellMap（mesh_cell_map_io::toLuaSource 生成；字段白名单见 parseCellMap）\n";
	out += "return {\n";
	if (auto e = appendMetadata(out, map); !e)
		return std::unexpected(std::move(e).error());
	out += "    ";
	out += wire_keys::Placements;
	out += " = {\n";
	std::vector<Placement> placements = map.placements;
	std::ranges::sort(placements, [](const Placement& a, const Placement& b) {
		return a.id < b.id;
	});
	for (const Placement& placement : placements) {
		if (auto e = appendPlacement(out, placement); !e)
			return std::unexpected(std::move(e).error());
	}
	out += "    },\n";
	out += "    ";
	out += wire_keys::Links;
	out += " = {\n";
	std::vector<CellLink> links = map.links;
	std::ranges::sort(links, [](const CellLink& a, const CellLink& b) {
		return linkKey(a) < linkKey(b);
	});
	for (const CellLink& link : links) {
		if (auto e = appendLink(out, link); !e)
			return std::unexpected(std::move(e).error());
	}
	out += "    },\n";
	out += "    ";
	out += wire_keys::Portals;
	out += " = {\n";
	std::vector<Portal> portals = map.portals;
	std::ranges::sort(portals, [](const Portal& a, const Portal& b) { return a.id < b.id; });
	for (const Portal& portal : portals) {
		if (auto e = appendPortal(out, portal); !e)
			return std::unexpected(std::move(e).error());
	}
	out += "    },\n}\n";
	return out;
}

}  // namespace RGL
