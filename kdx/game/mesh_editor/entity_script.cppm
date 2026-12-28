module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>     // glm::dvec3（EntityScriptTargets.heroScale；GMF include 不随 import 可见）
/**
 * entity_script —— 每实体**事件驱动** Lua 脚本宿主（kdxgame；第三个真实 FFI 消费者）。
 *
 * ## 它做什么（也只做这些）
 * - 按 CellMap `Placement.script` 的绑定装载脚本：**一个脚本文件一台 `lua::embed::State`**，
 *   多个 placement 指向同一文件时共享代码/State，各自按 placement id 在 Lua 表里存状态
 *   （避免 N 个实体 N 台 VM）；
 * - 入口表 `return { on_start = function(id) …, on_interact = function(id) … }`，至少一个钩子；
 *   缺省的钩子跳过。**没有 on_frame**（每实体每帧 Lua 是 Lua 长期规划里明确要等指令预算/
 *   热循环分层的形态，v1 只做事件）；
 * - FFI 面只有三类原语：格子/输入/主角的**查询**（转发 `mesh_play_rules` 与 `InputActions`）、
 *   **自身的状态读写**（`self_*`：按当前回调的 placement id 找绑定实体，写 Transform/
 *   AnimationState）、**中性事件**（`emit_event*` / `log` / `request_portal`）。
 *
 * ## 🔴 这里没有玩法
 * "按 E 选目标 → 开箱/换场/播动画"之类判断住 Lua（用户裁决 2026-12-06：游戏逻辑用 Lua）。
 * 宿主只回答"这个 placement 的脚本有没有这个钩子、调它成不成功"；射程/优先级/状态机在脚本。
 *
 * ## 为什么住在 kdxgame 而不是 main:play
 * 不能住 `main:*`（kdx 可执行文件的分区）：**测试链不到入口模块**，"真宿主跑真 Lua 文件"
 * 这条判据就没地方写（`tests/` 链的是五个库）。不能住 `kdxscene`：FFI 要调 `mesh_play_rules`
 * 与 `mesh_cell_map`（kdxgame），分层闸门禁止内核 import 编辑器层。先例 = `play_script`。
 *
 * ## 已知边界
 * - 严格全局（ADR-0011）+ `Lib::External` 白名单（无 io/os/debug/package）：与 play_script 同档；
 * - 表永不跨界：脚本的状态表只活在 Lua 侧，C++ 只收标量/聚合体；
 * - 没有热重载：doc 绑定变化后由装配方在帧边界重建宿主（v1 不做运行中换脚本）；
 * - `load` 每个宿主实例只跑一次；第二次调用记错误并返回现有活跃数，不叠第二份 on_start。
 *
 * ## 判据
 * 契约清单 = `EntityScriptHost::ffiContractJson()`（注册表唯一真相源），对账 =
 * `just lua-stub-check`（`tools/entity_script_api.hpp` + 生成物）+ `tests/test_entity_script.cppm`
 * （共享 State / 错误路径 / self_* / request_portal / 名字-arity-context 逐条）。
 */
export module entity_script;

import kdxstd;
import mesh_cell_map;    // CellMap / Placement / Portal（绑定的落点与 request_portal 的数据源）
import runtime_scene;    // SceneActivationMailbox / SceneLoadRequest / SceneSpawnPoint

namespace Knodax {

/**
 * 一条 placement → 脚本文件的绑定（装配方从当前 doc 的 `Placement.script` 收集而来）。
 *
 * 同一 `scriptPath` 的多条绑定共享一台 Lua State（按文件去重），状态按 `placementId` 分开；
 * 绑定的先后顺序 = `on_start` 的调用顺序（doc 内 id 升序是装配方的事，宿主不排序）。
 */
export struct EntityScriptBinding {
	uint32_t placementId = 0;    ///< placement id（脚本钩子的实参，也是 self_* 的定位键；0 保留）
	std::string scriptPath;      ///< 脚本路径（CWD 相对，同 play.script；只允许 .lua，合法性由 doc 层管）
	entt::entity entity = entt::null;  ///< 可选：绑定 primitive（self_position/self_animation 的落点）
};

/**
 * 一次装载的宿主侧上下文（装配期事实，按值持有一份；宿主因此没有跨帧悬空读）。
 * `map` 是装配期整图快照：试玩不发 doc、不进撤销栈，运行期 doc 变更不回灌。
 */
export struct EntityScriptTargets {
	std::shared_ptr<const CellMap> map;  ///< 装配期整图快照（只读；cell_* / portal 查询的数据源）
	entt::entity hero = entt::null;      ///< 主角 primitive（hero_position 的落点）
	double heroHeight = 0.0;             ///< 主角视觉全高（米；半高由脚本自己除）
	glm::dvec3 heroScale{1.0};           ///< 装配期尺度（保留字段，与 PlayTargets 同形）
	/// 可选的玩法激活车道；null = request_portal 失败（notReady），宿主不另建一条车道
	std::shared_ptr<SceneActivationMailbox> mailbox;
};

/** 一条脚本错误（装载/file-level/运行期共用）：名字三件套便于日志与面板直接点名。 */
export struct EntityScriptError {
	uint32_t placementId = 0;  ///< 相关 placement id（0 = 无法归属到单条绑定）
	std::string scriptPath;    ///< 脚本路径（空 = 与具体脚本无关）
	std::string message;       ///< 可读错误（Lua 消息 / 校验原因）
};

/**
 * 每实体脚本宿主（pimpl：Lua 类型不进接口）。
 *
 * 生命周期：构造 → `load`（装载去重后的 State、逐绑定跑 `on_start`）→ `interact`/`dispatch`
 * → 析构。脚本内部状态（每 id 计数、开关）由 Lua 自己持有，**C++ 不镜像**。
 */
export class EntityScriptHost {
  public:
	/** 构造一个空宿主（未装载；interact/dispatch 在装载前点名失败）。 */
	EntityScriptHost();
	/** 销毁全部 Lua State（先于 registry 的析构顺序由装配层保证）。 */
	~EntityScriptHost();
	/** 移动构造（registry context 的 emplace 需要）。 */
	EntityScriptHost(EntityScriptHost&& other) noexcept;
	/** 移动赋值（同上）。 */
	EntityScriptHost& operator=(EntityScriptHost&& other) noexcept;
	/** 禁拷贝：独占 Lua State 集合。 */
	EntityScriptHost(const EntityScriptHost&) = delete;
	/** 禁拷贝赋值（同上）。 */
	EntityScriptHost& operator=(const EntityScriptHost&) = delete;

