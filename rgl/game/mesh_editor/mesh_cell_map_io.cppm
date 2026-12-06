module;
#include <fmt/format.h>
/**
 * mesh_cell_map_io —— CellMap 的 Lua wire format（rlgame，纯 CPU、零设备）。
 *
 * ## 这条缝的判据（职责，不是文件余量）
 * 进出一律是值：LuaTable → CellMap/Error、CellMap → Lua 源码文本。解析把 RLE 展开成
 * SoA 四列，序列化把相邻同值合并回 RLE；两边共用同一份字段白名单和同一套校验，
 * 所以"写出去的能被读回来"不是靠约定，而是靠 canonical 往返判据。
 *
 * ## 失效形态
 * 顶层多写一个 `placement`（派生列不许进 wire）却静默忽略 ⇒ 作者以为存了、下一次读
 * 回来没了；run 拆开/合并写法不同 ⇒ 两份等价输入得到不同 CellMap，撤销比较误判；
 * double 用 %.6f ⇒ 0.123456789 读回另一个值。这里未知键一律 Error、RLE 合并相邻同值、
 * double 用最短往返表示，逐条钉死。
 *
 * ## 导出的四枚「切片」是给 terrain 导入器共用的（不是随手开放的口子）
 * `readCellMapGeometry` / `readCellMapColumns` / `readCellMapPlacements` / `readCellMapVersion`
 * 是同一份匿名 namespace 方言的四层薄壳（每层只有一句转发）。判据 = **同一条语法只许有一份
 * 实现**：terrain sidecar（`mesh_terrain_io`）的表头/三列 RLE/links 与 cell_map doc 逐字同构，
 * 各写一遍就会漂成"doc 收 level_height 缺省、sidecar 不收"那种两处 y 不一致的错。
 * 消费方对照：`readCellMapColumns` = sidecar 与 doc 共用；`readCellMapGeometry` +
 * `readCellMapPlacements` = 只有 `mergeTerrainDoc` 用（doc 只有表头 + 摆放，没有列）。
 *
 * 判据 = tests/test_mesh_cell_map_io.cppm（本格式自身）+ tests/test_mesh_terrain_io.cppm
 * （共用切片被两种格式消费时的对账）。
 */
export module mesh_cell_map_io;

import rlstd;
import vkerror;
import lua_config;
import mesh_cell_map;

