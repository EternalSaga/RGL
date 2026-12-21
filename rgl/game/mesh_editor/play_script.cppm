module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>     // glm::dvec3（PlayTargets.heroScale；GMF include 不随 import 可见）
/**
 * play_script —— 村庄试玩控制器的 **Lua 脚本宿主**（rlgame；第二个真实 FFI 消费者）。
 *
 * ## 它做什么（也只做这些）
 * - **装载**一份 Lua 控制器（`scene.lua` 的 `play.script`），取入口表里的
 *   `on_start` / `on_frame` 两个 `LuaFunction` 句柄，启动期调一次 `on_start`；
 * - **每帧**在 postCamera 调 `on_frame(frame, dt, step_index, frame_seconds, frame_driven)`
 *   （类型化实参，不写脚本全局、不重解析）；
 * - **FFI 面只有两类原语**：格子/输入的**查询**（`cell_walkable` / `can_step` /
 *   `input_held` …，转发给 `mesh_play_rules` 与 `InputActions`）与**写状态**
 *   （`set_hero_pose` 写 `Transform` 三量、`set_hero_animation` / `set_chest_animation`
 *   写 `AnimationState`）。
 *
 * ## 🔴 这里没有玩法
 * "读输入 → 选方向 → 维护 progress/朝向 → 问 can_step → 写 pose → E 开箱"全部在
 * `rgl/data/scripts/play_demo.lua`（用户裁决 2026-12-06：游戏逻辑用 Lua，不是 C++）。
 * 判据分工：本宿主 + 规则查询 = `tests/test_play_script.cppm` /
 * `tests/test_mesh_play_rules.cppm`；控制器行为 = 同一份 `play_demo.lua` 跑在真宿主上的
 * 用例 + 端到端截图（`docs/网格编辑器_语义与进度.md` P3-play）。
 * 想在本文件里加 `if forward then cell++` 之前先停：那是把状态机搬回 C++，
 * 本次裁决要消除的正是这个形态。
 *
 * ## 为什么住在 rlgames 而不是 rlscene 或 main:play
 * - 不能住 `main:play`（rgl 可执行文件的分区）：**测试链不到入口模块**，"用真宿主跑真脚本"
 *   这条判据就没地方写（`tests/` 链的是 rlbase/rlgfx/rlscene/rlframe/rlgame 五库）；
 * - 不能住 `rlscene`：FFI 要调 `mesh_play_rules`（rlgame），而分层闸门禁止内核 import 编辑器层；
 * - rlgames 两边都够得到（`rlgame → rlscene → rlbase`），且试玩本来就是编辑器/玩法侧的东西。
 *   先例 = `physics_script`（住 rlscene，因为它的落点在物理）。
 *
 * ## 已知边界（照 `physics_script` 同一条）
 * - `embed::State` 是值通道 + 函数句柄：装载期取一次函数，每帧 `call`；宿主不碰 VM 内部；
 * - 严格全局（ADR-0011）：脚本触碰未声明全局 = 解析错误；入口一律 `local function` +
 *   `return { … }`；宿主 `Extern` 注册的名字免声明；
 * - 表永不跨界：脚本的格子表/状态只活在 Lua 侧，C++ 只收标量/聚合体；
 * - **没有热重载**（`physics_script` 有）：试玩没有编辑器写路径，本次不做（→ 交付单「未做」）。
 *   `reset` 不是热重载：它不换脚本内容，只在退出试玩时丢弃运行态（同一份源码重跑）。
 * - 每帧脚本做 O(输入数 + 格子查询数) 次 FFI（个位数），不是逐实体热循环。
 */
export module play_script;

import rlstd;
import runtime_scene;  // SceneActivationMailbox / SceneLoadRequest（request_portal 落点）
import scene_context;   // AnimationState（写状态原语的落点）
import mesh_cell_map;   // CellMap（查询原语的只读数据源；本模块持它的 shared_ptr）
import frame_time;      // FrameTime（on_frame 的类型化实参）

