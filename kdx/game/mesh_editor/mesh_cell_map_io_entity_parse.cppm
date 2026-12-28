module;
#include <fmt/format.h>
/**
 * mesh_cell_map_io:entity_parse —— 实体表（placements/portals）与共享字段适配器的读取分区。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * `:parse` 答"整份 doc 的骨架"（版本、表头、三列 RLE、links、provenance、上限、源码入口）；
 * 本分区答"表项怎么读成值"：LuaTable 的字段适配器（`cellMapError` / 白名单 lint /
 * `requiredUint` / `requiredDouble`）+ placements（含 v2 旧字段兼容、script）+ portals
 * （cell/spawn/vec3）。两者共用同一份适配器，所以 :parse 也 `import :entity_parse;`
 * 取它们，而不是各写一套（同 :style_parse 的共享方式）。
 *
 * ## 失效形态
 * 字段适配器分叉 ⇒ 同一份 doc 在链接/摆放/portal 三处得到不同默认值或不同错误串；
 * v2 旧字段不区分版本 ⇒ 新 doc 的 `interior` 被静默吞掉；portal 不排序/不去重 ⇒ canonical
 * 往返不恒等；spawn 空表与缺段两种等价写法 ⇒ 同一语义两份字节。
 *
 * 判据 = tests/test_mesh_cell_map_io.cppm。
 */
module mesh_cell_map_io:entity_parse;

import mesh_cell_map_io;
import kdxstd;
import vkerror;
import lua_config;
import mesh_cell_map;

namespace Knodax {


/** 统一的 Error 构造：cell_map 前缀与旧 4×4 文档分开，日志里一眼可辨。 */
Error cellMapError(std::string_view message) {
	return Error{ErrorCode::ConfigLoadFailed, fmt::format("cell_map: {}", message)};
}

/** 白名单 lint（未知/非字符串键直接拒，错误串点名表名与键）；带前缀的那一份是唯一实现。 */
std::optional<Error> lintKeysWithPrefix(const LuaTable& table,
	std::span<const std::string_view> keys, std::string_view where, std::string_view prefix) {
	for (auto&& kv : table.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || std::ranges::find(keys, std::string_view{*key}) == std::end(keys))
			return Error{ErrorCode::ConfigLoadFailed, fmt::format("{}: {} 未知键 '{}'", prefix,
				where, key ? std::string_view{*key} : std::string_view{"<非字符串键>"})};
	}
	return std::nullopt;
}

/** 白名单 lint（cell_map 自己的错误前缀）。 */
std::optional<Error> lintKeys(const LuaTable& table,
	std::span<const std::string_view> keys, std::string_view where) {
	return lintKeysWithPrefix(table, keys, where, "cell_map");
}

/** 必填无符号整数字段（缺失/非整数/负数 = Error，不静默补 0）。 */
std::expected<uint32_t, Error> requiredUint(const LuaTable& table, std::string_view key) {
	const std::optional<uint32_t> value = table[key].asUint32();
	if (!value)
		return std::unexpected(cellMapError(
			fmt::format("字段 '{}' 缺失或不是非负整数", key)));
	return *value;
}

/** 必填有限 double 字段（缺失/非数/非有限 = Error）。 */
std::expected<double, Error> requiredDouble(const LuaTable& table, std::string_view key) {
	const std::optional<double> value = table[key].asDouble();
	if (!value || !std::isfinite(*value))
		return std::unexpected(cellMapError(
			fmt::format("字段 '{}' 缺失或不是有限数", key)));
	return *value;
}

