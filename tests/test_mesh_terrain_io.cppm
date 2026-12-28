module;
#include <doctest/doctest.h>
#include <fmt/format.h>          // 拼 Lua 字面量（GMF 头，不随 import 带进来）
#include <filesystem>            // 临时 mesh 落盘（AGENTS.md GMF 例外清单成员；modules 不靠传递 include）
#include <fstream>               // std::ofstream（同上）
#include <initializer_list>      // modules 环境坑：initializer_list 不随 import 带进来
/**
 * test_mesh_terrain_io —— 地形 sidecar 导入（`mesh_terrain_io`）+ SHA1 出口（`file_sha1`）的判据。
 *
 * ## 失效形态（本文件存在的理由）
 * 一份地形两份文件，最贵的错不是"读不出来"，是**读出来一张看着对的错图**：
 *  - sidecar 少了 `links` 却被当成"这张图没有拓扑"收下 → 画面有楼梯、规则里不能上下楼；
 *  - doc 与 sidecar 的表头各说一半 → 摆放落在错的格上而 mesh 还在原地（只有逐字段对账能发现）；
 *  - 换了 mesh 没重导 sidecar → 视觉与格子差半层，任何"看起来对齐"的截图都抓不住；
 *  - doc 里也写了一份列/links → 两份真相，改哪边都不对。
 * 每条都在这里既有一条"正解析拿到什么"的锚，也有一条"该拒的输入被拒 + 错误串点名"的反例。
 *
 * ## 阳性锚点纪律（每条先问：代码从未生效，这条会绿吗）
 *  - 「sidecar 正解析」把四列**逐格**比到手铺期望值（不是 size、不是"非空"），
 *    并把 mesh/mesh_hash 两个字符串逐值比到（只比"非空"的话，读错键也会绿）。
 *  - 「空 links 表 = 收」与「缺 links 键 = 拒」成对：少一条就分不清"必填"是查键还是查内容。
 *  - 「表头对账」七个字段**逐个**改（含 level_height 的缺省半边），
 *    只改一个字段的话，其余六个比较被删掉也照样绿（`kdx-test-discipline`「对称判据的每半边」）。
 *  - 「哈希对账」的期望值来自 `python3 hashlib` 与 coreutils `sha1sum`（外部实现，不抄被测码）。
 *  - 派生列/列来源：先断言 sidecar 与 doc 的列值**不同**，再断言合并结果等于 sidecar 的
 *    —— 否则"两边都全零"也能绿（铺哨兵再回读）。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 `requireLinksKey` 的"键必须在场"去掉（改成只看数组）→「缺 links 键 = 拒」红。
 *  M2 `requiredText` 把空串当合法值 / 不查缺失 →「缺 mesh / 空 mesh_hash」两条红。
 *  M3 `readTerrainVersion` 不查值（只查在场）→「terrain_version=2」红；
 *     与「只有 cell_map_version 的表被当 sidecar 收」也红（键名不互认这条判据）。
 *  M4 `rejectTerrainColumnsInDoc` 的循环整体去掉 →「doc 带 level_runs / links 被拒」红。
 *  M5 `compareHeaders` 少比一个字段，或把 `==` 弱化成"只比尺寸" →
 *     对应那一条表头失配用例红（七条各钉一个字段，缺哪条红哪条）。
 *  M6 `verifyTerrainMeshHash` 的比对改成恒真（`expected == *actual` → `|| true`）→
 *     「哈希不符被拒」红；不查文件存在 →「mesh 文件不存在被拒」红。
 *  M7 `parseCellMap` 的 terrain_source 拒去掉 → 两条红：「terrain_source doc 被普通路径拒」
 *     （错误串退化成"缺 level_runs"，读者会当成笔误）与「列齐全的 doc 夹带 terrain_source」
 *     （那种输入会被**解析成功**并当普通地图发布 = 走错路径没人报）。
 *  M8 `sha1Finish` 的填充写错（`while (buffered != 56)` → `while (buffered < 56)`）→
 *     56 字节那条已知答案红（跨块填充只有这一条路径是对的）。
 *  M9 `sha1HexOfFile` 的分块循环漏掉最后一段（`got > 0` 改成 `got == chunk.size()`）→
 *     「文件与整串同 hex」那条 64KiB+7 的锚红（小文件两条都绿，钉不住流式路径）。
 *
 * ## 期望值出处
 *  - SHA1 向量：FIPS 180-1 / RFC 3174 公开向量，本机用 `python3 hashlib` + `sha1sum` 各算一遍对账。
 *  - 32×32 真实形态：逐字取自 /home/robin/program/goldensun_assets/export/terrain.kdx.lua
 *    （导出器产出的第一份真 sidecar）；四列的 64/1049/355 三个和由 `python3` 独立展开算出。
 *  - 小图哨兵值：手推（run 展开 + `index = z*width+x`），不跑被测代码取数。
 */
export module test_mesh_terrain_io;

import kdxstd;
import lua_config;
import vkerror;  // Error / ErrorCode（模块 import 不传递传递依赖的名字）
import mesh_cell_map;
import mesh_cell_map_io;
import mesh_terrain_io;
import file_sha1;

