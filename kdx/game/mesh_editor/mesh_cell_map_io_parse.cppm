module;
/**
 * mesh_cell_map_io 的解析实现分区（`module mesh_cell_map_io:parse;`）：
 * 版本 + 表头/三列 RLE/links/provenance + 解析上限 + 源码入口。
 *
 * 接口侧只留键表/类型/声明与规范化字节契约；本分区答"整份 doc 的骨架"，
 * `:entity_parse` 答实体表（placements/portals）与共享字段适配器，`:write` 答
 * "CellMap → Lua 文本"。各半共用主接口的 `wire_keys` 与 `kCellMapKeys`，
 * 所以字段名不会在读写两侧各自漂移。判据 = tests/test_mesh_cell_map_io.cppm。
 */
module mesh_cell_map_io:parse;
import kdxfmt;

import mesh_cell_map_io;
import kdxstd;
import vkerror;
import lua_config;
import lua_roles_generated;
import mesh_cell_map;
import :style_parse;   // P4 style 段解析（拆出：主文件代码行护栏）
import :entity_parse;  // placements/portals + 共享字段适配器（同上）

namespace Knodax {
namespace {

/** 版本必须是可读的 v2/v3（写出永远 v3）；旧/新版本都不猜兼容，直接点名。 */
std::expected<uint32_t, Error> readVersion(const LuaTable& root) {
	auto version = requiredUint(root, wire_keys::Version);
	if (!version)
		return std::unexpected(std::move(version).error());
	if (*version < kOldestReadableCellMapVersion || *version > kCellMapVersion) {
		const std::string_view why =
			*version < kOldestReadableCellMapVersion ? "旧版本" : "未来版本";
		return std::unexpected(cellMapError(fmt::format(
			"不支持的 {}={}（{}；当前写出 {}，读取接受 {}/{}，不自动迁移）",
			wire_keys::Version, *version, why, kCellMapVersion,
			kOldestReadableCellMapVersion, kCellMapVersion)));
	}
	return *version;
}

/** v2 doc 不允许 `portals` 键（该段从 v3 才有）；v3 缺省 = 空表。 */
std::optional<Error> rejectPortalsBeforeV3(const LuaTable& root, uint32_t version) {
	if (version < 3 && root[wire_keys::Portals].valid())
		return cellMapError(fmt::format(
			"字段 'portals' 从 v3 才有（当前 doc 是 v{}）；旧 doc 先按 v3 保存再加 portal",
			version));
	return std::nullopt;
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
 * 值 <=255（uint8 列）、count>0、累计不超格数、run 数不超上限，任一违例点名 key 与下标。
 */
std::expected<void, Error> readRuns(const LuaTable& root, std::string_view key,
	uint64_t cells, size_t maxRuns, std::vector<uint8_t>& out) {
	const LuaTable runs = root.getTable(key);
	if (!runs.valid())
		return std::unexpected(cellMapError(fmt::format("字段 '{}' 缺失或不是表", key)));
	if (runs.size() == 0)
		return std::unexpected(cellMapError(fmt::format("字段 '{}' 的 run 表为空", key)));
	if (runs.size() > maxRuns)
		return std::unexpected(cellMapError(fmt::format(
			"字段 '{}' 的 run 数 {} 超过上限 {}", key, runs.size(), maxRuns)));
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


/** 读一条 link（含嵌套白名单、kind 闭集合、端点越界），错误串点名下标。 */
std::expected<CellLink, Error> readOneLink(const LuaTable& item, size_t index,
	uint64_t cells) {
	if (auto e = lintKeys(item, kLinkKeys, fmt::format("links[{}]", index)); e)
		return std::unexpected(std::move(*e));
	CellLink link;
	auto from = requiredUint(item, wire_keys::From);
	if (!from || *from >= cells)
		return std::unexpected(cellMapError(fmt::format("links[{}].from 越界", index)));
	link.fromCell = *from;
	auto to = requiredUint(item, wire_keys::To);
	if (!to || *to >= cells)
		return std::unexpected(cellMapError(fmt::format("links[{}].to 越界", index)));
	link.toCell = *to;
	auto fromLevel = requiredUint(item, wire_keys::FromLevel);
	if (!fromLevel || *fromLevel > 255)
		return std::unexpected(cellMapError(fmt::format("links[{}].from_level 越界", index)));
	link.fromLevel = static_cast<uint8_t>(*fromLevel);
	auto toLevel = requiredUint(item, wire_keys::ToLevel);
	if (!toLevel || *toLevel > 255)
		return std::unexpected(cellMapError(fmt::format("links[{}].to_level 越界", index)));
	link.toLevel = static_cast<uint8_t>(*toLevel);
	const auto kindText = item[wire_keys::Kind].asString();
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
std::expected<std::vector<CellLink>, Error> readLinks(const LuaTable& root, uint64_t cells,
	size_t maxLinks) {
	const LuaValue value = root[wire_keys::Links];
	if (!value.valid())
		return std::vector<CellLink>{};
	const LuaTable array = LuaTable::fromValue(value);
	if (!array.valid())
		return std::unexpected(cellMapError("字段 'links' 必须是数组"));
	if (array.size() > maxLinks)
		return std::unexpected(cellMapError(fmt::format(
			"links 条数 {} 超过上限 {}", array.size(), maxLinks)));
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



/** 读可选地形来源 provenance：terrain_mesh / terrain_mesh_hash 必须成对；hash 归一成小写。 */
std::expected<void, Error> readTerrainProvenance(const LuaTable& root, CellMap& map) {
	const LuaValue meshValue = root[wire_keys::TerrainMesh];
	const LuaValue hashValue = root[wire_keys::TerrainMeshHash];
	if (!meshValue.valid() && !hashValue.valid())
		return {};
	if (meshValue.valid() != hashValue.valid())
		return std::unexpected(cellMapError(fmt::format(
			"字段 '{}' 与 '{}' 必须成对出现", wire_keys::TerrainMesh,
			wire_keys::TerrainMeshHash)));
	const std::optional<std::string> mesh = meshValue.asString();
	if (!mesh || mesh->empty())
		return std::unexpected(cellMapError(fmt::format(
			"字段 '{}' 必须是非空字符串", wire_keys::TerrainMesh)));
	const std::optional<std::string> rawHash = hashValue.asString();
	if (!rawHash)
		return std::unexpected(cellMapError(fmt::format(
			"字段 '{}' 必须是字符串", wire_keys::TerrainMeshHash)));
	if (rawHash->size() != 40)
		return std::unexpected(cellMapError(fmt::format(
			"字段 '{}' 长度 {}，不是 40 位十六进制", wire_keys::TerrainMeshHash,
			rawHash->size())));
	std::string hash = *rawHash;
	for (char& c : hash) {
		if (c >= 'A' && c <= 'F')
			c = static_cast<char>(c - 'A' + 'a');
		else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
			return std::unexpected(cellMapError(fmt::format(
				"字段 '{}' '{}' 不是十六进制串", wire_keys::TerrainMeshHash, *rawHash)));
	}
	map.terrainMesh = *mesh;
	map.terrainMeshHash = std::move(hash);
	return {};
}

/** 表头（除版本键）：尺寸/单位/原点；level_height 缺省 = unit_meters；可选地形 provenance。 */
std::expected<CellMap, Error> readGeometry(const LuaTable& root) {
	auto width = requiredUint(root, wire_keys::Width);
	if (!width) return std::unexpected(std::move(width).error());
	auto height = requiredUint(root, wire_keys::Height);
	if (!height) return std::unexpected(std::move(height).error());
	auto unit = requiredDouble(root, wire_keys::UnitMeters);
	if (!unit) return std::unexpected(std::move(unit).error());
	if (*unit <= 0.0)
		return std::unexpected(cellMapError("字段 'unit_meters' 必须 > 0"));
	double levelHeight = *unit;
	const LuaValue levelValue = root[wire_keys::LevelHeight];
	if (levelValue.valid()) {
		const auto parsed = levelValue.asDouble();
		if (!parsed || !std::isfinite(*parsed) || *parsed <= 0.0)
			return std::unexpected(cellMapError("字段 'level_height' 必须 > 0 且有限"));
		levelHeight = *parsed;
	}
	auto originX = requiredDouble(root, wire_keys::OriginX);
	if (!originX) return std::unexpected(std::move(originX).error());
	auto originZ = requiredDouble(root, wire_keys::OriginZ);
	if (!originZ) return std::unexpected(std::move(originZ).error());
	auto baseY = requiredDouble(root, wire_keys::BaseY);
	if (!baseY) return std::unexpected(std::move(baseY).error());
	CellMap map;
	map.width = *width;
	map.height = *height;
	map.unitMeters = *unit;
	map.levelHeight = levelHeight;
	map.originX = *originX;
	map.originZ = *originZ;
	map.baseY = *baseY;
	if (auto e = readTerrainProvenance(root, map); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = readCellMapStyle(root, map); e)
		return std::unexpected(std::move(*e));
	return map;
}

/** 共享列读取器本体（表头 + 三列 RLE + links；接受显式上限）。 */
std::expected<void, Error> readColumnsWithLimits(const LuaTable& root, CellMap& map,
	const CellMapParseLimits& limits) {
	auto geometry = readGeometry(root);
	if (!geometry)
		return std::unexpected(std::move(geometry).error());
	const uint64_t cells = static_cast<uint64_t>(geometry->width) * geometry->height;
	if (cells > limits.maxCells)
		return std::unexpected(cellMapError(fmt::format(
			"格数 {} 超过上限 {}", cells, limits.maxCells)));
	CellMap out = std::move(*geometry);
	out.level.assign(static_cast<size_t>(cells), 0);
	out.flags.assign(static_cast<size_t>(cells), 0);
	out.terrain.assign(static_cast<size_t>(cells), 0);
	auto levelRuns = readRuns(root, wire_keys::LevelRuns, cells,
		limits.maxRunsPerColumn, out.level);
	if (!levelRuns) return std::unexpected(std::move(levelRuns).error());
	auto flagsRuns = readRuns(root, wire_keys::FlagsRuns, cells,
		limits.maxRunsPerColumn, out.flags);
	if (!flagsRuns) return std::unexpected(std::move(flagsRuns).error());
	auto terrainRuns = readRuns(root, wire_keys::TerrainRuns, cells,
		limits.maxRunsPerColumn, out.terrain);
	if (!terrainRuns) return std::unexpected(std::move(terrainRuns).error());
	auto links = readLinks(root, cells, limits.maxLinks);
	if (!links)
		return std::unexpected(std::move(links).error());
	out.links = std::move(*links);
	map = std::move(out);
	return {};
}

}  // namespace

/** 共享列读取器入口（实现转发给带默认上限的内部版本）。 */
std::expected<void, Error> readCellMapColumns(const LuaTable& root, CellMap& map) {
	return readColumnsWithLimits(root, map, CellMapParseLimits{});
}

/** 表头切片入口（供地形导入器对账）。 */
std::expected<CellMap, Error> readCellMapGeometry(const LuaTable& root) {
	return readGeometry(root);
}

/** 摆放切片入口（供旧地形导入器叠加摆放；v2 旧字段照读）。 */
std::expected<std::vector<Placement>, Error> readCellMapPlacements(
	const LuaTable& root, uint64_t) {
	auto version = readVersion(root);
	if (!version)
		return std::unexpected(std::move(version).error());
	return readPlacements(root, CellMapParseLimits{}.maxPlacements, *version);
}

/** portal 切片入口（供地形导入器保留 doc 的 portal）。 */
std::expected<std::vector<Portal>, Error> readCellMapPortals(const LuaTable& root) {
	auto version = readVersion(root);
	if (!version)
		return std::unexpected(std::move(version).error());
	if (auto e = rejectPortalsBeforeV3(root, *version); e)
		return std::unexpected(std::move(*e));
	return readPortals(root, CellMapParseLimits{}.maxPortals);
}

/** 版本切片入口（错误串措辞唯一来源）。 */
std::expected<void, Error> readCellMapVersion(const LuaTable& root) {
	auto version = readVersion(root);
	if (!version)
		return std::unexpected(std::move(version).error());
	return {};
}

/** 通用白名单 lint 入口（未知键即拒的唯一实现）。 */
std::expected<void, Error> lintWireKeys(const LuaTable& table,
	std::span<const std::string_view> keys, std::string_view where, std::string_view errorPrefix) {
	if (auto e = lintKeysWithPrefix(table, keys, where, errorPrefix); e)
		return std::unexpected(std::move(*e));
	return {};
}

/** 读可选 terrain_source 键（缺键 = nullopt；脏值 = Error）。 */
std::expected<std::optional<std::string>, Error> readTerrainSource(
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

/** 根表 → CellMap（显式上限版本）。 */
std::expected<CellMap, Error> parseCellMapWithLimits(const LuaTable& root,
	const CellMapParseLimits& limits) {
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
	if (auto e = rejectPortalsBeforeV3(root, *version); e)
		return std::unexpected(std::move(*e));
	CellMap map;
	if (auto e = readColumnsWithLimits(root, map, limits); !e)
		return std::unexpected(std::move(e).error());
	auto placements = readPlacements(root, limits.maxPlacements, *version);
	if (!placements)
		return std::unexpected(std::move(placements).error());
	map.placements = std::move(*placements);
	auto portals = readPortals(root, limits.maxPortals);
	if (!portals)
		return std::unexpected(std::move(portals).error());
	map.portals = std::move(*portals);
	if (auto rebuilt = rebuildPlacementColumn(map); !rebuilt)
		return std::unexpected(cellMapError(fmt::format(
			"派生列重建失败：{}", std::move(rebuilt).error())));
	if (auto validated = validateCellMap(map); !validated)
		return std::unexpected(cellMapError(fmt::format(
			"地图校验失败：{}", std::move(validated).error())));
	return map;
}

/** 根表 → CellMap（默认上限）。 */
std::expected<CellMap, Error> parseCellMap(const LuaTable& root) {
	return parseCellMapWithLimits(root, CellMapParseLimits{});
}

/** Lua 源码 → 根表（按 CellMap 上限执行 VM）。 */
namespace {

/**
 * CellMap Lua 源码 → 根表的共享实现（按 CellMap 上限执行 VM，按需校验角色）。
 * @param source Lua 源码文本
 * @param chunkName 错误消息里的 chunk 名
 * @param limits CellMap 解析上限（映射为 Lua 源码/指令/内存上限）
 * @param expected 期望角色；nullptr = 兼容旧文本入口，不校验角色头
 * @return 根表；解析/角色不匹配/超限失败 = cellMapError
 */
std::expected<LuaTable, Error> parseCellMapLuaRootImpl(std::string_view source,
	std::string_view chunkName, const CellMapParseLimits& limits, const LuaRole* expected) {
	const LuaParseLimits luaLimits{
		.maxSourceBytes = limits.maxSourceBytes,
		.maxInstructions = limits.maxInstructions,
		.maxMemoryBytes = limits.maxMemoryBytes,
	};
	auto root = expected != nullptr
		? parseLuaConfigWithLimits(source, chunkName, luaLimits, *expected)
		: parseLuaConfigWithLimits(source, chunkName, luaLimits);
	if (!root)
		return std::unexpected(cellMapError(fmt::format(
			"解析 '{}' 失败：{}", chunkName, root.error())));
	return *root;
}

}  // namespace

/**
 * 旧文本入口：解析 CellMap Lua 根表，不校验角色头（内联单测兼容）。
 * @param source Lua 源码文本
 * @param chunkName 错误消息里的 chunk 名
 * @param limits CellMap 解析上限
 * @return 根表；解析/超限失败 = cellMapError
 */
std::expected<LuaTable, Error> parseCellMapLuaRoot(std::string_view source,
	std::string_view chunkName, const CellMapParseLimits& limits) {
	return parseCellMapLuaRootImpl(source, chunkName, limits, nullptr);
}

/**
 * 带期望角色的 CellMap Lua 根表入口（生产文件加载走这个）。
 * @param source Lua 源码文本
 * @param chunkName 错误消息里的 chunk 名
 * @param limits CellMap 解析上限
 * @param expected 期望基础角色（允许 experimental 前缀）
 * @return 根表；解析/角色不匹配/超限失败 = cellMapError
 */
std::expected<LuaTable, Error> parseCellMapLuaRoot(std::string_view source,
	std::string_view chunkName, const CellMapParseLimits& limits, const LuaRole& expected) {
	return parseCellMapLuaRootImpl(source, chunkName, limits, &expected);
}

/** Lua 源码 → CellMap（解析 + 上限 + doc 校验的唯一入口）。 */
/**
 * 旧文本入口：Lua 源码 → CellMap，不校验角色头（内联单测兼容）。
 * @param source Lua 源码文本
 * @param chunkName 错误消息里的 chunk 名
 * @param limits CellMap 解析上限
 * @return CellMap；解析或 doc 校验失败 = Error
 */
std::expected<CellMap, Error> parseCellMapLua(std::string_view source,
	std::string_view chunkName, const CellMapParseLimits& limits) {
	auto root = parseCellMapLuaRootImpl(source, chunkName, limits, nullptr);
	if (!root)
		return std::unexpected(std::move(root).error());
	return parseCellMapWithLimits(*root, limits);
}

/**
 * 带期望角色的 CellMap 入口：解析源码并执行上限与 doc 校验（生产路径）。
 * @param source Lua 源码文本
 * @param chunkName 错误消息里的 chunk 名
 * @param limits CellMap 解析上限
 * @param expected 期望基础角色（允许 experimental 前缀）
 * @return CellMap；解析/角色不匹配/校验失败 = Error
 */
std::expected<CellMap, Error> parseCellMapLua(std::string_view source,
	std::string_view chunkName, const CellMapParseLimits& limits, const LuaRole& expected) {
	auto root = parseCellMapLuaRootImpl(source, chunkName, limits, &expected);
	if (!root)
		return std::unexpected(std::move(root).error());
	return parseCellMapWithLimits(*root, limits);
}

}  // namespace Knodax
