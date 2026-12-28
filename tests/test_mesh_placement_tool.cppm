module;
#include <doctest/doctest.h>
#include <initializer_list>  // modules 环境坑：initializer_list 不随 import 带进来
#include <glm/glm.hpp>      // cellUnderRay 的射线形参类型
/**
 * test_mesh_placement_tool —— 摆放工具纯函数与 checkPlacement 的判据（kdxgame，纯 CPU）。
 *
 * ## 失效形态（这些错都不崩，只会把建筑放到错格/错层/错尺寸）
 * 吸附 floor 写成 round/trunc → 拖到格中间跳格；漏掉负坐标或右/下边界检查 → uint32
 * 回绕把图外点击变成图内摆放。层号取最低层 → 建筑埋进地形；flat 写死 → 起伏地形
 * 看不到。适配占格 min→max、漏 clamp、「1.1 米一格」算错 → 资产放大到填满地图。
 * 旋转漏规范化负步/4 的倍数 → yaw 落到非法值，派生足迹随之错。预检少查一个字段
 * → 坏 doc 混进会话。每条错都先给一个"错法绝不可能产出"的哨兵再断言。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 `snapCorner` floor→ceil/trunc → 「格边界吸附」红。
 *  M2 `snapCorner` 去掉负坐标或右/下边界判断 → 「图外点击被拒」红。
 *  M3 `levelsUnder` highest/lowest 取反或 flat 写死 → 「层号范围与平坦判定」红。
 *  M4 `nextPlacementId` 空表从 0 起 / 漏耗尽 → 「空表=1、跳空洞、65534 耗尽」红。
 *  M5 `rotateYaw` 漏 `((steps%4)+4)%4` → 「负步与 400 步」红。
 *  M6 `fitScale` min→max → 「2.2×3.2 放 2×3@0.33 = 0.30」红。
 *  M7 `fitScale`/`scaledScale` 漏 clamp → 「上下界钳住」红。
 *  M8 `scaledScale` 非法 factor 静默返回原值 → 「非法 factor 报 Error」红。
 *  M9 `checkPlacement` 漏 yaw/scale/script/重叠/ignoreId → 「全字段反向」红。
 *  M10 `cellUnderRay` 的 t 符号写反 / 漏 `snapCorner`（直接拿世界米当格号）→
 *      「斜射线手算交点」「格边界吸附」「抬高平面后交点平移」三条红。
 *  M11 `pickPlacement` 漏掉 `rotate(-yaw)` 逆变换（把世界当局部直接 slab）→
 *      「yaw=90 半轴交换」红（未旋转口径的 z 半轴放不下那条射线）。
 *      注：±yaw 的符号翻转在 90° 倍数上被中心对称抵消，做不到可观测判据，
 *      所以红线钉"整个逆变换丢失"而不是"符号写反"。
 *  M12 `pickPlacement` 取"任意/最远命中"而非 t 最小 → 「两条叠放取最近 id」红。
 *  M13 `dragAnchorOffset` 不夹紧 / 无按下格不回中心格 → 「拖拽锚点偏移」红。
 *  M14 `dragTargetMin` 负分量直接 cast 回绕不拒 → 「拖拽目标最小角」红。
 *  M15 `autoFootprint` 漏 epsilon → 「刚超一点仍取 5 格」红；floor/trunc →
 *      「精确整除 4×6」或「至少 1 格」红。
 *  M16 `draggedPlacement` 不取目标足迹最高层 / 越界不拒 → 「拖拽落位」红。
 *  M17 `planPlacement` 层取 lowest / 不分配 id / 越界不拒 → 「放置规划」红。
 *
 * ## 期望值出处
 * 0.33 米例：min(2*0.33/2.2, 3*0.33/3.2) = min(0.30, 0.309375) = 0.30；
 * 1.1 米例：min(2.2/2.2, 3.3/3.2) = min(1.0, 1.03125) = **1.0**（任务书里的
 * "1.0009?" 是没算完的猜测，按闭式解取 1.0）。研究文档 §3.3 还提到高度项，
 * 本 API 按任务书只吃 w/d，height 仅做有限性校验。
 * pickPlacement 的 t = 盒局部 slab 的最大进入值（方向与 cellUnderRay 一样不归一化），
 * OBB 中心/半轴来自 `mesh_cell_apply::placementTransform` 的同一套几何：
 * 中心 = origin + (格+半足迹)×unit，y = baseY + level×levelHeight + 视觉高度/2；
 * yaw 逆变换是 glm::rotate(-yaw)，因为世界→局部要用旋转矩阵的逆。
 */
export module test_mesh_placement_tool;

