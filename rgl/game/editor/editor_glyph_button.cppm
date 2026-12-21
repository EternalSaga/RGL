module;
#ifdef RGL_WX_EDITOR
#include <wx/wx.h>
#include <wx/control.h>
#include <wx/dcbuffer.h>
#endif
/**
 * editor_glyph_button —— 编辑器侧栏的自绘小图标按钮（rleditor / game/editor，wx 实现）。
 *
 * ## 为什么自绘
 * 侧栏不应被一排带文字的大按钮挤满：模式切换（试玩/停止/返回）与高频编辑命令用
 * 22×22 线性图标 + hover 高亮 + tooltip 说明即可。不引外部图片资源，图标用 wxDC
 * 现画（圆/线/箭头/方块），无 wx 构建时退化为空实现（满足每模块可编译的登记门）。
 *
 * 控件归 wx 父窗口所有（由父 sizer 管理生命周期）；接口只暴露 `wxWindow*` 与
 * `EditorGlyph`，调用方不依赖具体控件类。
 */
export module editor_glyph_button;

import rlstd;

#ifndef RGL_WX_EDITOR
class wxWindow;
#endif

namespace RGL {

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

}  // namespace RGL

#ifdef RGL_WX_EDITOR
namespace RGL {
namespace {

constexpr int kGlyphButtonW = 34;
constexpr int kGlyphButtonH = 30;

/** 自绘图标按钮：轻量 wxControl，不依赖原生按钮样式与位图资源。 */
class GlyphButton final : public wxControl {
  public:
	/** 构造自绘图标按钮并绑定鼠标悬停/点击事件。 */
	GlyphButton(wxWindow* parent, int id, EditorGlyph glyph, std::function<void()> onClick)
		: wxControl(parent, id, wxDefaultPosition, wxSize(kGlyphButtonW, kGlyphButtonH),
			wxBORDER_NONE), glyphKind(glyph), action(std::move(onClick)) {
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		SetMinSize(wxSize(kGlyphButtonW, kGlyphButtonH));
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
	/** 画一个 22×22 的线性图标（origin 为按钮内居中偏移）。 */
	static void drawGlyph(wxDC& dc, int ox, int oy, EditorGlyph glyph, const wxColour& ink) {
		dc.SetPen(wxPen(ink, 2));
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		auto line = [&](int x1, int y1, int x2, int y2) {
			dc.DrawLine(ox + x1, oy + y1, ox + x2, oy + y2);
		};
		auto fill = [&](wxBrush brush) { dc.SetBrush(brush); };
		switch (glyph) {
			case EditorGlyph::Play: {
				const wxPoint pts[] = {{ox + 7, oy + 4}, {ox + 18, oy + 11},
					{ox + 7, oy + 18}};
				dc.SetPen(wxPen(ink, 1));
				fill(wxBrush(ink));
				dc.DrawPolygon(3, pts);
				break;
			}
			case EditorGlyph::Stop:
				dc.SetPen(wxPen(ink, 1));
				fill(wxBrush(ink));
				dc.DrawRectangle(ox + 6, oy + 6, 10, 10);
				break;
			case EditorGlyph::Return:
				line(18, 6, 18, 16); line(18, 16, 7, 16);
				line(7, 16, 11, 12); line(7, 16, 11, 20);
				break;
			case EditorGlyph::Rotate:
				dc.DrawArc(ox + 5, oy + 15, ox + 17, oy + 6, ox + 11, oy + 11);
				line(17, 6, 13, 7); line(17, 6, 17, 10);
				break;
			case EditorGlyph::ScaleUp:
				dc.DrawRectangle(ox + 4, oy + 7, 9, 10);
				line(16, 6, 16, 14); line(12, 10, 20, 10);
				break;
			case EditorGlyph::ScaleDown:
				dc.DrawRectangle(ox + 4, oy + 7, 9, 10);
				line(12, 10, 20, 10);
				break;
			case EditorGlyph::Fit:
				line(4, 8, 4, 4); line(4, 4, 8, 4);
				line(14, 4, 18, 4); line(18, 4, 18, 8);
				line(18, 14, 18, 18); line(18, 18, 14, 18);
				line(8, 18, 4, 18); line(4, 18, 4, 14);
				line(8, 11, 14, 11);
				break;
			case EditorGlyph::LevelUp:
				line(4, 15, 11, 12); line(11, 12, 18, 15);
				line(4, 18, 11, 15); line(11, 15, 18, 18);
				line(11, 10, 11, 3); line(8, 6, 11, 3); line(11, 3, 14, 6);
				break;
			case EditorGlyph::LevelDown:
				line(4, 4, 11, 7); line(11, 7, 18, 4);
				line(4, 7, 11, 10); line(11, 10, 18, 7);
				line(11, 10, 11, 18); line(8, 15, 11, 18); line(11, 18, 14, 15);
				break;
			case EditorGlyph::Delete:
				line(4, 6, 18, 6); line(9, 6, 9, 4); line(9, 4, 13, 4); line(13, 4, 13, 6);
				line(6, 6, 7, 18); line(7, 18, 15, 18); line(15, 18, 16, 6);
				line(9, 9, 10, 15); line(13, 9, 12, 15);
				break;
			case EditorGlyph::Undo:
				dc.DrawArc(ox + 16, oy + 13, ox + 8, oy + 8, ox + 11, oy + 12);
				line(8, 8, 8, 13); line(8, 8, 13, 8);
				break;
			case EditorGlyph::Redo:
				dc.DrawArc(ox + 6, oy + 13, ox + 14, oy + 8, ox + 11, oy + 12);
				line(14, 8, 14, 13); line(14, 8, 9, 8);
				break;
			case EditorGlyph::Save:
				dc.DrawRectangle(ox + 4, oy + 4, 14, 14);
				dc.DrawRectangle(ox + 7, oy + 4, 10, 5);
				dc.DrawRectangle(ox + 7, oy + 12, 9, 6);
				break;
		}
	}

	/** 绘制背景、悬停/按下态与手绘图标。 */
	void OnPaint(wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(this);
		const wxSize size = GetClientSize();
		wxColour bg(248, 248, 248);
		if (!IsEnabled())
			bg = wxColour(242, 242, 242);
		else if (down)
			bg = wxColour(214, 224, 238);
		else if (hover)
			bg = wxColour(230, 238, 248);
		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.SetBrush(wxBrush(bg));
		dc.DrawRectangle(0, 0, size.x, size.y);
		dc.SetPen(wxPen(hover && IsEnabled() ? wxColour(150, 170, 200)
			: wxColour(225, 225, 225), 1));
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		dc.DrawRoundedRectangle(0, 0, size.x, size.y, 3);
		const wxColour ink = IsEnabled() ? wxColour(32, 32, 32) : wxColour(170, 170, 170);
		drawGlyph(dc, (size.x - 22) / 2, (size.y - 22) / 2, glyphKind, ink);
	}

	EditorGlyph glyphKind;
	std::function<void()> action;
	bool hover = false;
	bool down = false;
};

}  // namespace

/** 建一个自绘图标按钮（实现见本文件；声明契约见接口注释）。 */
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

}  // namespace RGL
#else
namespace RGL {

wxWindow* createEditorGlyphButton(wxWindow*, int, EditorGlyph, std::string_view,
	std::function<void()>) {
	return nullptr;
}

}  // namespace RGL
#endif
