module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>

/**
 * test_physics —— 刚体物理世界（`rgl/base/physics.cppm` + `physics_types.cppm`）的
 * **无设备**判据（`just test` 毫秒级；需要 Jolt，但不需要 Vulkan/窗口）。
 *
 * ## 判据的期望值出处（独立于实现，不抄被测码）
 *
 * - **静止高度**：盒半轴 h 放在地面顶上，静置后中心 y = h（几何闭式；不是从实现里读出来的）；
 * - **自由落体方向**：动态盒在无地面时 y 必须下降；静态盒必须不动（重力只作用于动态体）；
 * - **冲量方向**：+x 冲量 ⟹ x 增大；中心冲量不产生角速度，偏离质心的同向冲量必须产生Rotation；
 * - **确定性**：同初始状态、同固定步数 ⟹ 两份世界逐体位置差 < 1e-5（Jolt 单线程 + 固定步）；
 * - **堆塔**：三箱从悬空开始落稳后，底/顶中心分别在 0.5 / 2.5；给顶箱一个抬高的 +x 冲量后
 *   顶箱 x 明显移动，而对照组（同世界不施冲量）顶箱 x 仍在噪声内。
 *
 * ## 变异红线声明（哪条变异让我红）
 *
 * - `PhysicsWorld::step` 删掉 `system.Update(...)` 调用 → 全部运动类断言红（落体/堆塔/冲量）；
 * - `addImpulseAt` 退化成 `addImpulse`（丢掉作用点）→ 「偏离质心产生转动」那条红；
 * - `matrixOfPose` 的四元数构造序写错（w/x 互换）→ `poseOfMatrix / matrixOfPose` 往返红；
 * - 地面 body 的运动类型从 static 写成 dynamic → 地面在落体测试里跟着掉，静止高度红；
 * - `setLinearVelocity` 的符号取反 → 速度积分方向红；
 * - **桥接层忽略传入的 `fixed_step_seconds`、硬编码 1/60** → 「固定步承重」用例红：
 *   120Hz 世界本该在 dt=1/120 内走一步，硬编码后两步都没动，高度差归零。
 * - **桥接层把 `maxSubSteps` 硬编码成 4**（M5）→ 「追步上限承重」用例红：
 *   上限 1 与 4 的世界走同样步数，同一高度起始的两个刚体最后高度相同。
 * - **桥接层把单帧安全夹硬编码成 0.1**（M4）→ 「安全夹承重」用例红：
 *   夹值 0.01 的世界本该一步不走，硬编码后也走 4 步、明显下落。
 *
 * 期望值出处：1/60 与 1/120 是手算的闭式频率，不从被测实现读取；test 显式构造
 * `PhysicsTuning`（无默认值），不依赖 sim.lua（那是解析层的判据，见 test_sim_config）。
 *
 * ## 已知边界（不是判据）
 *
 * - 不测「摩擦系数精确值」（Jolt 的组合摩擦是材质对函数，闭式期望值不在本仓契约里）；
 * - 不测「堆塔倒塌的完整轨迹」（只测方向与是否移动；轨迹是求解器内部，跨版本会变）。
 */
export module test_physics;

import rlstd;
import test_support;
import physics;

