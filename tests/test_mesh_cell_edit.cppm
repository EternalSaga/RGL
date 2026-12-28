module;
#include <doctest/doctest.h>
#include <initializer_list>  // modules 环境坑：initializer_list 不随 import 带进来
/**
 * test_mesh_cell_edit —— CellMap 撤销命令 apply/revert 的判据（kdxgame，纯 CPU）。
 *
 * ## 失效形态
 * 命令错法全都不崩却毁数据：命令过期还硬写（把别人的编辑覆盖掉）、失败留下半份修改
 *（先写几格再报错）、placement 行改了却忘重建派生列（规则层看到幽灵）、脏块只标起点
 *（跨 64 边界的足迹漏掉 3 块，发布后画面停在上一笔）。每条都先留一份逐字段哨兵、
 * 再断言失败后 map 整体不变；成功的用例一律 apply→revert 用 operator== 整体比回原件。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 `applyOneCell` 去掉 old* 过期检查 → 「过期命令失败且不变」红。
 *  M2 `applyCommand` 用 `CellMap& working = map`（去掉工作副本）→ 「多步命令中途失败不留
 *     半份」红（首条合法改动会留在 map 里；单条失败用例抓不住这条）。
 *  M3 `commit` 不重建 placement 派生列 → 「Add/Modify 后派生列正确」红。
 *  M4 `checkPlacementFit` 去掉越界/保留值检查 → 「足迹越界/保留值拒绝且不变」红。
 *     去掉它的**重叠扫描不会红**：commit 的 rebuild 还会挡（等价变异，不算独立防线）。
 *  M5 `revertOnePlacement` 不反序或漏查 after → 「三种摆放编辑可撤」红。
 *  M6 `checkDuplicateCells` 删掉 → 「重复 cell 非法」红。
 *  M7 `markDirty` 只用 before（漏 after）→ 「Modify 跨块足迹脏集合」红。
 *  M8 `revertOneCell` 把 new* 检查写成 old* → 「revert 过期失败」红。
 *  M9 `empty()` 返回 false → 「空命令不标脏」红。
 *  M10 `applyOnePortal` 跳过 checkPortal / 不按 id 插入 → 「portal 越界拒绝」「升序插入」红。
 *  M11 `revertCommand` 不反序撤 portals → 「混合命令整体还原」红。
 *
 * ## 期望值出处
 * 块号 = (z/64)*24 + x/64；边界格 (63,63)=0、(64,0)=1、(1499,1499)=575；
 * 足迹 (60,60)+8×8 跨 0/1/24/25 四块（研究文档 §4.1）。
 */
export module test_mesh_cell_edit;

import kdxstd;
import mesh_cell_map;
import mesh_cell_edit;

