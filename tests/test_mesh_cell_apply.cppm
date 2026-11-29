module;
#include <doctest/doctest.h>            // doctest::Approx / TEST_CASE
#include <entt/entt.hpp>                // entt 非模块化（引擎侧同款 GMF include）
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp> // 哨兵铺值 + 闭式期望
#include <initializer_list>             // modules 环境坑：initializer_list 不随 import 带进来
#include <limits>                       // quiet_NaN（非有限尺寸反向用例）
/**
 * test_mesh_cell_apply —— CellMap 摆放 → ECS 变换的投影判据（rlgame，零设备）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1  中心 x 用 rect.x 而不是 rect.x + rect.width/2 → 「闭式平移列」红。
 *  M2  视觉三轴漏乘 placement.scale → 「视觉三轴 0.66/0.96/0.90」红。
 *  M3  闲置槽 park 时把 baseScale 写成 1 → 「旧槽 y=-50 且尺度 2.0」红。
 *  M4  丢掉 rotateY(yaw) → 「yaw=90 的列向量逐位」红。
 *  M5  中心 y 漏掉 visual.height/2 → 「中心 y=1.95」红。
 *  M6  容量在写入之后才查 → 「失败且哨兵逐位不变」红。
 *  M7  只写用到的槽、不 park 全池 → 「闲置槽 y=-50」红。
 *  M8  local 不与 world 同步 → 「local==world」红。
 *  M9  槽位按 registry 创建序而非 objectSlot 升序 → 「绑定 objectSlot」红。
 *  M10 bindCellMapPlacements 返回下标而非 MeshRef.objectSlot → 「两种绑定一致」红。
 *  M11 buildCellMapRuntime 只收摆放引用的 asset（漏掉声明的可摆放资产）→
 *      「空图 + 已声明资产也建池」红（空图启动后第一栋摆放会找不到池）。
 *  实测至少三条：见交付报告（改哪行 / 哪条断言红 / 已还原）。
 *
 * ## 期望值出处
 * 闭式：unit=0.5、origin=(-2.5,-2.5)、足迹 yaw=90 后 3×2 ⇒ 中心 x=-2.5+(3+1.5)*0.5=-0.25、
 * z=-2.5+(4+1)*0.5=0；baseY=1 + level 2*0.25 + 视觉半高 0.45 = 1.95。
 * 资产局部视觉 = 2.2*0.30=0.66（x）、3.2*0.30=0.96（z）、3.0*0.30=0.90（y）；yaw=90 后
 * 局部 +x → 世界 -z、局部 +z → 世界 +x，故矩阵列 0/1/2 = (0,0,-0.66)/(0,0.90,0)/(0.96,0,0)。
 * 哨兵 y=123、scale=2.0 先铺并回读自证，保证「apply 从未生效」不可能让失败用例绿。
 */
export module test_mesh_cell_apply;

import rlstd;
import mesh_cell_map;      // CellMap / Placement / makeCellMap / footprintOf
import mesh_cell_apply;    // 被判据模块
import editor_channel;     // ApplyReport（模块类型不可隐式带进来）
import scene_context;      // 内核组件 Transform / MeshRef / CullSphere

