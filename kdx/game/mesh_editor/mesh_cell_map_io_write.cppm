module;
/**
 * mesh_cell_map_io 的规范化写出分区（`module mesh_cell_map_io:write;`）：
 * CellMap → `lua.data` 纯数据值树 → 规范化 Lua 源码文本。
 *
 * 写出前先跑 `validateCellMap`：非法地图（含 NaN/Inf、坏派生列、非法 link 枚举）拒绝写出，
 * 不产出半份坏 doc。值树由 `mesh_cell_map` 的字段构造，数字最短往返、浮点 `.0`、字符串转义、
 * 缩进/键序全部由 `lua.data::emit_data_source` 统一负责（不再在这里手写转义/数字格式化或
 * 拼接 Lua 表文本）。键名全部走主接口的 `wire_keys`，与解析侧同一份。
 * 判据 = tests/test_mesh_cell_map_io.cppm（规范字节、double 向量、拒绝分支）。
 */
module mesh_cell_map_io:write;
import kdxfmt;

import mesh_cell_map_io;
import kdxstd;
import vkerror;
import lua.data;
import lua.header;
import mesh_cell_map;

namespace Knodax {
namespace {

using DataTable = lua::data::Table;
using DataValue = lua::data::Value;

/** 统一的 Error 构造（与解析分区同前缀，日志里统一按 cell_map 归因）。 */
Error writeError(std::string_view message) {
	return Error{ErrorCode::ConfigLoadFailed, fmt::format("cell_map: {}", message)};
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

/** `{ x, y, z }` 命名字段表（style 与 portal spawn 的 vec3 形态）。 */
DataValue namedVec3(const std::array<double, 3>& v) {
	DataTable table;
	table.set(wire_keys::VecX, DataValue::number(v[0]));
	table.set(wire_keys::VecY, DataValue::number(v[1]));
	table.set(wire_keys::VecZ, DataValue::number(v[2]));
	return DataValue::table(std::move(table));
}

/** 字符串数组（cutaway.hidden_groups 等）。 */
DataValue stringArray(const std::vector<std::string>& items) {
	DataTable table;
	for (const std::string& item : items)
		table.append(DataValue::string(item));
	return DataValue::table(std::move(table));
}

/** RLE 列 → `{ {值, 长度}, ... }`（相邻同值合并；全零地图 = 一个 run）。 */
DataValue runsValue(const std::vector<uint8_t>& column) {
	DataTable runs;
	for (size_t i = 0; i < column.size();) {
		const uint8_t value = column[i];
		size_t end = i + 1;
		while (end < column.size() && column[end] == value)
			++end;
		DataTable run;
		run.append(DataValue::integer(static_cast<int64_t>(value)));
		run.append(DataValue::integer(static_cast<int64_t>(end - i)));
		runs.append(DataValue::table(std::move(run)));
		i = end;
	}
	return DataValue::table(std::move(runs));
}

/** style.environment 子块（存在任一字段才写）。 */
std::optional<DataValue> environmentValue(const CellMapStyle& style) {
	DataTable env;
	if (style.environmentHdr)
		env.set(wire_keys::Hdr, DataValue::string(*style.environmentHdr));
	if (style.environmentHdrSize)
		env.set(wire_keys::HdrSize,
			DataValue::integer(static_cast<int64_t>(*style.environmentHdrSize)));
	if (style.environmentIntensity)
		env.set(wire_keys::Intensity, DataValue::number(*style.environmentIntensity));
	if (env.entries().empty())
		return std::nullopt;
	return DataValue::table(std::move(env));
}

/** style.light 子块。 */
std::optional<DataValue> lightValue(const CellMapStyle& style) {
	DataTable light;
	if (style.lightDirection)
		light.set(wire_keys::Direction, namedVec3(*style.lightDirection));
	if (style.lightColor)
		light.set(wire_keys::Color, namedVec3(*style.lightColor));
	if (style.lightIntensity)
		light.set(wire_keys::Intensity, DataValue::number(*style.lightIntensity));
	if (style.lightAmbient)
		light.set(wire_keys::Ambient, namedVec3(*style.lightAmbient));
	if (light.entries().empty())
		return std::nullopt;
	return DataValue::table(std::move(light));
}

/** style.ao 子块。 */
std::optional<DataValue> aoValue(const CellMapStyle& style) {
	if (!style.aoStrength)
		return std::nullopt;
	DataTable ao;
	ao.set(wire_keys::Strength, DataValue::number(*style.aoStrength));
	return DataValue::table(std::move(ao));
}

/** style.cutaway 子块。 */
std::optional<DataValue> cutawayValue(const CellMapStyle& style) {
	DataTable cutaway;
	if (style.cutawayEnabled)
		cutaway.set(wire_keys::Enabled, DataValue::boolean(*style.cutawayEnabled));
	if (style.cutawayAuto)
		cutaway.set(wire_keys::Auto, DataValue::boolean(*style.cutawayAuto));
	if (style.cutawayHiddenGroups)
		cutaway.set(wire_keys::HiddenGroups, stringArray(*style.cutawayHiddenGroups));
	if (cutaway.entries().empty())
		return std::nullopt;
	return DataValue::table(std::move(cutaway));
}

/** style.camera.follow 子块（固定序 enabled,height,distance,yaw,pitch,rotate）。 */
DataValue followValue(const CellMapFollowCamera& follow) {
	DataTable table;
	if (follow.enabled)
		table.set(wire_keys::Enabled, DataValue::boolean(*follow.enabled));
	if (follow.height)
		table.set(wire_keys::Height, DataValue::number(*follow.height));
	if (follow.distance)
		table.set(wire_keys::Distance, DataValue::number(*follow.distance));
	if (follow.yaw)
		table.set(wire_keys::Yaw, DataValue::number(*follow.yaw));
	if (follow.pitch)
		table.set(wire_keys::Pitch, DataValue::number(*follow.pitch));
	if (follow.rotate)
		table.set(wire_keys::Rotate, DataValue::boolean(*follow.rotate));
	return DataValue::table(std::move(table));
}

/** style.camera 子块（mode 在前、follow 在后）。 */
std::optional<DataValue> cameraValue(const CellMapCameraOverride& camera) {
	DataTable table;
	if (camera.mode)
		table.set(wire_keys::Mode, DataValue::string(*camera.mode));
	if (camera.follow)
		table.set(wire_keys::Follow, followValue(*camera.follow));
	if (table.entries().empty())
		return std::nullopt;
	return DataValue::table(std::move(table));
}

/** style 整段（只写在场字段，canonical 键序）。 */
std::optional<DataValue> styleValue(const CellMapStyle& style) {
	DataTable table;
	if (auto env = environmentValue(style))
		table.set(wire_keys::Environment, std::move(*env));
	if (auto light = lightValue(style))
		table.set(wire_keys::Light, std::move(*light));
	if (style.exposure)
		table.set(wire_keys::Exposure, DataValue::number(*style.exposure));
	if (auto ao = aoValue(style))
		table.set(wire_keys::Ao, std::move(*ao));
	if (auto cutaway = cutawayValue(style))
		table.set(wire_keys::Cutaway, std::move(*cutaway));
	if (style.camera)
		if (auto camera = cameraValue(*style.camera))
			table.set(wire_keys::Camera, std::move(*camera));
	if (table.entries().empty())
		return std::nullopt;
	return DataValue::table(std::move(table));
}

/** 一条 placement（固定字段序；可选 script 只在存在时写）。 */
DataValue placementValue(const Placement& placement) {
	DataTable table;
	table.set(wire_keys::Id, DataValue::integer(static_cast<int64_t>(placement.id)));
	table.set(wire_keys::Asset, DataValue::integer(static_cast<int64_t>(placement.asset)));
	table.set(wire_keys::X, DataValue::integer(static_cast<int64_t>(placement.cellX)));
	table.set(wire_keys::Z, DataValue::integer(static_cast<int64_t>(placement.cellZ)));
	table.set(wire_keys::W, DataValue::integer(static_cast<int64_t>(placement.width)));
	table.set(wire_keys::D, DataValue::integer(static_cast<int64_t>(placement.depth)));
	table.set(wire_keys::Level, DataValue::integer(static_cast<int64_t>(placement.level)));
	table.set(wire_keys::Yaw, DataValue::integer(static_cast<int64_t>(placement.yaw)));
	table.set(wire_keys::Scale, DataValue::number(placement.scale));
	if (placement.script)
		table.set(wire_keys::Script, DataValue::string(*placement.script));
	return DataValue::table(std::move(table));
}

/** 一条 link（kind 闭集合；未知枚举拒绝写出）。 */
std::expected<DataValue, Error> linkValue(const CellLink& link) {
	auto kind = kindName(link.kind);
	if (!kind)
		return std::unexpected(writeError(fmt::format(
			"link kind 枚举值 {} 非法，拒绝写出", static_cast<int>(link.kind))));
	DataTable table;
	table.set(wire_keys::From, DataValue::integer(static_cast<int64_t>(link.fromCell)));
	table.set(wire_keys::FromLevel,
		DataValue::integer(static_cast<int64_t>(link.fromLevel)));
	table.set(wire_keys::To, DataValue::integer(static_cast<int64_t>(link.toCell)));
	table.set(wire_keys::ToLevel, DataValue::integer(static_cast<int64_t>(link.toLevel)));
	table.set(wire_keys::Kind, DataValue::string(*kind));
	return DataValue::table(std::move(table));
}

/** portal 的 spawn 子表（只在有字段时写，内部同序）。 */
std::optional<DataValue> spawnValue(const PortalSpawn& spawn) {
	DataTable table;
	if (spawn.position)
		table.set(wire_keys::Position, namedVec3(*spawn.position));
	if (spawn.target)
		table.set(wire_keys::Target, namedVec3(*spawn.target));
	if (spawn.cameraMode)
		table.set(wire_keys::CameraMode, DataValue::string(*spawn.cameraMode));
	if (table.entries().empty())
		return std::nullopt;
	return DataValue::table(std::move(table));
}

/** 一条 portal（固定字段序；spawn 只在有字段时写）。 */
DataValue portalValue(const Portal& portal) {
	DataTable cell;
	cell.set(wire_keys::X, DataValue::integer(static_cast<int64_t>(portal.cellX)));
	cell.set(wire_keys::Z, DataValue::integer(static_cast<int64_t>(portal.cellZ)));
	DataTable table;
	table.set(wire_keys::Id, DataValue::integer(static_cast<int64_t>(portal.id)));
	table.set(wire_keys::Cell, DataValue::table(std::move(cell)));
	table.set(wire_keys::Level, DataValue::integer(static_cast<int64_t>(portal.level)));
	table.set(wire_keys::Trigger, DataValue::string(portal.trigger));
	table.set(wire_keys::RadiusM, DataValue::number(portal.radiusM));
	table.set(wire_keys::TargetScene, DataValue::string(portal.targetScene));
	if (auto spawn = spawnValue(portal.spawn))
		table.set(wire_keys::Spawn, std::move(*spawn));
	return DataValue::table(std::move(table));
}

/** version / style / provenance / 表头 / 三列 RLE 的规范写出。 */
void appendMetadata(DataTable& root, const CellMap& map) {
	root.set(wire_keys::Version, DataValue::integer(static_cast<int64_t>(kCellMapVersion)));
	if (map.style)
		if (auto style = styleValue(*map.style))
			root.set(wire_keys::Style, std::move(*style));
	if (map.terrainMesh)
		root.set(wire_keys::TerrainMesh, DataValue::string(*map.terrainMesh));
	if (map.terrainMeshHash)
		root.set(wire_keys::TerrainMeshHash, DataValue::string(*map.terrainMeshHash));
	root.set(wire_keys::UnitMeters, DataValue::number(map.unitMeters));
	root.set(wire_keys::LevelHeight, DataValue::number(map.levelHeight));
	root.set(wire_keys::OriginX, DataValue::number(map.originX));
	root.set(wire_keys::OriginZ, DataValue::number(map.originZ));
	root.set(wire_keys::BaseY, DataValue::number(map.baseY));
	root.set(wire_keys::Width, DataValue::integer(static_cast<int64_t>(map.width)));
	root.set(wire_keys::Height, DataValue::integer(static_cast<int64_t>(map.height)));
	root.set(wire_keys::LevelRuns, runsValue(map.level));
	root.set(wire_keys::FlagsRuns, runsValue(map.flags));
	root.set(wire_keys::TerrainRuns, runsValue(map.terrain));
}

/** 生成 placements/links/portals 三段值树（排序规则与 canonical 契约一致）。 */
std::expected<DataTable, Error> appendEntitySections(DataTable root,
	const CellMap& map) {
	DataTable placements;
	std::vector<Placement> sortedPlacements = map.placements;
	std::ranges::sort(sortedPlacements,
		[](const Placement& a, const Placement& b) { return a.id < b.id; });
	for (const Placement& placement : sortedPlacements)
		placements.append(placementValue(placement));
	root.set(wire_keys::Placements, DataValue::table(std::move(placements)));

	DataTable links;
	std::vector<CellLink> sortedLinks = map.links;
	std::ranges::sort(sortedLinks, canonicalLinkLess);
	for (const CellLink& link : sortedLinks) {
		auto value = linkValue(link);
		if (!value)
			return std::unexpected(std::move(value).error());
		links.append(std::move(*value));
	}
	root.set(wire_keys::Links, DataValue::table(std::move(links)));

	DataTable portals;
	std::vector<Portal> sortedPortals = map.portals;
	std::ranges::sort(sortedPortals,
		[](const Portal& a, const Portal& b) { return a.id < b.id; });
	for (const Portal& portal : sortedPortals)
		portals.append(portalValue(portal));
	root.set(wire_keys::Portals, DataValue::table(std::move(portals)));
	return root;
}

}  // namespace

/** CellMap → 规范化 Lua 源码文本（非法地图/非有限值/非法枚举拒写）。 */
std::expected<std::string, Error> toLuaSource(const CellMap& map) {
	if (auto validated = validateCellMap(map); !validated)
		return std::unexpected(writeError(fmt::format(
			"拒绝写出非法地图：{}", validated.error())));
	DataTable root;
	appendMetadata(root, map);
	auto withSections = appendEntitySections(std::move(root), map);
	if (!withSections)
		return std::unexpected(std::move(withSections).error());
	lua::header::Header header;
	header.roles = {"doc", "level"};
	lua::data::EmitOptions options;
	options.header = header;
	auto emitted = lua::data::emit_data_source(DataValue::table(std::move(*withSections)),
		options);
	if (!emitted)
		return std::unexpected(writeError(fmt::format("写出失败：{}", emitted.error().message)));
	return *emitted;
}

}  // namespace Knodax
