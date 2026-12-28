#include "physics_jolt_bridge.h"

// Jolt 的**唯一** include 面（理由 → physics_jolt_bridge.h 文件头：接口编译选项会撞
// 模块 PCM 配置，且 -mfma 会改整层浮点收缩）。本 TU 不是模块，不进任何 BMI。
#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace {

/** 物体层：静态 / 动态两档（第一版不做装饰体细分组）。 */
constexpr JPH::ObjectLayer kLayerNonMoving = 0;
constexpr JPH::ObjectLayer kLayerMoving = 1;
constexpr JPH::BroadPhaseLayer kBroadPhaseNonMoving(0);
constexpr JPH::BroadPhaseLayer kBroadPhaseMoving(1);

constexpr uint32_t kMaxBodyPairsPerBody = 4;
constexpr uint32_t kMaxContactConstraintsPerBody = 4;

/**
 * Jolt 进程内一次性初始化（函数内 static = 线程安全；不撤销，理由同旧实现）。
 */
void ensureJoltInitialized() {
	static const bool initialized = [] {
		JPH::RegisterDefaultAllocator();
		JPH::Factory::sInstance = new JPH::Factory();
		JPH::RegisterTypes();
		return true;
	}();
	(void)initialized;
}

JPH::Vec3 toJolt(const KdxPhysicsVec3& v) {
	return JPH::Vec3(v.x, v.y, v.z);
}

JPH::RVec3 toJolt(const KdxPhysicsDVec3& v) {
	return JPH::RVec3(v.x, v.y, v.z);
}

JPH::Quat toJolt(const KdxPhysicsQuat& q) {
	return JPH::Quat(q.x, q.y, q.z, q.w);
}

KdxPhysicsQuat fromJolt(const JPH::Quat& q) {
	return KdxPhysicsQuat{q.GetX(), q.GetY(), q.GetZ(), q.GetW()};
}

KdxPhysicsPose makePose(const JPH::RVec3& position, const JPH::Quat& rotation) {
	KdxPhysicsPose pose{};
	pose.position = KdxPhysicsDVec3{position.GetX(), position.GetY(), position.GetZ()};
	pose.rotation = fromJolt(rotation);
	return pose;
}

/** 一枚刚体槽（下标 + 1 = 对外句柄；`id.IsInvalid()` = 空槽）。 */
struct BodySlot {
	JPH::BodyID id;
	JPH::RefConst<JPH::Shape> shape;
	bool dynamic = false;
};

/**
 * Jolt 初始化的**基类**：C++ 保证基类构造先于任何成员 ⟹ `TempAllocatorImpl` /
 * `JobSystemSingleThreaded` 分配内存之前默认分配器已经装好（否则函数指针为 null，
 * 构造期直接 SIGSEGV——2026-11-16 实测踩到）。
 */
struct JoltBootstrap {
	JoltBootstrap() { ensureJoltInitialized(); }
};

} // namespace

struct KdxPhysicsWorld : private JoltBootstrap {
	explicit KdxPhysicsWorld(uint32_t maxBodies, float fixedStepSeconds)
		: maxBodies(maxBodies), fixedStepSeconds(fixedStepSeconds) {
		// 三张层表必须**先配置、再构造派生表**（派生表构造时读映射与对撞表）。
		broadPhaseLayerInterface.MapObjectToBroadPhaseLayer(kLayerNonMoving, kBroadPhaseNonMoving);
		broadPhaseLayerInterface.MapObjectToBroadPhaseLayer(kLayerMoving, kBroadPhaseMoving);
		objectLayerPairFilter.EnableCollision(kLayerMoving, kLayerMoving);
		objectLayerPairFilter.EnableCollision(kLayerMoving, kLayerNonMoving);
		objectVsBroadPhaseLayerFilter = std::make_unique<JPH::ObjectVsBroadPhaseLayerFilterTable>(
			broadPhaseLayerInterface, 2, objectLayerPairFilter, 2);

		system.Init(static_cast<JPH::uint>(maxBodies), 0,
			static_cast<JPH::uint>(maxBodies * kMaxBodyPairsPerBody),
			static_cast<JPH::uint>(maxBodies * kMaxContactConstraintsPerBody),
			broadPhaseLayerInterface, *objectVsBroadPhaseLayerFilter, objectLayerPairFilter);
	}

	[[nodiscard]] uint32_t countAlive() const {
		uint32_t n = 0;
		for (const auto& slot : slots)
			if (!slot.id.IsInvalid())
				++n;
		return n;
	}

