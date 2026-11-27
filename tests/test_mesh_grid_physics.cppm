module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
/**
 * test_mesh_grid_physics —— 用真实刚体（Jolt）给格子规则做**独立对拍**（无设备）。
 *
 * ## 为什么游戏不用物理，却还要跑物理
 * 试玩逻辑刻意不接刚体（格子回合、位置永远在格心，见 `mesh_grid_rules.cppm` 与
 * `docs/编辑器物理接入_评估.md` 文首裁决）。但“规则说这一格推不过去”是一个**几何断言**：
 * 高一层柱子的侧壁真的挡得住箱子吗？箱子的落点真的等于 `height + 半高` 吗？两枚箱子
 * 真的会碰在一起吗？这些可以用 Jolt 独立回答一次。对拍的价值不在“以后要不要用物理”，
 * 而在**给规则的地基找一份不共享代码的证人**：规则算错时，物理读数不会跟着错。
 *
 * ## 对拍什么、不对拍什么
 * - 对拍：同层可走 / 高一层挡住 / 箱子落在柱顶的高度 / 箱-箱接触。前两条同时断言
 *   `planPush` 的预测与刚体位移方向一致；
 * - **不对拍**：① 不连推——物理会把第二枚箱子一起推走，而规则层明确拒绝连锁，这是玩法
 *   裁决，不是碰撞能力断言；② 降层——物理会让箱子掉下去，规则要求连接件/落下规则，v1
 *   故意拒绝；③ 对角防穿角——那是“角色点”的格子规则，不是箱子的扫掠碰撞。
 *   三类差异都在用例里写明，避免下一个人把“物理不一样”当成规则 bug。
 *
 * ## 期望值出处
 * 位移/落点全部是闭式：速度 × 步数 × 固定步长；静止中心 y = 柱顶 + 半高。不从被测规则
 * 反推，也不从 Jolt 内部常量反推。物理的穿透余量（Jolt 默认约 2cm）用 3–4cm 容差吸收，
 * 理由同 tests/test_physics.cppm 的落地用例。
 *
 * ## 变异红线（改哪一行会让我红）
 *  M1 `planPush` 去掉同层判断 → 「高一层挡住」的规则半边变 allowed，与物理位移对不上；
 *  M2 物理侧静态柱的高度写错（`halfExtents.y` 用 h 而不是 h/2）→ 落点 y 与闭式差一格；
 *  M3 把动态箱的初始高度放到柱子里 → 接触解算把箱子弹开，位移/落点断言红；
 *  M4 物理侧把静态柱写成 dynamicBody → 柱子自己动，落点与挡墙读数都红。
 */
export module test_mesh_grid_physics;

import rlstd;
import test_support;
import mesh_doc;          // MeshDoc（规则输入）
import mesh_grid_rules;  // planStep / planPush
import physics;          // PhysicsWorld / PhysicsBodyDesc（Jolt）