namespace Knodax {
namespace {

/** 4×4 基底：level 按行递增，flags/terrain 常量；无摆放。 */
CellMap baseMap() {
	CellMap map = makeCellMap(4, 4);
	map.level.assign({0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3});
	map.flags.assign(16, cell_flags::Walkable);
	map.terrain.assign(16, 5);
	return map;
}

/** 带一枚 2×2 摆放的基底（(1,1) 起，id=1）。 */
CellMap mapWithPlacement() {
	CellMap map = baseMap();
	Placement p;
	p.id = 1;
	p.asset = 7;
	p.cellX = 1;
	p.cellZ = 1;
	p.width = 2;
	p.depth = 2;
	p.level = 1;
	map.placements.push_back(p);
	REQUIRE(rebuildPlacementColumn(map).has_value());
	return map;
}

constexpr uint8_t kLevelBit = static_cast<uint8_t>(CellChannel::Level);
constexpr uint8_t kFlagsBit = static_cast<uint8_t>(CellChannel::Flags);
constexpr uint8_t kTerrainBit = static_cast<uint8_t>(CellChannel::Terrain);

/** 失败且 map 逐字段不变（先留哨兵副本再比）。 */
void expectFailUnchanged(CellMap& map, const CellMapCommand& cmd,
	std::string_view needle, bool useRevert = false) {
	const CellMap before = map;
	const auto result = useRevert ? revertCommand(map, cmd) : applyCommand(map, cmd);
	REQUIRE(!result.has_value());
	CHECK(result.error().find(needle) != std::string::npos);
	CHECK(map == before);
}

}  // namespace

TEST_CASE("mesh_cell_edit：单通道 cell 编辑 apply→revert 整体比回原件") {
	CellMap map = baseMap();
	const CellMap before = map;
	const CellMapCommand cmd{.cells = {CellEdit{.cell = 5, .mask = kLevelBit,
		.oldLevel = 1, .newLevel = 7}}};
	REQUIRE(applyCommand(map, cmd).has_value());
	CHECK(map.level[5] == 7u);
	CHECK(map.flags[5] == cell_flags::Walkable);  // 未置位通道没动
	CHECK(map != before);
	REQUIRE(revertCommand(map, cmd).has_value());
	CHECK(map == before);
}

TEST_CASE("mesh_cell_edit：三通道同时改 apply→revert（逐字段整体比）") {
	CellMap map = baseMap();
	const CellMap before = map;
	const uint8_t mask = kLevelBit | kFlagsBit | kTerrainBit;
	const CellMapCommand cmd{.cells = {CellEdit{.cell = 10, .mask = mask,
		.oldLevel = 2, .newLevel = 9, .oldFlags = cell_flags::Walkable,
		.newFlags = cell_flags::Water, .oldTerrain = 5, .newTerrain = 13}}};
	REQUIRE(applyCommand(map, cmd).has_value());
	CHECK(map.level[10] == 9u);
	CHECK(map.flags[10] == cell_flags::Water);
	CHECK(map.terrain[10] == 13u);
	REQUIRE(revertCommand(map, cmd).has_value());
	CHECK(map == before);
}

TEST_CASE("mesh_cell_edit：Add placement（填派生列）apply→revert") {
	CellMap map = baseMap();
	const CellMap before = map;
	Placement p;
	p.id = 2;
	p.asset = 7;
	p.cellX = 1;
	p.cellZ = 1;
	p.width = 2;
	p.depth = 2;
	const CellMapCommand cmd{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Add, .after = p}}};
	REQUIRE(applyCommand(map, cmd).has_value());
	REQUIRE(map.placements.size() == 1u);
	CHECK(map.placements[0] == p);
	CHECK(map.placement[map.index(1, 1)] == 2u);
	CHECK(map.placement[map.index(2, 2)] == 2u);
	CHECK(map.placement[map.index(0, 0)] == kNoPlacement);
	REQUIRE(revertCommand(map, cmd).has_value());
	CHECK(map == before);
}

TEST_CASE("mesh_cell_edit：Remove / Modify placement apply→revert（三种编辑齐）") {
	CellMap map = mapWithPlacement();
	const CellMap before = map;
	const Placement original = map.placements[0];
	const CellMapCommand remove{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Remove, .before = original}}};
	REQUIRE(applyCommand(map, remove).has_value());
	CHECK(map.placements.empty());
	CHECK(map.placement[map.index(1, 1)] == kNoPlacement);
	REQUIRE(revertCommand(map, remove).has_value());
	CHECK(map == before);

	Placement moved = original;
	moved.cellX = 0;
	moved.cellZ = 0;
	const CellMapCommand modify{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Modify, .before = original, .after = moved}}};
	REQUIRE(applyCommand(map, modify).has_value());
	CHECK(map.placements[0].cellX == 0u);
	CHECK(map.placement[map.index(2, 2)] == kNoPlacement);  // 旧足迹角已清空
	CHECK(map.placement[map.index(0, 0)] == 1u);
	CHECK(map.placement[map.index(1, 1)] == 1u);  // 新足迹仍覆盖此格
	REQUIRE(revertCommand(map, modify).has_value());
	CHECK(map == before);
}

