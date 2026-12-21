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
 *  原生几何尺寸批（2026-12-06，`asset.size` 那一刀的引擎侧落点）：
 *  M12 `placementTransform` 末尾 `glm::scale(m, geomScale)` 写回 `visual`（去掉逐轴除法）→
 *      「原生几何尺寸 ⟹ 缩放 = 视觉÷原生」红（三轴同时按 geom 的倒数错，2.5/3.5 那枚一眼可见）。
 *  M13 逐轴配对写错（y 除 geomDepth / z 除 geomHeight，或 x 用 geomHeight）→ 同用例红
 *      （该用例三轴的 视觉/原生 比值刻意互不相等：0.5 / 1.0 / 0.25）。
 *  M14 中心 y 改用缩放系数（`geomScale.y * 0.5`）而不是视觉高度（`visual.y * 0.5`）→ 同用例的
 *      中心 y 红（geom≠1 时两者差一个 geom 倍数；proc_box 上恰好相等 = 单位盒把这条掩盖掉了）。
 *  M15 `checkAssetInfo` 里原生三轴那条判据删掉 → 「原生尺寸非法」红（0 当除数 = inf 进
 *      render list；反向半边：geom=1 的既有全部用例必须照旧绿，否则「恒拒」也能冒充判据）。
 *  M16 `placementInfoFromNativeSize` 的轴序写成 width/depth/height = x/y/z（即高深互换）→
 *      「目录条目轴序」红（sidecar 的 size 是 x/y/z，本模块字段序是 x/z/y）。
 *  M17 `formatAssetDistribution` 的 kMaxListed 从 16 改回 8（村庄端到端前的值）→
 *      「分布读数逐组点名到真实场景规模」红：尾部 asset 被刷成省略号，而成功路径的
 *      `绑定 asset=…（…）` 那行读的就是这条串（端到端验收核对池容量的唯一读数）。
 *      同用例的另一半钉"上限还在"（40 组仍以 …（共 40 组） 收尾），防"不截断"冒充判据。
 *  资产组批（多图元 glTF = 一条摆放占一个实例 root）：
 *  M18 组成员各写一遍**全矩阵**（`writeSlot` 里成员用 `m` 而不是 `m * relativeToRoot`）→
 *      「组应用」的成员平移断言红（所有部件叠到组中心，x/z 偏移消失）。
 *  M19 只写 root、不传播给成员（循环删掉）→ 「组应用」的成员断言红（仍停在装配期 y=-3），
 *      以及「闲置组停靠」的成员断言红（park 同样只写 root）。
 *  M20 容量按图元数而不是实例数（`pool.slots` 塞进每个成员而不是每 root 一枚）→
 *      「容量按实例计」红（两条摆放本应被拒，却都接受了）。
 *  M21 bindings 回填首成员实体而不是 root → 「组应用」的 `bindings[0].entity == root` 红
 *      （高亮子树不再覆盖组内全部图元）。
 *  M22 `placementEntryForModel` 的 groupId 门删掉 → 「目录条目门」的多图元缺 groupId 用例红；
 *      `primAssets` 不落进条目 → 同用例成员数断言红（池又会按物理 id 裂开）。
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
import mesh_cell_apply;    // 被判据模块（含 CellMapApplyResult）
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

/** 单资产信息夹：调用方填真实 AABB（本模块只消费，不查 GPU 资源）。geom 留默认 1.0 = 单位盒。 */
std::vector<PlacementAssetInfo> oneInfo(uint32_t asset, double w, double d, double h) {
	return {PlacementAssetInfo{.asset = asset, .width = w, .depth = d, .height = h}};
}