namespace RGL {
namespace {

using testing::expectNear;

/** 显式测试常量（手算，不抄实现；旧 kPhysicsFixedStep 常量已删）。 */
constexpr float kTestStep60 = 1.0f / 60.0f;
constexpr float kTestStep120 = 1.0f / 120.0f;
constexpr uint32_t kTestMaxSubSteps = 4;
constexpr float kTestClamp = 0.1f;
constexpr PhysicsTuning kTuning60{kTestStep60, kTestMaxSubSteps, kTestClamp};

/** 动态盒（默认 mass 1 / friction 0.5 / restitution 0）。 */
uint32_t addBox(PhysicsWorld& world, const glm::dvec3& position, float halfExtent,
	float mass = 1.0f, float friction = 0.5f) {
	PhysicsBodyDesc desc;
	desc.shape.kind = PhysicsShapeKind::box;
	desc.shape.halfExtents = glm::vec3(halfExtent);
	desc.motion = PhysicsMotion::dynamicBody;
	desc.mass = mass;
	desc.friction = friction;
	return world.addBody(desc, PhysicsPose{position, glm::quat{1.0f, 0.0f, 0.0f, 0.0f}});
}

/** 静态盒（地面/墙）。 */
uint32_t addStaticBox(PhysicsWorld& world, const glm::dvec3& position,
	const glm::vec3& halfExtents) {
	PhysicsBodyDesc desc;
	desc.shape.kind = PhysicsShapeKind::box;
	desc.shape.halfExtents = halfExtents;
	desc.motion = PhysicsMotion::staticBody;
	return world.addBody(desc, PhysicsPose{position, glm::quat{1.0f, 0.0f, 0.0f, 0.0f}});
}

/** 按固定步长推进 n 步（每步恰好一个 1/60s 子步；不依赖墙钟）。 */
void stepFixed(PhysicsWorld& world, uint32_t n) {
	for (uint32_t i = 0; i < n; ++i)
		world.step(kTestStep60);
}

/** 四元数绕轴转角（弧度；用 |w| 消掉 q 与 -q 的双覆盖）。 */
double rotationAngle(const glm::quat& q) {
	const float w = std::min(1.0f, std::abs(q.w));
	return 2.0 * std::acos(static_cast<double>(w));
}

} // namespace

TEST_CASE("physics：poseOfMatrix / matrixOfPose 往返（平移 + 90° 绕 Y）") {
	const glm::dmat4 m = glm::translate(glm::dmat4(1.0), glm::dvec3(1.0, 2.0, 3.0))
		* glm::dmat4(glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0, 1, 0)));
	const PhysicsPose pose = poseOfMatrix(m);
	expectNear(pose.position.x, 1.0, 0.0, 1e-12);
	expectNear(pose.position.y, 2.0, 0.0, 1e-12);
	expectNear(pose.position.z, 3.0, 0.0, 1e-12);
	const glm::dmat4 back = matrixOfPose(pose);
	for (int c = 0; c < 4; ++c)
		for (int r = 0; r < 4; ++r)
			expectNear(back[c][r], m[c][r], 0.0, 1e-6);
	// 反向锚点：单位矩阵的位姿必须是单位位姿（四元数构造序写错会在这里红）
	const PhysicsPose id = poseOfMatrix(glm::dmat4(1.0));
	expectNear(id.rotation.w, 1.0, 0.0, 1e-6);
	expectNear(id.rotation.x, 0.0, 0.0, 1e-6);
}

TEST_CASE("physics：动态盒落到地面并停在半高处；静态地面不动（重力只作用于动态体）") {
	PhysicsWorld world(64, kTuning60);
	world.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
	const uint32_t ground = addStaticBox(world, {0.0, -0.5, 0.0}, {10.0f, 0.5f, 10.0f});
	const uint32_t box = addBox(world, {0.0, 3.0, 0.0}, 0.5f);
	REQUIRE(ground != 0u);
	REQUIRE(box != 0u);
	CHECK(world.bodyCount() == 2u);

	// 阳性锚点：落之前就在 3m 高（否则「落到 0.5」这条会在一个本来就在地面的盒子上恒真）
	expectNear(world.pose(box).position.y, 3.0, 0.0, 1e-6);
	stepFixed(world, 240);

	const PhysicsPose groundPose = world.pose(ground);
	const PhysicsPose boxPose = world.pose(box);
	expectNear(groundPose.position.y, -0.5, 0.0, 1e-6); // 静态体一动不动
	// 盒中心 ≈ 半轴高。留 3cm 而不是 2cm：Jolt 的接触求解允许穿透余量
	//（PhysicsSettings::mPenetrationSlop，默认 2cm），实测停在 0.48；判据要的是
	//「落在地面上」而不是「穿透余量恰为 0」。
	expectNear(boxPose.position.y, 0.5, 0.0, 0.03);
	expectNear(boxPose.position.x, 0.0, 0.0, 0.02);
	expectNear(boxPose.position.z, 0.0, 0.0, 0.02);
}