namespace Knodax {
namespace {

/** 装载 Lua 源码（语法错直接 FAIL，保证后续错误来自解析而非 Lua VM）。 */
LuaTable rootOf(std::string_view source) {
	auto loaded = parseLuaConfig(source, "test_mesh_terrain_io");
	if (!loaded.has_value())
		FAIL("装载失败：" << source << " ⟹ " << loaded.error());
	return *loaded;
}

/** Error 的 message 是否含子串（可归因断言）。 */
bool msgHas(const Error& error, std::string_view needle) {
	return error.message.find(std::string(needle)) != std::string::npos;
}

/** 单处文本替换（失败即 FAIL，避免"反向用例其实没改到字段"的假绿）。 */
std::string replaced(std::string source, std::string_view from, std::string_view to) {
	const size_t at = source.find(from);
	if (at == std::string::npos)
		FAIL("反向用例要改的片段不存在：" << from);
	source.replace(at, from.size(), to);
	return source;
}

/** 一列的和（独立于被测码的聚合量；`std::accumulate` 需要 <numeric>，kdxstd 不收，这里手写循环）。 */
size_t columnSum(const std::vector<uint8_t>& column) {
	size_t sum = 0;
	for (const uint8_t value : column)
		sum += value;
	return sum;
}

/** 临时文件（构造写盘、析构删除）；tag 全局唯一 = 用例之间不踩同一路径。 */
class TempFile {
  public:
	TempFile(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_w2_" + std::string(tag) + ".glb")) {
		std::ofstream out(path_, std::ios::binary);
		out << body;
	}
	TempFile(const TempFile&) = delete;
	TempFile& operator=(const TempFile&) = delete;
	~TempFile() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** "abc" 的 SHA1（外部实现算出来的，见文件头"期望值出处"）。 */
constexpr const char* kSha1Abc = "a9993e364706816aba3e25717850c26c9cd0d89d";

/**
 * 基准 sidecar：3×2 = 6 格，四列各带一段哨兵（level 有 2、flags 全 1、terrain 全 7），
 * links 故意**乱序**给（钉排序规范化），无摆放。
 */
constexpr const char* kSidecar = R"(
return {
    terrain_version = 1,
    mesh = "models/w2_terrain.glb",
    mesh_hash = "a9993e364706816aba3e25717850c26c9cd0d89d",
    unit_meters = 0.5,
    level_height = 0.5,
    origin_x = -8.0, origin_z = -8.0, base_y = 0.0,
    width = 3, height = 2,
    level_runs = { {0, 4}, {2, 2} },
    flags_runs = { {1, 6} },
    terrain_runs = { {7, 6} },
    links = {
        { from = 5, from_level = 2, to = 4, to_level = 3, kind = "ladder" },
        { from = 0, from_level = 0, to = 1, to_level = 1, kind = "stairs" },
    },
}
)";

/** 与 kSidecar 表头逐字段相同的 doc（摆放是它唯一的地形事实来源）。 */
constexpr const char* kDoc = R"(
return {
    cell_map_version = 2,
    terrain_source = "w2_terrain.kdx.lua",
    unit_meters = 0.5,
    level_height = 0.5,
    origin_x = -8.0, origin_z = -8.0, base_y = 0.0,
    width = 3, height = 2,
    placements = {
        { id = 2, asset = 5, x = 2, z = 1, w = 1, d = 1, level = 2, yaw = 0, scale = 1.0, interior = 0 },
        { id = 1, asset = 2, x = 0, z = 0, w = 2, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
    },
}
)";

/** 一张**列齐全、没有 links、没有 terrain_source** 的普通 cell_map doc（对照两种格式的缺省口径）。 */
constexpr const char* kDocNoLinks = R"(
return {
    cell_map_version = 2,
    unit_meters = 0.5, level_height = 0.5,
    origin_x = -8.0, origin_z = -8.0, base_y = 0.0,
    width = 3, height = 2,
    level_runs = { {0, 4}, {2, 2} },
    flags_runs = { {1, 6} },
    terrain_runs = { {7, 6} },
}
)";

/** 序列化成功（失败时把完整 Error 串摊出来）。 */
std::string luaSourceOrFail(const CellMap& map) {
	auto text = toLuaSource(map);
	if (!text.has_value())
		FAIL("序列化失败：" << text.error().message);
	return *text;
}

/** 解析 sidecar 成功（失败时把完整 Error 串摊出来，否则红得没法归因）。 */
TerrainSidecar sidecarOrFail(std::string_view source) {
	auto parsed = parseTerrainSidecar(rootOf(source));
	if (!parsed.has_value())
		FAIL("sidecar 解析失败：" << parsed.error().message);
	return *parsed;
}

/** 解析 sidecar 失败且错误串点名 needle（不匹配时把实际全文摊出来）。 */
void expectSidecarError(std::string_view source, std::string_view needle) {
	auto parsed = parseTerrainSidecar(rootOf(source));
	REQUIRE(!parsed.has_value());
	CHECK(parsed.error().code == ErrorCode::ConfigLoadFailed);
	if (!msgHas(parsed.error(), needle))
		FAIL("错误串没点名 '" << needle << "'，实际：" << parsed.error().message);
}

/** 合并成功（doc 根表 + 已解析的 sidecar 图）。 */
CellMap mergeOrFail(std::string_view docSource, const CellMap& terrain) {
	auto merged = mergeTerrainDoc(rootOf(docSource), terrain);
	if (!merged.has_value())
		FAIL("合并失败：" << merged.error().message);
	return *merged;
}

/** 合并失败且错误串点名 needle（不匹配时把实际全文摊出来）。 */
void expectMergeError(std::string_view docSource, const CellMap& terrain,
	std::string_view needle) {
	auto merged = mergeTerrainDoc(rootOf(docSource), terrain);
	REQUIRE(!merged.has_value());
	CHECK(merged.error().code == ErrorCode::ConfigLoadFailed);
	if (!msgHas(merged.error(), needle))
		FAIL("错误串没点名 '" << needle << "'，实际：" << merged.error().message);
}

}  // namespace