namespace {

/** 读带窄化上界的整数字段（w/d/level/yaw），越界点名字段与下标。 */
std::expected<uint32_t, Error> requiredBounded(const LuaTable& item, std::string_view key,
	size_t index, uint32_t max) {
	auto value = requiredUint(item, key);
	if (!value)
		return std::unexpected(cellMapError(fmt::format(
			"placements[{}].{} 缺失或不是非负整数", index, key)));
	if (*value > max)
		return std::unexpected(cellMapError(fmt::format(
			"placements[{}].{} 越界（<= {}）", index, key, max)));
	return *value;
}

/** 摆放标识/坐标字段（四个 uint32）。 */
std::expected<void, Error> readPlacementIdent(const LuaTable& item, size_t index,
	Placement& p) {
	const auto need = [&](std::string_view key) -> std::expected<uint32_t, Error> {
		auto value = requiredUint(item, key);
		if (!value)
			return std::unexpected(cellMapError(fmt::format(
				"placements[{}].{} 缺失或不是非负整数", index, key)));
		return value;
	};
	auto id = need(wire_keys::Id);
	if (!id) return std::unexpected(std::move(id).error());
	p.id = *id;
	auto asset = need(wire_keys::Asset);
	if (!asset) return std::unexpected(std::move(asset).error());
	p.asset = *asset;
	auto cellX = need(wire_keys::X);
	if (!cellX) return std::unexpected(std::move(cellX).error());
	p.cellX = *cellX;
	auto cellZ = need(wire_keys::Z);
	if (!cellZ) return std::unexpected(std::move(cellZ).error());
	p.cellZ = *cellZ;
	return {};
}

/** 足迹/朝向/缩放：窄化字段查上界，scale 必须正且有限。 */
std::expected<void, Error> readPlacementShape(const LuaTable& item, size_t index,
	Placement& p) {
	auto w = requiredBounded(item, wire_keys::W, index, 65535);
	if (!w) return std::unexpected(std::move(w).error());
	p.width = static_cast<uint16_t>(*w);
	auto d = requiredBounded(item, wire_keys::D, index, 65535);
	if (!d) return std::unexpected(std::move(d).error());
	p.depth = static_cast<uint16_t>(*d);
	auto level = requiredBounded(item, wire_keys::Level, index, 255);
	if (!level) return std::unexpected(std::move(level).error());
	p.level = static_cast<uint8_t>(*level);
	auto yaw = requiredBounded(item, wire_keys::Yaw, index, 65535);
	if (!yaw) return std::unexpected(std::move(yaw).error());
	p.yaw = static_cast<uint16_t>(*yaw);
	auto scale = requiredDouble(item, wire_keys::Scale);
	if (!scale || *scale <= 0.0)
		return std::unexpected(cellMapError(fmt::format(
			"placements[{}].scale 必须 > 0 且有限", index)));
	p.scale = *scale;
	return {};
}

/** 可选 script：存在即必须过 checkPlacementScriptPath（错误串带 placement 下标）。 */
std::expected<void, Error> readPlacementScript(const LuaTable& item, size_t index,
	Placement& p) {
	const LuaValue value = item[wire_keys::Script];
	if (!value.valid())
		return {};
	const std::optional<std::string> text = value.asString();
	if (!text)
		return std::unexpected(cellMapError(fmt::format(
			"placements[{}].script 必须是字符串", index)));
	if (auto e = checkPlacementScriptPath(*text); e)
		return std::unexpected(cellMapError(fmt::format(
			"placements[{}].script 非法：{}", index, *e)));
	p.script = *text;
	return {};
}

/**
 * v2 旧 placement 字段：`interior` 在场必须为 0（缺省按 0），`door` 一律拒并指向 portals。
 * 旧 qa doc 是 interior = 0 且无 door，继续可读；保存后规范化为 v3。
 */
std::optional<Error> checkLegacyPlacementFields(const LuaTable& item, size_t index) {
	const LuaValue interior = item[wire_keys::LegacyInterior];
	if (interior.valid()) {
		const auto value = interior.asUint32();
		if (!value || *value != 0)
			return cellMapError(fmt::format(
				"placements[{}].interior={} 已退役：内部地图改由 portals 表达（v2 只接受 interior = 0）",
				index, value ? std::to_string(*value) : std::string{"<非整数>"}));
	}
	if (item[wire_keys::LegacyDoor].valid())
		return cellMapError(fmt::format(
			"placements[{}].door 已退役：门/入口改由 portals 表达（v2 不接受 door）", index));
	return std::nullopt;
}

/** v3 里出现两个旧字段 = 明确报错（比泛化的"未知键"更能指出迁移方向）。 */
std::optional<Error> rejectRetiredPlacementFields(const LuaTable& item, size_t index) {
	for (const std::string_view key : {wire_keys::LegacyInterior, wire_keys::LegacyDoor}) {
		if (item[key].valid())
			return cellMapError(fmt::format(
				"placements[{}].{} 是 v2 旧字段，v3 已退役（改用 portals）", index, key));
	}
	return std::nullopt;
}

/** 读一条 placement（嵌套白名单、必填字段、script；v2 兼容旧字段），错误串点名下标。 */
std::expected<Placement, Error> readOnePlacement(const LuaTable& item, size_t index,
	uint32_t version) {
	if (version < 3) {
		if (auto e = checkLegacyPlacementFields(item, index); e)
			return std::unexpected(std::move(*e));
	} else {
		if (auto e = rejectRetiredPlacementFields(item, index); e)
			return std::unexpected(std::move(*e));
	}
	const auto keys = version < 3
		? std::span<const std::string_view>{kPlacementV2Keys}
		: std::span<const std::string_view>{kPlacementKeys};
	if (auto e = lintKeys(item, keys, fmt::format("placements[{}]", index)); e)
		return std::unexpected(std::move(*e));
	Placement p;
	if (auto e = readPlacementIdent(item, index, p); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = readPlacementShape(item, index, p); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = readPlacementScript(item, index, p); !e)
		return std::unexpected(std::move(e).error());
	return p;
}


/** vec3 表 {x,y,z}（三枚全必填、有限）→ array；未知键拒绝。style 与 portal spawn 共用。 */
std::expected<std::array<double, 3>, Error> readWireVec3(const LuaTable& table,
	std::string_view where) {
	if (auto e = lintKeys(table, kStyleVec3Keys, where); e)
		return std::unexpected(std::move(*e));
	std::array<double, 3> out{};
	const std::array<std::string_view, 3> names{wire_keys::VecX, wire_keys::VecY, wire_keys::VecZ};
	for (size_t i = 0; i < names.size(); ++i) {
		const auto value = table[names[i]].asDouble();
		if (!value || !std::isfinite(*value))
			return std::unexpected(cellMapError(fmt::format(
				"{}.{} 缺失或不是有限数", where, names[i])));
		out[i] = *value;
	}
	return out;
}

/** portal 的 `cell = { x, z }` 子表（两者必填）。 */
std::expected<void, Error> readPortalCell(const LuaTable& item, size_t index,
	Portal& portal) {
	const LuaTable cell = item.getTable(wire_keys::Cell);
	if (!cell.valid())
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].cell 缺失或不是表", index)));
	if (auto e = lintKeys(cell, kPortalCellKeys, fmt::format("portals[{}].cell", index)); e)
		return std::unexpected(std::move(*e));
	auto x = requiredUint(cell, wire_keys::X);
	if (!x)
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].cell.x 缺失或不是非负整数", index)));
	portal.cellX = *x;
	auto z = requiredUint(cell, wire_keys::Z);
	if (!z)
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].cell.z 缺失或不是非负整数", index)));
	portal.cellZ = *z;
	return {};
}

