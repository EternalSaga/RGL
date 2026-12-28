#pragma once
// 刚体物理的 C ABI 边界头（kdxbase 的 physics 模块 → Jolt 桥接静态库）。
//
// ## 为什么需要它（与 basisu_bridge.h 同族，但理由不同）
//
// basisu 的理由是「C++17 头不能进 C++23 模块的 BMI」。Jolt 这里还多一条**更硬的**：
// 它的 CMake target 往消费者接口上挂 `-mavx2 / -mfma / -pthread / JPH_USE_*`——如果
// 直接 `target_link_libraries(kdxbase PRIVATE Jolt::Jolt)`，这些选项会作用到 kdxbase
// 的**全部**模块 TU，而 kdxstd 的 PCM 没有同一组选项，clang 当场报
// `module-file-config-mismatch`（POSIX thread support 那条）；就算把选项全局补齐，
// `-mfma` 也会改变整层的浮点收缩行为（本仓大量逐位锚点不允许）。
//
// ⟹ Jolt 的头与编译选项只活在 `physics_jolt_bridge.cpp` 这一个**非模块** TU 里，
// 对外只暴露本头（POD + extern "C"）。physics:impl 只 include 本头，一个 Jolt 名字
// 都不出现。加这个头到 `tools/checks/config.py` 的 C_ABI_BRIDGE_HEADERS 是配套动作。
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 不透明世界句柄（定义在 bridge .cpp；调用方只持指针）。 */
typedef struct KdxPhysicsWorld KdxPhysicsWorld;

/** 三轴浮点（形状半轴 / 冲量 / 重力）。 */
typedef struct KdxPhysicsVec3 {
	float x;
	float y;
	float z;
} KdxPhysicsVec3;

/** 三轴双精度（绝对层位置 / 速度 / 作用点）。 */
typedef struct KdxPhysicsDVec3 {
	double x;
	double y;
	double z;
} KdxPhysicsDVec3;

/** 四元数（x, y, z, w；与 glm::quat 同序）。 */
typedef struct KdxPhysicsQuat {
	float x;
	float y;
	float z;
	float w;
} KdxPhysicsQuat;

/** 刚体位姿（绝对层：double 平移 + float 旋转）。 */
typedef struct KdxPhysicsPose {
	KdxPhysicsDVec3 position;
	KdxPhysicsQuat rotation;
} KdxPhysicsPose;

/** 刚体创建描述（枚举与 physics_types 的 PhysicsShapeKind / PhysicsMotion 逐值对应）。 */
typedef struct KdxPhysicsBodyDesc {
	int shape;   /**< 0 = box, 1 = sphere */
	int motion;  /**< 0 = static, 1 = dynamic */
	KdxPhysicsVec3 half_extents; /**< box：三个半轴（> 0） */
	float radius;                /**< sphere：半径（> 0） */
	float mass;                  /**< 动态质量（kg；> 0） */
	float friction;              /**< 摩擦 [0,1] */
	float restitution;           /**< 弹性 [0,1] */
} KdxPhysicsBodyDesc;

/**
 * 建世界（Jolt 全局类型注册进程内一次）。
 * @param max_bodies 容量
 * @param fixed_step_seconds 固定步秒数（> 0；由 sim.lua 的 fixed_hz 派生，C ABI 侧不抄常量）
 * @return 世界句柄；参数非法或构造失败 = NULL（调用方已有 NULL 检查）
 */
KdxPhysicsWorld* kdxPhysicsWorldCreate(uint32_t max_bodies, float fixed_step_seconds);
/** 销毁世界（先销毁全部刚体；Jolt 全局注册保留）。 */
void kdxPhysicsWorldDestroy(KdxPhysicsWorld* world);

/** 加刚体；返回句柄（> 0），失败 = 0。 */
uint32_t kdxPhysicsWorldAddBody(KdxPhysicsWorld* world, const KdxPhysicsBodyDesc* desc,
	const KdxPhysicsPose* pose);
/** 删除刚体（句柄随即失效；空槽会被后续 add 复用）。 */
void kdxPhysicsWorldRemoveBody(KdxPhysicsWorld* world, uint32_t handle);
/** 句柄是否仍活着。 */
int kdxPhysicsWorldHasBody(const KdxPhysicsWorld* world, uint32_t handle);

/** 执行 n 次固定步（步长来自建世界参数；「跑几步」由 sim_clock 决定，桥不持有累积器）。 */
void kdxPhysicsWorldStepFixed(KdxPhysicsWorld* world, uint32_t steps);
/** 读位姿；无效句柄 = 单位位姿。 */
KdxPhysicsPose kdxPhysicsWorldPose(const KdxPhysicsWorld* world, uint32_t handle);
/** 传送并激活。 */
void kdxPhysicsWorldSetPose(KdxPhysicsWorld* world, uint32_t handle, const KdxPhysicsPose* pose);
/** 设线速度（世界空间）。 */
void kdxPhysicsWorldSetLinearVelocity(KdxPhysicsWorld* world, uint32_t handle,
	KdxPhysicsDVec3 velocity);
/** 质心冲量。 */
void kdxPhysicsWorldAddImpulse(KdxPhysicsWorld* world, uint32_t handle, KdxPhysicsVec3 impulse);
/** 世界点冲量（偏离质心 = 产生扭矩）。 */
void kdxPhysicsWorldAddImpulseAt(KdxPhysicsWorld* world, uint32_t handle, KdxPhysicsVec3 impulse,
	KdxPhysicsDVec3 point);
/** 清零线速度与角速度。 */
void kdxPhysicsWorldClearVelocities(KdxPhysicsWorld* world, uint32_t handle);
/** 激活 / 休眠动态刚体（静态刚体 no-op）。 */
void kdxPhysicsWorldSetActive(KdxPhysicsWorld* world, uint32_t handle, int active);
/** 设世界重力（默认 (0,-9.81,0)）。 */
void kdxPhysicsWorldSetGravity(KdxPhysicsWorld* world, KdxPhysicsVec3 gravity);
/** 当前活着的刚体数。 */
uint32_t kdxPhysicsWorldBodyCount(const KdxPhysicsWorld* world);

#ifdef __cplusplus
}
#endif
