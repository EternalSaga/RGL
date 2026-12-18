module;
#include <doctest/doctest.h>
#include <initializer_list>  // modules 环境坑：initializer_list 不随 import 带进来
/**
 * test_mesh_cell_map —— CellMap SoA 数据层的判据（rlgame，纯 CPU）。
 *
 * ## 失效形态
 * 这一层的错法全都**不崩**：索引转置（x*height+z）让格子整体错位；1500² 四列少一列
 * 或列长不对让后续读越界；派生列与摆放表各写各的让规则层看到幽灵空格；脏块边界算错
 * （63/64）让发布漏一整块。它们只在编辑器里表现为"点这一格改了另一格"，所以每条都
 * 先铺哨兵/钉初值、再断言改变，并各配反向用例。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 `CellMap::index` 改成 `x*height+z`（转置）→ 「非方形索引」与「1500² 角点」红。
 *  M2 `fillPlacementColumn` 删掉重叠检测 → 「重叠点名两个 id 与格子」红。
 *  M3 `validatePlacementIds` 把重复 id 当升序通过 → 「重复 id」红。
 *  M4 `validateOnePlacement` 删掉 yaw/scale/door 任一检查 → 对应反向用例红。
 *  M5 `validateLinks` 删掉 kind/自环/升序检查 → 对应反向用例红。
 *  M6 `validateDerived` 改成永远返回 nullopt → 「两份真相漂移」红。
 *  M7 `ChunkDirtySet::markRect` 用 `x/width` 而非 `(x+width-1)/width` → 「跨块足迹」红。
 *  M8 `makeCellMap` 把 placement 列填 0 而不是 kNoPlacement → 「派生列全空锚点」红。
 *  M9 `footprintOf` 不再交换 90/270 的 w/d → 「四 yaw 足迹」红。
 *
 * ## 期望值出处
 * 索引 = z*width+x（设计文档 §2.1）；1500² 四列 = 3×2.25M×1 + 2.25M×2 = 11,250,000
 * 字节（§2.1）；块数 = ceil(1500/64)² = 576（§4.1）；块号 = (z/64)*24 + x/64。
 */
export module test_mesh_cell_map;

import rlstd;
import mesh_cell_map;

