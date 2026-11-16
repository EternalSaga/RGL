module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
/**
 * physics_script —— 刚体物理的**脚本 system**（rlscene；lua_cpp FFI 的第一个真实消费者）。
 *
 * ## 它做什么
 *
 * - **装载**一份 Lua 脚本（`scene.lua` 的 `physics.script`），`on_start()` 启动期跑一次；
 * - **每帧**跑 `on_frame()`（固定步长；C++ 把 `action_throw/push/reset`、`frame`、`dt`
 *   写进脚本全局，脚本按自己的逻辑调用 FFI）；
 * - **FFI 面**只暴露批量 kernel + 实体 spawn：`spawn_box` / `spawn_sphere` /
 *   `apply_impulse` / `teleport` / `set_velocity` / `camera_position` /
 *   `physics_throw` / `physics_push` / `physics_reset` 等。逐实体循环仍在 C++
 *   （lua_cpp FFI 手册 §1：逐实体跨界比 C++ 批量慢两个数量级）。
 *
 * ## 为什么不是"把物理算法写进 Lua"
 *
 * 脚本层是**编排**：什么时候推塔、什么时候投球、塔摆几层、出错怎么记日志。物理求解、
 * ECS 实体创建、对象矩阵槽分配、刚体句柄生命周期仍在 C++（`physics_scene` 的批量
 * kernel）。这与 `rgl-lua-pilot` 的阶梯 4 一致：真实消费者 + 批量入口，不做逐实体热循环。
 *
 * ## 已知边界（lua_cpp 当前形态）
 *
 * - `embed::State` 只有 `run` / `run_values` 值通道，**没有 C++→Lua 回调句柄**；
 *   每帧走一次 `run("on_frame()")`（重解析一个小 chunk）。这是 ADR-0015 §11c 的
 *   "引擎发事件名 + Lua 自己派发"形态，不是遗漏；
 * - 表永不跨界：脚本里的数组/表只活在 Lua 侧，C++ 只收标量/聚合/借用；
 * - 每帧脚本只应做 O(动作数) 次 FFI 调用；逐实体循环会掉进解释器 10× 慢的坑。
 */
export module physics_script;

import rlstd;
import physics;
import scene_context;

namespace RGL {

/**
 * 刚体物理脚本（拥有一个 lua_cpp `embed::State`；pimpl 把 Lua 类型挡在接口外）。
 *
 * 生命周期：构造 → `load`（跑 `on_start`）→ 每帧 `frame` → 析构。一个场景一个实例；
 * 脚本内部状态（帧号、塔的句柄表）由 Lua 自己持有，C++ 不镜像。
 */
export class PhysicsScript {
  public:
	/** 构造一个空脚本（未装载；`frame` 在装载前是 no-op）。 */
	PhysicsScript();
	/** 销毁 Lua State（先于 registry/PhysicsWorld 的析构顺序由装配层保证）。 */
	~PhysicsScript();
	/** 移动构造（registry context 的 emplace 需要）。 */
	PhysicsScript(PhysicsScript&& other) noexcept;
	/** 移动赋值（同上）。 */
	PhysicsScript& operator=(PhysicsScript&& other) noexcept;
	/** 禁拷贝：独占一个 Lua State。 */
	PhysicsScript(const PhysicsScript&) = delete;
	/** 禁拷贝赋值（同上）。 */
	PhysicsScript& operator=(const PhysicsScript&) = delete;

	/**
	 * 装载脚本并执行 `on_start()`。
	 *
	 * 前置：`registry` 已完成场景实体注册，`world` 已由 `registerPhysicsBodies` 建好
	 * （球池与网格模板就位）。脚本里的 `on_start` 可以 spawn 实体/刚体。
	 * @param path 脚本路径（CWD 相对，运行期资源惯例）
	 * @param rg 场景 registry（FFI spawn 的落点）
	 * @param world 刚体世界（FFI 操作的落点）
	 * @param error 失败消息（文件读不到 / Lua 语法错误 / `on_start` 运行期错误 / FFI 注册失败）
	 * @return true = 装载并跑完 `on_start`；false = 失败（调用方点名抛，不静默降级）
	 */
	[[nodiscard]] bool load(std::string_view path, entt::registry& rg, PhysicsWorld& world,
		std::string& error);

	/**
	 * 每帧执行 `on_frame()`（在 `PhysicsWorld::step` **之前**调用；脚本里的冲量/传送
	 * 因此作用于本帧的物理求解）。
	 *
	 * C++ 先把输入与帧号写进脚本全局：`action_throw` / `action_push` / `action_reset`
	 * / `frame` / `dt`。脚本读这些全局决定做什么；动作的逐刚体执行走 FFI 批量 kernel。
	 * @param rg 场景 registry（FFI spawn 的落点）
	 * @param world 刚体世界
	 * @param actions 本帧输入请求（脚本消费；调用方随后清空）
	 * @param error 失败消息（Lua 运行期错误）
	 * @return true = 本帧脚本跑完；false = 错误（调用方记日志，不崩帧循环）
	 */
	[[nodiscard]] bool frame(entt::registry& rg, PhysicsWorld& world, PhysicsActions& actions,
		std::string& error);

	/** @return `load` 是否成功过（false = `frame` no-op）。 */
	[[nodiscard]] bool loaded() const;

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

} // namespace RGL
