module;
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
/**
 * physics_types —— 刚体物理的**纯值层**（rlbase，零设备、零 Jolt、零 entt）。
 *
 * ## 这条缝是什么
 *
 * `physics` 模块的公开面只有「刚体描述 + 位姿」这几个值类型，Jolt 的 `BodyID` /
 * `BodyInterface` / `PhysicsSystem` 一律不出实现分区（AGENTS 分层判据：这段逻辑需不需要
 * VkDevice → 不需要，所以住 rlbase；Jolt 的头只在 `physics:impl` 的 GMF 里）。
 *
 * 本文件负责**两侧共用的单位与坐标口径**：
 * - `PhysicsPose::position` 是**绝对层 double**（与 `Transform::absolute` / `Camera::position`
 *   同层），不是 float 的渲染坐标；
 * - `poseOfMatrix` / `matrixOfPose` 是 `Transform::absolute` ↔ 物理位姿的**唯一换算点**。
 *   渲染侧只读 `Transform::absolute`，物理侧只吐 `PhysicsPose`，中间不许第二处做
 *   「double 平移 + float 旋转」的拼装（同一条理由见 AGENTS 哲学第 1 条）。
 *
 * ## 为什么枚举不是布尔
 *
 * `staticBody` / `dynamicBody` 与 `box` / `sphere` 都是**闭集合**，新形态要编译器点名
 * （`-Wcovered-switch-default` 的既有纪律）；用两个布尔会造出表达不了的组合。
 */
export module physics_types;

import rlstd;

namespace RGL {

/** 刚体的运动类型（Jolt 的 `EMotionType` 在实现分区映射；这里不暴露第三方枚举）。 */
export enum class PhysicsMotion : uint8_t {
	staticBody = 0,  ///< 静态：不受重力/冲量影响，碰撞响应里当无限质量
	dynamicBody = 1, ///< 动态：受重力、冲量与接触约束
};

/** 碰撞形状的闭集合（第一版只做盒 / 球；凸包 / 网格另开一刀）。 */
export enum class PhysicsShapeKind : uint8_t {
	box = 0,    ///< 轴对齐盒（半轴由 `PhysicsShape::halfExtents` 给）
	sphere = 1, ///< 球（半径由 `PhysicsShape::radius` 给）
};

/**
 * 一枚碰撞形状（局部空间，原点 = 刚体原点）。
 *
 * `halfExtents` 与 `radius` 两个字段都留在结构里而不是做成 union：盒/球是互斥的，
 * 用 union 会让「读错分支」变成未定义行为；两个字段的浪费是 8 字节，换来的是
 * 读哪个分支由 `kind` 决定（编译器能查穷尽性）。
 */
export struct PhysicsShape {
	PhysicsShapeKind kind = PhysicsShapeKind::box; ///< 形状类别
	glm::vec3 halfExtents{0.5f};                   ///< box：三个半轴（> 0）
	float radius = 0.5f;                            ///< sphere：半径（> 0）
};

/**
 * 刚体位姿（**绝对层**：double 平移 + float 四元数旋转）。
 *
 * 为什么平移是 double：与 `Transform::absolute` 同层，世界坐标可以到 1e6 量级；
 * 物理求解器内部本来就是 double（Jolt 的 `RVec3` = `DVec3`），这里多收窄一次
 * 只会把「大世界坐标」这条已有契约拆掉。旋转是方向量，float 够用（同 `Transform::local`）。
 */
export struct PhysicsPose {
	glm::dvec3 position{0.0, 0.0, 0.0};              ///< 绝对层世界位置
	glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};      ///< 单位四元数（x, y, z, w）
};

/**
 * 刚体创建描述（纯数据，`PhysicsWorld::addBody` 的唯一入参）。
 *
 * 质量只在 `dynamicBody` 上有意义；`staticBody` 的质量由求解器当无限质量处理。
 * `friction` / `restitution` 取 [0,1]（Jolt 允许更大，但本项目第一版只暴露常规范围，
 * 配置层会把越界值拒掉）。
 */
export struct PhysicsBodyDesc {
	PhysicsShape shape;                                ///< 碰撞形状
	PhysicsMotion motion = PhysicsMotion::dynamicBody; ///< 运动类型
	float mass = 1.0f;                                 ///< 动态刚体质量（kg；> 0）
	float friction = 0.5f;                             ///< 摩擦系数 [0,1]
	float restitution = 0.0f;                          ///< 弹性系数 [0,1]
};

/**
 * 世界矩阵 → 物理位姿（`Transform::absolute` 的唯一入口）。
 *
 * 旋转取矩阵前三列的归一化基（`glm::quat_cast` 假定纯旋转；物理刚体不接受缩放，
 * 调用方传进来的 `absolute` 若带缩放，缩放会被静默丢掉——这正是第一版只允许
 * 均匀缩放的物理实体的原因，非均匀缩放是另一刀）。
 * @param m 绝对层世界矩阵（`Transform::absolute` 同口径）
 * @return 位置（double 平移列）+ 单位四元数
 */
export inline PhysicsPose poseOfMatrix(const glm::dmat4& m) {
	PhysicsPose pose;
	pose.position = glm::dvec3(m[3]);
	const glm::mat4 f = glm::mat4(m);
	pose.rotation = glm::quat_cast(glm::mat3(f));
	return pose;
}

/**
 * 物理位姿 → 世界矩阵（物理写回 `Transform::absolute` 的唯一入口）。
 *
 * 平移在 double 域直接写第 4 列（不经 float 影子），旋转由 float 四元数转 mat4 后提升；
 * 顺序 = 先旋转再平移，与 `Transform::absolute` 的列主序约定一致。
 * @param pose 物理位姿（绝对层）
 * @return 绝对层世界矩阵（无缩放）
 */
export inline glm::dmat4 matrixOfPose(const PhysicsPose& pose) {
	const glm::mat4 rot = glm::mat4_cast(pose.rotation);
	glm::dmat4 m = glm::dmat4(rot);
	m[3] = glm::dvec4(pose.position, 1.0);
	return m;
}

} // namespace RGL