	JPH::PhysicsSystem system;
	JPH::TempAllocatorImpl tempAllocator{32u * 1024u * 1024u};
	JPH::JobSystemSingleThreaded jobSystem{2048u};
	JPH::ObjectLayerPairFilterTable objectLayerPairFilter{2};
	JPH::BroadPhaseLayerInterfaceTable broadPhaseLayerInterface{2, 2};
	std::unique_ptr<JPH::ObjectVsBroadPhaseLayerFilterTable> objectVsBroadPhaseLayerFilter;
	std::vector<BodySlot> slots;
	// T1b-1：累积器 / maxSubSteps / maxDeltaSeconds 已搬进 kdxbase 的 sim_clock。
	// 桥只持有固定步长，只执行「跑几步」，不再拥有任何调度状态。
	uint32_t maxBodies = 4096;
	float fixedStepSeconds;
};

extern "C" KdxPhysicsWorld* kdxPhysicsWorldCreate(uint32_t max_bodies,
	float fixed_step_seconds) {
	// 构造期守卫：非法固定步直接失败，绝不静默回落 60Hz（那会把配置错误变成
	// 「看起来在跑但跑的是另一套时间」）。调用方已有 NULL 检查。
	if (!(fixed_step_seconds > 0.0f))
		return nullptr;
	try {
		return new KdxPhysicsWorld(max_bodies, fixed_step_seconds);
	} catch (...) {
		return nullptr;
	}
}

extern "C" void kdxPhysicsWorldDestroy(KdxPhysicsWorld* world) {
	delete world;
}

extern "C" uint32_t kdxPhysicsWorldAddBody(KdxPhysicsWorld* world,
	const KdxPhysicsBodyDesc* desc, const KdxPhysicsPose* pose) {
	if (world == nullptr || desc == nullptr || pose == nullptr)
		return 0;
	if (world->countAlive() >= world->maxBodies)
		return 0;
	if (desc->shape != 0 && desc->shape != 1)
		return 0;
	if (desc->motion != 0 && desc->motion != 1)
		return 0;
	if (desc->shape == 0
		&& (desc->half_extents.x <= 0.0f || desc->half_extents.y <= 0.0f
			|| desc->half_extents.z <= 0.0f))
		return 0;
	if (desc->shape == 1 && desc->radius <= 0.0f)
		return 0;
	if (desc->motion == 1 && desc->mass <= 0.0f)
		return 0;

	JPH::RefConst<JPH::Shape> shape;
	if (desc->shape == 0) {
		const JPH::BoxShapeSettings settings(toJolt(desc->half_extents));
		const JPH::ShapeSettings::ShapeResult result = settings.Create();
		if (!result.IsValid())
			return 0;
		shape = result.Get();
	} else {
		const JPH::SphereShapeSettings settings(desc->radius);
		const JPH::ShapeSettings::ShapeResult result = settings.Create();
		if (!result.IsValid())
			return 0;
		shape = result.Get();
	}

	const bool dynamic = desc->motion == 1;
	JPH::BodyCreationSettings body(shape, toJolt(pose->position), toJolt(pose->rotation),
		dynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static,
		dynamic ? kLayerMoving : kLayerNonMoving);
	body.mFriction = desc->friction;
	body.mRestitution = desc->restitution;
	if (dynamic) {
		body.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
		body.mMassPropertiesOverride.mMass = desc->mass;
	}

	JPH::BodyInterface& bodies = world->system.GetBodyInterface();
	JPH::Body* created = bodies.CreateBody(body);
	if (created == nullptr)
		return 0;
	const JPH::BodyID id = created->GetID();
	bodies.AddBody(id, JPH::EActivation::Activate);

	for (size_t i = 0; i < world->slots.size(); ++i) {
		if (world->slots[i].id.IsInvalid()) {
			world->slots[i] = BodySlot{id, shape, dynamic};
			return static_cast<uint32_t>(i + 1);
		}
	}
	world->slots.push_back(BodySlot{id, shape, dynamic});
	return static_cast<uint32_t>(world->slots.size());
}

extern "C" void kdxPhysicsWorldRemoveBody(KdxPhysicsWorld* world, uint32_t handle) {
	if (world == nullptr || !kdxPhysicsWorldHasBody(world, handle))
		return;
	BodySlot& slot = world->slots[handle - 1];
	JPH::BodyInterface& bodies = world->system.GetBodyInterface();
	bodies.RemoveBody(slot.id);
	bodies.DestroyBody(slot.id);
	slot = BodySlot{};
}

