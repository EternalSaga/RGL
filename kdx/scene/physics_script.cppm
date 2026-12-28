module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
/**
 * physics_script —— 刚体物理的**脚本 system**（kdxscene；lua_cpp FFI 的第一个真实消费者）。
 *
 * ## 它做什么
 *
 * - **装载**一份 Lua 脚本（`scene.lua` 的 `physics.script`），取入口表里的
 *   `on_start` / `on_frame` 两个 `LuaFunction` 句柄，启动期调一次 `on_start`；
 * - **每帧**调 `on_frame(action_throw, action_push, action_reset, frame, dt)`
 *   （固定步长；类型化实参，**不写脚本全局**，也不重新解析）；
 * - **FFI 面**只暴露批量 kernel + 实体 spawn：`spawn_box` / `spawn_sphere` /
 *   `apply_impulse` / `teleport` / `set_velocity` / `camera_position` /
 *   `physics_throw` / `physics_push` / `physics_reset` 等。逐实体循环仍在 C++
 *   （lua_cpp FFI 手册 §1：逐实体跨界比 C++ 批量慢两个数量级）。
 *
 * ## 为什么不是"把物理算法写进 Lua"
 *
 * 脚本层是**编排**：什么时候推塔、什么时候投球、塔摆几层、出错怎么记日志。物理求解、
 * ECS 实体创建、对象矩阵槽分配、刚体句柄生命周期仍在 C++（`physics_scene` 的批量
 * kernel）。这与 `kdx-lua-pilot` 的阶梯 4 一致：真实消费者 + 批量入口，不做逐实体热循环。
 *
 * ## 已知边界（lua_cpp 当前形态）
 *
 * - `embed::State` 是值通道 + `LuaFunction` 句柄：装载期取一次函数，每帧 `call`
 *   （不再 `run("on_frame()")` 重解析）；宿主不能拿 VM，也不能从 extern 里重入 `call`；
 * - embedding 与 CLI 同一档**严格全局**（ADR-0011）：脚本触碰未声明的全局是解析错误。
 *   入口函数一律 `local function` + `return { … }`，宿主侧 `Extern` 注册的名字免声明；
 * - 表永不跨界：脚本里的数组/表只活在 Lua 侧，C++ 只收标量/聚合/借用；
 * - 每帧脚本只应做 O(动作数) 次 FFI 调用；逐实体循环会掉进解释器 10× 慢的坑。
 */
export module physics_script;

import kdxstd;
import physics;
import physics_scene_types;  // PhysicsActions（frame 的实参）。接口原本经 scene_context 拿它——
                              // 那条边让脚本层顺带 import 整个渲染场景契约，第 1 段切掉

namespace Knodax {

/**
 * 刚体物理脚本（拥有一个 lua_cpp `embed::State`；pimpl 把 Lua 类型挡在接口外）。
 *
 * 生命周期：构造 → `load`（跑 `on_start`）→ 每帧 `frame` →（可选）`reload` → 析构。
 * 一个场景一个实例；脚本内部状态（帧号、塔的句柄表）由 Lua 自己持有，C++ 不镜像。
 * 热重载换入新 State 并重跑 `on_start`——脚本顶层必须零副作用（只定义函数 + `return`）。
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
	 * （球池与网格模板就位）。脚本 `return` 的入口表必须含 `on_start` / `on_frame`
	 * 两个函数；`on_start` 可以 spawn 实体/刚体。
	 * @param path 脚本路径（CWD 相对，运行期资源惯例）
	 * @param rg 场景 registry（FFI spawn 的落点）
	 * @param world 刚体世界（FFI 操作的落点）
	 * @param error 失败消息（文件读不到 / 入口表缺函数 / Lua 语法或运行期错误 / FFI 注册失败）
	 * @return true = 装载并跑完 `on_start`；false = 失败（调用方点名抛，不静默降级）
	 */
	[[nodiscard]] bool load(std::string_view path, entt::registry& rg, PhysicsWorld& world,
		std::string& error);

