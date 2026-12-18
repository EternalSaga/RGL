module;
#include <entt/entt.hpp>
#include <fmt/format.h>
/**
 * main:cell_map_control —— CellMap 交互驱动的**控制车道**（模块 main 的分区实现单元）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * `main:cell_map_ui` 留交互本体（鼠标边沿、拾取、拖拽、gizmo、放置）与 `CellMapUiDriver` 的
 * 声明；本分区只做「一条控制从进入驱动到落到会话语义」的那一段：
 *   1. **状态意图**：协议最新值经 dispatcher 的 EditIntent 准入后写本地镜像；
 *   2. **命令**：协议 FIFO 逐条取出 + 动作层 `editor.undo/redo` 边沿，两者走**同一个**
 *      dispatcher 准入与同一个 `runCommand`（不恢复 wx 特判）；请求形状不同（面板 WxPanel、
 *      快捷键 Sdl3Viewport/editor.shortcut）；
 *   3. **会话操作**：旋转/缩放/适配/层/删除/撤销/重做的执行体，各自返回
 *      `CommandOutcome`（只有 doc 真变了才 applied）；
 *   4. **观测**：每帧最多一次完整快照发布；准入拒绝与执行失败/无变化都写拒绝原因，不静默。
 * 失效形态不同轴：交互侧错 = 点到错的东西/拖错格；本分区错 = 命令丢/重复/越权或面板看不到原因。
 *
 * 拆的直接触发 = 文件实测贴 500 行上限（护栏纪律：拆，不压行数）。
 */
module main:cell_map_control;

import main;          // partition impl unit 必须显式 import 主接口（clang 不给隐式 import）
import :cell_map_ui;  // CellMapUiDriver（声明在交互分区，成员定义可以住同一模块的另一个分区）
import rlstd;
import editor_protocol;  // EditorIntents / EditorCommand / EditorPublish / CommandOutcome
import mesh_cell_map;   // CellMapStyle（P4 SetStyle 载荷）
import control_dispatch; // ControlDispatcher / ControlDecision / ControlRequest
import input_types;      // InputActions（动作层快捷键边沿）
import rllogger;

