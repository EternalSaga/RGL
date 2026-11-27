module;
#include <entt/entt.hpp>
#include <fmt/format.h>
#include <glm/glm.hpp>
/**
 * main:mesh_doc_ui —— 编辑器会话的**交互驱动**（模块 main 的分区实现单元）。
 *
 * ## 这条缝的判据
 * `main:mesh_doc` 管通道接线（装配期建会话、帧首 takeDoc→apply→takeView），
 * `main:mesh_doc_probe` 是**无头验收脚本**（RGL_EDITOR_PROBE，正式编辑器上线后删）。
 * 本分区是两者之间的第三件东西：把 wx 面板的水平量（工具/层高）与视口的鼠标动作
 * 翻成会话命令（笔画 / 拾取 / 推箱 / 撤销），并把结果发布成 doc/view 快照。
 * 它不建窗口、不碰 wx 控件、不写 registry 组件（只读相机、写 CameraFollowTarget）。
 *
 * ## 输入口径
 * 左键 = 当前工具（选择或笔画），直接从 `InputSnapshot.mouseButtons` 取边沿；右键盘/滚轮
 * 归相机（`input_editor.lua` 里 orbit=右键）。这样编辑器不依赖“动作名有没有被配置出来”：
 * 即使配置缺文件、回落普通 input.lua，笔画仍能工作（只是左键会同时转相机，启动日志会喊）。
 *
 * ## 一笔的原则
 * 落笔 → 拖动 → 松手 = 一条撤销步；拖动中每批都 `publishDoc`（画面跟着变），松手只
 * `endStroke`（会话契约）。补线/去重在 `MeshDocStroke`，本文件只把“这一批新增格”交给
 * 会话；拾取未命中 = `stroke.miss()`（断笔，不横跨空洞补线）。
 *
 * ## 不做什么
 * 不持 doc（会话持）、不存历史（会话存）、不做第二套拾取（`pickCellAt` 与探针同源）、
 * 不把相机姿态写回引擎（拾取直接用 registry 里的渲染相机，天然同源）。
 */
export module main:mesh_doc_ui;

import main;
import :mesh_doc_probe;     // pickCellAt / fillCameraSnapshot（与无头探针同一份拾取/相机投影）
import rlstd;
import ecs;                  // WindowExtent / RenderExtent（鼠标换算到渲染像素）
import editor_channel;      // EditorChannel / DocSnapshot / ViewSnapshot
import mesh_doc;            // MeshDoc
import mesh_editor_session; // MeshEditorSession / BrushMode
import mesh_doc_stroke;     // MeshDocStroke
import mesh_doc_pick;       // MeshDocHit
import mesh_grid_rules;     // GridDir / planPush / gridBlockName
import editor_ui_link;      // EditorUiLink / EditorTool
import input_types;         // InputSnapshot / MouseButton
import camera;              // Camera / CameraFollowTarget
import rllogger;

namespace RGL {

/**
 * 编辑器交互驱动：每个帧首（doc 通道 drain 内）调用一次 `tick`。
 *
 * 生命周期 = 一次编辑器会话；引用成员由 `main:mesh_doc` 的闭包持有。
 */
export class MeshDocUiDriver {
public:
	/**
	 * @param registry 场景 registry（读相机/输入/尺寸，写 CameraFollowTarget）
	 * @param channel  doc/view 通道（发布快照）
	 * @param ui       外壳命令/状态面（原子量）
	 * @param session  编辑器会话（doc 权威副本 + 命令栈）
	 * @param stroke   一笔拖动的路径状态
	 */
	MeshDocUiDriver(entt::registry& registry, EditorChannel& channel, EditorUiLink& ui,
		MeshEditorSession& session, MeshDocStroke& stroke, int64_t initialSelection = -1)
		: registry(registry), channel(channel), ui(ui), session(session), stroke(stroke),
		  lastUndo(ui.undoRequest.load()), lastRedo(ui.redoRequest.load()),
		  lastPush(ui.pushRequest.load()), selected(initialSelection) {}