TEST_CASE("physics：自由落体方向（无地面 ⟹ 动态盒下降；静态盒不动）") {
	PhysicsWorld dynamicWorld(16, kTuning60);
	dynamicWorld.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
	const uint32_t box = addBox(dynamicWorld, {0.0, 5.0, 0.0}, 0.5f);
	REQUIRE(box != 0u);
	expectNear(dynamicWorld.pose(box).position.y, 5.0, 0.0, 1e-6);
	stepFixed(dynamicWorld, 60);
	CHECK(dynamicWorld.pose(box).position.y < 4.0); // 方向：必须下降（不写精确值，避免绑定积分格式）

	PhysicsWorld staticWorld(16, kTuning60);
	staticWorld.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
	const uint32_t fixed = addStaticBox(staticWorld, {0.0, 5.0, 0.0}, {0.5f, 0.5f, 0.5f});
	REQUIRE(fixed != 0u);
	stepFixed(staticWorld, 60);
	expectNear(staticWorld.pose(fixed).position.y, 5.0, 0.0, 1e-6);
}

TEST_CASE("physics：线速度积分（+x 速度 ⟹ x 增大；零速度 ⟹ 不动）") {
	PhysicsWorld world(16, kTuning60);
	world.setGravity(glm::vec3(0.0f));
	const uint32_t moving = addBox(world, {0.0, 0.0, 0.0}, 0.5f);
	const uint32_t still = addBox(world, {0.0, 2.0, 0.0}, 0.5f);
	REQUIRE(moving != 0u);
	REQUIRE(still != 0u);
	world.setLinearVelocity(moving, glm::dvec3(1.0, 0.0, 0.0));
	stepFixed(world, 60);
	CHECK(world.pose(moving).position.x > 0.7);   // 1 m/s × 1 s（留积分近似余量）
	expectNear(world.pose(still).position.x, 0.0, 0.0, 1e-6);
}

TEST_CASE("physics：质心冲量不转，偏离质心的同向冲量必须转（扭矩路径）") {
	PhysicsWorld centerWorld(16, kTuning60);
	centerWorld.setGravity(glm::vec3(0.0f)); // 无重力/无地面：只看冲量产生的角运动
	const uint32_t center = addBox(centerWorld, {0.0, 0.0, 0.0}, 0.5f, 1.0f);
	REQUIRE(center != 0u);
	centerWorld.addImpulse(center, glm::vec3(0.2f, 0.0f, 0.0f));
	stepFixed(centerWorld, 60);
	CHECK(rotationAngle(centerWorld.pose(center).rotation) < 0.02);

	PhysicsWorld offsetWorld(16, kTuning60);
	offsetWorld.setGravity(glm::vec3(0.0f));
	const uint32_t offset = addBox(offsetWorld, {0.0, 0.0, 0.0}, 0.5f, 1.0f);
	REQUIRE(offset != 0u);
	const glm::dvec3 point = offsetWorld.pose(offset).position + glm::dvec3(0.0, 0.5, 0.0);
	offsetWorld.addImpulseAt(offset, glm::vec3(0.2f, 0.0f, 0.0f), point);
	stepFixed(offsetWorld, 60);
	CHECK(rotationAngle(offsetWorld.pose(offset).rotation) > 0.05);
}

TEST_CASE("physics：两箱悬空落稳（底 0.5 / 顶 1.5；掉穿 = 红）") {
	PhysicsWorld world(64, kTuning60);
	world.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
	const uint32_t ground = addStaticBox(world, {0.0, -0.5, 0.0}, {10.0f, 0.5f, 10.0f});
	const uint32_t bottom = addBox(world, {0.0, 1.2, 0.0}, 0.5f);
	const uint32_t top = addBox(world, {0.0, 2.2, 0.0}, 0.5f);
	REQUIRE(ground != 0u);
	REQUIRE(bottom != 0u);
	REQUIRE(top != 0u);
	stepFixed(world, 300);
	expectNear(world.pose(bottom).position.y, 0.5, 0.0, 0.05);
	expectNear(world.pose(top).position.y, 1.5, 0.0, 0.08);
	// 反向下界：掉穿地面时两个 y 都会是负数，这里点名声明的期望值就在上面
	CHECK(world.pose(bottom).position.y > 0.0);
	CHECK(world.pose(top).position.y > 0.0);
}