TEST_CASE("mesh_cell_edit：过期 cell 命令失败且 map 不变（apply 与 revert 两侧）") {
	CellMap map = baseMap();
	const CellMapCommand stale{.cells = {CellEdit{.cell = 5, .mask = kLevelBit,
		.oldLevel = 99, .newLevel = 7}}};
	expectFailUnchanged(map, stale, "命令已过期");
	// revert 要求当前值 == new*；先成功 apply，再把 new* 改坏让它过期。
	CellMapCommand good{.cells = {CellEdit{.cell = 5, .mask = kLevelBit,
		.oldLevel = 1, .newLevel = 7}}};
	REQUIRE(applyCommand(map, good).has_value());
	const CellMap applied = map;
	good.cells[0].newLevel = 8;  // revert 时期望 8，实际 7
	expectFailUnchanged(map, good, "revert 命令已过期", true);
	CHECK(map == applied);
}

TEST_CASE("mesh_cell_edit：多步命令中途失败不留半份（首步会改，次步过期）") {
	CellMap map = baseMap();
	const CellMap before = map;
	// 第一条合法（level[0] 0→9）、第二条过期（期望 old=99，实际 1）。
	// 若 apply 直接改 map 而不是工作副本，第一条会留下 9，map != before。
	const CellMapCommand cmd{.cells = {
		CellEdit{.cell = 0, .mask = kLevelBit, .oldLevel = 0, .newLevel = 9},
		CellEdit{.cell = 5, .mask = kLevelBit, .oldLevel = 99, .newLevel = 9}}};
	expectFailUnchanged(map, cmd, "命令已过期");
	CHECK(map.level[0] == before.level[0]);
}

TEST_CASE("mesh_cell_edit：placement 重叠/越界/id 保留值失败且 map 不变") {
	CellMap map = mapWithPlacement();
	Placement clash = map.placements[0];
	clash.id = 2;  // 足迹与 id=1 完全重叠
	const CellMapCommand overlap{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Add, .after = clash}}};
	expectFailUnchanged(map, overlap, "重叠");
	Placement outside = map.placements[0];
	outside.id = 3;
	outside.cellX = 3;  // 3+2 > 4
	const CellMapCommand oob{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Add, .after = outside}}};
	expectFailUnchanged(map, oob, "足迹越界");
	Placement reserved = map.placements[0];
	reserved.id = 0;
	const CellMapCommand zeroId{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Add, .after = reserved}}};
	expectFailUnchanged(map, zeroId, "保留值");
	const CellMapCommand duplicateAdd{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Add, .after = map.placements[0]}}};
	expectFailUnchanged(map, duplicateAdd, "已存在");
}

TEST_CASE("mesh_cell_edit：重复 cell / Modify 改 id / apply 两次第二次过期") {
	CellMap map = baseMap();
	const CellMapCommand twice{.cells = {
		CellEdit{.cell = 5, .mask = kLevelBit, .oldLevel = 1, .newLevel = 7},
		CellEdit{.cell = 5, .mask = kLevelBit, .oldLevel = 1, .newLevel = 8}}};
	expectFailUnchanged(map, twice, "出现两次");
	expectFailUnchanged(map, twice, "出现两次", true);

	CellMap withPlacement = mapWithPlacement();
	const Placement original = withPlacement.placements[0];
	Placement changedId = original;
	changedId.id = 9;
	const CellMapCommand badModify{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Modify, .before = original, .after = changedId}}};
	expectFailUnchanged(withPlacement, badModify, "before.id=1 != after.id=9");

	const CellMapCommand once{.cells = {CellEdit{.cell = 5, .mask = kLevelBit,
		.oldLevel = 1, .newLevel = 7}}};
	REQUIRE(applyCommand(withPlacement, once).has_value());
	const CellMap afterFirst = withPlacement;
	expectFailUnchanged(withPlacement, once, "命令已过期");
	CHECK(withPlacement == afterFirst);
}

