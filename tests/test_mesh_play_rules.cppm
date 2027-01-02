module;
#include <doctest/doctest.h>
#include <algorithm>          // std::fill（铺 flags 列）
#include <initializer_list>   // modules 环境坑：花括号列表不随 import 带进来
/**
 * test_mesh_play_rules —— 试玩**格子规则查询层**的机器判据（kdxgame，零设备、毫秒级）。
 *
 * 被测 = kdx/game/mesh_editor/play/mesh_play_rules.cppm。夹具 = 手工铺的 8×8 小图（unit 0.5、
 * origin (-2,-2)、一条 2×2 宝箱摆在 (4,2) ⟹ 占 (4,2)(5,2)(4,3)(5,3)）；期望值全部闭式手算。
 *
 * 🔴 **本文件不测玩法状态机**（走格顺序、progress、朝向、E 射程判定都不在这里）：那些住
 * `kdx/data/scripts/play_demo.lua`（用户裁决：游戏逻辑用 Lua），判据 = tests/test_play_script.cppm
 * （真脚本 + 真宿主）与端到端截图。本文件只钉"Lua 拿不到的那部分事实"——查询判据一旦漂了，
 * 脚本再正确也会走进宝箱或涉水。
 *
 * ## 变异红线（改哪个 → 哪条红）
 *  M1 `cellWalkable` 删掉 `(flags & Walkable) == 0` 那条 ⟹ 「Walkable 位是必要条件」红（水域照走）。
 *  M2 `cellWalkable` 删掉 `placement == kNoPlacement` 那条 ⟹ 「footprint 挡人」红
 *     （规则层认为能走进宝箱，而画面上箱子明明在那儿 = 两份真相）。
 *  M3 `cellInBounds` 的上界从 `< width/height` 放宽成 `<=` ⟹ 「越界格查询」红
 *     （越界一格被当作界内、读到相邻行的合法内存，`cellWalkable(8,0)` 会返回 true）。
 *  M4 `canStep` 去掉跨层 link 查询（层号不同也放行）⟹ 「无 link 的跨层拒绝」红。
 *  M5 `hasLevelLink` 只查正向（删掉 backward 那半边）⟹ 「下坡是同一条事实」红。
 *  M6 `cellCenterWorld` 的 `+ 0.5` 漏掉（拿格角当格心）⟹ 闭式坐标用例红（0.25 m 偏移）。
 * 实测至少三条：见交付报告（改哪行 / 哪条 CHECK 红 / 已还原）。
 */
export module test_mesh_play_rules;

import kdxstd;
import mesh_cell_map;       // CellMap / makeCellMap / Placement / cell_flags / rebuildPlacementColumn / CellLink
import mesh_play_rules;     // 被判据模块

