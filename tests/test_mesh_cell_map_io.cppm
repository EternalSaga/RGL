module;
#include <doctest/doctest.h>
#include <initializer_list>      // modules 环境坑：initializer_list 不随 import 带进来
#include <limits>                // numeric_limits（极值/NaN 测试向量）
/**
 * test_mesh_cell_map_io —— CellMap Lua wire format 的判据（kdxgame，纯 CPU）。
 *
 * ## 失效形态
 * 序列化/解析不对称的错全都不崩：未知键被静默忽略（作者以为存了断言其实没存）、
 * 相邻同值 run 不合并（同一地图两种字节，撤销比较误判）、double 被截断（读回另一个数）、
 * 派生列被写进 wire（下一版改了摆放表就漂移）。每条往返用例先钉原图、再比对逐字段相等，
 * 反向用例逐条点名错误串里的字段/下标。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 `lintKeys` 不查未知键 → 「顶层/嵌套未知键 = Error」红（含顶层 placement 派生列）。
 *  M2 `readRuns` 不核总格数 → 「run 总格数不符」红。
 *  M3 `runsValue` 不合并相邻同值 → 「1500² payload < 32KiB」与「拆开 run 归一化」红。
 *  M4 `toLuaSource` 改用 `{:.6f}` 格式化 double → 「高精度 origin/scale 往返」红
 *     （0.123456789 被写成 0.123457，读回另一个 double；0.33/0.5/1.0 抓不住这条）。
 *  M5 `readVersion` 不查版本 → 「不支持的版本」红。
 *  M6 `readPlacements`/`readLinks` 不去重/不排序 → 「重复 id」「乱序 placements/links
 *     解析后按 canonical 升序」红（不排序会被 validateCellMap 的升序检查挡成解析失败）。
 *  M7 `kindFromString` 把未知串当 ramp → 「kind 闭集合」红。
 *  M8 `readHeader` 不把 level_height 缺省成 unit_meters → 「缺省层高」红。
 *  M9 `parseCellMap` 不跑 rebuild/validate → 「坏 yaw/坏 scale 也解析成功」红。
 *  M10 `lua.data` 浮点输出不补 ".0" / 不用最短往返 → 「规范化字节 golden」或
 *      「double 向量逐位往返（-0/次正规/极值）」红（标量规则由 lua.data 单测钉住）。
 *  M11 版本检查只认"在场"不认号 → 「旧版本/未来版本点名」红（M5 的另一半）。
 *  M12 `CellMapParseLimits` 任一上限检查删掉（格数/run 数/摆放/link）→ 对应超限用例红。
 *  M13 `parseCellMapLua` 不把上限传给 VM 解析 → 「源码长度/指令预算」红。
 *  M14 `toLuaSource` 不校验非法地图（NaN/Inf/非法 kind）→ 拒绝写出用例红。
 *  M15 字段表/嵌套表白名单与 writer 漂移 → 规范化 golden 与键表计数红。
 *  M16 整数键下标查询退回线性扫描（lua_config 数组索引失效）→ 4 万 run 用例超时/红。
 *
 * ## 期望值出处
 * wire format = 研究文档 §2/§3 的 RLE 约定；1500² 九条等高带 ⟹ level_runs 只有 9 个 run、
 * flags/terrain 各 1 个 run，payload 必然远小于 11.25MB 原始四列（32KiB 只是 sanity 上限，
 * 不是性能指标）。
 */
export module test_mesh_cell_map_io;
import kdxfmt;

import kdxstd;
import lua_config;
import vkerror;  // Error / ErrorCode（模块 import 不传递传递依赖的名字）
import mesh_cell_map;
import mesh_cell_map_io;
import lua_roles_generated;