namespace RGL {
namespace {

/** 4×4 合法地图：一个 2×2 摆在 (1,1)，派生列由 rebuild 填。 */
CellMap validMap() {
	CellMap map = makeCellMap(4, 4);
	Placement p;
	p.id = 1;
	p.asset = 7;
	p.cellX = 1;
	p.cellZ = 1;
	p.width = 2;
	p.depth = 2;
	p.level = 3;
	map.placements.push_back(p);
	const auto rebuilt = rebuildPlacementColumn(map);
	REQUIRE(rebuilt.has_value());
	return map;
}

/** 错误串必须含子串，且非空（防止空串误判为"有错误"）。 */
void expectError(const std::expected<void, std::string>& result, std::string_view needle) {
	REQUIRE(!result.has_value());
	CHECK(result.error().find(needle) != std::string::npos);
}

/** 供反向用例复用的 NaN（非有限 double）。 */
double nanValue() { return std::numeric_limits<double>::quiet_NaN(); }

}  // namespace

TEST_CASE("mesh_cell_map：非方形索引与越界（1500² 角点锚）") {
	CellMap map = makeCellMap(3, 5);
	REQUIRE(map.cellCount() == 15u);
	CHECK(map.index(0, 0) == 0u);
	CHECK(map.index(2, 0) == 2u);
	CHECK(map.index(0, 4) == 12u);
	CHECK(map.index(2, 4) == 14u);
	CHECK(map.contains(2, 4));
	CHECK(!map.contains(3, 0));
	CHECK(!map.contains(0, 5));
	CellMap big = makeCellMap(1500, 1500);
	CHECK(big.index(0, 0) == 0u);
	CHECK(big.index(1499, 1499) == 2249999u);  // 1499*1500 + 1499
	CHECK(!big.contains(1500, 0));
}

TEST_CASE("mesh_cell_map：1500² 四列总字节数 == 11,250,000（阳性锚点先钉列长）") {
	CellMap map = makeCellMap(1500, 1500);
	REQUIRE(map.level.size() == 2250000u);
	REQUIRE(map.flags.size() == 2250000u);
	REQUIRE(map.terrain.size() == 2250000u);
	REQUIRE(map.placement.size() == 2250000u);
	const size_t bytes = map.level.size() + map.flags.size() + map.terrain.size()
		+ map.placement.size() * sizeof(uint16_t);
	CHECK(bytes == 11250000u);
	CHECK(map.unitMeters == kDefaultUnitMeters);
	CHECK(map.levelHeight == kDefaultUnitMeters);  // 缺省层高 = 格宽
}

TEST_CASE("mesh_cell_map：footprintOf 的四个 yaw（90/270 交换 w/d）") {
	Placement p;
	p.width = 2;
	p.depth = 3;
	CHECK(footprintOf(p) == CellRect{.x = 0, .z = 0, .width = 2, .depth = 3});
	p.yaw = 90;
	CHECK(footprintOf(p) == CellRect{.x = 0, .z = 0, .width = 3, .depth = 2});
	p.yaw = 180;
	CHECK(footprintOf(p) == CellRect{.x = 0, .z = 0, .width = 2, .depth = 3});
	p.yaw = 270;
	CHECK(footprintOf(p) == CellRect{.x = 0, .z = 0, .width = 3, .depth = 2});
}

TEST_CASE("mesh_cell_map：rebuildPlacementColumn 填列/清旧值/越界/重叠（点名两个 id 与格子）") {
	CellMap map = makeCellMap(4, 4);
	// 阳性锚点：重建之前整列必须是 kNoPlacement。
	REQUIRE(map.placement.size() == 16u);
	for (uint16_t v : map.placement)
		REQUIRE(v == kNoPlacement);
	Placement p;
	p.id = 1;
	p.cellX = 1;
	p.cellZ = 1;
	p.width = 2;
	p.depth = 2;
	map.placements.push_back(p);
	auto rebuilt = rebuildPlacementColumn(map);
	REQUIRE(rebuilt.has_value());
	CHECK(map.placement[map.index(1, 1)] == 1u);
	CHECK(map.placement[map.index(2, 2)] == 1u);
	CHECK(map.placement[map.index(0, 0)] == kNoPlacement);
	// 挪走后重建：旧足迹必须被清空（不留下半份）。
	CellMap moved = map;
	moved.placements[0].cellX = 0;
	moved.placements[0].cellZ = 0;
	REQUIRE(rebuildPlacementColumn(moved).has_value());
	CHECK(moved.placement[moved.index(2, 2)] == kNoPlacement);
	CHECK(moved.placement[moved.index(0, 0)] == 1u);
	CHECK(moved.placement[moved.index(1, 1)] == 1u);  // 新足迹仍覆盖 (1,1)
	// 越界：先把越界值设好再留哨兵副本，失败不得再动 map。
	CellMap oob = map;
	oob.placements[0].cellX = 3;
	const CellMap beforeOob = oob;
	expectError(rebuildPlacementColumn(oob), "足迹越界");
	CHECK(oob == beforeOob);
	// 重叠：点名两个 id 与格子（later id 先填、撞上 earlier id）。
	CellMap overlap = map;
	Placement second = p;
	second.id = 2;
	overlap.placements.push_back(second);
	const CellMap beforeOverlap = overlap;
	expectError(rebuildPlacementColumn(overlap), "id=2 与 id=1 在格 (1, 1) 重叠");
	CHECK(overlap == beforeOverlap);
}

TEST_CASE("mesh_cell_map：validateCellMap 正向 + 表头反向（尺寸/上限/单位/原点）") {
	const CellMap good = validMap();
	REQUIRE(validateCellMap(good).has_value());
	CellMap bad = good;
	bad.width = 0;
	expectError(validateCellMap(bad), "尺寸非法");
	bad = good;
	bad.width = 65536;
	bad.height = 65536;
	expectError(validateCellMap(bad), "超过上限");
	bad = good;
	bad.unitMeters = 0.0;
	expectError(validateCellMap(bad), "unit_meters");
	bad = good;
	bad.unitMeters = nanValue();
	expectError(validateCellMap(bad), "unit_meters");
	bad = good;
	bad.levelHeight = -1.0;
	expectError(validateCellMap(bad), "level_height");
	bad = good;
	bad.originX = nanValue();
	expectError(validateCellMap(bad), "origin_x");
	bad = good;
	bad.originZ = std::numeric_limits<double>::infinity();
	expectError(validateCellMap(bad), "origin_z");
	bad = good;
	bad.baseY = nanValue();
	expectError(validateCellMap(bad), "base_y");
}

TEST_CASE("mesh_cell_map：validateCellMap 四列长度反向（各自可区分）") {
	const CellMap good = validMap();
	CellMap bad = good;
	bad.level.pop_back();
	expectError(validateCellMap(bad), "level 列长度");
	bad = good;
	bad.flags.pop_back();
	expectError(validateCellMap(bad), "flags 列长度");
	bad = good;
	bad.terrain.pop_back();
	expectError(validateCellMap(bad), "terrain 列长度");
	bad = good;
	bad.placement.pop_back();
	expectError(validateCellMap(bad), "placement 列长度");
}

TEST_CASE("mesh_cell_map：validateCellMap 摆放反向（id/足迹/yaw/scale/door/重叠/派生列）") {
	const CellMap good = validMap();
	CellMap bad = good;
	bad.placements[0].id = 0;
	expectError(validateCellMap(bad), "id=0 是保留值");
	bad = good;
	bad.placements[0].id = kNoPlacement;
	expectError(validateCellMap(bad), "占用保留值");
	bad = good;
	const Placement duplicate = bad.placements[0];
	bad.placements.push_back(duplicate);
	expectError(validateCellMap(bad), "重复");
	bad = good;
	Placement lower = bad.placements[0];
	lower.id = 2;
	bad.placements.clear();
	bad.placements.push_back(lower);
	bad.placements.push_back(good.placements[0]);
	expectError(validateCellMap(bad), "未按升序");
	bad = good;
	bad.placements[0].width = 0;
	expectError(validateCellMap(bad), "足迹宽高为 0");
	bad = good;
	bad.placements[0].cellX = 3;
	expectError(validateCellMap(bad), "足迹越界");
	bad = good;
	bad.placements[0].yaw = 45;
	expectError(validateCellMap(bad), "yaw=45");
	bad = good;
	bad.placements[0].scale = 0.0;
	expectError(validateCellMap(bad), "scale");
	bad = good;
	bad.placements[0].scale = nanValue();
	expectError(validateCellMap(bad), "scale");
	bad = good;
	bad.placements[0].doorCell = 99;
	expectError(validateCellMap(bad), "door=99 越界");
	bad = good;
	Placement overlap = bad.placements[0];
	overlap.id = 2;
	bad.placements.push_back(overlap);
	expectError(validateCellMap(bad), "id=1 与 id=2 在格 (1, 1) 重叠");
	// 两份真相漂移：摆放表没变，派生列被悄悄改掉。
	bad = good;
	bad.placement[bad.index(1, 1)] = kNoPlacement;
	expectError(validateCellMap(bad), "派生列不一致：格 5 期望 id=1 实际 id=65535");
}

TEST_CASE("mesh_cell_map：validateCellMap links 反向（越界/自环/坏 kind/未按序）") {
	CellMap good = validMap();
	CellLink link;
	link.fromCell = 1;
	link.toCell = 5;
	link.kind = LinkKind::Stairs;
	good.links.push_back(link);
	REQUIRE(validateCellMap(good).has_value());
	CellMap bad = good;
	bad.links[0].fromCell = 99;
	expectError(validateCellMap(bad), "端点越界");
	bad = good;
	bad.links[0].toCell = bad.links[0].fromCell;
	expectError(validateCellMap(bad), "自环");
	bad = good;
	bad.links[0].kind = static_cast<LinkKind>(99);
	expectError(validateCellMap(bad), "kind=99");
	bad = good;
	CellLink earlier;
	earlier.fromCell = 0;
	earlier.toCell = 1;
	bad.links.push_back(earlier);  // 0 < 1 却排在后面
	expectError(validateCellMap(bad), "未按");
}

TEST_CASE("mesh_cell_map：ChunkDirtySet 1500² = 576 块与边界格号") {
	ChunkDirtySet dirty(1500, 1500);
	CHECK(dirty.chunksX() == 24u);
	CHECK(dirty.chunksZ() == 24u);
	CHECK(dirty.chunkCount() == 576u);
	CHECK(!dirty.any());
	CHECK(dirty.count() == 0u);
	dirty.markCell(63, 63);
	CHECK(dirty.dirty(0));
	dirty.markCell(64, 0);
	CHECK(dirty.dirty(1));
	dirty.markCell(1499, 1499);
	CHECK(dirty.dirty(575));
	CHECK(dirty.count() == 3u);
	dirty.markCell(1500, 0);  // 越界忽略
	dirty.markCell(0, 1500);
	CHECK(dirty.count() == 3u);
}

TEST_CASE("mesh_cell_map：ChunkDirtySet markRect 跨块/裁剪/幂等/全标/清空/升序") {
	ChunkDirtySet dirty(1500, 1500);
	dirty.markRect(CellRect{.x = 60, .z = 60, .width = 8, .depth = 8});
	CHECK(dirty.dirty(0));
	CHECK(dirty.dirty(1));
	CHECK(dirty.dirty(24));
	CHECK(dirty.dirty(25));
	CHECK(dirty.count() == 4u);
	const auto first = dirty.dirtyChunks();
	CHECK(first == std::vector<size_t>{0u, 1u, 24u, 25u});
	dirty.markRect(CellRect{.x = 60, .z = 60, .width = 8, .depth = 8});
	CHECK(dirty.count() == 4u);  // 幂等
	// 裁剪：起点在界外时不得绕回标到 0 号块。
	ChunkDirtySet clipped(1500, 1500);
	clipped.markRect(CellRect{.x = 1499, .z = 1499, .width = 100, .depth = 100});
	CHECK(clipped.count() == 1u);
	CHECK(clipped.dirty(575));
	ChunkDirtySet out(1500, 1500);
	out.markRect(CellRect{.x = 5000, .z = 0, .width = 4, .depth = 4});
	CHECK(!out.any());
	out.markAll();
	CHECK(out.count() == 576u);
	CHECK(out.dirty(575));
	out.clear();
	CHECK(!out.any());
	CHECK(out.dirtyChunks().empty());
	// 退化块尺寸：0 块可标，markCell/markRect 不得除零（只验不崩 + 不产生脏块）。
	ChunkDirtySet degenerate(10, 10, 0);
	CHECK(degenerate.chunkCount() == 0u);
	degenerate.markCell(0, 0);
	degenerate.markRect(CellRect{.x = 0, .z = 0, .width = 4, .depth = 4});
	CHECK(!degenerate.any());
}


TEST_CASE("mesh_cell_map：v2 CellMapStyle 校验（空段/范围/hdr_size/向量/组名升序）") {
	CellMapStyle empty;
	CHECK_FALSE(empty.hasAny());
	CHECK(validateCellMapStyle(empty).has_value());
	CellMapStyle good;
	good.environmentHdr = "env/day.hdr";
	good.environmentHdrSize = 1024;
	good.environmentIntensity = 0.0;
	good.lightDirection = std::array<double, 3>{0.0, -1.0, 0.0};
	good.lightColor = std::array<double, 3>{1.0, 1.0, 1.0};
	good.lightIntensity = 3.0;
	good.lightAmbient = std::array<double, 3>{0.0, 0.0, 0.0};
	good.exposure = 1.25;
	good.aoStrength = 0.0;
	good.cutawayEnabled = false;
	good.cutawayAuto = true;
	good.cutawayHiddenGroups = std::vector<std::string>{"ceiling", "wall_n"};
	CHECK_FALSE(validateCellMapStyle(good).has_value());
	CellMap map = validMap();
	map.style = good;
	CHECK(validateCellMap(map).has_value());

	auto bad = good;
	bad.environmentHdr = "";
	CHECK(validateCellMapStyle(bad)->find("environment.hdr") != std::string::npos);
	bad = good;
	bad.environmentHdrSize = 1000;
	CHECK(validateCellMapStyle(bad)->find("hdr_size") != std::string::npos);
	bad = good;
	bad.environmentIntensity = -0.1;
	CHECK(validateCellMapStyle(bad)->find("environment.intensity") != std::string::npos);
	bad = good;
	bad.lightDirection = std::array<double, 3>{0.0, 0.0, 0.0};
	CHECK(validateCellMapStyle(bad)->find("零向量") != std::string::npos);
	bad = good;
	bad.lightColor = std::array<double, 3>{-1.0, 0.0, 0.0};
	CHECK(validateCellMapStyle(bad)->find("light.color") != std::string::npos);
	bad = good;
	bad.exposure = 0.0;
	CHECK(validateCellMapStyle(bad)->find("exposure") != std::string::npos);
	bad = good;
	bad.aoStrength = 1.5;
	CHECK(validateCellMapStyle(bad)->find("ao.strength") != std::string::npos);
	bad = good;
	bad.cutawayHiddenGroups = std::vector<std::string>{"wall_n", "ceiling"};
	CHECK(validateCellMapStyle(bad)->find("严格升序") != std::string::npos);
	bad = good;
	bad.cutawayHiddenGroups = std::vector<std::string>{"ceiling", ""};
	CHECK(validateCellMapStyle(bad)->find("不能为空字符串") != std::string::npos);
	bad = good;
	bad.cutawayHiddenGroups = std::vector<std::string>{"ceiling", "ceiling"};
	CHECK(validateCellMapStyle(bad)->find("严格升序") != std::string::npos);
	CellMap mapBad = validMap();
	mapBad.style = bad;
	CHECK_FALSE(validateCellMap(mapBad).has_value());
}

}  // namespace RGL
