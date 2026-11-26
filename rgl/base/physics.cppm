module;
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
/**
 * physics —— 刚体物理世界的**唯一入口**（rlbase，纯 CPU）。
 *
 * ## 分层与依赖
 *
 * 判据照 AGENTS 的一条：这段逻辑需不需要 VkDevice → 不需要，所以住 rlbase，
 * `just test` 里毫秒级可测。Jolt 的头**只**出现在实现分区 `physics:impl` 的 GMF，
 * 对外只暴露 `physics_types` 的值类型；这样 import `physics` 的 TU（含全部测试）
 * 不会被 Jolt 的 BMI 污染。
 *
 * ## 固定步长（T1a 起由数据档给定）
 *
 * `step(dt)` 内部把墙钟 dt 累积成构造时传入的 `PhysicsTuning::fixedStepSeconds`
 * 的整数倍再交给 Jolt，每帧最多追 `maxSubSteps` 步（防止卡顿后一次性补几十步
 * 把整帧吃掉）；入参墙钟 dt 先按 `maxDeltaSeconds` 限幅。剩余时间留在累加器里，
 * 下一帧继续——这是「物理步长与渲染帧率解耦」的最小实现，也是单元测试能复现
 * 「同初始状态 + 同步数 = 同结果」的前提。三个值都来自 `configs/sim.lua`，本模块
 * 不保留同名常量、不提供默认值；C ABI 桥接层也吃同一组值（旧版在边界两侧各抄
 * 一份，已删）。
 *
 * ## 已知边界（第一版）
 *
 * - 不做位姿插值：`pose()` 返回最后一次固定步之后的位姿。出厂 60Hz 固定步 +
 *   60Hz 渲染下肉眼看不出；高刷屏上会看到 1 帧级台阶，插值是下一刀。
 * - 不支持运行时删除后句柄复用：`removeBody` 会把槽标记为空，`addBody` 会优先复用
 *   空槽，所以句柄在「删除后又被复用」时可以指向新刚体——调用方删除后必须丢弃句柄。
 */
export module physics;

import rlstd;
export import physics_types;

namespace RGL {

/**
 * 刚体物理世界（Jolt 的宿主，pimpl；一个进程内可以建多个，互不影响）。
 *
 * 构造会初始化 Jolt 的全局工厂/类型注册（进程内一次，线程安全）；析构只销毁本世界
 * 的刚体，不撤销全局注册（同进程内后续世界可以继续建）。
 */
export class PhysicsWorld {
  public:
	/**
	 * @param maxBodies 本世界最多容纳的刚体数（决定 Jolt 的 broadphase / 岛容量；
	 *        超额时 `addBody` 返回 0）
	 * @param tuning 固定步、追步上限与单帧安全夹，**必填**（唯一来源 = sim.lua；不给默认值）
	 */
	explicit PhysicsWorld(uint32_t maxBodies, PhysicsTuning tuning);
	/** 销毁本世界的全部刚体与 Jolt 子系统（全局类型注册保留）。 */
	~PhysicsWorld();
	/** 移动构造（registry context 的 emplace 需要；移动后源对象为空世界）。 */
	PhysicsWorld(PhysicsWorld&& other) noexcept;
	/** 移动赋值（同上）。 */
	PhysicsWorld& operator=(PhysicsWorld&& other) noexcept;
	/** 禁拷贝：持有 Jolt 世界的独占所有权。 */
	PhysicsWorld(const PhysicsWorld&) = delete;
	/** 禁拷贝赋值（同上）。 */
	PhysicsWorld& operator=(const PhysicsWorld&) = delete;

	/**
	 * 创建并加入一枚刚体。
	 * @param desc 形状 / 运动类型 / 质量 / 摩擦 / 弹性
	 * @param pose 初始位姿（绝对层）
	 * @return 句柄（> 0）；形状创建失败或容量耗尽 = 0（调用方据此报错，不静默丢物体）
	 */
	[[nodiscard]] uint32_t addBody(const PhysicsBodyDesc& desc, const PhysicsPose& pose);

	/**
	 * 移除并销毁一枚刚体（句柄随即失效；空槽会被后续 `addBody` 复用）。
	 * @param handle `addBody` 的返回值；0 / 已失效 = no-op
	 */
	void removeBody(uint32_t handle);

	/**
	 * 句柄是否指向一个仍然活着的刚体。
	 * @param handle `addBody` 的返回值
	 * @return true = 可以安全调用 pose/setPose/...；false = 0 / 已删除 / 已复用前
	 */
	[[nodiscard]] bool hasBody(uint32_t handle) const;

	/**
	 * 推进世界（固定步长累积；见文件头）。
	 * @param dtSeconds 墙钟帧间隔（秒；<= 0 = no-op；桥接层安全夹也来自
	 *        tuning.maxDeltaSeconds，即 sim.lua 的 frame_delta_clamp_seconds）
	 */
	void step(float dtSeconds);

	/**
	 * 读当前位姿（最后一次固定步之后；绝对层）。
	 * @param handle 刚体句柄
	 * @return 位姿；句柄无效 = 单位位姿（调用方应先用 `hasBody` 判）
	 */
	[[nodiscard]] PhysicsPose pose(uint32_t handle) const;

	/**
	 * 直接设置位姿（传送；会激活刚体）。
	 * @param handle 刚体句柄
	 * @param pose 目标位姿（绝对层）
	 */
	void setPose(uint32_t handle, const PhysicsPose& pose);

	/**
	 * 设置线速度（世界空间，m/s）。
	 * @param handle 刚体句柄
	 * @param velocity 线速度
	 */
	void setLinearVelocity(uint32_t handle, const glm::dvec3& velocity);

	/**
	 * 在质心施加冲量（N·s；不产生扭矩）。
	 * @param handle 刚体句柄
	 * @param impulse 世界空间冲量
	 */
	void addImpulse(uint32_t handle, const glm::vec3& impulse);

	/**
	 * 在世界空间某点施加冲量（N·s；偏离质心 = 同时产生角冲量）。
	 * @param handle 刚体句柄
	 * @param impulse 世界空间冲量
	 * @param worldPoint 世界空间作用点（绝对层）
	 */
	void addImpulseAt(uint32_t handle, const glm::vec3& impulse, const glm::dvec3& worldPoint);

	/**
	 * 清零线速度与角速度（重置/回收球时用；不动位姿）。
	 * @param handle 刚体句柄
	 */
	void clearVelocities(uint32_t handle);

	/**
	 * 激活 / 休眠刚体（休眠 = Jolt 跳过它的积分与碰撞响应；静态刚体无意义）。
	 * @param handle 刚体句柄
	 * @param active true = 唤醒并参与模拟；false = 休眠
	 */
	void setActive(uint32_t handle, bool active);

	/**
	 * 设置世界重力（默认 (0, -9.81, 0)；测试用它做闭式自由落体）。
	 * @param gravity 世界空间加速度（m/s²）
	 */
	void setGravity(const glm::vec3& gravity);

	/** @return 本世界当前活着的刚体数（含静态；被 remove 的不计）。 */
	[[nodiscard]] uint32_t bodyCount() const;

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

} // namespace RGL