namespace Knodax {
namespace {

/** 装载 Lua 源码（语法错直接 FAIL，保证后续错误来自 CellMap 解析而非 Lua VM）。 */
LuaTable rootOf(std::string_view source) {
	auto loaded = parseLuaConfig(source, "test_mesh_cell_map_io");
	if (!loaded.has_value())
		FAIL("装载失败：" << source << " ⟹ " << loaded.error());
	return *loaded;
}

/** 序列化成功断言（失败时带完整 Error 串）。 */
std::string luaSourceOrFail(const CellMap& map) {
	auto text = toLuaSource(map);
	if (!text.has_value())
		FAIL("序列化失败：" << text.error().message);
	return *text;
}

/** 解析成功断言（失败时带完整 Error 串）。 */
CellMap parsedOrFail(std::string_view source) {
	auto parsed = parseCellMap(rootOf(source));
	if (!parsed.has_value())
		FAIL("解析失败：" << source << " ⟹ " << parsed.error().message);
	return *parsed;
}

/** 解析失败且错误串含 needle（空串不算命中）。 */
void expectParseError(std::string_view source, std::string_view needle) {
	auto parsed = parseCellMap(rootOf(source));
	REQUIRE(!parsed.has_value());
	CHECK(parsed.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(parsed.error().message.find("cell_map: ") == 0u);
	CHECK(parsed.error().message.find(needle) != std::string::npos);
}

/** 单处文本替换（失败即 FAIL，避免"反向用例其实没改到字段"的假绿）。 */
std::string replaced(std::string source, std::string_view from, std::string_view to) {
	const size_t at = source.find(from);
	if (at == std::string::npos)
		FAIL("反向用例要改的片段不存在：" << from);
	source.replace(at, from.size(), to);
	return source;
}

/** 3×2 小地图：一个 2×2 摆放 + 一条楼梯 link，四列手铺哨兵。 */
CellMap smallMap() {
	CellMap map = makeCellMap(3, 2);
	map.level.assign({0, 0, 0, 0, 2, 2});
	map.flags.assign(6, cell_flags::Walkable);
	map.terrain.assign(6, 7);
	Placement p;
	p.id = 1;
	p.asset = 7;
	p.cellX = 1;
	p.cellZ = 0;
	p.width = 2;
	p.depth = 2;
	p.level = 2;
	p.yaw = 90;
	p.scale = 1.0;
	map.placements.push_back(p);
	CellLink link;
	link.fromCell = 4;
	link.fromLevel = 2;
	link.toCell = 5;
	link.toLevel = 3;
	link.kind = LinkKind::Stairs;
	map.links.push_back(link);
	REQUIRE(rebuildPlacementColumn(map).has_value());
	return map;
}

/** 基准 wire 源码：level_runs 一段可替换，便于拆/合 run 与反向用例。 */
constexpr const char* kBaseLua = R"(
return {
    cell_map_version = 2,
    unit_meters = 0.33,
    origin_x = 0, origin_z = 0, base_y = 0,
    width = 3, height = 2,
    level_runs = { {0, 4}, {2, 2} },
    flags_runs = { {1, 6} },
    terrain_runs = { {7, 6} },
    placements = {
        { id = 1, asset = 7, x = 1, z = 0, w = 2, d = 2, level = 2, yaw = 90, scale = 1, interior = 0 },
    },
    links = {
        { from = 4, from_level = 2, to = 5, to_level = 3, kind = "stairs" },
    },
}
)";

/** v3 基底（kBaseLua 换版本号并去掉 v2 旧字段），把 portals 段插在 links 之前。 */
std::string v3WithPortals(std::string_view portalsBody) {
	std::string v3 = replaced(kBaseLua, "cell_map_version = 2", "cell_map_version = 3");
	v3 = replaced(v3, ", interior = 0", "");
	return replaced(v3, "    links = {",
		fmt::format("    portals = {{\n{}\n    }},\n    links = {{", portalsBody));
}

}  // namespace

TEST_CASE("mesh_cell_map_io：小地图往返恒等（含 placement/link）+ 两次序列化逐字节相同") {
	const CellMap original = smallMap();
	const std::string text = luaSourceOrFail(original);
	CHECK(text.find("cell_map_version = 3") != std::string::npos);
	CHECK(text.find("level_runs = {\n") != std::string::npos);
	CHECK(text.find("flags_runs = {\n") != std::string::npos);
	CHECK(text.find("kind = \"stairs\"") != std::string::npos);
	const CellMap parsed = parsedOrFail(text);
	CHECK(parsed == original);
	CHECK(luaSourceOrFail(parsed) == text);  // 幂等，不随调用次数漂
	// 白名单与解析器同源，且派生列 placement 不在 wire 里。
	CHECK(std::ranges::find(kCellMapKeys, "cell_map_version") != std::end(kCellMapKeys));
	CHECK(std::ranges::find(kCellMapKeys, "placements") != std::end(kCellMapKeys));
	CHECK(std::ranges::find(kCellMapKeys, "placement") == std::end(kCellMapKeys));
	CHECK(std::size(kPlacementKeys) == 10u);
	CHECK(std::size(kLinkKeys) == 5u);
	CHECK(std::size(kCellMapKeys) == 18u);
	CHECK(std::ranges::find(kCellMapKeys, "terrain_mesh") != std::end(kCellMapKeys));
	CHECK(std::ranges::find(kCellMapKeys, "terrain_mesh_hash") != std::end(kCellMapKeys));
}

TEST_CASE("mesh_cell_map_io：1500² 合成九带地图往返 + payload < 32KiB（sanity 上限）") {
	CellMap map = makeCellMap(1500, 1500);
	for (uint32_t z = 0; z < 1500; ++z) {
		const uint8_t band = static_cast<uint8_t>(z * 9 / 1500);  // 0..8 共 9 带
		for (uint32_t x = 0; x < 1500; ++x)
			map.level[map.index(x, z)] = band;
	}
	map.flags.assign(map.cellCount(), cell_flags::Walkable);
	map.terrain.assign(map.cellCount(), 3);
	Placement p;
	p.id = 1;
	p.cellX = 0;
	p.cellZ = 0;
	p.width = 2;
	p.depth = 2;
	map.placements.push_back(p);
	CellLink link;
	link.fromCell = 0;
	link.toCell = 1;
	link.kind = LinkKind::Ramp;
	map.links.push_back(link);
	REQUIRE(rebuildPlacementColumn(map).has_value());
	const std::string text = luaSourceOrFail(map);
	// 硬断言：payload 超限说明 RLE 没合并，继续解析这份巨量文本会把测试拖成 OOM。
	REQUIRE(text.size() < 32u * 1024u);
	const CellMap parsed = parsedOrFail(text);
	CHECK(parsed == map);
	CHECK(parsed.level[map.index(0, 1499)] == 8u);  // 最高带锚点
	CHECK(parsed.level[map.index(0, 0)] == 0u);
}

TEST_CASE("mesh_cell_map_io：相邻同值 run 拆开输入归一化到同一 CellMap") {
	const CellMap merged = parsedOrFail(kBaseLua);
	const std::string split = replaced(kBaseLua, "level_runs = { {0, 4}, {2, 2} }",
		"level_runs = { {0, 2}, {0, 2}, {2, 2} }");
	const CellMap unmerged = parsedOrFail(split);
	CHECK(unmerged == merged);
	CHECK(luaSourceOrFail(unmerged) == luaSourceOrFail(merged));
	CHECK(merged.level == std::vector<uint8_t>{0, 0, 0, 0, 2, 2});
}

TEST_CASE("mesh_cell_map_io：level_height 缺省 = unit_meters；显式值独立") {
	const CellMap implicit = parsedOrFail(kBaseLua);
	CHECK(implicit.levelHeight == implicit.unitMeters);
	CHECK(implicit.unitMeters == 0.33);
	const std::string explicitSource = replaced(kBaseLua, "unit_meters = 0.33",
		"unit_meters = 0.33, level_height = 0.5");
	const CellMap explicitMap = parsedOrFail(explicitSource);
	CHECK(explicitMap.levelHeight == 0.5);
	CHECK(explicitMap.unitMeters == 0.33);
}

TEST_CASE("mesh_cell_map_io：double 用最短往返（高精度 origin/scale 不被截断）") {
	CellMap map = smallMap();
	map.originX = 0.123456789;
	map.originZ = -2.0 / 3.0;
	map.unitMeters = 1.0 / 3.0;
	map.levelHeight = map.unitMeters;
	map.placements[0].scale = 0.123456789012345;
	const std::string text = luaSourceOrFail(map);
	// 截到 6 位（%.6f）就读回另一个 double：这条断言是「double 最短往返」的阳性锚点。
	CHECK(text.find("0.123456789") != std::string::npos);
	const CellMap parsed = parsedOrFail(text);
	CHECK(parsed.originX == map.originX);
	CHECK(parsed.originZ == map.originZ);
	CHECK(parsed.unitMeters == map.unitMeters);
	CHECK(parsed.placements[0].scale == map.placements[0].scale);
}

TEST_CASE("mesh_cell_map_io：乱序 placements/links 解析后按 canonical 升序") {
	constexpr const char* source = R"(
return {
    cell_map_version = 2,
    unit_meters = 0.33, origin_x = 0, origin_z = 0, base_y = 0,
    width = 3, height = 2,
    level_runs = { {0, 6} },
    flags_runs = { {1, 6} },
    terrain_runs = { {0, 6} },
    placements = {
        { id = 2, asset = 7, x = 0, z = 0, w = 1, d = 1, level = 0, yaw = 0, scale = 1, interior = 0 },
        { id = 1, asset = 7, x = 2, z = 0, w = 1, d = 1, level = 0, yaw = 0, scale = 1, interior = 0 },
    },
    links = {
        { from = 5, from_level = 0, to = 4, to_level = 1, kind = "stairs" },
        { from = 0, from_level = 0, to = 1, to_level = 1, kind = "ramp" },
    },
}
)";
	const CellMap map = parsedOrFail(source);
	REQUIRE(map.placements.size() == 2u);
	CHECK(map.placements[0].id == 1u);
	CHECK(map.placements[1].id == 2u);
	REQUIRE(map.links.size() == 2u);
	CHECK(map.links[0].fromCell == 0u);
	CHECK(map.links[1].fromCell == 5u);
	// 序列化按同一顺序，且规范化后的地图仍能往返。
	const std::string text = luaSourceOrFail(map);
	const size_t id1 = text.find("id = 1,");
	const size_t id2 = text.find("id = 2,");
	CHECK(id1 != std::string::npos);
	CHECK(id2 != std::string::npos);
	CHECK(id1 < id2);
	CHECK(parsedOrFail(text) == map);
}

