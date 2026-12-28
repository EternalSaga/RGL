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
import kdxstd;
import editor_protocol;  // EditorIntents / EditorCommand / EditorPublish / CommandOutcome
import mesh_cell_map;   // CellMapStyle（P4 SetStyle 载荷）
import mesh_cell_apply;  // CellMapRuntime（场景实体原始位姿）
import mesh_cell_convert;  // planAssetConversion
import mesh_placement_tool;  // nextPlacementId
import control_dispatch; // ControlDispatcher / ControlDecision / ControlRequest
import input_types;      // InputActions（动作层快捷键边沿）
import vfx_preview;      // VfxPreviewSession（独立预览实例句柄；不写 doc）
import vfx_runtime;      // VfxRuntime（registry ctx 取；坏 id 错误串原样带回）
import kdxlogger;

namespace Knodax {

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
	// 进入试玩 = 退场编辑器预览：停止独立预览实例（不残留到玩法里）。
	clearVfxPreview();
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
		case EditorCommandKind::SetPlacementScript:
			return commandSetPlacementScript(command);
		case EditorCommandKind::AddPortal:
		case EditorCommandKind::UpdatePortal:
		case EditorCommandKind::RemovePortal:
			return commandPortal(command);
		case EditorCommandKind::AddLink:
		case EditorCommandKind::RemoveLink:
			return commandLink(command);
		case EditorCommandKind::SetCamera:
			return commandSetCamera(command);
		case EditorCommandKind::ConvertSceneAsset:
			return commandConvertSceneAsset(command);
		case EditorCommandKind::PreviewVfx:
			return commandPreviewVfx(command);
		case EditorCommandKind::StopVfxPreview:
			return commandStopVfxPreview();
	}
	return rejected("command.unknown", "未知命令");
}

CommandOutcome CellMapUiDriver::commandPreviewVfx(const EditorCommand& command) {
	if (command.vfxEffectId.empty())
		return rejected("vfx.bad_effect", "PreviewVfx 缺少 effect id 载荷");
	const auto* slot = registry.ctx().find<std::shared_ptr<VfxRuntime>>();
	if (slot == nullptr || *slot == nullptr)
		return rejected("vfx.unavailable",
			fmt::format("VFX 运行时未装配（runtime.vfx.enabled 门关；预览 '{}' 失败）",
				command.vfxEffectId));
	auto played = vfxPreview.play(**slot, session.doc(), command.vfxEffectId,
		command.vfxCasterCell[0], command.vfxCasterCell[1],
		command.vfxTargetCell[0], command.vfxTargetCell[1]);
	if (!played)
		return rejected("vfx.preview_failed", fmt::format("VFX 预览 '{}' 失败：{}",
			command.vfxEffectId, played.error()));
	ui.setStatus(fmt::format("VFX 预览 '{}'（格 {},{} → {},{}；句柄 {}）",
		command.vfxEffectId, command.vfxCasterCell[0], command.vfxCasterCell[1],
		command.vfxTargetCell[0], command.vfxTargetCell[1], vfxPreview.handle()));
	return applied();
}

CommandOutcome CellMapUiDriver::commandStopVfxPreview() {
	if (!vfxPreview.active())
		return rejected("vfx.no_preview", "停止 VFX 预览失败：没有活动的预览实例");
	const auto* slot = registry.ctx().find<std::shared_ptr<VfxRuntime>>();
	VfxRuntime* runtime = slot != nullptr && *slot != nullptr ? slot->get() : nullptr;
	vfxPreview.stop(runtime);
	ui.setStatus("VFX 预览已停止");
	return applied();
}


CommandOutcome CellMapUiDriver::commandSetPlacementScript(const EditorCommand& command) {
	if (std::optional<DocSnapshot> snapshot = session.setPlacementScript(
			command.placementId, command.placementScript)) {
		publishDoc(*snapshot, fmt::format("摆放 id={} 脚本绑定 → '{}'（doc 版本 {}）",
			command.placementId,
			command.placementScript ? *command.placementScript : std::string{"<清除>"},
			snapshot->generation));
		return applied();
	}
	return rejected("command.script_rejected",
		fmt::format("设置脚本绑定被拒绝或无变化（摆放 id={}；路径须为 data/scripts/ 下的 .lua）",
			command.placementId));
}

