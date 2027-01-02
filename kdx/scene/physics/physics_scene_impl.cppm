module;
/**
 * physics_scene 的实现分区（module physics_scene:impl;）。
 *
 * 时序 / 边界 / 为什么输入与步进分两段 → `physics_scene.cppm` 文件头，此处不重述。
 * 本分区只放"怎么把 ECS 的事实搬进 Jolt、再把位姿搬回去"的机械部分。
 */
module physics_scene:impl;
import kdxentt;
import kdxglm;

import physics_scene; // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import physics_kernels;  // 三个批量 kernel（阶段 2b 从本分区拆出）
import kdxstd;
import physics;
import physics_types;  // RigidBody（遍历 Transform+RigidBody 的那一步）
import physics_script; // PhysicsScript（脚本 system；有脚本时由它编排本帧动作）
import physics_scene_types;  // PhysicsActions / 球池 / 投球模板（物理自己的场景契约）
import scene_context;
import scene_data; // kSceneMatrixCapacity（球池的对象矩阵槽预算）
import camera;    // Camera / cameraForward（批量 kernel 的入参与投球方向）
import input_types;  // InputActions（physics.* 动作的按下沿）
import kdxlogger;

namespace Knodax {

namespace {

/** 运行时球池大小（F 键轮转；池化把对象矩阵槽的最坏情况钉在启动期）。 */
constexpr uint32_t kPhysicsBallPoolSize = 8;

/**
 * 把物理位姿写回 ECS（动态刚体；静态刚体不写）。
 *
 * 只写 `absolute`：`local` 是资产局部空间（节点局部矩阵），物理刚体接管后它不再参与渲染，
 * 保持注册时的值（`absolute` 是渲染唯一真相源）。
 */
void syncDynamicTransforms(entt::registry& rg, PhysicsWorld& world) {
	rg.view<Transform, RigidBody>().each([&](Transform& tf, const RigidBody& rb) {
		if (rb.body == 0 || rb.motion != PhysicsMotion::dynamicBody)
			return;
		tf.absolute = matrixOfPose(world.pose(rb.body));
	});
}

/**
 * 从场景里第一枚动态球体捕获投球模板（渲染资产 + 碰撞参数）。
 * @return 有模板 = 拷贝；场景没有动态球体 = nullopt（F 键禁用，启动日志点名）
 */
std::optional<PhysicsBallTemplate> findBallTemplate(entt::registry& rg) {
	std::optional<PhysicsBallTemplate> found;
	rg.view<Transform, RigidBody, MeshRef, MaterialRef, CullSphere>().each(
		[&](const Transform&, const RigidBody& rb, const MeshRef& mesh, const MaterialRef& mat,
			const CullSphere& cull) {
			if (found || rb.poolBall || rb.motion != PhysicsMotion::dynamicBody
				|| rb.shape.kind != PhysicsShapeKind::sphere)
				return;
			PhysicsBallTemplate tmpl;
			tmpl.meshAsset = mesh.asset;
			tmpl.materialAsset = mat.material;
			tmpl.cullCenter = cull.center;
			tmpl.cullRadius = cull.radius;
			tmpl.shape = rb.shape;
			tmpl.mass = rb.mass;
			tmpl.friction = rb.friction;
			tmpl.restitution = rb.restitution;
			found = tmpl;
		});
	return found;
}

/**
 * 运行时球池：按模板造 `kPhysicsBallPoolSize` 枚球，藏在 y = -50 起（休眠）。
 *
 * 对象矩阵槽（`NextObjectSlot`）只增不减，池化因此必须在启动期把最坏情况吃掉；
 * 槽位不够时按剩余预算截断并 warn（不静默少建，也不越 `kSceneMatrixCapacity`）。
 * @return 实际建成的池（可能为空 = 模板缺失 / 槽位不够 / 刚体创建失败）
 */
PhysicsBallPool createBallPool(entt::registry& rg, PhysicsWorld& world,
	const PhysicsBallTemplate& tmpl) {
	PhysicsBallPool pool;
	auto& slots = rg.ctx().get<NextObjectSlot>();
	const uint32_t budget = slots.next < kSceneMatrixCapacity
		? kSceneMatrixCapacity - slots.next
		: 0u;
	uint32_t count = std::min(kPhysicsBallPoolSize, budget);
	if (count < kPhysicsBallPoolSize) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("physics: ball pool truncated {} -> {} (object matrix capacity)",
				kPhysicsBallPoolSize, count);
	}

	for (uint32_t i = 0; i < count; ++i) {
		const glm::dmat4 hidden = glm::translate(glm::dmat4(1.0),
			glm::dvec3(0.0, -50.0 - 2.0 * static_cast<double>(i), 0.0));
		entt::entity e = rg.create();
		auto& tf = rg.emplace<Transform>(e);
		tf.local = glm::mat4(hidden);
		tf.absolute = hidden;
		auto& mesh = rg.emplace<MeshRef>(e);
		mesh.asset = tmpl.meshAsset;
		mesh.objectSlot = slots.next++;
		rg.emplace<MaterialRef>(e).material = tmpl.materialAsset;
		rg.emplace<CullSphere>(e, tmpl.cullCenter, tmpl.cullRadius);

		auto& rb = rg.emplace<RigidBody>(e);
		rb.shape = tmpl.shape;
		rb.motion = PhysicsMotion::dynamicBody;
		rb.mass = tmpl.mass;
		rb.friction = tmpl.friction;
		rb.restitution = tmpl.restitution;
		rb.initialAbsolute = hidden;
		rb.poolBall = true;

		const PhysicsBodyDesc desc{rb.shape, rb.motion, rb.mass, rb.friction, rb.restitution};
		rb.body = world.addBody(desc, poseOfMatrix(hidden));
		if (rb.body == 0) {
			--slots.next; // 刚分配的是最后一个槽（上面 `slots.next++`），回收它
			rg.destroy(e);
			if (auto* logger = KDXLogger::getInstance())
				logger->warn("physics: ball pool body creation failed at slot {}", i);
			continue;
		}
		world.setActive(rb.body, false);
		rg.emplace<Relationship>(e);
		pool.entities.push_back(e);
	}
	return pool;
}

} // namespace

