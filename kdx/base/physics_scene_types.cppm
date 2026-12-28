module;
#include <entt/entt.hpp>   // 球池存 entt::entity；模板/ctx 本身不碰 registry 调用
#include <glm/glm.hpp>     // glm::vec3（剔除球心）
/**
 * physics_scene_types —— 刚体物理的**场景契约层**（kdxbase：有 entt、零 Jolt、零设备）。
 *
 * ## 这条缝是什么（与 physics_types 的分工）
 *
 * 判据只有一条：**这枚契约需不需要 entt 类型才能表达**。
 * - `physics_types` = 纯值层（形状 / 位姿 / 描述 + 刚体组件 `RigidBody`），一个 entt 名字都没有；
 * - 本模块 = 物理在 **ECS 场景**里才成立的那几枚：一帧交互请求 `PhysicsActions`、
 *   投球模板 `PhysicsBallTemplate`、脚本网格模板 `PhysicsMeshTemplate(s)`、运行时球池
 *   `PhysicsBallPool`（球池成员是 `entt::entity`，所以它不可能住纯值层）。
 *
 * 两边都住 kdxbase：需要的是 registry 的**类型**，不是一个 VkDevice（AGENTS 的唯一分层判据）。
 *
 * ## 为什么它是**新模块**，而不是留在 `scene_context`
 *
 * 原先这五枚与 `Transform` / `MeshRef` 同住 `scene_context`（docs/物理模块化_plan.md §1.1 第一行）
 * ⟹ 「渲染侧 import 场景契约就看见物理」这条边结构性存在，第 3 段想让 `KDX_PHYSICS=OFF` 编出
 * 不带物理的渲染器时它无处可切。搬家后：渲染契约 import 面里没有物理，物理场景层反过来 import
 * 渲染契约（`physics_scene` / `physics_script` 要读 `Transform` / `MeshRef`），方向只有一条。
 *
 * ## 谁消费
 *
 * 生产点几乎都在 `main:scene`（注册实体时捕获模板）与 `physics_scene`（建球池、写/清
 * `PhysicsActions`）；脚本层 `physics_script` 只吃 `PhysicsActions` 与 `PhysicsMeshTemplates`。
 * 注释里指向 `physics_scene` / `physics_script` / `main:scene` 的归主关系与搬家前一致。
 */
export module physics_scene_types;

import kdxstd;
import physics_types;  // PhysicsShape（球池 / 投球模板的形状字段）

namespace Knodax {

/**
 * 物理交互请求（registry context，`physicsInputSystem` 写、`physicsSystem` 消费并清零）。
 *
 * 为什么用"一帧请求"而不是直接调物理：输入翻译排在 camera **之前**（投球方向要用本帧
 * 相机姿态），步进排在 camera **之后** ⟹ 两段分开，请求跨一帧的那个 context 就是这枚
 * 结构。三个布尔都是"按一下触发一次"（由 physics.* 动作的按下沿置位），不做按住连发。
 */
export struct PhysicsActions {
	bool throwBall = false;  ///< F：从相机位置沿视线投一枚球
	bool pushTower = false;  ///< G：对动态刚体沿视线水平方向施加冲量（顶部更强）
	bool reset = false;      ///< R：全部动态刚体回 `initialAbsolute`，球池休眠
};

/**
 * 投球模板（registry context，`registerPhysicsBodies` 装配）：场景里第一枚动态球体
 * 的渲染资产 + 碰撞参数。运行时球池的每个球都复用它（同 asset / 同材质 / 同形状）。
 *
 * 没有模板 = 场景里没有动态 `proc_sphere` 实体 ⟹ F 键不投球（不静默造一个没有资产的球）。
 */
export struct PhysicsBallTemplate {
	uint32_t meshAsset = 0;        ///< `MeshRef.asset`（模板球的网格资产）
	uint32_t materialAsset = 0;    ///< `MaterialRef.material`（模板球的材质）
	glm::vec3 cullCenter{0.0f};    ///< 模板球的 node-local 剔除球心
	float cullRadius = 0.5f;       ///< 模板球的 node-local 剔除球半径
	PhysicsShape shape;            ///< 球形状（scale 已折入）
	float mass = 1.0f;             ///< 单球质量
	float friction = 0.5f;         ///< 摩擦
	float restitution = 0.0f;      ///< 弹性
};

/**
 * 一个"可被脚本 spawn"的网格模板（registry context，`main:scene` 注册 proc_box /
 * proc_sphere 时捕获）：渲染资产 + 材质 + node-local 剔除球。
 *
 * 为什么需要它：脚本系统（`physics_script`）用 FFI 创建 ECS 实体，而实体必须引用
 * **已经上传的**网格/材质资产；资产身份只在 `MeshRef` / `MaterialRef` 里。模板把
 * "用哪份资产"从资产管线带到脚本层，脚本只写位置/尺寸，不碰资产 id。
 */
export struct PhysicsMeshTemplate {
	uint32_t meshAsset = 0;     ///< 单位网格资产（proc_box/proc_sphere 的网格）
	uint32_t materialAsset = 0; ///< 材质资产
	glm::vec3 cullCenter{0.0f}; ///< node-local 剔除球心（单位网格）
	float cullRadius = 0.5f;    ///< node-local 剔除球半径（单位网格）
	bool valid = false;         ///< false = 场景没有这类预设实体，脚本 spawn 会失败
};

/** 脚本可用的两类网格模板（`main:scene` 在注册 proc_box / proc_sphere 时填）。 */
export struct PhysicsMeshTemplates {
	PhysicsMeshTemplate box;    ///< proc_box（单位盒）
	PhysicsMeshTemplate sphere; ///< proc_sphere（单位球）
};

/**
 * 运行时球池（registry context；`registerPhysicsBodies` 建，`physicsSystem` 消费）。
 *
 * 池球在场景外（y = -50 起）休眠待命；F 键轮流唤醒一枚、传送到相机前并给初速度。
 * 为什么不每次投球新建 entity/刚体：`NextObjectSlot` 只增不减，运行时无限新建会把
 * 对象矩阵表（4096）慢慢吃穿；池化把最坏情况钉在启动期。
 */
export struct PhysicsBallPool {
	std::vector<entt::entity> entities;  ///< 池球实体（每枚都带 RigidBody{poolBall=true}）
	uint32_t next = 0;                    ///< 轮转下标（F 键从 0 开始循环）
};

}  // namespace Knodax
