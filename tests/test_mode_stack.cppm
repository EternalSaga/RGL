module;
#include <doctest/doctest.h>
export module test_mode_stack;

/**
 * 模式栈与外壳逃生命令契约（被测 = kdx/base/input/mode_stack.cppm + control_dispatch 的
 * Shell/ModeLifecycle 扩展，纯 CPU 零设备）。
 *
 * 设计稿 = docs/控制入口与编辑器协议_设计.md §3.3 / §1.1。
 *
 * 变异红线（改哪一行会红，逐条自证）：
 *  S-M1  ModeStack::pop 删底层保护（允许弹 Editor）            → 底层不能弹用例红
 *  S-M2  StopPlaytest 不查顶层（栈里有 Playtest 就弹）         → Stop 非法命令用例红
 *  S-M3  push 不查重复模式                                    → 重复压栈用例红
 *  S-M4  Continue 被静默接受（当 Paused）                      → Continue 用例红
 *  S-M5  returnToEditor 不清栈（只返回 accepted）              → 回编辑器清栈用例红
 *  S-M6  shellLifecycleRequest 的 source 改 WxPanel / target 改 EditCommand
 *                                                             → 外壳请求形状用例红
 *  S-M7  ownerModeGate 不豁免 Shell 生命周期                  → 试玩下 Shell 生命周期 Accept 用例红
 *  S-M8  modeGate 允许 Shell 做普通控制                       → Shell 非生命周期用例红
 *  S-M9  modeGate 不查“只有 Shell 能发生命周期”               → 普通来源生命周期用例红
 *  S-M10 applyShellMode 的 Start 不看 playAvailable             → “Start 需要已装载控制器”用例红
 *  S-M11 applyShellMode 的 Stop 接受后不置 resetPlayScript      → “退出试玩丢弃运行态”用例红
 *  S-M12 applyShellMode 的 Return 从试玩回来不置 resetPlayScript → 同上（Return 那半）
 *  S-M13 editorInteractionActive 在 Playtest 返回 true          → 模式谓词用例红
 *  S-M14 playControllerActive 在 Editor 返回 true               → 模式谓词用例红
 */

import kdxstd;
import control_dispatch;
import mode_stack;