/** 矩阵三列的长度（= 该局部轴的缩放系数；正交基下与分解方式无关，故可当闭式期望）。 */
glm::dvec3 columnLengths(const glm::dmat4& m) {
	return {glm::length(glm::dvec3(m[0])), glm::length(glm::dvec3(m[1])),
		glm::length(glm::dvec3(m[2]))};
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

/**
 * 建一个多图元资产组实例：root（Relationship 根，Transform = rootMatrix）+ 逐图元 child
 * （Transform = rootMatrix × childLocals[i]，MeshRef{primAssets[i], slots[i]}，parent = root）。
 * childLocals 刻意互不相同（平移），这样"成员各写一遍全矩阵"与"只写 root"两种错都能被平移断言分开。
 * @return root 实体；children 非空时回填 child 实体（按 childLocals 序）
 */
entt::entity addGroupInstance(entt::registry& rg, const std::vector<uint32_t>& primAssets,
	const std::vector<uint32_t>& slots, const glm::dmat4& rootMatrix,
	const std::vector<glm::dmat4>& childLocals,
	std::vector<entt::entity>* outChildren = nullptr) {
	REQUIRE(primAssets.size() == childLocals.size());
	REQUIRE(primAssets.size() == slots.size());
	const entt::entity root = rg.create();
	auto& rootTf = rg.emplace<Transform>(root);
	rootTf.absolute = rootMatrix;
	rootTf.world = glm::mat4(rootTf.absolute);
	rootTf.local = rootTf.world;
	rg.emplace<Relationship>(root);  // parent = null
	for (size_t i = 0; i < primAssets.size(); ++i) {
		const entt::entity e = rg.create();
		auto& tf = rg.emplace<Transform>(e);
		tf.absolute = rootMatrix * childLocals[i];
		tf.world = glm::mat4(tf.absolute);
		tf.local = tf.world;
		rg.emplace<MeshRef>(e, MeshRef{.asset = primAssets[i], .objectSlot = slots[i]});
		rg.emplace<Relationship>(e, Relationship{.parent = root});
		if (outChildren != nullptr)
			outChildren->push_back(e);
	}
	return root;
}

/** 资产组目录条目：逻辑 id + 全部物理图元 id + 一组闭式尺寸（视觉 = 原生 ⟹ 缩放 = scale）。 */
PlacementAssetInfo groupInfo(uint32_t logicalAsset, std::initializer_list<uint32_t> prims,
	std::string_view groupId = "group") {
	PlacementAssetInfo info;
	info.asset = logicalAsset;
	info.groupId = std::string(groupId);
	info.primAssets.assign(prims.begin(), prims.end());
	info.width = 2.0;
	info.depth = 4.0;
	info.height = 2.0;
	info.geomWidth = 2.0;
	info.geomDepth = 4.0;
	info.geomHeight = 2.0;
	return info;
}

/** 无旋转/无缩放的平地网格：unit=1、origin=(0,0)、baseY=0、层高 1（期望值闭式可手算）。 */
CellMap flatMap() { return mapOf(10, 10, 1.0, 0.0, 0.0, 0.0, 1.0); }

/** 平移列逐分量断言（组矩阵的阳性锚点；任何一位错都归因到轴）。 */
void requireTranslation(const glm::dmat4& m, double x, double y, double z) {
	CHECK(m[3].x == doctest::Approx(x));
	CHECK(m[3].y == doctest::Approx(y));
	CHECK(m[3].z == doctest::Approx(z));
	CHECK(m[3].w == doctest::Approx(1.0));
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
	const CellMapApplyResult report = applyCellMap(rg, doc, *built, infos, &bindings);
	CHECK(report.ok);
	CHECK(report.failedItemId.empty());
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
	const CellMapApplyResult report = applyCellMap(rg, doc, *built, infos, &bindings);
	CHECK(!report.ok);
	CHECK(report.failedItemId.find("asset=5") != std::string::npos);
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
		const CellMapApplyResult report = applyCellMap(rg, doc, *built, {}, nullptr);
		CHECK(!report.ok);
		CHECK(report.failedItemId.find("id=1") != std::string::npos);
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
		const CellMapApplyResult report = applyCellMap(rg, doc, *built, infos, nullptr);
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
		const CellMapApplyResult badWidth = applyCellMap(rg, doc, *built, zero, nullptr);
		CHECK(!badWidth.ok);
		CHECK(badWidth.reason.find("尺寸非正或非有限") != std::string::npos);
		reasons.push_back(badWidth.reason);
		const auto nan = oneInfo(kAsset, 1.0, std::numeric_limits<double>::quiet_NaN(), 1.0);
		const CellMapApplyResult badDepth = applyCellMap(rg, doc, *built, nan, nullptr);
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
	requireSentinel(rg, slot0);  // 空图没有该 asset 的 placement ⟹ 保持装配期原姿（不 park）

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

TEST_CASE("mesh_cell_apply：分布读数逐组点名到真实场景规模（截断只兜异常规模）") {
	// 这条串不只是失败归因：`main:cell_map` 成功路径的 `绑定 asset=…（…）` 那行读的就是它，
	// 而"每池几枚"是端到端验收核对池容量的**唯一**读数（qa/configs/village 实测 10 池）。
	// M17（变异红线）：`formatAssetDistribution` 的 kMaxListed 从 16 改回原值 8 →
	//   「asset=9 必须在串里」红（尾部两组被刷成省略号 ⟹ 池容量读不到）。
	//   反向半边（同一用例、对称判据的另一半）：把上限删掉让它恒列全 →
	//   「40 组时仍以 …（共 40 组） 收尾」红（否则"不截断"也能冒充判据）。
	// 期望值出处 = qa/configs/village/scene.lua 的池容量（1 地形 + 9 可摆放），不抄被测实现。
	CellMap doc = mapOf();  // 空图：分布只由 registry 里的 MeshRef 决定
	entt::registry rg;
	for (uint32_t asset = 0; asset < 10u; ++asset)
		for (uint32_t i = 0; i <= asset; ++i)  // asset k 有 k+1 枚 ⟹ 每组数量互不相同
			addSlot(rg, asset, asset * 100u + i);
	auto built = buildCellMapRuntime(rg, doc, {});
	REQUIRE(built.has_value());
	for (uint32_t asset = 0; asset < 10u; ++asset) {
		const std::string want = "asset=" + std::to_string(asset) + ":" + std::to_string(asset + 1);
		CHECK(built->distribution.find(want) != std::string::npos);
	}
	CHECK(built->distribution.find("…（共") == std::string::npos);  // 10 池必须列全

	entt::registry many;
	for (uint32_t asset = 0; asset < 40u; ++asset)
		addSlot(many, asset, asset);
	auto manyBuilt = buildCellMapRuntime(many, doc, {});
	REQUIRE(manyBuilt.has_value());
	CHECK(manyBuilt->distribution.find("asset=9:1") != std::string::npos);
	CHECK(manyBuilt->distribution.find("…（共 40 组）") != std::string::npos);
}

// ═══════════════════════════════════════════════════════════════════════════
// 原生几何尺寸（`asset.size` 那一刀的落点）：M12–M16
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("mesh_cell_apply：原生几何尺寸≠视觉尺寸 ⟹ 缩放=视觉÷原生（逐轴配对），中心 y 用视觉高度") {
	// M12（去掉除法）/ M13（逐轴配对错）/ M14（中心改用缩放系数）三条红线的正靶。
	// 期望值 = 手算闭式，且三轴的 视觉/原生 比值刻意互不相等（2 / 0.5 / 4）：
	// 任何一处把 x/y/z 或 width/depth/height 与 geom* 配错对，都至少一枚列向量对不上。
	// 全部取值是二进制精确的（2/4/8/0.5），所以这里用**逐位**相等而不是 Approx——
	// 逐位断言才能把「其实没除」和「除了但顺序错」分开（Approx 会把 1 ulp 的差吞掉）。
	CellMap doc = mapOf();  // baseY=1、levelHeight=0.25、unit=0.5、origin=(-2.5,-2.5)
	doc.placements.push_back(placement(1u, kAsset, 1u, 2u, 2u, 3u, 0u, 0u, 1.0));
	const std::vector<PlacementAssetInfo> infos = {PlacementAssetInfo{
		.asset = kAsset, .width = 4.0, .depth = 8.0, .height = 2.0,
		.geomWidth = 2.0, .geomDepth = 2.0, .geomHeight = 4.0}};

	entt::registry rg;
	const entt::entity slot = addSlot(rg, kAsset, 0u);
	auto built = buildCellMapRuntime(rg, doc, infos);
	REQUIRE(built.has_value());
	REQUIRE(applyCellMap(rg, doc, *built, infos, nullptr).ok);

	const auto& tf = rg.get<Transform>(slot);
	// 视觉 = (x 4, y 2, z 8)；原生 = (x 2, y 4, z 2) ⟹ 缩放 = (2, 0.5, 4)
	CHECK(tf.absolute[0].x == 2.0);
	CHECK(tf.absolute[0].y == 0.0);
	CHECK(tf.absolute[0].z == 0.0);
	CHECK(tf.absolute[1].x == 0.0);
	CHECK(tf.absolute[1].y == 0.5);   // 2 ÷ 4（配成 2÷2 会得 1.0 = M13 红）
	CHECK(tf.absolute[1].z == 0.0);
	CHECK(tf.absolute[2].x == 0.0);
	CHECK(tf.absolute[2].y == 0.0);
	CHECK(tf.absolute[2].z == 4.0);   // 8 ÷ 2（配成 8÷4 会得 2.0 = M13 红）
	// 中心：x/z 由足迹定（yaw=0 ⟹ 足迹 2×3），y = 1 + 0×0.25 + 视觉高 2/2
	CHECK(tf.absolute[3].x == -1.5);  // -2.5 + (1 + 2*0.5)*0.5
	CHECK(tf.absolute[3].y == 2.0);   // M14：改用缩放系数会得到 1 + 0.5/2 = 1.25
	CHECK(tf.absolute[3].z == -0.75);  // -2.5 + (2 + 3*0.5)*0.5
	CHECK(tf.absolute[3].w == 1.0);
}

TEST_CASE("mesh_cell_apply：视觉=原生（真资产目录的形态）⟹ 缩放恰为 scale、中心 y = baseY+level×lh+scale×高/2") {
	// 目录条目由 placementInfoFromNativeSize 建：两组同值。闭式期望照任务书口径手算：
	// scale=0.9、高 2.5 ⟹ 三轴缩放 0.9；中心 y = 1 + 3×0.25 + 0.9×2.5/2 = 2.875。
	// 这里用 Approx：(W×0.9)/W 在这三枚数上实测逐位 = 0.9，但那是数值的巧合不是恒等式，
	// 断言不许依赖它（换一枚数就会漂 1 ulp ⟹ 随机红）。
	const CellMap map = mapOf();
	CellMap doc = map;
	doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 3u, 0u, 0.9));
	const std::vector<PlacementAssetInfo> infos = {PlacementAssetInfo{
		.asset = kAsset, .width = 2.5, .depth = 3.5, .height = 2.5,
		.geomWidth = 2.5, .geomDepth = 3.5, .geomHeight = 2.5}};

	entt::registry rg;
	const entt::entity slot = addSlot(rg, kAsset, 0u);
	auto built = buildCellMapRuntime(rg, doc, infos);
	REQUIRE(built.has_value());
	REQUIRE(applyCellMap(rg, doc, *built, infos, nullptr).ok);

	const auto& tf = rg.get<Transform>(slot);
	const glm::dvec3 len = columnLengths(tf.absolute);
	CHECK(len.x == doctest::Approx(0.9));
	CHECK(len.y == doctest::Approx(0.9));
	CHECK(len.z == doctest::Approx(0.9));
	CHECK(tf.absolute[3].y == doctest::Approx(2.875));
	// 阳性锚点：0.9 与「没除」的 2.25 / 3.15 差得远，与「除错轴」的 0.9×(2.5/3.5) 也差得远
	CHECK_FALSE(len.z == doctest::Approx(3.15));
	CHECK_FALSE(tf.absolute[3].y == doctest::Approx(1.0 + 3 * 0.25 + 3.15 * 0.5));
	// x/z：足迹 1×1 落在格 (0,0) ⟹ 中心 = -2.5 + (0+0.5)*0.5
	CHECK(tf.absolute[3].x == doctest::Approx(-2.25));
	CHECK(tf.absolute[3].z == doctest::Approx(-2.25));
	(void)map;
}