namespace Knodax {
namespace {

constexpr uint32_t kChestAsset = 11u;
constexpr uint32_t kHeroAsset = 10u;
constexpr double kUnit = 0.5;

/** 8×8 全可走 + 一条 2×2 宝箱摆在 (4,2)（id=7，占 (4,2)(5,2)(4,3)(5,3)）。 */
CellMap worldOf() {
	CellMap map = makeCellMap(8, 8, kUnit);
	map.originX = -2.0;
	map.originZ = -2.0;
	map.baseY = 0.0;
	map.levelHeight = 0.5;
	std::fill(map.flags.begin(), map.flags.end(), cell_flags::Walkable);
	map.placements = {Placement{.id = 7, .asset = kChestAsset, .cellX = 4, .cellZ = 2,
		.width = 2, .depth = 2, .level = 0, .yaw = 0, .scale = 1.0}};
	REQUIRE(rebuildPlacementColumn(map).has_value());
	return map;
}

}  // namespace

TEST_CASE("格查询：越界 / 层号 / 标志 / 派生列各自的安全默认值（M3）") {
	const CellMap map = worldOf();
	CHECK(cellInBounds(map, 7, 7) == true);
	CHECK(cellInBounds(map, 8, 0) == false);
	CHECK(cellInBounds(map, 0, 8) == false);
	CHECK(cellInBounds(map, -1, 0) == false);
	CHECK(levelAt(map, 0, 0) == 0);
	CHECK(levelAt(map, -1, 0) == -1);          // 越界 = -1，区别于"这格在第 0 层"
	CHECK(flagsAt(map, 99, 99) == 0);          // 越界 = 一位都没置 = 不可走（落在安全侧）
	CHECK(placementAt(map, 4, 2) == 7);        // 派生列由唯一生成函数 rebuild 填
	CHECK(placementAt(map, 5, 3) == 7);
	CHECK(placementAt(map, 0, 0) == kNoPlacement);
	CHECK(placementAt(map, -3, -3) == kNoPlacement);
	CHECK(cellWalkable(map, 8, 0) == false);   // 越界一格也不许"碰巧"可走
	CHECK(cellWalkable(map, -1, 4) == false);
	CHECK(cellNumber(map, 3, 2) == map.index(3, 2));   // 与 CellMap::index 同一公式
	CHECK(canStep(map, 7, 7, 8, 7) == false);  // 越界目标
}

TEST_CASE("cellWalkable：Walkable 位是必要条件（Water 位不算）；Blocked 一票否决（M1）") {
	CellMap map = worldOf();
	REQUIRE(cellWalkable(map, 1, 1) == true);
	// 水：只有 Water 位、没有 Walkable 位（村庄 terrain 里的真实形态）⟹ 不可走。
	map.flags[map.index(1, 1)] = cell_flags::Water;
	CHECK(cellWalkable(map, 1, 1) == false);
	// 明确标阻挡：同时带 Walkable 位也不许走（"一边说能走一边说不能"落在安全侧）。
	map.flags[map.index(1, 1)] = cell_flags::Walkable | cell_flags::Blocked;
	CHECK(cellWalkable(map, 1, 1) == false);
	// 坡道位是外观，不单独构成可走。
	map.flags[map.index(1, 1)] = cell_flags::Ramp;
	CHECK(cellWalkable(map, 1, 1) == false);
	CHECK(flagsAt(map, 1, 1) == cell_flags::Ramp);
}

TEST_CASE("cellWalkable：摆放 footprint 挡人（M2）；足迹外一格反向对照") {
	const CellMap map = worldOf();
	CHECK(cellWalkable(map, 4, 2) == false);   // 宝箱足迹最小角
	CHECK(cellWalkable(map, 5, 3) == false);   // 足迹对角
	CHECK(cellWalkable(map, 4, 3) == false);
	CHECK(cellWalkable(map, 4, 4) == true);    // 足迹正前方一格（反向半边：防"恒拒"冒充判据）
	CHECK(cellWalkable(map, 3, 2) == true);    // 足迹左侧一格
	CHECK(canStep(map, 3, 3, 4, 3) == false);  // 走不进足迹
	CHECK(canStep(map, 3, 4, 4, 4) == true);   // 走到足迹正前方那格
}

TEST_CASE("canStep：同层正交可走；斜走/跳格/原地一律拒") {
	const CellMap map = worldOf();
	CHECK(canStep(map, 4, 6, 4, 5) == true);   // 正交同层（向北）
	CHECK(canStep(map, 4, 6, 3, 6) == true);
	CHECK(canStep(map, 4, 6, 4, 7) == true);
	CHECK(canStep(map, 4, 6, 5, 6) == true);
	CHECK(canStep(map, 4, 6, 5, 5) == false);  // 斜走（|dx|+|dz| = 2）
	CHECK(canStep(map, 4, 6, 4, 4) == false);  // 一次跨两格
	CHECK(canStep(map, 4, 6, 4, 6) == false);  // "迈一步"到脚下不是移动
	CHECK(canStep(map, 4, 6, 1, 6) == false);  // 跨三格
}

TEST_CASE("canStep 跨层：层号不同必须有显式 link，双向命中都算（M4 / M5）") {
	CellMap map = worldOf();
	map.level[map.index(6, 6)] = 1;            // (6,6) 抬到第 1 层，但**没**写 link
	REQUIRE(levelAt(map, 6, 6) == 1);
	REQUIRE(levelAt(map, 6, 5) == 0);
	CHECK(canStep(map, 6, 5, 6, 6) == false);  // 只有高度差 ≠ 能走
	CHECK(canStep(map, 6, 6, 6, 5) == false);
	CHECK(hasLevelLink(map, 6, 5, 0, 6, 6, 1) == false);
	map.links = {CellLink{.fromCell = static_cast<uint32_t>(map.index(6, 5)), .fromLevel = 0,
		.toCell = static_cast<uint32_t>(map.index(6, 6)), .toLevel = 1,
		.kind = LinkKind::Stairs}};
	CHECK(canStep(map, 6, 5, 6, 6) == true);   // 正向命中（上坡）
	CHECK(canStep(map, 6, 6, 6, 5) == true);   // 反向命中（下坡 = 同一条事实，M5）
	CHECK(hasLevelLink(map, 6, 5, 0, 6, 6, 1) == true);
	CHECK(hasLevelLink(map, 6, 5, 0, 7, 5, 1) == false);  // 别的格子对不上号
	CHECK(hasLevelLink(map, 6, 5, 1, 6, 6, 1) == false);  // 层号错一位也不算
	// link 在场但目标格不可站（被摆放占着）仍然拒：link 不是通行豁免。
	CellMap blocked = worldOf();
	blocked.links = {CellLink{.fromCell = static_cast<uint32_t>(blocked.index(4, 1)),
		.fromLevel = 0, .toCell = static_cast<uint32_t>(blocked.index(4, 2)), .toLevel = 0,
		.kind = LinkKind::Ramp}};
	CHECK(canStep(blocked, 4, 1, 4, 2) == false);
}

TEST_CASE("格心/层高/摆放中心的闭式坐标（期望值手算，不抄被测实现；M6）") {
	const CellMap map = worldOf();
	double x = 0.0, z = 0.0;
	cellCenterWorld(map, 4, 6, x, z);
	CHECK(x == doctest::Approx(-2.0 + 4.5 * kUnit));   // = 0.25
	CHECK(z == doctest::Approx(-2.0 + 6.5 * kUnit));   // = 1.25
	cellCenterWorld(map, 0, 0, x, z);
	CHECK(x == doctest::Approx(-1.75));                // 格角 = origin ⟹ 格心要 +0.5 格
	CHECK(z == doctest::Approx(-1.75));
	CHECK(unitMeters(map) == doctest::Approx(kUnit));
	CHECK(levelHeight(map) == doctest::Approx(0.5));
	CHECK(levelSurfaceY(map, 0) == doctest::Approx(0.0));
	CHECK(levelSurfaceY(map, 3) == doctest::Approx(1.5));
	const Placement* chest = findPlacementByAsset(map, kChestAsset);
	REQUIRE(chest != nullptr);
	CHECK(chest->id == 7u);
	CHECK(placementLevel(*chest) == 0);
	placementCenterWorld(map, *chest, x, z);
	CHECK(x == doctest::Approx(-2.0 + (4.0 + 2.0 * 0.5) * kUnit));  // = 0.5
	CHECK(z == doctest::Approx(-2.0 + (2.0 + 2.0 * 0.5) * kUnit));  // = -0.5
	CHECK(findPlacementByAsset(map, kHeroAsset) == nullptr);  // 主角不在 doc 里（试玩自己放）
}

TEST_CASE("yaw 90 的摆放：足迹中心按交换后的矩形算（与 footprintOf 同源）") {
	CellMap map = worldOf();
	map.placements.push_back(Placement{.id = 8, .asset = 9, .cellX = 1, .cellZ = 5,
		.width = 3, .depth = 1, .level = 0, .yaw = 90, .scale = 1.0});
	REQUIRE(rebuildPlacementColumn(map).has_value());
	const Placement* turned = findPlacementByAsset(map, 9u);
	REQUIRE(turned != nullptr);
	double x = 0.0, z = 0.0;
	placementCenterWorld(map, *turned, x, z);
	// yaw=90 ⟹ 足迹 = 1×3（w/d 交换）⟹ 中心 = (1+0.5, 5+1.5) 格 = (-1.75, -0.25)
	CHECK(x == doctest::Approx(-2.0 + 1.5 * kUnit));
	CHECK(z == doctest::Approx(-2.0 + 6.5 * kUnit));
	CHECK(cellWalkable(map, 1, 6) == false);   // 交换后的足迹确实占住 (1,6)
	CHECK(cellWalkable(map, 2, 6) == true);    // 而不是原来的 3×1 那条带
}

}  // namespace Knodax
