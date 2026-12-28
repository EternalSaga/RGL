module;
#include <fmt/format.h>
module editor_protocol:impl;

import editor_protocol;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import control_dispatch;
import mode_stack;  // shellModeCommandName（拒绝原因里点名命令）

namespace Knodax {

namespace {

/** 命令/意图请求共同的 owner：wx 面板实例，属 Editor 模式。 */
constexpr ControlOwner kWxPanelOwner{ControlMode::Editor, "wx.panel"};

/** 命令队列满时的统一拒绝（点名命令）。 */
SubmitResult queueFull(EditorCommandKind kind) {
	std::string reason = "command queue full (";
	reason += std::to_string(kEditorCommandCapacity);
	reason += "): '";
	reason += editorCommandName(kind);
	reason += "' not queued";
	return SubmitResult{false, std::move(reason)};
}

}  // namespace

void EditorProtocol::bumpRevision() {
	latest.revision = ++nextRevision;
}

void EditorProtocol::setIntent(EditorIntents intents) {
	std::lock_guard<std::mutex> lock(mutex);
	currentIntents = intents;
}

SubmitResult EditorProtocol::submitCommand(EditorCommandKind kind) {
	std::lock_guard<std::mutex> lock(mutex);
	if (kind == EditorCommandKind::SetStyle)
		return SubmitResult{false, "SetStyle 需要 style 载荷，请走 submitStyle()"};
	if (kind == EditorCommandKind::PreviewVfx)
		return SubmitResult{false, "PreviewVfx 需要 effectId/锚点格载荷，请走 submitPreviewVfx()"};
	if (kind == EditorCommandKind::SetPlacementScript || kind == EditorCommandKind::AddPortal
		|| kind == EditorCommandKind::UpdatePortal || kind == EditorCommandKind::RemovePortal
		|| kind == EditorCommandKind::AddLink || kind == EditorCommandKind::RemoveLink
		|| kind == EditorCommandKind::SetCamera
		|| kind == EditorCommandKind::ConvertSceneAsset)
		return SubmitResult{false, fmt::format("'{}' 需要载荷，请走对应的 submit 方法",
			editorCommandName(kind))};
	if (commands.size() >= kEditorCommandCapacity)
		return queueFull(kind);
	const uint64_t sequence = ++nextCommandSequence;
	commands.push_back(EditorCommand{.kind = kind, .sequence = sequence});
	std::string note = "queued '";
	note += editorCommandName(kind);
	note += "' sequence ";
	note += std::to_string(sequence);
	return SubmitResult{true, std::move(note)};
}

SubmitResult EditorProtocol::submitStyle(std::optional<CellMapStyle> style) {
	std::lock_guard<std::mutex> lock(mutex);
	if (style && !style->hasAny())
		return SubmitResult{false, "style 为空：不覆盖任何字段时请用 std::nullopt 清除覆盖"};
	if (commands.size() >= kEditorCommandCapacity)
		return queueFull(EditorCommandKind::SetStyle);
	const uint64_t sequence = ++nextCommandSequence;
	commands.push_back(EditorCommand{.kind = EditorCommandKind::SetStyle, .sequence = sequence,
		.style = std::move(style)});
	std::string note = "queued '";
	note += editorCommandName(EditorCommandKind::SetStyle);
	note += "' sequence ";
	note += std::to_string(sequence);
	return SubmitResult{true, std::move(note)};
}

namespace {

/** 把带载荷命令入队并给一句确认（调用方持锁）。 */
SubmitResult enqueueCommand(std::deque<EditorCommand>& queue, uint64_t& nextSequence,
	EditorCommand command, std::string_view name) {
	if (queue.size() >= kEditorCommandCapacity)
		return queueFull(command.kind);
	command.sequence = ++nextSequence;
	const uint64_t sequence = command.sequence;
	queue.push_back(std::move(command));
	std::string note = "queued '";
	note += name;
	note += "' sequence ";
	note += std::to_string(sequence);
	return SubmitResult{true, std::move(note)};
}

}  // namespace

SubmitResult EditorProtocol::submitPlacementScript(uint32_t placementId,
	std::optional<std::string> script) {
	std::lock_guard<std::mutex> lock(mutex);
	if (placementId == 0)
		return SubmitResult{false, "placement script: placementId 不能为 0"};
	EditorCommand command;
	command.kind = EditorCommandKind::SetPlacementScript;
	command.placementId = placementId;
	command.placementScript = std::move(script);
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::SetPlacementScript));
}

SubmitResult EditorProtocol::submitAddPortal(Portal portal) {
	std::lock_guard<std::mutex> lock(mutex);
	EditorCommand command;
	command.kind = EditorCommandKind::AddPortal;
	command.portal = std::move(portal);
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::AddPortal));
}

