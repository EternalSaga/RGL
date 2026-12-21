module;
#include <fmt/format.h>
/**
 * mesh_terrain_io —— 地形 sidecar（研究文档 §5 里那份 terrain.glb 的逻辑搭档）的导入与对账
 * （rlgame，纯 CPU、零设备）。
 *
 * ## 这条缝的判据（职责，不是"哪个文件有空位"）
 * 一次地形导入吃**两份文件**、吐**一张整图**：sidecar 给视觉之外的全部逻辑（四列 + links +
 * 表头 + mesh 身份），doc 给作者事实（表头 + 摆放）。两者必须**合并**才成图，而合并的前提是
 * 「两边说的是同一张图」——表头逐字段对账、mesh 与 mesh_hash 对账。合并产物是**自包含 doc**：
 * 四列 + links + 摆放 + 可选 provenance（`terrain_mesh` / `terrain_mesh_hash`）都写回 doc，
 * 之后运行期只经一份 doc 解析入口，sidecar 只作 DCC 导入输入/中间产物（D3）。
 * 这条链的输入输出与 `mesh_cell_map_io`（一种格式的读写）不同轴：那边失败 = 语法错，
 * 这边失败 = **两份真相漂移**（表头不一致 / 换了 mesh 没重导 sidecar / 缺 links），所以另立
 * 模块而不是往 io 里续。
 *
 * ## 失效形态（每条都在这里被拒，不静默）
 * - sidecar 缺 `links` → 按 cell_map 的可缺省口径会得到"这张图没有任何拓扑"，而研究文档 §5
 *   把"没有 links 的 sidecar"定为**导入失败**：编辑器不猜连通，猜错了画面看着对、规则是错的。
 * - doc 与 sidecar 表头各写一半（例：doc 的 origin 改了、sidecar 没改）→ 摆放落在错的格上，
 *   而 mesh 还在原地 —— 只有逐字段对账能发现，任何"取其中一边"都是把错藏起来。
 * - 换了 `terrain.glb` 没重导 sidecar → 视觉与格子差半层，`mesh_hash` 对账是**唯一**机器出口。
 * - doc 里出现 `level_runs`/`links` → 两份真相并存，改哪边都不对，直接拒。
 *
 * ## 与研究文档 §5 草案的差异（落地形态，真相源 = 本模块 + tests/）
 * 逐格数组 `levels/flags/terrain` → **RLE 三列**（与 cell_map wire format 逐字同构，共用
 * `mesh_cell_map_io` 的切片读取器）；`origin = {x, z}` 嵌套表 → 平铺 `origin_x/origin_z`；
 * links 端点 `{x, z, level}` 嵌套 → **格下标** `from/to` + `from_level/to_level`；
 * `terrain = { version = ... }` 顶层包一层 → 根表即 sidecar，版本键 `terrain_version`。
 * 差异逐条的理由与读数 → docs/网格编辑器_语义与进度.md §P3-minimal。
 *
 * ## 刻意**不做**（P3-minimal 的边界，不是漏掉）
 * 洪泛可达性报告（研究文档 §5.2 第二条）、links 的编辑与热重载、`mesh` 路径按配置目录解析
 * （现在是 CWD 相对 = `build/rgl/`，与引擎的资产路径口径一致；改成配置目录相对要连同
 * 导出器一起定，留村庄配置目录那一刀）。
 *
 * 判据 = tests/test_mesh_terrain_io.cppm（M1–M5 变异红线）。
 */
export module mesh_terrain_io;

import rlstd;
import vkerror;
import lua_config;
import mesh_cell_map;
import mesh_cell_map_io;  // 共享切片读取器（表头 / 三列 RLE / links / 摆放）
import file_sha1;         // rlbase：mesh 文件的 SHA1（对账用）