namespace RGL {

/**
 * 无头探针的输入替身（**以 `shared_ptr` 形式**放 registry ctx——entt 的 ctx 是 dense_map，
 * 后续 emplace 别的类型会让桶搬家，跨帧裸指针就是悬空读，见 `main:cell_map` 的
 * `placementCatalog()` 同款注释）。
 * 探针与脚本同在引擎线程、同一帧序：`main:cell_map_probe` 在帧首 drain 里按帧写，
 * FFI 的 `input_held` / `input_pressed` 在同帧读 ⟹ **同一段 Lua 逻辑既能被探针驱动、
 * 也能被键盘驱动**，而不是只给 wx 按钮留后门（P3-play 验收的立命之处）。
 * @param forward        按住"前进"（等价动作 `camera_forward`）
 * @param interactPulse  本帧按一次 E（等价 `interact` 的按下边沿；只置一帧）
 */
export struct PlayProbeInput {
	bool forward = false;        ///< 前进
	bool interactPulse = false;  ///< 本帧一次交互
};

/**
 * `scene.lua` 的 `play` 块在 ctx 里的投影（由 `main:assets` 的 `applySidecarDerivedFacts`
 * 放进 ctx，**在场 = 本配置声明了试玩层**；不在场 = `main:play` 一行都不接）。
 *
 * 为什么要经 ctx 走这一趟：`wireCellMapDrain`（试玩接线的地方）只有 registry，而它要的
 * 两枚实体在 `CellMapRuntime` 的池里——池只有那里有。把"要哪份脚本、哪两枚资产"随
 * 装配期事实一起进 ctx，是为了不去改 `wireHotReload`/`wireFrameBoundaryServices` 的参数表
 * （`main_impl.cppm` 实测 498/500 代码行，多一个参数就没地方放了；按职责拆它是另一刀的事，
 * 不该由本刀顺手做）。时序契约与 `PlacementAssetCatalog` 逐字相同：必须在
 * `wireCellMapStartup`（建池）与 `wireHotReload`（→ `wireCellMapDrain` → `wirePlay`）**之前**进 ctx。
 */
export struct PlayRequest {
	std::string script;       ///< 控制器 Lua 路径（CWD 相对，同 physics.script）
	uint32_t heroAsset = 0;   ///< 主角池的 asset id（必填）
	uint32_t chestAsset = 0;  ///< 宝箱池的 asset id（可选；0 = 本场景没有宝箱）
};

/**
 * 试玩的两枚实体与它们的装配期事实（宿主按值持有一份，因此没有跨帧悬空读）。
 * `map` 是装配期整图快照：试玩不发 doc、不进撤销栈，运行期的 doc 变更不回灌（同一条
 * 契约的完整版见 `docs/网格编辑器_语义与进度.md` P3-play）。
 */
export struct PlayTargets {
	std::shared_ptr<const CellMap> map;  ///< 装配期整图快照（只读）
	entt::entity hero = entt::null;      ///< 主角 primitive（主角池的首槽）
	entt::entity chest = entt::null;     ///< 宝箱 primitive（宝箱池的首槽；可空 = 本场景无宝箱）
	double heroHeight = 0.0;             ///< 主角视觉全高（米；半高由脚本自己除，规则在脚本侧）
	double chestId = 0.0;                ///< 宝箱摆放 id（脚本日志点名用；0 = 无宝箱）
	glm::dvec3 heroScale{1.0};           ///< 装配期尺度（scene.lua 的 scale；脚本只给位置与朝向）
	std::shared_ptr<SceneActivationMailbox> mailbox;  ///< 玩法侧场景激活车道（空 = request_portal 失败）
};

/**
 * 试玩 Lua 控制器宿主（拥有一个 lua_cpp `embed::State`；pimpl 把 Lua 类型挡在接口外）。
 *
 * 生命周期：构造 → `load`（跑 `on_start`）→ 每帧 `frame` → 析构。一个场景一个实例；
 * 脚本内部状态（当前格、progress、朝向、宝箱开合）由 Lua 自己持有，**C++ 不镜像**——
 * 镜像了就等于第二个真相源，而它是玩法事实，归脚本。
 */
export class PlayScript {
  public:
	/** 构造一个空宿主（未装载；`frame` 在装载前是 no-op）。 */
	PlayScript();
	/** 销毁 Lua State（先于 registry 的析构顺序由装配层保证）。 */
	~PlayScript();
	/** 移动构造（registry context 的 emplace 需要）。 */
	PlayScript(PlayScript&& other) noexcept;
	/** 移动赋值（同上）。 */
	PlayScript& operator=(PlayScript&& other) noexcept;
	/** 禁拷贝：独占一个 Lua State。 */
	PlayScript(const PlayScript&) = delete;
	/** 禁拷贝赋值（同上）。 */
	PlayScript& operator=(const PlayScript&) = delete;