SubmitResult EditorProtocol::submitUpdatePortal(Portal portal) {
	std::lock_guard<std::mutex> lock(mutex);
	if (portal.id == 0)
		return SubmitResult{false, "portal update: id 不能为 0"};
	EditorCommand command;
	command.kind = EditorCommandKind::UpdatePortal;
	command.portal = std::move(portal);
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::UpdatePortal));
}

SubmitResult EditorProtocol::submitRemovePortal(uint32_t portalId) {
	std::lock_guard<std::mutex> lock(mutex);
	if (portalId == 0)
		return SubmitResult{false, "portal remove: id 不能为 0"};
	EditorCommand command;
	command.kind = EditorCommandKind::RemovePortal;
	command.portalId = portalId;
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::RemovePortal));
}

SubmitResult EditorProtocol::submitAddLink(CellLink link) {
	std::lock_guard<std::mutex> lock(mutex);
	EditorCommand command;
	command.kind = EditorCommandKind::AddLink;
	command.link = link;
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::AddLink));
}

SubmitResult EditorProtocol::submitRemoveLink(CellLink link) {
	std::lock_guard<std::mutex> lock(mutex);
	EditorCommand command;
	command.kind = EditorCommandKind::RemoveLink;
	command.link = link;
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::RemoveLink));
}

SubmitResult EditorProtocol::submitCamera(std::optional<CellMapCameraOverride> camera) {
	std::lock_guard<std::mutex> lock(mutex);
	if (camera && !camera->hasAny())
		return SubmitResult{false, "camera 覆盖为空：不覆盖任何字段时请用 std::nullopt 清除"};
	EditorCommand command;
	command.kind = EditorCommandKind::SetCamera;
	command.camera = std::move(camera);
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::SetCamera));
}

SubmitResult EditorProtocol::submitConvertSceneAsset(uint32_t asset, bool confirmed) {
	std::lock_guard<std::mutex> lock(mutex);
	if (asset == 0)
		return SubmitResult{false, "convert scene asset: asset 不能为 0"};
	EditorCommand command;
	command.kind = EditorCommandKind::ConvertSceneAsset;
	command.convertAsset = asset;
	command.convertConfirmed = confirmed;
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::ConvertSceneAsset));
}

SubmitResult EditorProtocol::submitPreviewVfx(std::string effectId, int32_t casterX,
	int32_t casterZ, int32_t targetX, int32_t targetZ) {
	std::lock_guard<std::mutex> lock(mutex);
	if (effectId.empty())
		return SubmitResult{false, "vfx preview: effectId 不能为空"};
	EditorCommand command;
	command.kind = EditorCommandKind::PreviewVfx;
	command.vfxEffectId = std::move(effectId);
	command.vfxCasterCell = {casterX, casterZ};
	command.vfxTargetCell = {targetX, targetZ};
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::PreviewVfx));
}

SubmitResult EditorProtocol::submitStopVfxPreview() {
	std::lock_guard<std::mutex> lock(mutex);
	EditorCommand command;
	command.kind = EditorCommandKind::StopVfxPreview;
	return enqueueCommand(commands, nextCommandSequence, std::move(command),
		editorCommandName(EditorCommandKind::StopVfxPreview));
}

SubmitResult EditorProtocol::submitShellCommand(ShellModeCommand command) {
	std::lock_guard<std::mutex> lock(mutex);
	if (shellCommands.size() >= kShellCommandCapacity) {
		std::string reason = "shell command queue full (";
		reason += std::to_string(kShellCommandCapacity);
		reason += "): '";
		reason += shellModeCommandName(command);
		reason += "' not queued";
		return SubmitResult{false, std::move(reason)};
	}
	shellCommands.push_back(command);
	std::string note = "queued shell command '";
	note += shellModeCommandName(command);
	note += "'";
	return SubmitResult{true, std::move(note)};
}

uint64_t EditorProtocol::assignSceneRequestId(SceneActivationIntent& intent) {
	uint64_t id = intent.requestId();
	if (id == 0)
		id = ++nextSceneRequestId;
	else if (id > nextSceneRequestId)
		nextSceneRequestId = id;  // 调用方自带号：保留，但计数器不许倒退
	if (intent.isLoad())
		intent.load.requestId = id;
	else
		intent.unload.requestId = id;
	return id;
}