CommandOutcome CellMapUiDriver::commandPortal(const EditorCommand& command) {
	if (command.kind == EditorCommandKind::RemovePortal) {
		if (!command.portalId)
			return rejected("command.invalid_payload", "RemovePortal 缺少 portalId 载荷");
		if (std::optional<DocSnapshot> snapshot = session.removePortal(*command.portalId)) {
			publishDoc(*snapshot, fmt::format("删除 portal id={}（doc 版本 {}）",
				*command.portalId, snapshot->generation));
			return applied();
		}
		return rejected("command.portal_rejected",
			fmt::format("删除 portal id={} 失败（不存在）", *command.portalId));
	}
	if (!command.portal)
		return rejected("command.invalid_payload", "portal 命令缺少 portal 载荷");
	const bool adding = command.kind == EditorCommandKind::AddPortal;
	std::optional<DocSnapshot> snapshot = adding
		? session.addPortal(*command.portal) : session.updatePortal(*command.portal);
	if (!snapshot)
		return rejected("command.portal_rejected", adding
			? "新增 portal 被拒绝（非法格/层/交互距离/目标场景）"
			: fmt::format("更新 portal id={} 被拒绝或无变化", command.portal->id));
	publishDoc(*snapshot, adding
		? fmt::format("新增 portal（doc 版本 {}）", snapshot->generation)
		: fmt::format("更新 portal id={}（doc 版本 {}）", command.portal->id,
			snapshot->generation));
	return applied();
}

CommandOutcome CellMapUiDriver::commandLink(const EditorCommand& command) {
	if (!command.link)
		return rejected("command.invalid_payload", "link 命令缺少 link 载荷");
	const bool adding = command.kind == EditorCommandKind::AddLink;
	std::optional<DocSnapshot> snapshot = adding
		? session.addLink(*command.link) : session.removeLink(*command.link);
	if (!snapshot)
		return rejected("command.link_rejected", adding
			? "新增 link 被拒绝（端点越界/自环/重复/非法 kind）" : "删除 link 失败（不存在）");
	publishDoc(*snapshot, adding
		? fmt::format("新增 link（doc 版本 {}）", snapshot->generation)
		: fmt::format("删除 link（doc 版本 {}）", snapshot->generation));
	return applied();
}

CommandOutcome CellMapUiDriver::commandSetCamera(const EditorCommand& command) {
	CellMapStyle next = session.doc().style.value_or(CellMapStyle{});
	next.camera = command.camera;
	const std::optional<CellMapStyle> finalStyle = next.hasAny()
		? std::optional<CellMapStyle>{std::move(next)} : std::nullopt;
	if (std::optional<DocSnapshot> snapshot = session.setStyle(finalStyle)) {
		publishDoc(*snapshot, fmt::format("摄像机覆盖已{}（doc 版本 {}）",
			command.camera ? "更新" : "清除", snapshot->generation));
		return applied();
	}
	return rejected("command.camera_rejected", "摄像机覆盖被拒绝或无变化");
}

CommandOutcome CellMapUiDriver::commandConvertSceneAsset(const EditorCommand& command) {
	if (!runtime)
		return rejected("command.no_runtime", "转换场景实体：装配期池快照不在场");
	const uint32_t asset = command.convertAsset;
	const PlacementAssetInfo* info = nullptr;
	for (const PlacementAssetInfo& entry : catalog->entries)
		if (entry.asset == asset) {
			info = &entry;
			break;
		}
	if (info == nullptr)
		return rejected("convert.no_asset",
			fmt::format("转换场景实体：资产目录里没有 asset={}", asset));
	const CellMapRuntime::Pool* pool = nullptr;
	for (const CellMapRuntime::Pool& candidate : runtime->pools)
		if (candidate.asset == asset) {
			pool = &candidate;
			break;
		}
	if (pool == nullptr || pool->baseTransforms.size() != pool->slots.size()
		|| pool->baseTransforms.empty())
		return rejected("convert.no_pool",
			fmt::format("转换场景实体：asset={} 没有可用池/装配期原始位姿", asset));
	return commitConvertedAsset(command, *info, *pool);
}