	/** 本帧交互（帧首、eventSystem 之后调用；相机与鼠标快照都是本帧最新值）。 */
	void tick(uint64_t frame);

private:
	/** 鼠标逻辑坐标 → 渲染像素（视口窗口与 swapchain 的 render_scale 可能不同）。 */
	[[nodiscard]] glm::vec2 cursorPixel() const;
	/** 当前工具对应的笔刷（Select 不参与笔画）。 */
	[[nodiscard]] BrushMode brushMode() const;
	/** 选中格中心（相机跟随点；道具/柱子顶面往上半格）。 */
	[[nodiscard]] glm::dvec3 cellCenter(uint32_t cell) const;
	/** 发布一版 view（选中变化或相机变化；docGeneration = 当前会话序号）。 */
	void publishView();
	/** 更新外壳可见的会话状态（发布序号/撤销深度/选中格）。 */
	void publishStatus();
	/** 发布一版 doc 并更新状态行。 */
	void publishDoc(const DocSnapshot& snapshot, std::string note);

	/** 处理左键：选择工具 = 拾取；笔画工具 = 落笔/拖动/松手。 */
	void handleLeftButton(bool pressed, bool held, bool released, glm::vec2 pixel);
	/** 光标处拾取（未命中 = 空）。 */
	[[nodiscard]] std::optional<MeshDocHit> hitAt(glm::vec2 pixel) const;
	/** 选择工具：命中 = 选中，未命中 = 清空；发布 view。 */
	void selectAt(std::optional<MeshDocHit> hit);
	/** 笔画工具：落笔（第一格没有实际改动 = 取消整笔）。 */
	void beginStroke(glm::vec2 pixel);
	/** 笔画工具：拖动（补线交给 MeshDocStroke；拖出网格断笔）。 */
	void dragStroke(glm::vec2 pixel);
	/** 松手：整笔压成一条撤销步。 */
	void releaseStroke();
	/** 处理面板的计数信号（撤销/重做/推箱）。 */
	void handleCommands();
	/** 撤销/重做计数信号。 */
	void handleUndoRedo();
	/** 推箱计数信号（先按规则判定，拒绝时点名原因）。 */
	void handlePush();
	/** 相机跟随选中格（每帧把目标点写进 CameraFollowTarget）。 */
	void updateFollow();

	entt::registry& registry;
	EditorChannel& channel;
	EditorUiLink& ui;
	MeshEditorSession& session;
	MeshDocStroke& stroke;

