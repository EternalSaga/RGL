module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>  // glm::dvec3（SceneSpawnPoint 的机位字段；模块 GMF include 不传递给 importer）
export module test_editor_protocol;

/**
 * wx ↔ 内核协议契约（被测 = kdx/game/editor/editor_protocol.cppm + _impl.cppm，纯 CPU）。
 *
 * 设计稿 = docs/控制入口与编辑器协议_设计.md §4.2（四条车道）/ §4.3（帧边界）/ §4.4（失败与校验）：
 * 意图 LWW、命令有序 FIFO 且满即拒、观测整快照且 revision 单调、稳定 asset id、拒绝可归因。
 *
 * 变异红线（改哪一行会红，逐条自证）：
 *  P-M1  setIntent 不覆盖（保留第一次）                     → 意图 LWW 用例红
 *  P-M2  takeCommand 取 back() 而不是 front()                → 命令 FIFO 用例红（序号倒序）
 *  P-M3  submitCommand 不判容量                              → 队列满用例红
 *  P-M4  publish 把 engineState/拒绝账/资产表抹回默认值      → 观测保留用例红
 *  P-M5  bumpRevision 不递增（revision 恒定）                → revision 单调用例红
 *  P-M6  commandRequest 的 droppable 改 true                 → 请求形状用例红
 *  P-M7  noteRejection 不累加 rejectedCommands               → 拒绝计数用例红
 *  P-M8  assets() 返空表（或把意图改成下标语义）            → 稳定 asset id 用例红
 *  P-M9  editor_cell_panel.cppm 重新 import editor_ui_link     → 面板源树判据红
 *  P-M10 shortcutRequest 的来源改成 WxPanel                  → 快捷键形状用例红
 *  P-M11 noteCommandOutcome 无视 applied、恒加 appliedCommands → 命令结果记账用例红
 *  P-M12 takeShellCommand 取 back() 而不是 front()             → 外壳命令 FIFO 用例红
 *  P-M13 submitShellCommand 不判容量                           → 外壳命令队列满用例红
 *  P-M14 publishMode 不写 latest.mode 或 publish 抹掉模式      → 模式观测用例红
 *  P-M15 场景激活覆盖旧待处理（退化成 FIFO/保留首条）   → latest-wins 用例红 / 被覆盖 requestId 断言红
 *  P-M16 publishSceneState 不写五字段（或 publish 抹掉场景段）  → 场景观测互不抹写用例红
 *  P-M17 submitSceneActivation 丢掉 spawn 载荷或重号        → 机位往返/请求号用例红
 */

import kdxstd;
import control_dispatch;
import editor_protocol;
import mesh_cell_map;  // CellMapStyle（P4 SetStyle 载荷）
import mode_stack;  // ShellModeCommand（外壳模式命令队列的元素）
import runtime_scene;  // SceneCommand / SceneSpawnPoint / SceneHostSnapshot（运行期换场车道）