extern "C" int kdxPhysicsWorldHasBody(const KdxPhysicsWorld* world, uint32_t handle) {
	return world != nullptr && handle > 0u && handle <= world->slots.size()
		&& !world->slots[handle - 1].id.IsInvalid();
}

extern "C" void kdxPhysicsWorldStepFixed(KdxPhysicsWorld* world, uint32_t steps) {
	if (world == nullptr)
		return;
	// 固定步执行：步数由 sim_clock::advanceSim 给出，步长是本世界唯一的物理参数。
	// 每步一次 Update，与旧桥 while 循环体内那一行逐字相同（保实时档落点）。
	for (uint32_t i = 0u; i < steps; ++i)
		world->system.Update(world->fixedStepSeconds, 1, &world->tempAllocator,
			&world->jobSystem);
}

extern "C" KdxPhysicsPose kdxPhysicsWorldPose(const KdxPhysicsWorld* world, uint32_t handle) {
	if (world == nullptr || !kdxPhysicsWorldHasBody(world, handle)) {
		KdxPhysicsPose identity{};
		identity.rotation = KdxPhysicsQuat{0.0f, 0.0f, 0.0f, 1.0f};
		return identity;
	}
	JPH::RVec3 position;
	JPH::Quat rotation;
	world->system.GetBodyInterface().GetPositionAndRotation(
		world->slots[handle - 1].id, position, rotation);
	return makePose(position, rotation);
}

extern "C" void kdxPhysicsWorldSetPose(KdxPhysicsWorld* world, uint32_t handle,
	const KdxPhysicsPose* pose) {
	if (world == nullptr || pose == nullptr || !kdxPhysicsWorldHasBody(world, handle))
		return;
	world->system.GetBodyInterface().SetPositionAndRotation(world->slots[handle - 1].id,
		toJolt(pose->position), toJolt(pose->rotation), JPH::EActivation::Activate);
}

extern "C" void kdxPhysicsWorldSetLinearVelocity(KdxPhysicsWorld* world, uint32_t handle,
	KdxPhysicsDVec3 velocity) {
	if (world == nullptr || !kdxPhysicsWorldHasBody(world, handle))
		return;
	world->system.GetBodyInterface().SetLinearVelocity(world->slots[handle - 1].id,
		JPH::Vec3(static_cast<float>(velocity.x), static_cast<float>(velocity.y),
			static_cast<float>(velocity.z)));
}

extern "C" void kdxPhysicsWorldAddImpulse(KdxPhysicsWorld* world, uint32_t handle,
	KdxPhysicsVec3 impulse) {
	if (world == nullptr || !kdxPhysicsWorldHasBody(world, handle))
		return;
	world->system.GetBodyInterface().AddImpulse(world->slots[handle - 1].id, toJolt(impulse));
}

extern "C" void kdxPhysicsWorldAddImpulseAt(KdxPhysicsWorld* world, uint32_t handle,
	KdxPhysicsVec3 impulse, KdxPhysicsDVec3 point) {
	if (world == nullptr || !kdxPhysicsWorldHasBody(world, handle))
		return;
	world->system.GetBodyInterface().AddImpulse(world->slots[handle - 1].id, toJolt(impulse),
		toJolt(point));
}

extern "C" void kdxPhysicsWorldClearVelocities(KdxPhysicsWorld* world, uint32_t handle) {
	if (world == nullptr || !kdxPhysicsWorldHasBody(world, handle))
		return;
	JPH::BodyInterface& bodies = world->system.GetBodyInterface();
	const JPH::BodyID id = world->slots[handle - 1].id;
	bodies.SetLinearVelocity(id, JPH::Vec3::sZero());
	bodies.SetAngularVelocity(id, JPH::Vec3::sZero());
}

extern "C" void kdxPhysicsWorldSetActive(KdxPhysicsWorld* world, uint32_t handle, int active) {
	if (world == nullptr || !kdxPhysicsWorldHasBody(world, handle))
		return;
	const BodySlot& slot = world->slots[handle - 1];
	if (!slot.dynamic)
		return;
	JPH::BodyInterface& bodies = world->system.GetBodyInterface();
	if (active != 0)
		bodies.ActivateBody(slot.id);
	else
		bodies.DeactivateBody(slot.id);
}

extern "C" void kdxPhysicsWorldSetGravity(KdxPhysicsWorld* world, KdxPhysicsVec3 gravity) {
	if (world == nullptr)
		return;
	world->system.SetGravity(toJolt(gravity));
}

extern "C" uint32_t kdxPhysicsWorldBodyCount(const KdxPhysicsWorld* world) {
	return world != nullptr ? world->countAlive() : 0u;
}