TEST_CASE("mesh_cell_apply：原生尺寸非法（0 / 负 / NaN）= 写前拒绝并点名，geom=1 反向半边照旧绿") {
	CellMap doc = mapOf();
	doc.placements.push_back(placement(1u, kAsset, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
	entt::registry rg;
	const entt::entity e = addSlot(rg, kAsset, 0u);
	auto built = buildCellMapRuntime(rg, doc, {});
	REQUIRE(built.has_value());

	const std::vector<PlacementAssetInfo> zero = {PlacementAssetInfo{
		.asset = kAsset, .geomWidth = 0.0}};
	const CellMapApplyResult badZero = applyCellMap(rg, doc, *built, zero, nullptr);
	CHECK(!badZero.ok);
	CHECK(badZero.reason.find("原生几何尺寸非法") != std::string::npos);
	requireSentinel(rg, e);

	const std::vector<PlacementAssetInfo> neg = {PlacementAssetInfo{
		.asset = kAsset, .geomHeight = -2.0}};
	const CellMapApplyResult badNeg = applyCellMap(rg, doc, *built, neg, nullptr);
	CHECK(!badNeg.ok);
	CHECK(badNeg.reason.find("原生几何尺寸非法") != std::string::npos);

	const std::vector<PlacementAssetInfo> nan = {PlacementAssetInfo{
		.asset = kAsset, .geomDepth = std::numeric_limits<double>::quiet_NaN()}};
	const CellMapApplyResult badNan = applyCellMap(rg, doc, *built, nan, nullptr);
	CHECK(!badNan.ok);
	CHECK(badNan.reason.find("原生几何尺寸非法") != std::string::npos);

	// 文案不许互为子串：上面「视觉尺寸」那条用例断言的是"尺寸非正或非有限"，
	// 若两条文案互相包含，M15（删掉原生判据）会让那一条也一起红 = 归因错到别的失败上。
	CHECK(badZero.reason.find("尺寸非正或非有限") == std::string::npos);
	requireSentinel(rg, e);

	// 反向半边：geom 全 1（单位盒默认）必须过，否则「恒拒」能冒充这条判据生效
	const auto ok = oneInfo(kAsset, 1.0, 1.0, 1.0);
	CHECK(applyCellMap(rg, doc, *built, ok, nullptr).ok);
}

TEST_CASE("mesh_cell_apply：placementInfoFromNativeSize 钉轴序（x→宽 y→高 z→深）与非法尺寸出口") {
	// M16。期望值出处 = 导出侧那枚 village_fence 的实测 AABB（宽 1 / 高 0.8 / 深 0.08）：
	// 三轴互不相等，写成 width=x,height=z,depth=y 之类立刻红。
	const std::array<double, 3> fence{1.0, 0.8, 0.08};
	const auto entry = placementInfoFromNativeSize(7u, fence);
	REQUIRE(entry.has_value());
	CHECK(entry->asset == 7u);
	CHECK(entry->width == 1.0);      // x
	CHECK(entry->height == 0.8);     // y
	CHECK(entry->depth == 0.08);     // z
	CHECK(entry->geomWidth == entry->width);    // 两组同值 ⟹ 缩放 = scale
	CHECK(entry->geomHeight == entry->height);
	CHECK(entry->geomDepth == entry->depth);
	// 缺省形态（单位盒先例）与目录条目的差别只有一个：geom 全 1
	CHECK(PlacementAssetInfo{}.geomWidth == 1.0);
	CHECK(PlacementAssetInfo{}.geomDepth == 1.0);
	CHECK(PlacementAssetInfo{}.geomHeight == 1.0);
	// 非法尺寸 = nullopt（调用方点名文件、不进目录）；0 是除数，负数翻面，NaN 传染整条矩阵
	CHECK_FALSE(placementInfoFromNativeSize(1u, std::array<double, 3>{1.0, 0.0, 1.0}).has_value());
	CHECK_FALSE(placementInfoFromNativeSize(1u, std::array<double, 3>{-1.0, 1.0, 1.0}).has_value());
	CHECK_FALSE(placementInfoFromNativeSize(1u,
		std::array<double, 3>{1.0, 1.0, std::numeric_limits<double>::quiet_NaN()}).has_value());
	CHECK_FALSE(placementInfoFromNativeSize(1u,
		std::array<double, 3>{1.0, std::numeric_limits<double>::infinity(), 1.0}).has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 资产组（多图元 glTF）：M18–M22
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("mesh_cell_apply：资产组应用 root 吃组矩阵、成员吃 root×相对，bindings 给 root") {
	// M18/M19/M21 的正靶。求值链实测结论：现行 ECS **无层级求值**（render_list 逐 MeshRef
	// 读自己的 Transform.absolute，见 main_scene::findSinglePrimitive 的注释），所以"只写 root"
	// 不会传播；正确写法 = root 写组矩阵、成员写「组矩阵 × 装配期相对」（不是每个成员各写
	// 一遍组矩阵，那会把部件全叠到组中心）。
	const CellMap map = flatMap();
	CellMap doc = map;
	doc.placements.push_back(placement(1u, 7u, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
	const std::vector<PlacementAssetInfo> infos = {groupInfo(7u, {101u, 102u})};

	const glm::dmat4 rootAssembly = glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, -3.0, 0.0});
	const std::vector<glm::dmat4> locals = {
		glm::translate(glm::dmat4{1.0}, glm::dvec3{1.0, 0.0, 0.0}),
		glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, 0.0, 2.0})};
	entt::registry rg;
	std::vector<entt::entity> children;
	const entt::entity root = addGroupInstance(rg, {101u, 102u}, {11u, 12u}, rootAssembly,
		locals, &children);
	auto built = buildCellMapRuntime(rg, doc, infos);
	REQUIRE(built.has_value());
	REQUIRE(built->pools.size() == 1u);
	CHECK(built->pools[0].slots.size() == 1u);  // 一条摆放占一个实例，不是一个图元
	REQUIRE(built->pools[0].members.size() == 1u);
	CHECK(built->pools[0].members[0].size() == 2u);

	std::vector<PlacementBinding> bindings;
	REQUIRE(applyCellMap(rg, doc, *built, infos, &bindings).ok);
	REQUIRE(bindings.size() == 1u);
	CHECK(bindings[0].id == 1u);
	CHECK(bindings[0].entity == root);    // M21：绑定给 root（高亮子树才覆盖全部图元）
	CHECK(bindings[0].objectSlot == 11u); // root 无 MeshRef ⟹ 取首成员槽号

	// 组矩阵：格 (0,0)、足迹 1×1、unit=1、origin=0、视觉高 2 ⟹ 中心 (0.5, 1, 0.5)。
	requireTranslation(rg.get<Transform>(root).absolute, 0.5, 1.0, 0.5);
	// 成员 = 组矩阵 × 相对（相对 = 装配期 local，root 的平移被反解掉）。
	requireTranslation(rg.get<Transform>(children[0]).absolute, 1.5, 1.0, 0.5);
	requireTranslation(rg.get<Transform>(children[1]).absolute, 0.5, 1.0, 2.5);
	// 反向锚点：各写一遍全矩阵会让两个成员都落在 (0.5, 1, 0.5)。
	CHECK_FALSE(rg.get<Transform>(children[0]).absolute[3].x == doctest::Approx(0.5));
	CHECK_FALSE(rg.get<Transform>(children[1]).absolute[3].z == doctest::Approx(0.5));

	// 空图再 apply：整组停到 y=-50，成员偏移保留（park 走同一份组矩阵）。
	const CellMap empty = map;
	REQUIRE(applyCellMap(rg, empty, *built, infos, nullptr).ok);
	// 无 placement 的 asset 恢复装配期原始位姿（不再 park；未转换的场景实体保持可见）。
	requireTranslation(rg.get<Transform>(root).absolute, 0.0, -3.0, 0.0);
	requireTranslation(rg.get<Transform>(children[0]).absolute, 1.0, -3.0, 0.0);
	requireTranslation(rg.get<Transform>(children[1]).absolute, 0.0, -3.0, 2.0);

	// 成员没挂进 root（Relationship 缺失）：构建期点名拒绝，不静默只动一部分。
	entt::registry broken;
	std::vector<entt::entity> brokenChildren;
	addGroupInstance(broken, {101u, 102u}, {11u, 12u}, rootAssembly, locals, &brokenChildren);
	broken.remove<Relationship>(brokenChildren[1]);
	const auto brokenBuilt = buildCellMapRuntime(broken, empty, infos);
	REQUIRE_FALSE(brokenBuilt.has_value());
	CHECK(brokenBuilt.error().find("Relationship") != std::string::npos);
	CHECK(brokenBuilt.error().find("asset=7") != std::string::npos);
}

TEST_CASE("mesh_cell_apply：两条摆放占两个实例，组间不串扰（槽按首成员槽号升序）") {
	CellMap doc = flatMap();
	// 乱序存放：id 序才是占槽序。
	doc.placements.push_back(placement(2u, 7u, 2u, 0u, 1u, 1u, 0u, 0u, 1.0));
	doc.placements.push_back(placement(1u, 7u, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
	const std::vector<PlacementAssetInfo> infos = {groupInfo(7u, {101u, 102u})};
	const std::vector<glm::dmat4> locals = {
		glm::translate(glm::dmat4{1.0}, glm::dvec3{1.0, 0.0, 0.0}),
		glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, 0.0, 2.0})};
	entt::registry rg;
	std::vector<entt::entity> firstChildren;
	std::vector<entt::entity> secondChildren;
	// 先建槽号大的实例：池排序必须按槽号，不按创建序。
	const entt::entity first = addGroupInstance(rg, {101u, 102u}, {21u, 22u},
		glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, -3.0, 0.0}), locals, &firstChildren);
	const entt::entity second = addGroupInstance(rg, {101u, 102u}, {11u, 12u},
		glm::translate(glm::dmat4{1.0}, glm::dvec3{5.0, -3.0, 5.0}), locals, &secondChildren);
	auto built = buildCellMapRuntime(rg, doc, infos);
	REQUIRE(built.has_value());
	REQUIRE(built->pools[0].slots.size() == 2u);

	std::vector<PlacementBinding> bindings;
	REQUIRE(applyCellMap(rg, doc, *built, infos, &bindings).ok);
	REQUIRE(bindings.size() == 2u);
	CHECK(bindings[0].id == 1u);
	CHECK(bindings[0].entity == second);  // 首成员槽号 11 < 21
	CHECK(bindings[1].id == 2u);
	CHECK(bindings[1].entity == first);
	// id=1 在格 (0,0) ⟹ 中心 (0.5,1,0.5)；id=2 在格 (2,0) ⟹ (2.5,1,0.5)。
	requireTranslation(rg.get<Transform>(second).absolute, 0.5, 1.0, 0.5);
	requireTranslation(rg.get<Transform>(first).absolute, 2.5, 1.0, 0.5);
	requireTranslation(rg.get<Transform>(secondChildren[0]).absolute, 1.5, 1.0, 0.5);
	requireTranslation(rg.get<Transform>(firstChildren[0]).absolute, 3.5, 1.0, 0.5);
}