namespace RGL {

/** @return 处置的机器码（拒绝账用，不解析自由文本） */
[[nodiscard]] std::string_view dispositionCode(ControlDisposition disposition) {
	switch (disposition) {
		case ControlDisposition::Accept: return "dispatch.accepted";
		case ControlDisposition::Coalesce: return "dispatch.coalesced";
		case ControlDisposition::Drop: return "dispatch.dropped";
		case ControlDisposition::Refuse: return "dispatch.refused";
	}
	return "dispatch.unknown";
}

/** @return 处置的可读名（状态行用） */
[[nodiscard]] std::string_view dispositionName(ControlDisposition disposition) {
	switch (disposition) {
		case ControlDisposition::Accept: return "Accept";
		case ControlDisposition::Coalesce: return "Coalesce";
		case ControlDisposition::Drop: return "Drop";
		case ControlDisposition::Refuse: return "Refuse";
	}
	return "Unknown";
}

/** @return 成功（doc 已变）的命令结果 */
[[nodiscard]] CommandOutcome applied() {
	return CommandOutcome{.applied = true};
}

/** @return 失败/无变化的命令结果（必须带机器码与可读原因） */
[[nodiscard]] CommandOutcome rejected(std::string code, std::string detail) {
	return CommandOutcome{.applied = false, .code = std::move(code), .detail = std::move(detail)};
}

void CellMapUiDriver::applyIntents() {
	const EditorIntents intents = protocol.intents();
	if (intents.tool != currentTool && admitIntent(EditorIntentField::Tool)) {
		currentTool = intents.tool;
		ui.tool = currentTool;  // 叠加层/支撑面读的内部镜像
	}
	if (intents.placeAsset != placeAsset && admitIntent(EditorIntentField::PlaceAsset))
		placeAsset = intents.placeAsset;
	if (intents.followSelected != followSelected
		&& admitIntent(EditorIntentField::FollowSelected))
		followSelected = intents.followSelected;
}

bool CellMapUiDriver::admitIntent(EditorIntentField field) {
	const auto routed = control.dispatch(intentRequest(field), field);
	if (routed.has_value())
		return true;
	noteRefusal(routed.error(), "状态意图", 0);
	return false;
}

void CellMapUiDriver::handleCommands() {
	while (std::optional<EditorCommand> command = protocol.takeCommand())
		executeCommand(*command, commandRequest(*command), "面板命令");
	// 动作层快捷键与面板命令走**同一执行路径**（同一个 dispatcher 准入 + 同一个
	// runCommand），但来源形状不同：它来自 SDL3 动作层，不是 wx 面板。
	const auto* actions = registry.ctx().find<InputActions>();
	if (actions == nullptr)
		return;
	if (actions->get("editor.undo").pressed)
		executeCommand(EditorCommand{.kind = EditorCommandKind::Undo},
			shortcutRequest(EditorCommandKind::Undo), "快捷键 editor.undo");
	if (actions->get("editor.redo").pressed)
		executeCommand(EditorCommand{.kind = EditorCommandKind::Redo},
			shortcutRequest(EditorCommandKind::Redo), "快捷键 editor.redo");
	if (actions->get("editor.save").pressed)
		executeCommand(EditorCommand{.kind = EditorCommandKind::Save},
			shortcutRequest(EditorCommandKind::Save), "快捷键 editor.save");
}

void CellMapUiDriver::suspendEditorInteraction() {
	// 试玩里没有鼠标路径推进这些临时态：保留到回来 = 拿旧锚点落位。
	drag = DragState{};
	gizmoDrag = CellGizmoDragState{};
	ui.gizmoActive = false;
	ui.gizmoAxis = EditorGizmoAxis::None;
	ui.gizmoHoverAxis = EditorGizmoAxis::None;
	ui.gizmoValid = false;  // tick 在试玩下不调 publishStatus ⟹ 箭头层保持隐藏
	ui.setDragGuide({});
	// 左键电平同步到当前值：不同步的话，回到编辑器第一帧会凭旧电平伪造一次按下/松开边沿。
	const auto* snapshot = registry.ctx().find<InputSnapshot>();
	leftHeld = snapshot != nullptr
		&& snapshot->mouseButtons[static_cast<size_t>(MouseButton::Left)];
}

void CellMapUiDriver::executeCommand(const EditorCommand& command, const ControlRequest& request,
	std::string_view label) {
	const auto routed = control.dispatch(request, command.kind);
	if (!routed.has_value()) {
		noteRefusal(routed.error(), label, command.sequence);
		return;
	}
	const CommandOutcome outcome = runCommand(command);
	if (!outcome.applied)
		ui.setStatus(outcome.detail);  // 引擎内部状态行（会投影进观测）
	// 记账在协议里：applied 才累加 appliedCommands，否则写拒绝原因（code/detail/sequence）。
	protocol.noteCommandOutcome(command, outcome);
}

CommandOutcome CellMapUiDriver::runCommand(const EditorCommand& command) {
	switch (command.kind) {
		case EditorCommandKind::Rotate: return rotateSelected();
		case EditorCommandKind::ScaleUp: return scaleSelected(1.05, "缩放 +5%");
		case EditorCommandKind::ScaleDown: return scaleSelected(0.95, "缩放 −5%");
		case EditorCommandKind::Fit: return fitSelected();
		case EditorCommandKind::LevelUp: return levelSelected(+1, "层 +1");
		case EditorCommandKind::LevelDown: return levelSelected(-1, "层 −1");
		case EditorCommandKind::DeleteSelected: return deleteSelected();
		case EditorCommandKind::Undo: return applyUndo();
		case EditorCommandKind::Redo: return applyRedo();
		case EditorCommandKind::Save: return saveDocument();
		case EditorCommandKind::SetStyle: {
			if (std::optional<DocSnapshot> snapshot = session.setStyle(command.style))
				return publishStyle(*snapshot);
			return rejected("command.style_rejected",
				"基础风格被拒绝或无变化（非法值/未改值；doc 不变）");
		}
	}
	return rejected("command.unknown", "未知命令");
}

void CellMapUiDriver::noteRefusal(const ControlDecision& decision, std::string_view label,
	uint64_t sequence) {
	std::string text = fmt::format("{}被拒绝（{}）：{}", label,
		dispositionName(decision.disposition), decision.reason);
	ui.setStatus(text);
	protocol.noteRejection(EditorRejection{
		.code = std::string(dispositionCode(decision.disposition)),
		.detail = std::move(text),
		.sequence = sequence});
}

CommandOutcome CellMapUiDriver::rotateSelected() {
	const Placement* at = selectedPlacement();
	if (at == nullptr)
		return rejected("command.no_selection", "旋转 90°：先用“选择”工具选中一个摆放");
	const uint32_t id = at->id;  // 会话 mutate 后 at 可能失效：先取值
	if (std::optional<DocSnapshot> snapshot = session.rotatePlacement(id, 1)) {
		publishDoc(*snapshot, fmt::format("旋转 90°：摆放 id={}（doc 版本 {}）",
			id, snapshot->generation));
		return applied();
	}
	return rejected("command.rejected",
		fmt::format("旋转 90°：摆放 id={} 被拒绝或无变化（doc 不变）", id));
}

CommandOutcome CellMapUiDriver::fitSelected() {
	const Placement* at = selectedPlacement();
	if (at == nullptr)
		return rejected("command.no_selection", "适配占格：先用“选择”工具选中一个摆放");
	// 适配的尺寸 = 选中项**自己那条资产**的视觉尺寸（不是目录首条目）。fitScale 的算式是
	// min(格宽×unit ÷ assetW, 格深×unit ÷ assetD) 再夹到上下界 —— 资产尺寸是**除数**，
	// 拿别的资产的尺寸来算就得到错的 scale；`fitPlacement` 只写 Placement::scale、不动
	// footprint（见其 @note），所以后果是"占格还对、画面里的盒子大小错"。
	const uint32_t id = at->id;
	const uint32_t asset = at->asset;
	if (std::optional<DocSnapshot> snapshot = session.fitPlacement(id,
			boundsOf(infoForAsset(*catalog, asset)))) {
		publishDoc(*snapshot, fmt::format("适配占格：摆放 id={}（doc 版本 {}）",
			id, snapshot->generation));
		return applied();
	}
	return rejected("command.rejected",
		fmt::format("适配占格：摆放 id={} 被拒绝或无变化（doc 不变）", id));
}

CommandOutcome CellMapUiDriver::deleteSelected() {
	const Placement* at = selectedPlacement();
	if (at == nullptr)
		return rejected("command.no_selection", "删除：先用“选择”工具选中一个摆放");
	const uint32_t id = at->id;
	if (std::optional<DocSnapshot> snapshot = session.removePlacement(id)) {
		selected = -1;  // 删除后选中 id 不存在了：必须清空
		publishDoc(*snapshot, fmt::format("删除摆放 id={}（doc 版本 {}）",
			id, snapshot->generation));
		return applied();
	}
	return rejected("command.rejected", fmt::format("删除：摆放 id={} 不存在（doc 不变）", id));
}

CommandOutcome CellMapUiDriver::scaleSelected(double factor, const char* label) {
	const Placement* at = selectedPlacement();
	if (at == nullptr)
		return rejected("command.no_selection",
			fmt::format("{}：先用“选择”工具选中一个摆放", label));
	const uint32_t id = at->id;
	const auto next = scaledScale(at->scale, factor);
	if (!next)
		return rejected("command.invalid_scale",
			fmt::format("{}：缩放被拒绝（{}）", label, next.error()));
	if (std::optional<DocSnapshot> snapshot = session.setPlacementScale(id, *next)) {
		publishDoc(*snapshot, fmt::format("{}：摆放 id={} scale={:.4f}（doc 版本 {}）",
			label, id, *next, snapshot->generation));
		return applied();
	}
	return rejected("command.unchanged",
		fmt::format("{}：摆放 id={} 无变化（doc 不变）", label, id));
}

CommandOutcome CellMapUiDriver::levelSelected(int delta, const char* label) {
	const Placement* at = selectedPlacement();
	if (at == nullptr)
		return rejected("command.no_selection",
			fmt::format("{}：先用“选择”工具选中一个摆放", label));
	const uint32_t id = at->id;
	const uint8_t level = clampLevel(static_cast<int>(at->level) + delta);
	if (std::optional<DocSnapshot> snapshot = session.setPlacementLevel(id, level)) {
		publishDoc(*snapshot, fmt::format("{}：摆放 id={} 层={}（doc 版本 {}）",
			label, id, static_cast<int>(level), snapshot->generation));
		return applied();
	}
	return rejected("command.unchanged",
		fmt::format("{}：摆放 id={} 无变化（doc 不变）", label, id));
}

CommandOutcome CellMapUiDriver::applyUndo() {
	if (std::optional<DocSnapshot> snapshot = session.undo()) {
		if (selectedPlacement() == nullptr)
			selected = -1;  // 撤销后选中 id 已不存在
		publishDoc(*snapshot, fmt::format("撤销 → doc 版本 {}（撤销栈 {} / 重做栈 {}）",
			snapshot->generation, session.undoDepth(), session.redoDepth()));
		return applied();
	}
	return rejected("command.undo_empty", "撤销栈为空");
}

CommandOutcome CellMapUiDriver::applyRedo() {
	if (std::optional<DocSnapshot> snapshot = session.redo()) {
		if (selectedPlacement() == nullptr)
			selected = -1;
		publishDoc(*snapshot, fmt::format("重做 → doc 版本 {}（撤销栈 {} / 重做栈 {}）",
			snapshot->generation, session.undoDepth(), session.redoDepth()));
		return applied();
	}
	return rejected("command.redo_empty", "重做栈为空");
}

CommandOutcome CellMapUiDriver::publishStyle(const DocSnapshot& snapshot) {
	publishDoc(snapshot, fmt::format("基础风格已更新（doc 版本 {}）", snapshot.generation));
	return applied();
}

CommandOutcome CellMapUiDriver::saveDocument() {
	if (savePath.empty())
		return rejected("command.save_unavailable", "保存：没有配置保存路径");
	auto saved = session.saveToFile(savePath);
	if (!saved)
		return rejected("command.save_failed",
			fmt::format("保存失败（{}）：{}", savePath, saved.error().message));
	ui.setStatus(fmt::format("已保存 {}（内容摘要 {:016x}）", savePath, *saved));
	return applied();
}

void CellMapUiDriver::publishObservation() {
	const Placement* at = selectedPlacement();
	protocol.publish(EditorPublish{
		.docGeneration = session.lastGeneration(),
		.undoDepth = static_cast<uint32_t>(session.undoDepth()),
		.redoDepth = static_cast<uint32_t>(session.redoDepth()),
		.selectedPlacement = selected,
		.selectedAsset = at != nullptr ? at->asset : 0,
		.dirty = session.dirty(),
		.selectedCellX = at != nullptr ? static_cast<int32_t>(at->cellX) : -1,
		.selectedCellZ = at != nullptr ? static_cast<int32_t>(at->cellZ) : -1,
		.selectedLevel = at != nullptr ? static_cast<int32_t>(at->level) : 0,
		.statusLine = ui.statusLine(),
		.style = session.doc().style,
	});
}

}  // namespace RGL