TEST_CASE("mesh_cell_map_io：反向 — 未知键（含顶层 placement 派生列）/嵌套未知键/缺字段") {
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, bogus = 9"), "未知键 'bogus'");
	// placement（单数）是派生列，不许出现在 wire：出现在顶层必须报错而不是忽略。
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, placement = {}"), "未知键 'placement'");
	expectParseError(replaced(kBaseLua, "id = 1, asset",
		"id = 1, bogus = 2, asset"), "placements[0] 未知键 'bogus'");
	expectParseError(replaced(kBaseLua, "asset = 7, ", ""), "placements[0].asset");
	expectParseError(replaced(kBaseLua, "unit_meters = 0.33,\n", ""), "unit_meters");
}

TEST_CASE("mesh_cell_map_io：反向 — 版本 / run 形态（count 0 / 总数不符 / 值越界 / 元素数）") {
	expectParseError(replaced(kBaseLua, "cell_map_version = 2", "cell_map_version = 1"),
		"旧版本");
	expectParseError(replaced(kBaseLua, "flags_runs = { {1, 6} }",
		"flags_runs = { {1, 0} }"), "count 必须 > 0");
	expectParseError(replaced(kBaseLua, "flags_runs = { {1, 6} }",
		"flags_runs = { {1, 5} }"), "总格数 5 != width*height 6");
	expectParseError(replaced(kBaseLua, "flags_runs = { {1, 6} }",
		"flags_runs = { {256, 6} }"), "值 256 越界");
	expectParseError(replaced(kBaseLua, "flags_runs = { {1, 6} }",
		"flags_runs = { {1} }"), "必须恰好 2 个元素");
}