namespace Knodax {
namespace {

/** 断言原因非空且点名每一个期望 token。 */
template <typename Attributable, typename... Needles>
void requireNamed(const Attributable& attributable, Needles... needles) {
	CHECK_FALSE(attributable.reason.empty());
	const bool allNamed = (true && ... && (attributable.reason.find(std::string_view(needles))
		!= std::string::npos));
	CHECK_MESSAGE(allNamed, "reason must name every expected token; got: ",
		attributable.reason);
}

constexpr std::array<ShellModeCommand, 3> kAllShellCommands{{
	ShellModeCommand::StartPlaytest, ShellModeCommand::StopPlaytest,
	ShellModeCommand::ReturnToEditor,
}};

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：ModeStack 纯值规则
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("mode_stack：Editor 是唯一底层，底层不能弹，回编辑器幂等") {
	ModeStack stack;
	CHECK(stack.depth() == 1);
	CHECK(stack.top().mode == ControlMode::Editor);
	CHECK(stack.top().background == BackgroundPolicy::Paused);
	CHECK(stack.contains(ControlMode::Editor));
	CHECK_FALSE(stack.contains(ControlMode::Playtest));
	const ModeChange popped = stack.pop();
	CHECK_FALSE(popped.accepted);
	CHECK_FALSE(popped.reason.empty());
	CHECK(stack.depth() == 1); // 拒绝不动栈
	// 在基线回编辑器是幂等的
	CHECK(stack.returnToEditor().accepted);
	CHECK(stack.depth() == 1);
	CHECK(stack.top().mode == ControlMode::Editor);
}

TEST_CASE("mode_stack：Start/Stop/Return 与重复压栈、非法命令") {
	ModeStack stack;
	CHECK(stack.apply(ShellModeCommand::StartPlaytest).accepted);
	CHECK(stack.depth() == 2);
	CHECK(stack.top().mode == ControlMode::Playtest);
	// 已在试玩：重复 Start 拒绝且不动栈
	const ModeChange again = stack.apply(ShellModeCommand::StartPlaytest);
	CHECK_FALSE(again.accepted);
	CHECK_FALSE(again.reason.empty());
	CHECK(stack.depth() == 2);
	// 同模式直接 push 也拒绝
	const ModeChange duplicate = stack.push(ModeLayer{.mode = ControlMode::Playtest});
	CHECK_FALSE(duplicate.accepted);
	CHECK_FALSE(duplicate.reason.empty());
	// Stop 弹掉顶层试玩
	CHECK(stack.apply(ShellModeCommand::StopPlaytest).accepted);
	CHECK(stack.top().mode == ControlMode::Editor);
	CHECK(stack.depth() == 1);
	// 不在试玩时 Stop 拒绝（不是静默成功）
	const ModeChange stopAgain = stack.apply(ShellModeCommand::StopPlaytest);
	CHECK_FALSE(stopAgain.accepted);
	CHECK_FALSE(stopAgain.reason.empty());
	// Return 从试玩清回编辑器
	CHECK(stack.apply(ShellModeCommand::StartPlaytest).accepted);
	CHECK(stack.apply(ShellModeCommand::ReturnToEditor).accepted);
	CHECK(stack.depth() == 1);
	CHECK(stack.top().mode == ControlMode::Editor);
	// 幂等：已经基线也接受
	CHECK(stack.apply(ShellModeCommand::ReturnToEditor).accepted);
	CHECK(stack.depth() == 1);
	// 说明：`returnToEditor` 实现为清回底层，未来第三个模式的覆盖层会被一并清掉；
	// 今天 ControlMode 只有两档，造不出“Playtest 之上的覆盖层”这个现场，不硬造。
}

TEST_CASE("mode_stack：Continue 只是接口/数据，激活被拒绝且不静默当 Paused") {
	const ModeLayer layer{.mode = ControlMode::Playtest,
		.background = BackgroundPolicy::Continue};
	CHECK(layer.background == BackgroundPolicy::Continue); // 数据形态存在
	ModeStack stack;
	const ModeChange change = stack.push(layer);
	CHECK_FALSE(change.accepted);
	CHECK(change.reason.find("Continue") != std::string::npos);
	CHECK(stack.depth() == 1); // 没有被静默压成 Paused 收下
	CHECK(stack.top().mode == ControlMode::Editor);
	// 同层用 Paused 正常收
	CHECK(stack.push(ModeLayer{.mode = ControlMode::Playtest,
		.background = BackgroundPolicy::Paused}).accepted);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：外壳请求形状 + dispatcher 准入
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("mode_stack：外壳生命周期请求形状") {
	for (const ShellModeCommand command : kAllShellCommands) {
		const ControlRequest request = shellLifecycleRequest(command);
		CHECK(request.source == ControlSource::Shell);
		CHECK(request.target == ControlTarget::ModeLifecycle);
		CHECK(request.owner.mode == ControlMode::Editor);
		CHECK(request.owner.id == "editor.shell");
		CHECK(request.modeLifecycle);
		CHECK(request.continuity == ControlContinuity::Single);
		CHECK_FALSE(request.droppable);
		CHECK(request.channel == shellModeCommandName(command));
	}
	// 三条命令的通道互不相同（相同 = 互相遮挡/归因串台）
	for (size_t i = 0; i < kAllShellCommands.size(); ++i)
		for (size_t j = 0; j < i; ++j)
			CHECK(shellModeCommandName(kAllShellCommands[i])
				!= shellModeCommandName(kAllShellCommands[j]));
}

TEST_CASE("mode_stack：试玩模式下外壳生命周期 Accept（逃生口），普通来源仍被拒") {
	ControlDispatcher playtest(ControlMode::Playtest);
	playtest.beginFrame();
	// 外壳逃生命令：owner 属 Editor、当前模式是 Playtest，仍必须放行
	const auto allowed = playtest.dispatch(
		shellLifecycleRequest(ShellModeCommand::ReturnToEditor), 1);
	REQUIRE(allowed.has_value());
	CHECK(allowed->decision().accepted());
	CHECK(allowed->decision().route == ControlTarget::ModeLifecycle);

	// 普通来源 + owner 不属于当前模式 → 第零层一致性拒绝
	ControlRequest editorLifecycle = shellLifecycleRequest(ShellModeCommand::StopPlaytest);
	editorLifecycle.source = ControlSource::EditorControl;
	editorLifecycle.owner = ControlOwner{ControlMode::Editor, "editor.tool"};
	const auto mismatched = playtest.dispatch(editorLifecycle, 2);
	REQUIRE_FALSE(mismatched.has_value());
	CHECK(mismatched.error().cause == ControlCause::ModeGate);
	requireNamed(mismatched.error(), "editor.tool", "Editor", "Playtest");

	// 普通来源 + owner 属当前模式 → 仍不许发生命周期（只有外壳能）
	ControlRequest sameModeLifecycle = editorLifecycle;
	sameModeLifecycle.owner = ControlOwner{ControlMode::Playtest, "editor.tool"};
	const auto onlyShell = playtest.dispatch(sameModeLifecycle, 3);
	REQUIRE_FALSE(onlyShell.has_value());
	CHECK(onlyShell.error().cause == ControlCause::ModeGate);
	requireNamed(onlyShell.error(), "shell", "EditorControl");

	// 外壳来源做普通控制 → 拒绝（两道都算：owner 一致性 / Shell 只能做生命周期）
	ControlRequest shellCamera = shellLifecycleRequest(ShellModeCommand::ReturnToEditor);
	shellCamera.target = ControlTarget::CameraView;
	const auto wrongOwnerTarget = playtest.dispatch(shellCamera, 4);
	REQUIRE_FALSE(wrongOwnerTarget.has_value());
	CHECK(wrongOwnerTarget.error().cause == ControlCause::ModeGate);
	requireNamed(wrongOwnerTarget.error(), "editor.shell", "Editor", "Playtest");
	// 同模式 owner 形态才走到“Shell 只能做生命周期”这条规则，原因点名目标
	shellCamera.owner = ControlOwner{ControlMode::Playtest, "editor.shell"};
	const auto wrongTarget = playtest.dispatch(shellCamera, 5);
	REQUIRE_FALSE(wrongTarget.has_value());
	CHECK(wrongTarget.error().cause == ControlCause::ModeGate);
	requireNamed(wrongTarget.error(), "shell", "CameraView");

	// 外壳生命周期但没标 modeLifecycle → 拒绝
	ControlRequest unflagged = shellLifecycleRequest(ShellModeCommand::StartPlaytest);
	unflagged.modeLifecycle = false;
	const auto refused = playtest.dispatch(unflagged, 6);
	REQUIRE_FALSE(refused.has_value());
	CHECK(refused.error().cause == ControlCause::ModeGate);
	requireNamed(refused.error(), "modeLifecycle");

	// 编辑器模式下同样放行（模式门不是只对试玩开的后门）
	ControlDispatcher editor(ControlMode::Editor);
	editor.beginFrame();
	CHECK(editor.dispatch(shellLifecycleRequest(ShellModeCommand::StartPlaytest), 7)
		.has_value());
}

TEST_CASE("mode_stack：外壳命令的可用性、拒绝码与退出试玩标记（纯逻辑）") {
	ModeStack stack;
	// ① 没有已装载的 play 控制器：Start 拒绝并点名，栈不动。
	{
		const ShellModeOutcome outcome = applyShellMode(stack, ShellModeCommand::StartPlaytest,
			/*playAvailable=*/false);
		CHECK_FALSE(outcome.accepted);
		CHECK_FALSE(outcome.modeChanged);
		CHECK_FALSE(outcome.resetPlayScript);
		CHECK(outcome.code == "mode.play_not_loaded");
		CHECK(outcome.detail.find("PlayScript") != std::string::npos);
		CHECK(stack.top().mode == ControlMode::Editor);
		CHECK(stack.depth() == 1);
	}
	// ② 可用：进入试玩；此时不重置（刚开始跑）。
	{
		const ShellModeOutcome outcome = applyShellMode(stack, ShellModeCommand::StartPlaytest,
			/*playAvailable=*/true);
		CHECK(outcome.accepted);
		CHECK(outcome.modeChanged);
		CHECK_FALSE(outcome.resetPlayScript);
		CHECK(outcome.code == "mode.playtest_started");
		CHECK(stack.top().mode == ControlMode::Playtest);
		CHECK(stack.depth() == 2);
	}
	// ③ 已在试玩：重复 Start 被栈拒绝（可用性不改变这条）。
	{
		const ShellModeOutcome outcome = applyShellMode(stack, ShellModeCommand::StartPlaytest,
			/*playAvailable=*/true);
		CHECK_FALSE(outcome.accepted);
		CHECK_FALSE(outcome.modeChanged);
		CHECK(outcome.code == "mode.rejected");
		CHECK(stack.depth() == 2);
	}
	// ④ Stop：回到编辑器，并要求丢弃 play 运行态。
	{
		const ShellModeOutcome outcome = applyShellMode(stack, ShellModeCommand::StopPlaytest,
			/*playAvailable=*/true);
		CHECK(outcome.accepted);
		CHECK(outcome.modeChanged);
		CHECK(outcome.resetPlayScript);
		CHECK(outcome.code == "mode.playtest_stopped");
		CHECK(stack.top().mode == ControlMode::Editor);
	}
	// ⑤ 不在试玩时 Stop：拒绝，不设重置标记。
	{
		const ShellModeOutcome outcome = applyShellMode(stack, ShellModeCommand::StopPlaytest,
			/*playAvailable=*/true);
		CHECK_FALSE(outcome.accepted);
		CHECK_FALSE(outcome.resetPlayScript);
		CHECK(outcome.code == "mode.rejected");
	}
	// ⑥ Return 从试玩清回编辑器：同样丢弃运行态。
	CHECK(applyShellMode(stack, ShellModeCommand::StartPlaytest, true).accepted);
	{
		const ShellModeOutcome outcome = applyShellMode(stack, ShellModeCommand::ReturnToEditor,
			/*playAvailable=*/true);
		CHECK(outcome.accepted);
		CHECK(outcome.modeChanged);
		CHECK(outcome.resetPlayScript);
		CHECK(outcome.code == "mode.returned_to_editor");
		CHECK(stack.top().mode == ControlMode::Editor);
		CHECK(stack.depth() == 1);
	}
	// ⑦ 基线 Return 幂等：接受但既不切模式也不重置。
	{
		const ShellModeOutcome outcome = applyShellMode(stack, ShellModeCommand::ReturnToEditor,
			/*playAvailable=*/true);
		CHECK(outcome.accepted);
		CHECK_FALSE(outcome.modeChanged);
		CHECK_FALSE(outcome.resetPlayScript);
		CHECK(outcome.detail.find("already") != std::string::npos);
	}
}

TEST_CASE("mode_stack：模式谓词（编辑器交互只在 Editor，play 控制器只在 Playtest）") {
	CHECK(editorInteractionActive(ControlMode::Editor));
	CHECK_FALSE(editorInteractionActive(ControlMode::Playtest));
	CHECK(playControllerActive(ControlMode::Playtest));
	CHECK_FALSE(playControllerActive(ControlMode::Editor));
}

}  // namespace Knodax