TEST_CASE("mesh_cell_apply：资产组容量按实例数计，超容量拒绝且不写任何 Transform") {
	CellMap doc = flatMap();
	doc.placements.push_back(placement(1u, 7u, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
	doc.placements.push_back(placement(2u, 7u, 2u, 0u, 1u, 1u, 0u, 0u, 1.0));
	const std::vector<PlacementAssetInfo> infos = {groupInfo(7u, {101u, 102u})};
	const std::vector<glm::dmat4> locals = {
		glm::translate(glm::dmat4{1.0}, glm::dvec3{1.0, 0.0, 0.0}),
		glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, 0.0, 2.0})};
	entt::registry rg;
	std::vector<entt::entity> children;
	const entt::entity root = addGroupInstance(rg, {101u, 102u}, {11u, 12u},
		glm::translate(glm::dmat4{1.0}, glm::dvec3{0.0, -3.0, 0.0}), locals, &children);
	auto built = buildCellMapRuntime(rg, doc, infos);
	REQUIRE(built.has_value());
	REQUIRE(built->pools[0].slots.size() == 1u);  // M20：按图元数会是 2

	std::vector<PlacementBinding> bindings;
	const CellMapApplyResult report = applyCellMap(rg, doc, *built, infos, &bindings);
	CHECK(!report.ok);
	CHECK(report.failedItemId.find("asset=7") != std::string::npos);
	CHECK(report.reason.find("超过池容量 1") != std::string::npos);
	CHECK(bindings.empty());
	// 阳性锚点：一个都没写（root 与成员都停在装配期位姿）。
	requireTranslation(rg.get<Transform>(root).absolute, 0.0, -3.0, 0.0);
	requireTranslation(rg.get<Transform>(children[0]).absolute, 1.0, -3.0, 0.0);

	// 反向半边：一条摆放必须成功（防「恒拒」冒充容量判据）。
	CellMap one = flatMap();
	one.placements.push_back(placement(1u, 7u, 0u, 0u, 1u, 1u, 0u, 0u, 1.0));
	REQUIRE(applyCellMap(rg, one, *built, infos, nullptr).ok);
}