TEST_CASE("mesh_terrain_io：sidecar 正解析——四列逐格、links 规范化、mesh 身份逐值") {
	const TerrainSidecar sidecar = sidecarOrFail(kSidecar);
	CHECK(sidecar.mesh == "models/w2_terrain.glb");
	CHECK(sidecar.meshHash == kSha1Abc);  // 读错键（比如读成 mesh）也会绿于"非空"，所以逐值比
	const CellMap& map = sidecar.map;
	CHECK(map.width == 3u);
	CHECK(map.height == 2u);
	CHECK(map.unitMeters == 0.5);
	CHECK(map.levelHeight == 0.5);
	CHECK(map.originX == -8.0);
	CHECK(map.originZ == -8.0);
	CHECK(map.baseY == 0.0);
	// 四列逐格（手推：level = 0,0,0,0,2,2；flags 全 1；terrain 全 7）
	CHECK(map.level == std::vector<uint8_t>{0, 0, 0, 0, 2, 2});
	CHECK(map.flags == std::vector<uint8_t>{1, 1, 1, 1, 1, 1});
	CHECK(map.terrain == std::vector<uint8_t>{7, 7, 7, 7, 7, 7});
	CHECK(map.placement == std::vector<uint16_t>(6, kNoPlacement));  // 派生列已重建，不是空 vector
	CHECK(map.placements.empty());  // sidecar 没有摆放表
	REQUIRE(map.links.size() == 2u);
	// 输入是 5→4 在前，解析后按 (from,from_level,to,to_level,kind) 升序
	CHECK(map.links[0].fromCell == 0u);
	CHECK(map.links[0].toCell == 1u);
	CHECK(map.links[0].toLevel == 1u);
	CHECK(map.links[0].kind == LinkKind::Stairs);
	CHECK(map.links[1].fromCell == 5u);
	CHECK(map.links[1].kind == LinkKind::Ladder);
}

TEST_CASE("mesh_terrain_io：sidecar 的列/links 与 cell_map wire format 同构（toLuaSource 往返）") {
	const CellMap terrain = sidecarOrFail(kSidecar).map;
	// 共享读取器的意义：sidecar 的图序列化后能当普通 doc 读回来，逐字段相等（同一条方言）。
	const std::string text = luaSourceOrFail(terrain);
	auto roundTrip = parseCellMap(rootOf(text));
	REQUIRE(roundTrip.has_value());
	CHECK(roundTrip->level == terrain.level);
	CHECK(roundTrip->flags == terrain.flags);
	CHECK(roundTrip->terrain == terrain.terrain);
	CHECK(roundTrip->links == terrain.links);
	CHECK(roundTrip->unitMeters == terrain.unitMeters);
	CHECK(roundTrip->placements.empty());
}

TEST_CASE("mesh_terrain_io：links 键必填（缺键拒 / 空表收）——两种格式口径刻意不同") {
	// 缺键：研究文档 §5「没有 links 的 sidecar = 导入失败」
	expectSidecarError(replaced(kSidecar, R"(    links = {
        { from = 5, from_level = 2, to = 4, to_level = 3, kind = "ladder" },
        { from = 0, from_level = 0, to = 1, to_level = 1, kind = "stairs" },
    },
)", ""), "'links' 缺失");
	// 空表 = 作者确认过没有拓扑 ⟹ 合法（阳性锚点：如果必填检查其实是"非空数组"，这条会红）
	const TerrainSidecar empty = sidecarOrFail(replaced(kSidecar,
		R"(    links = {
        { from = 5, from_level = 2, to = 4, to_level = 3, kind = "ladder" },
        { from = 0, from_level = 0, to = 1, to_level = 1, kind = "stairs" },
    },)", "    links = {},"));
	CHECK(empty.map.links.empty());
	CHECK(empty.map.level.size() == 6u);
	// 对照半边：cell_map doc 那边 links 仍可缺省（会话每帧重发整图，缺键 = 手滑，
	// 由 validateCellMap 兜）。这条用**另一张源**（kDocNoLinks，见文件上方），不从 kSidecar 改：
	// sidecar 的 mesh/mesh_hash 对 cell_map 白名单是未知键，改出来红的是 lint 不是缺省口径。
	auto asCellMap = parseCellMap(rootOf(kDocNoLinks));
	REQUIRE(asCellMap.has_value());
	CHECK(asCellMap->links.empty());
	CHECK(asCellMap->level == std::vector<uint8_t>{0, 0, 0, 0, 2, 2});
}