TEST_CASE("mesh_cell_map_io：反向 — placement 重复 id / 坏 yaw / scale=0；link 坏 kind / 越界") {
	expectParseError(replaced(kBaseLua, "scale = 1,", "scale = 0,"), "scale 必须 > 0");
	expectParseError(replaced(kBaseLua, "yaw = 90", "yaw = 45"), "yaw=45");
	const std::string duplicate = replaced(kBaseLua,
		"{ id = 1, asset = 7, x = 1, z = 0, w = 2, d = 2, level = 2, yaw = 90, scale = 1, interior = 0 },",
		"{ id = 1, asset = 7, x = 1, z = 0, w = 2, d = 2, level = 2, yaw = 90, scale = 1, interior = 0 },\n"
		"        { id = 1, asset = 7, x = 0, z = 0, w = 1, d = 1, level = 0, yaw = 0, scale = 1, interior = 0 },");
	expectParseError(duplicate, "重复 id=1");
	expectParseError(replaced(kBaseLua, "kind = \"stairs\"", "kind = \"portal\""),
		"kind='portal'");
	expectParseError(replaced(kBaseLua, "from = 4,", "from = 99,"), "from 越界");
}

TEST_CASE("mesh_cell_map_io：规范化字节契约（固定键序/缩进/浮点 .0/RLE 合并）") {
	const std::string text = luaSourceOrFail(smallMap());
	constexpr const char* kExpected = R"(--!role doc level
return {
    cell_map_version = 3,
    unit_meters = 0.33,
    level_height = 0.33,
    origin_x = 0.0,
    origin_z = 0.0,
    base_y = 0.0,
    width = 3,
    height = 2,
    level_runs = {
        {
            0,
            4,
        },
        {
            2,
            2,
        },
    },
    flags_runs = {
        {
            1,
            6,
        },
    },
    terrain_runs = {
        {
            7,
            6,
        },
    },
    placements = {
        {
            id = 1,
            asset = 7,
            x = 1,
            z = 0,
            w = 2,
            d = 2,
            level = 2,
            yaw = 90,
            scale = 1.0,
        },
    },
    links = {
        {
            from = 4,
            from_level = 2,
            to = 5,
            to_level = 3,
            kind = "stairs",
        },
    },
    portals = {},
}
)";
	CHECK(text == kExpected);
}

TEST_CASE("mesh_cell_map_io：写回保角色头且解析按 doc level 校验（错配/缺头拒绝）") {
	const CellMap map = smallMap();
	const std::string text = luaSourceOrFail(map);
	CHECK(text.starts_with("--!role doc level\n"));
	auto ok = parseCellMapLua(text, "cell_role_ok", CellMapParseLimits{}, kLuaRoleDocLevel);
	REQUIRE(ok.has_value());

	const std::string body = text.substr(text.find('\n') + 1);
	auto wrong = parseCellMapLua("--!role config scene\n" + body, "cell_role_wrong",
		CellMapParseLimits{}, kLuaRoleDocLevel);
	REQUIRE_FALSE(wrong.has_value());
	CHECK(wrong.error().message.find("config scene") != std::string::npos);
	CHECK(wrong.error().message.find("doc level") != std::string::npos);

	auto missing = parseCellMapLua("return {}\n", "cell_role_missing",
		CellMapParseLimits{}, kLuaRoleDocLevel);
	REQUIRE_FALSE(missing.has_value());
	CHECK(missing.error().message.find("missing --!role") != std::string::npos);
}