namespace RGL {
namespace {

using testing::expectNear;

constexpr float kFixedStep = 1.0f / 60.0f;
constexpr PhysicsTuning kTuning{kFixedStep};
constexpr float kBoxHalf = 0.25f;   // 推箱用的箱子半轴（1m 格子里的小箱子）
constexpr float kPropHalf = 0.5f;   // 落点对拍用：与 doc 道具 scale=1.0 的半高一致
constexpr uint32_t kPushSteps = 30;  // 0.5s；2m/s 下无阻挡应走约 1m

/** 一列格子（行主序，height=1）的 doc；道具格由调用方铺。 */
MeshDoc rowDoc(std::initializer_list<uint32_t> heights) {
	MeshDoc doc;
	doc.width = static_cast<uint32_t>(heights.size());
	doc.height = 1;
	doc.spacing = 1.0;
	doc.heights.assign(heights);
	doc.propAsset = 2;
	return doc;
}

/** 静态柱：足迹 1×1、柱高 h；中心 (x, h/2, z)。与 mesh_doc_apply 的格子口径同源。 */
uint32_t addColumn(PhysicsWorld& world, double x, double z, uint32_t height) {
	PhysicsBodyDesc desc;
	desc.shape.kind = PhysicsShapeKind::box;
	desc.shape.halfExtents = glm::vec3(0.5f, static_cast<float>(height) * 0.5f, 0.5f);
	desc.motion = PhysicsMotion::staticBody;
	return world.addBody(desc, PhysicsPose{.position = {x, height * 0.5, z}});
}

/** 动态箱：半轴 half，放在 (x, y, z)；摩擦/弹性清零，隔离“碰撞几何”这一件事。 */
uint32_t addBox(PhysicsWorld& world, double x, double y, double z, float half) {
	PhysicsBodyDesc desc;
	desc.shape.kind = PhysicsShapeKind::box;
	desc.shape.halfExtents = glm::vec3(half);
	desc.motion = PhysicsMotion::dynamicBody;
	desc.mass = 1.0f;
	desc.friction = 0.0f;
	desc.restitution = 0.0f;
	return world.addBody(desc, PhysicsPose{.position = {x, y, z}});
}

/** 推一次：无重力、无摩擦，水平速度 2m/s 跑 0.5s；返回箱子的 x 位移。 */
double simulatePush(std::initializer_list<uint32_t> heights, uint32_t boxCell) {
	PhysicsWorld world(16, kTuning);
	world.setGravity(glm::vec3(0.0f));  // 隔离碰撞几何：不让重力/摩擦掺进位移
	uint32_t col = 0;
	for (const uint32_t h : heights) {
		const uint32_t handle = addColumn(world, static_cast<double>(col), 0.0, h);
		REQUIRE(handle != 0u);
		++col;
	}
	const double startX = static_cast<double>(boxCell);
	// 0.01m 气隙：避免初始就压在柱顶触发接触解算；无重力时它会保持这个高度。
	const uint32_t box = addBox(world, startX, static_cast<double>(heights.begin()[boxCell]) + kBoxHalf + 0.01,
		0.0, kBoxHalf);
	REQUIRE(box != 0u);
	world.setLinearVelocity(box, glm::dvec3{2.0, 0.0, 0.0});
	world.stepFixed(kPushSteps);
	return world.pose(box).position.x - startX;
}

}  // namespace

TEST_CASE("物理对拍：同层格可推，高一层柱子的侧壁挡住——规则与刚体一致") {
	// 规则半边：三格同层 = 可推；第三格高一层 = 明确拒绝（HeightMismatch）。
	MeshDoc flat = rowDoc({1, 1, 1});
	flat.props = {1};
	const auto allowed = planPush(flat, 1, GridDir::East);
	REQUIRE(allowed.has_value());
	CHECK(allowed->to == 2u);

	MeshDoc step = rowDoc({1, 1, 2});
	step.props = {1};
	const auto refused = planPush(step, 1, GridDir::East);
	REQUIRE_FALSE(refused.has_value());
	CHECK(refused.error() == GridBlock::HeightMismatch);

	// 物理半边：同一组几何，2m/s 推 0.5s。
	const double freeMove = simulatePush({1, 1, 1}, 1);
	const double wallMove = simulatePush({1, 1, 2}, 1);
	MESSAGE("【读数】同层推箱位移 = ", freeMove, " m；高一层侧壁挡住位移 = ", wallMove, " m");
	// 无阻挡应跨过一格（0.5s × 2m/s ≈ 1m，含 Jolt 线性阻尼仍 > 0.5m）。
	CHECK(freeMove > 0.5);
	// 侧壁在 x=1.5，箱子右脸从 1.25 出发：最多走 0.25m（再扣穿透余量）。
	CHECK(wallMove < 0.3);
	// 两条读数必须分得开：规则说“能过”的那组也确实走得更远，不是两边都卡住。
	CHECK(freeMove > wallMove + 0.5);
}

TEST_CASE("物理对拍：箱子落在柱顶，中心 y = 柱高 + 半高（doc→transform 同一口径）") {
	PhysicsWorld world(16, kTuning);
	world.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
	const uint32_t column = addColumn(world, 0.0, 0.0, 2);  // 柱顶 y=2
	REQUIRE(column != 0u);
	// 与编辑器道具同口径：scale=1 的球半高 0.5 ⟹ apply 写 y = height + 0.5。
	const uint32_t box = addBox(world, 0.0, 4.0, 0.0, kPropHalf);
	REQUIRE(box != 0u);
	world.stepFixed(240);

	const PhysicsPose pose = world.pose(box);
	MESSAGE("【读数】柱高 2、半高 0.5 ⟹ 落点 y = ", pose.position.y, " m（闭式 2.5）");
	// 闭式：2（柱顶）+ 0.5（半高）；留 4cm 吸收 Jolt 的穿透余量。
	expectNear(pose.position.y, 2.5, 0.0, 0.04);
	expectNear(pose.position.x, 0.0, 0.0, 0.02);
	expectNear(pose.position.z, 0.0, 0.0, 0.02);
}

TEST_CASE("物理能力：动态箱子互撞会传递运动；规则层刻意不连推（不是碰撞缺陷）") {
	// 物理事实：A 撞上 B，B 会动（箱-箱接触被求解器检测到）。
	PhysicsWorld world(16, kTuning);
	world.setGravity(glm::vec3(0.0f));
	const uint32_t column = addColumn(world, 1.0, 0.0, 1);  // 两箱脚下的柱子（同层）
	REQUIRE(column != 0u);
	REQUIRE(addColumn(world, 2.0, 0.0, 1) != 0u);
	const uint32_t a = addBox(world, 1.0, 1.0 + kBoxHalf + 0.01, 0.0, kBoxHalf);
	const uint32_t b = addBox(world, 2.0, 1.0 + kBoxHalf + 0.01, 0.0, kBoxHalf);
	REQUIRE(a != 0u);
	REQUIRE(b != 0u);
	world.setLinearVelocity(a, glm::dvec3{2.0, 0.0, 0.0});
	world.stepFixed(kPushSteps);

	const PhysicsPose poseA = world.pose(a);
	const PhysicsPose poseB = world.pose(b);
	MESSAGE("【读数】推 A 后 A.x = ", poseA.position.x, "，B.x = ", poseB.position.x,
		"，中心距 = ", poseB.position.x - poseA.position.x);
	CHECK(poseB.position.x > 2.05);  // B 被撞走（物理确实做了箱-箱碰撞）
	// 两箱不互相穿透：中心距 ≥ 两半轴之和 - 穿透余量。
	CHECK(poseB.position.x - poseA.position.x >= 2.0 * kBoxHalf - 0.05);
	// 阳性锚：A 确实动了（否则“B 动”可能是初始重叠弹开而不是碰撞传递）。
	CHECK(poseA.position.x > 1.05);

	// 规则半边：同样布局下，A 的格子步进预测“不连推”（玩法裁决）。
	MeshDoc doc = rowDoc({1, 1, 1});
	doc.props = {1, 2};
	const auto step = planStep(doc, 0, GridDir::East);
	REQUIRE_FALSE(step.has_value());
	CHECK(step.error() == GridBlock::DestinationOccupied);
}

}  // namespace RGL