SubmitResult EditorProtocol::submitSceneActivation(SceneActivationIntent intent) {
	std::lock_guard<std::mutex> lock(mutex);
	const uint64_t id = assignSceneRequestId(intent);
	std::optional<uint64_t> replaced;
	if (sceneActivation)
		replaced = sceneActivation->requestId();
	sceneActivation = std::move(intent);
	std::string note = "queued scene activation ";
	note += std::to_string(id);
	if (replaced)
		note += "（覆盖未取走的旧请求 " + std::to_string(*replaced) + "）";
	return SubmitResult{true, std::move(note), id};
}

void EditorProtocol::setEngineState(EditorEngineState state) {
	std::lock_guard<std::mutex> lock(mutex);
	latest.engineState = state;
	bumpRevision();
}

void EditorProtocol::noteStatus(std::string text) {
	std::lock_guard<std::mutex> lock(mutex);
	latest.statusLine = std::move(text);
	bumpRevision();
}

void EditorProtocol::noteRejection(EditorRejection rejection) {
	std::lock_guard<std::mutex> lock(mutex);
	latest.lastRejection = std::move(rejection);
	++latest.rejectedCommands;
	bumpRevision();
}

void EditorProtocol::noteCommandOutcome(const EditorCommand& command, CommandOutcome outcome) {
	std::lock_guard<std::mutex> lock(mutex);
	if (outcome.applied) {
		++latest.appliedCommands;
	} else {
		latest.lastRejection = EditorRejection{.code = std::move(outcome.code),
			.detail = std::move(outcome.detail), .sequence = command.sequence};
		++latest.rejectedCommands;
	}
	bumpRevision();
}

EditorIntents EditorProtocol::intents() const {
	std::lock_guard<std::mutex> lock(mutex);
	return currentIntents;
}

std::optional<EditorCommand> EditorProtocol::takeCommand() {
	std::lock_guard<std::mutex> lock(mutex);
	if (commands.empty())
		return std::nullopt;
	const EditorCommand command = commands.front();
	commands.pop_front();
	return command;
}

size_t EditorProtocol::pendingCommands() const {
	std::lock_guard<std::mutex> lock(mutex);
	return commands.size();
}

std::optional<ShellModeCommand> EditorProtocol::takeShellCommand() {
	std::lock_guard<std::mutex> lock(mutex);
	if (shellCommands.empty())
		return std::nullopt;
	const ShellModeCommand command = shellCommands.front();
	shellCommands.pop_front();
	return command;
}

size_t EditorProtocol::pendingShellCommands() const {
	std::lock_guard<std::mutex> lock(mutex);
	return shellCommands.size();
}

std::optional<SceneActivationIntent> EditorProtocol::takeSceneActivation() {
	std::lock_guard<std::mutex> lock(mutex);
	if (!sceneActivation)
		return std::nullopt;
	std::optional<SceneActivationIntent> intent = std::move(sceneActivation);
	sceneActivation.reset();
	return intent;
}

bool EditorProtocol::hasPendingSceneActivation() const {
	std::lock_guard<std::mutex> lock(mutex);
	return sceneActivation.has_value();
}

void EditorProtocol::publishSceneState(const SceneHostSnapshot& state) {
	std::lock_guard<std::mutex> lock(mutex);
	latest.sceneRequestId = state.requestId;
	latest.scenePhase = state.phase;
	latest.sceneGeneration = state.generation;
	latest.activeScene = state.activeScene;
	latest.sceneError = state.lastError;
	bumpRevision();
}

void EditorProtocol::publishMode(ControlMode mode) {
	std::lock_guard<std::mutex> lock(mutex);
	latest.mode = mode;
	bumpRevision();
}

void EditorProtocol::publish(EditorPublish update) {
	std::lock_guard<std::mutex> lock(mutex);
	// 只覆盖驱动拥有的字段：engineState / 模式 / 拒绝账 / 资产表由各自写入口维护，
	// 一次 publish 不把它们抹回默认值（否则 wx 线程刚写的生命周期会被下一帧吃掉）。
	latest.docGeneration = update.docGeneration;
	latest.undoDepth = update.undoDepth;
	latest.redoDepth = update.redoDepth;
	latest.selectedPlacement = update.selectedPlacement;
	latest.selectedAsset = update.selectedAsset;
	latest.dirty = update.dirty;
	latest.selectedCellX = update.selectedCellX;
	latest.selectedCellZ = update.selectedCellZ;
	latest.selectedLevel = update.selectedLevel;
	latest.selectedWidth = update.selectedWidth;
	latest.selectedDepth = update.selectedDepth;
	latest.selectedYaw = update.selectedYaw;
	latest.statusLine = std::move(update.statusLine);
	latest.style = std::move(update.style);
	latest.selectedScript = std::move(update.selectedScript);
	latest.portals = std::move(update.portals);
	latest.links = std::move(update.links);
	latest.convertedAssets = std::move(update.convertedAssets);
	bumpRevision();
}