TEST_CASE("mesh_cell_map_io：double 最短往返向量（-0/次正规/极值）且逐位保留") {
	CellMap map = smallMap();
	map.originX = -0.0;
	map.originZ = std::numeric_limits<double>::denorm_min();
	map.baseY = std::numeric_limits<double>::lowest();
	map.unitMeters = std::numeric_limits<double>::min();
	map.levelHeight = std::numeric_limits<double>::max();
	map.placements[0].scale = 1.0 / 3.0;
	const std::string text = luaSourceOrFail(map);
	CHECK(text.find("origin_x = -0.0,") != std::string::npos);
	CHECK(text.find("origin_z = 5e-324,") != std::string::npos);
	CHECK(text.find("base_y = -1.7976931348623157e+308,") != std::string::npos);
	CHECK(text.find("unit_meters = 2.2250738585072014e-308,") != std::string::npos);
	CHECK(text.find("level_height = 1.7976931348623157e+308,") != std::string::npos);
	const CellMap parsed = parsedOrFail(text);
	// 逐位比：`==` 对 -0.0 与 0.0 会给 true，抓不住符号位丢失。
	const auto bits = [](double v) { return std::bit_cast<uint64_t>(v); };
	CHECK(bits(parsed.originX) == bits(map.originX));
	CHECK(bits(parsed.originZ) == bits(map.originZ));
	CHECK(bits(parsed.baseY) == bits(map.baseY));
	CHECK(bits(parsed.unitMeters) == bits(map.unitMeters));
	CHECK(bits(parsed.levelHeight) == bits(map.levelHeight));
	CHECK(bits(parsed.placements[0].scale) == bits(map.placements[0].scale));
	CHECK(luaSourceOrFail(parsed) == text);
}

TEST_CASE("mesh_cell_map_io：toLuaSource 拒绝非法地图（NaN/Inf/非法 link 枚举/派生列漂移）") {
	CellMap nanMap = smallMap();
	nanMap.originX = std::numeric_limits<double>::quiet_NaN();
	auto nanText = toLuaSource(nanMap);
	REQUIRE(!nanText.has_value());
	CHECK(nanText.error().message.find("cell_map: ") == 0u);
	CHECK(nanText.error().message.find("非有限") != std::string::npos);

	CellMap infMap = smallMap();
	infMap.placements[0].scale = std::numeric_limits<double>::infinity();
	auto infText = toLuaSource(infMap);
	REQUIRE(!infText.has_value());
	CHECK(infText.error().message.find("非有限") != std::string::npos);

	CellMap badKind = smallMap();
	badKind.links[0].kind = static_cast<LinkKind>(250);
	auto kindText = toLuaSource(badKind);
	REQUIRE(!kindText.has_value());
	CHECK(kindText.error().message.find("kind") != std::string::npos);

	CellMap drift = smallMap();
	drift.placement[0] = 0;
	auto driftText = toLuaSource(drift);
	REQUIRE(!driftText.has_value());
	CHECK(driftText.error().message.find("派生列") != std::string::npos);
}

TEST_CASE("mesh_cell_map_io：版本契约（读 v2/v3；v1 与未来版本都点名；写永远是 v3）") {
	CHECK(kCellMapVersion == 3u);
	CHECK(kOldestReadableCellMapVersion == 2u);
	const CellMap v2 = parsedOrFail(kBaseLua);  // kBaseLua 是 v2
	CHECK(v2.cellCount() == 6u);
	CHECK(luaSourceOrFail(v2).find("cell_map_version = 3") != std::string::npos);
	expectParseError(replaced(kBaseLua, "cell_map_version = 2", "cell_map_version = 0"),
		"旧版本");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2", "cell_map_version = 1"),
		"不支持的 cell_map_version=1");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2", "cell_map_version = 4"),
		"未来版本");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2", "cell_map_version = 99"),
		"未来版本");
}

TEST_CASE("mesh_cell_map_io：解析上限（格数/run 数/摆放条数/link 条数）各点名") {
	auto root = rootOf(kBaseLua);
	{
		CellMapParseLimits limits;
		limits.maxCells = 1;
		auto parsed = parseCellMapWithLimits(root, limits);
		REQUIRE(!parsed.has_value());
		CHECK(parsed.error().message.find("格数 6 超过上限 1") != std::string::npos);
	}
	{
		CellMapParseLimits limits;
		limits.maxRunsPerColumn = 1;
		auto parsed = parseCellMapWithLimits(root, limits);
		REQUIRE(!parsed.has_value());
		CHECK(parsed.error().message.find("run 数 2 超过上限 1") != std::string::npos);
	}
	{
		CellMapParseLimits limits;
		limits.maxPlacements = 0;
		auto parsed = parseCellMapWithLimits(root, limits);
		REQUIRE(!parsed.has_value());
		CHECK(parsed.error().message.find("placements 条数 1 超过上限 0") != std::string::npos);
	}
	{
		CellMapParseLimits limits;
		limits.maxLinks = 0;
		auto parsed = parseCellMapWithLimits(root, limits);
		REQUIRE(!parsed.has_value());
		CHECK(parsed.error().message.find("links 条数 1 超过上限 0") != std::string::npos);
	}
	{
		CellMapParseLimits limits;
		limits.maxPortals = 0;
		auto parsed = parseCellMapWithLimits(rootOf(v3WithPortals(
			"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\" },")),
			limits);
		REQUIRE(!parsed.has_value());
		CHECK(parsed.error().message.find("portals 条数 1 超过上限 0") != std::string::npos);
	}
}

