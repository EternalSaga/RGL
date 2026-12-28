module;
#include <entt/entt.hpp>  // entt 非模块化（main 各分区同款 GMF include）
#include <fmt/format.h>
/**
 * main:mode —— 模式宿主的**引擎侧接线**（模块 main 的接口分区）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * 设计稿 = docs/控制入口与编辑器协议_设计.md §3.3（模式栈与所有权）、§4.3（帧边界执行顺序）。
 * 本分区是「外壳命令 → 当前模式」的唯一执行点：
 *   1. 帧边界从 `EditorProtocol` 取走外壳模式命令 FIFO（wx 线程提交）；
 *   2. 每条命令构造成 `shellLifecycleRequest` 先过 `ControlDispatcher` 准入
 *      （Shell 来源 / ModeLifecycle / modeLifecycle=true，试玩下也不受模式门屏蔽）；
 *   3. Start 前检查 registry ctx 有**已装载**的 `PlayScript`，没有就拒绝并点名，不切模式；
 *   4. 接受后由 `applyShellMode`（mode_stack，纯逻辑）决定栈变更/是否退出试玩；
 *   5. dispatcher 与协议观测都跟随栈顶；切模式后清本帧 `InputActions`；
 *   6. 退出试玩时 `PlayScript::reset` 丢弃运行态（新 State 重跑 on_start，不写快照）。
 *
 * 它**不**是第二份业务状态 owner：模式集合住 `ModeStack`，裁决住 `ControlDispatcher`，
 * play 运行态住 Lua；本类只按帧序把它们串起来。没有 `EditorProtocol` 的路径根本不创建它
 * （`wireCellMapStartup` 里判），普通运行/探针行为不变。
 */
export module main:mode;

import main;
import kdxstd;
import camera;            // FollowRigActionGate / FollowCameraRig 状态（按模式写动作门）
import control_dispatch;  // ControlMode / ControlDispatcher / ControlRequest
import mode_stack;        // ModeStack / ShellModeCommand / applyShellMode / 模式谓词
import editor_protocol;   // 外壳命令队列 + 整快照观测（模式字段）
import play_script;       // PlayScript（Start 可用性判据 + 退出试玩 reset）
import input_types;       // InputActions（切模式后清本帧动作）
import kdxlogger;

namespace Knodax {

/**
 * 模式宿主：持模式栈与 dispatcher，帧边界 drain 协议的外壳命令。
 *
 * 生命周期 = 一次编辑器会话（与 `EditorProtocol` 同生共死，由 `main:cell_map` 在
 * registry ctx 里以 `shared_ptr` 持有）。线程：只在引擎线程（ConfigReloadHook 帧边界）调用。
 */
export class ModeHost {
  public:
	/** 起始模式 = 编辑器（栈底，唯一底层）。 */
	ModeHost() = default;

	/** @return 当前（栈顶）模式 */
	[[nodiscard]] ControlMode mode() const { return stack.top().mode; }
	/** @return 本宿主持有的准入裁决器（CellMap 驱动与外壳命令共用同一枚） */
	[[nodiscard]] ControlDispatcher& dispatcher() { return control; }
	/** @return 编辑器交互（鼠标/gizmo/工具意图/跟随）现在是否允许 */
	[[nodiscard]] bool editorInteractionAllowed() const {
		return editorInteractionActive(mode());
	}
	/** @return play 控制器现在是否应每帧运行 */
	[[nodiscard]] bool playControllerAllowed() const { return playControllerActive(mode()); }

	/**
	 * 帧边界：取走并逐条应用外壳模式命令。
	 * `beginFrame` 在这里也调一次，让外壳命令对着**本帧**的占用表现算，而不是上一帧残留。
	 * @param registry 场景 registry（读 PlayScript / InputActions）
	 * @param protocol 编辑器协议（取命令；写模式观测与拒绝原因）
	 */
	void tick(entt::registry& registry, EditorProtocol& protocol) {
		control.beginFrame();
		while (std::optional<ShellModeCommand> command = protocol.takeShellCommand())
			applyCommand(registry, protocol, *command);
		syncFollowRigGate(registry);
	}

  private:
	/** 按当前模式与 FollowCameraState 写 cameraSystem 的动作门（试玩+跟随 rig 时 native.camera 让位）。 */
	void syncFollowRigGate(entt::registry& registry) {
		const auto* state = registry.ctx().find<FollowCameraState>();
		FollowRigActionGate gate;
		if (state != nullptr) {
			gate.active = state->enabled && playControllerActive(mode());
			gate.consumeLook = gate.active && state->rig.rotate;
		}
		if (auto* slot = registry.ctx().find<FollowRigActionGate>())
			*slot = gate;
		else
			registry.ctx().emplace<FollowRigActionGate>(gate);
	}