	uint32_t lastUndo = 0;
	uint32_t lastRedo = 0;
	uint32_t lastPush = 0;
	bool leftHeld = false;      ///< 上一帧左键 level（边沿用）
	bool strokeActive = false;  ///< 本笔是否已 beginStroke
	int64_t selected = -1;      ///< doc 格子 id；-1 = 无
	uint64_t viewSeq = 1;       ///< view 发布序号（装配期首版已用 1；与 doc 序号独立）
};

// 模块内部链接（不 export）：被导出的内联成员使用，放匿名 namespace 会触发
// -WTU-local-entity-exposure（先例 = mesh_editor_session 的 insertPropSorted）。
/** 工具 → 会话笔刷（Select 不应走到这里；返回 Set 只为穷尽枚举）。 */
BrushMode brushOf(EditorTool tool) {
	switch (tool) {
		case EditorTool::Raise: return BrushMode::Raise;
		case EditorTool::Lower: return BrushMode::Lower;
		case EditorTool::Set: return BrushMode::Set;
		case EditorTool::Place: return BrushMode::Place;
		case EditorTool::Select: break;
	}
	return BrushMode::Set;
}

inline BrushMode MeshDocUiDriver::brushMode() const {
	return brushOf(ui.tool.load());
}

inline glm::vec2 MeshDocUiDriver::cursorPixel() const {
	const auto& snapshot = registry.ctx().get<InputSnapshot>();
	const auto& window = registry.ctx().get<WindowExtent>();
	const auto& render = registry.ctx().get<RenderExtent>();
	// 鼠标坐标是**前端逻辑点**（Wayland 下 wx 按逻辑点给；X11 下恒像素）：
	// 先乘 displayScale 到缓冲像素，再按 render_scale 换到渲染网格。
	const float uiScale = registry.ctx().get<WindowScale>().value;
	const float sx = window.width > 0 ? static_cast<float>(render.width)
			/ static_cast<float>(window.width) : 1.0f;
	const float sy = window.height > 0 ? static_cast<float>(render.height)
			/ static_cast<float>(window.height) : 1.0f;
	return {snapshot.mousePos.x * uiScale * sx, snapshot.mousePos.y * uiScale * sy};
}

inline glm::dvec3 MeshDocUiDriver::cellCenter(uint32_t cell) const {
	const MeshDoc& doc = session.doc();
	if (doc.width == 0 || cell >= doc.heights.size())
		return {0.0, 0.0, 0.0};
	const double row = static_cast<double>(cell / doc.width);
	const double col = static_cast<double>(cell % doc.width);
	return {doc.originX + (col + 0.5) * doc.spacing,
		static_cast<double>(doc.heights[cell]) + 0.5,
		doc.originZ + (row + 0.5) * doc.spacing};
}

inline void MeshDocUiDriver::publishDoc(const DocSnapshot& snapshot, std::string note) {
	channel.publishDoc(snapshot);
	publishStatus();
	if (!note.empty())
		ui.setStatus(std::move(note));
	publishView();
}

inline void MeshDocUiDriver::publishStatus() {
	ui.docGeneration = session.lastGeneration();
	ui.undoDepth = static_cast<uint32_t>(session.undoDepth());
	ui.redoDepth = static_cast<uint32_t>(session.redoDepth());
	ui.selectedCell = selected;
}

inline void MeshDocUiDriver::publishView() {
	ViewSnapshot view;
	view.generation = ++viewSeq;
	view.docGeneration = session.lastGeneration();
	fillCameraSnapshot(view.camera, registry.ctx().get<Camera>());
	if (selected >= 0)
		view.selection = {static_cast<uint64_t>(selected)};
	channel.publishView(std::move(view));
}

inline void MeshDocUiDriver::updateFollow() {
	auto& follow = registry.ctx().get<CameraFollowTarget>();
	const bool active = ui.followSelected.load() && selected >= 0;
	follow.valid = active;
	if (active)
		follow.point = cellCenter(static_cast<uint32_t>(selected));
}

inline void MeshDocUiDriver::handleUndoRedo() {
	const uint32_t undo = ui.undoRequest.load();
	if (undo != lastUndo) {
		lastUndo = undo;
		if (std::optional<DocSnapshot> snapshot = session.undo())
			publishDoc(*snapshot, fmt::format("撤销 → doc 版本 {}（撤销栈 {} / 重做栈 {}）",
				snapshot->generation, session.undoDepth(), session.redoDepth()));
		else
			ui.setStatus(strokeActive ? "拖动中不能撤销（先松手）" : "撤销栈为空");
	}
	const uint32_t redo = ui.redoRequest.load();
	if (redo != lastRedo) {
		lastRedo = redo;
		if (std::optional<DocSnapshot> snapshot = session.redo())
			publishDoc(*snapshot, fmt::format("重做 → doc 版本 {}（撤销栈 {} / 重做栈 {}）",
				snapshot->generation, session.undoDepth(), session.redoDepth()));
		else
			ui.setStatus(strokeActive ? "拖动中不能重做（先松手）" : "重做栈为空");
	}
}

inline void MeshDocUiDriver::handlePush() {
	const uint32_t push = ui.pushRequest.load();
	if (push == lastPush)
		return;
	lastPush = push;
	if (selected < 0) {
		ui.setStatus("推箱：先在视口里用“选择”工具点中一格道具");
		return;
	}
	const auto plan = planPush(session.doc(), static_cast<uint32_t>(selected), ui.pushDir.load());
	if (!plan) {
		ui.setStatus(fmt::format("推箱被规则拒绝：{}（doc 不变）", gridBlockName(plan.error())));
		return;
	}
	std::optional<DocSnapshot> snapshot = session.pushProp(static_cast<uint32_t>(selected),
		ui.pushDir.load());
	if (!snapshot)
		return;
	const uint32_t from = static_cast<uint32_t>(selected);
	selected = static_cast<int64_t>(plan->to);
	publishDoc(*snapshot, fmt::format("推箱 doc id {} → {}（doc 版本 {}）", from, plan->to,
		snapshot->generation));
}

inline void MeshDocUiDriver::handleCommands() {
	handleUndoRedo();
	handlePush();
}

inline std::optional<MeshDocHit> MeshDocUiDriver::hitAt(glm::vec2 pixel) const {
	return pickCellAt(registry, registry.ctx().get<Camera>(), session.doc(), pixel);
}

inline void MeshDocUiDriver::selectAt(std::optional<MeshDocHit> hit) {
	selected = hit ? static_cast<int64_t>(hit->cell) : -1;
	publishStatus();
	publishView();
	if (!hit) {
		ui.setStatus("点到了空处：取消选中");
		return;
	}
	ui.setStatus(fmt::format("选中 doc id={}（高度 {}）", hit->cell,
		session.doc().heights[hit->cell]));
}

inline void MeshDocUiDriver::beginStroke(glm::vec2 pixel) {
	const std::optional<MeshDocHit> hit = hitAt(pixel);
	if (!hit) {
		ui.setStatus("没点中格子（拖出网格 = 断笔）");
		return;
	}
	if (!stroke.press(hit->cell)) {
		ui.setStatus("上一笔还没松手（笔画状态异常）");
		return;
	}
	session.beginStroke();
	const uint32_t cell = hit->cell;
	if (std::optional<DocSnapshot> snapshot = session.strokeTo(
		std::span<const uint32_t>(&cell, 1), brushMode(), ui.brushHeight.load())) {
		selected = static_cast<int64_t>(cell);
		strokeActive = true;
		publishDoc(*snapshot, fmt::format("落笔 doc id={}（doc 版本 {}）", cell,
			snapshot->generation));
		return;
	}
	// 本笔第一格没有实际改动（设成同样的高度 / 已占用格放道具）：整笔取消，不进撤销栈。
	session.cancelStroke();
	stroke.release();
	ui.setStatus("这一格没有可改的内容（doc 不变）");
}

inline void MeshDocUiDriver::dragStroke(glm::vec2 pixel) {
	const std::optional<MeshDocHit> hit = hitAt(pixel);
	if (!hit) {
		stroke.miss();
		return;
	}
	const std::span<const uint32_t> cells = stroke.moveTo(hit->cell);
	if (cells.empty())
		return;
	selected = static_cast<int64_t>(hit->cell);
	if (std::optional<DocSnapshot> snapshot = session.strokeTo(cells, brushMode(),
		ui.brushHeight.load()))
		publishDoc(*snapshot, fmt::format("拖过 {} 格（doc 版本 {}）", cells.size(),
			snapshot->generation));
}

inline void MeshDocUiDriver::releaseStroke() {
	const size_t touched = stroke.release();
	const bool committed = session.endStroke();
	strokeActive = false;
	publishStatus();
	publishView();
	ui.setStatus(fmt::format("松手：本笔碰 {} 格，{}", touched,
		committed ? "已压成 1 条撤销步" : "没有实际改动"));
}

inline void MeshDocUiDriver::handleLeftButton(bool pressed, bool held, bool released,
	glm::vec2 pixel) {
	if (pressed) {
		if (ui.tool.load() == EditorTool::Select)
			selectAt(hitAt(pixel));
		else
			beginStroke(pixel);
		return;
	}
	if (!strokeActive)
		return;
	if (held)
		dragStroke(pixel);
	else if (released)
		releaseStroke();
}

inline void MeshDocUiDriver::tick(uint64_t frame) {
	(void)frame;
	handleCommands();

	const auto& snapshot = registry.ctx().get<InputSnapshot>();
	const bool left = snapshot.mouseButtons[static_cast<size_t>(MouseButton::Left)];
	const bool pressed = left && !leftHeld;
	const bool released = !left && leftHeld;
	leftHeld = left;
	handleLeftButton(pressed, left, released, cursorPixel());

	updateFollow();
	publishStatus();
	if (auto* logger = RLLogger::getInstance()) {
		// 低频可见性：静止时每 600 帧点名一次当前工具/选中，排障时能分清
		// “命令没到”与“到了但规则拒绝”（后者有单独的状态行）。
		if (frame % 600 == 1)
			logger->debug("editor[wx]: 工具={} 选中={} doc gen={} undo={} redo={}",
				static_cast<int>(ui.tool.load()), selected, session.lastGeneration(),
				session.undoDepth(), session.redoDepth());
	}
}

}  // namespace RGL