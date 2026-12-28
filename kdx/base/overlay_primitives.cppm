/**
 * overlay_primitives —— 屏幕空间中性绘制原语（kdxbase，纯值、零设备、零 ImGui）。
 *
 * 编辑器/游戏侧只产出这一组与 UI 后端无关的屏幕空间图元（线段、三角形、圆、文字），
 * game/editor 的 `editor::imgui` 包装负责把它们翻成 ImDrawList 调用。这样编辑器语义住在
 * kdxgame（债-226），而 ImGui 头只留在 game/editor 的 `editor_imgui_impl` 实现单元里。
 */
export module overlay_primitives;

import kdxstd;

namespace Knodax {

/** 8-bit RGBA 颜色（显式字节序，不依赖 ImGui 的 IM_COL32 宏）。 */
export struct OverlayColor {
	uint8_t r = 0;     ///< 红通道
	uint8_t g = 0;     ///< 绿通道
	uint8_t b = 0;     ///< 蓝通道
	uint8_t a = 255;   ///< 透明度

	/** 逐字段相等（测试判据用）。 */
	bool operator==(const OverlayColor&) const = default;
};

/** 屏幕像素坐标（左上原点，y 向下）。 */
export struct OverlayPoint {
	float x = 0.0f;  ///< 横向像素
	float y = 0.0f;  ///< 纵向像素

	/** 逐字段相等（测试判据用）。 */
	bool operator==(const OverlayPoint&) const = default;
};

/** 一条屏幕线段。 */
export struct OverlayLine {
	OverlayPoint a{};          ///< 起点
	OverlayPoint b{};          ///< 终点
	float thickness = 1.0f;    ///< 线宽（像素）
	OverlayColor color{};      ///< 颜色
};

/** 一枚实心三角形（箭头三角头等）。 */
export struct OverlayTriangle {
	OverlayPoint a{};      ///< 顶点 A
	OverlayPoint b{};      ///< 顶点 B
	OverlayPoint c{};      ///< 顶点 C
	OverlayColor color{};  ///< 颜色
};

/** 一枚实心圆（箭头根部/热点圆点等）。 */
export struct OverlayCircle {
	OverlayPoint center{};  ///< 圆心
	float radius = 0.0f;    ///< 半径（像素）
	OverlayColor color{};   ///< 颜色
};

/** 一段屏幕小字。 */
export struct OverlayText {
	OverlayPoint pos{};  ///< 文本左上角
	std::string text;    ///< 内容
	OverlayColor color{};  ///< 颜色
};

/** 一帧屏幕叠加原语（按数组分组；绘制次序 = lines → triangles → circles → texts）。 */
export struct OverlayFrame {
	std::vector<OverlayLine> lines;            ///< 线段
	std::vector<OverlayTriangle> triangles;    ///< 实心三角形
	std::vector<OverlayCircle> circles;        ///< 实心圆
	std::vector<OverlayText> texts;            ///< 文字

	/** 是否一条图元都没有（调用方早退用）。 */
	[[nodiscard]] bool empty() const {
		return lines.empty() && triangles.empty() && circles.empty() && texts.empty();
	}
};

/** 构造一个 RGBA 颜色值。 */
export [[nodiscard]] constexpr OverlayColor overlayRgba(uint8_t r, uint8_t g, uint8_t b,
	uint8_t a = 255) {
	return OverlayColor{.r = r, .g = g, .b = b, .a = a};
}

}  // namespace Knodax