TEST_CASE("mesh_cell_edit：空命令 apply/revert 成功空操作、不标脏") {
	CellMap map = baseMap();
	const CellMap before = map;
	ChunkDirtySet dirty(1500, 1500);
	const CellMapCommand empty;
	CHECK(empty.empty());
	REQUIRE(applyCommand(map, empty, &dirty).has_value());
	CHECK(map == before);
	CHECK(!dirty.any());
	REQUIRE(revertCommand(map, empty, &dirty).has_value());
	CHECK(map == before);
	CHECK(!dirty.any());
}

TEST_CASE("mesh_cell_edit：脏块标记（边界格 + 跨块足迹 + apply/revert 同集合）") {
	CellMap map = makeCellMap(1500, 1500);
	const CellMap before = map;
	CellMapCommand cmd;
	cmd.cells.push_back(CellEdit{.cell = 63 * 1500u + 63u, .mask = kLevelBit,
		.oldLevel = 0, .newLevel = 4});
	cmd.cells.push_back(CellEdit{.cell = 64 * 1500u, .mask = kLevelBit,
		.oldLevel = 0, .newLevel = 4});
	cmd.cells.push_back(CellEdit{.cell = 1499u * 1500u + 1499u, .mask = kLevelBit,
		.oldLevel = 0, .newLevel = 4});
	Placement p;
	p.id = 1;
	p.cellX = 60;
	p.cellZ = 60;
	p.width = 8;
	p.depth = 8;
	cmd.placements.push_back(PlacementEdit{.kind = PlacementChangeKind::Add, .after = p});

	ChunkDirtySet applied(1500, 1500);
	REQUIRE(applyCommand(map, cmd, &applied).has_value());
	const std::vector<size_t> expected{0u, 1u, 24u, 25u, 575u};
	CHECK(applied.dirtyChunks() == expected);
	CHECK(applied.count() == 5u);

	ChunkDirtySet reverted(1500, 1500);
	REQUIRE(revertCommand(map, cmd, &reverted).has_value());
	CHECK(reverted.dirtyChunks() == expected);  // 同一笔的正反脏集合相同
	CHECK(map == before);
}


TEST_CASE("mesh_cell_edit：style 命令 apply/revert / 过期 / 非法值与失败零修改") {
	CellMap map = baseMap();
	const CellMap before = map;
	CellMapStyle style;
	style.exposure = 1.5;
	style.cutawayEnabled = true;
	style.cutawayHiddenGroups = std::vector<std::string>{"ceiling", "wall_n"};
	const CellMapCommand set{.style = StyleEdit{.before = std::nullopt, .after = style}};
	REQUIRE(applyCommand(map, set).has_value());
	REQUIRE(map.style.has_value());
	CHECK(map.style->exposure == 1.5);
	CHECK(map.style->cutawayEnabled == true);
	CHECK(map != before);
	REQUIRE(revertCommand(map, set).has_value());
	CHECK(map == before);
	CHECK_FALSE(map.style.has_value());

	// 第二次 apply 同一命令 = 过期（当前已无 style，before 是 nullopt 仍匹配 ⟹ 再 apply 仍成功）；
	// 改坏 before 使其过期。
	CellMapCommand stale = set;
	stale.style->before = style;
	expectFailUnchanged(map, stale, "命令已过期");
	CellMapStyle invalid;
	invalid.exposure = 0.0;
	const CellMapCommand bad{.style = StyleEdit{.before = std::nullopt, .after = invalid}};
	expectFailUnchanged(map, bad, "style.exposure");

	// 清除覆盖命令：apply/revert 双向。
	map.style = style;
	const CellMap withStyle = map;
	const CellMapCommand clear{.style = StyleEdit{.before = style, .after = std::nullopt}};
	REQUIRE(applyCommand(map, clear).has_value());
	CHECK_FALSE(map.style.has_value());
	REQUIRE(revertCommand(map, clear).has_value());
	CHECK(map == withStyle);
	CHECK(map.style == style);
}

