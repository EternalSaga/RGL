module;
#include <imgui.h>
/**
 * main:cell_overlay —— CellMap 编辑器的**画面内叠加层绘制**（module main:cell_overlay;）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * wx 面板（`main:cell_panel`）保留全部按钮/下拉/状态显示，本分区**不复刻其中任何一样**：
 * 它存在的唯一理由是移动摆放要贴着 3D 物体直接操作。本分区只画驱动发布的量：选中摆放旁的
 * X/Z/Y 三根箭头（悬停或拖动中的那根提亮）与拖动辅助线（格线、目标足迹轮廓、步数小字）。
 * 箭头命中、拖动目标推进、松手提交全部归引擎线程的 `CellMapUiDriver`（`main:cell_map_ui`）
 * ——本分区不碰 `CellMapSession`、不写 registry 组件、不认识相机（投影由驱动侧发布）。
 * 失效形态分两条独立轴：箭头没画（本分区没挂上）vs 点了箭头没动静（驱动的命中/提交链断），
 * 与渲染状态无关，所以本分区不 import 任何渲染/ECS 类型。
 *
 * ## 为什么没有窗口
 * 箭头和辅助线只用 `ImDrawList` 画，不建任何 ImGui 窗口：没有窗口就没有 `WantCaptureMouse`，
 * 事件照常进 `InputSnapshot`，驱动才能读到同一个左键边沿。本回调把
 * `io.WantCaptureMouse` 原样转存进 `EditorUiLink::pointerCaptured`（它唯一的写出量）：
 * 调试窗口盖住箭头时驱动据此不认领，点击仍归窗口。
 *
 * ## 绘制口径
 * 箭头端点、悬停轴、拖动轴与辅助线全部是驱动每帧发布的只读量；本分区只决定颜色/粗细/层序
 *（辅助线在箭头下面，步数小字在最上面）。驱动不发布辅助线（不拖动）时一行都不画。
 */
export module main:cell_overlay;

import rlstd;
import editor_ui_link;  // EditorUiLink / EditorGizmoAxis / EditorDragGuide