	/**
	 * 装载脚本并执行 `on_start()`。
	 *
	 * 前置：`registry` 已完成实体注册；hero/chest 两枚实体的 `Transform` 与
	 * `AnimationState` 已由装配方（`main:play`）挂好——**宿主不挂组件**，挂组件是接线
	 * 阶段的决定，混进来的话 FFI 的失败分支就永远不会被走到（假绿）。
	 * `rg.ctx()` 里必须有 `SceneAnimation`（`frame_seconds` / `frame_driven` 的唯一来源，
	 * 缺 = 装载失败并点名，不回落默认值）。脚本 `return` 的表必须含 `on_start` / `on_frame`。
	 * @param path 脚本路径（CWD 相对，运行期资源惯例，同 `physics.script`）
	 * @param rg 场景 registry（写 Transform / AnimationState 的落点，读输入与动画 ctx）
	 * @param targets 两枚实体 + 整图快照 + 尺度（按值拷进宿主）
	 * @param error 失败消息（文件读不到 / 解析或运行期错误 / 入口表缺函数 / 缺 SceneAnimation）
	 * @return true = 装载并跑完 `on_start`；false = 失败（调用方点名，不静默降级）
	 */
	[[nodiscard]] bool load(std::string_view path, entt::registry& rg,
		const PlayTargets& targets, std::string& error);

	/**
	 * 每帧调 `on_frame(frame, dt, step_index, frame_seconds, frame_driven)`。
	 *
	 * 落点 = `frame_hooks` 的 postCamera（`cameraSystem` 之后、`animation` 之前）：脚本读
	 * 本帧输入，写本帧 `Transform` 与 `AnimationState::startStep`，随后 `animationSystem`
	 * 按**本帧步号**采样姿态、`renderListSystem` 读本帧矩阵。顺序反了就会看到"姿态慢一帧"。
	 * `frameSeconds` / `frameDriven` 取自 registry ctx 的 `SceneAnimation`（`load` 已验在场）。
	 * @param rg 场景 registry
	 * @param ft 本帧唯一时间输入（读 stepIndex / dtSeconds）
	 * @param error 失败消息（Lua 运行期错误）
	 * @return true = 本帧脚本跑完；false = 错误（调用方记日志，不崩帧循环）
	 */
	[[nodiscard]] bool frame(entt::registry& rg, const RGL::FrameTime& ft, std::string& error);

	/**
	 * **丢弃运行态**：用装载时的同一份脚本源码重建一台 State，重新取得入口句柄并重跑
	 * `on_start()`（帧号归零）。退出试玩时由模式宿主调用——不写快照、不把 Lua 状态镜像到
	 * C++，只是回到起点。
	 *
	 * 失败语义：**旧 State 与旧入口句柄原样保留**（新 State 先在旁边解析并跑完 on_start，
	 * 成功才换入）；`error` 点名原因。注意 `on_start` 本身不是事务：它若中途失败，世界可能
	 * 已被改了半截（Lua 侧没有回滚），但宿主至少不会留下半装载的 State。
	 * @param rg 场景 registry（on_start 的写落点；读 SceneAnimation）
	 * @param error 失败消息（未装载 / 缺 SceneAnimation / 解析或 on_start 运行期错误）
	 * @return true = 新 State 已换入且 on_start 成功；false = 失败（旧 State 保留）
	 */
	[[nodiscard]] bool reset(entt::registry& rg, std::string& error);

	/** @return `load` 是否成功过（false = `frame` no-op）。 */
	[[nodiscard]] bool loaded() const;

	/** @return 最近一次成功装载的脚本路径（空 = 从未装载）。 */
	[[nodiscard]] std::string_view path() const;

	/** @return 主角 primitive（未装载 / 无主角 = entt::null；跟随相机目标源用）。 */
	[[nodiscard]] entt::entity heroEntity() const;

	/**
	 * 脚本可见 FFI 契约清单（JSON；`State::dump_contract` 的现量输出）。
	 *
	 * **注册表是唯一真相源**：这里不维护第二份名单，只是把「不需要 registry / CellMap
	 * 就能构造的注册」暴露给离线工具（`third_party/lua_cpp/tools/ffi/apigen.py` 的 Lua stub
	 * 生成与契约对账，判据 = `just lua-stub-check`）。注册只保存函数指针与 context 指针，
	 * 不解引用。名字/arity 的另一半判据 = `tests/test_play_script.cppm`。
	 * @return JSON 文本（契约版本号见 `contract` 字段）
	 */
	[[nodiscard]] static std::string ffiContractJson();

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

}  // namespace RGL