void EditorProtocol::publishAssets(std::vector<EditorAssetEntry> assets) {
	std::lock_guard<std::mutex> lock(mutex);
	latest.assets = std::move(assets);
	bumpRevision();
}

void EditorProtocol::publishScripts(std::vector<std::string> scripts, std::string scriptsDir) {
	std::lock_guard<std::mutex> lock(mutex);
	latest.availableScripts = std::move(scripts);
	latest.scriptsDir = std::move(scriptsDir);
	bumpRevision();
}

void EditorProtocol::publishPaths(std::string projectDir, std::string sceneDir,
	std::string assetDir) {
	std::lock_guard<std::mutex> lock(mutex);
	latest.projectDir = std::move(projectDir);
	latest.sceneDir = std::move(sceneDir);
	latest.assetDir = std::move(assetDir);
	bumpRevision();
}

void EditorProtocol::publishSceneEntities(std::vector<EditorSceneEntityEntry> entries) {
	std::lock_guard<std::mutex> lock(mutex);
	latest.sceneEntities = std::move(entries);
	bumpRevision();
}

EditorObservation EditorProtocol::observation() const {
	std::lock_guard<std::mutex> lock(mutex);
	return latest;
}

std::vector<EditorAssetEntry> EditorProtocol::assets() const {
	std::lock_guard<std::mutex> lock(mutex);
	return latest.assets;
}

std::string_view editorCommandName(EditorCommandKind kind) {
	switch (kind) {
		case EditorCommandKind::Rotate: return "editor.rotate";
		case EditorCommandKind::ScaleUp: return "editor.scale_up";
		case EditorCommandKind::ScaleDown: return "editor.scale_down";
		case EditorCommandKind::Fit: return "editor.fit";
		case EditorCommandKind::LevelUp: return "editor.level_up";
		case EditorCommandKind::LevelDown: return "editor.level_down";
		case EditorCommandKind::DeleteSelected: return "editor.delete";
		case EditorCommandKind::Undo: return "editor.undo";
		case EditorCommandKind::Redo: return "editor.redo";
		case EditorCommandKind::Save: return "editor.save";
		case EditorCommandKind::SetStyle: return "editor.set_style";
		case EditorCommandKind::SetPlacementScript: return "editor.set_placement_script";
		case EditorCommandKind::AddPortal: return "editor.add_portal";
		case EditorCommandKind::UpdatePortal: return "editor.update_portal";
		case EditorCommandKind::RemovePortal: return "editor.remove_portal";
		case EditorCommandKind::AddLink: return "editor.add_link";
		case EditorCommandKind::RemoveLink: return "editor.remove_link";
		case EditorCommandKind::SetCamera: return "editor.set_camera";
		case EditorCommandKind::ConvertSceneAsset: return "editor.convert_scene_asset";
		case EditorCommandKind::PreviewVfx: return "editor.preview_vfx";
		case EditorCommandKind::StopVfxPreview: return "editor.stop_vfx_preview";
	}
	return "editor.unknown";
}

ControlRequest commandRequest(const EditorCommand& command) {
	ControlRequest request;
	request.source = ControlSource::WxPanel;
	request.target = ControlTarget::EditCommand;
	request.owner = kWxPanelOwner;
	request.continuity = ControlContinuity::Single;  // 一次性命令
	request.droppable = false;                        // 命令绝不 Drop
	request.channel = editorCommandName(command.kind);
	return request;
}

ControlRequest shortcutRequest(EditorCommandKind kind) {
	ControlRequest request;
	request.source = ControlSource::Sdl3Viewport;  // 动作层，不是 wx 面板
	request.target = ControlTarget::EditCommand;
	request.owner = ControlOwner{ControlMode::Editor, "editor.shortcut"};
	request.continuity = ControlContinuity::Single;
	request.droppable = false;  // 命令绝不 Drop
	request.channel = editorCommandName(kind);
	return request;
}

ControlRequest intentRequest(EditorIntentField field) {
	ControlRequest request;
	request.source = ControlSource::WxPanel;
	request.target = ControlTarget::EditIntent;
	request.owner = kWxPanelOwner;
	request.continuity = ControlContinuity::Level;
	request.droppable = true;
	switch (field) {
		case EditorIntentField::Tool: request.channel = "editor.tool"; break;
		case EditorIntentField::PlaceAsset: request.channel = "editor.place_asset"; break;
		case EditorIntentField::FollowSelected: request.channel = "editor.follow_selected"; break;
	}
	return request;
}

}  // namespace Knodax