TEST_CASE("mesh_cell_apply：目录条目门（M22）多图元缺 groupId 拒、单图元回落、合法组字段落库") {
	const std::array<double, 3> size{1.0, 2.0, 3.0};
	// 多图元 + 没登记 groupId = 拒，消息点名文件、图元数与修法。
	const auto noGroup = placementEntryForModel(PlacementModelShape{
		.asset = 7u, .primAssets = {101u, 102u}, .nativeSize = size,
		.name = "gatehouse", .fallbackGroupId = "village_fantasy_gatehouse"},
		"models/village_fantasy_gatehouse.glb");
	REQUIRE_FALSE(noGroup.has_value());
	CHECK(noGroup.error().find("village_fantasy_gatehouse.glb") != std::string::npos);
	CHECK(noGroup.error().find("groupId") != std::string::npos);
	CHECK(noGroup.error().find("2 个图元") != std::string::npos);

	// 单图元可省略：回落文件名基名，老行为（成员一枚）不变。
	const auto single = placementEntryForModel(PlacementModelShape{
		.asset = 3u, .primAssets = {55u}, .nativeSize = size,
		.name = "lamp", .fallbackGroupId = "village_fantasy_lamp"},
		"models/village_fantasy_lamp.glb");
	REQUIRE(single.has_value());
	CHECK(single->asset == 3u);
	CHECK(single->groupId == "village_fantasy_lamp");
	CHECK(single->primAssets.size() == 1u);

	// 多图元 + 显式 groupId = 放行；成员表与展示名原样落库。
	const auto group = placementEntryForModel(PlacementModelShape{
		.asset = 7u, .primAssets = {101u, 102u}, .nativeSize = size,
		.name = "gatehouse", .groupId = std::string("village_fantasy_gatehouse"),
		.fallbackGroupId = "ignored"}, "models/village_fantasy_gatehouse.glb");
	REQUIRE(group.has_value());
	CHECK(group->groupId == "village_fantasy_gatehouse");
	CHECK(group->primAssets.size() == 2u);
	CHECK(group->name == "gatehouse");

	// 尺寸不可用 = 拒（值域判据本体在 placementInfoFromNativeSize，这里只钉文件被点名）。
	const auto badSize = placementEntryForModel(PlacementModelShape{
		.asset = 7u, .primAssets = {101u}, .nativeSize = {1.0, 0.0, 3.0}},
		"models/bad.glb");
	REQUIRE_FALSE(badSize.has_value());
	CHECK(badSize.error().find("bad.glb") != std::string::npos);
	CHECK(badSize.error().find("asset.size") != std::string::npos);

	// 空成员表 = 拒（防手填 shape 绕过更早的空模型判据）。
	const auto noPrims = placementEntryForModel(PlacementModelShape{
		.asset = 7u, .nativeSize = size}, "models/empty.glb");
	REQUIRE_FALSE(noPrims.has_value());
	CHECK(noPrims.error().find("empty.glb") != std::string::npos);
}