TEST_CASE("mesh_terrain_io：反向 — mesh / mesh_hash / terrain_version / 未知键 各点名其键") {
	expectSidecarError(replaced(kSidecar, R"(    mesh = "models/w2_terrain.glb",
)", ""), "'mesh' 缺失");
	expectSidecarError(replaced(kSidecar, R"(    mesh_hash = "a9993e364706816aba3e25717850c26c9cd0d89d",
)", ""), "'mesh_hash' 缺失");
	expectSidecarError(replaced(kSidecar, "mesh = \"models/w2_terrain.glb\"", "mesh = \"\""),
		"'mesh' 是空字符串");
	expectSidecarError(replaced(kSidecar, "mesh_hash = \"a9993e364706816aba3e25717850c26c9cd0d89d\"",
		"mesh_hash = 7"), "'mesh_hash' 不是字符串");
	expectSidecarError(replaced(kSidecar, "terrain_version = 1", "terrain_version = 2"),
		"不支持的 terrain_version=2");
	expectSidecarError(replaced(kSidecar, "    terrain_version = 1,\n", ""),
		"'terrain_version' 缺失");
	// 两种格式的 version 键不互认：把 cell_map 的版本键写进 sidecar ⟹ sidecar 的 lint 先拒
	expectSidecarError(replaced(kSidecar, "terrain_version = 1", "cell_map_version = 2"),
		"未知键 'cell_map_version'");
	// 白名单差异本身就是契约：摆放属于 doc，出现在 sidecar 里必须拒（不是"读不到就忽略"）
	expectSidecarError(replaced(kSidecar, "    width = 3, height = 2,",
		"    width = 3, height = 2,\n    placements = {},"), "未知键 'placements'");
	expectSidecarError(replaced(kSidecar, "    width = 3, height = 2,",
		"    width = 3, height = 2,\n    bogus = 9,"), "未知键 'bogus'");
	// 白名单两两不同（同一张表共用 = 两个格式的 lint 已经分叉）
	CHECK(std::size(kTerrainSidecarKeys) == 14u);
	CHECK(std::ranges::find(kTerrainSidecarKeys, "mesh") != std::end(kTerrainSidecarKeys));
	CHECK(std::ranges::find(kTerrainSidecarKeys, "placements") == std::end(kTerrainSidecarKeys));
	CHECK(std::size(kCellMapKeys) == 18u);
	CHECK(std::ranges::find(kCellMapKeys, "terrain_source") != std::end(kCellMapKeys));
	CHECK(std::ranges::find(kCellMapKeys, "terrain_mesh") != std::end(kCellMapKeys));
	CHECK(std::ranges::find(kCellMapKeys, "terrain_mesh_hash") != std::end(kCellMapKeys));
	CHECK(std::ranges::find(kCellMapKeys, "mesh_hash") == std::end(kCellMapKeys));
}

TEST_CASE("mesh_terrain_io：反向 — RLE 长度 / 值越界 / link 端点越界（共享读取器那段）") {
	expectSidecarError(replaced(kSidecar, "level_runs = { {0, 4}, {2, 2} }",
		"level_runs = { {0, 4}, {2, 3} }"), "累计格数 7 超过 width*height 6");
	expectSidecarError(replaced(kSidecar, "flags_runs = { {1, 6} }", "flags_runs = { {1, 5} }"),
		"总格数 5 != width*height 6");
	expectSidecarError(replaced(kSidecar, "terrain_runs = { {7, 6} }", "terrain_runs = { {7, 6}, {7, 1} }"),
		"累计格数 7 超过 width*height 6");
	expectSidecarError(replaced(kSidecar, "terrain_runs = { {7, 6} }", "terrain_runs = { {256, 6} }"),
		"值 256 越界");
	// 端点越界由共享 links 读取器点名下标（sidecar 与 doc 同一条实现、同一个措辞）
	expectSidecarError(replaced(kSidecar, "from = 5,", "from = 99,"), "links[0].from 越界");
}

TEST_CASE("mesh_terrain_io：mergeTerrainDoc 表头对账——七个字段逐个改，点名字段与两边的值") {
	const CellMap terrain = sidecarOrFail(kSidecar).map;
	// 先钉住"本来完全一致"（否则下面七条可能全都因为同一个前置错误而假红）
	REQUIRE(mergeTerrainDoc(rootOf(kDoc), terrain).has_value());
	struct Case { const char* from; const char* to; const char* field; };
	const Case cases[]{
		{"width = 3, height = 2,", "width = 4, height = 2,", "width"},
		{"width = 3, height = 2,", "width = 3, height = 4,", "height"},
		{"unit_meters = 0.5", "unit_meters = 0.75", "unit_meters"},
		{"level_height = 0.5", "level_height = 1.5", "level_height"},
		{"origin_x = -8.0", "origin_x = -7.5", "origin_x"},
		{"origin_z = -8.0", "origin_z = -9.0", "origin_z"},
		{"base_y = 0.0", "base_y = 0.5", "base_y"},
	};
	for (const Case& item : cases) {
		const std::string mutated = replaced(kDoc, item.from, item.to);
		auto merged = mergeTerrainDoc(rootOf(mutated), terrain);
		REQUIRE(merged.has_value() == false);
		CHECK(msgHas(merged.error(), item.field));
		CHECK(msgHas(merged.error(), "不一致"));
	}
	// level_height 的缺省半边：doc 不写 level_height ⟹ 缺省成 unit_meters = 0.5 = sidecar 的值
	// （若两边的缺省规则分叉，这条会红成"level_height 不一致"）
	REQUIRE(mergeTerrainDoc(rootOf(replaced(kDoc, "    level_height = 0.5,\n", "")),
		terrain).has_value());
	// 缺省值与 sidecar 真不同时也必须点名（哨兵：sidecar 层高 1.5，doc 缺省成 0.5）
	CellMap tall = terrain;
	tall.levelHeight = 1.5;
	expectMergeError(replaced(kDoc, "    level_height = 0.5,\n", ""), tall, "level_height");
}

TEST_CASE("mesh_terrain_io：mergeTerrainDoc 反向 — doc 带列/links 任一键 = 两份真相，拒") {
	const CellMap terrain = sidecarOrFail(kSidecar).map;
	const std::string withColumns = replaced(kDoc, "    placements = {",
		"    level_runs = { {0, 6} },\n    placements = {");
	expectMergeError(withColumns, terrain, "level_runs");
	for (std::string_view key : {"flags_runs", "terrain_runs", "links"}) {
		const std::string doc = replaced(kDoc, "    placements = {",
			fmt::format("    {} = {{ {{1, 1}} }},\n    placements = {{", key));
		expectMergeError(doc, terrain, key);
	}
	// 摆放越界（doc 侧的摆放落在 sidecar 的 3×2 之外）⟹ 合并后校验点名
	expectMergeError(replaced(kDoc, "x = 2, z = 1", "x = 9, z = 1"), terrain, "越界");
	// doc 缺 terrain_source ⟹ 不是地形 doc（普通 doc 该走 parseCellMap）
	expectMergeError(replaced(kDoc, "    terrain_source = \"w2_terrain.kdx.lua\",\n", ""),
		terrain, "terrain_source");
	// 脏值（空串）也被 readTerrainSource 的同一份判据点名
	expectMergeError(replaced(kDoc, "terrain_source = \"w2_terrain.kdx.lua\"",
		"terrain_source = \"\""), terrain, "非空字符串");
	// doc 的未知键仍拒（复用 cell_map 白名单，不是另一套 lint）
	expectMergeError(replaced(kDoc, "    width = 3, height = 2,", "    width = 3, height = 2,\n    bogus = 1,"),
		terrain, "未知键 'bogus'");
	// doc 版本不对也点名（版本键仍归各自格式，只是这条走 cell_map 的判据；v2/v3 都可读）
	expectMergeError(replaced(kDoc, "cell_map_version = 2", "cell_map_version = 4"),
		terrain, "不支持的 cell_map_version=4");
}

TEST_CASE("mesh_terrain_io：mergeTerrainDoc 摆放叠加 + 派生列 + 列/links 只来自 sidecar") {
	const TerrainSidecar sidecar = sidecarOrFail(kSidecar);
	const CellMap merged = mergeOrFail(kDoc, sidecar.map);
	// 摆放来自 doc，且按 id 升序规范化（输入里 id=2 在前）
	REQUIRE(merged.placements.size() == 2u);
	CHECK(merged.placements[0].id == 1u);
	CHECK(merged.placements[1].id == 2u);
	CHECK(merged.placements[1].asset == 5u);
	// 派生列手推：id=1 占 (0,0)(1,0) = 格 0,1；id=2 占 (2,1) = 格 1*3+2 = 5
	CHECK(merged.placement == std::vector<uint16_t>{1, 1, kNoPlacement, kNoPlacement,
		kNoPlacement, 2});
	// 四列与 links 仍等于 sidecar 的（doc 只提供摆放；合并不能顺手改列）
	CHECK(merged.level == sidecar.map.level);
	CHECK(merged.flags == sidecar.map.flags);
	CHECK(merged.terrain == sidecar.map.terrain);
	CHECK(merged.links == sidecar.map.links);
	CHECK(merged.levelHeight == 0.5);
	// 合并结果仍是合法的整图（会话/apply 直接吃它）
	CHECK(validateCellMap(merged).has_value());
	// 往返：整图序列化后能当普通 doc 读回（terrain_source 不在载荷里，见 main 的 drain 口径）
	const std::string text = luaSourceOrFail(merged);
	auto back = parseCellMap(rootOf(text));
	REQUIRE(back.has_value());
	CHECK(*back == merged);
}

TEST_CASE("mesh_terrain_io：mergeTerrainDoc 接受 v3 doc 并保留 portals（写出仍 v3）") {
	const CellMap terrain = sidecarOrFail(kSidecar).map;
	std::string doc = replaced(kDoc, "cell_map_version = 2", "cell_map_version = 3");
	doc = replaced(doc, ", interior = 0", "");  // 两条摆放各一次
	doc = replaced(doc, ", interior = 0", "");
	doc = replaced(doc, "    placements = {",
		"    portals = {\n"
		"        { id = 1, cell = { x = 0, z = 0 }, level = 0, trigger = \"interact\", radius_m = 1.0, target_scene = \"village_exterior\" },\n"
		"    },\n    placements = {");
	auto merged = mergeTerrainDoc(rootOf(doc), terrain);
	REQUIRE(merged.has_value());
	REQUIRE(merged->portals.size() == 1u);
	CHECK(merged->portals[0].id == 1u);
	CHECK(merged->portals[0].targetScene == "village_exterior");
	const std::string text = luaSourceOrFail(*merged);
	CHECK(text.find("portals = {") != std::string::npos);
	auto back = parseCellMap(rootOf(text));
	REQUIRE(back.has_value());
	CHECK(*back == *merged);
}

TEST_CASE("mesh_terrain_io：TerrainSidecar 重载产出自包含 doc（provenance 写回 + parseCellMap 往返）") {
	const TerrainSidecar sidecar = sidecarOrFail(kSidecar);
	auto merged = mergeTerrainDoc(rootOf(kDoc), sidecar);
	REQUIRE(merged.has_value());
	CHECK(merged->terrainMesh == sidecar.mesh);
	CHECK(merged->terrainMeshHash == kSha1Abc);
	// 合并产物是完整 doc：toLuaSource 不再写 terrain_source，parseCellMap 直接读回。
	const std::string text = luaSourceOrFail(*merged);
	CHECK(text.find("terrain_source") == std::string::npos);
	CHECK(text.find("terrain_mesh = \"models/w2_terrain.glb\",") != std::string::npos);
	CHECK(text.find("terrain_mesh_hash = \"a9993e364706816aba3e25717850c26c9cd0d89d\",")
		!= std::string::npos);
	auto back = parseCellMap(rootOf(text));
	REQUIRE(back.has_value());
	CHECK(*back == *merged);
	// 大写 sidecar hash 进 doc 时归一成小写；形状脏单独拒，不把坏值写进 doc。
	TerrainSidecar upper = sidecar;
	upper.meshHash = "A9993E364706816ABA3E25717850C26C9CD0D89D";
	auto upperMerged = mergeTerrainDoc(rootOf(kDoc), upper);
	REQUIRE(upperMerged.has_value());
	CHECK(upperMerged->terrainMeshHash == kSha1Abc);
	TerrainSidecar dirty = sidecar;
	dirty.meshHash = "not-a-sha1";
	auto dirtyMerged = mergeTerrainDoc(rootOf(kDoc), dirty);
	REQUIRE(!dirtyMerged.has_value());
	CHECK(msgHas(dirtyMerged.error(), "40 位"));
}

TEST_CASE("mesh_terrain_io：verifyTerrainMeshHash 正反 + 文件缺失 + 形态脏") {
	const TempFile mesh("w2_ok", "abc");
	CHECK(verifyTerrainMeshHash(mesh.pathStr(), kSha1Abc).has_value());
	// 反例：文件在场、哈希不符（把"换了 mesh 没重导"从"读不到文件"里分出来）
	auto mismatch = verifyTerrainMeshHash(mesh.pathStr(),
		"0000000000000000000000000000000000000000");
	REQUIRE(!mismatch.has_value());
	CHECK(msgHas(mismatch.error(), "期望 0000000000000000000000000000000000000000"));
	CHECK(msgHas(mismatch.error(), "实得 a9993e364706816aba3e25717850c26c9cd0d89d"));
	// 大写形态等价（对账不该因为导出器写成大写而误判）
	CHECK(verifyTerrainMeshHash(mesh.pathStr(),
		"A9993E364706816ABA3E25717850C26C9CD0D89D").has_value());
	// 文件不存在：点名路径，而不是给一个"实得 da39…"（空文件的哈希）
	const std::string absent = (std::filesystem::temp_directory_path() / "kdx_w2_absent.glb").string();
	auto missing = verifyTerrainMeshHash(absent, kSha1Abc);
	REQUIRE(!missing.has_value());
	CHECK(msgHas(missing.error(), absent));
	// 形态脏：长度与非 hex 各自点名（"哈希不符"与"sidecar 写坏了"是两种修法）
	auto shortHash = verifyTerrainMeshHash(mesh.pathStr(), "a9993e36");
	REQUIRE(!shortHash.has_value());
	CHECK(msgHas(shortHash.error(), "40 位"));
	auto dirtyHash = verifyTerrainMeshHash(mesh.pathStr(),
		"z9993e364706816aba3e25717850c26c9cd0d89d");
	REQUIRE(!dirtyHash.has_value());
	CHECK(msgHas(dirtyHash.error(), "十六进制"));
}

TEST_CASE("mesh_terrain_io：parseCellMap 遇 terrain_source = 拒（不许静默解析成全零地图）") {
	auto parsed = parseCellMap(rootOf(kDoc));
	REQUIRE(!parsed.has_value());
	CHECK(msgHas(parsed.error(), "terrain_source"));
	CHECK(msgHas(parsed.error(), "导入路径"));
	// 阳性锚点：kDoc 是一张"缺 runs/links 的合法表头 + 摆放"——如果这条被放行，
	// 得到的是 width*height 全零四列的合法地图，画面 = 地形整个没了但编辑器照常开。
	// 阳性锚点：kDoc 是一张"缺 runs/links 的合法表头 + 摆放"——即使分流被删掉，
	// 它也只是改报"缺 level_runs"，读者会以为是笔误漏列。所以再加一条**列齐全**的 doc：
	// 那种输入如果被放行，解析会**成功**并得到一张带地形列的普通地图（会话/apply 照吃），
	// 也就是"走错路径但没人报错"。这条把 M7 变成会红的断言，而不是只换个错误串。
	const std::string fullDocWithSource = replaced(kDocNoLinks, "cell_map_version = 2",
		"cell_map_version = 2,\n    terrain_source = \"w2_terrain.kdx.lua\"");
	auto smuggled = parseCellMap(rootOf(fullDocWithSource));
	REQUIRE(!smuggled.has_value());
	CHECK(msgHas(smuggled.error(), "导入路径"));
	// 同一条 doc 去掉 terrain_source 后仍解析失败（缺 runs），点名的是 runs 不是分流。
	auto ordinary = parseCellMap(rootOf(replaced(kDoc,
		"    terrain_source = \"w2_terrain.kdx.lua\",\n", "")));
	REQUIRE(!ordinary.has_value());
	CHECK(msgHas(ordinary.error(), "level_runs"));
	// 脏值（非串）的措辞仍只有一处：readTerrainSource 那一份
	auto dirty = parseCellMap(rootOf(replaced(kDoc, "terrain_source = \"w2_terrain.kdx.lua\"",
		"terrain_source = 3")));
	REQUIRE(!dirty.has_value());
	CHECK(msgHas(dirty.error(), "非空字符串"));
}

TEST_CASE("mesh_terrain_io：真实导出形态（32×32 村庄 sidecar 逐字解析）") {
	// 逐字取自导出器产出的第一份真 sidecar（goldensun_assets/export/terrain.kdx.lua），
	// 只把 mesh 路径换成占位串（本刀不把村庄资产接进构建）。
	constexpr const char* kVillage = R"(
return {
    terrain_version = 1,
    mesh = "models/village_terrain.glb",
    mesh_hash = "b4aa3df6b462948d089024d552f666729c45a85c",
    unit_meters = 0.5,
    level_height = 0.5,
    origin_x = -8.0, origin_z = -8.0, base_y = 0.0,
    width = 32, height = 32,
    level_runs = {{0, 726}, {1, 8}, {0, 24}, {1, 8}, {0, 24}, {1, 8}, {0, 24}, {1, 8}, {0, 24}, {1, 8}, {0, 24}, {1, 8}, {0, 24}, {1, 8}, {0, 24}, {1, 8}, {0, 66}},
    flags_runs = {{1, 708}, {2, 5}, {1, 27}, {2, 5}, {1, 27}, {2, 5}, {1, 27}, {2, 5}, {1, 27}, {2, 5}, {1, 183}},
    terrain_runs = {{0, 14}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 27}, {2, 6}, {0, 13}, {1, 13}, {2, 6}, {1, 26}, {2, 6}, {1, 26}, {2, 6}, {1, 26}, {2, 6}, {1, 13}, {0, 13}, {2, 6}, {0, 27}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 18}, {3, 5}, {0, 5}, {1, 4}, {0, 18}, {3, 5}, {0, 5}, {1, 4}, {0, 18}, {3, 5}, {0, 5}, {1, 4}, {0, 18}, {3, 5}, {0, 5}, {1, 4}, {0, 18}, {3, 5}, {0, 5}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 28}, {1, 4}, {0, 14}},
    links = {
        { from = 789, from_level = 0, to = 790, to_level = 1, kind = "stairs" },
        { from = 821, from_level = 0, to = 822, to_level = 1, kind = "stairs" },
    },
}
)";
	const TerrainSidecar sidecar = sidecarOrFail(kVillage);
	CHECK(sidecar.mesh == "models/village_terrain.glb");
	CHECK(sidecar.meshHash == "b4aa3df6b462948d089024d552f666729c45a85c");
	REQUIRE(sidecar.map.cellCount() == 1024u);
	REQUIRE(sidecar.map.links.size() == 2u);
	CHECK(sidecar.map.links[0].fromCell == 789u);
	CHECK(sidecar.map.links[1].fromCell == 821u);
	CHECK(sidecar.map.links[0].kind == LinkKind::Stairs);
	// 三个和由 python 独立展开 RLE 算出（不跑被测代码取数）
	CHECK(columnSum(sidecar.map.level) == 64u);
	CHECK(columnSum(sidecar.map.flags) == 1049u);
	CHECK(columnSum(sidecar.map.terrain) == 355u);
	// 逐格哨兵（同样来自独立展开）：run 边界两侧的值不同，才说明展开没有整列错位
	CHECK(sidecar.map.level[725] == 0u);
	CHECK(sidecar.map.level[726] == 1u);
	CHECK(sidecar.map.flags[707] == 1u);
	CHECK(sidecar.map.flags[708] == 2u);
	CHECK(sidecar.map.terrain[13] == 0u);
	CHECK(sidecar.map.terrain[14] == 1u);
	CHECK(sidecar.map.level[1023] == 0u);
}