import kdxstd;
import mesh_cell_map;
import mesh_placement_tool;

namespace Knodax {
namespace {

/** 5×5 地形：左下角一小块平层，右上起伏；摆放为空。 */
CellMap terrainMap() {
	CellMap map = makeCellMap(5, 5, 0.33);
	map.level.assign({1, 1, 2, 2, 2,
		              1, 1, 2, 3, 3,
		              4, 4, 2, 3, 3,
		              4, 5, 5, 5, 3,
		              4, 5, 5, 5, 5});
	return map;
}

/** OBB 用例的地图：8×8 格、unit=levelHeight=0.5 ⟹ 世界 [0,4)²，中心 = (格+半足迹)×0.5。 */
CellMap obbMap() {
	CellMap map = makeCellMap(8, 8, 0.5);
	map.levelHeight = 0.5;
	return map;
}

/** 2×2 足迹、asset=1、scale=1 的一条摆放；中心 y 由资产的视觉高度决定。 */
Placement obbPlacement(uint32_t id, uint32_t cellX, uint32_t cellZ, uint16_t yaw = 0) {
	Placement p;
	p.id = id;
	p.asset = 1;
	p.cellX = cellX;
	p.cellZ = cellZ;
	p.width = 2;
	p.depth = 2;
	p.yaw = yaw;
	p.scale = 1.0;
	return p;
}

Placement samplePlacement(uint32_t id) {
	Placement p;
	p.id = id;
	p.asset = 7;
	p.cellX = 1;
	p.cellZ = 1;
	p.width = 2;
	p.depth = 2;
	p.level = 1;
	return p;
}

/** 失败时错误串必须带各自字段名（两两可辨，不靠调用点猜是哪条规则）。 */
template <class T>
void expectError(const std::expected<T, std::string>& result, std::string_view needle) {
	REQUIRE(!result.has_value());
	CHECK(result.error().find(needle) != std::string::npos);
}

void expectCheckError(const CellMap& map, const Placement& p, std::string_view needle,
	std::optional<uint32_t> ignoreId = std::nullopt) {
	const auto result = checkPlacement(map, p, ignoreId);
	REQUIRE(!result.has_value());
	CHECK(result.error().find(needle) != std::string::npos);
}

}  // namespace

TEST_CASE("mesh_placement_tool：吸附 floor 边界、origin、unit 0.33") {
	CellMap map = makeCellMap(4, 4, 0.33);  // 格 0 起点 = 世界 (0,0)
	const auto at00 = snapCorner(map, 0.0, 0.0);
	REQUIRE(at00.has_value());
	CHECK(*at00 == CellCorner{.x = 0, .z = 0});  // 锚点先钉初值
	const auto at11 = snapCorner(map, 0.33, 0.66);
	REQUIRE(at11.has_value());
	CHECK(*at11 == CellCorner{.x = 1, .z = 2});  // M1：round 到 1/1 或 ceil 到 1/2 会红
	const auto inside = snapCorner(map, 0.659, 0.329);  // 格内也 floor 到本格
	REQUIRE(inside.has_value());
	CHECK(*inside == CellCorner{.x = 1, .z = 0});
}

TEST_CASE("mesh_placement_tool：负坐标、右/下界外、非有限输入被拒") {
	CellMap map = makeCellMap(4, 4, 0.33);
	CHECK(!snapCorner(map, -0.001, 0.0).has_value());       // 左界外
	CHECK(!snapCorner(map, 0.0, -0.001).has_value());       // 上界外
	CHECK(!snapCorner(map, 4 * 0.33, 0.0).has_value());     // 右界外（恰好落在边界）
	CHECK(!snapCorner(map, 0.0, 4 * 0.33).has_value());     // 下界外
	CHECK(!snapCorner(map, std::numeric_limits<double>::quiet_NaN(), 0.0).has_value());

	map.originX = 0.25;  // 非整数 origin
	map.originZ = -0.5;
	map.unitMeters = 0.5;  // 二进制精确，避免边界浮点抖动
	const auto shifted = snapCorner(map, 0.25, -0.5);
	REQUIRE(shifted.has_value());
	CHECK(*shifted == CellCorner{.x = 0, .z = 0});
	const auto shifted1 = snapCorner(map, 0.75, 0.0);
	REQUIRE(shifted1.has_value());
	CHECK(*shifted1 == CellCorner{.x = 1, .z = 1});
	CHECK(!snapCorner(map, 0.24, 0.0).has_value());  // origin 左边
	CHECK(!snapCorner(map, 2.25, 0.0).has_value());  // origin + 4*unit
}

TEST_CASE("mesh_placement_tool：足迹层号最高/最低/平坦与越界") {
	const CellMap map = terrainMap();
	const auto mixed = levelsUnder(map, CellRect{.x = 0, .z = 0, .width = 5, .depth = 5});
	REQUIRE(mixed.has_value());
	CHECK(mixed->highest == 5u);
	CHECK(mixed->lowest == 1u);
	CHECK(!mixed->flat);  // M3：取最低层当默认落层会错
	const auto flat = levelsUnder(map, CellRect{.x = 0, .z = 0, .width = 2, .depth = 2});
	REQUIRE(flat.has_value());
	CHECK(*flat == FootprintLevels{.highest = 1, .lowest = 1, .flat = true});
	const auto strip = levelsUnder(map, CellRect{.x = 2, .z = 0, .width = 1, .depth = 3});
	REQUIRE(strip.has_value());
	CHECK(*strip == FootprintLevels{.highest = 2, .lowest = 2, .flat = true});
	CHECK(!levelsUnder(map, CellRect{.x = 5, .z = 0, .width = 1, .depth = 1}).has_value());
	CHECK(!levelsUnder(map, CellRect{.x = 0, .z = 4, .width = 1, .depth = 2}).has_value());
	CHECK(!levelsUnder(map, CellRect{.x = 0, .z = 0, .width = 0, .depth = 0}).has_value());
}

TEST_CASE("mesh_placement_tool：id 分配空表=1、跳空洞取 max+1、耗尽报错") {
	CellMap map = makeCellMap(2, 2);
	const auto first = nextPlacementId(map);
	REQUIRE(first.has_value());
	CHECK(*first == 1u);  // M4：从 0 起会红（0 是保留值）
	for (uint32_t id : {1u, 3u, 7u}) {
		Placement p = samplePlacement(id);
		p.width = 1;
		p.depth = 1;
		p.cellX = 0;
		p.cellZ = 0;
		map.placements.push_back(p);
	}
	const auto next = nextPlacementId(map);
	REQUIRE(next.has_value());
	CHECK(*next == 8u);
	map.placements.back().id = 65534;
	const auto exhausted = nextPlacementId(map);
	REQUIRE(!exhausted.has_value());
	CHECK(exhausted.error().find("空间耗尽") != std::string::npos);
}

TEST_CASE("mesh_placement_tool：yaw 四档、正/负/400 步与非法基准") {
	const auto check = [](uint16_t yaw, int steps, uint16_t expected) {
		const auto result = rotateYaw(yaw, steps);
		REQUIRE(result.has_value());
		CHECK(*result == expected);
	};
	check(0, 1, 90);
	check(90, 1, 180);
	check(180, 1, 270);
	check(270, 1, 0);
	check(0, 2, 180);
	check(0, 4, 0);
	check(0, -1, 270);    // M5：漏负数规范化会红
	check(90, -5, 0);    // 90° - 450° = -360° ≡ 0°
	check(90, 400, 90);   // 4 的倍数 = 原值
	const auto bad = rotateYaw(45, 1);
	REQUIRE(!bad.has_value());
	CHECK(bad.error().find("yaw=45") != std::string::npos);
}

TEST_CASE("mesh_placement_tool：2.2×3.2 资产适配 2×3 占格闭式解与上下界") {
	const PlacementBounds asset{.width = 2.2, .depth = 3.2, .height = 4.0};
	const auto small = fitScale(asset, 2, 3, 0.33);
	REQUIRE(small.has_value());
	CHECK(*small == doctest::Approx(0.30));  // M6：min→max 得到 0.309375，红
	const auto large = fitScale(asset, 2, 3, 1.1);
	REQUIRE(large.has_value());
	CHECK(*large == doctest::Approx(1.0));  // 任务书 1.0009? 的闭式解是 1.0
	const auto upper = fitScale(asset, 500, 500, 100.0);
	REQUIRE(upper.has_value());
	CHECK(*upper == kMaxPlacementScale);     // M7：漏 clamp 得到 22727，红
	const PlacementBounds huge{.width = 100.0, .depth = 100.0, .height = 100.0};
	const auto lower = fitScale(huge, 1, 1, 0.01);
	REQUIRE(lower.has_value());
	CHECK(*lower == kMinPlacementScale);
}

TEST_CASE("mesh_placement_tool：适配与手柄的反向用例错误串两两可辨") {
	const PlacementBounds asset{.width = 2.2, .depth = 3.2, .height = 4.0};
	expectError(fitScale(PlacementBounds{.width = 0.0}, 2, 3, 0.33), "bounds.width");
	expectError(fitScale(PlacementBounds{.depth = 0.0}, 2, 3, 0.33), "bounds.depth");
	expectError(fitScale(PlacementBounds{.height = 0.0}, 2, 3, 0.33), "bounds.height");
	expectError(fitScale(asset, 0, 3, 0.33), "w=0");
	expectError(fitScale(asset, 2, 0, 0.33), "d=0");
	expectError(fitScale(asset, 2, 3, 0.0), "unit_meters");
	expectError(fitScale(asset, 2, 3, std::numeric_limits<double>::quiet_NaN()),
		"unit_meters");
	const auto nanBounds = PlacementBounds{
		.width = std::numeric_limits<double>::quiet_NaN(), .depth = 3.2, .height = 4.0};
	expectError(fitScale(nanBounds, 2, 3, 0.33), "bounds.width");
}

TEST_CASE("mesh_placement_tool：自动足迹 ceil、epsilon 边界与至少 1 格") {
	const auto exact = autoFootprint({.width = 2.0, .depth = 3.0, .height = 1.0}, 0.5);
	REQUIRE(exact.has_value());
	CHECK(*exact == FootprintCells{.width = 4, .depth = 6});  // 精确整除不多进位
	// 恰好整除但商带浮点噪声（5.0000000002）：不减 epsilon 会 ceil 成 6 格。
	const auto noisy = autoFootprint({.width = 2.5000000001, .depth = 1.0}, 0.5);
	REQUIRE(noisy.has_value());
	CHECK(*noisy == FootprintCells{.width = 5, .depth = 2});  // M15
	const auto justOver = autoFootprint({.width = 2.5001, .depth = 1.0}, 0.5);
	REQUIRE(justOver.has_value());
	CHECK(*justOver == FootprintCells{.width = 6, .depth = 2});  // 真超一格 = 进位
	const auto tiny = autoFootprint({.width = 0.1, .depth = 0.1}, 1.0);
	REQUIRE(tiny.has_value());
	CHECK(*tiny == FootprintCells{.width = 1, .depth = 1});  // 至少 1 格，不许变 0
}

TEST_CASE("mesh_placement_tool：自动足迹反向用例点名字段") {
	expectError(autoFootprint({.width = 0.0, .depth = 1.0}, 0.5), "bounds.width");
	expectError(autoFootprint({.width = 1.0, .depth = -1.0}, 0.5), "bounds.depth");
	expectError(autoFootprint({.width = std::numeric_limits<double>::infinity(),
		.depth = 1.0}, 0.5), "bounds.width");
	expectError(autoFootprint({.width = 1.0, .depth = 1.0}, 0.0), "unit_meters");
	expectError(autoFootprint({.width = 1.0, .depth = 1.0},
		std::numeric_limits<double>::quiet_NaN()), "unit_meters");
}

TEST_CASE("mesh_placement_tool：缩放手柄 5% 往返、clamp、非法 factor 报错") {
	const auto up = scaledScale(1.0, 1.05);
	REQUIRE(up.has_value());
	CHECK(*up == doctest::Approx(1.05));
	const auto back = scaledScale(*up, 0.95);
	REQUIRE(back.has_value());
	CHECK(*back == doctest::Approx(0.9975));
	const auto capped = scaledScale(99.0, 1.05);
	REQUIRE(capped.has_value());
	CHECK(*capped == kMaxPlacementScale);  // M7：漏 clamp 得到 103.95
	const auto floored = scaledScale(0.02, 0.1);
	REQUIRE(floored.has_value());
	CHECK(*floored == kMinPlacementScale);
	expectError(scaledScale(std::numeric_limits<double>::quiet_NaN(), 1.05), "scale 非正或非有限");
	expectError(scaledScale(1.0, 0.0), "factor 非正或非有限");
	expectError(scaledScale(1.0, -1.0), "factor 非正或非有限");
	expectError(scaledScale(1.0, std::numeric_limits<double>::infinity()),
		"factor 非正或非有限");  // M8：静默返回原值这里红
}

TEST_CASE("mesh_placement_tool：cellUnderRay 垂直命中、格边界与格中心") {
	const CellMap map = makeCellMap(6, 6, 0.5);  // 世界 [0,3)²，格号 = floor(world/0.5)
	const auto hit = cellUnderRay(map, {0.75, 3.0, 1.25}, {0.0, -1.0, 0.0}, 0.0);
	REQUIRE(hit.has_value());
	CHECK(*hit == CellCorner{.x = 1, .z = 2});  // t=3 ⟹ (0.75, 1.25)
	const auto edge = cellUnderRay(map, {1.0, 2.0, 1.0}, {0.0, -1.0, 0.0}, 0.0);
	REQUIRE(edge.has_value());
	CHECK(*edge == CellCorner{.x = 2, .z = 2});  // M10：floor 漏掉/round 会落到 1
	const auto justBelow = cellUnderRay(map, {0.999, 2.0, 1.0}, {0.0, -1.0, 0.0}, 0.0);
	REQUIRE(justBelow.has_value());
	CHECK(*justBelow == CellCorner{.x = 1, .z = 2});

	CellMap shifted = makeCellMap(6, 6, 0.5);
	shifted.originX = -2.0;
	shifted.originZ = -2.0;
	const auto shiftedHit = cellUnderRay(shifted, {-1.25, 2.0, -0.75},
		{0.0, -1.0, 0.0}, 0.0);
	REQUIRE(shiftedHit.has_value());
	CHECK(*shiftedHit == CellCorner{.x = 1, .z = 2});  // 非整数 origin 同口径
}

TEST_CASE("mesh_placement_tool：cellUnderRay 斜射线手算 t 与交点") {
	const CellMap map = makeCellMap(6, 6, 0.5);
	// 方向不归一化：t = (0 - 2)/(-2) = 1，交点 = (1, 0.5) ⟹ 格 (2, 1)。
	const auto hit = cellUnderRay(map, {0.0, 2.0, 0.0}, {1.0, -2.0, 0.5}, 0.0);
	REQUIRE(hit.has_value());
	CHECK(*hit == CellCorner{.x = 2, .z = 1});  // M10：拿世界米 1/0.5 当格号会落 2/1 之外的数
	// 归一化后同一条几何射线应给同一格（方向缩放与 t 互抵，不是另一条拾取口径）。
	const auto norm = cellUnderRay(map, {0.0, 2.0, 0.0},
		{1.0 / std::sqrt(5.25), -2.0 / std::sqrt(5.25), 0.5 / std::sqrt(5.25)}, 0.0);
	REQUIRE(norm.has_value());
	CHECK(*norm == *hit);
}

TEST_CASE("mesh_placement_tool：cellUnderRay 平行/背后/非有限/图外一律 nullopt") {
	const CellMap map = makeCellMap(6, 6, 0.5);
	CHECK(!cellUnderRay(map, {0.0, 2.0, 0.0}, {1.0, 0.0, 0.0}, 0.0).has_value());
	CHECK(!cellUnderRay(map, {0.0, 2.0, 0.0}, {1.0, -1e-12, 0.0}, 0.0).has_value());
	CHECK(!cellUnderRay(map, {0.0, -1.0, 0.0}, {0.0, -1.0, 0.0}, 0.0).has_value());  // t=-1
	CHECK(!cellUnderRay(map, {0.0, 0.0, 0.0}, {0.0, -1.0, 0.0}, 0.0).has_value());  // t=0
	CHECK(!cellUnderRay(map, {0.0, 1.0, 0.0}, {0.0, 1.0, 0.0}, 0.0).has_value());  // t=-1
	CHECK(!cellUnderRay(map, {10.0, 2.0, 10.0}, {0.0, -1.0, 0.0}, 0.0).has_value());
	const double nan = std::numeric_limits<double>::quiet_NaN();
	const double inf = std::numeric_limits<double>::infinity();
	CHECK(!cellUnderRay(map, {0.0, 2.0, 0.0}, {1.0, nan, 0.0}, 0.0).has_value());
	CHECK(!cellUnderRay(map, {0.0, 2.0, 0.0}, {inf, -1.0, 0.0}, 0.0).has_value());
	CHECK(!cellUnderRay(map, {nan, 2.0, 0.0}, {0.0, -1.0, 0.0}, 0.0).has_value());
	CHECK(!cellUnderRay(map, {0.0, 2.0, 0.0}, {0.0, -1.0, 0.0}, inf).has_value());
}

TEST_CASE("mesh_placement_tool：cellUnderRay 抬高平面后交点按 t 平移") {
	const CellMap map = makeCellMap(6, 6, 0.5);
	// 同一射线 (0,2,0)+t(1,-1,0)：planeY=0 ⟹ t=2,x=2（格 4）；
	// planeY=1 ⟹ t=1,x=1（格 2）。两点相差正好一米 = 两格。
	const auto ground = cellUnderRay(map, {0.0, 2.0, 0.0}, {1.0, -1.0, 0.0}, 0.0);
	const auto raised = cellUnderRay(map, {0.0, 2.0, 0.0}, {1.0, -1.0, 0.0}, 1.0);
	REQUIRE(ground.has_value());
	REQUIRE(raised.has_value());
	CHECK(*ground == CellCorner{.x = 4, .z = 0});
	CHECK(*raised == CellCorner{.x = 2, .z = 0});
	CHECK(ground->x - raised->x == 2u);  // 直接钉平移量，不只钉两个绝对值
}

TEST_CASE("mesh_placement_tool：pickPlacement 盒顶命中，地面格口径会落到足迹外") {
	CellMap map = obbMap();
	map.placements.push_back(obbPlacement(7, 1, 1));
	const AssetBounds assets[]{{.asset = 1, .bounds = {.width = 1.0, .depth = 1.0,
		.height = 1.0}}};
	// 正上方垂直射线：盒 x/z [0.5,1.5]、y [0,1]，命中 t=2（顶 y=1）。
	CHECK(pickPlacement(map, {1.0, 3.0, 1.0}, {0.0, -1.0, 0.0}, assets) == std::optional{7u});
	// 斜射线从盒顶穿过：OBB 命中 t=1；同一射线的地面交点 (1.6,1.6) → 格 (3,3)，
	// 在足迹 (1..2) 之外——这就是旧口径"选不中/选到邻居"的阳性对照。
	const glm::dvec3 origin{1.2, 2.0, 1.2};
	const glm::dvec3 dir{0.2, -1.0, 0.2};
	CHECK(pickPlacement(map, origin, dir, assets) == std::optional{7u});
	const auto ground = cellUnderRay(map, origin, dir, map.baseY);
	REQUIRE(ground.has_value());
	CHECK(*ground == CellCorner{.x = 3, .z = 3});
}

TEST_CASE("mesh_placement_tool：pickPlacement 同一射线上两条盒取最近 id") {
	CellMap map = obbMap();
	// A 中心 x=1、B 中心 x=2；足迹 x=1..2 与 x=3..4 不重叠。
	map.placements.push_back(obbPlacement(1, 1, 1));
	map.placements.push_back(obbPlacement(2, 3, 1));
	const AssetBounds assets[]{{.asset = 1, .bounds = {.width = 1.0, .depth = 1.0,
		.height = 1.0}}};
	// 从 x=0 沿 +x：A 的进入 t=0.5，B 的进入 t=1.5 ⟹ 取 A。
	CHECK(pickPlacement(map, {0.0, 0.5, 1.0}, {1.0, 0.0, 0.0}, assets) == std::optional{1u});
	// 从另一侧沿 −x：B 先到（t=0.5），A 在后（t=1.5）⟹ 取 B（M12：取远端会红）。
	CHECK(pickPlacement(map, {3.0, 0.5, 1.0}, {-1.0, 0.0, 0.0}, assets) == std::optional{2u});
}

TEST_CASE("mesh_placement_tool：pickPlacement 斜向命中立面") {
	CellMap map = obbMap();
	map.placements.push_back(obbPlacement(4, 1, 1));
	const AssetBounds assets[]{{.asset = 1, .bounds = {.width = 1.0, .depth = 1.0,
		.height = 1.0}}};
	// 从侧面略抬高的方向打在 x=0.5 的立面上（t=0.5，y=0.6 在 [0,1] 内）。
	CHECK(pickPlacement(map, {0.0, 0.5, 1.0}, {1.0, 0.2, 0.0}, assets) == std::optional{4u});
}

TEST_CASE("mesh_placement_tool：pickPlacement yaw=90 半轴交换") {
	CellMap map = obbMap();
	const uint16_t yaw = 90;
	map.placements.push_back(obbPlacement(9, 3, 3, yaw));  // 中心 (2,2)
	// 资产宽 2、深 1：yaw=0 时世界半轴 (1, 0.5)，yaw=90 时交换成 (0.5, 1)。
	const AssetBounds assets[]{{.asset = 1, .bounds = {.width = 2.0, .depth = 1.0,
		.height = 1.0}}};
	// 竖射线 (2.4, 2.8)：局部 = R(-90)·(0.4, 0.8) = (-0.8, 0.4)，落在半轴 (1, 0.5) 内。
	CHECK(pickPlacement(map, {2.4, 3.0, 2.8}, {0.0, -1.0, 0.0}, assets) == std::optional{9u});
	// 同一条射线若按未旋转口径（z 半轴 0.5 < 0.8）应 miss —— 当作逆变换的反向哨兵。
	CellMap unrotated = obbMap();
	unrotated.placements.push_back(obbPlacement(9, 3, 3, 0));
	CHECK(!pickPlacement(unrotated, {2.4, 3.0, 2.8}, {0.0, -1.0, 0.0}, assets).has_value());
}

TEST_CASE("mesh_placement_tool：pickPlacement 偏开/背后/t<=0/缺尺寸一律 nullopt") {
	CellMap map = obbMap();
	map.placements.push_back(obbPlacement(5, 1, 1));
	const AssetBounds assets[]{{.asset = 1, .bounds = {.width = 1.0, .depth = 1.0,
		.height = 1.0}}};
	CHECK(!pickPlacement(map, {10.0, 3.0, 10.0}, {0.0, -1.0, 0.0}, assets).has_value());
	CHECK(!pickPlacement(map, {1.0, -1.0, 1.0}, {0.0, -1.0, 0.0}, assets).has_value());
	CHECK(!pickPlacement(map, {1.0, 0.5, 1.0}, {1.0, 0.0, 0.0}, assets).has_value());  // 盒内起步
	CHECK(!pickPlacement(map, {1.0, 3.0, 1.0}, {0.0, 0.0, 0.0}, assets).has_value());
	CHECK(!pickPlacement(map, {1.0, 3.0, 1.0}, {0.0, std::numeric_limits<double>::quiet_NaN(), 0.0},
		assets).has_value());
	// 资产尺寸表里没有该 asset：跳过摆放而不是猜一个盒。
	const AssetBounds other[]{{.asset = 99, .bounds = {.width = 1.0, .depth = 1.0,
		.height = 1.0}}};
	CHECK(!pickPlacement(map, {1.0, 3.0, 1.0}, {0.0, -1.0, 0.0}, other).has_value());
	CHECK(!pickPlacement(map, {1.0, 3.0, 1.0}, {0.0, -1.0, 0.0}, {}).has_value());
}

TEST_CASE("mesh_placement_tool：拖拽锚点偏移夹到足迹内、无按下格取中心") {
	const CellRect rect{.x = 2, .z = 1, .width = 3, .depth = 2};
	CHECK(dragAnchorOffset(rect, CellCorner{.x = 2, .z = 1}) == CellCorner{.x = 0, .z = 0});
	CHECK(dragAnchorOffset(rect, CellCorner{.x = 4, .z = 2}) == CellCorner{.x = 2, .z = 1});
	// 点在足迹外（OBB 立面/邻居格）：夹到最近的边，不产生越界偏移。
	CHECK(dragAnchorOffset(rect, CellCorner{.x = 0, .z = 0}) == CellCorner{.x = 0, .z = 0});
	CHECK(dragAnchorOffset(rect, CellCorner{.x = 9, .z = 9}) == CellCorner{.x = 2, .z = 1});  // M13
	CHECK(dragAnchorOffset(rect, std::nullopt) == CellCorner{.x = 1, .z = 1});  // 中心格
	CHECK(dragAnchorOffset(CellRect{.x = 2, .z = 1}, CellCorner{.x = 2, .z = 1})
		== CellCorner{});  // 空足迹没有可夹范围
}

TEST_CASE("mesh_placement_tool：拖拽目标最小角与负分量拒绝") {
	const auto hit = dragTargetMin(CellCorner{.x = 5, .z = 4}, CellCorner{.x = 2, .z = 1});
	REQUIRE(hit.has_value());
	CHECK(*hit == CellCorner{.x = 3, .z = 3});
	// M14：负分量 cast 回绕会变成地图另一头的巨大格号。
	CHECK(!dragTargetMin(CellCorner{.x = 1, .z = 4}, CellCorner{.x = 2, .z = 1}).has_value());
	CHECK(!dragTargetMin(CellCorner{.x = 5, .z = 0}, CellCorner{.x = 2, .z = 1}).has_value());
	CHECK(dragTargetMin(CellCorner{.x = 2, .z = 1}, CellCorner{.x = 2, .z = 1})
		== std::optional{CellCorner{}});  // 偏移等于光标格 = 原点，不是 nullopt
}

TEST_CASE("mesh_placement_tool：拖拽落位取目标足迹最高层、越界报错") {
	const CellMap map = terrainMap();  // 5×5：右下 (3..4, 3..4) 最高层 = 5
	Placement before;
	before.id = 3;
	before.asset = 7;
	before.cellX = 0;
	before.cellZ = 0;
	before.width = 2;
	before.depth = 2;
	before.level = 1;
	before.scale = 0.5;
	const auto moved = draggedPlacement(map, before, CellCorner{.x = 3, .z = 3});
	REQUIRE(moved.has_value());
	CHECK(moved->cellX == 3u);
	CHECK(moved->cellZ == 3u);
	CHECK(moved->level == 5u);  // M16：取目标足迹最高层，不是沿用 before.level=1
	CHECK(moved->id == 3u);     // 其余字段原样保留
	CHECK(moved->asset == 7u);
	CHECK(moved->scale == 0.5);
	const auto outside = draggedPlacement(map, before, CellCorner{.x = 4, .z = 4});  // 4+2 > 5
	REQUIRE(!outside.has_value());
	CHECK(outside.error().find("越出地图") != std::string::npos);
}

TEST_CASE("mesh_placement_tool：放置规划拼足迹/层/缩放并分配 id") {
	CellMap map = terrainMap();  // 5×5、unit=0.33、平坦处 level=1
	const PlacementBounds bounds{.width = 0.66, .depth = 0.66, .height = 1.0};  // 2×2 格
	const auto plan = planPlacement(map, 7, CellCorner{.x = 0, .z = 0}, bounds);
	REQUIRE(plan.has_value());
	CHECK(plan->rect == CellRect{.x = 0, .z = 0, .width = 2, .depth = 2});
	CHECK(plan->placement.id == 1u);  // M17：不分配 id 会留 0（保留值）
	CHECK(plan->placement.asset == 7u);
	CHECK(plan->placement.level == 1u);  // (0..1, 0..1) 全 1；取 lowest 也碰巧是 1
	CHECK(plan->placement.width == 2u);
	CHECK(plan->placement.depth == 2u);
	CHECK(plan->placement.yaw == 0u);
	CHECK(plan->scale == doctest::Approx(1.0));  // min(2×0.33/0.66, 2×0.33/0.66)
	map.placements.push_back(plan->placement);
	// (2,0)+2×2：z0 两格 = 2、z1 两格 = 2/3 ⟹ 最高 3（取 lowest 会是 2，红）。
	const auto second = planPlacement(map, 9, CellCorner{.x = 2, .z = 0}, bounds);
	REQUIRE(second.has_value());
	CHECK(second->placement.id == 2u);
	CHECK(second->placement.level == 3u);  // M17
	// 越界：4+2 > 5。
	const auto outside = planPlacement(map, 9, CellCorner{.x = 4, .z = 4}, bounds);
	REQUIRE(!outside.has_value());
	CHECK(outside.error().find("越出地图") != std::string::npos);
	// 坏尺寸：自动足迹自己报错（错误串来自 autoFootprint，不在这里重写）。
	const auto badBounds = planPlacement(map, 9, CellCorner{.x = 0, .z = 0},
		PlacementBounds{.width = 0.0});
	REQUIRE(!badBounds.has_value());
	CHECK(badBounds.error().find("bounds.width") != std::string::npos);
	// id 空间耗尽：最大 id=65534。
	map.placements.back().id = 65534;
	const auto exhausted = planPlacement(map, 9, CellCorner{.x = 0, .z = 0}, bounds);
	REQUIRE(!exhausted.has_value());
	CHECK(exhausted.error().find("空间耗尽") != std::string::npos);
}

TEST_CASE("mesh_placement_tool：checkPlacement 覆盖 P1 全字段并支持 ignoreId") {
	CellMap map = makeCellMap(4, 4);
	map.placements.push_back(samplePlacement(1));
	REQUIRE(rebuildPlacementColumn(map).has_value());
	Placement free = samplePlacement(2);
	free.cellX = 0;
	free.cellZ = 0;
	free.width = 1;
	free.depth = 1;
	REQUIRE(checkPlacement(map, free).has_value());

	Placement bad = samplePlacement(0);
	expectCheckError(map, bad, "保留值");
	bad = samplePlacement(65535);
	expectCheckError(map, bad, "保留值");
	bad = samplePlacement(2);
	bad.yaw = 45;
	expectCheckError(map, bad, "yaw=45");
	bad = samplePlacement(2);
	bad.scale = 0.0;
	expectCheckError(map, bad, "scale 非正或非有限");
	bad = samplePlacement(2);
	bad.scale = std::numeric_limits<double>::quiet_NaN();
	expectCheckError(map, bad, "scale 非正或非有限");
	bad = samplePlacement(2);
	bad.cellX = 3;  // 3+2 > 4
	expectCheckError(map, bad, "足迹越界");
	bad = samplePlacement(2);
	bad.width = 0;
	expectCheckError(map, bad, "足迹宽高为 0");
	bad = samplePlacement(2);
	bad.script = "data/scripts/../x.lua";
	expectCheckError(map, bad, "script");
	bad = samplePlacement(2);  // 与 id=1 的 (1,1)+2×2 重叠
	expectCheckError(map, bad, "在格 (1, 1) 重叠");

	// Modify 自己：忽略自己的 id 后合法；不忽略则自己与自己重叠。
	Placement moved = map.placements[0];
	moved.level = 7;
	REQUIRE(checkPlacement(map, moved, uint32_t{1}).has_value());
	expectCheckError(map, moved, "在格 (1, 1) 重叠");
}

}  // namespace Knodax