/** portal 的可选 `spawn` 子表（每个字段可选；空表拒绝，避免与缺段两种等价写法）。 */
std::expected<void, Error> readPortalSpawn(const LuaTable& item, size_t index,
	Portal& portal) {
	const LuaValue value = item[wire_keys::Spawn];
	if (!value.valid())
		return {};
	const LuaTable spawn = LuaTable::fromValue(value);
	if (!spawn.valid())
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].spawn 必须是表", index)));
	if (auto e = lintKeys(spawn, kPortalSpawnKeys, fmt::format("portals[{}].spawn", index)); e)
		return std::unexpected(std::move(*e));
	const auto readVec = [&](std::string_view key,
		std::optional<std::array<double, 3>>& out) -> std::optional<Error> {
		const LuaValue v = spawn[key];
		if (!v.valid())
			return std::nullopt;
		const LuaTable vec = LuaTable::fromValue(v);
		if (!vec.valid())
			return cellMapError(fmt::format(
				"portals[{}].spawn.{} 必须是 {{x,y,z}} 表", index, key));
		auto parsed = readWireVec3(vec, fmt::format("portals[{}].spawn.{}", index, key));
		if (!parsed)
			return std::move(parsed).error();
		out = *parsed;
		return std::nullopt;
	};
	if (auto e = readVec(wire_keys::Position, portal.spawn.position); e)
		return std::unexpected(std::move(*e));
	if (auto e = readVec(wire_keys::Target, portal.spawn.target); e)
		return std::unexpected(std::move(*e));
	const LuaValue mode = spawn[wire_keys::CameraMode];
	if (mode.valid()) {
		const auto text = mode.asString();
		if (!text)
			return std::unexpected(cellMapError(fmt::format(
				"portals[{}].spawn.camera_mode 必须是字符串", index)));
		portal.spawn.cameraMode = *text;
	}
	if (!portal.spawn.position && !portal.spawn.target && !portal.spawn.cameraMode)
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].spawn 不能为空表（不覆盖时请删除 spawn）", index)));
	return {};
}

