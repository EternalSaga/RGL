module;
#include <doctest/doctest.h>
export module test_control_dispatch;

import kdxstd;
import control_dispatch;

/**
 * 控制裁决内核契约（被测 = kdx/base/input/control_dispatch.cppm + _impl.cppm，纯 CPU 零设备）。
 *
 * 设计稿 = docs/控制入口与编辑器协议_设计.md §1.1 的三层裁决与 §4.2 的命令/处置语义：
 * 同域高优先级遮挡低优先级连续量时后者 Drop 且原因可读；命令/边沿永远不会被 Drop
 *（只能 Accept/Refuse）；两个 owner 抢同一动作 Refuse；没有凭据的 lane 提交编译期不过。
 *
 * 变异红线（改哪一行会红，逐条自证）：
 *  M1  删掉试玩模式的编辑器写控制门（modeGate 第一个分支）→ 模式门用例的 Playtest 半边红
 *  M2  删掉编辑器模式的 GameDesign 门 → 模式门用例的 Editor 反向半边红
 *  M3  kSourceRanks 里 EditorControl 与 Sdl3Viewport 同值 → 编辑器遮挡相机用例红
 *  M4  kSourceRanks 里 ImGuiOverlay 与 WxPanel 同值 → ImGui > wx 用例红
 *  M5  mustDeliver 去掉「边沿」子句 → 按下沿用例红；去掉「命令」子句 → 畸形命令用例红
 *      （两个子句各自承重：只删命令子句时，原来那条 Single 命令仍被边沿子句兜住而全绿，
 *       补了「Level + 误填 droppable」的命令用例之后才红）
 *  M6  findOccupancy 只按 channel、不比 target → 跨域不比较用例红
 *  M7  priorityGate 只比 authority、忽略 importance → 域内重要度用例红
 *  M8  priorityGate 不查 coalesce 表（永远 Accept）→ 合并 revision 用例红
 *  M9  claim 不比较 owner（任意两个 owner 都放行）→ owner 冲突用例红
 *  M10 record 不累加统计 → 统计用例红
 *  M11 Routed 构造函数放成 public → 本文件编译失败（requires 判据）；
 *      Routed 构造时拷贝 payload 而不是移动 → 移动不拷贝用例红
 *  M12 setMode 不清 occupancy/coalesce → 切模式清瞬时占用用例红
 *  M13 beginFrame 不清 coalesce → 合并用例的跨帧半边红
 *  M14 ownerModeGate 删掉（不比 owner.mode）→ owner 模式一致性用例红
 *      （尤其是 modeLifecycle 也不能绕过那条）
 */

