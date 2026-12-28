module;
#include <doctest/doctest.h>
#include <initializer_list>  // modules 环境坑：initializer_list 不随 import 带进来
/**
 * test_mesh_cell_map —— CellMap SoA 数据层的判据（kdxgame，纯 CPU）。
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
 *  M4 `validateOnePlacement` 删掉 yaw/scale/script 任一检查 → 对应反向用例红。
 *  M5 `validateLinks` 删掉 kind/自环/升序检查 → 对应反向用例红。
 *  M6 `validateDerived` 改成永远返回 nullopt → 「两份真相漂移」红。
 *  M7 `ChunkDirtySet::markRect` 用 `x/width` 而非 `(x+width-1)/width` → 「跨块足迹」红。
 *  M8 `makeCellMap` 把 placement 列填 0 而不是 kNoPlacement → 「派生列全空锚点」红。
 *  M9 `footprintOf` 不再交换 90/270 的 w/d → 「四 yaw 足迹」红。
 *  M10 `checkPortal` 删掉 id/格/层/trigger/半径/场景/spawn/camera_mode 任一规则 → 对应反向用例红。
 *  M11 `validateCellMap` 不查 portals 严格升序 → 「portals 未严格升序」红。
 *
 * ## 期望值出处
 * 索引 = z*width+x（设计文档 §2.1）；1500² 四列 = 3×2.25M×1 + 2.25M×2 = 11,250,000
 * 字节（§2.1）；块数 = ceil(1500/64)² = 576（§4.1）；块号 = (z/64)*24 + x/64。
 */
export module test_mesh_cell_map;

import kdxstd;
import mesh_cell_map;