TEST_CASE("physics：确定性（同初始状态 + 同固定步数 ⟹ 逐体位置差 < 1e-5）") {
	auto setup = [](PhysicsWorld& world) {
		world.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
		(void)addStaticBox(world, {0.0, -0.5, 0.0}, {10.0f, 0.5f, 10.0f});
		(void)addBox(world, {0.1, 2.0, -0.2}, 0.5f);
		(void)addBox(world, {-0.3, 3.0, 0.4}, 0.4f);
		(void)addBox(world, {0.5, 4.0, 0.1}, 0.3f);
	};
	PhysicsWorld a(64, kTuning60);
	PhysicsWorld b(64, kTuning60);
	setup(a);
	setup(b);
	stepFixed(a, 300);
	stepFixed(b, 300);
	REQUIRE(a.bodyCount() == b.bodyCount());
	for (uint32_t handle = 1; handle <= a.bodyCount(); ++handle) {
		const glm::dvec3 pa = a.pose(handle).position;
		const glm::dvec3 pb = b.pose(handle).position;
		expectNear(pa.x, pb.x, 0.0, 1e-5);
		expectNear(pa.y, pb.y, 0.0, 1e-5);
		expectNear(pa.z, pb.z, 0.0, 1e-5);
	}
}

TEST_CASE("physics：推塔（顶箱抬高点冲量 ⟹ 明显移动；对照组不动）") {
	auto setupTower = [](PhysicsWorld& world, uint32_t& top) {
		world.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
		(void)addStaticBox(world, {0.0, -0.5, 0.0}, {10.0f, 0.5f, 10.0f});
		(void)addBox(world, {0.0, 0.5, 0.0}, 0.5f, 1.0f, 0.8f);
		(void)addBox(world, {0.0, 1.5, 0.0}, 0.5f, 1.0f, 0.8f);
		top = addBox(world, {0.0, 2.5, 0.0}, 0.5f, 1.0f, 0.8f);
		REQUIRE(top != 0u);
		stepFixed(world, 120); // 先落稳（初始就是恰好叠放，这 120 步是让接触约束收敛）
	};

	PhysicsWorld pushed(64, kTuning60);
	uint32_t pushedTop = 0;
	setupTower(pushed, pushedTop);
	const PhysicsPose before = pushed.pose(pushedTop);
	pushed.addImpulseAt(pushedTop, glm::vec3(6.0f, 0.0f, 0.0f),
		before.position + glm::dvec3(0.0, 0.4, 0.0));
	stepFixed(pushed, 180);

	PhysicsWorld control(64, kTuning60);
	uint32_t controlTop = 0;
	setupTower(control, controlTop);
	const PhysicsPose controlBefore = control.pose(controlTop);
	stepFixed(control, 180);

	// 方向 + 量级：顶箱必须被推走；对照组必须在噪声内（否则"移动"可能是自己倒的）
	CHECK(pushed.pose(pushedTop).position.x - before.position.x > 0.2);
	CHECK(std::abs(control.pose(controlTop).position.x - controlBefore.position.x) < 0.05);
}

TEST_CASE("physics：无效句柄安全（0 / 已删除）") {
	PhysicsWorld world(8, kTuning60);
	CHECK_FALSE(world.hasBody(0));
	CHECK_FALSE(world.hasBody(1));
	world.setPose(0, PhysicsPose{});
	world.addImpulse(0, glm::vec3(1.0f));
	const uint32_t box = addBox(world, {0.0, 1.0, 0.0}, 0.5f);
	REQUIRE(box != 0u);
	CHECK(world.hasBody(box));
	CHECK(world.bodyCount() == 1u);
	world.removeBody(box);
	CHECK_FALSE(world.hasBody(box));
	CHECK(world.bodyCount() == 0u);
	// 删除后 step 不崩（空世界推进是合法路径）
	stepFixed(world, 10);
}

