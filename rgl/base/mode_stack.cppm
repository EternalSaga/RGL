export module mode_stack;

import rlstd;
import control_dispatch;  // ControlMode / ControlRequest / ControlSource / ControlTarget

/**
 * mode_stack —— 模式栈的**纯逻辑骨架**（rlbase：零 SDL / 零 wx / 零 ECS / 零 Vulkan）。
 *
 * 设计稿 = docs/控制入口与wx协议_设计.md §3.3（模式栈与所有权）、§1.1（模式门）、
 * §5 第 3 段（控制器注册表 + 域宿主）。
 *
 * ## 这条缝是什么
 *
 * 模式宿主（app）声明“当前激活模式”，dispatcher 消费这份模式/所有权表。本模块只做那张
 * 表的**纯值模型**：一个以 Editor 为唯一底层的栈、外壳的模式生命周期命令、以及每层的
 * 背景策略声明。它不认识 registry、不跑控制器、不接 wx 按钮、也不做模式切换的实际接线
 *（下一批才把 mode host 接到 app 与 play_script）。
 *
 * ## 三条硬规则（判据见 tests/test_mode_stack.cppm）
 *
 * 1. **Editor 是唯一底层**：底层不能 pop；`returnToEditor()` 是幂等的“清回底层”，
 *    即使栈里有未来覆盖层也一并清掉。
 * 2. **一个模式最多一层**：同模式不能重复压栈（拒绝并说清）。
 * 3. **外壳是唯一能发模式生命周期命令的一方**：Start/Stop/Return 经
 *    `shellLifecycleRequest` 构造成 dispatcher 请求（Shell 来源 + ModeLifecycle 目标）。
 *    C++ 访问控制的剩余边界：`ControlRequest` 是公开聚合，类型上封不死字段组合；
 *    真正的准入在 dispatcher 的 modeGate 规则里，构造入口只是收口的第一层。
 *
 * ## 背景策略（接口先留，执行语义未实现）
 *
 * `BackgroundPolicy::Continue` 表示“下层在覆盖层下面继续更新”。当前调度器**没有实现**它：
 * `ModeStack::push` 会**拒绝**声明 Continue 的层并点名原因，绝不静默当成 Paused 处理。
 * 这枚枚举值与 `ModeLayer::background` 字段作为接口/数据保留，等调度器实现后再放开。
 *
 * ## 已接 / 未接
 *
 * 已接：`main:mode` 的 `ModeHost` 持本栈 + dispatcher，在帧边界 drain 协议的外壳命令队列，
 * 起停试玩、把模式发布进观测、切模式时清本帧输入、退出试玩时丢弃 play 运行态（`PlayScript::reset`）。
 * 未接：模式栈序列化（等 doc 定稿）、`BackgroundPolicy::Continue` 的后台更新执行、
 * 按模式切动作绑定档、真实多控制器调度。
 */

namespace RGL {

/**
 * 覆盖层下面那一层的背景策略。
 * - `Paused`：挂起，不跑（当前唯一被调度器接受的声明）。
 * - `Continue`：继续更新。**调度器尚未实现**；模式宿主必须拒绝声明它的激活
 *   （`ModeStack::push` 已经这么做），不得静默当作 Paused。
 */
export enum class BackgroundPolicy {
	Paused,
	Continue,
};

/** 模式栈的一层：模式 + 该层被覆盖时的背景策略。 */
export struct ModeLayer {
	ControlMode mode = ControlMode::Editor;         ///< 该层代表的模式
	BackgroundPolicy background = BackgroundPolicy::Paused;  ///< 被覆盖时怎么办（Continue 未实现）
};

/** 外壳的模式生命周期命令（只在编辑器外壳发生；引擎侧不自己切模式）。 */
export enum class ShellModeCommand {
	StartPlaytest,  ///< Editor → 压入 Playtest
	StopPlaytest,   ///< 只弹顶层的 Playtest
	ReturnToEditor, ///< 幂等清回底层 Editor（逃生口）
};

/** 一次模式变更的结果；拒绝必须带可读原因，不静默。 */
export struct ModeChange {
	bool accepted = false;  ///< 是否生效
	std::string reason;     ///< 结果说明（拒绝时点名原因/模式）
};

/**
 * 模式栈：Editor 唯一底层，同模式最多一层。
 *
 * 纯值、可拷贝、无线程语义（调用点 = 引擎线程的帧边界；外壳命令经协议进来）。
 */
export class ModeStack {
  public:
	/** 构造：只含底层 Editor（Paused 背景策略）。 */
	ModeStack();
	/** @return 栈顶层（栈恒非空：至少 Editor） */
	[[nodiscard]] ModeLayer top() const;
	/** @return 层数（≥1） */
	[[nodiscard]] size_t depth() const;
	/** @param mode 要查的模式 @return 该模式是否已在栈里 */
	[[nodiscard]] bool contains(ControlMode mode) const;
	/** @return 只读层视图（测试/观测用；底 → 顶） */
	[[nodiscard]] std::span<const ModeLayer> layers() const;

