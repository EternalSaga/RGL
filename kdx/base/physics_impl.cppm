module;
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include "physics_jolt_bridge.h"  // C ABI 边界（Jolt 头只进 physics_jolt_bridge.cpp，理由见该头文件）
/**
 * physics 的实现分区（module physics:impl;）。
 *
 * 【缝 = BMI 暴露面 + 编译选项】接口侧只有 `physics_types` 的纯值类型；本分区只碰
 * `physics_jolt_bridge.h` 的 POD + extern "C"，**一个 Jolt 名字都不出现**。Jolt 的
 * `-mavx2 / -mfma / -pthread / JPH_USE_*` 接口选项因此只作用在 `physics_jolt_bridge.cpp`
 * 一个非模块 TU 上——不污染 kdxbase 的模块 PCM，也不改整层的浮点收缩行为。
 * 先例 = `texture_compress:impl`（basisu 的 C ABI 只活桥接层）。
 *
 * 【固定步长 / 已知边界】→ `physics.cppm` 文件头，此处不重述。
 */
module physics:impl;

import physics; // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;

namespace Knodax {

namespace {

/** C ABI 的枚举映射（接口枚举值与桥接头的 0/1 逐值对应；改一侧 = static_assert 红）。 */
constexpr int shapeCode(PhysicsShapeKind kind) {
	return kind == PhysicsShapeKind::box ? 0 : 1;
}

/** 运动类型 → C ABI 码（0 = static，1 = dynamic；与桥接头逐值对应）。 */
constexpr int motionCode(PhysicsMotion motion) {
	return motion == PhysicsMotion::staticBody ? 0 : 1;
}

/** 位姿 → C ABI（绝对层 double 平移 + float 四元数；无收窄）。 */
KdxPhysicsPose toC(const PhysicsPose& pose) {
	KdxPhysicsPose out{};
	out.position = KdxPhysicsDVec3{pose.position.x, pose.position.y, pose.position.z};
	out.rotation = KdxPhysicsQuat{pose.rotation.x, pose.rotation.y, pose.rotation.z,
		pose.rotation.w};
	return out;
}

/** C ABI 位姿 → PhysicsPose（glm::quat 构造序 = (w,x,y,z)，与桥接头的 (x,y,z,w) 相反）。 */
PhysicsPose fromC(const KdxPhysicsPose& pose) {
	return PhysicsPose{
		glm::dvec3(pose.position.x, pose.position.y, pose.position.z),
		glm::quat(pose.rotation.w, pose.rotation.x, pose.rotation.y, pose.rotation.z)};
}

/** 三轴浮点 → C ABI（形状半轴 / 冲量 / 重力共用）。 */
KdxPhysicsVec3 toC(const glm::vec3& v) {
	return KdxPhysicsVec3{v.x, v.y, v.z};
}

} // namespace

struct PhysicsWorld::Impl {
	explicit Impl(uint32_t maxBodies, PhysicsTuning tuning)
		: world(kdxPhysicsWorldCreate(maxBodies, tuning.fixedStepSeconds)) {}
	~Impl() {
		if (world)
			kdxPhysicsWorldDestroy(world);
	}
	Impl(const Impl&) = delete;
	Impl& operator=(const Impl&) = delete;

	KdxPhysicsWorld* world = nullptr;
};

PhysicsWorld::PhysicsWorld(uint32_t maxBodies, PhysicsTuning tuning)
	: impl(std::make_unique<Impl>(maxBodies, tuning)) {}

PhysicsWorld::~PhysicsWorld() = default;

PhysicsWorld::PhysicsWorld(PhysicsWorld&& other) noexcept = default;

PhysicsWorld& PhysicsWorld::operator=(PhysicsWorld&& other) noexcept = default;

uint32_t PhysicsWorld::addBody(const PhysicsBodyDesc& desc, const PhysicsPose& pose) {
	if (!impl || !impl->world)
		return 0;
	const KdxPhysicsBodyDesc cdesc{
		.shape = shapeCode(desc.shape.kind),
		.motion = motionCode(desc.motion),
		.half_extents = toC(desc.shape.halfExtents),
		.radius = desc.shape.radius,
		.mass = desc.mass,
		.friction = desc.friction,
		.restitution = desc.restitution,
	};
	const KdxPhysicsPose cpose = toC(pose);
	return kdxPhysicsWorldAddBody(impl->world, &cdesc, &cpose);
}

void PhysicsWorld::removeBody(uint32_t handle) {
	if (impl && impl->world)
		kdxPhysicsWorldRemoveBody(impl->world, handle);
}

bool PhysicsWorld::hasBody(uint32_t handle) const {
	return impl && impl->world && kdxPhysicsWorldHasBody(impl->world, handle) != 0;
}

void PhysicsWorld::stepFixed(uint32_t steps) {
	if (impl && impl->world)
		kdxPhysicsWorldStepFixed(impl->world, steps);
}

PhysicsPose PhysicsWorld::pose(uint32_t handle) const {
	if (!impl || !impl->world)
		return {};
	return fromC(kdxPhysicsWorldPose(impl->world, handle));
}

void PhysicsWorld::setPose(uint32_t handle, const PhysicsPose& pose) {
	if (!impl || !impl->world)
		return;
	const KdxPhysicsPose cpose = toC(pose);
	kdxPhysicsWorldSetPose(impl->world, handle, &cpose);
}

void PhysicsWorld::setLinearVelocity(uint32_t handle, const glm::dvec3& velocity) {
	if (!impl || !impl->world)
		return;
	kdxPhysicsWorldSetLinearVelocity(impl->world, handle,
		KdxPhysicsDVec3{velocity.x, velocity.y, velocity.z});
}

void PhysicsWorld::addImpulse(uint32_t handle, const glm::vec3& impulse) {
	if (!impl || !impl->world)
		return;
	kdxPhysicsWorldAddImpulse(impl->world, handle, toC(impulse));
}

void PhysicsWorld::addImpulseAt(uint32_t handle, const glm::vec3& impulse,
	const glm::dvec3& worldPoint) {
	if (!impl || !impl->world)
		return;
	kdxPhysicsWorldAddImpulseAt(impl->world, handle, toC(impulse),
		KdxPhysicsDVec3{worldPoint.x, worldPoint.y, worldPoint.z});
}

void PhysicsWorld::clearVelocities(uint32_t handle) {
	if (impl && impl->world)
		kdxPhysicsWorldClearVelocities(impl->world, handle);
}

void PhysicsWorld::setActive(uint32_t handle, bool active) {
	if (impl && impl->world)
		kdxPhysicsWorldSetActive(impl->world, handle, active ? 1 : 0);
}

void PhysicsWorld::setGravity(const glm::vec3& gravity) {
	if (impl && impl->world)
		kdxPhysicsWorldSetGravity(impl->world, toC(gravity));
}

uint32_t PhysicsWorld::bodyCount() const {
	return impl && impl->world ? kdxPhysicsWorldBodyCount(impl->world) : 0u;
}

} // namespace Knodax
