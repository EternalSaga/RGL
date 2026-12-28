module;
#include <doctest/doctest.h>
#include <limits>  // quiet_NaN（非法步长/投影的边界）
/**
 * test_mesh_gizmo_hit —— 三向箭头屏幕命中的纯算术判据（kdxgame，纯 CPU）。
 *
 * 被测 = `mesh_placement_tool` 的 `segmentDistancePx` / `gizmoHitArrow` /
 * `gizmoStepsFromProjection` / `dragGuideWindow`。箭头命中从叠加层搬到驱动侧之后，
 * 这一组就是「点没点到箭头」的唯一判据面：叠加层不再做命中，截图也回答不了
 * 「点到的是哪一根」。
 *
 * ## 失效形态（都不崩，只是抓不住或抓错）
 * 线段距离漏夹端点 → 箭头外侧很远也算命中；原点处不按方向破平局 → 压在三根箭头
 * 交汇处时永远抓第一根；步数用截断而非四舍五入 → 拖过半格还不跳，或负向少一步；
 * 格线窗口在边界回绕 → 大图把整张图都投影一遍（每帧几千条线）或窗口偏出图外。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 `segmentDistancePx` 去掉 `clamp(t, 0, 1)` → 「端点外取端点」红。
 *  M2 `gizmoHitArrow` 去掉 `dist > radiusPx` 早退 → 「超半径未命中」红。
 *  M3 `gizmoHitArrow` 去掉方向对齐项（只看距离） → 「原点平局」红
 *     （两根距离相等，先来的那根会胜出，与光标方向无关）。
 *  M4 `gizmoStepsFromProjection` 用截断代替四舍五入 → 「半步进位」与负向对称红。
 *  M5 `dragGuideWindow` 不夹到图界 → 边界目标的窗口越界（宽深超过图）红。
 *
 * ## 期望值出处
 * 距离与步数都是手算闭式（3-4-5 三角形、±0.5 恰好进位）；窗口的期望值按
 * 「以目标为中心 ±16、夹到 [0, 图尺寸]」逐项手算，不抄实现的中间量。
 */
export module test_mesh_gizmo_hit;

import kdxstd;
import mesh_cell_map;
import mesh_placement_tool;

