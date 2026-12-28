module;
#ifdef KDX_WX_EDITOR
#include <wx/wx.h>
#include <wx/control.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>   // wxGCDC：抗锯齿背景 + 高 DPI 位图绘制
#include <wx/bmpbndl.h>   // wxBitmapBundle::FromSVG（nanosvg 光栅化，按 DPI 重采）
#endif
#include <fmt/format.h>
/**
 * editor_glyph_button —— 编辑器侧栏的自绘小图标按钮（kdxeditor / game/editor，wx 实现）。
 *
 * ## 为什么自绘
 * 侧栏不应被一排带文字的大按钮挤满：模式切换（试玩/停止/返回）与高频编辑命令用
 * 24×24 线性图标 + hover 高亮 + tooltip 说明即可。不引外部图片资源，图标以 SVG 字符串
 * 内嵌在源码里，经 `wxBitmapBundle::FromSVG` 按窗口 DPI 着色/光栅化（矢量源，高 DPI 不糊）；
 * 背景用 `wxGCDC` 抗锯齿绘制。无 wx 构建时退化为空实现（满足每模块可编译的登记门）。
 *
 * 控件归 wx 父窗口所有（由父 sizer 管理生命周期）；接口只暴露 `wxWindow*` 与
 * `EditorGlyph`，调用方不依赖具体控件类。
 */
export module editor_glyph_button;

import kdxstd;

#ifndef KDX_WX_EDITOR
class wxWindow;
#endif

namespace Knodax {

/** 自绘图标种类（侧栏模式按钮 + 编辑命令栏）。 */
export enum class EditorGlyph : uint8_t {
	Play,       ///< 进入试玩
	Stop,       ///< 停止试玩
	Return,     ///< 返回编辑器
	Rotate,     ///< 旋转 90°
	ScaleUp,    ///< 缩放 +5%
	ScaleDown,  ///< 缩放 -5%
	Fit,        ///< 适配占格
	LevelUp,    ///< 层 +1
	LevelDown,  ///< 层 -1
	Delete,     ///< 删除选中摆放
	Undo,       ///< 撤销
	Redo,       ///< 重做
	Save,       ///< 保存文档
};

/**
 * 建一个自绘图标按钮（悬停高亮 + tooltip；点击调 onClick）。
 * @param parent 父窗口（按钮所有权交给父窗口）
 * @param id 控件 id（与外壳 id 错开）
 * @param glyph 图标造型
 * @param tooltip 悬停提示（语义 + 快捷键）
 * @param onClick 左键点击回调
 * @return 按钮窗口指针（无 wx 构建返回 nullptr）
 */
export wxWindow* createEditorGlyphButton(wxWindow* parent, int id, EditorGlyph glyph,
	std::string_view tooltip, std::function<void()> onClick);

}  // namespace Knodax