	/**
	 * 装载绑定：按 `scriptPath` 去重建 State，逐绑定调一次 `on_start(placementId)`。
	 *
	 * 失败口径：读不到文件 / 语法错 / 入口表非法 / `on_start` 运行期错误 → 记一条
	 * `EntityScriptError` 并跳过该脚本（及其绑定），**不抛、不中止其他脚本**。
	 * `on_start` 失败后该脚本标为 inactive（同一文件的其余绑定也跳过，因为它们共享 State）。
	 * @param rg       场景 registry（FFI 的落点：Transform / AnimationState / InputActions /
	 *                 GameEventQueue / SceneAnimation；宿主不挂组件）
	 * @param targets  整图快照 + 主角 + 尺度 + 可选 mailbox（按值拷进宿主）
	 * @param bindings placement → 脚本绑定（同一文件可被多条引用）
	 * @return 活跃绑定数（脚本装载成功且 `on_start` 成功的绑定；见 `activeBindingCount`）
	 */
	size_t load(entt::registry& rg, const EntityScriptTargets& targets,
		std::span<const EntityScriptBinding> bindings);

	/**
	 * 对该 placement 的脚本调 `on_interact(id)`。
	 *
	 * 缺 `on_interact` 钩子 = 跳过（返回 true，不算错误）；未知 id / 脚本未装载或已 inactive /
	 * 运行期错误 = 返回 false 并填 `error`（点名 placement id + 脚本路径 + Lua 消息，不抛）。
	 * @param rg          场景 registry（本次回调的 FFI 落点）
	 * @param placementId 目标 placement id
	 * @param error       失败消息（成功时清空）
	 * @return true = 钩子跑完（或不存在而跳过）；false = 失败
	 */
	bool interact(entt::registry& rg, uint32_t placementId, std::string& error);

	/**
	 * 通用事件分发：`event` → 钩子名 `on_<event>`（v1 认识 `start` / `interact`）。
	 *
	 * 与 `interact` 同一失败口径；不认识的钩子名 = 跳过（返回 true）。注意 `start` 只是
	 * 同一钩子的第二次调用入口，**没有** once 语义（装载期那次是唯一一次自动调用）。
	 * @param rg          场景 registry
	 * @param event       事件名（不含 `on_` 前缀）
	 * @param placementId 目标 placement id
	 * @param error       失败消息（成功时清空）
	 * @return true = 钩子跑完或不存在而跳过；false = 失败
	 */
	bool dispatch(entt::registry& rg, std::string_view event, uint32_t placementId,
		std::string& error);

	/** @return 至今记录的全部错误（装载 + 分发，按发生顺序；不清空）。 */
	[[nodiscard]] const std::vector<EntityScriptError>& errors() const;

	/** @return 活跃绑定数（其脚本 State 仍 active 的绑定；on_start 失败后自动下降）。 */
	[[nodiscard]] size_t activeBindingCount() const;

	/** @return 该 id 是否在 `load` 时被绑定过（脚本失败也算"绑定过"；失败看 errors）。 */
	[[nodiscard]] bool hasBinding(uint32_t placementId) const;

	/**
	 * 脚本可见 FFI 契约清单（JSON；`State::dump_contract` 的现量输出）。
	 *
	 * **注册表是唯一真相源**：这里不维护第二份名单，只是把「不需要 registry / CellMap
	 * 就能构造的注册」暴露给离线工具（`apigen.py` 的 Lua stub 生成与契约对账）。
	 * 注册只保存函数指针与 context 指针，不解引用。
	 * @return JSON 文本（契约版本号见 `contract` 字段）
	 */
	[[nodiscard]] static std::string ffiContractJson();

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

}  // namespace Knodax