TEST_CASE("physics：固定步真的承重（同一 dt=1/120，60Hz 走 0 步 / 120Hz 走 1 步）") {
	PhysicsWorld hz60(16, kTuning60);
	PhysicsWorld hz120(16, PhysicsTuning{kTestStep120, kTestMaxSubSteps, kTestClamp});
	auto setup = [](PhysicsWorld& world) {
		world.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
		REQUIRE(addBox(world, {0.0, 5.0, 0.0}, 0.5f) != 0u);
		// 阳性锚点：落之前确实在 5m（否则「落点差」可能只是两份世界初始就不同）
		expectNear(world.pose(1).position.y, 5.0, 0.0, 1e-6);
	};
	setup(hz60);
	setup(hz120);

	hz60.step(kTestStep120);
	hz120.step(kTestStep120);
	const double y60 = hz60.pose(1).position.y;
	const double y120 = hz120.pose(1).position.y;
	// 闭式：1/120 < 1/60 ⟹ 60Hz 累积器不够一步、一动不动；120Hz 恰好一步、已经下落
	expectNear(y60, 5.0, 0.0, 1e-9);
	CHECK(y120 < 5.0 - 1e-4);
	CHECK(y60 - y120 > 1e-4);  // 两种频率落点差可测 = 传入值真被消费
}

TEST_CASE("physics：追步上限真的承重（maxSubSteps=1 vs 4，同一 dt=0.1s）") {
	PhysicsWorld one(16, PhysicsTuning{kTestStep60, 1u, kTestClamp});
	PhysicsWorld four(16, PhysicsTuning{kTestStep60, 4u, kTestClamp});
	auto setup = [](PhysicsWorld& world) {
		world.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
		REQUIRE(addBox(world, {0.0, 5.0, 0.0}, 0.5f) != 0u);
		expectNear(world.pose(1).position.y, 5.0, 0.0, 1e-6);
	};
	setup(one);
	setup(four);
	// 阳性锚点：两份世界推进前高度逐位相同，否则「走几步」不可归因
	const double initialGap = one.pose(1).position.y - four.pose(1).position.y;
	expectNear(initialGap, 0.0, 0.0, 1e-9);

	one.step(0.1f);
	four.step(0.1f);
	const double y1 = one.pose(1).position.y;
	const double y4 = four.pose(1).position.y;
	// 闭式：0.1s = 6 个 1/60 步 > 两个上限；上限 1 只走一步、上限 4 走四步
	CHECK(y1 > y4);
	CHECK(y1 < 5.0);
	CHECK(y4 < y1 - 1e-3);
}

TEST_CASE("physics：桥接层单帧安全夹真的承重（0.01s vs 0.1s，输入 dt=0.5s）") {
	PhysicsWorld small(16, PhysicsTuning{kTestStep60, kTestMaxSubSteps, 0.01f});
	PhysicsWorld normal(16, kTuning60);
	auto setup = [](PhysicsWorld& world) {
		world.setGravity(glm::vec3(0.0f, -10.0f, 0.0f));
		REQUIRE(addBox(world, {0.0, 5.0, 0.0}, 0.5f) != 0u);
		expectNear(world.pose(1).position.y, 5.0, 0.0, 1e-6);
	};
	setup(small);
	setup(normal);
	const double initialGap = small.pose(1).position.y - normal.pose(1).position.y;
	expectNear(initialGap, 0.0, 0.0, 1e-9);

	small.step(0.5f);
	normal.step(0.5f);
	const double ySmall = small.pose(1).position.y;
	const double yNormal = normal.pose(1).position.y;
	// 闭式：小夹把 0.5s 收到 0.01s < 1/60 ⟹ 累积器不足一步，刚体一动不动；
	// 0.1s 夹收到恰好 4 步上限 ⟹ 明显下落。
	expectNear(ySmall, 5.0, 0.0, 1e-9);
	CHECK(yNormal < 5.0 - 1e-3);
	CHECK(ySmall - yNormal > 1e-3);
}

} // namespace RGL