	/**
	 * 压入一层。
	 * @param layer 模式 + 背景策略
	 * @return 生效或拒绝原因（重复模式；Continue 未实现）
	 */
	[[nodiscard]] ModeChange push(ModeLayer layer);
	/** @return 弹出栈顶；底层 Editor 不能弹 */
	[[nodiscard]] ModeChange pop();
	/** @return 幂等清回底层 Editor（清掉一切覆盖层） */
	[[nodiscard]] ModeChange returnToEditor();
	/**
	 * 执行一条外壳命令。
	 * @param command Start/Stop/Return
	 * @return 生效或拒绝原因
	 */
	[[nodiscard]] ModeChange apply(ShellModeCommand command);

  private:
	/**
	 * @param reason 可读原因
	 * @return 拒绝结果
	 */
	[[nodiscard]] static ModeChange reject(std::string reason);

	std::vector<ModeLayer> stack;  ///< 底 → 顶；恒非空
};

/** @return 外壳命令的动作/通道名（dispatcher channel 与归因用） */
export [[nodiscard]] std::string_view shellModeCommandName(ShellModeCommand command) {
	switch (command) {
		case ShellModeCommand::StartPlaytest: return "mode.start_playtest";
		case ShellModeCommand::StopPlaytest: return "mode.stop_playtest";
		case ShellModeCommand::ReturnToEditor: return "mode.return_to_editor";
	}
	return "mode.unknown";
}

/**
 * 外壳模式命令 → dispatcher 请求：`Shell` 来源、`ModeLifecycle` 目标、
 * owner = 编辑器外壳、`modeLifecycle = true`、一次性、不可丢弃、channel = 命令名。
 * 这是构造入口的第一层收口；字段组合的最终准入在 dispatcher。
 * @param command 外壳命令
 * @return 待准入的请求
 */
export [[nodiscard]] ControlRequest shellLifecycleRequest(ShellModeCommand command) {
	ControlRequest request;
	request.source = ControlSource::Shell;
	request.target = ControlTarget::ModeLifecycle;
	request.owner = ControlOwner{ControlMode::Editor, "editor.shell"};
	request.continuity = ControlContinuity::Single;
	request.droppable = false;
	request.modeLifecycle = true;
	request.channel = shellModeCommandName(command);
	return request;
}

// ─── 实现（纯值，小函数；不另立 _impl 分区）─────────────────────────────────

inline ModeStack::ModeStack()
	: stack{{ModeLayer{.mode = ControlMode::Editor, .background = BackgroundPolicy::Paused}}} {}

inline ModeLayer ModeStack::top() const {
	return stack.back();
}

inline size_t ModeStack::depth() const {
	return stack.size();
}

inline bool ModeStack::contains(ControlMode mode) const {
	for (const ModeLayer& layer : stack)
		if (layer.mode == mode)
			return true;
	return false;
}

inline std::span<const ModeLayer> ModeStack::layers() const {
	return stack;
}

inline ModeChange ModeStack::reject(std::string reason) {
	return ModeChange{false, std::move(reason)};
}

inline ModeChange ModeStack::push(ModeLayer layer) {
	// Continue 只是接口/数据：调度器没实现它。拒绝而不是静默当 Paused。
	if (layer.background == BackgroundPolicy::Continue)
		return reject("background Continue is not implemented by the scheduler; declare Paused");
	if (contains(layer.mode))
		return reject("mode already active: duplicate push refused");
	stack.push_back(layer);
	return ModeChange{true, "pushed"};
}

inline ModeChange ModeStack::pop() {
	if (stack.size() <= 1)
		return reject("cannot pop the base Editor layer");
	stack.pop_back();
	return ModeChange{true, "popped"};
}

inline ModeChange ModeStack::returnToEditor() {
	// 幂等：清掉一切覆盖层（包括未来的覆盖模式），只留底层 Editor。
	stack.resize(1);
	return ModeChange{true, "returned to Editor"};
}

inline ModeChange ModeStack::apply(ShellModeCommand command) {
	switch (command) {
		case ShellModeCommand::StartPlaytest:
			// “从 Editor 压入”：顶层必须是 Editor（底层恒 Editor，因此等价于栈处于基线）。
			if (top().mode != ControlMode::Editor)
				return reject("StartPlaytest requires the Editor top layer");
			return push(ModeLayer{.mode = ControlMode::Playtest,
				.background = BackgroundPolicy::Paused});
		case ShellModeCommand::StopPlaytest:
			if (top().mode != ControlMode::Playtest)
				return reject("StopPlaytest only pops a top Playtest layer");
			return pop();
		case ShellModeCommand::ReturnToEditor:
			return returnToEditor();
	}
	return reject("unknown shell command");
}

/**
 * 一条外壳命令在 app 侧的执行结果：栈变更 + 之后要做的动作。
 *
 * 这是模式宿主里**可测的那一半**：可用性判据（Start 需要已装载的 play 控制器）、拒绝码、
 * 以及“这次是否真的切了模式、是否要丢弃 play 运行态”都由本函数回答；真正碰 registry /
 * dispatcher / 协议的部分留在 `main:mode`（入口模块不可被测试链接）。
 */
export struct ShellModeOutcome {
	bool accepted = false;      ///< 命令是否生效
	bool modeChanged = false;   ///< 栈顶是否变了（清输入、发布观测的判据）
	bool resetPlayScript = false;///< 是否退出了试玩（丢弃 play 运行态，不假装序列化）
	std::string code;           ///< 机器码（观测/测试按它归因，不解析 detail）
	std::string detail;         ///< 可读原因
};

/**
 * 应用一条外壳命令并给出后续动作（纯逻辑，不碰 registry / dispatcher / 协议）。
 *
 * 规则：
 * - `StartPlaytest` 要求 `playAvailable`（registry ctx 里有**已装载**的 `PlayScript`）；否则
 *   拒绝并点名，栈不动。可用性不是栈的事实，所以由调用方传进来。
 * - `StopPlaytest` / `ReturnToEditor` 一旦真的离开试玩，`resetPlayScript = true`：退出试玩
 *   丢弃运行态（新 State 重跑 `on_start`），不写快照。
 * - `ReturnToEditor` 在基线是幂等的：接受但 `modeChanged = false`。
 * @param stack 模式栈（原地更新）
 * @param command 外壳命令
 * @param playAvailable 是否有已装载的 play 控制器
 * @return 结果 + 机器码 + 可读原因
 */
export [[nodiscard]] ShellModeOutcome applyShellMode(ModeStack& stack,
	ShellModeCommand command, bool playAvailable) {
	ShellModeOutcome out;
	switch (command) {
		case ShellModeCommand::StartPlaytest: {
			if (!playAvailable) {
				out.code = "mode.play_not_loaded";
				out.detail = "StartPlaytest refused: registry ctx has no loaded PlayScript "
					"(scene.lua needs a play block and wirePlay must have loaded it)";
				return out;
			}
			const ModeChange change = stack.apply(command);
			out.accepted = change.accepted;
			out.modeChanged = change.accepted;
			out.code = change.accepted ? "mode.playtest_started" : "mode.rejected";
			out.detail = change.reason;
			return out;
		}
		case ShellModeCommand::StopPlaytest: {
			const ModeChange change = stack.apply(command);
			out.accepted = change.accepted;
			out.modeChanged = change.accepted;
			out.resetPlayScript = change.accepted;  // 离开试玩 = 丢弃运行态
			out.code = change.accepted ? "mode.playtest_stopped" : "mode.rejected";
			out.detail = change.reason;
			return out;
		}
		case ShellModeCommand::ReturnToEditor: {
			const bool wasPlaytest = stack.contains(ControlMode::Playtest);
			const bool wasEditorOnly = stack.depth() == 1 && stack.top().mode == ControlMode::Editor;
			const ModeChange change = stack.apply(command);
			out.accepted = change.accepted;
			out.modeChanged = change.accepted && !wasEditorOnly;
			out.resetPlayScript = change.accepted && wasPlaytest;
			out.code = change.accepted ? "mode.returned_to_editor" : "mode.rejected";
			out.detail = wasEditorOnly ? "already in Editor (idempotent)" : change.reason;
			return out;
		}
	}
	out.code = "mode.unknown";
	out.detail = "unknown shell command";
	return out;
}

/**
 * 编辑器交互（鼠标 / gizmo / 工具意图 / 相机跟随）是否允许：**只在 Editor 模式**。
 * 试玩模式下编辑器控制被模式门屏蔽（设计稿 §1.1），驱动据此整段跳过交互。
 * @param mode 当前模式
 * @return true = 允许编辑器交互
 */
export [[nodiscard]] constexpr bool editorInteractionActive(ControlMode mode) {
	return mode == ControlMode::Editor;
}

/**
 * play 控制器是否应每帧运行：**只在 Playtest 模式**。
 * 编辑器模式下 play 控制器不激活（设计稿 §1.1 的模式门）。
 * @param mode 当前模式
 * @return true = 允许 play 控制器跑
 */
export [[nodiscard]] constexpr bool playControllerActive(ControlMode mode) {
	return mode == ControlMode::Playtest;
}

}  // namespace RGL