TEST_CASE("mesh_cell_edit：style 命令不碰派生列/格子列（混合命令清空 style 同时改格）") {
	CellMap map = baseMap();
	CellMapStyle style;
	style.exposure = 1.1;
	map.style = style;
	const uint8_t bit = static_cast<uint8_t>(CellChannel::Terrain);
	const CellMapCommand cmd{
		.cells = {CellEdit{.cell = 0, .mask = bit, .oldTerrain = 5, .newTerrain = 9}},
		.style = StyleEdit{.before = style, .after = std::nullopt}};
	const CellMap before = map;
	REQUIRE(applyCommand(map, cmd).has_value());
	CHECK_FALSE(map.style.has_value());
	CHECK(map.terrain[0] == 9u);
	CHECK(map.placement == before.placement);
	REQUIRE(revertCommand(map, cmd).has_value());
	CHECK(map == before);
}

TEST_CASE("mesh_cell_edit：portal Add/Remove/Modify apply→revert（三种编辑齐）") {
	CellMap map = baseMap();
	const CellMap before = map;
	Portal p;
	p.id = 1;
	p.cellX = 0;
	p.cellZ = 0;
	p.level = 0;
	p.radiusM = 1.0;
	p.targetScene = "village";
	const CellMapCommand add{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Add, .after = p}}};
	REQUIRE(applyCommand(map, add).has_value());
	REQUIRE(map.portals.size() == 1u);
	CHECK(map.portals[0] == p);
	REQUIRE(revertCommand(map, add).has_value());
	CHECK(map == before);

	REQUIRE(applyCommand(map, add).has_value());
	const CellMapCommand remove{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Remove, .before = p}}};
	REQUIRE(applyCommand(map, remove).has_value());
	CHECK(map.portals.empty());
	REQUIRE(revertCommand(map, remove).has_value());
	REQUIRE(map.portals.size() == 1u);
	CHECK(map.portals[0] == p);

	Portal changed = p;
	changed.radiusM = 2.5;
	changed.spawn.cameraMode = "fps";
	const CellMapCommand modify{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Modify, .before = p, .after = changed}}};
	REQUIRE(applyCommand(map, modify).has_value());
	CHECK(map.portals[0] == changed);
	REQUIRE(revertCommand(map, modify).has_value());
	CHECK(map.portals[0] == p);
}

TEST_CASE("mesh_cell_edit：portal 非法/过期/id 改动失败且 map 不变") {
	CellMap map = baseMap();
	Portal p;
	p.id = 1;
	p.cellX = 0;
	p.cellZ = 0;
	p.targetScene = "village";
	const CellMapCommand add{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Add, .after = p}}};
	REQUIRE(applyCommand(map, add).has_value());
	const CellMap with = map;
	const CellMapCommand duplicate{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Add, .after = p}}};
	expectFailUnchanged(map, duplicate, "已存在");
	Portal outside = p;
	outside.id = 2;
	outside.cellX = 99;
	const CellMapCommand oob{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Add, .after = outside}}};
	expectFailUnchanged(map, oob, "越界");
	Portal changedId = p;
	changedId.id = 5;
	const CellMapCommand modifyId{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Modify, .before = p, .after = changedId}}};
	expectFailUnchanged(map, modifyId, "before.id=1 != after.id=5");
	Portal stale = p;
	stale.radiusM = 9.0;
	const CellMapCommand modifyStale{.portals = {PortalEdit{
		.kind = PlacementChangeKind::Modify, .before = stale, .after = stale}}};
	expectFailUnchanged(map, modifyStale, "before 不一致");
	CHECK(map == with);
}