TEST_CASE("mesh_cell_map_io：共享列读取器失败时不写 out；摆放与 links 同时脏时点名 links") {
	const CellMap good = sidecarOrFail(kSidecar).map;
	// 哨兵：先把 out 铺成一张"绝不可能由坏输入产出"的图（列值 9 / 一条 link），再喂坏输入。
	// 若读取器半途写脏，这里逐字段回读就会红（不留半张图 = 模块头承诺的契约）。
	CellMap out = good;
	out.level.assign(out.level.size(), 9u);
	auto bad = rootOf(replaced(kSidecar, "flags_runs = { {1, 6} }", "flags_runs = { {1, 5} }"));
	CHECK(!readCellMapColumns(bad, out).has_value());
	CHECK(out.level == std::vector<uint8_t>(out.level.size(), 9u));
	CHECK(out.flags == good.flags);
	CHECK(out.links == good.links);

	// 文档化的顺序差：脏摆放 + 脏 link 同时存在时点 links（共享读取器把 links 提到摆放之前）。
	// 接受/拒绝的集合不变，这条钉的是"两个错先说哪个"不是随机漂移，且反证摆放那条仍会被点出。
	const std::string badPlacement = "    placements = { "
		"{ id = 1, asset = 7, x = 9, z = 0, w = 1, d = 1, level = 0, yaw = 0, scale = 1, interior = 0 } },";
	const std::string badLink = "    links = { { from = 99, from_level = 0, to = 0, to_level = 1, kind = \"ramp\" } },";
	const std::string both = replaced(kDocNoLinks, "    terrain_runs = { {7, 6} },",
		"    terrain_runs = { {7, 6} },\n" + badPlacement + "\n" + badLink);
	auto bothBad = parseCellMap(rootOf(both));
	REQUIRE(!bothBad.has_value());
	if (!msgHas(bothBad.error(), "links[0].from 越界"))
		FAIL("两个错同时存在时期望先报 links，实际：" << bothBad.error().message);
	const std::string onlyPlacement = replaced(kDocNoLinks, "    terrain_runs = { {7, 6} },",
		"    terrain_runs = { {7, 6} },\n" + badPlacement);
	auto placementOnly = parseCellMap(rootOf(onlyPlacement));
	REQUIRE(!placementOnly.has_value());
	if (!msgHas(placementOnly.error(), "足迹越界"))
		FAIL("只剩脏摆放时期望点它，实际：" << placementOnly.error().message);
}