namespace Knodax {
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

/** 4×4 地图上一条字段全合法的 portal（格 (0,0) 层 0）。 */
Portal validPortal() {
	Portal p;
	p.id = 1;
	p.cellX = 0;
	p.cellZ = 0;
	p.level = 0;
	p.radiusM = 1.5;
	p.targetScene = "village_exterior";
	return p;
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
	bad.placements[0].script = "/abs/chest.lua";
	expectError(validateCellMap(bad), "script");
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
	bad = good;
	bad.links.push_back(bad.links[0]);  // 逐字段相同的重复
	expectError(validateCellMap(bad), "重复");
	// checkLink 单条规则（编辑层共用）：重复拒绝，ignore 自己后通过。
	CellMap dup = good;
	auto repeated = checkLink(dup, dup.links[0]);
	REQUIRE(!repeated.has_value());
	CHECK(repeated.error().find("重复") != std::string::npos);
	CHECK(checkLink(dup, dup.links[0], dup.links[0]).has_value());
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

TEST_CASE("mesh_cell_map：placement script 路径判据（合法根/子目录；非法各条点名）") {
	CHECK_FALSE(checkPlacementScriptPath("data/scripts/chest.lua").has_value());
	CHECK_FALSE(checkPlacementScriptPath("data/scripts/sub/chest.lua").has_value());
	const auto bad = [](std::string_view path, std::string_view needle) {
		const auto e = checkPlacementScriptPath(path);
		REQUIRE(e.has_value());
		CHECK(e->find(needle) != std::string::npos);
	};
	bad("", "不能为空");
	bad("/data/scripts/chest.lua", "相对路径");
	bad("data/scripts/../chest.lua", "'..'");
	bad("scripts/chest.lua", "data/scripts/");
	bad("data/scripts/chest.txt", ".lua");
	bad("data/scripts\\chest.lua", "反斜杠");
	bad("data/scripts//chest.lua", "空路径段");
	bad("data/scripts/.lua", "文件名非空");
	// checkPlacement 与 validateCellMap 都复用同一份判据（错误串带 placement id）。
	const CellMap good = validMap();
	Placement p = good.placements[0];
	p.script = "not/root.lua";
	auto checked = checkPlacement(good, p, p.id);
	REQUIRE(!checked.has_value());
	CHECK(checked.error().find("script") != std::string::npos);
	CHECK(checked.error().find("id=1") != std::string::npos);
	CellMap map = good;
	map.placements[0].script = "data/scripts/chest.lua";
	CHECK(validateCellMap(map).has_value());
}

TEST_CASE("mesh_cell_map：checkPortal 全字段反向（id/格/层/trigger/半径/场景/spawn/camera_mode）") {
	const CellMap map = validMap();
	const Portal good = validPortal();
	REQUIRE(checkPortal(map, good).has_value());
	const auto expectBad = [&map](const Portal& p, std::string_view needle) {
		const auto checked = checkPortal(map, p);
		REQUIRE(!checked.has_value());
		CHECK(checked.error().find(needle) != std::string::npos);
	};
	Portal bad = good;
	bad.id = 0;
	expectBad(bad, "保留值");
	bad = good;
	bad.id = kNoPlacement;
	expectBad(bad, "保留值");
	bad = good;
	bad.cellX = 9;
	expectBad(bad, "越界");
	bad = good;
	bad.cellZ = 4;
	expectBad(bad, "越界");
	bad = good;
	bad.level = 3;  // 该格 level[] = 0
	expectBad(bad, "层号");
	bad = good;
	bad.trigger = "enter";
	expectBad(bad, "trigger");
	bad = good;
	bad.radiusM = 0.0;
	expectBad(bad, "radius_m");
	bad = good;
	bad.radiusM = nanValue();
	expectBad(bad, "radius_m");
	bad = good;
	bad.targetScene.clear();
	expectBad(bad, "target_scene");
	bad = good;
	bad.targetScene = "village/exterior";
	expectBad(bad, "路径分隔符");
	bad = good;
	bad.targetScene = "..";
	expectBad(bad, "'..'");
	bad = good;
	bad.targetScene = "two words";
	expectBad(bad, "空白");
	bad = good;
	bad.spawn.position = std::array<double, 3>{0.0, nanValue(), 0.0};
	expectBad(bad, "spawn");
	bad = good;
	bad.spawn.target = std::array<double, 3>{0.0, 1.0, std::numeric_limits<double>::infinity()};
	expectBad(bad, "spawn");
	bad = good;
	bad.spawn.cameraMode = "orbit";
	expectBad(bad, "camera_mode");
	// ignoreId = Modify 时跳过自己；别的同 id 条目仍算重复。
	CellMap with = map;
	with.portals.push_back(good);
	REQUIRE(!checkPortal(with, good).has_value());
	CHECK(checkPortal(with, good, good.id).has_value());
}

TEST_CASE("mesh_cell_map：validateCellMap portals 严格升序（重复/乱序）与单条规则") {
	CellMap map = validMap();
	const Portal portal = validPortal();
	map.portals.push_back(portal);
	REQUIRE(validateCellMap(map).has_value());
	map.portals.push_back(portal);  // 重复 id
	expectError(validateCellMap(map), "未严格升序");
	Portal lower = portal;
	lower.id = 2;
	map.portals = {lower, portal};  // 2 在前、1 在后
	expectError(validateCellMap(map), "未严格升序");
	map.portals = {portal};
	map.portals[0].level = 5;
	expectError(validateCellMap(map), "层号");
}

TEST_CASE("mesh_cell_map：style.camera 校验（空段/mode/空 follow/NaN/负距离/合法全字段）") {
	CellMapStyle style;
	style.camera = CellMapCameraOverride{};
	CHECK(validateCellMapStyle(style)->find("camera") != std::string::npos);
	CellMapCameraOverride camera;
	camera.mode = "orbit";
	style.camera = camera;
	CHECK(validateCellMapStyle(style)->find("mode") != std::string::npos);
	camera.mode = "fps";
	camera.follow = CellMapFollowCamera{};
	style.camera = camera;
	CHECK(validateCellMapStyle(style)->find("follow") != std::string::npos);
	CellMapFollowCamera follow;
	follow.distance = -1.0;
	camera.follow = follow;
	style.camera = camera;
	CHECK(validateCellMapStyle(style)->find("distance") != std::string::npos);
	follow.distance = nanValue();
	camera.follow = follow;
	style.camera = camera;
	CHECK(validateCellMapStyle(style)->find("有限") != std::string::npos);
	follow = {};
	follow.height = std::numeric_limits<double>::infinity();
	camera.follow = follow;
	style.camera = camera;
	CHECK(validateCellMapStyle(style)->find("height") != std::string::npos);
	follow = {};
	follow.yaw = nanValue();
	camera.follow = follow;
	style.camera = camera;
	CHECK(validateCellMapStyle(style)->find("yaw") != std::string::npos);
	follow = {};
	follow.pitch = nanValue();
	camera.follow = follow;
	style.camera = camera;
	CHECK(validateCellMapStyle(style)->find("pitch") != std::string::npos);
	// 合法全字段 + hasAny/相等（逐字段默认比较包含 camera）。
	follow = {};
	follow.enabled = true;
	follow.height = 2.0;
	follow.distance = 4.0;
	follow.yaw = 0.5;
	follow.pitch = -0.25;
	follow.rotate = false;
	camera.mode = "trackball";
	camera.follow = follow;
	style = {};
	style.camera = camera;
	CHECK(style.hasAny());
	CHECK_FALSE(validateCellMapStyle(style).has_value());
	CHECK(style == style);
	CellMapStyle other = style;
	other.camera->follow->height = 3.0;
	CHECK_FALSE(style == other);
}

}  // namespace Knodax