TEST_CASE("mesh_cell_map_io：parseCellMapLua 源码字节/指令预算/语法错带 cell_map 前缀") {
	auto ok = parseCellMapLua(kBaseLua, "unit_doc");
	REQUIRE(ok.has_value());
	CHECK(*ok == smallMap());
	CellMapParseLimits tiny;
	tiny.maxSourceBytes = 8;
	auto tooBig = parseCellMapLua(kBaseLua, "unit_doc", tiny);
	REQUIRE(!tooBig.has_value());
	CHECK(tooBig.error().message.find("cell_map: ") == 0u);
	CHECK(tooBig.error().message.find("源码长度") != std::string::npos);
	CHECK(tooBig.error().message.find("超过上限") != std::string::npos);
	CellMapParseLimits tight;
	tight.maxInstructions = 1;
	auto budget = parseCellMapLua(kBaseLua, "unit_doc", tight);
	REQUIRE(!budget.has_value());
	CHECK(budget.error().message.find("cell_map: ") == 0u);
	CHECK(budget.error().message.find("指令预算") != std::string::npos);
	auto badSyntax = parseCellMapLua("return {", "bad_doc");
	REQUIRE(!badSyntax.has_value());
	CHECK(badSyntax.error().message.find("cell_map: ") == 0u);
	CHECK(badSyntax.error().message.find("bad_doc") != std::string::npos);
}

TEST_CASE("mesh_cell_map_io：地形 provenance 可选字段 + Lua 字符串转义往返") {
	CellMap map = smallMap();
	// 含引号/反斜杠/换行/回车/制表/控制字符/UTF-8：每类都由 lua.data 固定转义。
	const std::string weird = std::string{"models/terrain \"q\"\\l\n\r\t\x01中文.glb"};
	map.terrainMesh = weird;
	map.terrainMeshHash = "0123456789abcdef0123456789abcdef01234567";
	const std::string text = luaSourceOrFail(map);
	REQUIRE(text.find("terrain_mesh = \"models/terrain") != std::string::npos);
	CHECK(text.find("\\001") != std::string::npos);
	CHECK(text.find("terrain_mesh_hash = \"0123456789abcdef0123456789abcdef01234567\",")
		!= std::string::npos);
	const CellMap parsed = parsedOrFail(text);
	CHECK(parsed == map);
	CHECK(parsed.terrainMesh == weird);
	CHECK(luaSourceOrFail(parsed) == text);
	// 大写 hash 输入被规范化成小写；重序列化逐字节等于规范文本。
	const std::string upper = replaced(text, "0123456789abcdef",
		"0123456789ABCDEF");
	const CellMap upperParsed = parsedOrFail(upper);
	CHECK(upperParsed.terrainMeshHash == map.terrainMeshHash);
	CHECK(luaSourceOrFail(upperParsed) == text);
	// 反向：只写一半、空 mesh、长度/字符集脏各自点名。
	expectParseError(replaced(text,
		"    terrain_mesh_hash = \"0123456789abcdef0123456789abcdef01234567\",\n", ""),
		"成对出现");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, terrain_mesh = \"\", terrain_mesh_hash = "
		"\"0123456789abcdef0123456789abcdef01234567\""), "非空字符串");
	expectParseError(replaced(text,
		"terrain_mesh_hash = \"0123456789abcdef0123456789abcdef01234567\"",
		"terrain_mesh_hash = \"0123\""), "不是 40 位十六进制");
	expectParseError(replaced(text,
		"terrain_mesh_hash = \"0123456789abcdef0123456789abcdef01234567\"",
		"terrain_mesh_hash = \"0123456789abcdef0123456789abcdef0123456z\""),
		"不是十六进制串");
	// validateCellMap 自身也守成对/小写（代码构造的 map 经 toLuaSource 也会被拒）。
	CellMap half = smallMap();
	half.terrainMesh = "models/terrain.glb";
	auto rejected = toLuaSource(half);
	REQUIRE(!rejected.has_value());
	CHECK(rejected.error().message.find("成对出现") != std::string::npos);
}

TEST_CASE("mesh_cell_map_io：最坏交替图（200×200 = 4 万 run）解析保持线性") {
	constexpr uint32_t kSide = 200;
	constexpr size_t kCells = static_cast<size_t>(kSide) * kSide;
	std::string source = "return {\n"
		"    cell_map_version = 2,\n"
		"    unit_meters = 0.33,\n"
		"    origin_x = 0, origin_z = 0, base_y = 0,\n"
		"    width = 200, height = 200,\n"
		"    level_runs = {";
	source.reserve(source.size() + kCells * 10);
	for (size_t i = 0; i < kCells; ++i) {
		if (i > 0) source += ", ";
		source += (i % 2 == 0 ? "{0, 1}" : "{1, 1}");
	}
	source += " },\n"
		"    flags_runs = { {1, 40000} },\n"
		"    terrain_runs = { {0, 40000} },\n"
		"    placements = {},\n"
		"    links = {},\n"
		"}\n";
	const CellMap map = parsedOrFail(source);
	REQUIRE(map.level.size() == kCells);
	CHECK(map.level[0] == 0u);
	CHECK(map.level[1] == 1u);
	CHECK(map.level[kCells - 1] == 1u);
	CHECK(map.flags == std::vector<uint8_t>(kCells, 1u));
}