uint32_t registerPhysicsBodies(entt::registry& rg, PhysicsWorld& world) {
	if (rg.ctx().find<PhysicsActions>() != nullptr)
		return 0; // 已注册过（幂等；重复调用不建第二套刚体）

	uint32_t created = 0;
	uint32_t dynamicCount = 0;
	uint32_t staticCount = 0;
	rg.view<Transform, RigidBody>().each([&](Transform& tf, RigidBody& rb) {
		if (rb.body != 0)
			return;
		rb.initialAbsolute = tf.absolute;
		const PhysicsBodyDesc desc{rb.shape, rb.motion, rb.mass, rb.friction, rb.restitution};
		rb.body = world.addBody(desc, poseOfMatrix(tf.absolute));
		if (rb.body == 0) {
			if (auto* logger = KDXLogger::getInstance())
				logger->warn("physics: rigid body creation failed (motion={}, shape={})",
					rb.motion == PhysicsMotion::dynamicBody ? "dynamic" : "static",
					rb.shape.kind == PhysicsShapeKind::box ? "box" : "sphere");
			return;
		}
		++created;
		if (rb.motion == PhysicsMotion::dynamicBody)
			++dynamicCount;
		else
			++staticCount;
	});

	uint32_t poolSize = 0;
	if (const auto tmpl = findBallTemplate(rg); tmpl) {
		rg.ctx().emplace<PhysicsBallTemplate>(*tmpl);
		PhysicsBallPool pool = createBallPool(rg, world, *tmpl);
		poolSize = static_cast<uint32_t>(pool.entities.size());
		rg.ctx().emplace<PhysicsBallPool>(std::move(pool));
	} else {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("physics: no dynamic sphere entity; ball pool disabled (F key)");
	}

	if (created > 0)
		rg.ctx().emplace<PhysicsActions>();
	if (auto* logger = KDXLogger::getInstance())
		logger->info("physics: {} rigid bodies ({} dynamic / {} static), ball pool {}",
			created, dynamicCount, staticCount, poolSize);
	return created;
}

void physicsInputSystem(entt::registry& rg) {
	auto* actions = rg.ctx().find<PhysicsActions>();
	if (!actions)
		return;
	const auto* input = rg.ctx().find<InputActions>();
	if (!input)
		return;
	// 按下沿（pressed）而不是电平（held）：按住 F 只投一枚球，否则每帧都投。
	if (input->get("physics.throw").pressed)
		actions->throwBall = true;
	if (input->get("physics.push").pressed)
		actions->pushTower = true;
	if (input->get("physics.reset").pressed)
		actions->reset = true;
}

/**
 * 有脚本时的一帧：脚本编排（吃 action 实参、调 FFI 批量 kernel）→ step → 位姿回写。
 *
 * 脚本在 step **之前**跑（冲量/传送作用于本帧求解）；action 标志作为**类型化实参**传给
 * `on_frame`，脚本消费后由本函数清空（无论脚本成功与否——避免失败帧把按键状态粘到下一帧）。
 * @return true = 本帧由脚本接管；false = 没有脚本（调用方走 C++ 内置 F/G/R 路径）
 */
bool runPhysicsScript(entt::registry& rg, PhysicsWorld& world, const FrameTime& ft) {
	auto* script = rg.ctx().find<PhysicsScript>();
	if (!script)
		return false;
	PhysicsActions local;
	if (const auto* actions = rg.ctx().find<PhysicsActions>())
		local = *actions;
	std::string error;
	if (!script->frame(rg, world, local, error, ft.dtSeconds)) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("physics script: {}", error);
	}
	if (auto* actions = rg.ctx().find<PhysicsActions>())
		*actions = PhysicsActions{};
	world.stepFixed(ft.stepsThisFrame);
	syncDynamicTransforms(rg, world);
	return true;
}

void physicsSystem(entt::registry& rg, const FrameTime& ft) {
	auto* world = rg.ctx().find<PhysicsWorld>();
	if (!world)
		return;
	if (runPhysicsScript(rg, *world, ft))
		return;

	// 无脚本 = C++ 内置 F/G/R 演示路径（旧场景逐位不变）。
	world->stepFixed(ft.stepsThisFrame);
	auto* actions = rg.ctx().find<PhysicsActions>();
	if (actions) {
		const auto* camera = rg.ctx().find<Camera>();
		if (actions->throwBall && camera)
			physicsThrowBall(rg, *world, *camera);
		if (actions->pushTower && camera)
			physicsPushTower(rg, *world, *camera);
		if (actions->reset)
			physicsReset(rg, *world);
		*actions = PhysicsActions{};
	}
	syncDynamicTransforms(rg, *world);
}

} // namespace Knodax