	/**
	 * 应用一条外壳命令：准入 → 可用性/栈变更 → 模式事实 → 清输入 → 丢弃运行态。
	 * @param registry 场景 registry
	 * @param protocol 编辑器协议
	 * @param command 外壳命令
	 */
	void applyCommand(entt::registry& registry, EditorProtocol& protocol,
		ShellModeCommand command) {
		// 1. 准入：外壳生命周期请求（Shell 来源 / ModeLifecycle / modeLifecycle=true）。
		const auto routed = control.dispatch(shellLifecycleRequest(command), command);
		if (!routed) {
			noteRejected(protocol, "mode.dispatch_refused",
				fmt::format("shell command '{}' refused by dispatcher: {}",
					shellModeCommandName(command), routed.error().reason));
			return;
		}
		// 2. 可用性 + 栈变更（Start 需要已装载的 play 控制器；拒绝不切模式）。
		PlayScript* script = registry.ctx().find<PlayScript>();
		const bool playAvailable = script != nullptr && script->loaded();
		const ShellModeOutcome outcome = applyShellMode(stack, command, playAvailable);
		if (!outcome.accepted) {
			noteRejected(protocol, outcome.code, outcome.detail);
			return;
		}
		// 3. 模式事实：dispatcher 与协议观测都跟随栈顶（不是两份各自维护）。
		control.setMode(mode());
		protocol.publishMode(mode());
		// 4. 本帧动作是按旧模式求解的：清电平/边沿，别让按住量泄漏进新模式。
		clearFrameActions(registry);
		// 5. 退出试玩：丢弃 play 运行态（不假装序列化；失败保留旧 State 并报告）。
		if (outcome.resetPlayScript)
			discardPlayRuntime(registry, protocol);
		if (auto* logger = KDXLogger::getInstance())
			logger->info("mode: '{}' 已生效 → 当前模式 {}（{}）", shellModeCommandName(command),
				mode() == ControlMode::Editor ? "Editor" : "Playtest", outcome.detail);
	}

	/**
	 * 切模式后清本帧输入动作：每个动作的 value/held/pressed/released 归零，动作名保留。
	 * 下一帧输入层会从设备快照重新求解（仍按住的键会重新变成 held，并可能再产生一次
	 * pressed 边沿——新模式要求重新声明按下，这是清电平的既定代价）。
	 * `InputSnapshot` 不动（指针与鼠标仍归视口/面板）。
	 * @param registry 场景 registry
	 */
	static void clearFrameActions(entt::registry& registry) {
		auto* actions = registry.ctx().find<InputActions>();
		if (actions == nullptr)
			return;
		for (auto& [name, value] : actions->values) {
			(void)name;
			value = ActionValue{};
		}
	}

	/**
	 * 退出试玩时丢弃 play 运行态：`PlayScript::reset`（新 State 重跑 on_start）。
	 * 失败 = 旧 State 保留 + 观测记拒绝；模式仍然已经回到 Editor（不因脚本失败回滚模式）。
	 * @param registry 场景 registry
	 * @param protocol 编辑器协议
	 */
	static void discardPlayRuntime(entt::registry& registry, EditorProtocol& protocol) {
		PlayScript* script = registry.ctx().find<PlayScript>();
		if (script == nullptr || !script->loaded())
			return;
		std::string error;
		if (script->reset(registry, error)) {
			if (auto* logger = KDXLogger::getInstance())
				logger->info("mode: 退出试玩，play 运行态已丢弃（新 State 重跑 on_start）");
			return;
		}
		noteRejected(protocol, "mode.play_reset_failed", error);
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("mode: 退出试玩时重置 play 脚本失败（旧 State 保留）: {}", error);
	}

	/**
	 * 记一条模式命令的拒绝/失败：进协议观测（面板看得到原因），不静默。
	 * @param protocol 编辑器协议
	 * @param code 机器码
	 * @param detail 可读原因
	 */
	static void noteRejected(EditorProtocol& protocol, std::string code, std::string detail) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("mode: shell command rejected [{}]: {}", code, detail);
		protocol.noteRejection(EditorRejection{.code = std::move(code),
			.detail = std::move(detail), .sequence = 0});
	}

	ModeStack stack;                                  ///< 模式集合（Editor 唯一底层）
	ControlDispatcher control{ControlMode::Editor};   ///< 准入裁决（模式门吃当前模式）
};

}  // namespace Knodax