/** 读一条 portal（嵌套白名单、必填字段、spawn），错误串点名下标。 */
std::expected<Portal, Error> readOnePortal(const LuaTable& item, size_t index) {
	if (auto e = lintKeys(item, kPortalKeys, fmt::format("portals[{}]", index)); e)
		return std::unexpected(std::move(*e));
	Portal portal;
	auto id = requiredUint(item, wire_keys::Id);
	if (!id)
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].id 缺失或不是非负整数", index)));
	portal.id = *id;
	if (auto e = readPortalCell(item, index, portal); !e)
		return std::unexpected(std::move(e).error());
	auto level = requiredUint(item, wire_keys::Level);
	if (!level || *level > 255)
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].level 缺失或越界（<= 255）", index)));
	portal.level = static_cast<uint8_t>(*level);
	const auto trigger = item[wire_keys::Trigger].asString();
	if (!trigger)
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].trigger 缺失或不是字符串", index)));
	portal.trigger = *trigger;
	auto radius = requiredDouble(item, wire_keys::RadiusM);
	if (!radius)
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].radius_m 缺失或不是有限数", index)));
	portal.radiusM = *radius;
	const auto targetScene = item[wire_keys::TargetScene].asString();
	if (!targetScene)
		return std::unexpected(cellMapError(fmt::format(
			"portals[{}].target_scene 缺失或不是字符串", index)));
	portal.targetScene = *targetScene;
	if (auto e = readPortalSpawn(item, index, portal); !e)
		return std::unexpected(std::move(e).error());
	return portal;
}

}  // namespace

/** 读 placements 数组（可缺省）：逐条解析 + 按 id 升序 + 重复 id = Error。 */
std::expected<std::vector<Placement>, Error> readPlacements(const LuaTable& root,
	size_t maxPlacements, uint32_t version) {
	const LuaValue value = root[wire_keys::Placements];
	if (!value.valid())
		return std::vector<Placement>{};
	const LuaTable array = LuaTable::fromValue(value);
	if (!array.valid())
		return std::unexpected(cellMapError("字段 'placements' 必须是数组"));
	if (array.size() > maxPlacements)
		return std::unexpected(cellMapError(fmt::format(
			"placements 条数 {} 超过上限 {}", array.size(), maxPlacements)));
	std::vector<Placement> out;
	out.reserve(array.size());
	for (size_t i = 0; i < array.size(); ++i) {
		const LuaTable item = array.getTable(static_cast<int>(i));
		if (!item.valid())
			return std::unexpected(cellMapError(fmt::format("placements[{}] 不是表", i)));
		auto placement = readOnePlacement(item, i, version);
		if (!placement)
			return std::unexpected(std::move(placement).error());
		out.push_back(std::move(*placement));
	}
	std::ranges::sort(out, [](const Placement& a, const Placement& b) { return a.id < b.id; });
	for (size_t i = 1; i < out.size(); ++i) {
		if (out[i - 1].id == out[i].id)
			return std::unexpected(cellMapError(fmt::format(
				"placements 重复 id={}", out[i].id)));
	}
	return out;
}

/** 读 portals 数组（v3 可缺省）：逐条解析 + 按 id 升序 + 重复 id = Error。 */
std::expected<std::vector<Portal>, Error> readPortals(const LuaTable& root,
	size_t maxPortals) {
	const LuaValue value = root[wire_keys::Portals];
	if (!value.valid())
		return std::vector<Portal>{};
	const LuaTable array = LuaTable::fromValue(value);
	if (!array.valid())
		return std::unexpected(cellMapError("字段 'portals' 必须是数组"));
	if (array.size() > maxPortals)
		return std::unexpected(cellMapError(fmt::format(
			"portals 条数 {} 超过上限 {}", array.size(), maxPortals)));
	std::vector<Portal> out;
	out.reserve(array.size());
	for (size_t i = 0; i < array.size(); ++i) {
		const LuaTable item = array.getTable(static_cast<int>(i));
		if (!item.valid())
			return std::unexpected(cellMapError(fmt::format("portals[{}] 不是表", i)));
		auto portal = readOnePortal(item, i);
		if (!portal)
			return std::unexpected(std::move(portal).error());
		out.push_back(std::move(*portal));
	}
	std::ranges::sort(out, [](const Portal& a, const Portal& b) { return a.id < b.id; });
	for (size_t i = 1; i < out.size(); ++i) {
		if (out[i - 1].id == out[i].id)
			return std::unexpected(cellMapError(fmt::format(
				"portals 重复 id={}", out[i].id)));
	}
	return out;
}

}  // namespace Knodax
