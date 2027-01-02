module;
/**
 * physics_kernels —— 刚体物理的**批量 kernel**（F 投球 / G 推塔 / R 重置，kdxscene，零设备）。
 *
 * ## 为什么是缝（阶段 2b 拆环）
 * 三个 kernel 原先定义在 `physics_scene_impl.cppm`、声明在 `physics_scene.cppm`，
 * 而 `physics_script_impl.cppm` 为了调用它们 import `physics_scene` ⟹ `physics_scene` 与
 * `physics_script` 互相 import 成同层环。把 kernel 的实现与声明下沉为独立叶子模块后，
 * 两边（`physics_scene` 的 C++ 输入路径与 `physics_script` 的 Lua FFI）都只 import 本模块。
 *
 * ## 对外面
 * `physicsThrowBall` / `physicsPushTower` / `physicsReset` 供 C++ 输入路径与 Lua 脚本 FFI
 * 共用同一批 kernel（Lua 只决定"什么时候投"，逐刚体查找/传送/冲量仍在 C++）。
 * `physics_scene.cppm` 以 `export import physics_kernels;` 保持既有消费者零改动。
 * 本模块不认识脚本宿主（physics_script）也不认识物理世界生命周期的注册/步进编排。
 */
export module physics_kernels;
import kdxentt;
import kdxglm;
import kdxstd;
import physics;              // PhysicsWorld（刚体世界操作入口）
import physics_types;       // RigidBody / PhysicsPose / PhysicsMotion / PhysicsShapeKind / poseOfMatrix / matrixOfPose
import physics_scene_types; // PhysicsBallPool（球池运行时契约）
import scene_context;       // Transform（写回 ECS）
import camera;              // Camera / cameraForward（批量 kernel 的入参与投球方向）

namespace Knodax {

namespace {

/** 投球初速度（m/s；演示值，不是物理常量）。 */
constexpr float kThrowSpeed = 12.0f;

/** 推塔冲量系数（N·s / kg；演示值，按"箱塔 2~3 层能倒"标定）。 */
constexpr float kPushImpulsePerKg = 2.0f;

/**
 * F 键：从相机位置沿视线投出一枚池球。
 *
 * 池球轮流复用（`next` 取模），不新建 entity / 刚体；没有池（场景没有动态球体模板）
 * 时 no-op（启动日志已点名原因，不在这里重复刷屏）。
 */
void throwBall(entt::registry& rg, PhysicsWorld& world, const Camera& camera) {
	auto* pool = rg.ctx().find<PhysicsBallPool>();
	if (!pool || pool->entities.empty())
		return;
	const size_t index = static_cast<size_t>(pool->next) % pool->entities.size();
	++pool->next;
	auto& rb = rg.get<RigidBody>(pool->entities[index]);
	if (rb.body == 0)
		return;

	const glm::vec3 forward = cameraForward(camera);
	const glm::dvec3 spawn = camera.position + glm::dvec3(forward) * 1.5;
	world.setPose(rb.body, PhysicsPose{spawn, glm::quat{1.0f, 0.0f, 0.0f, 0.0f}});
	world.setLinearVelocity(rb.body, glm::dvec3(forward) * static_cast<double>(kThrowSpeed));
	world.setActive(rb.body, true);
}

/**
 * G 键：对全部可见动态刚体沿视线水平方向施加冲量（作用点抬到质心上方，产生翻倒扭矩）。
 *
 * 冲量随质量与高度放大：轻箱子被推飞、重箱子推得动但不会瞬移；塔越高顶部越容易倒。
 * 池球（y = -50 待命）按"高度 < 0.05"跳过，不把隐藏球也推走。
 */
void pushDynamicBodies(entt::registry& rg, PhysicsWorld& world, const Camera& camera) {
	glm::vec3 direction = cameraForward(camera);
	direction.y = 0.0f;
	const float length = glm::length(direction);
	if (length < 1e-4f)
		return;
	direction /= length;

	rg.view<Transform, RigidBody>().each([&](const Transform&, const RigidBody& rb) {
		if (rb.body == 0 || rb.motion != PhysicsMotion::dynamicBody || rb.poolBall)
			return;
		const PhysicsPose pose = world.pose(rb.body);
		if (pose.position.y < 0.05)
			return;
		const float heightFactor = 0.5f + static_cast<float>(pose.position.y);
		const float impulseMagnitude = rb.mass * kPushImpulsePerKg * heightFactor;
		const float lever = (rb.shape.kind == PhysicsShapeKind::box
				? rb.shape.halfExtents.y
				: rb.shape.radius)
			* 0.8f;
		world.setActive(rb.body, true);
		world.addImpulseAt(rb.body, direction * impulseMagnitude,
			pose.position + glm::dvec3(0.0, static_cast<double>(lever), 0.0));
	});
}

/**
 * R 键：全部动态刚体回到 `initialAbsolute`，清零速度，池球回到隐藏位姿并休眠。
 *
 * 池球 `initialAbsolute` = 隐藏位姿（y = -50 起），所以"重置"同时把飞出去的球收回来；
 * 场景刚体回注册时位姿。静态刚体不动（地面/墙本来就是不动的）。
 */
void resetBodies(entt::registry& rg, PhysicsWorld& world) {
	rg.view<Transform, RigidBody>().each([&](Transform& tf, RigidBody& rb) {
		if (rb.body == 0 || rb.motion != PhysicsMotion::dynamicBody)
			return;
		world.setPose(rb.body, poseOfMatrix(rb.initialAbsolute));
		world.clearVelocities(rb.body);
		world.setActive(rb.body, !rb.poolBall);
		tf.absolute = rb.initialAbsolute;
	});
	if (auto* pool = rg.ctx().find<PhysicsBallPool>())
		pool->next = 0;
}

}  // namespace

/**
 * F 键的批量 kernel（从相机位置沿视线投出一枚球池里的球）。
 *
 * 暴露成独立函数是为了**脚本 FFI 复用同一批 kernel**：Lua 只决定"什么时候投"，
 * 逐刚体的查找/传送/速度设置仍在 C++（逐实体跨界是脚本层的禁区，见 lua_cpp FFI 手册 §1）。
 */
export void physicsThrowBall(entt::registry& rg, PhysicsWorld& world, const Camera& camera) {
	throwBall(rg, world, camera);
}

/**
 * G 键的批量 kernel（对全部动态刚体沿相机水平前向施加抬高冲量）。
 * 同一份 kernel 供 C++ 输入与 Lua `on_frame` 调用；不要在脚本里重写逐刚体循环。
 */
export void physicsPushTower(entt::registry& rg, PhysicsWorld& world, const Camera& camera) {
	pushDynamicBodies(rg, world, camera);
}

/**
 * R 键的批量 kernel（全部动态刚体回注册位姿、球池休眠）。
 * 脚本 spawn 出来的刚体同样有 `RigidBody.initialAbsolute`，所以也被这条覆盖。
 */
export void physicsReset(entt::registry& rg, PhysicsWorld& world) {
	resetBodies(rg, world);
}

}  // namespace Knodax