TEST_CASE("mesh_cell_map_io：style 可选段全字段往返 + 规范化键序（v2）") {
	CellMap map = smallMap();
	CellMapStyle style;
	style.environmentHdr = "env/noon.hdr";
	style.environmentHdrSize = 1024;
	style.environmentIntensity = 0.75;
	style.lightDirection = std::array<double, 3>{0.3, -1.0, 0.25};
	style.lightColor = std::array<double, 3>{1.0, 0.95, 0.9};
	style.lightIntensity = 3.5;
	style.lightAmbient = std::array<double, 3>{0.03, 0.03, 0.035};
	style.exposure = 1.2;
	style.aoStrength = 0.5;
	style.cutawayEnabled = true;
	style.cutawayAuto = true;
	style.cutawayHiddenGroups = std::vector<std::string>{"ceiling", "wall_n"};
	map.style = style;
	const std::string text = luaSourceOrFail(map);
	CHECK(text.find("    style = {\n") != std::string::npos);
	CHECK(text.find("hdr = \"env/noon.hdr\"") != std::string::npos);
	CHECK(text.find("hdr_size = 1024,") != std::string::npos);
	CHECK(text.find("direction = {") != std::string::npos);
	CHECK(text.find("x = 0.3,") != std::string::npos);
	CHECK(text.find("y = -1.0,") != std::string::npos);
	CHECK(text.find("z = 0.25,") != std::string::npos);
	CHECK(text.find("\"ceiling\",\n                \"wall_n\",") != std::string::npos);
	const CellMap parsed = parsedOrFail(text);
	CHECK(parsed == map);
	REQUIRE(parsed.style.has_value());
	CHECK(luaSourceOrFail(parsed) == text);
	CHECK(text.find("cell_map_version = 3") != std::string::npos);
}

TEST_CASE("mesh_cell_map_io：style 缺省 = 不覆盖；空格/未知键/非法值分别点名") {
	const CellMap bare = parsedOrFail(kBaseLua);
	CHECK_FALSE(bare.style.has_value());
	CHECK(luaSourceOrFail(bare).find("style =") == std::string::npos);
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = {}"), "style 段不能为空");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { bogus = 1 }"), "style 未知键 'bogus'");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { environment = { hdr_size = 1000 } }"),
		"2 的幂");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { exposure = 0 }"), "style.exposure");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { ao = { strength = 1.5 } }"), "style.ao.strength");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { light = { direction = { x = 0, y = 0, z = 0 } } }"),
		"不能为零向量");
	const std::string unsorted = replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { cutaway = { hidden_groups = { \"wall_n\", \"ceiling\" } } }");
	const CellMap sortedMap = parsedOrFail(unsorted);
	REQUIRE(sortedMap.style.has_value());
	REQUIRE(sortedMap.style->cutawayHiddenGroups.has_value());
	CHECK((*sortedMap.style->cutawayHiddenGroups)[0] == "ceiling");
	CHECK(luaSourceOrFail(sortedMap).find("\"ceiling\",\n                \"wall_n\",")
		!= std::string::npos);
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { cutaway = { hidden_groups = { \"ceiling\", \"ceiling\" } } }"),
		"重复 'ceiling'");
	CellMap bad = smallMap();
	CellMapStyle invalid;
	invalid.lightColor = std::array<double, 3>{-1.0, 0.0, 0.0};
	bad.style = invalid;
	auto rejected = toLuaSource(bad);
	REQUIRE(!rejected.has_value());
	CHECK(rejected.error().message.find("style.light.color") != std::string::npos);
}

TEST_CASE("mesh_cell_map_io：v2 旧 placement 字段（interior=0/缺省收；非零与 door 拒并指向 portals；v3 退役）") {
	// kBaseLua = v2 + interior = 0：旧 qa doc 形态继续可读。
	REQUIRE(parsedOrFail(kBaseLua).placements.size() == 1u);
	REQUIRE(parsedOrFail(replaced(kBaseLua, ", interior = 0", "")).placements.size() == 1u);
	expectParseError(replaced(kBaseLua, "interior = 0", "interior = 3"), "portals");
	expectParseError(replaced(kBaseLua, "interior = 0", "interior = 0, door = 4"), "portals");
	const std::string v3 = replaced(kBaseLua, "cell_map_version = 2", "cell_map_version = 3");
	expectParseError(v3, "v2 旧字段");
	expectParseError(replaced(v3, "interior = 0", "door = 4"), "v2 旧字段");
	// v2 不允许 portals 键（该段从 v3 才有）。
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, portals = {}"), "从 v3 才有");
}

TEST_CASE("mesh_cell_map_io：script 反向（非字符串/绝对路径/非 .lua/.. 各点名 placement 下标）") {
	expectParseError(replaced(kBaseLua, ", interior = 0", ", script = 3"),
		"placements[0].script 必须是字符串");
	expectParseError(replaced(kBaseLua, ", interior = 0", ", script = \"/abs/x.lua\""),
		"placements[0].script 非法");
	expectParseError(replaced(kBaseLua, ", interior = 0", ", script = \"data/scripts/x.txt\""),
		".lua");
	expectParseError(replaced(kBaseLua, ", interior = 0",
		", script = \"data/scripts/../x.lua\""), "'..'");
}

TEST_CASE("mesh_cell_map_io：portal 反向（重复 id/越界/层号/trigger/半径/场景/spawn/camera_mode/未知键）") {
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\" },\n"
		"        { id = 1, cell = { x = 1, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\" },"),
		"portals 重复 id=1");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 9, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\" },"),
		"越界");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 3, trigger = \"interact\", radius_m = 1, target_scene = \"village\" },"),
		"层号");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"enter\", radius_m = 1, target_scene = \"village\" },"),
		"trigger");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 0, target_scene = \"village\" },"),
		"radius_m");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 0/0, target_scene = \"village\" },"),
		"radius_m");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"\" },"),
		"target_scene");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"a/b\" },"),
		"路径分隔符");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\", spawn = { position = { x = 0/0, y = 0, z = 0 } } },"),
		"有限");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\", spawn = { camera_mode = \"orbit\" } },"),
		"camera_mode");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\", spawn = {} },"),
		"不能为空表");
	expectParseError(v3WithPortals(
		"        { id = 1, bogus = 2, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\" },"),
		"portals[0] 未知键 'bogus'");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0, y = 1 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\" },"),
		"portals[0].cell 未知键 'y'");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\", spawn = { bogus = 1 } },"),
		"portals[0].spawn 未知键 'bogus'");
	expectParseError(v3WithPortals(
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1, target_scene = \"village\", spawn = { position = { x = 0, y = 0, w = 1 } } },"),
		"portals[0].spawn.position 未知键 'w'");
}