namespace RGL {

/**
 * terrain sidecar 的顶层字段白名单。与 `kCellMapKeys` **不是**同一张表，差异是契约：
 * 多 `terrain_version` / `mesh` / `mesh_hash`，没有 `placements`（视觉归 mesh、逻辑归这张图，
 * 摆在 doc 里），`links` 虽在但**必填**（见 `parseTerrainSidecar`）。
 */
export constexpr std::string_view kTerrainSidecarKeys[]{
	"terrain_version", "mesh", "mesh_hash", "unit_meters", "level_height",
	"origin_x", "origin_z", "base_y", "width", "height",
	"level_runs", "flags_runs", "terrain_runs", "links"};

/** 一次地形导入里 sidecar 侧的全部产物：逻辑整图 + mesh 身份（对账要用后两个字符串）。 */
export struct TerrainSidecar {
	CellMap map;              ///< 四列（派生列全空）+ links + 表头；placements 为空
	std::string mesh;         ///< sidecar 的 `mesh` 键原值（CWD 相对路径，见模块头"不做"段）
	std::string meshHash;     ///< sidecar 的 `mesh_hash` 键原值（小写 hex）
};

namespace {

/** 统一的 Error 构造：terrain 前缀与 cell_map 的分开，日志里一眼分清是哪一份文件。 */
Error terrainError(std::string_view message) {
	return Error{ErrorCode::ConfigLoadFailed, fmt::format("terrain: {}", message)};
}

/** 必填非空字符串键（mesh / mesh_hash 都用它）：缺失、非串、空串各自点名。 */
std::expected<std::string, Error> requiredText(const LuaTable& root, std::string_view key) {
	const LuaValue value = root[key];
	if (!value.valid())
		return std::unexpected(terrainError(fmt::format("字段 '{}' 缺失", key)));
	const std::optional<std::string> text = value.asString();
	if (!text)
		return std::unexpected(terrainError(fmt::format("字段 '{}' 不是字符串", key)));
	if (text->empty())
		return std::unexpected(terrainError(fmt::format("字段 '{}' 是空字符串", key)));
	return *text;
}

/** 版本必须是 1；键名与 cell_map 不同（两条演进线不共用一个号）。 */
std::expected<void, Error> readTerrainVersion(const LuaTable& root) {
	const auto version = root["terrain_version"].asUint32();
	if (!version)
		return std::unexpected(terrainError("字段 'terrain_version' 缺失或不是非负整数"));
	if (*version != 1)
		return std::unexpected(terrainError(fmt::format(
			"不支持的 terrain_version={}（只认 1）", *version)));
	return {};
}

/**
 * `links` 键必填（研究文档 §5：没有 links 的 sidecar = 导入失败）。
 * 空表 `{}` 是合法的"作者确认过没有拓扑"，缺键不是——两者的区别只能靠**键在不在**判，
 * 读出来都是空数组。cell_map doc 那边刻意仍可缺省（会话每帧都重发整图，缺键 = 手滑，
 * 由 validateCellMap 兜），两种格式的口径不同是有意的。
 */
std::expected<void, Error> requireLinksKey(const LuaTable& root) {
	if (root["links"].valid())
		return {};
	return std::unexpected(terrainError(
		"字段 'links' 缺失：没有 links 的 sidecar = 导入失败（编辑器不按高度差猜连通）"));
}

/** 小写 hex 的 mesh_hash 形态（40 位 [0-9a-fA-F]）；脏形态单独点名，不混进"哈希不符"。 */
std::expected<void, Error> checkHashShape(std::string_view hex) {
	if (hex.size() != 40)
		return std::unexpected(terrainError(fmt::format(
			"mesh_hash '{}' 长度 {}，不是 40 位十六进制", hex, hex.size())));
	const bool shapeOk = std::ranges::all_of(hex, [](char c) {
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
	});
	if (!shapeOk)
		return std::unexpected(terrainError(fmt::format(
			"mesh_hash '{}' 不是十六进制串", hex)));
	return {};
}

/** doc 不许出现地形四样（列 / links）：出现就是两份真相，点名是哪一条键。 */
std::expected<void, Error> rejectTerrainColumnsInDoc(const LuaTable& docRoot) {
	static constexpr std::string_view kForbidden[]{
		"level_runs", "flags_runs", "terrain_runs", "links"};
	for (const std::string_view key : kForbidden) {
		if (docRoot[key].valid())
			return std::unexpected(terrainError(fmt::format(
				"doc 里出现 '{}'; 地形的列与 links 只属于 terrain_source 那份文件（两份真相互相矛盾）",
				key)));
	}
	return {};
}

/** 一个表头字段的对账（整数与浮点各走一个实例；期望值 = sidecar，因为视觉跟着它走）。 */
template <typename T>
std::expected<void, Error> sameField(std::string_view key, T docValue, T terrainValue) {
	if (docValue == terrainValue)
		return {};
	return std::unexpected(terrainError(fmt::format(
		"表头字段 '{}' 两边不一致：doc={} sidecar={}（摆放与视觉必须落在同一张格网上）",
		key, docValue, terrainValue)));
}

/** 表头逐字段对账：七个字段（尺寸/单位/层高/原点/基准 y），第一条不符就返回。 */
std::expected<void, Error> compareHeaders(const CellMap& docMap, const CellMap& terrain) {
	if (auto e = sameField("width", docMap.width, terrain.width); !e) return e;
	if (auto e = sameField("height", docMap.height, terrain.height); !e) return e;
	if (auto e = sameField("unit_meters", docMap.unitMeters, terrain.unitMeters); !e) return e;
	if (auto e = sameField("level_height", docMap.levelHeight, terrain.levelHeight); !e) return e;
	if (auto e = sameField("origin_x", docMap.originX, terrain.originX); !e) return e;
	if (auto e = sameField("origin_z", docMap.originZ, terrain.originZ); !e) return e;
	return sameField("base_y", docMap.baseY, terrain.baseY);
}

}  // namespace

/**
 * 解析 terrain sidecar 根表 → sidecar 产物（逻辑整图 + mesh 身份）。
 * 白名单 + `terrain_version` 只认 1 + `mesh`/`mesh_hash` 必填非空 + `links` 键必填 +
 * 表头/三列 RLE/links 走 `mesh_cell_map_io` 的共享切片 → 派生列重建（空摆放 ⟹ 全
 * `kNoPlacement`）+ `validateCellMap` 全量校验。placements **恒为空**（白名单里没有这个键）。
 *
 * 返回类型是 `TerrainSidecar` 而不是裸 `CellMap`：`mesh` / `mesh_hash` 这两个字符串是下一步
 * 哈希对账的输入，从 `CellMap` 里拿不到；让调用方回原表再读一遍就会长出第二套"必填非空串"判据。
 *
 * 错误串两两不同且点名键/下标。共享切片那一段的错误带 `cell_map: ` 前缀（同一条 wire 方言，
 * 只有一份实现），是哪一份文件由调用方在日志里点名。
 */
export std::expected<TerrainSidecar, Error> parseTerrainSidecar(const LuaTable& root) {
	if (!root.valid())
		return std::unexpected(terrainError("sidecar 根表不是表"));
	if (auto e = lintWireKeys(root, kTerrainSidecarKeys, "sidecar", "terrain"); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = readTerrainVersion(root); !e)
		return std::unexpected(std::move(e).error());
	auto mesh = requiredText(root, "mesh");
	if (!mesh)
		return std::unexpected(std::move(mesh).error());
	auto meshHash = requiredText(root, "mesh_hash");
	if (!meshHash)
		return std::unexpected(std::move(meshHash).error());
	if (auto e = requireLinksKey(root); !e)
		return std::unexpected(std::move(e).error());
	TerrainSidecar sidecar;
	if (auto e = readCellMapColumns(root, sidecar.map); !e)
		return std::unexpected(std::move(e).error());
	if (auto rebuilt = rebuildPlacementColumn(sidecar.map); !rebuilt)
		return std::unexpected(terrainError(fmt::format(
			"派生列重建失败：{}", std::move(rebuilt).error())));
	if (auto validated = validateCellMap(sidecar.map); !validated)
		return std::unexpected(terrainError(fmt::format(
			"sidecar 地图校验失败：{}", std::move(validated).error())));
	sidecar.mesh = std::move(*mesh);
	sidecar.meshHash = std::move(*meshHash);
	return sidecar;
}

/**
 * doc（带 `terrain_source`）+ sidecar 整图 → 解析后的整图 CellMap（保留旧半边；不写 provenance，
 * 需要自包含迁移走 TerrainSidecar 重载）。
 * 判据顺序：根表合法 → `cell_map_version`（接受 v2/v3）→ `terrain_source` 必须在场（本函数只服务
 * 地形 doc）→ doc 不许出现四列/links（两份真相）→ 表头逐字段与 sidecar 对账 → 取 sidecar 的四列
 * + links 与 doc 的 placements/portals → 派生列重建 + `validateCellMap`。
 * v2 doc 的旧 placement `interior = 0` 照读（非零 `interior`/`door` 由共享读取器拒并指向 portals），
 * 产物是 v3（写出路径统一升级）。
 *
 * 表头对账取的是 doc 侧的**同一套切片读取器**，所以 `level_height` 缺省成 `unit_meters`
 * 这类规则两边逐字相同；否则同一份地图会在两处算出不同 y。
 */
export std::expected<CellMap, Error> mergeTerrainDoc(const LuaTable& docRoot,
	const CellMap& terrain) {
	if (!docRoot.valid())
		return std::unexpected(terrainError("doc 根表不是表"));
	if (auto e = lintWireKeys(docRoot, kCellMapKeys, "doc", "cell_map"); !e)
		return std::unexpected(std::move(e).error());
	if (auto e = readCellMapVersion(docRoot); !e)
		return std::unexpected(std::move(e).error());
	auto source = readTerrainSource(docRoot);
	if (!source)
		return std::unexpected(std::move(source).error());
	if (!source->has_value())
		return std::unexpected(terrainError(
			"doc 缺 'terrain_source'：mergeTerrainDoc 只服务带该键的 doc（普通 doc 走 parseCellMap）"));
	if (auto e = rejectTerrainColumnsInDoc(docRoot); !e)
		return std::unexpected(std::move(e).error());
	auto docGeometry = readCellMapGeometry(docRoot);
	if (!docGeometry)
		return std::unexpected(std::move(docGeometry).error());
	if (auto e = compareHeaders(*docGeometry, terrain); !e)
		return std::unexpected(std::move(e).error());
	CellMap map = terrain;  // 四列 + links 只有一份真相：sidecar
	map.style = docGeometry->style;  // P4 v2：基础风格覆盖属于 doc（sidecar 无 style 段）
	auto placements = readCellMapPlacements(docRoot, map.cellCount());
	if (!placements)
		return std::unexpected(std::move(placements).error());
	map.placements = std::move(*placements);
	auto portals = readCellMapPortals(docRoot);
	if (!portals)
		return std::unexpected(std::move(portals).error());
	map.portals = std::move(*portals);
	if (auto rebuilt = rebuildPlacementColumn(map); !rebuilt)
		return std::unexpected(terrainError(fmt::format(
			"派生列重建失败：{}", std::move(rebuilt).error())));
	if (auto validated = validateCellMap(map); !validated)
		return std::unexpected(terrainError(fmt::format(
			"合并后地图校验失败：{}", std::move(validated).error())));
	return map;
}

/**
 * 自包含地形 doc 的迁移/导入入口：合并 doc 摆放 + sidecar 地形，并把 `terrain_mesh` /
 * `terrain_mesh_hash` 写进 CellMap provenance（hash 归一为小写）。合并产物经 `toLuaSource`
 * 写回后不再依赖 sidecar，运行期 `parseCellMap` 可直接读回。
 * @param docRoot 带 terrain_source 的旧式地形 doc 根表
 * @param sidecar 已解析的 sidecar（含 mesh/mesh_hash）
 * @return 自包含整图；表头/mesh_hash 形态/非法地图 = Error
 */
export std::expected<CellMap, Error> mergeTerrainDoc(const LuaTable& docRoot,
	const TerrainSidecar& sidecar) {
	if (auto shape = checkHashShape(sidecar.meshHash); !shape)
		return std::unexpected(std::move(shape).error());
	auto merged = mergeTerrainDoc(docRoot, sidecar.map);
	if (!merged)
		return std::unexpected(std::move(merged).error());
	std::string hash = sidecar.meshHash;
	std::ranges::transform(hash, hash.begin(), [](char c) {
		return (c >= 'A' && c <= 'F') ? char(c - 'A' + 'a') : c;
	});
	CellMap map = std::move(*merged);
	map.terrainMesh = sidecar.mesh;
	map.terrainMeshHash = std::move(hash);
	if (auto validated = validateCellMap(map); !validated)
		return std::unexpected(terrainError(fmt::format(
			"合并后地图校验失败：{}", std::move(validated).error())));
	return map;
}

/**
 * mesh 文件与 sidecar 声明的 `mesh_hash` 对账（小写 hex，SHA1 全文件）。
 * `meshPath` 是 **CWD 相对**（引擎运行期 CWD = `build/rgl/`），与 sidecar 里 `mesh` 键原值同口径。
 * 三种失败各自点名：形态脏（长度/字符集）、读不到文件（带 file_sha1 的原话）、哈希不符
 * （期望与实得都写出来，"换了 mesh 没重导"与"导出器算错"要靠这两个数分清）。
 */
export std::expected<void, Error> verifyTerrainMeshHash(std::string_view meshPath,
	std::string_view expectedHex) {
	if (auto e = checkHashShape(expectedHex); !e)
		return std::unexpected(std::move(e).error());
	auto actual = sha1HexOfFile(meshPath);
	if (!actual)
		return std::unexpected(std::move(actual).error());
	std::string expected{expectedHex};
	std::ranges::transform(expected, expected.begin(), [](char c) {
		return (c >= 'A' && c <= 'F') ? char(c - 'A' + 'a') : c;
	});
	if (expected == *actual)
		return {};
	return std::unexpected(terrainError(fmt::format(
		"mesh '{}' 的 SHA1 与 sidecar 不符：期望 {} 实得 {}（换了 mesh 必须重导 sidecar）",
		meshPath, expected, *actual)));
}

}  // namespace RGL