namespace RGL {

namespace {

/** 箭头头全长（像素；不足箭头长的部分截断由绘制处自己夹）。 */
constexpr float kGizmoHeadLengthPx = 14.0f;

/** 一根已发布的箭头（屏幕空间；dir/length 在读量时算好）。 */
struct GizmoArrow {
	EditorGizmoAxis axis = EditorGizmoAxis::None;
	ImVec2 origin{};
	ImVec2 end{};
	ImVec2 dir{};
	float length = 0.0f;
	ImU32 color = 0;
};

/** 读驱动发布的箭头几何（退化轴终点与原点重合，在这里剔掉）。 */
int readArrows(const EditorUiLink& ui, GizmoArrow* out) {
	if (!ui.gizmoValid.load())
		return 0;
	const ImVec2 origin{ui.gizmoOriginX.load(), ui.gizmoOriginY.load()};
	struct ArrowSpec {
		EditorGizmoAxis axis;
		std::atomic<float> EditorUiLink::*endX;
		std::atomic<float> EditorUiLink::*endY;
		ImU32 color;
	};
	constexpr ArrowSpec kSpecs[] = {
		{EditorGizmoAxis::CellX, &EditorUiLink::gizmoXEndX, &EditorUiLink::gizmoXEndY,
			IM_COL32(255, 96, 96, 255)},
		{EditorGizmoAxis::CellZ, &EditorUiLink::gizmoZEndX, &EditorUiLink::gizmoZEndY,
			IM_COL32(96, 168, 255, 255)},
		{EditorGizmoAxis::Level, &EditorUiLink::gizmoYEndX, &EditorUiLink::gizmoYEndY,
			IM_COL32(96, 255, 150, 255)},
	};
	int count = 0;
	for (const ArrowSpec& spec : kSpecs) {
		const ImVec2 end{(ui.*spec.endX).load(), (ui.*spec.endY).load()};
		const float dx = end.x - origin.x;
		const float dy = end.y - origin.y;
		const float length = std::sqrt(dx * dx + dy * dy);
		if (!(length >= 1.0f) || !std::isfinite(length))
			continue;  // 退化轴（投影方向近零）：这一帧不画
		out[count++] = GizmoArrow{.axis = spec.axis, .origin = origin, .end = end,
			.dir = ImVec2{dx / length, dy / length}, .length = length, .color = spec.color};
	}
	return count;
}

/** 画一根箭头：线 + 三角头；hot（悬停/拖动中）时加粗提亮并点亮终点。 */
void drawArrow(ImDrawList* draw, const GizmoArrow& arrow, bool hot) {
	const ImU32 color = hot ? IM_COL32(255, 255, 255, 255) : arrow.color;
	draw->AddLine(arrow.origin, arrow.end, color, hot ? 5.0f : 3.5f);
	const float head = std::min(kGizmoHeadLengthPx, arrow.length * 0.45f);
	const ImVec2 back{arrow.end.x - arrow.dir.x * head, arrow.end.y - arrow.dir.y * head};
	const ImVec2 perp{-arrow.dir.y * head * 0.45f, arrow.dir.x * head * 0.45f};
	draw->AddTriangleFilled(arrow.end, ImVec2{back.x + perp.x, back.y + perp.y},
		ImVec2{back.x - perp.x, back.y - perp.y}, color);
	if (hot)
		draw->AddCircleFilled(arrow.end, 4.0f, color);
}

/**
 * 画拖动辅助线：格线淡而细、目标足迹轮廓亮而粗，最后画步数小字（压在最上层）。
 * 端点都是驱动算好的帧缓冲像素，本函数不做任何投影或裁剪。
 */
void drawDragGuide(ImDrawList* drawList, const EditorDragGuide& guide) {
	for (const EditorGuideLine& line : guide.lines) {
		const bool outline = line.kind == EditorGuideLineKind::TargetOutline;
		drawList->AddLine(ImVec2{line.x0, line.y0}, ImVec2{line.x1, line.y1},
			outline ? IM_COL32(255, 214, 64, 230) : IM_COL32(255, 255, 255, 54),
			outline ? 2.5f : 1.0f);
	}
	for (const EditorGuideText& label : guide.labels)
		drawList->AddText(ImVec2{label.x, label.y}, IM_COL32(255, 236, 120, 255),
			label.text.c_str());
}

}  // namespace

/**
 * 造叠加层绘制回调（`ImGuiLayer::setCustomDraw` 的唯一装配者：`main:imgui_wiring`）。
 *
 * 回调每帧跑在 imgui NewFrame 与 Render 之间：只读驱动发布的箭头几何/轴/辅助线，
 * 只写 `EditorUiLink::pointerCaptured`；不建窗口、不碰会话/相机/渲染状态。
 * @param ui 编辑器命令/状态面（与 wx 面板共享同一枚；空 = 返回空回调，不画）
 * @return 绘制回调；ui 为空时为空 std::function（= ImGuiLayer 不画叠加层）
 */
export std::function<void()> makeCellOverlayDraw(std::shared_ptr<EditorUiLink> ui) {
	if (!ui)
		return {};
	return [ui = std::move(ui)] {
		// 唯一的写出量：调试窗口是否抓着鼠标。驱动在按下箭头前读它让位；
		// 即使这一帧不画箭头也要写，否则切回选择工具时会读到旧值。
		ui->pointerCaptured = ImGui::GetIO().WantCaptureMouse;
		ImDrawList* drawList = ImGui::GetForegroundDrawList();
		drawDragGuide(drawList, ui->dragGuide());
		if (ui->tool.load() != EditorTool::Select)
			return;
		GizmoArrow arrows[3];
		const int count = readArrows(*ui, arrows);
		if (count == 0)
			return;
		const bool active = ui->gizmoActive.load();
		const EditorGizmoAxis hot = active ? ui->gizmoAxis.load()
			: ui->gizmoHoverAxis.load();
		for (int i = 0; i < count; ++i)
			drawArrow(drawList, arrows[i], arrows[i].axis == hot);
		drawList->AddCircleFilled(arrows[0].origin, 4.0f, IM_COL32(255, 255, 255, 235));
	};
}

}  // namespace RGL