TEST_CASE("mesh_cell_map_io：style.camera 反向（空段/坏 mode/空 follow/负距离/NaN/未知键）") {
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { camera = {} }"), "style.camera 不能为空表");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { camera = { mode = \"orbit\" } }"), "style.camera.mode");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { camera = { follow = {} } }"),
		"style.camera.follow 不能为空表");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { camera = { follow = { distance = -1 } } }"),
		"distance");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { camera = { follow = { height = 0/0 } } }"),
		"有限");
	expectParseError(replaced(kBaseLua, "cell_map_version = 2",
		"cell_map_version = 2, style = { camera = { bogus = 1 } }"),
		"style.camera 未知键 'bogus'");
}

TEST_CASE("mesh_cell_map_io：v3 canonical 往返（portals + placement.script + style.camera）") {
	CellMap map = smallMap();
	map.placements[0].script = "data/scripts/chest.lua";
	CellMapStyle style;
	style.camera = CellMapCameraOverride{
		.mode = "fps",
		.follow = CellMapFollowCamera{.enabled = true, .height = 2.0, .distance = 4.0,
			.yaw = 0.5, .pitch = -0.25, .rotate = false}};
	map.style = style;
	Portal portal;
	portal.id = 1;
	portal.cellX = 2;
	portal.cellZ = 1;
	portal.level = 2;  // smallMap 在 (2,1) 的 level = 2
	portal.radiusM = 1.5;
	portal.targetScene = "village_exterior";
	portal.spawn.position = std::array<double, 3>{-0.65, 1.7, 2.5};
	portal.spawn.target = std::array<double, 3>{-0.65, 1.5, 0.0};
	portal.spawn.cameraMode = "fps";
	map.portals.push_back(portal);
	const std::string text = luaSourceOrFail(map);
	CHECK(text.find("script = \"data/scripts/chest.lua\"") != std::string::npos);
	CHECK(text.find("trigger = \"interact\",") != std::string::npos);
	CHECK(text.find("radius_m = 1.5,") != std::string::npos);
	CHECK(text.find("target_scene = \"village_exterior\",") != std::string::npos);
	CHECK(text.find("camera_mode = \"fps\",") != std::string::npos);
	CHECK(text.find(
		"        camera = {\n            mode = \"fps\",\n            follow = {\n"
		"                enabled = true,\n                height = 2.0,\n"
		"                distance = 4.0,\n                yaw = 0.5,\n"
		"                pitch = -0.25,\n                rotate = false,\n"
		"            },\n        },") != std::string::npos);
	const CellMap parsed = parsedOrFail(text);
	CHECK(parsed == map);
	CHECK(luaSourceOrFail(parsed) == text);  // 两次序列化逐字节相同
}

}  // namespace Knodax