	/**
	 * 热重载：换入一份新脚本，先清掉**上次脚本 spawn 出来的实体/刚体**，再跑新脚本的
	 * `on_start()`。
	 *
	 * 两阶段保证"改错了不清空场景"：新脚本先在一台**独立 State** 里解析并取入口表
	 * （顶层只允许定义函数 + `return`，所以这一步没有副作用）；解析/入口检查失败 =
	 * 保留旧脚本继续跑，只有**成功**才拆旧脚本的实体并换入新 State。换入后
	 * `on_start()` 失败则把本脚本标记为未装载（帧循环里 no-op），下一次保存再试。
	 *
	 * 对象矩阵槽：脚本 spawn 的实体都在启动期统一基线上追加（`objectSlotBase`），
	 * 重载时若这批槽仍是**连续尾段**就整体回卷 `NextObjectSlot`，否则只销毁实体并
	 * 记一条 warn（槽泄漏可观测，绝不把别人的槽回卷掉）。
	 *
	 * 换入后脚本帧号从 0 重新计（`on_frame` 的 `frame` 实参）；靠帧号触发的脚本动作
	 * 会在重载后重新计到那一帧，不会立刻补发。
	 *
	 * @param path 新脚本路径（热重载传**源树**路径；运行期装载读的是 CWD 副本）
	 * @param rg 场景 registry
	 * @param world 刚体世界
	 * @param error 失败消息（解析/入口表/on_start 失败；失败时旧脚本仍在跑）
	 * @return true = 新脚本已换入并跑完 `on_start`
	 */
	[[nodiscard]] bool reload(std::string_view path, entt::registry& rg, PhysicsWorld& world,
		std::string& error);

	/** @return 最近一次成功装载/重载的脚本路径（空 = 从未装载；热重载据此定位源树文件）。 */
	[[nodiscard]] std::string_view path() const;

	/**
	 * 每帧调用 `on_frame(action_throw, action_push, action_reset, frame, dt)`（在
	 * `PhysicsWorld::stepFixed` **之前**；脚本里的冲量/传送因此作用于本帧的物理求解）。
	 * `dt` 是表现层时间（T1b-1 起由帧循环传 `FrameTime::dtSeconds`）；默认 1/60 只给
	 * 不跑帧循环的独立测试用，不是运行期兜底。
	 *
	 * 实参是**类型化**的（`bool/bool/bool/int64/double`），不再写脚本全局；动作的
	 * 逐刚体执行走 FFI 批量 kernel。
	 * @param rg 场景 registry（FFI spawn 的落点）
	 * @param world 刚体世界
	 * @param actions 本帧输入请求（脚本消费；调用方随后清空）
	 * @param error 失败消息（Lua 运行期错误）
	 * @param dtSeconds 本帧表现层时间（默认 1/60 仅供无帧循环的独立测试）
	 * @return true = 本帧脚本跑完；false = 错误（调用方记日志，不崩帧循环）
	 */
	[[nodiscard]] bool frame(entt::registry& rg, PhysicsWorld& world, PhysicsActions& actions,
		std::string& error, float dtSeconds = 1.0f / 60.0f);

	/** @return `load` 是否成功过（false = `frame` no-op）。 */
	[[nodiscard]] bool loaded() const;

	/**
	 * 脚本可见 FFI 契约清单（JSON；`State::dump_contract` 的现量输出）。
	 *
	 * **注册表是唯一真相源**：这里不维护第二份名单，只是把「不需要 registry/world
	 * 就能构造的注册」暴露给离线工具（`third_party/lua_cpp/tools/ffi/apigen.py` 的
	 * Lua stub 生成与契约对账）。注册只保存函数指针与 context 指针，不解引用。
	 * 判据：`tests/test_physics_script.cppm` 钉「清单里的名字/arity 与脚本调用点一致」。
	 * @return JSON 文本（契约版本号见 `contract` 字段）
	 */
	[[nodiscard]] static std::string ffiContractJson();

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

} // namespace Knodax