TEST_CASE("mesh_cell_edit：portal 按 id 升序插入、反序撤销（一笔两条）") {
	CellMap map = baseMap();
	Portal high;
	high.id = 3;
	high.targetScene = "s3";
	Portal low;
	low.id = 1;
	low.targetScene = "s1";
	const CellMapCommand cmd{.portals = {
		PortalEdit{.kind = PlacementChangeKind::Add, .after = high},
		PortalEdit{.kind = PlacementChangeKind::Add, .after = low}}};
	const CellMap before = map;
	REQUIRE(applyCommand(map, cmd).has_value());
	REQUIRE(map.portals.size() == 2u);
	CHECK(map.portals[0].id == 1u);
	CHECK(map.portals[1].id == 3u);
	REQUIRE(revertCommand(map, cmd).has_value());
	CHECK(map == before);
}

TEST_CASE("mesh_cell_edit：link Add/Remove/Modify apply→revert 与 canonical 插入") {
	CellMap map = baseMap();
	const CellMap before = map;
	CellLink link;
	link.fromCell = 5;
	link.toCell = 0;
	link.fromLevel = 1;
	link.toLevel = 0;
	link.kind = LinkKind::Stairs;
	const CellMapCommand add{.links = {LinkEdit{
		.kind = PlacementChangeKind::Add, .after = link}}};
	REQUIRE(applyCommand(map, add).has_value());
	REQUIRE(map.links.size() == 1u);
	CHECK(map.links[0] == link);
	REQUIRE(revertCommand(map, add).has_value());
	CHECK(map == before);

	REQUIRE(applyCommand(map, add).has_value());
	const CellMapCommand remove{.links = {LinkEdit{
		.kind = PlacementChangeKind::Remove, .before = link}}};
	REQUIRE(applyCommand(map, remove).has_value());
	CHECK(map.links.empty());
	REQUIRE(revertCommand(map, remove).has_value());
	CHECK(map.links.size() == 1u);

	CellLink changed = link;
	changed.kind = LinkKind::Ramp;
	const CellMapCommand modify{.links = {LinkEdit{
		.kind = PlacementChangeKind::Modify, .before = link, .after = changed}}};
	REQUIRE(applyCommand(map, modify).has_value());
	CHECK(map.links[0] == changed);
	REQUIRE(revertCommand(map, modify).has_value());
	CHECK(map.links[0] == link);
}

TEST_CASE("mesh_cell_edit：link 非法（重复/越界/自环/坏 kind/过期）失败且 map 不变") {
	CellMap map = baseMap();
	CellLink link;
	link.fromCell = 0;
	link.toCell = 1;
	link.kind = LinkKind::Stairs;
	REQUIRE(applyCommand(map, CellMapCommand{.links = {LinkEdit{
		.kind = PlacementChangeKind::Add, .after = link}}}).has_value());
	expectFailUnchanged(map, CellMapCommand{.links = {LinkEdit{
		.kind = PlacementChangeKind::Add, .after = link}}}, "已存在");
	CellLink outside = link;
	outside.toCell = 99;
	expectFailUnchanged(map, CellMapCommand{.links = {LinkEdit{
		.kind = PlacementChangeKind::Add, .after = outside}}}, "端点越界");
	CellLink loop = link;
	loop.toCell = loop.fromCell;
	expectFailUnchanged(map, CellMapCommand{.links = {LinkEdit{
		.kind = PlacementChangeKind::Add, .after = loop}}}, "自环");
	CellLink badKind = link;
	badKind.fromCell = 2;
	badKind.toCell = 3;
	badKind.kind = static_cast<LinkKind>(99);
	expectFailUnchanged(map, CellMapCommand{.links = {LinkEdit{
		.kind = PlacementChangeKind::Add, .after = badKind}}}, "kind=99");
	CellLink stale = link;
	stale.kind = LinkKind::Ramp;
	expectFailUnchanged(map, CellMapCommand{.links = {LinkEdit{
		.kind = PlacementChangeKind::Modify, .before = stale, .after = stale}}}, "不存在");
}

}  // namespace Knodax