namespace {

/** 收集转换预览的吸附提示（非空 = 需二次确认）。 */
std::string conversionWarnings(const std::vector<PlacementConversionPreview>& plan) {
	std::string warnings;
	for (const PlacementConversionPreview& preview : plan)
		for (const std::string& warning : preview.warnings) {
			if (!warnings.empty())
				warnings += "；";
			warnings += warning;
		}
	return warnings;
}

/** 把转换计划落成 Add 批量命令；id 空间耗尽返回 nullopt。 */
std::optional<CellMapCommand> conversionBatch(const CellMap& map,
	const std::vector<PlacementConversionPreview>& plan, uint32_t& firstId) {
	const auto next = nextPlacementId(map);
	if (!next)
		return std::nullopt;
	uint32_t nextId = *next;
	CellMapCommand batch;
	firstId = 0;
	for (const PlacementConversionPreview& preview : plan) {
		if (nextId == 0 || nextId >= kNoPlacement)
			return std::nullopt;
		Placement p = preview.placement;
		p.id = nextId++;
		if (firstId == 0)
			firstId = p.id;
		batch.placements.push_back(PlacementEdit{
			.kind = PlacementChangeKind::Add, .after = std::move(p)});
	}
	return batch;
}

}  // namespace

CommandOutcome CellMapUiDriver::commitConvertedAsset(const EditorCommand& command,
	const PlacementAssetInfo& info, const CellMapRuntime::Pool& pool) {
	for (const Placement& existing : session.doc().placements)
		if (existing.asset == info.asset)
			return rejected("convert.already_converted",
				fmt::format("转换场景实体：asset={} 已有 placement（不重复转换；可先删除/撤销）",
					info.asset));
	auto plan = planAssetConversion(session.doc(), info, pool.baseTransforms);
	if (!plan)
		return rejected("convert.rejected", plan.error());
	const std::string warnings = conversionWarnings(*plan);
	if (!warnings.empty() && !command.convertConfirmed)
		return rejected("convert.needs_confirm",
			fmt::format("转换场景实体需确认（{}）：{}", info.name, warnings));
	uint32_t firstId = 0;
	auto batch = conversionBatch(session.doc(), *plan, firstId);
	if (!batch)
		return rejected("convert.id_exhausted", "转换场景实体：placement id 空间耗尽");
	std::optional<DocSnapshot> snapshot = session.apply(std::move(*batch));
	if (!snapshot)
		return rejected("convert.rejected", "转换场景实体被会话拒绝（doc 不变）");
	selected = static_cast<int64_t>(firstId);
	std::string note = fmt::format("场景实体转 Placement：asset={} 共 {} 条（doc 版本 {}）",
		info.asset, plan->size(), snapshot->generation);
	if (!warnings.empty())
		note += "；吸附提示：" + warnings;
	publishDoc(*snapshot, std::move(note));
	return applied();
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
		.selectedWidth = at != nullptr ? at->width : uint16_t{0},
		.selectedDepth = at != nullptr ? at->depth : uint16_t{0},
		.selectedYaw = at != nullptr ? at->yaw : uint16_t{0},
		.statusLine = ui.statusLine(),
		.style = session.doc().style,
		.selectedScript = at != nullptr && at->script ? *at->script : std::string{},
		.portals = session.doc().portals,
		.links = session.doc().links,
		.convertedAssets = convertedAssets(),
	});
}

std::vector<uint32_t> CellMapUiDriver::convertedAssets() const {
	std::vector<uint32_t> out;
	for (const Placement& p : session.doc().placements)
		out.push_back(p.asset);
	std::ranges::sort(out);
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

}  // namespace Knodax
