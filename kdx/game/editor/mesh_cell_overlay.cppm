/**
 * mesh_cell_overlay —— CellMap 编辑器画面内叠加层的**中性绘制原语构建**（kdxeditor）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * 编辑器语义（三向箭头颜色/热点、拖动辅助线样式、放置工具不画箭头）住在 kdxeditor；本模块
 * 只把 `EditorUiLink` 上驱动发布的只读量翻成 `OverlayFrame`（屏幕线段/三角/圆/文字），
 * 不 include ImGui、不建窗口、不碰会话/相机/registry。`editor::imgui`（game/editor 的包装）负责把
 * 中性原语画到 ImGui 前景层；app 只做注册。内核（kdxbase/kdxgfx/kdxscene/kdxframe）零 ImGui 依赖。
 *
 * ## 口径
 * 箭头端点、悬停轴、拖动轴与辅助线全部是驱动每帧发布的只读量；本模块只决定颜色/粗细/
 * 图元尺寸。箭头先由 `readCellGizmoAxes` 剔掉退化轴；`dragGuide` 为空时没有格线/轮廓/小字。
 */
export module mesh_cell_overlay;

import kdxstd;
import editor_ui_link;    // EditorUiLink / EditorGizmoAxis / EditorDragGuide
import mesh_cell_support; // readCellGizmoAxes / kCellGizmoArrowLengthPx
import mesh_placement_tool;  // ScreenPoint / GizmoArrowScreen（CellGizmoScreenAxes 的字段类型）
import overlay_primitives;  // OverlayFrame / OverlayLine / OverlayTriangle / OverlayCircle / OverlayText

namespace Knodax {

namespace {

/** 箭头头全长（像素；不足箭头长的部分截断由绘制处自己夹）。 */
constexpr float kGizmoHeadLengthPx = 14.0f;

/** 一根已解析的箭头（屏幕空间；dir/length 从原点/终点算好）。 */
struct GizmoArrow {
	EditorGizmoAxis axis = EditorGizmoAxis::None;
	ScreenPoint origin{};
	ScreenPoint end{};
	float dirX = 0.0f;
	float dirY = 0.0f;
	float length = 0.0f;
	OverlayColor color{};
};

/** 轴的常态颜色（悬停/拖动时统一提亮成白色）。 */
OverlayColor axisColor(EditorGizmoAxis axis) {
	switch (axis) {
		case EditorGizmoAxis::CellX: return overlayRgba(255, 96, 96, 255);
		case EditorGizmoAxis::CellZ: return overlayRgba(96, 168, 255, 255);
		case EditorGizmoAxis::Level: return overlayRgba(96, 255, 150, 255);
		case EditorGizmoAxis::None: break;
	}
	return overlayRgba(255, 255, 255, 255);
}

/** 读驱动发布的箭头几何并转成带方向的箭头表；退化轴已由支持面剔掉。 */
int readArrows(const EditorUiLink& ui, GizmoArrow* out) {
	const CellGizmoScreenAxes axes = readCellGizmoAxes(ui);
	int count = 0;
	for (int i = 0; i < axes.count; ++i) {
		const GizmoArrowScreen& src = axes.arrows[i];
		const float dx = src.end.x - src.origin.x;
		const float dy = src.end.y - src.origin.y;
		const float length = std::sqrt(dx * dx + dy * dy);
		if (!(length >= 1.0f) || !std::isfinite(length))
			continue;
		out[count++] = GizmoArrow{.axis = axes.axes[i], .origin = src.origin, .end = src.end,
			.dirX = dx / length, .dirY = dy / length, .length = length,
			.color = axisColor(axes.axes[i])};
	}
	return count;
}

/** 追加一根箭头：线 + 三角头；hot（悬停/拖动中）时加粗提亮并点亮终点。 */
void appendArrow(OverlayFrame& frame, const GizmoArrow& arrow, bool hot) {
	const OverlayColor color = hot ? overlayRgba(255, 255, 255, 255) : arrow.color;
	frame.lines.push_back(OverlayLine{
		.a = OverlayPoint{.x = arrow.origin.x, .y = arrow.origin.y},
		.b = OverlayPoint{.x = arrow.end.x, .y = arrow.end.y},
		.thickness = hot ? 5.0f : 3.5f,
		.color = color});
	const float head = std::min(kGizmoHeadLengthPx, arrow.length * 0.45f);
	const OverlayPoint back{
		.x = arrow.end.x - arrow.dirX * head,
		.y = arrow.end.y - arrow.dirY * head};
	const float perpX = -arrow.dirY * head * 0.45f;
	const float perpY = arrow.dirX * head * 0.45f;
	frame.triangles.push_back(OverlayTriangle{
		.a = OverlayPoint{.x = arrow.end.x, .y = arrow.end.y},
		.b = OverlayPoint{.x = back.x + perpX, .y = back.y + perpY},
		.c = OverlayPoint{.x = back.x - perpX, .y = back.y - perpY},
		.color = color});
	if (hot)
		frame.circles.push_back(OverlayCircle{
			.center = OverlayPoint{.x = arrow.end.x, .y = arrow.end.y},
			.radius = 4.0f,
			.color = color});
}

/** 追加拖动辅助线：格线淡而细、目标足迹轮廓亮而粗，步数小字进文字表。 */
void appendDragGuide(OverlayFrame& frame, const EditorDragGuide& guide) {
	for (const EditorGuideLine& line : guide.lines) {
		const bool outline = line.kind == EditorGuideLineKind::TargetOutline;
		frame.lines.push_back(OverlayLine{
			.a = OverlayPoint{.x = line.x0, .y = line.y0},
			.b = OverlayPoint{.x = line.x1, .y = line.y1},
			.thickness = outline ? 2.5f : 1.0f,
			.color = outline ? overlayRgba(255, 214, 64, 230)
				: overlayRgba(255, 255, 255, 54)});
	}
	for (const EditorGuideText& label : guide.labels)
		frame.texts.push_back(OverlayText{
			.pos = OverlayPoint{.x = label.x, .y = label.y},
			.text = label.text,
			.color = overlayRgba(255, 236, 120, 255)});
}

}  // namespace

/**
 * 构造一帧 CellMap 编辑器叠加原语（kdxframe 的通用叠加层消费）。
 * @param ui 编辑器命令/状态面（驱动每帧发布的箭头几何/轴/辅助线）
 * @return 中性绘制原语；没有可画内容时 empty()
 */
export OverlayFrame buildCellOverlayFrame(const EditorUiLink& ui) {
	OverlayFrame frame;
	appendDragGuide(frame, ui.dragGuide());
	if (ui.tool.load() != EditorTool::Select)
		return frame;
	GizmoArrow arrows[3];
	const int count = readArrows(ui, arrows);
	if (count == 0)
		return frame;
	const bool active = ui.gizmoActive.load();
	const EditorGizmoAxis hot = active ? ui.gizmoAxis.load() : ui.gizmoHoverAxis.load();
	for (int i = 0; i < count; ++i)
		appendArrow(frame, arrows[i], arrows[i].axis == hot);
	frame.circles.push_back(OverlayCircle{
		.center = OverlayPoint{.x = arrows[0].origin.x, .y = arrows[0].origin.y},
		.radius = 4.0f,
		.color = overlayRgba(255, 255, 255, 235)});
	return frame;
}

}  // namespace Knodax