#ifdef KDX_WX_EDITOR
namespace Knodax {
namespace {

constexpr int kGlyphButtonW = 36;
constexpr int kGlyphButtonH = 32;
constexpr int kIconSize = 24;

/**
 * 图标 SVG 源（viewBox 24×24 线性图标；`{}` 占位符 = 墨色，启用/禁用各渲一份 bundle）。
 * 每个图标独立可辨：旋转=环形箭头，缩放=框+外扩/内收箭头，层=地面+上/下箭头，
 * 删除=垃圾桶，撤销/重做=左右弯箭头，保存=软盘。不依赖外部资源，也不使用
 * text/CSS/filter/mask 等 nanosvg 不支持的 SVG 特性。
 */
std::string glyphSvg(EditorGlyph glyph, const char* ink) {
	const char* body = "";
	switch (glyph) {
		case EditorGlyph::Play:
			body = "<path d=\"M8 5.2 18.6 12 8 18.8Z\" fill=\"{}\" stroke=\"{}\" "
				"stroke-width=\"1.4\" stroke-linejoin=\"round\"/>";
			break;
		case EditorGlyph::Stop:
			body = "<rect x=\"6.2\" y=\"6.2\" width=\"11.6\" height=\"11.6\" rx=\"1.8\" "
				"fill=\"{}\" stroke=\"none\"/>";
			break;
		case EditorGlyph::Return:
			body = "<path d=\"M14 4h5v16h-5\"/><path d=\"M13 12H4\"/>"
				"<path d=\"M8 8l-4 4 4 4\"/>";
			break;
		case EditorGlyph::Rotate:
			body = "<path d=\"M21 12a9 9 0 1 1-9-9c2.52 0 4.93 1 6.74 2.74L21 8\"/>"
				"<path d=\"M21 3v5h-5\"/>";
			break;
		case EditorGlyph::ScaleUp:
			body = "<rect x=\"3.5\" y=\"10.5\" width=\"10\" height=\"10\" rx=\"1.5\"/>"
				"<path d=\"M11 13l9-9\"/><path d=\"M14.5 4H20v5.5\"/>";
			break;
		case EditorGlyph::ScaleDown:
			body = "<rect x=\"3.5\" y=\"10.5\" width=\"10\" height=\"10\" rx=\"1.5\"/>"
				"<path d=\"M20 4l-9 9\"/><path d=\"M16 13h-5V8\"/>";
			break;
		case EditorGlyph::Fit:
			body = "<path d=\"M8 3H5a2 2 0 0 0-2 2v3\"/>"
				"<path d=\"M21 8V5a2 2 0 0 0-2-2h-3\"/>"
				"<path d=\"M3 16v3a2 2 0 0 0 2 2h3\"/>"
				"<path d=\"M16 21h3a2 2 0 0 0 2-2v-3\"/>"
				"<rect x=\"8\" y=\"8\" width=\"8\" height=\"8\" rx=\"1.2\"/>";
			break;
		case EditorGlyph::LevelUp:
			body = "<path d=\"M4 20h16\"/><path d=\"M12 16V4\"/>"
				"<path d=\"M7 9l5-5 5 5\"/>";
			break;
		case EditorGlyph::LevelDown:
			body = "<path d=\"M4 20h16\"/><path d=\"M12 4v12\"/>"
				"<path d=\"M7 11l5 5 5-5\"/>";
			break;
		case EditorGlyph::Delete:
			body = "<path d=\"M3 6h18\"/>"
				"<path d=\"M19 6v14a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V6\"/>"
				"<path d=\"M8 6V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2\"/>"
				"<path d=\"M10 11v6\"/><path d=\"M14 11v6\"/>";
			break;
		case EditorGlyph::Undo:
			body = "<path d=\"M9 14 4 9l5-5\"/>"
				"<path d=\"M4 9h10.5a5.5 5.5 0 0 1 0 11H11\"/>";
			break;
		case EditorGlyph::Redo:
			body = "<path d=\"m15 14 5-5-5-5\"/>"
				"<path d=\"M20 9H9.5a5.5 5.5 0 0 0 0 11H13\"/>";
			break;
		case EditorGlyph::Save:
			body = "<path d=\"M19 21H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h11l5 5v11a2 2 0 0 1-2 2z\"/>"
				"<path d=\"M17 21v-8H7v8\"/><path d=\"M7 3v5h8\"/>";
			break;
	}
	return fmt::format(
		"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" "
		"viewBox=\"0 0 24 24\"><g fill=\"none\" stroke=\"{}\" stroke-width=\"1.8\" "
		"stroke-linecap=\"round\" stroke-linejoin=\"round\">{}</g></svg>",
		ink, fmt::vformat(body, fmt::make_format_args(ink, ink)));
}

/** 自绘图标按钮：轻量 wxControl，不依赖原生按钮样式与位图资源。 */
class GlyphButton final : public wxControl {
  public:
	/** 构造自绘图标按钮并绑定鼠标悬停/点击事件。 */
	GlyphButton(wxWindow* parent, int id, EditorGlyph glyph, std::function<void()> onClick)
		: wxControl(parent, id, wxDefaultPosition, wxSize(kGlyphButtonW, kGlyphButtonH),
			wxBORDER_NONE), action(std::move(onClick)) {
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		SetMinSize(wxSize(kGlyphButtonW, kGlyphButtonH));
		const std::string normalSvg = glyphSvg(glyph, "#202020");
		const std::string disabledSvg = glyphSvg(glyph, "#AAAAAA");
		normalIcon = wxBitmapBundle::FromSVG(normalSvg.c_str(),
			wxSize(kIconSize, kIconSize));
		disabledIcon = wxBitmapBundle::FromSVG(disabledSvg.c_str(),
			wxSize(kIconSize, kIconSize));
		Bind(wxEVT_PAINT, &GlyphButton::OnPaint, this);
		Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent&) { hover = true; Refresh(); });
		Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) { hover = false; Refresh(); });
		Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent&) {
			if (!IsEnabled())
				return;
			down = true;
			if (!HasCapture())
				CaptureMouse();
			Refresh();
		});
		Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& event) {
			if (!down)
				return;
			down = false;
			const bool inside = GetClientRect().Contains(event.GetPosition());
			if (HasCapture())
				ReleaseMouse();
			Refresh();
			if (inside && IsEnabled() && action)
				action();
		});
		Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
			down = false;
			Refresh();
		});
	}

	/** 启用/禁用（禁用时图标置灰且不响应点击）。 */
	bool Enable(bool enable = true) override {
		const bool changed = wxControl::Enable(enable);
		Refresh();
		return changed;
	}

  private:
	/** 绘制背景、悬停/按下态与 SVG 图标（抗锯齿；按 DPI 重采）。 */
	void OnPaint(wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(this);
		wxGCDC gdc(dc);
		const wxSize size = GetClientSize();
		wxColour bg(248, 248, 248);
		if (!IsEnabled())
			bg = wxColour(242, 242, 242);
		else if (down)
			bg = wxColour(214, 224, 238);
		else if (hover)
			bg = wxColour(230, 238, 248);
		gdc.SetPen(*wxTRANSPARENT_PEN);
		gdc.SetBrush(wxBrush(bg));
		gdc.DrawRectangle(0, 0, size.x, size.y);
		gdc.SetPen(wxPen(hover && IsEnabled() ? wxColour(150, 170, 200)
			: wxColour(225, 225, 225), 1));
		gdc.SetBrush(*wxTRANSPARENT_BRUSH);
		gdc.DrawRoundedRectangle(0, 0, size.x, size.y, 3);
		const wxBitmapBundle& icon = IsEnabled() ? normalIcon : disabledIcon;
		if (!icon.IsOk())
			return;
		const wxBitmap bitmap = icon.GetBitmapFor(this);
		if (!bitmap.IsOk())
			return;
		gdc.DrawBitmap(bitmap, (size.x - kIconSize) / 2, (size.y - kIconSize) / 2, true);
	}

	std::function<void()> action;
	wxBitmapBundle normalIcon;
	wxBitmapBundle disabledIcon;
	bool hover = false;
	bool down = false;
};

}  // namespace

/** 建自绘图标按钮（实现见本文件；声明契约见接口注释）。 */
wxWindow* createEditorGlyphButton(wxWindow* parent, int id, EditorGlyph glyph,
	std::string_view tooltip, std::function<void()> onClick) {
	if (parent == nullptr)
		return nullptr;
	auto owned = std::make_unique<GlyphButton>(parent, id, glyph, std::move(onClick));
	GlyphButton* raw = owned.get();
	if (!tooltip.empty())
		raw->SetToolTip(wxString::FromUTF8(std::string{tooltip}));
	return static_cast<wxWindow*>(owned.release());
}

}  // namespace Knodax
#else
namespace Knodax {

wxWindow* createEditorGlyphButton(wxWindow*, int, EditorGlyph, std::string_view,
	std::function<void()>) {
	return nullptr;
}

}  // namespace Knodax
#endif
