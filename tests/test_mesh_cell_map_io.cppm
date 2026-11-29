module;
#include <doctest/doctest.h>
#include <fmt/format.h>          // 拼 Lua 字面量（GMF 头，不随 import 带进来）
#include <initializer_list>      // modules 环境坑：initializer_list 不随 import 带进来
/**
 * test_mesh_cell_map_io —— CellMap Lua wire format 的判据（rlgame，纯 CPU）。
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
 *  M3 `appendRuns` 不合并相邻同值 → 「1500² payload < 32KiB」与「拆开 run 归一化」红。
 *  M4 `toLuaSource` 把 `{}` 改成 `{:.6f}` → 「高精度 origin/scale 往返」红
 *     （0.123456789 被写成 0.123457，读回另一个 double；0.33/0.5/1.0 抓不住这条）。
 *  M5 `readVersion` 不查版本 → 「不支持的版本」红。
 *  M6 `readPlacements`/`readLinks` 不去重/不排序 → 「重复 id」「乱序 placements/links
 *     解析后按 canonical 升序」红（不排序会被 validateCellMap 的升序检查挡成解析失败）。
 *  M7 `kindFromString` 把未知串当 ramp → 「kind 闭集合」红。
 *  M8 `readHeader` 不把 level_height 缺省成 unit_meters → 「缺省层高」红。
 *  M9 `parseCellMap` 不跑 rebuild/validate → 「坏 yaw/坏 scale 也解析成功」红。
 *
 * ## 期望值出处
 * wire format = 研究文档 §2/§3 的 RLE 约定；1500² 九条等高带 ⟹ level_runs 只有 9 个 run、
 * flags/terrain 各 1 个 run，payload 必然远小于 11.25MB 原始四列（32KiB 只是 sanity 上限，
 * 不是性能指标）。
 */
export module test_mesh_cell_map_io;

import rlstd;
import lua_config;
import vkerror;  // Error / ErrorCode（模块 import 不传递传递依赖的名字）
import mesh_cell_map;
import mesh_cell_map_io;

namespace RGL {
namespace {

/** 装载 Lua 源码（语法错直接 FAIL，保证后续错误来自 CellMap 解析而非 Lua VM）。 */
LuaTable rootOf(std::string_view source) {
	auto loaded = parseLuaConfig(source, "test_mesh_cell_map_io");
	if (!loaded.has_value())
		FAIL("装载失败：" << source << " ⟹ " << loaded.error());
	return *loaded;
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
	p.interiorMap = 0;
	p.doorCell = 4;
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
    cell_map_version = 1,
    unit_meters = 0.33,
    origin_x = 0, origin_z = 0, base_y = 0,
    width = 3, height = 2,
    level_runs = { {0, 4}, {2, 2} },
    flags_runs = { {1, 6} },
    terrain_runs = { {7, 6} },
    placements = {
        { id = 1, asset = 7, x = 1, z = 0, w = 2, d = 2, level = 2, yaw = 90, scale = 1, interior = 0, door = 4 },
    },
    links = {
        { from = 4, from_level = 2, to = 5, to_level = 3, kind = "stairs" },
    },
}
)";

}  // namespace

TEST_CASE("mesh_cell_map_io：小地图往返恒等（含 placement/link）+ 两次序列化逐字节相同") {
	const CellMap original = smallMap();
	const std::string text = toLuaSource(original);
	CHECK(text.find("cell_map_version = 1") != std::string::npos);
	CHECK(text.find("level_runs = { {0, 4}, {2, 2} }") != std::string::npos);
	CHECK(text.find("flags_runs = { {1, 6} }") != std::string::npos);
	CHECK(text.find("kind = \"stairs\"") != std::string::npos);
	const CellMap parsed = parsedOrFail(text);
	CHECK(parsed == original);
	CHECK(toLuaSource(parsed) == text);  // 幂等，不随调用次数漂
	// 白名单与解析器同源，且派生列 placement 不在 wire 里。
	CHECK(std::ranges::find(kCellMapKeys, "cell_map_version") != std::end(kCellMapKeys));
	CHECK(std::ranges::find(kCellMapKeys, "placements") != std::end(kCellMapKeys));
	CHECK(std::ranges::find(kCellMapKeys, "placement") == std::end(kCellMapKeys));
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
	const std::string text = toLuaSource(map);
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
	CHECK(toLuaSource(unmerged) == toLuaSource(merged));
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
	const std::string text = toLuaSource(map);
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
    cell_map_version = 1,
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
	const std::string text = toLuaSource(map);
	const size_t id1 = text.find("id = 1,");
	const size_t id2 = text.find("id = 2,");
	CHECK(id1 != std::string::npos);
	CHECK(id2 != std::string::npos);
	CHECK(id1 < id2);
	CHECK(parsedOrFail(text) == map);
}

TEST_CASE("mesh_cell_map_io：反向 — 未知键（含顶层 placement 派生列）/嵌套未知键/缺字段") {
	expectParseError(replaced(kBaseLua, "cell_map_version = 1",
		"cell_map_version = 1, bogus = 9"), "未知键 'bogus'");
	// placement（单数）是派生列，不许出现在 wire：出现在顶层必须报错而不是忽略。
	expectParseError(replaced(kBaseLua, "cell_map_version = 1",
		"cell_map_version = 1, placement = {}"), "未知键 'placement'");
	expectParseError(replaced(kBaseLua, "id = 1, asset",
		"id = 1, bogus = 2, asset"), "placements[0] 未知键 'bogus'");
	expectParseError(replaced(kBaseLua, "asset = 7, ", ""), "placements[0].asset");
	expectParseError(replaced(kBaseLua, "unit_meters = 0.33,\n", ""), "unit_meters");
}

TEST_CASE("mesh_cell_map_io：反向 — 版本 / run 形态（count 0 / 总数不符 / 值越界 / 元素数）") {
	expectParseError(replaced(kBaseLua, "cell_map_version = 1", "cell_map_version = 2"),
		"不支持的 cell_map_version=2");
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
		"{ id = 1, asset = 7, x = 1, z = 0, w = 2, d = 2, level = 2, yaw = 90, scale = 1, interior = 0, door = 4 },",
		"{ id = 1, asset = 7, x = 1, z = 0, w = 2, d = 2, level = 2, yaw = 90, scale = 1, interior = 0, door = 4 },\n"
		"        { id = 1, asset = 7, x = 0, z = 0, w = 1, d = 1, level = 0, yaw = 0, scale = 1, interior = 0 },");
	expectParseError(duplicate, "重复 id=1");
	expectParseError(replaced(kBaseLua, "kind = \"stairs\"", "kind = \"portal\""),
		"kind='portal'");
	expectParseError(replaced(kBaseLua, "from = 4,", "from = 99,"), "from 越界");
}

}  // namespace RGL
