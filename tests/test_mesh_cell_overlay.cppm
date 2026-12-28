module;
#include <doctest/doctest.h>
/**
 * test_mesh_cell_overlay —— CellMap 叠加层中性原语构建的判据（kdxgame，纯 CPU、零 ImGui）。
 *
 * 被测 = `mesh_cell_overlay` 的 `buildCellOverlayFrame`：把 `EditorUiLink` 上驱动发布的
 * 箭头/悬停/辅助线翻成 `OverlayFrame`。它是债-226 搬家后编辑器叠加语义的唯一可无设备
 * 测试的面；kdxframe 的 ImGui 适配只负责照着画，截图截不到前景叠加层。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 去掉 `tool != Select` 导致放置工具仍画箭头              → 「放置工具只画辅助线」红
 *  M2 热点轴取 `gizmoHoverAxis` 而不看 `gizmoActive`          → 「拖动中活动轴优先」红
 *  M3 轴颜色/次序与 CellX/CellZ/Level 对调                    → 「三轴次序与颜色」红
 *  M4 辅助线轮廓与格线颜色/粗细对调                            → 「辅助线样式」红
 *  M5 去掉退化轴过滤（或 gizmoValid 门）                       → 「退化轴不画/无效不画」红
 *
 * ## 期望值出处
 * 颜色/粗细/图元数取旧 `main_cell_overlay` 的绘制口径（搬运不改视觉）；坐标取手工铺的
 * 屏幕值，不读实现中间量。
 */
export module test_mesh_cell_overlay;

import kdxstd;
import editor_ui_link;
import mesh_cell_overlay;
import overlay_primitives;