TEST_CASE("mesh_cell_apply：目录 groupId 唯一性断言点名两个模型，空 groupId 不参与") {
	PlacementAssetInfo a;
	a.asset = 1u; a.name = "gatehouse"; a.groupId = "village_fantasy_gatehouse";
	PlacementAssetInfo b;
	b.asset = 2u; b.name = "inn"; b.groupId = "village_fantasy_gatehouse";
	const std::vector<PlacementAssetInfo> dup{a, b};
	const auto bad = validateGroupIds(dup);
	REQUIRE_FALSE(bad.has_value());
	CHECK(bad.error().find("village_fantasy_gatehouse") != std::string::npos);
	CHECK(bad.error().find("gatehouse") != std::string::npos);
	CHECK(bad.error().find("inn") != std::string::npos);
	CHECK(bad.error().find("asset=1") != std::string::npos);
	CHECK(bad.error().find("asset=2") != std::string::npos);

	b.groupId = "village_fantasy_inn";
	const std::vector<PlacementAssetInfo> unique{a, b};
	CHECK(validateGroupIds(unique).has_value());

	// 空 groupId = 老调用方/回落原型表：不参与唯一性（两条空不算重复）。
	PlacementAssetInfo c;
	c.asset = 3u;
	const std::vector<PlacementAssetInfo> withEmpty{a, c};
	CHECK(validateGroupIds(withEmpty).has_value());
}

}  // namespace RGL
