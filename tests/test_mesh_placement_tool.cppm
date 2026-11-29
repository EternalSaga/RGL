module;
#include <doctest/doctest.h>
#include <initializer_list>  // modules 环境坑：initializer_list 不随 import 带进来
/**
 * test_mesh_placement_tool —— 摆放工具纯函数与 checkPlacement 的判据（rlgame，纯 CPU）。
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
 *  M9 `checkPlacement` 漏 yaw/scale/door/重叠/ignoreId → 「全字段反向」红。
 *
 * ## 期望值出处
 * 0.33 米例：min(2*0.33/2.2, 3*0.33/3.2) = min(0.30, 0.309375) = 0.30；
 * 1.1 米例：min(2.2/2.2, 3.3/3.2) = min(1.0, 1.03125) = **1.0**（任务书里的
 * "1.0009?" 是没算完的猜测，按闭式解取 1.0）。研究文档 §3.3 还提到高度项，
 * 本 API 按任务书只吃 w/d，height 仅做有限性校验。
 */
export module test_mesh_placement_tool;

import rlstd;
import mesh_cell_map;
import mesh_placement_tool;

namespace RGL {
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
void expectError(const std::expected<double, std::string>& result,
	std::string_view needle) {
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
	bad.doorCell = 99;
	expectCheckError(map, bad, "door=99 越界");
	bad = samplePlacement(2);  // 与 id=1 的 (1,1)+2×2 重叠
	expectCheckError(map, bad, "在格 (1, 1) 重叠");

	// Modify 自己：忽略自己的 id 后合法；不忽略则自己与自己重叠。
	Placement moved = map.placements[0];
	moved.level = 7;
	REQUIRE(checkPlacement(map, moved, uint32_t{1}).has_value());
	expectCheckError(map, moved, "在格 (1, 1) 重叠");
}

}  // namespace RGL