namespace Knodax {
namespace {

constexpr ControlOwner kEditorTool{ControlMode::Editor, "editor.tool"};
constexpr ControlOwner kEditorGizmo{ControlMode::Editor, "editor.gizmo"};
constexpr ControlOwner kSdlCamera{ControlMode::Editor, "camera.sdl"};
constexpr ControlOwner kWxPanel{ControlMode::Editor, "wx.panel"};
constexpr ControlOwner kImGui{ControlMode::Editor, "imgui.debug"};
constexpr ControlOwner kGame{ControlMode::Playtest, "field.play"};
// 同一个实例在试玩模式下的归属：owner.mode 必须等于 dispatcher 当前模式，
// 所以要测「试玩里的某条控制」时不能用 Editor 模式的 owner 常量。
constexpr ControlOwner kEditorToolPlaytest{ControlMode::Playtest, "editor.tool"};
constexpr ControlOwner kSdlCameraPlaytest{ControlMode::Playtest, "camera.sdl"};
constexpr ControlOwner kWxPanelPlaytest{ControlMode::Playtest, "wx.panel"};
// 编辑器模式下被声明为 Editor 的“游戏预览”控制器：用来隔离来源门（GameDesign）本身。
constexpr ControlOwner kGamePreview{ControlMode::Editor, "field.preview"};

/** 一条请求元数据；默认 = 可丢弃的按住量（连续量的常见形态）。 */
ControlRequest makeRequest(ControlSource source, ControlTarget target, ControlOwner owner,
	std::string_view channel, ControlContinuity continuity, bool droppable, int importance = 0,
	std::optional<std::string_view> coalesceKey = std::nullopt) {
	ControlRequest request;
	request.source = source;
	request.target = target;
	request.owner = owner;
	request.channel = channel;
	request.continuity = continuity;
	request.droppable = droppable;
	request.importance = importance;
	request.coalesceKey = coalesceKey;
	return request;
}

/** 断言原因非空且点名每一个期望 token（ControlDecision / ClaimResult 共用）。 */
template <typename Attributable, typename... Needles>
void requireNamed(const Attributable& attributable, Needles... needles) {
	CHECK_FALSE(attributable.reason.empty());
	const bool allNamed = (true && ... && (attributable.reason.find(std::string_view(needles))
		!= std::string::npos));
	CHECK_MESSAGE(allNamed, "reason must name every expected token; got: ",
		attributable.reason);
}

/** lane 的提交入口：只收凭据。 */
struct IntLane {
	int total = 0;
	void submit(Routed<int> routed) { total += routed.payload(); }
};

/** 拷贝计数探针：payload 必须移动进来，不能拷贝。 */
struct MoveTrap {
	static inline int copies = 0;
	int value = 0;
	explicit MoveTrap(int v) : value(v) {}
	MoveTrap(const MoveTrap& other) : value(other.value) { ++copies; }
	MoveTrap(MoveTrap&&) noexcept = default;
	MoveTrap& operator=(const MoveTrap&) = default;
	MoveTrap& operator=(MoveTrap&&) noexcept = default;
};

struct TrapLane {
	int total = 0;
	void submit(Routed<MoveTrap> routed) { total += routed.payload().value; }
};

// 编译期探针：standalone 的 `requires { 具体类型{}; }` 在非模板上下文是硬错误
//（不是 false），必须把判据放进模板参数里才得到 SFINAE 语义。
template <typename T>
concept DefaultConstructible = requires { T{}; };
template <typename T>
concept RawConstructible = requires(T value) { T{value}; };
template <typename T>
concept CopyConstructible = requires(T& value) { T{value}; };
template <typename T>
concept MoveConstructible = requires(T&& value) { T{std::move(value)}; };
template <typename Lane, typename Credential>
concept AcceptsCredential = requires(Lane& lane, Credential credential) {
	lane.submit(std::move(credential));
};
template <typename Lane, typename Raw>
concept AcceptsRaw = requires(Lane& lane, Raw raw) { lane.submit(raw); };
template <typename Credential>
concept IssuableWithoutSeal = requires(int value, ControlDecision decision) {
	Credential::issue(value, decision, {});
};

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：模式门（权限，不是优先级）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("control_dispatch：模式门是权限不是优先级（试玩 Refuse 编辑器写控制，编辑器模式反向 Accept）") {
	ControlDispatcher playtest(ControlMode::Playtest);
	playtest.beginFrame();
	// 第零层：别的模式的 owner 在当前模式一律拒绝（本用例只在模式门上断言 Refuse）
	const ControlRequest orbitFromEditor = makeRequest(ControlSource::EditorControl,
		ControlTarget::CameraView, kEditorTool, "camera.orbit", ControlContinuity::Level, true);
	const auto wrongOwner = playtest.dispatch(orbitFromEditor, 1);
	REQUIRE_FALSE(wrongOwner.has_value());
	CHECK(wrongOwner.error().cause == ControlCause::ModeGate);
	requireNamed(wrongOwner.error(), "Playtest", "Editor", "editor.tool");

	// 同模式 owner 的编辑器写控制：被模式门拒绝（Refuse，不是伪装成 Drop）
	const ControlRequest orbit = makeRequest(ControlSource::EditorControl, ControlTarget::CameraView,
		kEditorToolPlaytest, "camera.orbit", ControlContinuity::Level, true);
	const auto blocked = playtest.dispatch(orbit, 2);
	REQUIRE_FALSE(blocked.has_value());
	CHECK(blocked.error().disposition == ControlDisposition::Refuse);
	CHECK(blocked.error().disposition != ControlDisposition::Drop); // 不是伪装成 Drop
	CHECK(blocked.error().cause == ControlCause::ModeGate);
	CHECK(blocked.error().route == ControlTarget::CameraView);
	requireNamed(blocked.error(), "Playtest", "editor.tool", "EditorControl");

	// 外壳逃生命令（停止试玩）：Shell 来源 + ModeLifecycle 目标，试玩模式里也放行
	ControlRequest stop = makeRequest(ControlSource::Shell, ControlTarget::ModeLifecycle,
		ControlOwner{ControlMode::Editor, "editor.shell"}, "mode.stop_playtest",
		ControlContinuity::Single, false);
	stop.modeLifecycle = true;
	const auto allowed = playtest.dispatch(stop, 3);
	REQUIRE(allowed.has_value());
	CHECK(allowed->decision().disposition == ControlDisposition::Accept);
	// 但普通来源标 modeLifecycle 不能绕过 owner/模式一致性
	ControlRequest stopFromEditor = stop;
	stopFromEditor.source = ControlSource::EditorControl;
	stopFromEditor.target = ControlTarget::EditCommand;
	stopFromEditor.owner = kEditorTool;
	CHECK_FALSE(playtest.dispatch(stopFromEditor, 4).has_value());
	// 普通来源即使 owner 属当前模式，也不能发生命周期请求（只有外壳能）
	ControlRequest sameModeLifecycle = stop;
	sameModeLifecycle.source = ControlSource::EditorControl;
	sameModeLifecycle.owner = kEditorToolPlaytest;
	const auto notShell = playtest.dispatch(sameModeLifecycle, 5);
	REQUIRE_FALSE(notShell.has_value());
	requireNamed(notShell.error(), "shell", "EditorControl");

	// 反向：编辑器模式下同一请求被接受
	ControlDispatcher editor(ControlMode::Editor);
	editor.beginFrame();
	CHECK(editor.dispatch(orbitFromEditor, 5).has_value());

	// 反向另半边：编辑器模式不激活试玩游戏设计控制器（owner 属 Editor 才走到来源门）
	const ControlRequest gamePreview = makeRequest(ControlSource::GameDesign,
		ControlTarget::InputAction, kGamePreview, "field.move", ControlContinuity::Level, true);
	const auto notActive = editor.dispatch(gamePreview, 6);
	REQUIRE_FALSE(notActive.has_value());
	CHECK(notActive.error().cause == ControlCause::ModeGate);
	requireNamed(notActive.error(), "Editor", "field.preview");
	// 同一来源在试玩模式、试玩 owner 下被接受
	const ControlRequest game = makeRequest(ControlSource::GameDesign, ControlTarget::InputAction,
		kGame, "field.move", ControlContinuity::Level, true);
	CHECK(playtest.dispatch(game, 7).has_value());
}

TEST_CASE("control_dispatch：owner 的模式必须等于当前模式（modeLifecycle 也不例外）") {
	// 正向：同模式 owner 正常（试玩的游戏控制器）
	ControlDispatcher playtest(ControlMode::Playtest);
	playtest.beginFrame();
	const ControlRequest gameMove = makeRequest(ControlSource::GameDesign,
		ControlTarget::InputAction, kGame, "field.move", ControlContinuity::Level, true);
	CHECK(playtest.dispatch(gameMove, 1).has_value());

	// 反向：Editor owner 在 Playtest 提交被拒（用非编辑写的目标，隔离出一致性这一条）
	const ControlRequest editorOwnerInPlaytest = makeRequest(ControlSource::WxPanel,
		ControlTarget::RenderParam, kEditorTool, "param.fov", ControlContinuity::Level, true);
	const auto blocked = playtest.dispatch(editorOwnerInPlaytest, 2);
	REQUIRE_FALSE(blocked.has_value());
	CHECK(blocked.error().disposition == ControlDisposition::Refuse);
	CHECK(blocked.error().cause == ControlCause::ModeGate);
	requireNamed(blocked.error(), "editor.tool", "Editor", "Playtest");

	// modeLifecycle 也不能绕过一致性：生命周期命令仍必须属于当前模式 owner
	ControlRequest lifecycle = makeRequest(ControlSource::EditorControl,
		ControlTarget::EditCommand, kEditorTool, "session.save", ControlContinuity::Single, false);
	lifecycle.modeLifecycle = true;
	const auto lifecycleBlocked = playtest.dispatch(lifecycle, 3);
	REQUIRE_FALSE(lifecycleBlocked.has_value());
	CHECK(lifecycleBlocked.error().cause == ControlCause::ModeGate);
	requireNamed(lifecycleBlocked.error(), "editor.tool", "Editor", "Playtest", "modeLifecycle");
	// 正向另一半：同模式 owner 的生命周期命令放行
	ControlRequest lifecycleOk = lifecycle;
	lifecycleOk.owner = kEditorToolPlaytest;
	const auto lifecycleAllowed = playtest.dispatch(lifecycleOk, 4);
	REQUIRE(lifecycleAllowed.has_value());
	CHECK(lifecycleAllowed->decision().accepted());

	// 反向：Playtest owner 在 Editor 提交被拒
	ControlDispatcher editor(ControlMode::Editor);
	editor.beginFrame();
	const ControlRequest playOwnerInEditor = makeRequest(ControlSource::Sdl3Viewport,
		ControlTarget::InputAction, kGame, "field.move", ControlContinuity::Level, true);
	const auto blockedReverse = editor.dispatch(playOwnerInEditor, 5);
	REQUIRE_FALSE(blockedReverse.has_value());
	CHECK(blockedReverse.error().cause == ControlCause::ModeGate);
	requireNamed(blockedReverse.error(), "field.play", "Playtest", "Editor");
	// 正向：Editor owner 在 Editor 正常
	const ControlRequest cameraPan = makeRequest(ControlSource::Sdl3Viewport,
		ControlTarget::InputAction, kSdlCamera, "camera.pan", ControlContinuity::Level, true);
	CHECK(editor.dispatch(cameraPan, 6).has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：来源权威（同一模式内）
// ═══════════════════════════════════════════════════════════════════════════
TEST_CASE("control_dispatch：编辑器控制遮挡 SDL3 相机连续量（Drop + 原因），无占用时相机照常 Accept") {
	ControlDispatcher dispatcher(ControlMode::Editor);
	dispatcher.beginFrame();
	const ControlRequest editorOrbit = makeRequest(ControlSource::EditorControl,
		ControlTarget::CameraView, kEditorTool, "camera.orbit", ControlContinuity::Impulse, true,
		/*importance*/ -100);
	const ControlRequest cameraOrbit = makeRequest(ControlSource::Sdl3Viewport,
		ControlTarget::CameraView, kSdlCamera, "camera.orbit", ControlContinuity::Impulse, true,
		/*importance*/ 1000);
	REQUIRE(dispatcher.dispatch(editorOrbit, 1).has_value());
	const auto blocked = dispatcher.dispatch(cameraOrbit, 2);
	REQUIRE_FALSE(blocked.has_value());
	CHECK(blocked.error().disposition == ControlDisposition::Drop);
	CHECK(blocked.error().cause == ControlCause::SourceAuthority);
	CHECK(blocked.error().route == ControlTarget::CameraView);
	// 重要度 1000 也翻不过来源层（先权威后重要度）
	requireNamed(blocked.error(), "editor.tool", "camera.sdl", "authority");

	// 反向：新帧里没有编辑器占用 → 相机照常 Accept
	dispatcher.beginFrame();
	CHECK(dispatcher.dispatch(cameraOrbit, 3).has_value());

	// 切模式清掉瞬时占用：编辑器控制的占用不会带进试玩模式
	dispatcher.beginFrame();
	REQUIRE(dispatcher.dispatch(editorOrbit, 4).has_value());
	dispatcher.setMode(ControlMode::Playtest);
	const ControlRequest cameraOrbitPlaytest = makeRequest(ControlSource::Sdl3Viewport,
		ControlTarget::CameraView, kSdlCameraPlaytest, "camera.orbit", ControlContinuity::Impulse,
		true, /*importance*/ 1000);
	CHECK(dispatcher.dispatch(cameraOrbitPlaytest, 5).has_value());
	dispatcher.setMode(ControlMode::Editor);
}

TEST_CASE("control_dispatch：UI 来源 ImGui > wx，试玩模式游戏设计控制 > ImGui 调试") {
	ControlDispatcher editor(ControlMode::Editor);
	editor.beginFrame();
	const ControlRequest imguiOverlay = makeRequest(ControlSource::ImGuiOverlay,
		ControlTarget::Overlay, kImGui, "overlay.gizmo", ControlContinuity::Level, true);
	const ControlRequest wxOverlay = makeRequest(ControlSource::WxPanel, ControlTarget::Overlay,
		kWxPanel, "overlay.gizmo", ControlContinuity::Level, true);
	REQUIRE(editor.dispatch(imguiOverlay, 1).has_value());
	const auto wxLoses = editor.dispatch(wxOverlay, 2);
	REQUIRE_FALSE(wxLoses.has_value());
	CHECK(wxLoses.error().disposition == ControlDisposition::Drop);
	CHECK(wxLoses.error().cause == ControlCause::SourceAuthority);
	requireNamed(wxLoses.error(), "imgui.debug", "wx.panel");

	// wx 命令在冲突下只能 Refuse（命令绝不 Drop）
	editor.beginFrame();
	const ControlRequest imguiCommand = makeRequest(ControlSource::ImGuiOverlay,
		ControlTarget::EditCommand, kImGui, "edit.undo", ControlContinuity::Single, false);
	const ControlRequest wxCommand = makeRequest(ControlSource::WxPanel,
		ControlTarget::EditCommand, kWxPanel, "edit.undo", ControlContinuity::Single, false);
	REQUIRE(editor.dispatch(imguiCommand, 3).has_value());
	const auto commandLoses = editor.dispatch(wxCommand, 4);
	REQUIRE_FALSE(commandLoses.has_value());
	CHECK(commandLoses.error().disposition == ControlDisposition::Refuse);
	requireNamed(commandLoses.error(), "wx.panel", "imgui.debug", "non-droppable");

	// 试玩模式：游戏设计控制压过 ImGui 调试
	ControlDispatcher playtest(ControlMode::Playtest);
	playtest.beginFrame();
	const ControlRequest gameHud = makeRequest(ControlSource::GameDesign, ControlTarget::Overlay,
		kGame, "hud.focus", ControlContinuity::Level, true);
	const ControlRequest debugHud = makeRequest(ControlSource::ImGuiOverlay, ControlTarget::Overlay,
		ControlOwner{ControlMode::Playtest, "imgui.debug"}, "hud.focus", ControlContinuity::Level,
		true);
	REQUIRE(playtest.dispatch(gameHud, 5).has_value());
	const auto debugLoses = playtest.dispatch(debugHud, 6);
	REQUIRE_FALSE(debugLoses.has_value());
	CHECK(debugLoses.error().disposition == ControlDisposition::Drop);
	CHECK(debugLoses.error().cause == ControlCause::SourceAuthority);
	requireNamed(debugLoses.error(), "field.play", "imgui.debug");

	// 反向：ImGui 先到也压不住后到的游戏设计控制（权威更高，不是先到先得）
	playtest.beginFrame();
	REQUIRE(playtest.dispatch(debugHud, 7).has_value());
	CHECK(playtest.dispatch(gameHud, 8).has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：目标域内重要度 / 合并
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("control_dispatch：域内重要度只比同域，跨域永不比较") {
	ControlDispatcher dispatcher(ControlMode::Editor);
	dispatcher.beginFrame();
	const ControlRequest highPan = makeRequest(ControlSource::Sdl3Viewport,
		ControlTarget::CameraView, kSdlCamera, "camera.pan", ControlContinuity::Level, true, 9);
	const ControlRequest lowPan = makeRequest(ControlSource::Sdl3Viewport,
		ControlTarget::CameraView, kSdlCamera, "camera.pan", ControlContinuity::Level, true, 3);
	REQUIRE(dispatcher.dispatch(highPan, 1).has_value());
	const auto lowLoses = dispatcher.dispatch(lowPan, 2);
	REQUIRE_FALSE(lowLoses.has_value());
	CHECK(lowLoses.error().disposition == ControlDisposition::Drop);
	CHECK(lowLoses.error().cause == ControlCause::DomainImportance);
	requireNamed(lowLoses.error(), "importance", "9", "3");

	// 跨域：同一 channel 名、不同目标域，各有各的占用表（不拿全局数字比大小）
	dispatcher.beginFrame();
	const ControlRequest cameraHigh = makeRequest(ControlSource::Sdl3Viewport,
		ControlTarget::CameraView, kSdlCamera, "shared.channel", ControlContinuity::Level, true, 9);
	const ControlRequest paramLow = makeRequest(ControlSource::Sdl3Viewport,
		ControlTarget::RenderParam, kSdlCamera, "shared.channel", ControlContinuity::Level, true, 0);
	REQUIRE(dispatcher.dispatch(cameraHigh, 3).has_value());
	CHECK(dispatcher.dispatch(paramLow, 4).has_value());
}

TEST_CASE("control_dispatch：同帧同 coalesceKey 只保留最新 revision，跨帧重置") {
	ControlDispatcher dispatcher(ControlMode::Editor);
	dispatcher.beginFrame();
	const ControlRequest drag = makeRequest(ControlSource::WxPanel, ControlTarget::RenderParam,
		kWxPanel, "param.fov", ControlContinuity::Impulse, true, 0, "fov.drag");
	const auto first = dispatcher.dispatch(drag, 1);
	REQUIRE(first.has_value());
	const uint64_t r1 = first->decision().revision;
	CHECK(r1 > 0);
	CHECK(first->decision().disposition == ControlDisposition::Accept);
	CHECK(dispatcher.coalesceRevision("fov.drag") == r1);

	const auto second = dispatcher.dispatch(drag, 2);
	REQUIRE(second.has_value());
	const uint64_t r2 = second->decision().revision;
	CHECK(r2 > r1);
	CHECK(second->decision().disposition == ControlDisposition::Coalesce);
	CHECK(second->decision().cause == ControlCause::Coalesce);
	CHECK(dispatcher.coalesceRevision("fov.drag") == r2); // 只记最新
	requireNamed(second->decision(), "fov.drag", std::to_string(r2));

	// 另一个键独立记账，不被别的键推进
	const ControlRequest otherDrag = makeRequest(ControlSource::WxPanel,
		ControlTarget::RenderParam, kWxPanel, "param.exposure", ControlContinuity::Impulse, true, 0,
		"exposure.drag");
	const auto third = dispatcher.dispatch(otherDrag, 3);
	REQUIRE(third.has_value());
	CHECK(third->decision().disposition == ControlDisposition::Accept);
	CHECK(dispatcher.coalesceRevision("exposure.drag") == third->decision().revision);
	CHECK(dispatcher.coalesceRevision("fov.drag") == r2);

	// 跨帧：本帧状态清零，同键重新从 Accept 开始（revision 全局单调、不回绕重用）
	dispatcher.beginFrame();
	CHECK(dispatcher.coalesceRevision("fov.drag") == 0);
	const auto nextFrame = dispatcher.dispatch(drag, 4);
	REQUIRE(nextFrame.has_value());
	CHECK(nextFrame->decision().disposition == ControlDisposition::Accept);
	CHECK(nextFrame->decision().revision > r2);

	// 命令即使带 coalesceKey 也不合并（不可丢弃请求不参与同帧覆盖）
	const ControlRequest command = makeRequest(ControlSource::WxPanel, ControlTarget::EditCommand,
		kWxPanel, "edit.redo", ControlContinuity::Single, false, 0, "cmd.key");
	dispatcher.beginFrame();
	const auto c1 = dispatcher.dispatch(command, 5);
	const auto c2 = dispatcher.dispatch(command, 6);
	REQUIRE(c1.has_value());
	REQUIRE(c2.has_value());
	CHECK(c2->decision().disposition == ControlDisposition::Accept);
	CHECK(dispatcher.coalesceRevision("cmd.key") == 0);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：不可丢弃请求（命令 / 按下沿）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("control_dispatch：命令与按下沿输掉优先级时只能 Refuse，绝不 Drop") {
	ControlDispatcher dispatcher(ControlMode::Editor);
	dispatcher.beginFrame();
	// 阳性锚点：同域同通道的**连续量**在同样遮挡下是 Drop（证明下面不是“没有冲突”）
	const ControlRequest imguiLevel = makeRequest(ControlSource::ImGuiOverlay,
		ControlTarget::CameraView, kImGui, "camera.orbit", ControlContinuity::Level, true);
	REQUIRE(dispatcher.dispatch(imguiLevel, 1).has_value());
	const ControlRequest wxLevel = makeRequest(ControlSource::WxPanel, ControlTarget::CameraView,
		kWxPanel, "camera.orbit", ControlContinuity::Level, true);
	const auto levelLoses = dispatcher.dispatch(wxLevel, 2);
	REQUIRE_FALSE(levelLoses.has_value());
	CHECK(levelLoses.error().disposition == ControlDisposition::Drop);

	// 按下沿（Single，droppable 误填 true 也一样）：同一冲突下只能 Refuse
	const ControlRequest wxEdge = makeRequest(ControlSource::WxPanel, ControlTarget::CameraView,
		kWxPanel, "camera.orbit", ControlContinuity::Single, true);
	const auto edgeLoses = dispatcher.dispatch(wxEdge, 3);
	REQUIRE_FALSE(edgeLoses.has_value());
	CHECK(edgeLoses.error().disposition == ControlDisposition::Refuse);
	requireNamed(edgeLoses.error(), "wx.panel", "imgui.debug", "non-droppable");

	// 命令：即使调用方误填 droppable = true，也只能 Refuse
	const ControlRequest imguiCommand = makeRequest(ControlSource::ImGuiOverlay,
		ControlTarget::EditCommand, kImGui, "edit.undo", ControlContinuity::Single, false);
	REQUIRE(dispatcher.dispatch(imguiCommand, 4).has_value());
	const ControlRequest wxCommand = makeRequest(ControlSource::WxPanel, ControlTarget::EditCommand,
		kWxPanel, "edit.undo", ControlContinuity::Single, /*droppable 误填*/ true);
	const auto commandLoses = dispatcher.dispatch(wxCommand, 5);
	REQUIRE_FALSE(commandLoses.has_value());
	CHECK(commandLoses.error().disposition == ControlDisposition::Refuse);
	requireNamed(commandLoses.error(), "wx.panel", "imgui.debug", "EditCommand");

	// 命令语义的另一半边：droppable 误填 true 且 continuity = Level（边沿那一半不成立）时，
	// 仍然只能 Refuse —— 这一条让 mustDeliver 的 orderedCommand 子句单独承重。
	const ControlRequest weirdCommand = makeRequest(ControlSource::WxPanel,
		ControlTarget::EditCommand, kWxPanel, "edit.undo", ControlContinuity::Level, true);
	const auto weirdLoses = dispatcher.dispatch(weirdCommand, 6);
	REQUIRE_FALSE(weirdLoses.has_value());
	CHECK(weirdLoses.error().disposition == ControlDisposition::Refuse);
	requireNamed(weirdLoses.error(), "EditCommand", "non-droppable");

	// 反向：没有遮挡时命令照常 Accept
	ControlDispatcher fresh(ControlMode::Editor);
	fresh.beginFrame();
	CHECK(fresh.dispatch(wxCommand, 6).has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：owner 表
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("control_dispatch：owner 冲突同模式 Refuse 点名双方，不同模式/同 owner 不误报") {
	ControlDispatcher dispatcher(ControlMode::Editor);
	dispatcher.beginFrame();
	// 阳性锚点：首次声明接受
	CHECK(dispatcher.claim(kEditorTool, "field.move").accepted);
	// 同 owner 重复 = 幂等
	CHECK(dispatcher.claim(kEditorTool, "field.move").accepted);
	// 同模式第二个 owner = 拒绝并点名双方
	const ClaimResult conflict = dispatcher.claim(kEditorGizmo, "field.move");
	CHECK_FALSE(conflict.accepted);
	requireNamed(conflict, "field.move", "editor.tool", "editor.gizmo");
	// 不同模式不冲突；不同通道不冲突
	CHECK(dispatcher.claim(kGame, "field.move").accepted);
	CHECK(dispatcher.claim(kEditorGizmo, "field.look").accepted);

	// owner 表被路由消费：编辑器模式下 gizmo 对 tool 已声明的通道提交被拒
	const ControlRequest gizmoMove = makeRequest(ControlSource::EditorControl,
		ControlTarget::InputAction, kEditorGizmo, "field.move", ControlContinuity::Level, true);
	const auto refused = dispatcher.dispatch(gizmoMove, 1);
	REQUIRE_FALSE(refused.has_value());
	CHECK(refused.error().cause == ControlCause::OwnerConflict);
	requireNamed(refused.error(), "editor.tool", "editor.gizmo");
	// 反向：声明者自己提交不受影响
	const ControlRequest toolMove = makeRequest(ControlSource::EditorControl,
		ControlTarget::InputAction, kEditorTool, "field.move", ControlContinuity::Level, true);
	CHECK(dispatcher.dispatch(toolMove, 2).has_value());
	// 不同模式：切到试玩后 field.play 的声明生效
	dispatcher.setMode(ControlMode::Playtest);
	const ControlRequest playMove = makeRequest(ControlSource::GameDesign,
		ControlTarget::InputAction, kGame, "field.move", ControlContinuity::Level, true);
	CHECK(dispatcher.dispatch(playMove, 3).has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 6：Routed<T> 凭据
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("control_dispatch：Routed<T> 凭据不可伪造，payload 只移动不拷贝") {
	// 编译期判据：默认构造 / 裸值构造 / 拷贝构造都不成立，移动构造成立
	static_assert(!DefaultConstructible<Routed<int>>);
	static_assert(!RawConstructible<Routed<int>>);
	static_assert(!CopyConstructible<Routed<int>>);
	static_assert(MoveConstructible<Routed<int>>);
	// 签发入口没有印章调不通（印章是 dispatcher 的私有类型）
	static_assert(!IssuableWithoutSeal<Routed<int>>);
	// lane 入口只接受凭据：裸 int 递不进去
	static_assert(AcceptsCredential<IntLane, Routed<int>>);
	static_assert(!AcceptsRaw<IntLane, int>);

	ControlDispatcher dispatcher(ControlMode::Editor);
	dispatcher.beginFrame();
	const ControlRequest orbit = makeRequest(ControlSource::EditorControl,
		ControlTarget::CameraView, kEditorTool, "camera.orbit", ControlContinuity::Level, true);
	auto routed = dispatcher.dispatch(orbit, 7);
	REQUIRE(routed.has_value());
	CHECK(routed->decision().accepted());
	CHECK(routed->decision().route == ControlTarget::CameraView);
	IntLane lane;
	lane.submit(std::move(*routed));
	CHECK(lane.total == 7);

	// 移动不拷贝：拷贝计数在整条链（dispatch → Routed → lane）上保持 0
	MoveTrap::copies = 0;
	auto trap = dispatcher.dispatch(orbit, MoveTrap{5});
	REQUIRE(trap.has_value());
	CHECK(MoveTrap::copies == 0);
	TrapLane trapLane;
	trapLane.submit(std::move(*trap));
	CHECK(trapLane.total == 5);
	CHECK(MoveTrap::copies == 0);

	// 被拒绝时没有凭据（payload 也拿不到）
	ControlDispatcher playtest(ControlMode::Playtest);
	playtest.beginFrame();
	const auto refused = playtest.dispatch(orbit, 9);
	CHECK_FALSE(refused.has_value());
	CHECK(refused.error().disposition == ControlDisposition::Refuse);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 7：统计与原因
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("control_dispatch：统计四种处置各记一次，正反读数都不静默") {
	ControlDispatcher dispatcher(ControlMode::Editor);
	dispatcher.beginFrame();
	CHECK(dispatcher.stats().accepted == 0); // 初始反向读数
	CHECK(dispatcher.stats().dropped == 0);
	CHECK(dispatcher.lastReason().empty());

	// Accept
	const ControlRequest accept = makeRequest(ControlSource::EditorControl,
		ControlTarget::CameraView, kEditorTool, "camera.orbit", ControlContinuity::Level, true);
	REQUIRE(dispatcher.dispatch(accept, 1).has_value());
	CHECK(dispatcher.stats().accepted == 1);
	CHECK(dispatcher.stats().dropped == 0);
	CHECK(dispatcher.stats().refused == 0);
	CHECK(dispatcher.stats().coalesced == 0);
	CHECK(dispatcher.lastReason().empty()); // Accept 不覆盖最近拒绝原因

	// Drop
	const ControlRequest drop = makeRequest(ControlSource::Sdl3Viewport, ControlTarget::CameraView,
		kSdlCamera, "camera.orbit", ControlContinuity::Impulse, true);
	REQUIRE_FALSE(dispatcher.dispatch(drop, 2).has_value());
	CHECK(dispatcher.stats().dropped == 1);
	CHECK_FALSE(dispatcher.lastReason().empty());

	// 统计跨帧累计（beginFrame 不清计数）
	dispatcher.beginFrame();
	CHECK(dispatcher.stats().accepted == 1);
	CHECK(dispatcher.stats().dropped == 1);

	// Refuse（试玩模式门）
	ControlDispatcher playtest(ControlMode::Playtest);
	playtest.beginFrame();
	const ControlRequest refuse = makeRequest(ControlSource::EditorControl,
		ControlTarget::CameraView, kEditorTool, "camera.orbit", ControlContinuity::Level, true);
	REQUIRE_FALSE(playtest.dispatch(refuse, 3).has_value());
	CHECK(playtest.stats().refused == 1);
	CHECK(playtest.stats().accepted == 0);
	CHECK_FALSE(playtest.lastReason().empty());

	// Coalesce（第二枚同键；owner 属当前模式）
	const ControlRequest drag = makeRequest(ControlSource::WxPanel, ControlTarget::RenderParam,
		kWxPanelPlaytest, "param.fov", ControlContinuity::Impulse, true, 0, "fov.drag");
	REQUIRE(playtest.dispatch(drag, 4).has_value());
	REQUIRE(playtest.dispatch(drag, 5).has_value());
	CHECK(playtest.stats().coalesced == 1);
	CHECK(playtest.stats().accepted == 1); // 第一枚是 Accept
	CHECK(playtest.stats().dropped == 0);
}

}  // namespace Knodax