namespace Knodax {
namespace {

/** 铺一份三轴都有效的选中摆放箭头发布量（原点/三轴终点固定）。 */
void setThreeAxes(EditorUiLink& ui) {
	ui.tool = EditorTool::Select;
	ui.gizmoValid = true;
	ui.gizmoOriginX = 100.0f;
	ui.gizmoOriginY = 100.0f;
	ui.gizmoXEndX = 164.0f;
	ui.gizmoXEndY = 100.0f;
	ui.gizmoZEndX = 100.0f;
	ui.gizmoZEndY = 164.0f;
	ui.gizmoYEndX = 100.0f;
	ui.gizmoYEndY = 36.0f;
}

/** 圆形列表中是否存在指定圆心/半径/颜色的圆（不依赖圆的内部追加次序）。 */
bool hasCircle(const OverlayFrame& frame, OverlayPoint center, float radius, OverlayColor color) {
	for (const OverlayCircle& circle : frame.circles)
		if (circle.center == center && circle.radius == doctest::Approx(radius)
			&& circle.color == color)
			return true;
	return false;
}

TEST_CASE("mesh_cell_overlay：空状态不产图元，辅助线样式与放置工具门") {
	EditorUiLink ui;
	CHECK(buildCellOverlayFrame(ui).empty());

	ui.tool = EditorTool::Place;
	ui.gizmoValid = true;
	setThreeAxes(ui);  // 内部会把 tool 设为 Select，下面再改回 Place
	ui.tool = EditorTool::Place;
	ui.setDragGuide(EditorDragGuide{
		.lines = {EditorGuideLine{.x0 = 1.0f, .y0 = 2.0f, .x1 = 3.0f, .y1 = 4.0f,
			.kind = EditorGuideLineKind::Grid},
			EditorGuideLine{.x0 = 5.0f, .y0 = 6.0f, .x1 = 7.0f, .y1 = 8.0f,
				.kind = EditorGuideLineKind::TargetOutline}},
		.labels = {EditorGuideText{.x = 9.0f, .y = 10.0f, .text = "x+2"}}});
	const OverlayFrame frame = buildCellOverlayFrame(ui);
	REQUIRE(frame.lines.size() == 2u);
	// M4：格线淡而细、轮廓亮而粗。
	CHECK(frame.lines[0].a == OverlayPoint{.x = 1.0f, .y = 2.0f});
	CHECK(frame.lines[0].b == OverlayPoint{.x = 3.0f, .y = 4.0f});
	CHECK(frame.lines[0].thickness == doctest::Approx(1.0f));
	CHECK(frame.lines[0].color == overlayRgba(255, 255, 255, 54));
	CHECK(frame.lines[1].thickness == doctest::Approx(2.5f));
	CHECK(frame.lines[1].color == overlayRgba(255, 214, 64, 230));
	REQUIRE(frame.texts.size() == 1u);
	CHECK(frame.texts[0].pos == OverlayPoint{.x = 9.0f, .y = 10.0f});
	CHECK(frame.texts[0].text == "x+2");
	CHECK(frame.texts[0].color == overlayRgba(255, 236, 120, 255));
	// M1：放置工具不画箭头（只有辅助线）。
	CHECK(frame.triangles.empty());
	CHECK(frame.circles.empty());
}

TEST_CASE("mesh_cell_overlay：三轴次序与颜色、活动轴提亮优先于悬停") {
	EditorUiLink ui;
	setThreeAxes(ui);
	OverlayFrame frame = buildCellOverlayFrame(ui);
	REQUIRE(frame.lines.size() == 3u);
	REQUIRE(frame.triangles.size() == 3u);
	REQUIRE(frame.circles.size() == 1u);
	// M3：轴次序 = CellX、CellZ、Level；颜色各自固定。
	CHECK(frame.lines[0].a == OverlayPoint{.x = 100.0f, .y = 100.0f});
	CHECK(frame.lines[0].b == OverlayPoint{.x = 164.0f, .y = 100.0f});
	CHECK(frame.lines[0].color == overlayRgba(255, 96, 96, 255));
	CHECK(frame.lines[1].b == OverlayPoint{.x = 100.0f, .y = 164.0f});
	CHECK(frame.lines[1].color == overlayRgba(96, 168, 255, 255));
	CHECK(frame.lines[2].b == OverlayPoint{.x = 100.0f, .y = 36.0f});
	CHECK(frame.lines[2].color == overlayRgba(96, 255, 150, 255));
	CHECK(frame.lines[0].thickness == doctest::Approx(3.5f));
	CHECK(frame.triangles[1].color == overlayRgba(96, 168, 255, 255));
	// 常态只有根部白点；悬停轴额外点亮终点圆。
	CHECK(frame.circles[0].center == OverlayPoint{.x = 100.0f, .y = 100.0f});
	CHECK(frame.circles[0].color == overlayRgba(255, 255, 255, 235));

	ui.gizmoHoverAxis = EditorGizmoAxis::CellZ;
	frame = buildCellOverlayFrame(ui);
	REQUIRE(frame.circles.size() == 2u);
	CHECK(frame.lines[1].color == overlayRgba(255, 255, 255, 255));
	CHECK(frame.lines[1].thickness == doctest::Approx(5.0f));
	CHECK(frame.triangles[1].color == overlayRgba(255, 255, 255, 255));
	CHECK(hasCircle(frame, OverlayPoint{.x = 100.0f, .y = 164.0f}, 4.0f,
		overlayRgba(255, 255, 255, 255)));
	CHECK(hasCircle(frame, OverlayPoint{.x = 100.0f, .y = 100.0f}, 4.0f,
		overlayRgba(255, 255, 255, 235)));
	// 非热点轴保持原样。
	CHECK(frame.lines[0].color == overlayRgba(255, 96, 96, 255));
	CHECK(frame.lines[0].thickness == doctest::Approx(3.5f));

	// M2：拖动中活动轴优先，悬停轴不再提亮。
	ui.gizmoActive = true;
	ui.gizmoAxis = EditorGizmoAxis::CellX;
	frame = buildCellOverlayFrame(ui);
	CHECK(frame.lines[0].color == overlayRgba(255, 255, 255, 255));
	CHECK(frame.lines[0].thickness == doctest::Approx(5.0f));
	CHECK(frame.lines[1].color == overlayRgba(96, 168, 255, 255));
	CHECK(frame.lines[1].thickness == doctest::Approx(3.5f));
	CHECK(frame.circles.size() == 2u);
	CHECK(hasCircle(frame, OverlayPoint{.x = 164.0f, .y = 100.0f}, 4.0f,
		overlayRgba(255, 255, 255, 255)));
	CHECK_FALSE(hasCircle(frame, OverlayPoint{.x = 100.0f, .y = 164.0f}, 4.0f,
		overlayRgba(255, 255, 255, 255)));
}

TEST_CASE("mesh_cell_overlay：无效几何与退化轴不产箭头图元") {
	EditorUiLink ui;
	setThreeAxes(ui);
	ui.gizmoValid = false;
	OverlayFrame frame = buildCellOverlayFrame(ui);
	CHECK(frame.empty());

	setThreeAxes(ui);
	ui.gizmoZEndX = ui.gizmoOriginX.load();
	ui.gizmoZEndY = ui.gizmoOriginY.load();  // 退化轴：终点与原点重合
	frame = buildCellOverlayFrame(ui);
	REQUIRE(frame.lines.size() == 2u);
	CHECK(frame.lines[0].color == overlayRgba(255, 96, 96, 255));
	CHECK(frame.lines[1].color == overlayRgba(96, 255, 150, 255));
	CHECK(frame.triangles.size() == 2u);
	CHECK(frame.circles.size() == 1u);
}

}  // namespace
}  // namespace Knodax