namespace Knodax {
namespace {

constexpr std::array<EditorCommandKind, 10> kAllCommands{{
	EditorCommandKind::Rotate, EditorCommandKind::ScaleUp, EditorCommandKind::ScaleDown,
	EditorCommandKind::Fit, EditorCommandKind::LevelUp, EditorCommandKind::LevelDown,
	EditorCommandKind::DeleteSelected, EditorCommandKind::Undo, EditorCommandKind::Redo,
	EditorCommandKind::Save,
}};

constexpr std::array<EditorIntentField, 3> kAllIntentFields{{
	EditorIntentField::Tool, EditorIntentField::PlaceAsset, EditorIntentField::FollowSelected,
}};

constexpr std::array<EditorCommandKind, 3> kShortcutCommands{{
	EditorCommandKind::Undo, EditorCommandKind::Redo, EditorCommandKind::Save,
}};

/** @return 文件全文；读不到 = 空串 */
std::string readSource(std::string_view path) {
	std::ifstream in{std::string(path)};
	return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

/**
 * @return 去掉行注释与块注释后的源码
 * 只服务本文件那条“面板不碰 EditorUiLink”的判据：注释里说明“不再使用它”是合法的，
 * 判据只该看代码。不处理字符串里出现注释符的情形（该面板源码没有）。
 */
std::string stripComments(std::string_view source) {
	std::string out;
	for (size_t i = 0; i < source.size();) {
		if (source.compare(i, 2, "//") == 0) {
			while (i < source.size() && source[i] != '\n')
				++i;
			continue;
		}
		if (source.compare(i, 2, "/*") == 0) {
			const size_t end = source.find("*/", i + 2);
			if (end == std::string_view::npos)
				break;
			i = end + 2;
			continue;
		}
		out += source[i++];
	}
	return out;
}

}  // namespace

TEST_CASE("editor_protocol：状态意图是 last-write-wins，不累积") {
	EditorProtocol protocol;
	CHECK(protocol.intents().tool == EditorTool::Select);  // 默认
	protocol.setIntent(
		EditorIntents{.tool = EditorTool::Place, .placeAsset = 7, .followSelected = true});
	CHECK(protocol.intents().tool == EditorTool::Place);
	CHECK(protocol.intents().placeAsset == 7u);
	CHECK(protocol.intents().followSelected);
	// 第二份整份覆盖：中间值不留
	protocol.setIntent(
		EditorIntents{.tool = EditorTool::Select, .placeAsset = 9, .followSelected = false});
	const EditorIntents latest = protocol.intents();
	CHECK(latest.tool == EditorTool::Select);
	CHECK(latest.placeAsset == 9u);
	CHECK_FALSE(latest.followSelected);
	// 意图是输入不是观测：setIntent 不推进观测 revision（不制造每帧噪音）
	const uint64_t revisionBefore = protocol.observation().revision;
	protocol.setIntent(EditorIntents{.tool = EditorTool::Place});
	CHECK(protocol.observation().revision == revisionBefore);
}

TEST_CASE("editor_protocol：命令 FIFO 顺序、序号单调，队列满当场拒绝，取空 = nullopt") {
	EditorProtocol protocol;
	for (size_t i = 0; i < kEditorCommandCapacity; ++i) {
		const SubmitResult result = protocol.submitCommand(kAllCommands[i % kAllCommands.size()]);
		CHECK(result.accepted);
		CHECK_FALSE(result.reason.empty());
	}
	CHECK(protocol.pendingCommands() == kEditorCommandCapacity);
	const SubmitResult full = protocol.submitCommand(EditorCommandKind::Undo);
	CHECK_FALSE(full.accepted);
	CHECK(full.reason.find(std::to_string(kEditorCommandCapacity)) != std::string::npos);

	// 取出顺序 = 提交顺序（序号严格递增；取 back 或跳条会立刻破坏这条）
	uint64_t previous = 0;
	for (size_t i = 0; i < kEditorCommandCapacity; ++i) {
		const std::optional<EditorCommand> command = protocol.takeCommand();
		REQUIRE(command.has_value());
		CHECK(command->kind == kAllCommands[i % kAllCommands.size()]);
		CHECK(command->sequence > previous);
		previous = command->sequence;
	}
	CHECK_FALSE(protocol.takeCommand().has_value());
	CHECK(protocol.pendingCommands() == 0);
}

TEST_CASE("editor_protocol：观测是整快照，revision 单调，publish 不抹掉其他写者的字段") {
	EditorProtocol protocol;
	protocol.setEngineState(EditorEngineState::Running);
	protocol.publishAssets({EditorAssetEntry{.asset = 7, .label = "tree", .poolCapacity = 4},
		EditorAssetEntry{.asset = 9, .label = "rock", .poolCapacity = 2}});
	const uint64_t afterAssets = protocol.observation().revision;
	CHECK(afterAssets > 0);

	protocol.publish(EditorPublish{.docGeneration = 11, .undoDepth = 2, .redoDepth = 1,
		.selectedPlacement = 42, .selectedAsset = 9, .dirty = true, .selectedCellX = 3,
		.selectedCellZ = 4, .selectedLevel = 5, .statusLine = "first"});
	const EditorObservation first = protocol.observation();
	CHECK(first.revision > afterAssets);
	CHECK(first.docGeneration == 11);
	CHECK(first.selectedPlacement == 42);
	CHECK(first.dirty);
	CHECK(first.statusLine == "first");
	CHECK(first.engineState == EditorEngineState::Running); // wx 写的生命周期不被 publish 抹掉
	CHECK(first.assets.size() == 2);                        // 资产表也不被抹掉

	protocol.noteRejection(EditorRejection{.code = "test.code", .detail = "why", .sequence = 7});
	const EditorObservation second = protocol.observation();
	CHECK(second.revision == first.revision + 1);
	REQUIRE(second.lastRejection.has_value());
	CHECK(second.lastRejection->code == "test.code");
	CHECK(second.rejectedCommands == 1);
	CHECK(second.docGeneration == 11);  // 其余字段仍是上一版（整块保留）

	// 第二次 publish：驱动拥有的字段整份覆盖，其他写者的账继续保留
	protocol.publish(EditorPublish{.docGeneration = 12, .statusLine = "second"});
	const EditorObservation third = protocol.observation();
	CHECK(third.revision > second.revision);
	CHECK(third.docGeneration == 12);
	CHECK(third.statusLine == "second");
	CHECK(third.selectedPlacement == -1);    // 本次没给 → 归默认（整份覆盖，不是“保留旧值”）
	CHECK_FALSE(third.dirty);                // 脏位同样整份覆盖
	CHECK(third.lastRejection.has_value());  // 拒绝账跨 publish 保留
	CHECK(third.engineState == EditorEngineState::Running);
	CHECK(third.assets.size() == 2);
}

TEST_CASE("editor_protocol：外壳模式命令 FIFO、容量满当场拒绝、取空 = nullopt") {
	EditorProtocol protocol;
	constexpr std::array<ShellModeCommand, 3> kCycle{{
		ShellModeCommand::StartPlaytest, ShellModeCommand::StopPlaytest,
		ShellModeCommand::ReturnToEditor,
	}};
	for (size_t i = 0; i < kShellCommandCapacity; ++i) {
		const SubmitResult result = protocol.submitShellCommand(kCycle[i % kCycle.size()]);
		CHECK(result.accepted);
		CHECK_FALSE(result.reason.empty());
	}
	CHECK(protocol.pendingShellCommands() == kShellCommandCapacity);
	const SubmitResult full = protocol.submitShellCommand(ShellModeCommand::ReturnToEditor);
	CHECK_FALSE(full.accepted);
	CHECK(full.reason.find(std::to_string(kShellCommandCapacity)) != std::string::npos);
	CHECK(protocol.pendingShellCommands() == kShellCommandCapacity);  // 拒绝不入队
	// 取出顺序 = 提交顺序（取 back 或跳条会立刻破坏这条）
	for (size_t i = 0; i < kShellCommandCapacity; ++i) {
		const std::optional<ShellModeCommand> command = protocol.takeShellCommand();
		REQUIRE(command.has_value());
		CHECK(*command == kCycle[i % kCycle.size()]);
	}
	CHECK_FALSE(protocol.takeShellCommand().has_value());
	CHECK(protocol.pendingShellCommands() == 0);
}

TEST_CASE("editor_protocol：当前模式是整快照观测字段，publish 不抹掉它") {
	EditorProtocol protocol;
	CHECK(protocol.observation().mode == ControlMode::Editor);  // 默认
	const uint64_t before = protocol.observation().revision;
	protocol.publishMode(ControlMode::Playtest);
	const EditorObservation switched = protocol.observation();
	CHECK(switched.mode == ControlMode::Playtest);
	CHECK(switched.revision > before);  // 模式发布也推进版本

	protocol.publish(EditorPublish{.docGeneration = 3, .statusLine = "frame"});
	const EditorObservation afterPublish = protocol.observation();
	CHECK(afterPublish.mode == ControlMode::Playtest);  // 驱动整份发布不抹模式
	CHECK(afterPublish.docGeneration == 3);

	protocol.publishMode(ControlMode::Editor);
	CHECK(protocol.observation().mode == ControlMode::Editor);
}

TEST_CASE("editor_protocol：外壳命令并发提交与取走不丢") {
	EditorProtocol protocol;
	constexpr int kTotal = 200;
	std::thread producer([&protocol] {
		for (int i = 0; i < kTotal; ++i)
			while (!protocol.submitShellCommand(ShellModeCommand::ReturnToEditor).accepted)
				std::this_thread::yield();  // 队列满就等引擎取走，不丢
	});
	size_t taken = 0;
	while (taken < static_cast<size_t>(kTotal)) {
		if (protocol.takeShellCommand())
			++taken;
	}
	producer.join();
	CHECK(taken == static_cast<size_t>(kTotal));
	CHECK(protocol.pendingShellCommands() == 0);
}

TEST_CASE("editor_protocol：拒绝原因可读且计数累加") {
	EditorProtocol protocol;
	protocol.noteRejection(EditorRejection{.code = "command.queue_full", .detail = "queue full (32)",
		.sequence = 3});
	protocol.noteRejection(EditorRejection{.code = "dispatch.refused", .detail = "outranked",
		.sequence = 4});
	const EditorObservation observation = protocol.observation();
	REQUIRE(observation.lastRejection.has_value());
	CHECK(observation.lastRejection->code == "dispatch.refused");  // 最近一条
	CHECK(observation.lastRejection->detail == "outranked");
	CHECK(observation.lastRejection->sequence == 4);
	CHECK(observation.rejectedCommands == 2);  // 累计，不是只留最近
}

TEST_CASE("editor_protocol：资产表按稳定 asset id 传递，不用列表下标") {
	EditorProtocol protocol;
	protocol.publishAssets({EditorAssetEntry{.asset = 7, .label = "tree", .poolCapacity = 4},
		EditorAssetEntry{.asset = 9, .label = "rock", .poolCapacity = 2}});
	protocol.setIntent(EditorIntents{.placeAsset = 9});
	// 重新排序发布：同一个意图 id 仍解析到 rock（下标语义会变成 tree）
	protocol.publishAssets({EditorAssetEntry{.asset = 9, .label = "rock", .poolCapacity = 2},
		EditorAssetEntry{.asset = 7, .label = "tree", .poolCapacity = 4}});
	const std::vector<EditorAssetEntry> assets = protocol.assets();
	REQUIRE(assets.size() == 2);
	uint32_t capacity = 0;
	std::string label;
	for (const EditorAssetEntry& entry : assets)
		if (entry.asset == protocol.intents().placeAsset) {
			capacity = entry.poolCapacity;
			label = entry.label;
		}
	CHECK(capacity == 2u);
	CHECK(label == "rock");
}

TEST_CASE("editor_protocol：面板请求形状是契约（wx 来源 / Editor owner / 命令不可丢弃）") {
	// 通道名本身是契约（controller_registry 与观测归因都按这些名字对账）：
	// 不能只断言 request.channel == editorCommandName(kind)，否则映射表整体错位也会全绿。
	const std::array<std::pair<EditorCommandKind, std::string_view>, 13> expectedNames{{
		{EditorCommandKind::Rotate, "editor.rotate"},
		{EditorCommandKind::ScaleUp, "editor.scale_up"},
		{EditorCommandKind::ScaleDown, "editor.scale_down"},
		{EditorCommandKind::Fit, "editor.fit"},
		{EditorCommandKind::LevelUp, "editor.level_up"},
		{EditorCommandKind::LevelDown, "editor.level_down"},
		{EditorCommandKind::DeleteSelected, "editor.delete"},
		{EditorCommandKind::Undo, "editor.undo"},
		{EditorCommandKind::Redo, "editor.redo"},
		{EditorCommandKind::Save, "editor.save"},
		{EditorCommandKind::SetStyle, "editor.set_style"},
		{EditorCommandKind::PreviewVfx, "editor.preview_vfx"},
		{EditorCommandKind::StopVfxPreview, "editor.stop_vfx_preview"},
	}};
	for (const auto& [kind, name] : expectedNames)
		CHECK(editorCommandName(kind) == name);
	for (const EditorCommandKind kind : kAllCommands) {
		const ControlRequest request = commandRequest(EditorCommand{.kind = kind, .sequence = 3});
		CHECK(request.source == ControlSource::WxPanel);
		CHECK(request.target == ControlTarget::EditCommand);
		CHECK(request.owner.mode == ControlMode::Editor);
		CHECK(request.owner.id == "wx.panel");
		CHECK(request.continuity == ControlContinuity::Single);
		CHECK_FALSE(request.droppable); // 命令绝不 Drop
		CHECK_FALSE(request.modeLifecycle);
		CHECK(request.channel == editorCommandName(kind));
	}
	for (const EditorIntentField field : kAllIntentFields) {
		const ControlRequest request = intentRequest(field);
		CHECK(request.source == ControlSource::WxPanel);
		CHECK(request.target == ControlTarget::EditIntent);
		CHECK(request.owner.mode == ControlMode::Editor);
		CHECK(request.droppable);
	}
	// 通道名两两不同（相同 = 两条意图互相遮挡/互相覆盖）
	for (size_t i = 0; i < kAllIntentFields.size(); ++i)
		for (size_t j = 0; j < i; ++j)
			CHECK(intentRequest(kAllIntentFields[i]).channel
				!= intentRequest(kAllIntentFields[j]).channel);

	// 快捷键是**另一个来源**：不是 wx 面板，channel 与命令同名
	for (const EditorCommandKind kind : kShortcutCommands) {
		const ControlRequest shortcut = shortcutRequest(kind);
		CHECK(shortcut.source == ControlSource::Sdl3Viewport);
		CHECK(shortcut.target == ControlTarget::EditCommand);
		CHECK(shortcut.owner.mode == ControlMode::Editor);
		CHECK(shortcut.owner.id == "editor.shortcut");
		CHECK(shortcut.continuity == ControlContinuity::Single);
		CHECK_FALSE(shortcut.droppable);
		CHECK(shortcut.channel == editorCommandName(kind));
		// 与面板命令同 channel、不同来源（不是同一份请求形状）
		CHECK(shortcut.source != commandRequest(EditorCommand{.kind = kind}).source);
		CHECK(shortcut.owner.id != commandRequest(EditorCommand{.kind = kind}).owner.id);
	}

	// 真 dispatcher 全准入：面板请求的默认形状不会自己把自己挡在门外
	ControlDispatcher dispatcher(ControlMode::Editor);
	dispatcher.beginFrame();
	for (const EditorCommandKind kind : kAllCommands)
		CHECK(dispatcher.dispatch(commandRequest(EditorCommand{.kind = kind}), kind).has_value());
	for (const EditorIntentField field : kAllIntentFields)
		CHECK(dispatcher.dispatch(intentRequest(field), field).has_value());
	// SetStyle 走同一条命令请求形状（载荷由 submitStyle 入队，不在 submitCommand 裸调）。
	{
		const ControlRequest req = commandRequest(EditorCommand{.kind = EditorCommandKind::SetStyle});
		CHECK(req.source == ControlSource::WxPanel);
		CHECK(req.target == ControlTarget::EditCommand);
		CHECK(req.channel == "editor.set_style");
		CHECK_FALSE(req.droppable);
		CHECK(dispatcher.dispatch(req, EditorCommandKind::SetStyle).has_value());
	}
}

TEST_CASE("editor_protocol：wx 面板只 import 协议，不碰 EditorUiLink（源树判据）") {
	const std::string source = readSource(std::string(KDX_MODULE_SRC_DIR) + "/game/editor/editor_cell_panel.cppm");
	REQUIRE_FALSE(source.empty());  // 阳性锚点：真的读到了那份文件
	const std::string code = stripComments(source);
	CHECK(code.find("import editor_protocol;") != std::string::npos);
	// 反向：面板不许再认识内部状态面（import 或直接用都算；注释不算）
	CHECK(code.find("editor_ui_link") == std::string::npos);
	CHECK(code.find("EditorUiLink") == std::string::npos);
	const std::string styleSource = readSource(std::string(KDX_MODULE_SRC_DIR)
		+ "/game/editor/editor_cell_style_panel.cppm");
	REQUIRE_FALSE(styleSource.empty());
	const std::string styleCode = stripComments(styleSource);
	CHECK(styleCode.find("import editor_protocol;") != std::string::npos);
	CHECK(styleCode.find("editor_ui_link") == std::string::npos);
	CHECK(styleCode.find("EditorUiLink") == std::string::npos);
	CHECK(styleCode.find("submitStyle(") != std::string::npos);
}

TEST_CASE("editor_protocol：命令结果记账（失败不计 applied，写拒绝原因）") {
	EditorProtocol protocol;
	protocol.noteCommandOutcome(EditorCommand{.kind = EditorCommandKind::Undo, .sequence = 4},
		CommandOutcome{.applied = true});
	EditorObservation observation = protocol.observation();
	CHECK(observation.appliedCommands == 1);
	CHECK(observation.rejectedCommands == 0);
	CHECK_FALSE(observation.lastRejection.has_value());

	protocol.noteCommandOutcome(EditorCommand{.kind = EditorCommandKind::Undo, .sequence = 5},
		CommandOutcome{.applied = false, .code = "command.undo_empty",
			.detail = "撤销栈为空"});
	observation = protocol.observation();
	CHECK(observation.appliedCommands == 1);  // 失败不计 applied
	CHECK(observation.rejectedCommands == 1);
	REQUIRE(observation.lastRejection.has_value());
	CHECK(observation.lastRejection->sequence == 5);
	CHECK(observation.lastRejection->code == "command.undo_empty");
	CHECK(observation.lastRejection->detail == "撤销栈为空");
}

TEST_CASE("editor_protocol：并发提交与取走不丢命令") {
	EditorProtocol protocol;
	constexpr int kTotal = 500;
	std::thread producer([&protocol] {
		for (int i = 0; i < kTotal; ++i)
			while (!protocol.submitCommand(EditorCommandKind::Rotate).accepted)
				std::this_thread::yield();  // 队列满就等引擎取走，不丢
	});
	std::vector<uint64_t> sequences;
	while (sequences.size() < static_cast<size_t>(kTotal)) {
		if (std::optional<EditorCommand> command = protocol.takeCommand())
			sequences.push_back(command->sequence);
	}
	producer.join();
	REQUIRE(sequences.size() == kTotal);
	for (size_t i = 1; i < sequences.size(); ++i)
		CHECK(sequences[i - 1] < sequences[i]);  // 不丢步、不重号、不乱序
}

TEST_CASE("editor_protocol：场景激活单槽 latest-wins、请求号单调、观测与 publish 互不抹写") {
	EditorProtocol protocol;
	// 阳性锚：空槽 + 默认观测（不先回读，后面的「恒 0」会假绿）。
	CHECK_FALSE(protocol.hasPendingSceneActivation());
	CHECK_FALSE(protocol.takeSceneActivation().has_value());
	CHECK(protocol.observation().sceneRequestId == 0);
	CHECK(protocol.observation().scenePhase == SceneHostPhase::Unloaded);
	CHECK(protocol.observation().sceneGeneration == 0);
	CHECK(protocol.observation().activeScene.empty());

	// 第一次提交：协议单调发号；spawn 载荷原样保存。
	SceneActivationIntent first;
	first.kind = SceneActivationKind::Load;
	first.load.sceneProfile = "sceneflow_a";
	first.load.spawn.position = glm::dvec3{1.0, 2.0, 3.0};
	first.load.spawn.cameraMode = std::string("trackball");
	const SubmitResult r1 = protocol.submitSceneActivation(first);
	CHECK(r1.accepted);
	CHECK(r1.requestId == 1);
	CHECK(protocol.hasPendingSceneActivation());

	// 第二次提交**覆盖**未取走的旧请求（latest-wins，不是 FIFO 排队）：
	// 取走的只会是最新那条，旧 requestId 在返回的 reason 里点名。
	SceneActivationIntent second;
	second.kind = SceneActivationKind::Load;
	second.load.sceneProfile = "sceneflow_b";
	const SubmitResult r2 = protocol.submitSceneActivation(second);
	CHECK(r2.accepted);
	CHECK(r2.requestId == 2);
	CHECK(r2.reason.find("覆盖") != std::string::npos);
	CHECK(r2.reason.find("1") != std::string::npos);
	const auto taken = protocol.takeSceneActivation();
	REQUIRE(taken.has_value());
	CHECK(taken->requestId() == 2);           // 旧请求 1 永远不执行
	CHECK(taken->load.sceneProfile == "sceneflow_b");
	CHECK_FALSE(taken->load.spawn.provided());
	CHECK_FALSE(protocol.takeSceneActivation().has_value());  // 取走即清

	// Unload 与 Load 共用同一个槽：后到的覆盖先到的。
	CHECK(protocol.submitSceneActivation(SceneActivationIntent{
		.kind = SceneActivationKind::Load, .load = {.sceneProfile = "x"}}).accepted);
	const SubmitResult rUnload = protocol.submitSceneActivation(
		SceneActivationIntent{.kind = SceneActivationKind::Unload});
	CHECK(rUnload.requestId == 4);  // 3 已被上面那条 Load 用掉
	const auto unload = protocol.takeSceneActivation();
	REQUIRE(unload.has_value());
	CHECK(unload->kind == SceneActivationKind::Unload);

	// 调用方自带非零号：保留，且内部计数器不许倒退。
	CHECK(protocol.submitSceneActivation(SceneActivationIntent{
		.kind = SceneActivationKind::Load, .load = {.requestId = 40}}).requestId == 40);
	REQUIRE(protocol.takeSceneActivation().has_value());
	CHECK(protocol.submitSceneActivation(SceneActivationIntent{
		.kind = SceneActivationKind::Load}).requestId == 41);

	// 观测：publishSceneState 写五字段；普通 publish 不抹场景段（反向亦然）。
	const uint64_t before = protocol.observation().revision;
	protocol.publishSceneState(SceneHostSnapshot{.requestId = 7, .generation = 3,
		.phase = SceneHostPhase::Loaded, .activeScene = "sceneflow_b", .lastError = "x"});
	const EditorObservation obs = protocol.observation();
	CHECK(obs.sceneRequestId == 7);
	CHECK(obs.sceneGeneration == 3);
	CHECK(obs.scenePhase == SceneHostPhase::Loaded);
	CHECK(obs.activeScene == "sceneflow_b");
	CHECK(obs.sceneError == "x");
	CHECK(obs.revision > before);
	protocol.publish(EditorPublish{.docGeneration = 1});
	const EditorObservation after = protocol.observation();
	CHECK(after.sceneRequestId == 7);  // publish 不抹场景段
	CHECK(after.activeScene == "sceneflow_b");
	CHECK(after.docGeneration == 1);   // publishSceneState 也不抹 publish 字段
}

TEST_CASE("editor_protocol：场景激活并发提交与取走不撕裂（序号单调、最后一条必达）") {
	EditorProtocol protocol;
	constexpr int kTotal = 200;
	std::thread producer([&protocol] {
		for (int i = 0; i < kTotal; ++i)
			protocol.submitSceneActivation(SceneActivationIntent{
				.kind = SceneActivationKind::Load, .load = {.sceneProfile = "s"}});
	});
	std::vector<uint64_t> taken;
	while (true) {
		auto intent = protocol.takeSceneActivation();
		if (!intent)
			break;
		taken.push_back(intent->requestId());
	}
	producer.join();
	while (auto intent = protocol.takeSceneActivation())
		taken.push_back(intent->requestId());
	REQUIRE(!taken.empty());
	for (size_t i = 1; i < taken.size(); ++i)
		CHECK(taken[i - 1] < taken[i]);  // 不重号、不乱序（latest-wins 允许跳号）
	CHECK(taken.back() == static_cast<uint64_t>(kTotal));  // 最后提交的那条不会被丢
}


TEST_CASE("editor_protocol：P4 SetStyle 与普通命令同一 FIFO；空 style 拒绝；载荷可清空") {
	EditorProtocol protocol;
	CHECK_FALSE(protocol.observation().style.has_value());

	// set 载荷：与旋转/撤销交错提交，取出序必须与提交序一致。
	CellMapStyle style;
	style.exposure = 1.25;
	style.cutawayEnabled = true;
	style.cutawayHiddenGroups = std::vector<std::string>{"ceiling", "wall_n"};
	CHECK(protocol.submitCommand(EditorCommandKind::Rotate).accepted);
	const SubmitResult setResult = protocol.submitStyle(style);
	CHECK(setResult.accepted);
	CHECK(setResult.reason.find("editor.set_style") != std::string::npos);
	CHECK(protocol.submitCommand(EditorCommandKind::Undo).accepted);
	const SubmitResult clearResult = protocol.submitStyle(std::nullopt);
	CHECK(clearResult.accepted);

	// 空 style（没有任何在场面字段）当场拒绝，不入队。
	const SubmitResult empty = protocol.submitStyle(CellMapStyle{});
	CHECK_FALSE(empty.accepted);
	CHECK(empty.reason.find("style 为空") != std::string::npos);
	// 裸 submitCommand(SetStyle) 不带载荷也拒绝。
	const SubmitResult bare = protocol.submitCommand(EditorCommandKind::SetStyle);
	CHECK_FALSE(bare.accepted);

	const auto first = protocol.takeCommand();
	REQUIRE(first.has_value());
	CHECK(first->kind == EditorCommandKind::Rotate);
	const auto second = protocol.takeCommand();
	REQUIRE(second.has_value());
	CHECK(second->kind == EditorCommandKind::SetStyle);
	REQUIRE(second->style.has_value());
	CHECK(second->style->exposure == 1.25);
	CHECK(second->style->cutawayHiddenGroups
		== std::vector<std::string>{"ceiling", "wall_n"});
	const auto third = protocol.takeCommand();
	REQUIRE(third.has_value());
	CHECK(third->kind == EditorCommandKind::Undo);
	const auto fourth = protocol.takeCommand();
	REQUIRE(fourth.has_value());
	CHECK(fourth->kind == EditorCommandKind::SetStyle);
	CHECK_FALSE(fourth->style.has_value());  // nullopt = 清除覆盖
	CHECK_FALSE(protocol.takeCommand().has_value());

	// publish 载荷 style 进观测；后续 publish 整份覆盖（nullopt 表示清空）。
	protocol.publish(EditorPublish{.docGeneration = 4, .style = style});
	REQUIRE(protocol.observation().style.has_value());
	CHECK(protocol.observation().style->exposure == 1.25);
	protocol.publish(EditorPublish{.docGeneration = 5});
	CHECK_FALSE(protocol.observation().style.has_value());
}

TEST_CASE("editor_protocol：VFX 预览命令队满当场拒绝（不吞已有命令）") {
	EditorProtocol protocol;
	for (size_t i = 0; i < kEditorCommandCapacity; ++i)
		CHECK(protocol.submitCommand(EditorCommandKind::Rotate).accepted);
	CHECK(protocol.pendingCommands() == kEditorCommandCapacity);
	const SubmitResult previewFull = protocol.submitPreviewVfx("fireball", 0, 0, 1, 1);
	CHECK_FALSE(previewFull.accepted);
	CHECK(previewFull.reason.find("command queue full") != std::string::npos);
	CHECK(previewFull.reason.find("editor.preview_vfx") != std::string::npos);
	const SubmitResult stopFull = protocol.submitStopVfxPreview();
	CHECK_FALSE(stopFull.accepted);
	CHECK(stopFull.reason.find("command queue full") != std::string::npos);
	CHECK(stopFull.reason.find("editor.stop_vfx_preview") != std::string::npos);
	// 已有命令原样保留（顺序与条数不动）。
	CHECK(protocol.pendingCommands() == kEditorCommandCapacity);
	CHECK(protocol.takeCommand()->kind == EditorCommandKind::Rotate);
}

TEST_CASE("editor_protocol：新载荷命令（脚本/Portal/Link/摄像机/场景实体转换）入队与观测") {
	EditorProtocol protocol;
	// 裸 submitCommand 对带载荷命令一律拒绝（不静默丢载荷）。
	for (const EditorCommandKind kind : {EditorCommandKind::SetPlacementScript,
			EditorCommandKind::AddPortal, EditorCommandKind::UpdatePortal,
			EditorCommandKind::RemovePortal, EditorCommandKind::AddLink,
			EditorCommandKind::RemoveLink, EditorCommandKind::SetCamera,
			EditorCommandKind::ConvertSceneAsset, EditorCommandKind::PreviewVfx}) {
		const SubmitResult bare = protocol.submitCommand(kind);
		CHECK_FALSE(bare.accepted);
	}
	CHECK(protocol.submitPlacementScript(31, std::string{"data/scripts/chest.lua"}).accepted);
	CHECK_FALSE(protocol.submitPlacementScript(0, std::nullopt).accepted);
	Portal portal;
	portal.id = 0;
	portal.cellX = 3;
	portal.cellZ = 4;
	portal.radiusM = 1.5;
	portal.targetScene = "interior_ground";
	CHECK(protocol.submitAddPortal(portal).accepted);
	portal.id = 2;
	CHECK(protocol.submitUpdatePortal(portal).accepted);
	CHECK_FALSE(protocol.submitUpdatePortal(Portal{}).accepted);
	CHECK(protocol.submitRemovePortal(2).accepted);
	CellLink link;
	link.fromCell = 1;
	link.toCell = 33;
	link.fromLevel = 0;
	link.toLevel = 1;
	link.kind = LinkKind::Stairs;
	CHECK(protocol.submitAddLink(link).accepted);
	CHECK(protocol.submitRemoveLink(link).accepted);
	CHECK(protocol.submitCamera(CellMapCameraOverride{}).accepted == false);
	CellMapCameraOverride camera;
	camera.mode = std::string{"fps"};
	CHECK(protocol.submitCamera(camera).accepted);
	CHECK(protocol.submitCamera(std::nullopt).accepted);
	CHECK(protocol.submitConvertSceneAsset(4, false).accepted);
	CHECK_FALSE(protocol.submitConvertSceneAsset(0, false).accepted);
	// VFX 预览：空 effectId 当场拒；合法载荷随命令 FIFO 保序（锚点格 + effectId）。
	CHECK_FALSE(protocol.submitPreviewVfx("", 0, 0, 1, 1).accepted);
	CHECK(protocol.submitPreviewVfx("fireball", 1, 2, 3, 4).accepted);
	CHECK(protocol.submitStopVfxPreview().accepted);

	const auto scriptCmd = protocol.takeCommand();
	REQUIRE(scriptCmd.has_value());
	CHECK(scriptCmd->kind == EditorCommandKind::SetPlacementScript);
	CHECK(scriptCmd->placementId == 31u);
	REQUIRE(scriptCmd->placementScript.has_value());
	CHECK(*scriptCmd->placementScript == "data/scripts/chest.lua");
	const auto addPortal = protocol.takeCommand();
	REQUIRE(addPortal.has_value());
	CHECK(addPortal->kind == EditorCommandKind::AddPortal);
	REQUIRE(addPortal->portal.has_value());
	CHECK(addPortal->portal->cellX == 3u);
	CHECK(addPortal->portal->targetScene == "interior_ground");
	const auto updatePortal = protocol.takeCommand();
	REQUIRE(updatePortal.has_value());
	CHECK(updatePortal->portal->id == 2u);
	const auto removePortal = protocol.takeCommand();
	REQUIRE(removePortal.has_value());
	REQUIRE(removePortal->portalId.has_value());
	CHECK(*removePortal->portalId == 2u);
	const auto addLink = protocol.takeCommand();
	REQUIRE(addLink.has_value());
	CHECK(addLink->kind == EditorCommandKind::AddLink);
	REQUIRE(addLink->link.has_value());
	CHECK(addLink->link->kind == LinkKind::Stairs);
	CHECK(protocol.takeCommand()->kind == EditorCommandKind::RemoveLink);
	const auto setCamera = protocol.takeCommand();
	REQUIRE(setCamera.has_value());
	CHECK(setCamera->kind == EditorCommandKind::SetCamera);
	REQUIRE(setCamera->camera.has_value());
	CHECK(setCamera->camera->mode == "fps");
	const auto clearCamera = protocol.takeCommand();
	REQUIRE(clearCamera.has_value());
	CHECK(clearCamera->kind == EditorCommandKind::SetCamera);
	CHECK_FALSE(clearCamera->camera.has_value());
	const auto convert = protocol.takeCommand();
	REQUIRE(convert.has_value());
	CHECK(convert->kind == EditorCommandKind::ConvertSceneAsset);
	CHECK(convert->convertAsset == 4u);
	CHECK_FALSE(convert->convertConfirmed);
	const auto preview = protocol.takeCommand();
	REQUIRE(preview.has_value());
	CHECK(preview->kind == EditorCommandKind::PreviewVfx);
	CHECK(preview->vfxEffectId == "fireball");
	CHECK(preview->vfxCasterCell == std::array<int32_t, 2>{1, 2});
	CHECK(preview->vfxTargetCell == std::array<int32_t, 2>{3, 4});
	const auto stopPreview = protocol.takeCommand();
	REQUIRE(stopPreview.has_value());
	CHECK(stopPreview->kind == EditorCommandKind::StopVfxPreview);
	CHECK_FALSE(protocol.takeCommand().has_value());

	// 观测：新字段随 publish 整份投影，sceneEntities/scripts 由各自发布口维护。
	EditorPublish update;
	update.selectedWidth = 7;
	update.selectedDepth = 4;
	update.selectedYaw = 90;
	update.selectedScript = "data/scripts/chest.lua";
	update.portals = {portal};
	update.links = {link};
	update.convertedAssets = {2, 5};
	protocol.publish(update);
	const auto obs = protocol.observation();
	CHECK(obs.selectedWidth == 7u);
	CHECK(obs.selectedDepth == 4u);
	CHECK(obs.selectedYaw == 90u);
	CHECK(obs.selectedScript == "data/scripts/chest.lua");
	REQUIRE(obs.portals.size() == 1u);
	CHECK(obs.portals[0].id == 2u);
	REQUIRE(obs.links.size() == 1u);
	CHECK(obs.links[0].toCell == 33u);
	CHECK((obs.convertedAssets == std::vector<uint32_t>{2, 5}));
	protocol.publishScripts({"data/scripts/a.lua"}, "/cfg/data/scripts");
	protocol.publishSceneEntities({EditorSceneEntityEntry{.asset = 2, .slot = 0,
		.label = "table #0", .position = {1.0, 2.0, 3.0}, .yawDeg = 90.0,
		.scale = {1.0, 1.0, 1.0}}});
	CHECK(protocol.observation().scriptsDir == "/cfg/data/scripts");
	REQUIRE(protocol.observation().sceneEntities.size() == 1u);
	CHECK(protocol.observation().sceneEntities[0].asset == 2u);
	CHECK(protocol.observation().sceneEntities[0].yawDeg == 90.0);
}

}  // namespace Knodax