TEST_CASE("file_sha1：已知答案三条（FIPS 180-1 / RFC 3174 公开向量）+ 跨界与流式") {
	CHECK(sha1Hex("") == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
	CHECK(sha1Hex("abc") == kSha1Abc);
	// 56 字节 = 448 bit ⟹ 填充必然跨块（M8 的红点：写成 `buffered < 56` 时这条先红）
	CHECK(sha1Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")
		== "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
	// 长输入向量（1e6 个 'a'），钉的是"分块喂 + 位长按总长度算"
	const std::string million(size_t(1000000), 'a');
	CHECK(sha1Hex(million) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
	// 恰好一块（64 字节）与 64KiB+7：文件路径走的是 64KiB 分块流式，两条 hex 必须与整串一致
	const std::string block64(size_t(64), 'a');
	CHECK(sha1Hex(block64) == "0098ba824b5c16427bd7a1122a5a442a25ec644d");
	const TempFile big("w2_stream", std::string(size_t(64u * 1024u) + 7u, 'a'));
	REQUIRE(sha1HexOfFile(big.pathStr()).has_value());
	CHECK(sha1HexOfFile(big.pathStr()).value() == sha1Hex(std::string(size_t(64u * 1024u) + 7u, 'a')));
	// 空文件是合法输入（= 空串向量），不当成错误
	const TempFile empty("w2_empty", "");
	REQUIRE(sha1HexOfFile(empty.pathStr()).has_value());
	CHECK(sha1HexOfFile(empty.pathStr()).value() == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
	// 读不到 = Error 点名路径（不是返回空串的哈希）
	const std::string absent = (std::filesystem::temp_directory_path() / "kdx_w2_no_such_file.bin").string();
	auto missing = sha1HexOfFile(absent);
	REQUIRE(!missing.has_value());
	CHECK(msgHas(missing.error(), absent));
}

}  // namespace Knodax
