module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/constants.hpp>
#include <cmath>
/**
 * test_mesh_cell_convert —— 场景实体 → Placement 纯换算的机器判据（kdxgame，零设备）。
 *
 * 变异红线：
 *  M1 分解 yaw 符号写反（atan2(+col0.z, col0.x)）→ 90° 朝向用例红（yaw 变 270°）；
 *  M2 旋转后不交换 world 占格（cellsX/cellsZ 不按 yaw 交换）→ 90° 用例的 rect 宽深红；
 *  M3 去掉与已有摆放的重叠检查 → 「重叠被拒」用例红；
 *  M4 去掉组内互相重叠检查 → 「同 asset 两实体叠一起被拒」用例红；
 *  M5 significantSnap 恒 false → 偏移 > 0.25 格用例红；
 *  M6 层号用 floor 而不是 round → 层反算 0.8 的实体落错层用例红。
 */
export module test_mesh_cell_convert;

import kdxstd;
import mesh_cell_map;
import mesh_cell_apply;
import mesh_cell_convert;

namespace Knodax {
namespace {

constexpr uint32_t kW = 32;
constexpr uint32_t kH = 24;

CellMap baseMap() {
	CellMap map = makeCellMap(kW, kH, 0.25);
	map.levelHeight = 0.2;
	map.originX = -4.0;
	map.originZ = -3.0;
	map.baseY = 0.15;
	return map;
}

PlacementAssetInfo tableInfo() {
	PlacementAssetInfo info;
	info.asset = 2;
	info.name = "interior_table";
	info.width = 1.6;
	info.depth = 0.86;
	info.height = 0.76;
	info.geomWidth = 1.6;
	info.geomDepth = 0.86;
	info.geomHeight = 0.76;
	return info;
}

/** 与场景实体注册同式的世界矩阵：translate * rotateY * scale。 */
glm::dmat4 entityWorld(glm::dvec3 center, double yawDeg, double scale = 1.0) {
	glm::dmat4 m = glm::translate(glm::dmat4{1.0}, center);
	m = glm::rotate(m, yawDeg * glm::pi<double>() / 180.0, glm::dvec3{0.0, 1.0, 0.0});
	return glm::scale(m, glm::dvec3{scale});
}

}  // namespace

TEST_CASE("mesh_cell_convert：未旋转桌面吸附到最近格，中心/层/占格闭式对账") {
	const CellMap map = baseMap();
	const PlacementAssetInfo info = tableInfo();
	const glm::dmat4 world = entityWorld({-0.65, 0.53, -1.55}, 0.0);
	auto preview = previewPlacementConversion(map, info, world);
	REQUIRE(preview.has_value());
	const Placement& p = preview->placement;
	CHECK(p.asset == 2u);
	CHECK(p.yaw == 0u);
	CHECK(p.scale == doctest::Approx(1.0));
	CHECK(p.level == 0u);
	// 占格 = ceil(视觉/格距)：1.6/0.25=6.4→7，0.86/0.25=3.44→4
	CHECK(p.width == 7u);
	CHECK(p.depth == 4u);
	// 中心反算：x=round((-0.65+4)/0.25-3.5)=10，z=round((-1.55+3)/0.25-2)=4
	CHECK(p.cellX == 10u);
	CHECK(p.cellZ == 4u);
	const CellRect rect = footprintOf(p);
	CHECK(rect.width == 7u);
	CHECK(rect.depth == 4u);
	// snapped 中心与 placementTransform 同式：x=-4+(10+3.5)*0.25=-0.625, z=-3+(4+2)*0.25=-1.5
	CHECK(preview->snappedCenter.x == doctest::Approx(-0.625));
	CHECK(preview->snappedCenter.z == doctest::Approx(-1.5));
	CHECK(preview->snappedCenter.y == doctest::Approx(0.53));
	CHECK(preview->positionDelta == doctest::Approx(glm::length(
		glm::dvec3{-0.65, 0.53, -1.55} - preview->snappedCenter)));
	CHECK(preview->significantSnap == false);
}

TEST_CASE("mesh_cell_convert：yaw=90 交换世界占格但保存的 width/depth 仍按局部轴；朝向偏差入 warnings") {
	const CellMap map = baseMap();
	const PlacementAssetInfo info = tableInfo();
	// 90° 时世界 x 跨度 = 视觉深度 0.86 → 4 格；世界 z 跨度 = 视觉宽 1.6 → 7 格。
	auto preview = previewPlacementConversion(map, info, entityWorld({0.0, 0.53, 0.0}, 90.0));
	REQUIRE(preview.has_value());
	CHECK(preview->placement.yaw == 90u);
	CHECK(preview->placement.width == 7u);   // 局部宽
	CHECK(preview->placement.depth == 4u);   // 局部深
	const CellRect rect = footprintOf(preview->placement);
	CHECK(rect.width == 4u);                 // 世界 x
	CHECK(rect.depth == 7u);                 // 世界 z
	CHECK(preview->yawDeltaDeg == doctest::Approx(0.0));

	// 37° 朝向 → 吸附到 0° 或 90°（最近是 0°? 37 更近 0 的 37 vs 90 的 53 ⟹ 0），偏差 37° > 5°。
	auto tilted = previewPlacementConversion(map, info, entityWorld({0.0, 0.53, 0.0}, 37.0));
	REQUIRE(tilted.has_value());
	CHECK(tilted->placement.yaw == 0u);
	CHECK(tilted->yawDeltaDeg == doctest::Approx(37.0));
	CHECK(tilted->significantSnap == true);
	CHECK(tilted->warnings.size() >= 1u);
}

TEST_CASE("mesh_cell_convert：scale 按视觉/原生反推，层号四舍五入到最近层") {
	const CellMap map = baseMap();
	PlacementAssetInfo info = tableInfo();
	// 原生尺寸是视觉的一半 → 场景实体 scale=2 对应 placement.scale=1（视觉不变）。
	info.geomWidth = 0.8;
	info.geomDepth = 0.43;
	info.geomHeight = 0.38;
	auto preview = previewPlacementConversion(map, info, entityWorld({-0.65, 0.53, -1.55}, 0.0, 2.0));
	REQUIRE(preview.has_value());
	CHECK(preview->placement.scale == doctest::Approx(1.0));

	// 底面 y = 0.15 + 0.8*0.2 = 0.31（level 0.8 → 最近 1）；中心 y = 0.31 + 0.38 = 0.69。
	auto raised = previewPlacementConversion(map, tableInfo(),
		entityWorld({-0.65, 0.69, -1.55}, 0.0));
	REQUIRE(raised.has_value());
	CHECK(raised->placement.level == 1u);
	CHECK(raised->exactLevel == doctest::Approx(0.8));
	CHECK(raised->significantSnap == true);  // 0.8 不贴层网格（偏差 0.2 层）
}

TEST_CASE("mesh_cell_convert：越界/重叠/非法输入明确拒绝（不静默挪走）") {
	CellMap map = baseMap();
	const PlacementAssetInfo info = tableInfo();
	// 已有摆放占住目标足迹 → 重叠拒绝并点名 id。
	Placement existing;
	existing.id = 7;
	existing.asset = 2;
	existing.cellX = 10;
	existing.cellZ = 4;
	existing.width = 7;
	existing.depth = 4;
	existing.level = 0;
	existing.yaw = 0;
	existing.scale = 1.0;
	map.placements.push_back(existing);
	REQUIRE(rebuildPlacementColumn(map).has_value());
	auto hit = previewPlacementConversion(map, info, entityWorld({-0.65, 0.53, -1.55}, 0.0));
	REQUIRE_FALSE(hit.has_value());
	CHECK(hit.error().find("id=7") != std::string::npos);

	// 同 asset 两个实体叠在一起 → planAssetConversion 拒绝（整组失败，不截断）。
	const CellMap empty = baseMap();
	const glm::dmat4 worlds[] = {entityWorld({-0.65, 0.53, -1.55}, 0.0),
		entityWorld({-0.65, 0.53, -1.55}, 0.0)};
	auto plan = planAssetConversion(empty, info, worlds);
	REQUIRE_FALSE(plan.has_value());
	CHECK(plan.error().find("重叠") != std::string::npos);

	// 占格超过地图 → 拒绝；尺度 0 / 非有限矩阵 → 拒绝。
	PlacementAssetInfo huge = info;
	huge.width = 100.0;
	auto tooBig = previewPlacementConversion(empty, huge, entityWorld({0.0, 50.0, 0.0}, 0.0));
	REQUIRE_FALSE(tooBig.has_value());
	CHECK(tooBig.error().find("超出地图") != std::string::npos);
	CHECK_FALSE(previewPlacementConversion(empty, info, entityWorld({0.0, 0.0, 0.0}, 0.0, 0.0))
		.has_value());
	glm::dmat4 nan = entityWorld({0.0, 0.0, 0.0}, 0.0);
	nan[3][0] = std::numeric_limits<double>::quiet_NaN();
	CHECK_FALSE(previewPlacementConversion(empty, info, nan).has_value());

	// 空实体组 → 明确拒绝（不是返回空表当成功）。
	const std::span<const glm::dmat4> none;
	auto emptyPlan = planAssetConversion(empty, info, none);
	REQUIRE_FALSE(emptyPlan.has_value());
}

TEST_CASE("mesh_cell_convert：整组同 asset 成功计划，id 留给调用方分配且互不重叠") {
	const CellMap map = baseMap();
	const PlacementAssetInfo info = tableInfo();
	const glm::dmat4 worlds[] = {entityWorld({-0.65, 0.53, -1.55}, 0.0),
		entityWorld({1.35, 0.53, 1.25}, 90.0)};
	auto plan = planAssetConversion(map, info, worlds);
	REQUIRE(plan.has_value());
	REQUIRE(plan->size() == 2u);
	CHECK((*plan)[0].placement.id == 0u);
	CHECK((*plan)[1].placement.id == 0u);
	CHECK((*plan)[0].placement.yaw == 0u);
	CHECK((*plan)[1].placement.yaw == 90u);
	// 两条新足迹互不重叠（整组一起转不会自己撞自己）。
	const CellRect a = footprintOf((*plan)[0].placement);
	const CellRect b = footprintOf((*plan)[1].placement);
	const bool overlap = a.x < static_cast<uint64_t>(b.x) + b.width
		&& b.x < static_cast<uint64_t>(a.x) + a.width
		&& a.z < static_cast<uint64_t>(b.z) + b.depth
		&& b.z < static_cast<uint64_t>(a.z) + a.depth;
	CHECK_FALSE(overlap);
}

}  // namespace Knodax