namespace Knodax {
namespace {

TEST_CASE("mesh_gizmo_hit：点到线段的距离夹在端点内") {
	// 垂足在线段中间：3-4-5。
	CHECK(segmentDistancePx(ScreenPoint{.x = 5.0f, .y = 5.0f},
		ScreenPoint{.x = 0.0f, .y = 0.0f}, ScreenPoint{.x = 10.0f, .y = 0.0f})
		== doctest::Approx(5.0f));
	// 垂足在线段外：取最近端点（M1：不夹 t 会得到 5 而不是 5）。
	CHECK(segmentDistancePx(ScreenPoint{.x = 15.0f, .y = 0.0f},
		ScreenPoint{.x = 0.0f, .y = 0.0f}, ScreenPoint{.x = 10.0f, .y = 0.0f})
		== doctest::Approx(5.0f));
	CHECK(segmentDistancePx(ScreenPoint{.x = -3.0f, .y = 4.0f},
		ScreenPoint{.x = 0.0f, .y = 0.0f}, ScreenPoint{.x = 10.0f, .y = 0.0f})
		== doctest::Approx(5.0f));
	// 两端点重合 = 退化成点到点。
	CHECK(segmentDistancePx(ScreenPoint{.x = 3.0f, .y = 4.0f},
		ScreenPoint{.x = 2.0f, .y = 2.0f}, ScreenPoint{.x = 2.0f, .y = 2.0f})
		== doctest::Approx(std::sqrt(1.0f + 4.0f)));
	// 点在线段上 = 0。
	CHECK(segmentDistancePx(ScreenPoint{.x = 4.0f, .y = 0.0f},
		ScreenPoint{.x = 0.0f, .y = 0.0f}, ScreenPoint{.x = 10.0f, .y = 0.0f}) == 0.0f);
}

TEST_CASE("mesh_gizmo_hit：命中半径之外的箭头一根都不认") {
	const GizmoArrowScreen arrows[] = {
		{.origin = ScreenPoint{.x = 0.0f, .y = 0.0f},
			.end = ScreenPoint{.x = 0.0f, .y = 50.0f}},
		{.origin = ScreenPoint{.x = 0.0f, .y = 0.0f},
			.end = ScreenPoint{.x = 50.0f, .y = 0.0f}},
	};
	// 左下远处：到两根线段的距离都 > 14（M2：不判半径会命中一根）。
	CHECK(gizmoHitArrow(ScreenPoint{.x = -20.0f, .y = -20.0f}, arrows, 14.0f) == -1);
	// 空表也是一根都不认。
	CHECK(gizmoHitArrow(ScreenPoint{.x = 0.0f, .y = 0.0f},
		std::span<const GizmoArrowScreen>{}, 14.0f) == -1);
	// 恰好压在半径边界内：命中最近的那根。
	CHECK(gizmoHitArrow(ScreenPoint{.x = 10.0f, .y = 0.0f}, arrows, 14.0f) == 1);
	CHECK(gizmoHitArrow(ScreenPoint{.x = 0.0f, .y = 10.0f}, arrows, 14.0f) == 0);
}

TEST_CASE("mesh_gizmo_hit：共用原点时按方向破平局（不是总取第一根）") {
	// 次序刻意把「朝 +y」放前面：只比距离时它会永远胜出。
	const GizmoArrowScreen arrows[] = {
		{.origin = ScreenPoint{.x = 0.0f, .y = 0.0f},
			.end = ScreenPoint{.x = 0.0f, .y = 50.0f}},
		{.origin = ScreenPoint{.x = 0.0f, .y = 0.0f},
			.end = ScreenPoint{.x = 50.0f, .y = 0.0f}},
	};
	// (0.5,-0.5) 到两根线段距离相等（都是 0.5），朝 +x 的一致性更高 → 第二根
	//（M3：去掉对齐项后先来的「朝 +y」会胜出）。
	CHECK(gizmoHitArrow(ScreenPoint{.x = 0.5f, .y = -0.5f}, arrows, 14.0f) == 1);
	// 镜像点：朝 +y 的那根胜出。
	CHECK(gizmoHitArrow(ScreenPoint{.x = -0.5f, .y = 0.5f}, arrows, 14.0f) == 0);
	// 恰在原点：没有方向可分，按迭代序取第一根（记录现状，保证确定性）。
	CHECK(gizmoHitArrow(ScreenPoint{.x = 0.0f, .y = 0.0f}, arrows, 14.0f) == 0);
}

TEST_CASE("mesh_gizmo_hit：沿箭头位移取整步，半步进位且正负对称") {
	CHECK(gizmoStepsFromProjection(0.0f, 64.0f) == 0);
	CHECK(gizmoStepsFromProjection(31.9f, 64.0f) == 0);   // 不到半步
	CHECK(gizmoStepsFromProjection(32.0f, 64.0f) == 1);   // 恰好半步 = 进位（M4：截断得 0）
	CHECK(gizmoStepsFromProjection(95.9f, 64.0f) == 1);   // 1.498 步
	CHECK(gizmoStepsFromProjection(96.0f, 64.0f) == 2);   // 1.5 步
	CHECK(gizmoStepsFromProjection(-32.0f, 64.0f) == -1); // 负向对称（M4：截断得 0）
	CHECK(gizmoStepsFromProjection(-96.0f, 64.0f) == -2);
	CHECK(gizmoStepsFromProjection(100.0f, 0.0f) == 0);   // 步长非法
	CHECK(gizmoStepsFromProjection(std::numeric_limits<float>::quiet_NaN(), 64.0f) == 0);
}

TEST_CASE("mesh_gizmo_hit：格线窗口小图整图、大图局部且夹到图界") {
	const CellMap small = makeCellMap(10, 8, 0.33);
	CHECK(dragGuideWindow(small, CellCorner{.x = 5, .z = 5})
		== CellRect{.x = 0, .z = 0, .width = 10, .depth = 8});
	const CellMap village = makeCellMap(64, 64, 0.33);  // 64×64 = 整图直画（130 条线）
	CHECK(dragGuideWindow(village, CellCorner{.x = 10, .z = 10})
		== CellRect{.x = 0, .z = 0, .width = 64, .depth = 64});
	const CellMap big = makeCellMap(100, 100, 0.33);
	CHECK(dragGuideWindow(big, CellCorner{.x = 50, .z = 50})
		== CellRect{.x = 34, .z = 34, .width = 33, .depth = 33});
	// 靠左上边界：窗口从 0 起，右边界仍是目标 +17（M5：不夹会得到负起点或超宽）。
	CHECK(dragGuideWindow(big, CellCorner{.x = 2, .z = 2})
		== CellRect{.x = 0, .z = 0, .width = 19, .depth = 19});
	// 靠右下边界：窗口夹到图尺寸，宽深不足 33。
	CHECK(dragGuideWindow(big, CellCorner{.x = 99, .z = 99})
		== CellRect{.x = 83, .z = 83, .width = 17, .depth = 17});
}

}  // namespace

}  // namespace Knodax