namespace RGL {

/**
 * 顶层字段白名单（解析器 lint 与对外契约同源；派生列 placement 不在其中）。
 * `terrain_source` 是**可选**键（村庄地形 doc 用它指向同目录的 terrain sidecar），但
 * `parseCellMap` 见到它**一律拒**并点名走导入路径：缺 runs/links 的 doc 若当普通 doc 解析，
 * 会得到一张全零地图（静默错），比报错难查一个量级。分流由上层导入入口负责
 * （`rgl/app/main_cell_map.cppm` 的 parseCellMapSource）。
 */
export constexpr std::string_view kCellMapKeys[]{
	"cell_map_version", "terrain_source", "unit_meters", "level_height", "origin_x", "origin_z",
	"base_y", "width", "height", "level_runs", "flags_runs", "terrain_runs",
	"placements", "links"};

/** terrain doc 指向 sidecar 的可选键（值 = 同目录相对文件名，如 "terrain.rgl.lua"）。 */
export constexpr std::string_view kTerrainSourceKey = "terrain_source";

namespace {

/** placement 嵌套表白名单（同样不许出现派生列字段）。 */
constexpr std::string_view kPlacementKeys[]{
	"id", "asset", "x", "z", "w", "d", "level", "yaw", "scale", "interior", "door"};

/** link 嵌套表白名单。 */
constexpr std::string_view kLinkKeys[]{
	"from", "from_level", "to", "to_level", "kind"};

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

/** 版本必须是 1；其它版本不猜兼容，直接点名。 */
std::expected<void, Error> readVersion(const LuaTable& root) {
	auto version = requiredUint(root, "cell_map_version");
	if (!version)
		return std::unexpected(std::move(version).error());
	if (*version != 1)
		return std::unexpected(cellMapError(fmt::format(
			"不支持的 cell_map_version={}（只认 1）", *version)));
	return {};
}

/** kind 字符串 → 枚举；未知串返回 nullopt（错误串由调用方拼下标）。 */
std::optional<LinkKind> kindFromString(std::string_view name) {
	if (name == "ramp") return LinkKind::Ramp;
	if (name == "stairs") return LinkKind::Stairs;
	if (name == "ladder") return LinkKind::Ladder;
	if (name == "drop") return LinkKind::Drop;
	if (name == "elevator") return LinkKind::Elevator;
	return std::nullopt;
}

/** 枚举 → kind 字符串（合法地图的五个值；越界值交给 validateCellMap 拒）。 */
std::string_view kindName(LinkKind kind) {
	switch (kind) {
		case LinkKind::Ramp: return "ramp";
		case LinkKind::Stairs: return "stairs";
		case LinkKind::Ladder: return "ladder";
		case LinkKind::Drop: return "drop";
		case LinkKind::Elevator: return "elevator";
	}
	return "ramp";
}

/** link 排序键（元组，顺序与 mesh_cell_map::validateCellMap 一致）。 */
auto linkKey(const CellLink& link) {
	return std::make_tuple(link.fromCell, link.fromLevel, link.toCell, link.toLevel,
		static_cast<uint8_t>(link.kind));
}

/** 单条 run：解析 {值, 连续格数}、查上界、展开写入；filled 由调用方累加。 */
std::optional<Error> applyOneRun(const LuaTable& run, std::string_view key, size_t i,
	uint64_t cells, uint64_t& filled, std::vector<uint8_t>& out) {
	if (!run.valid())
		return cellMapError(fmt::format("{}[{}] 不是表", key, i));
	if (run.size() != 2)
		return cellMapError(fmt::format(
			"{}[{}] 必须恰好 2 个元素 {{值, 连续格数}}", key, i));
	const auto value = run[0].asUint32();
	if (!value || *value > 255)
		return cellMapError(fmt::format("{}[{}] 值 {} 越界（uint8 列只认 0..255）", key, i,
			value ? std::to_string(*value) : std::string{"<非整数>"}));
	const auto count = run[1].asUint32();
	if (!count || *count == 0)
		return cellMapError(fmt::format("{}[{}] count 必须 > 0", key, i));
	if (filled + *count > cells)
		return cellMapError(fmt::format("{}[{}] 累计格数 {} 超过 width*height {}",
			key, i, filled + *count, cells));
	for (uint32_t k = 0; k < *count; ++k)
		out[static_cast<size_t>(filled + k)] = static_cast<uint8_t>(*value);
	filled += *count;
	return std::nullopt;
}

/**
 * 读一条 RLE 列：run = 恰好 2 个数字 {值, 连续格数}；总数必须 == width*height。
 * 值 <=255（uint8 列）、count>0、累计不超格数，任一违例点名 run 下标。
 */
std::expected<void, Error> readRuns(const LuaTable& root, std::string_view key,
	uint64_t cells, std::vector<uint8_t>& out) {
	const LuaTable runs = root.getTable(key);
	if (!runs.valid())
		return std::unexpected(cellMapError(fmt::format("字段 '{}' 缺失或不是表", key)));
	if (runs.size() == 0)
		return std::unexpected(cellMapError(fmt::format("字段 '{}' 的 run 表为空", key)));
	uint64_t filled = 0;
	for (size_t i = 0; i < runs.size(); ++i) {
		if (auto e = applyOneRun(runs.getTable(static_cast<int>(i)), key, i,
			cells, filled, out); e)
			return std::unexpected(std::move(*e));
	}
	if (filled != cells)
		return std::unexpected(cellMapError(fmt::format(
			"{} 总格数 {} != width*height {}", key, filled, cells)));
	return {};
}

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

/** 摆放标识/坐标字段（五个 uint32）。 */
std::expected<void, Error> readPlacementIdent(const LuaTable& item, size_t index,
	Placement& p) {
	// 必填字段统一带下标前缀，解析失败能定位到哪一条摆放。
	const auto need = [&](std::string_view key) -> std::expected<uint32_t, Error> {
		auto value = requiredUint(item, key);
		if (!value)
			return std::unexpected(cellMapError(fmt::format(
				"placements[{}].{} 缺失或不是非负整数", index, key)));
		return value;
	};
	auto id = need("id");
	if (!id) return std::unexpected(std::move(id).error());
	p.id = *id;
	auto asset = need("asset");
	if (!asset) return std::unexpected(std::move(asset).error());
	p.asset = *asset;
	auto cellX = need("x");
	if (!cellX) return std::unexpected(std::move(cellX).error());
	p.cellX = *cellX;
	auto cellZ = need("z");
	if (!cellZ) return std::unexpected(std::move(cellZ).error());
	p.cellZ = *cellZ;
	auto interior = need("interior");
	if (!interior) return std::unexpected(std::move(interior).error());
	p.interiorMap = *interior;
	return {};
}

/** 足迹/朝向/缩放：窄化字段查上界，scale 必须正且有限。 */
std::expected<void, Error> readPlacementShape(const LuaTable& item, size_t index,
	Placement& p) {
	auto w = requiredBounded(item, "w", index, 65535);
	if (!w) return std::unexpected(std::move(w).error());
	p.width = static_cast<uint16_t>(*w);
	auto d = requiredBounded(item, "d", index, 65535);
	if (!d) return std::unexpected(std::move(d).error());
	p.depth = static_cast<uint16_t>(*d);
	auto level = requiredBounded(item, "level", index, 255);
	if (!level) return std::unexpected(std::move(level).error());
	p.level = static_cast<uint8_t>(*level);
	auto yaw = requiredBounded(item, "yaw", index, 65535);
	if (!yaw) return std::unexpected(std::move(yaw).error());
	p.yaw = static_cast<uint16_t>(*yaw);
	auto scale = requiredDouble(item, "scale");
	if (!scale || *scale <= 0.0)
		return std::unexpected(cellMapError(fmt::format(
			"placements[{}].scale 必须 > 0 且有限", index)));
	p.scale = *scale;
	return {};
}

/** 可选 door：存在即必须是界内格号。 */
std::expected<void, Error> readPlacementDoor(const LuaTable& item, size_t index,
	uint64_t cells, Placement& p) {
	const LuaValue door = item["door"];
	if (!door.valid())
		return {};
	const auto cell = door.asUint32();
	if (!cell || *cell >= cells)
		return std::unexpected(cellMapError(fmt::format(
			"placements[{}].door 越界（格数 {}）", index, cells)));
	p.doorCell = *cell;
	return {};
}

/** 读一条 placement（含嵌套白名单、必填字段、door 越界），错误串点名下标。 */
std::expected<Placement, Error> readOnePlacement(const LuaTable& item, size_t index,
	uint64_t cells) {
	if (auto e = lintKeys(item, kPlacementKeys, fmt::format("placements[{}]", index)); e)
		return std::unexpected(std::move(*e));
	Placement p;
	if (auto e = readPlacementIdent(item, index, p); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = readPlacementShape(item, index, p); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = readPlacementDoor(item, index, cells, p); !e)
		return std::unexpected(std::move(e).error());
	return p;
}

/** 读 placements 数组（可缺省）：逐条解析 + 按 id 升序 + 重复 id = Error。 */
std::expected<std::vector<Placement>, Error> readPlacements(const LuaTable& root,
	uint64_t cells) {
	const LuaValue value = root["placements"];
	if (!value.valid())
		return std::vector<Placement>{};
	const LuaTable array = LuaTable::fromValue(value);
	if (!array.valid())
		return std::unexpected(cellMapError("字段 'placements' 必须是数组"));
	std::vector<Placement> out;
	out.reserve(array.size());
	for (size_t i = 0; i < array.size(); ++i) {
		const LuaTable item = array.getTable(static_cast<int>(i));
		if (!item.valid())
			return std::unexpected(cellMapError(fmt::format("placements[{}] 不是表", i)));
		auto placement = readOnePlacement(item, i, cells);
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

/** 读一条 link（含嵌套白名单、kind 闭集合、端点越界），错误串点名下标。 */
std::expected<CellLink, Error> readOneLink(const LuaTable& item, size_t index,
	uint64_t cells) {
	if (auto e = lintKeys(item, kLinkKeys, fmt::format("links[{}]", index)); e)
		return std::unexpected(std::move(*e));
	CellLink link;
	auto from = requiredUint(item, "from");
	if (!from || *from >= cells)
		return std::unexpected(cellMapError(fmt::format("links[{}].from 越界", index)));
	link.fromCell = *from;
	auto to = requiredUint(item, "to");
	if (!to || *to >= cells)
		return std::unexpected(cellMapError(fmt::format("links[{}].to 越界", index)));
	link.toCell = *to;
	auto fromLevel = requiredUint(item, "from_level");
	if (!fromLevel || *fromLevel > 255)
		return std::unexpected(cellMapError(fmt::format("links[{}].from_level 越界", index)));
	link.fromLevel = static_cast<uint8_t>(*fromLevel);
	auto toLevel = requiredUint(item, "to_level");
	if (!toLevel || *toLevel > 255)
		return std::unexpected(cellMapError(fmt::format("links[{}].to_level 越界", index)));
	link.toLevel = static_cast<uint8_t>(*toLevel);
	const auto kindText = item["kind"].asString();
	if (!kindText)
		return std::unexpected(cellMapError(fmt::format("links[{}].kind 缺失或不是字符串", index)));
	const auto kind = kindFromString(*kindText);
	if (!kind)
		return std::unexpected(cellMapError(fmt::format(
			"links[{}].kind='{}' 不是合法值", index, *kindText)));
	link.kind = *kind;
	return link;
}

/** 读 links 数组（可缺省）：逐条解析 + 按 (端点, kind) 升序 canonical 化。 */
std::expected<std::vector<CellLink>, Error> readLinks(const LuaTable& root, uint64_t cells) {
	const LuaValue value = root["links"];
	if (!value.valid())
		return std::vector<CellLink>{};
	const LuaTable array = LuaTable::fromValue(value);
	if (!array.valid())
		return std::unexpected(cellMapError("字段 'links' 必须是数组"));
	std::vector<CellLink> out;
	out.reserve(array.size());
	for (size_t i = 0; i < array.size(); ++i) {
		const LuaTable item = array.getTable(static_cast<int>(i));
		if (!item.valid())
			return std::unexpected(cellMapError(fmt::format("links[{}] 不是表", i)));
		auto link = readOneLink(item, i, cells);
		if (!link)
			return std::unexpected(std::move(link).error());
		out.push_back(std::move(*link));
	}
	std::ranges::sort(out, [](const CellLink& a, const CellLink& b) {
		return linkKey(a) < linkKey(b);
	});
	return out;
}

/**
 * 表头（**除版本键**）：尺寸/单位/原点；level_height 缺省 = unit_meters。
 */
std::expected<CellMap, Error> readGeometry(const LuaTable& root) {
	auto width = requiredUint(root, "width");
	if (!width) return std::unexpected(std::move(width).error());
	auto height = requiredUint(root, "height");
	if (!height) return std::unexpected(std::move(height).error());
	auto unit = requiredDouble(root, "unit_meters");
	if (!unit) return std::unexpected(std::move(unit).error());
	if (*unit <= 0.0)
		return std::unexpected(cellMapError("字段 'unit_meters' 必须 > 0"));
	double levelHeight = *unit;
	const LuaValue levelValue = root["level_height"];
	if (levelValue.valid()) {
		const auto parsed = levelValue.asDouble();
		if (!parsed || !std::isfinite(*parsed) || *parsed <= 0.0)
			return std::unexpected(cellMapError("字段 'level_height' 必须 > 0 且有限"));
		levelHeight = *parsed;
	}
	auto originX = requiredDouble(root, "origin_x");
	if (!originX) return std::unexpected(std::move(originX).error());
	auto originZ = requiredDouble(root, "origin_z");
	if (!originZ) return std::unexpected(std::move(originZ).error());
	auto baseY = requiredDouble(root, "base_y");
	if (!baseY) return std::unexpected(std::move(baseY).error());
	CellMap map;
	map.width = *width;
	map.height = *height;
	map.unitMeters = *unit;
	map.levelHeight = levelHeight;
	map.originX = *originX;
	map.originZ = *originZ;
	map.baseY = *baseY;
	return map;
}

/** 把 RLE 列追加成 `{ {值, 长度}, ... }`，相邻同值合并（全零地图 = 一个 run）。 */
void appendRuns(std::string& out, std::string_view key,
	const std::vector<uint8_t>& column) {
	out += fmt::format("    {} = {{", key);
	bool first = true;
	for (size_t i = 0; i < column.size();) {
		const uint8_t value = column[i];
		size_t end = i + 1;
		while (end < column.size() && column[end] == value)
			++end;
		out += fmt::format("{} {{{}, {}}}", first ? "" : ",", value, end - i);
		first = false;
		i = end;
	}
	out += " },\n";
}

}  // namespace

/**
 * 共享列读取器（**单一来源**）：表头（除版本键）+ 三列 RLE + links。
 *
 * ## 为什么这四样是一份、版本键不是
 * terrain sidecar 与 cell_map doc 的表头/`level_runs`/`flags_runs`/`terrain_runs`/`links`
 * 是**同一条 wire 方言**（导出器逐字同构产出，见 docs/网格编辑器_语义与进度.md §P3-minimal）。
 * 分头实现迟早漂成"doc 读得了、sidecar 读不了"那种要拿两套测试才发现的错。版本键各格式自理
 * （`cell_map_version` / `terrain_version`）：键名与演进节奏不同，合并反而会把"谁能升版本"
 * 变成隐式约定。
 *
 * ## 不含什么
 * placements / 派生列重建 / 全量校验都不在这里：terrain sidecar 没有摆放表（视觉归 mesh、
 * 逻辑归这张图），摆放由 doc 提供、在 `mergeTerrainDoc` 叠加。
 *
 * @param root 已通过白名单 lint 的根表
 * @param map  出参；**只在成功时被写入**（失败时保持调用方传进来的样子，不留半张图）
 * @return 违例 = Error，message 点名键/下标（与 parseCellMap 逐字同一条串）
 */
export std::expected<void, Error> readCellMapColumns(const LuaTable& root, CellMap& map) {
	auto geometry = readGeometry(root);
	if (!geometry)
		return std::unexpected(std::move(geometry).error());
	const uint64_t cells = static_cast<uint64_t>(geometry->width) * geometry->height;
	if (cells > kMaxCellMapCells)
		return std::unexpected(cellMapError(fmt::format(
			"格数 {} 超过上限 {}", cells, kMaxCellMapCells)));
	CellMap out = std::move(*geometry);
	out.level.assign(static_cast<size_t>(cells), 0);
	out.flags.assign(static_cast<size_t>(cells), 0);
	out.terrain.assign(static_cast<size_t>(cells), 0);
	auto levelRuns = readRuns(root, "level_runs", cells, out.level);
	if (!levelRuns) return std::unexpected(std::move(levelRuns).error());
	auto flagsRuns = readRuns(root, "flags_runs", cells, out.flags);
	if (!flagsRuns) return std::unexpected(std::move(flagsRuns).error());
	auto terrainRuns = readRuns(root, "terrain_runs", cells, out.terrain);
	if (!terrainRuns) return std::unexpected(std::move(terrainRuns).error());
	auto links = readLinks(root, cells);
	if (!links)
		return std::unexpected(std::move(links).error());
	out.links = std::move(*links);
	map = std::move(out);
	return {};
}

/**
 * 表头切片（除版本键）：给 `mergeTerrainDoc` 逐字段对账用。与 `readCellMapColumns` 同源，
 * 所以"doc 表头读法"与"sidecar 表头读法"不可能分叉（分叉的形态 = 一边收 level_height
 * 缺省、另一边不收，于是同一份地图两处算出不同 y）。
 */
export std::expected<CellMap, Error> readCellMapGeometry(const LuaTable& root) {
	return readGeometry(root);
}

/** 摆放表切片（可缺省 = 空表）：给 `mergeTerrainDoc` 叠加 doc 摆放用（同上，同源不分叉）。 */
export std::expected<std::vector<Placement>, Error> readCellMapPlacements(
	const LuaTable& root, uint64_t cells) {
	return readPlacements(root, cells);
}

/**
 * 版本切片（`cell_map_version` 必须是 1）：给 `mergeTerrainDoc` 校验 doc 用。
 * 刻意导出而不是让调用方自己比 `version == 1`：错误串的措辞只有一处。
 */
export std::expected<void, Error> readCellMapVersion(const LuaTable& root) {
	return readVersion(root);
}

/**
 * 白名单 lint 的对外入口（**同一份"未知键即拒"实现**，只是白名单与错误前缀不同）：
 * terrain sidecar 用它吃 `kTerrainSidecarKeys`，`mergeTerrainDoc` 用它吃 `kCellMapKeys`。
 * 判据 = 各格式各自写一张白名单可以，但"未知键怎么处理"这条规则只许有一份——分叉后的形态是
 * 一边拒一边 warn，作者少写一个逗号就在两份文件里得到两种结果。
 */
export std::expected<void, Error> lintWireKeys(const LuaTable& table,
	std::span<const std::string_view> keys, std::string_view where, std::string_view errorPrefix) {
	if (auto e = lintKeysWithPrefix(table, keys, where, errorPrefix); e)
		return std::unexpected(std::move(*e));
	return {};
}

/**
 * 读可选键 `terrain_source`（村庄 doc 指向同目录 terrain sidecar 的文件名）。
 * 缺键 = nullopt；在场但非字符串 / 空串 = Error。三处消费同一份判据：
 * `parseCellMap` 的拒、`main_cell_map` 的分流、`mergeTerrainDoc` 的必填。
 */
export std::expected<std::optional<std::string>, Error> readTerrainSource(
	const LuaTable& root) {
	const LuaValue value = root[kTerrainSourceKey];
	if (!value.valid())
		return std::optional<std::string>{};
	const std::optional<std::string> text = value.asString();
	if (!text || text->empty())
		return std::unexpected(cellMapError(fmt::format(
			"字段 '{}' 必须是非空字符串（同目录 sidecar 文件名）", kTerrainSourceKey)));
	return std::optional<std::string>{*text};
}

/**
 * 从 Lua 根表解析 CellMap。白名单 + 必填 + RLE 尺寸契约 + 摆放/link 规范化 +
 * 派生列重算 + 全量校验；任何失败 = Error（不静默补值、不忽略未知键）。
 *
 * 🔴 带 `terrain_source` 的 doc 在这里**直接拒**（不是忽略、不是解析成全零地图）：缺
 * runs/links 的 doc 若走普通路径会得到一张合法的空白地图并安静发布，那比报错难查一个量级。
 * 分流归上层导入入口（`rgl/app/main_cell_map.cppm::parseCellMapSource`）。
 *
 * 校验顺序 = 表头/三列 RLE/links（共享读取器）→ 摆放 → 派生列重建 → 全量校验。共享读取器把
 * links 提到了摆放之前 ⟹ 一条文档**同时**有脏摆放和脏 link 时，点名的那条与旧实现不同
 * （接受/拒绝的集合、每条错误串的措辞都不变；旧顺序无人可依赖，因为它只决定"两个错先报哪个"）。
 * @param root 由 parseLuaConfig 得到的根表
 * @return 合法 CellMap；违例 = Error，message 点名具体字段/下标
 */
export std::expected<CellMap, Error> parseCellMap(const LuaTable& root) {
	if (!root.valid())
		return std::unexpected(cellMapError("根表不是表"));
	if (auto e = lintKeys(root, kCellMapKeys, "cell_map"); e)
		return std::unexpected(std::move(*e));
	auto source = readTerrainSource(root);
	if (!source)
		return std::unexpected(std::move(source).error());
	if (source->has_value())
		return std::unexpected(cellMapError(fmt::format(
			"带 '{}'='{}' 的 doc 必须走地形导入路径解析（mesh_terrain_io），不能当普通 doc",
			kTerrainSourceKey, **source)));
	auto version = readVersion(root);
	if (!version)
		return std::unexpected(std::move(version).error());
	CellMap map;
	if (auto e = readCellMapColumns(root, map); !e)
		return std::unexpected(std::move(e).error());
	const uint64_t cells = map.cellCount();
	auto placements = readPlacements(root, cells);
	if (!placements)
		return std::unexpected(std::move(placements).error());
	map.placements = std::move(*placements);
	if (auto rebuilt = rebuildPlacementColumn(map); !rebuilt)
		return std::unexpected(cellMapError(fmt::format(
			"派生列重建失败：{}", std::move(rebuilt).error())));
	if (auto validated = validateCellMap(map); !validated)
		return std::unexpected(cellMapError(fmt::format(
			"地图校验失败：{}", std::move(validated).error())));
	return map;
}

/**
 * CellMap → Lua 源码文本（与 parseCellMap 成对的唯一出口）。
 * 规范格式：固定缩进、placement/link 按序、RLE 合并相邻同值、double 用最短往返表示。
 * 契约 = parseCellMap(parseLuaConfig(toLuaSource(map))) 逐字段等于 map，且两次调用逐字节相同。
 */
export std::string toLuaSource(const CellMap& map) {
	std::string out = fmt::format(
		"-- 网格编辑器 CellMap（mesh_cell_map_io::toLuaSource 生成；字段白名单见 parseCellMap）\n"
		"return {{\n"
		"    cell_map_version = 1,\n"
		"    unit_meters = {},\n"
		"    level_height = {},\n"
		"    origin_x = {},\n"
		"    origin_z = {},\n"
		"    base_y = {},\n"
		"    width = {},\n"
		"    height = {},\n",
		map.unitMeters, map.levelHeight, map.originX, map.originZ, map.baseY,
		map.width, map.height);
	appendRuns(out, "level_runs", map.level);
	appendRuns(out, "flags_runs", map.flags);
	appendRuns(out, "terrain_runs", map.terrain);
	out += "    placements = {\n";
	std::vector<Placement> placements = map.placements;
	std::ranges::sort(placements, [](const Placement& a, const Placement& b) {
		return a.id < b.id;
	});
	for (const Placement& p : placements) {
		out += fmt::format(
			"        {{ id = {}, asset = {}, x = {}, z = {}, w = {}, d = {}, "
			"level = {}, yaw = {}, scale = {}, interior = {}",
			p.id, p.asset, p.cellX, p.cellZ, p.width, p.depth, p.level, p.yaw,
			p.scale, p.interiorMap);
		if (p.doorCell)
			out += fmt::format(", door = {}", *p.doorCell);
		out += " },\n";
	}
	out += "    },\n    links = {\n";
	std::vector<CellLink> links = map.links;
	std::ranges::sort(links, [](const CellLink& a, const CellLink& b) {
		return linkKey(a) < linkKey(b);
	});
	for (const CellLink& link : links) {
		out += fmt::format(
			"        {{ from = {}, from_level = {}, to = {}, to_level = {}, kind = \"{}\" }},\n",
			link.fromCell, link.fromLevel, link.toCell, link.toLevel, kindName(link.kind));
	}
	out += "    },\n}\n";
	return out;
}

}  // namespace RGL