namespace RGL {
namespace {

constexpr uint32_t kAsset = 5u;
constexpr double kSentinelY = 123.0;
constexpr double kBaseScale = 2.0;

/** 一条摆放；字段全显式，期望值不抄被测实现。 */
Placement placement(uint32_t id, uint32_t asset, uint32_t x, uint32_t z,
	uint16_t w, uint16_t d, uint8_t level, uint16_t yaw, double scale) {
	return Placement{.id = id, .asset = asset, .cellX = x, .cellZ = z,
		.width = w, .depth = d, .level = level, .yaw = yaw, .scale = scale};
}

/** 一张空图；尺寸/单位/原点/层高显式，placement 派生列由 makeCellMap 填好。 */
CellMap mapOf(uint32_t width = 10, uint32_t height = 10, double unit = 0.5,
	double originX = -2.5, double originZ = -2.5, double baseY = 1.0,
	double levelHeight = 0.25) {
	CellMap map = makeCellMap(width, height, unit);
	map.originX = originX;
	map.originZ = originZ;
	map.baseY = baseY;
	map.levelHeight = levelHeight;
	return map;
}

/**
 * 建一枚池槽：Transform 铺哨兵（y=123、尺度 2.0）并**铺完立刻回读**，
 * 让「apply 从未生效」与「apply 正确」在失败用例里不会长得一样。
 */
entt::entity addSlot(entt::registry& rg, uint32_t asset, uint32_t slot,
	bool withTransform = true, double baseScale = kBaseScale) {
	const entt::entity e = rg.create();
	rg.emplace<MeshRef>(e, MeshRef{.asset = asset, .objectSlot = slot});
	if (withTransform) {
		auto& tf = rg.emplace<Transform>(e);
		const glm::dmat4 m = glm::scale(
			glm::translate(glm::dmat4{1.0}, glm::dvec3{7.0, kSentinelY, 11.0}),
			glm::dvec3{baseScale, baseScale, baseScale});
		tf.absolute = m;
		tf.world = glm::mat4(m);
		tf.local = tf.world;
		REQUIRE(rg.get<Transform>(e).absolute[3].y == doctest::Approx(kSentinelY));
		REQUIRE(glm::length(glm::dvec3(rg.get<Transform>(e).absolute[1]))
			== doctest::Approx(baseScale));
	}
	return e;
}

/** 哨兵逐位回读（失败原子性的阳性锚点）。 */
void requireSentinel(const entt::registry& rg, entt::entity e) {
	REQUIRE(rg.all_of<Transform>(e));
	const auto& tf = rg.get<Transform>(e);
	CHECK(tf.absolute[3].x == doctest::Approx(7.0));
	CHECK(tf.absolute[3].y == doctest::Approx(kSentinelY));
	CHECK(tf.absolute[3].z == doctest::Approx(11.0));
	CHECK(glm::length(glm::dvec3(tf.absolute[0])) == doctest::Approx(kBaseScale));
	CHECK(glm::length(glm::dvec3(tf.absolute[1])) == doctest::Approx(kBaseScale));
	CHECK(glm::length(glm::dvec3(tf.absolute[2])) == doctest::Approx(kBaseScale));
}

/** 闲置槽停靠断言：y=-50、x/z 回到网格原点、装配期尺度逐轴保留。 */
void requireParked(const CellMap& map, const entt::registry& rg, entt::entity e,
	double scale = kBaseScale) {
	REQUIRE(rg.all_of<Transform>(e));
	const auto& tf = rg.get<Transform>(e);
	CHECK(tf.absolute[3].x == doctest::Approx(map.originX));
	CHECK(tf.absolute[3].y == doctest::Approx(-50.0));
	CHECK(tf.absolute[3].z == doctest::Approx(map.originZ));
	CHECK(glm::length(glm::dvec3(tf.absolute[0])) == doctest::Approx(scale));
	CHECK(glm::length(glm::dvec3(tf.absolute[1])) == doctest::Approx(scale));
	CHECK(glm::length(glm::dvec3(tf.absolute[2])) == doctest::Approx(scale));
}

/** 单资产信息夹：调用方填真实 AABB（本模块只消费，不查 GPU 资源）。 */
std::vector<PlacementAssetInfo> oneInfo(uint32_t asset, double w, double d, double h) {
	return {PlacementAssetInfo{.asset = asset, .width = w, .depth = d, .height = h}};
}

/** 绑定逐字段比对（id→entity→objectSlot 的「序 / 映射」都要钉，不只钉数量）。 */
void requireSameBindings(const std::vector<PlacementBinding>& actual,
	const std::vector<PlacementBinding>& expected) {
	REQUIRE(actual.size() == expected.size());
	for (size_t i = 0; i < expected.size(); ++i) {
		CHECK(actual[i].id == expected[i].id);
		CHECK(actual[i].entity == expected[i].entity);
		CHECK(actual[i].objectSlot == expected[i].objectSlot);
	}
}

} // namespace

TEST_CASE("mesh_cell_apply：闭式变换（足迹 yaw 交换 + 中心 + 视觉三轴 + 矩阵逐列 + 三份 Transform + CullSphere 不变）") {
	const CellMap map = mapOf();
	CellMap doc = map;
	doc.placements.push_back(placement(1u, kAsset, 3u, 4u, 2u, 3u, 2u, 90u, 0.30));
	const auto infos = oneInfo(kAsset, 2.2, 3.2, 3.0);

	const CellRect rect = footprintOf(doc.placements[0]);
	CHECK(rect.x == 3u);
	CHECK(rect.z == 4u);
	CHECK(rect.width == 3u);   // yaw=90：w/d 交换，footprint 数据本身不转
	CHECK(rect.depth == 2u);

	entt::registry rg;
	const entt::entity used = addSlot(rg, kAsset, 1u);   // 先建 slot=1
	const entt::entity idle = addSlot(rg, kAsset, 0u);   // 后建 slot=0：绑定必须按槽号排
	auto& sphere = rg.emplace<CullSphere>(used);
	sphere.center = glm::vec3{1.0f, 2.0f, 3.0f};
	sphere.radius = 4.0f;

	auto built = buildCellMapRuntime(rg, doc, infos);
	REQUIRE(built.has_value());
	std::vector<PlacementBinding> bindings;
	const ApplyReport report = applyCellMap(rg, doc, *built, infos, &bindings);
	CHECK(report.ok);
	CHECK(report.failedDocId.empty());
	CHECK(report.reason.empty());
	REQUIRE(bindings.size() == 1u);
	CHECK(bindings[0].entity == idle);       // 槽 0 的实体是后建的 idle
	CHECK(bindings[0].objectSlot == 0u);

	// 视觉：局部 x=0.66、z=0.96、y=0.90（资产尺寸 × 0.30）；yaw=90 后世界 x 来自局部 z。
	CHECK(infos[0].width * doc.placements[0].scale == doctest::Approx(0.66));
	CHECK(infos[0].depth * doc.placements[0].scale == doctest::Approx(0.96));
	CHECK(infos[0].height * doc.placements[0].scale == doctest::Approx(0.90));

	const auto& tf = rg.get<Transform>(idle);
	CHECK(tf.absolute[3].x == doctest::Approx(-0.25));  // -2.5 + (3+1.5)*0.5
	CHECK(tf.absolute[3].y == doctest::Approx(1.95));   // 1 + 2*0.25 + 0.45
	CHECK(tf.absolute[3].z == doctest::Approx(0.0));    // -2.5 + (4+1)*0.5
	CHECK(tf.absolute[3].w == doctest::Approx(1.0));
	// 列 0：局部 +x 经 yaw=90 指向世界 -z，长度 = 0.66；列 1 = 世界 y，长度 0.90；
	// 列 2：局部 +z 指向世界 +x，长度 = 0.96。
	CHECK(tf.absolute[0].x == doctest::Approx(0.0));
	CHECK(tf.absolute[0].y == doctest::Approx(0.0));
	CHECK(tf.absolute[0].z == doctest::Approx(-0.66));
	CHECK(tf.absolute[0].w == doctest::Approx(0.0));
	CHECK(tf.absolute[1].x == doctest::Approx(0.0));
	CHECK(tf.absolute[1].y == doctest::Approx(0.90));
	CHECK(tf.absolute[1].z == doctest::Approx(0.0));
	CHECK(tf.absolute[2].x == doctest::Approx(0.96));
	CHECK(tf.absolute[2].y == doctest::Approx(0.0));
	CHECK(tf.absolute[2].z == doctest::Approx(0.0));
	CHECK(tf.world == glm::mat4(tf.absolute));   // 派生契约
	CHECK(tf.local == tf.world);                // 无层级求值
	requireParked(map, rg, used);               // 闲置槽：同一张图的原点、y=-50
	CHECK(sphere.center == glm::vec3{1.0f, 2.0f, 3.0f}); // CullSphere 不被写第二份
	CHECK(sphere.radius == doctest::Approx(4.0f));
}

TEST_CASE("mesh_cell_apply：同资产按 id 升序占槽 0/1，删一条后重排且旧槽停 y=-50 保留 baseScale") {
	CellMap doc = mapOf();
	doc.placements.push_back(placement(9u, kAsset, 5u, 5u, 1u, 1u, 0u, 0u, 1.0));
	doc.placements.push_back(placement(2u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0)); // 乱序存放
	const auto infos = oneInfo(kAsset, 1.0, 1.0, 1.0);
	entt::registry rg;
	const entt::entity slot0 = addSlot(rg, kAsset, 0u);
	const entt::entity slot1 = addSlot(rg, kAsset, 1u);
	auto built = buildCellMapRuntime(rg, doc, infos);
	REQUIRE(built.has_value());

	std::vector<PlacementBinding> bindings;
	REQUIRE(applyCellMap(rg, doc, *built, infos, &bindings).ok);
	REQUIRE(bindings.size() == 2u);
	CHECK(bindings[0].id == 2u);              // id 升序，不是存放序
	CHECK(bindings[0].entity == slot0);
	CHECK(bindings[0].objectSlot == 0u);
	CHECK(bindings[1].id == 9u);
	CHECK(bindings[1].entity == slot1);
	CHECK(bindings[1].objectSlot == 1u);

	CellMap smaller = doc;
	smaller.placements.erase(smaller.placements.begin()); // 删 id=9（存放序第一条）
	std::vector<PlacementBinding> after;
	REQUIRE(applyCellMap(rg, smaller, *built, infos, &after).ok);
	REQUIRE(after.size() == 1u);
	CHECK(after[0].id == 2u);
	CHECK(after[0].entity == slot0);          // 剩余摆放重排回槽 0
	CHECK(after[0].objectSlot == 0u);
	requireParked(mapOf(), rg, slot1);        // 旧槽停地下，尺度仍是装配期的 2.0
}

TEST_CASE("mesh_cell_apply：多资产各自从槽 0 开始，不串池") {
	constexpr uint32_t kOther = 11u;
	CellMap doc = mapOf();
	doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
	doc.placements.push_back(placement(2u, kOther, 2u, 0u, 1u, 1u, 0u, 0u, 1.0));
	doc.placements.push_back(placement(3u, kAsset, 4u, 0u, 1u, 1u, 0u, 0u, 1.0));
	const std::vector<PlacementAssetInfo> infos = {
		PlacementAssetInfo{.asset = kAsset}, PlacementAssetInfo{.asset = kOther}};

	entt::registry rg;
	const entt::entity a0 = addSlot(rg, kAsset, 10u);
	const entt::entity a1 = addSlot(rg, kAsset, 11u);
	const entt::entity b0 = addSlot(rg, kOther, 20u);
	const entt::entity b1 = addSlot(rg, kOther, 21u);
	auto built = buildCellMapRuntime(rg, doc, infos);
	REQUIRE(built.has_value());
	REQUIRE(built->pools.size() == 2u);
	CHECK(built->pools[0].asset == kAsset);   // 池按 asset 升序
	CHECK(built->pools[1].asset == kOther);

	std::vector<PlacementBinding> bindings;
	REQUIRE(applyCellMap(rg, doc, *built, infos, &bindings).ok);
	REQUIRE(bindings.size() == 3u);
	CHECK(bindings[0].id == 1u);
	CHECK(bindings[0].entity == a0);          // 资产 5 的槽 0 = objectSlot 10
	CHECK(bindings[0].objectSlot == 10u);
	CHECK(bindings[1].id == 2u);
	CHECK(bindings[1].entity == b0);          // 资产 11 的槽 0 = objectSlot 20，不串池
	CHECK(bindings[1].objectSlot == 20u);
	CHECK(bindings[2].id == 3u);
	CHECK(bindings[2].entity == a1);
	CHECK(bindings[2].objectSlot == 11u);
	requireParked(mapOf(), rg, b1);           // 另一个资产的多余槽也停地下
	(void)a0; (void)b0;
}

TEST_CASE("mesh_cell_apply：容量不足失败且不写任何 Transform（哨兵逐位回读）") {
	CellMap doc = mapOf();
	doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
	doc.placements.push_back(placement(2u, kAsset, 2u, 0u, 1u, 1u, 0u, 0u, 1.0));
	const auto infos = oneInfo(kAsset, 1.0, 1.0, 1.0);
	entt::registry rg;
	const entt::entity only = addSlot(rg, kAsset, 0u);
	auto built = buildCellMapRuntime(rg, doc, infos);
	REQUIRE(built.has_value());

	std::vector<PlacementBinding> bindings;
	const ApplyReport report = applyCellMap(rg, doc, *built, infos, &bindings);
	CHECK(!report.ok);
	CHECK(report.failedDocId.find("asset=5") != std::string::npos);
	CHECK(report.reason.find("超过池容量") != std::string::npos);
	CHECK(bindings.empty());                  // 失败时一个绑定也不回填
	requireSentinel(rg, only);                // 阳性锚点：写入从未发生

	const auto bound = bindCellMapPlacements(rg, doc, *built);
	REQUIRE(!bound.has_value());
	CHECK(bound.error().find("超过池容量") != std::string::npos);
	requireSentinel(rg, only);
}

TEST_CASE("mesh_cell_apply：缺 info / 缺池 / 槽缺 Transform / 非法尺寸各自可区分且不写") {
	std::vector<std::string> reasons;
	{
		CellMap doc = mapOf();
		doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
		const auto infos = oneInfo(kAsset, 1.0, 1.0, 1.0);
		entt::registry rg;
		const entt::entity e = addSlot(rg, kAsset, 0u);
		auto built = buildCellMapRuntime(rg, doc, infos);
		REQUIRE(built.has_value());
		const ApplyReport report = applyCellMap(rg, doc, *built, {}, nullptr);
		CHECK(!report.ok);
		CHECK(report.failedDocId.find("id=1") != std::string::npos);
		CHECK(report.reason.find("缺 PlacementAssetInfo") != std::string::npos);
		reasons.push_back(report.reason);
		requireSentinel(rg, e);
	}
	{
		CellMap doc = mapOf();
		doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
		entt::registry rg;
		addSlot(rg, 9u, 0u);                   // 只有别的 asset 的池
		const auto built = buildCellMapRuntime(rg, doc, {});
		REQUIRE(!built.has_value());
		CHECK(built.error().find("asset=5") != std::string::npos);
		CHECK(built.error().find("找不到非空池") != std::string::npos);
		CHECK(built.error().find("asset=9:1") != std::string::npos); // 点名实际分布
	}
	{
		CellMap doc = mapOf();
		doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
		const auto infos = oneInfo(kAsset, 1.0, 1.0, 1.0);
		entt::registry rg;
		const entt::entity broken = addSlot(rg, kAsset, 0u, false); // 有 MeshRef、无 Transform
		const entt::entity healthy = addSlot(rg, kAsset, 1u);
		auto built = buildCellMapRuntime(rg, doc, infos);
		REQUIRE(built.has_value());            // 构建期只查池存在，Transform 由 apply 前统一查
		const ApplyReport report = applyCellMap(rg, doc, *built, infos, nullptr);
		CHECK(!report.ok);
		CHECK(report.reason.find("缺 Transform") != std::string::npos);
		reasons.push_back(report.reason);
		CHECK(!rg.all_of<Transform>(broken));  // 失败不补写 Transform
		requireSentinel(rg, healthy);
	}
	{
		CellMap doc = mapOf();
		doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
		entt::registry rg;
		const entt::entity e = addSlot(rg, kAsset, 0u);
		auto built = buildCellMapRuntime(rg, doc, {});
		REQUIRE(built.has_value());
		const auto zero = oneInfo(kAsset, 0.0, 1.0, 1.0);
		const ApplyReport badWidth = applyCellMap(rg, doc, *built, zero, nullptr);
		CHECK(!badWidth.ok);
		CHECK(badWidth.reason.find("尺寸非正或非有限") != std::string::npos);
		reasons.push_back(badWidth.reason);
		const auto nan = oneInfo(kAsset, 1.0, std::numeric_limits<double>::quiet_NaN(), 1.0);
		const ApplyReport badDepth = applyCellMap(rg, doc, *built, nan, nullptr);
		CHECK(!badDepth.ok);
		CHECK(badDepth.reason.find("尺寸非正或非有限") != std::string::npos);
		const auto negative = oneInfo(kAsset, 1.0, 1.0, -1.0);
		CHECK(!applyCellMap(rg, doc, *built, negative, nullptr).ok);
		requireSentinel(rg, e);
	}
	REQUIRE(reasons.size() == 3u);
	CHECK(reasons[0] != reasons[1]);
	CHECK(reasons[0] != reasons[2]);
	CHECK(reasons[1] != reasons[2]);
}

TEST_CASE("mesh_cell_apply：bindings 与 bindCellMapPlacements 一致；空摆放 = 空 bindings") {
	{
		CellMap doc = mapOf();
		doc.placements.push_back(placement(7u, kAsset, 5u, 5u, 1u, 1u, 0u, 0u, 1.0));
		doc.placements.push_back(placement(3u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
		const auto infos = oneInfo(kAsset, 1.0, 1.0, 1.0);
		entt::registry rg;
		addSlot(rg, kAsset, 1u);   // 先建 slot 1
		addSlot(rg, kAsset, 0u);   // 后建 slot 0
		auto built = buildCellMapRuntime(rg, doc, infos);
		REQUIRE(built.has_value());
		std::vector<PlacementBinding> bindings;
		REQUIRE(applyCellMap(rg, doc, *built, infos, &bindings).ok);
		const auto queried = bindCellMapPlacements(rg, doc, *built);
		REQUIRE(queried.has_value());
		requireSameBindings(*queried, bindings);
		REQUIRE(bindings.size() == 2u);
		CHECK(bindings[0].id == 3u);
		CHECK(bindings[0].objectSlot == 0u);  // 槽号从 MeshRef 读，不用数组下标顶替
		CHECK(bindings[1].id == 7u);
		CHECK(bindings[1].objectSlot == 1u);
	}
	{
		const CellMap empty = mapOf();
		entt::registry rg;
		auto built = buildCellMapRuntime(rg, empty, {});
		REQUIRE(built.has_value());
		CHECK(built->pools.empty());
		std::vector<PlacementBinding> bindings(2); // 预填，apply 必须清空
		CHECK(applyCellMap(rg, empty, *built, {}, &bindings).ok);
		CHECK(bindings.empty());
		const auto queried = bindCellMapPlacements(rg, empty, *built);
		REQUIRE(queried.has_value());
		CHECK(queried->empty());
	}
}

TEST_CASE("mesh_cell_apply：空图 + 已声明资产也建池，首栋摆放无需重建 runtime") {
	const CellMap empty = mapOf();
	const auto infos = oneInfo(kAsset, 1.0, 1.0, 1.0);
	entt::registry rg;
	const entt::entity slot0 = addSlot(rg, kAsset, 0u);
	auto built = buildCellMapRuntime(rg, empty, infos);
	REQUIRE(built.has_value());
	REQUIRE(built->pools.size() == 1u);  // M11：只收地图引用的 asset 会得到空池
	REQUIRE(applyCellMap(rg, empty, *built, infos, nullptr).ok);
	requireParked(empty, rg, slot0);     // 空图也 park，不留在哨兵位置

	CellMap doc = empty;
	doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
	std::vector<PlacementBinding> bindings;
	REQUIRE(applyCellMap(rg, doc, *built, infos, &bindings).ok);
	REQUIRE(bindings.size() == 1u);
	CHECK(bindings[0].entity == slot0);
	CHECK(bindings[0].objectSlot == 0u);
}

TEST_CASE("mesh_cell_apply：buildCellMapRuntime 按 objectSlot 升序收录，失败时点名实际分布") {
	CellMap doc = mapOf();
	doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
	entt::registry rg;
	addSlot(rg, kAsset, 7u);
	addSlot(rg, 9u, 42u);
	addSlot(rg, kAsset, 3u);
	addSlot(rg, 99u, 0u);        // ground：不会被误认成摆放池
	auto built = buildCellMapRuntime(rg, doc, {});
	REQUIRE(built.has_value());
	REQUIRE(built->pools.size() == 1u);
	CHECK(built->pools[0].asset == kAsset);
	REQUIRE(built->pools[0].slots.size() == 2u);
	CHECK(rg.get<MeshRef>(built->pools[0].slots[0]).objectSlot == 3u);
	CHECK(rg.get<MeshRef>(built->pools[0].slots[1]).objectSlot == 7u);
	CHECK(built->pools[0].baseScales[0].x == doctest::Approx(kBaseScale));
	CHECK(built->pools[0].baseScales[0].y == doctest::Approx(kBaseScale));
	CHECK(built->pools[0].baseScales[0].z == doctest::Approx(kBaseScale));
	CHECK(built->distribution.find("asset=5:2") != std::string::npos);
	CHECK(built->distribution.find("asset=9:1") != std::string::npos);
	CHECK(built->distribution.find("asset=99:1") != std::string::npos);
}

}  // namespace RGL
