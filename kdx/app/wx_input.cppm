module;
// wx 外壳底层桥（wx 外壳专用；GTK/wx/SDL 头只在本 GMF）：
// ① 键位翻译与事件投递（纯函数）；② 视口控件 ↔ Vulkan surface 的嵌入（Wayland 自建
// wl_subsurface / X11 包装已有 window）与 wx→SDL 输入转发。
// 为什么单独一个模块：main:wx 的类/file 预算贴线，而这些都是「控件/窗口机制」，
// 与 main:wx 的「大厅 ↔ 会话编排」失效形态不同轴；wx 头按仓库硬规则只许住
// wx 外壳 TU（main_wx.cppm / 本文件 / wx_ui_shot.cppm），所以机制面落在这里，
// 编排面留在 main_wx。
#include <wx/wx.h>
#include <wx/dcclient.h>  // wxPaintDC（视口重绘）
#include <wx/spinctrl.h>  // focusIsTextInput 的 wxSpinCtrl/wxSpinButton 判定
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <SDL3/SDL.h>

export module wx_input;

import kdxstd;
import kdxlogger;
import input_types;  // KeyModifiers（wx 修饰键 → SDL 状态位的中间形态）
import external_viewport;  // ExternalViewport（原生 Wayland 外部 surface 的共享尺寸描述）
import wx_wayland;  // WaylandViewport + wl_surface/wl_subsurface 桥（GTK 头隔离在该模块）
import editor_protocol;  // EditorProtocol（视口/状态行归因）

namespace Knodax {

/**
 * wx 键码 + Unicode → SDL 键码（只覆盖动作层实际能用的键；不支持 = 0）。
 * @param keyCode wxKeyEvent::GetKeyCode()
 * @param unicode wxKeyEvent::GetUnicodeKey()（0 = 无字符）
 * @return SDL 键码；0 = 不投递
 */
export uint32_t sdlKeyFromWx(int keyCode, uint32_t unicode) {
	if (keyCode >= 'A' && keyCode <= 'Z')
		return static_cast<uint32_t>(keyCode - 'A' + 'a');
	if (keyCode >= '0' && keyCode <= '9')
		return static_cast<uint32_t>(keyCode);
	if (keyCode >= WXK_F1 && keyCode <= WXK_F12)
		return SDLK_F1 + static_cast<uint32_t>(keyCode - WXK_F1);
	switch (keyCode) {
		case WXK_SPACE: return SDLK_SPACE;
		case WXK_RETURN:
		case WXK_NUMPAD_ENTER: return SDLK_RETURN;
		case WXK_ESCAPE: return SDLK_ESCAPE;
		case WXK_UP: return SDLK_UP;
		case WXK_DOWN: return SDLK_DOWN;
		case WXK_LEFT: return SDLK_LEFT;
		case WXK_RIGHT: return SDLK_RIGHT;
		default: break;
	}
	if (unicode >= 32 && unicode < 127)
		return unicode;
	return 0;
}

/**
 * 投递一条 SDL 键盘事件（wx 线程 → 引擎唯一的 SDL_PollEvent 点）。
 *
 * 修饰键随事件携带（SDL3 的 `key.mod` 是**状态位**，由 input_sdl 整份覆盖进快照）；
 * wx 不再自己解释 Ctrl+Z/Y，快捷键与普通键走同一条动作层。
 * @param keyCode wxKeyEvent::GetKeyCode()
 * @param unicode wxKeyEvent::GetUnicodeKey()（0 = 无字符）
 * @param down true = 按下，false = 松开
 * @param repeat 是否自动重复
 * @param modifiers 本事件的 Ctrl/Shift/Alt/Gui 状态
 * @return false = SDL_PushEvent 失败（队列满/未初始化），调用方必须 warn 归因
 */
export bool pushKey(int keyCode, uint32_t unicode, bool down, bool repeat,
	KeyModifiers modifiers) {
	const uint32_t key = sdlKeyFromWx(keyCode, unicode);
	if (key == 0)
		return true;  // 不投递的键不是失败
	SDL_Event sdl{};
	sdl.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
	sdl.key.key = key;
	sdl.key.down = down;
	sdl.key.repeat = repeat;
	sdl.key.mod = SDL_KMOD_NONE;
	if (modifiers.ctrl)
		sdl.key.mod |= SDL_KMOD_CTRL;
	if (modifiers.shift)
		sdl.key.mod |= SDL_KMOD_SHIFT;
	if (modifiers.alt)
		sdl.key.mod |= SDL_KMOD_ALT;
	if (modifiers.gui)
		sdl.key.mod |= SDL_KMOD_GUI;
	return SDL_PushEvent(&sdl);
}

/**
 * 投递一条 SDL 事件并归因失败（队列满/未初始化不得静默丢事件）。
 * @param event 要投递的事件
 * @param what 事件类别（日志用）
 */
export void pushSdlEvent(SDL_Event event, const char* what) {
	if (SDL_PushEvent(&event))
		return;
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("wx editor: SDL_PushEvent({}) 失败（事件队列满或未初始化）", what);
}

namespace {

/** 当前焦点是不是文本输入控件（在 spin/text 里打字不能当成游戏键）。
 *  用 wx 自己的 RTTI（wxDynamicCast），不引 C++ RTTI。 */
bool focusIsTextInput(wxWindow* focus) {
	return wxDynamicCast(focus, wxTextCtrl) != nullptr
		|| wxDynamicCast(focus, wxSpinCtrl) != nullptr
		|| wxDynamicCast(focus, wxSpinButton) != nullptr;
}

}  // namespace

/**
 * wx 键事件 → SDL 键盘事件（视口与顶层窗口共用）。
 * @param event wx 键事件
 * @param down true = 按下，false = 松开
 */
export void forwardKey(wxKeyEvent& event, bool down) {
	if (focusIsTextInput(wxWindow::FindFocus()))
		return;
	const KeyModifiers modifiers{event.ControlDown(), event.ShiftDown(),
		event.AltDown(), event.MetaDown()};
	if (pushKey(event.GetKeyCode(), static_cast<uint32_t>(event.GetUnicodeKey()), down,
			event.IsAutoRepeat(), modifiers))
		return;
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("wx editor: SDL_PushEvent(key {}) 失败（事件队列满或未初始化）",
			event.GetKeyCode());
}

/**
 * 顶层窗口键盘转发绑定（整个进程一次）。
 * 只投递一次：视口 handler **不 Skip**（否则同一事件会冒泡到 frame 的 handler
 * 再投一遍）。frame 上的 handler 只接“焦点不在视口”的那些键（如点在面板按钮上）。
 * @param frame 顶层窗口
 */
export void bindFrameKeys(wxFrame* frame) {
	frame->Bind(wxEVT_KEY_DOWN, [](wxKeyEvent& event) {
		forwardKey(event, true);
		event.Skip();
	});
	frame->Bind(wxEVT_KEY_UP, [](wxKeyEvent& event) {
		forwardKey(event, false);
		event.Skip();
	});
}

/**
 * 视口鼠标/滚轮转发：原生 Wayland 下 SDL 没有自己的窗口可 select，全部由 wx 事件翻成
 * SDL 事件投到引擎唯一的轮询点；X11 下鼠标归 SDL，本类只绑 motion/按键/滚轮的转发壳
 * （wx 抓指针只在 Wayland 路径做）。
 */
export class WxMouseForwarder {
public:
	/**
	 * 绑定到一个视口窗口（每次会话重建视口后重绑）。
	 * @param viewport 视口控件
	 * @param wayland 是否原生 Wayland（决定按键时是否 wx 抓指针）
	 */
	void bind(wxWindow* viewport, bool wayland);

private:
	/** 鼠标移动 → SDL motion（增量是逻辑点增量，与 SDL 原生路径同口径）。 */
	void motion(wxMouseEvent& event);
	/** 鼠标按键 → SDL button。 */
	void button(wxMouseEvent& event, uint8_t sdlButton, bool down);
	/** 滚轮 → SDL wheel。 */
	void wheel(wxMouseEvent& event);

	wxWindow* viewport = nullptr;
	bool wayland = false;
	wxPoint lastMouse{0, 0};
	bool haveMouse = false;
};

void WxMouseForwarder::bind(wxWindow* window, bool isWayland) {
	viewport = window;
	wayland = isWayland;
	viewport->Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent& event) {
		lastMouse = event.GetPosition();
		haveMouse = true;
		event.Skip();
	});
	viewport->Bind(wxEVT_MOTION, [this](wxMouseEvent& event) { motion(event); });
	/** 一条鼠标按键绑定：wx 事件 → SDL 按钮事件。 */
	struct ButtonSpec {
		wxEventTypeTag<wxMouseEvent> tag;
		uint8_t button;
		bool down;
	};
	const ButtonSpec specs[] = {
		{wxEVT_LEFT_DOWN, SDL_BUTTON_LEFT, true}, {wxEVT_LEFT_UP, SDL_BUTTON_LEFT, false},
		{wxEVT_RIGHT_DOWN, SDL_BUTTON_RIGHT, true}, {wxEVT_RIGHT_UP, SDL_BUTTON_RIGHT, false},
		{wxEVT_MIDDLE_DOWN, SDL_BUTTON_MIDDLE, true}, {wxEVT_MIDDLE_UP, SDL_BUTTON_MIDDLE, false},
	};
	for (const ButtonSpec& spec : specs)
		viewport->Bind(spec.tag,
			[this, buttonId = spec.button, down = spec.down](wxMouseEvent& event) {
				button(event, buttonId, down);
			});
	viewport->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& event) { wheel(event); });
}

void WxMouseForwarder::motion(wxMouseEvent& event) {
	const wxPoint p = event.GetPosition();
	if (!haveMouse) {
		lastMouse = p;
		haveMouse = true;
	}
	SDL_Event sdl{};
	sdl.type = SDL_EVENT_MOUSE_MOTION;
	sdl.motion.x = static_cast<float>(p.x);
	sdl.motion.y = static_cast<float>(p.y);
	// 增量只给**前端逻辑点**增量，与 SDL 原生路径的 xrel 同口径（SDL 鼠标坐标恒为
	// 逻辑点）。这里再乘 wl.scale 会让 wx Wayland 与原生 SDL/X11 差一个显示缩放，
	// 同一个手势在两条入口上转出不同角度。像素换算统一在 eventSystem 的 Pointer 处做。
	sdl.motion.xrel = static_cast<float>(p.x - lastMouse.x);
	sdl.motion.yrel = static_cast<float>(p.y - lastMouse.y);
	pushSdlEvent(sdl, "mouse motion");
	lastMouse = p;
	event.Skip();
}

void WxMouseForwarder::button(wxMouseEvent& event, uint8_t sdlButton, bool down) {
	viewport->SetFocus();
	SDL_Event sdl{};
	sdl.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
	sdl.button.button = sdlButton;
	sdl.button.down = down;
	sdl.button.x = static_cast<float>(event.GetX());
	sdl.button.y = static_cast<float>(event.GetY());
	pushSdlEvent(sdl, "mouse button");
	// 只有 Wayland 转发路径需要 wx 抓鼠标：拖出视口后仍收得到 motion/up。
	// X11 下鼠标由 SDL 自己 select，wx 抓指针会把 SDL 的事件截走。
	if (wayland) {
		if (down && !viewport->HasCapture())
			viewport->CaptureMouse();
		else if (!down && viewport->HasCapture())
			viewport->ReleaseMouse();
	}
	event.Skip();
}

void WxMouseForwarder::wheel(wxMouseEvent& event) {
	SDL_Event sdl{};
	sdl.type = SDL_EVENT_MOUSE_WHEEL;
	const int delta = event.GetWheelDelta() != 0 ? event.GetWheelDelta() : 120;
	sdl.wheel.y = static_cast<float>(event.GetWheelRotation()) / static_cast<float>(delta);
	sdl.wheel.x = 0.0f;
	sdl.wheel.mouse_x = static_cast<float>(event.GetX());
	sdl.wheel.mouse_y = static_cast<float>(event.GetY());
	pushSdlEvent(sdl, "mouse wheel");
	event.Skip();
}

/** 视口准备结果：Ready = 可启动引擎；Retry = surface 还没就绪；Fatal = 这条后端路径走不通。 */
export enum class ViewportStatus : uint8_t { Ready, Retry, Fatal };

/**
 * prepare 的产物：main:wx 把它映射进 EngineLaunchOptions 的窗口字段
 * （本模块不 import main，避免 wx_input 与 main:wx 之间的模块环）。
 */
export struct ViewportSurface {
	ViewportStatus status = ViewportStatus::Retry;
	uintptr_t x11Window = 0;  ///< 非 0 = SDL 包装该 X11 窗口
	int windowWidth = 0;     ///< 包装窗口像素宽
	int windowHeight = 0;    ///< 包装窗口像素高
	std::shared_ptr<ExternalViewport> external;  ///< 非空 = 原生 Wayland 外部 present surface
};

/**
 * wx 视口宿主：一个会话的视口控件 + Vulkan surface 嵌入 + 输入转发。
 * 接口只谈「建视口 / 准备 surface / 销毁」；Wayland 句柄、SDL 事件细节都在实现里。
 * 会话编排（什么时候建/停、切换项目）仍住 main:wx。
 */
export class WxViewportHost {
public:
	/** 空宿主（create 之前 window() = nullptr）。 */
	WxViewportHost();
	/** 析构：控件归 wx 父窗口；本类只释放 pimpl（销毁请显式调 destroy）。 */
	~WxViewportHost();
	/** 不可拷贝（独占 pimpl）。 */
	WxViewportHost(const WxViewportHost&) = delete;
	/** 不可赋值（同拷贝）。 */
	WxViewportHost& operator=(const WxViewportHost&) = delete;
	/**
	 * 在 frame 里建视口控件并绑事件（每会话一次）。
	 * @return false = 当前 GdkDisplay 既不是 Wayland 也不是 X11（已弹框说明）
	 */
	bool create(wxFrame* frame);
	/** @return 视口控件（未建 = nullptr） */
	[[nodiscard]] wxWindow* window() const;
	/**
	 * 尝试准备 Vulkan surface。
	 * @param protocol 状态行归因（Wayland 初始化未就绪等）
	 * @param attempt 探测次数（节流状态行，不刷屏）
	 * @return 填好的窗口字段；status != Ready 时其余字段无意义
	 */
	ViewportSurface prepare(EditorProtocol& protocol, int attempt);
	/** 销毁视口与 Wayland 子 surface（必须在引擎线程 join 之后调）。 */
	void destroy();

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

/** 视口宿主的实现：控件指针 + Wayland 子 surface 句柄 + 鼠标增量状态。 */
struct WxViewportHost::Impl {
	wxFrame* frame = nullptr;
	wxWindow* viewport = nullptr;
	bool wayland = false;     ///< GDK 后端 = 原生 Wayland（自建 wl_subsurface 路径）
	bool waylandReady = false;
	WaylandHost waylandHost;  ///< wl_compositor/subcompositor 绑定（实例成员，非全局）
	WaylandViewport wl;       ///< 自建 wl_surface/wl_subsurface 句柄
	std::shared_ptr<ExternalViewport> external;  ///< 引擎线程读的 surface/尺寸描述

	void bindEvents();
	void onSize(wxSizeEvent& event);
	bool prepareWayland(GtkWidget* widget, EditorProtocol& protocol, int attempt);
	ViewportStatus prepareX11(GtkWidget* widget, ViewportSurface& surface);
};

WxViewportHost::WxViewportHost() : impl(std::make_unique<Impl>()) {}
WxViewportHost::~WxViewportHost() = default;

bool WxViewportHost::create(wxFrame* frame) {
	// 两条后端：原生 Wayland = 自建 wl_surface + wl_subsurface + 外部 VkSurfaceKHR；
	// X11/XWayland = SDL 包装视口已有的 X window（兜底）。类型名判定不需要额外的
	// gdkwayland.h（该头与 gdkx.h 并排时宏容易互相咬，已隔离到 wx_wayland 模块）。
	GdkDisplay* display = gdk_display_get_default();
	const char* displayType = display != nullptr ? G_OBJECT_TYPE_NAME(display) : "";
	impl->frame = frame;
	impl->wayland = std::string_view(displayType) == "GdkWaylandDisplay";
	const bool x11 = std::string_view(displayType) == "GdkX11Display";
	if (!impl->wayland && !x11) {
		wxMessageBox(wxString::FromUTF8(
			"未识别到 Wayland/X11 后端（GdkDisplay 类型未知）。wx 编辑器需要其中之一。"),
			wxString::FromUTF8("Knodax 编辑器"), wxOK | wxICON_ERROR);
		return false;
	}
	// wx 父窗口拥有子控件：make_unique 只为不在调用点写裸 new（同 game/editor 的面板先例）。
	impl->viewport = std::make_unique<wxWindow>(frame, wxID_ANY, wxDefaultPosition,
		wxDefaultSize, wxFULL_REPAINT_ON_RESIZE | wxWANTS_CHARS).release();
	impl->viewport->SetBackgroundStyle(wxBG_STYLE_PAINT);
	// GTK 不要重绘视口（Vulkan 的 present 才是内容来源；spike §4.2 的实测修复）。
	auto* widget = static_cast<GtkWidget*>(impl->viewport->GetHandle());
	if (widget != nullptr)
		gtk_widget_set_app_paintable(widget, TRUE);
	impl->bindEvents();
	return true;
}

wxWindow* WxViewportHost::window() const {
	return impl->viewport;
}

ViewportSurface WxViewportHost::prepare(EditorProtocol& protocol, int attempt) {
	ViewportSurface surface;
	auto* widget = impl->viewport != nullptr
		? static_cast<GtkWidget*>(impl->viewport->GetHandle()) : nullptr;
	if (widget == nullptr)
		return surface;
	if (impl->wayland) {
		if (!impl->waylandReady && !impl->prepareWayland(widget, protocol, attempt))
			return surface;
		surface.external = impl->external;
		surface.status = ViewportStatus::Ready;
		return surface;
	}
	surface.status = impl->prepareX11(widget, surface);
	return surface;
}

void WxViewportHost::destroy() {
	if (impl->waylandReady) {
		impl->waylandHost.destroy(impl->wl);
		impl->waylandReady = false;
	}
	impl->wl = WaylandViewport{};
	impl->external.reset();
	if (impl->viewport != nullptr) {
		impl->viewport->Destroy();
		impl->viewport = nullptr;
	}
	impl->frame = nullptr;
}

void WxViewportHost::Impl::bindEvents() {
	// 视口 handler **不 Skip**（否则同一事件会冒泡到 frame 的 handler 再投一遍）。
	viewport->Bind(wxEVT_KEY_DOWN, [](wxKeyEvent& event) { forwardKey(event, true); });
	viewport->Bind(wxEVT_KEY_UP, [](wxKeyEvent& event) { forwardKey(event, false); });
	auto setFocus = [this](wxMouseEvent& event) {
		viewport->SetFocus();
		event.Skip();
	};
	viewport->Bind(wxEVT_LEFT_DOWN, setFocus);
	viewport->Bind(wxEVT_RIGHT_DOWN, setFocus);
	viewport->Bind(wxEVT_MIDDLE_DOWN, setFocus);
	viewport->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
		// GTK 只在显式重绘时进来；涂黑比留脏缓冲安全。正常画面由 Vulkan present 覆盖。
		wxPaintDC dc(viewport);
		dc.SetBackground(*wxBLACK_BRUSH);
		dc.Clear();
	});
	viewport->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) { onSize(event); });
}

void WxViewportHost::Impl::onSize(wxSizeEvent& event) {
	event.Skip();
	if (!waylandReady || !external || viewport == nullptr)
		return;
	auto* widget = static_cast<GtkWidget*>(viewport->GetHandle());
	if (widget == nullptr || !waylandHost.updateGeometry(widget, wl))
		return;
	external->scale = wl.scale;
	external->width = wl.logicalWidth * wl.scale;
	external->height = wl.logicalHeight * wl.scale;
	SDL_Event resize{};
	resize.type = SDL_EVENT_WINDOW_RESIZED;
	resize.window.data1 = external->width.load();
	resize.window.data2 = external->height.load();
	pushSdlEvent(resize, "window resized");
}

bool WxViewportHost::Impl::prepareWayland(GtkWidget* widget, EditorProtocol& protocol,
	int attempt) {
	std::string note;
	if (!waylandHost.init(widget, note)) {
		if (attempt % 40 == 1)
			protocol.noteStatus("Wayland 初始化未就绪：" + note);
		return false;
	}
	std::string error;
	if (!waylandHost.create(widget, wl, error)) {
		if (attempt % 40 == 1)
			protocol.noteStatus("自建 wl_subsurface 未就绪：" + error);
		return false;
	}
	waylandReady = true;
	external = std::make_shared<ExternalViewport>();
	external->platform = ViewportPlatform::Wayland;
	external->display = wl.display;
	external->surface = wl.surface;
	external->scale = wl.scale;
	external->width = wl.logicalWidth * wl.scale;
	external->height = wl.logicalHeight * wl.scale;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("wx editor: 原生 Wayland 视口 wl_surface={} 逻辑 {}x{} scale={} 缓冲 {}x{}",
			wl.surface, wl.logicalWidth, wl.logicalHeight, wl.scale,
			external->width.load(), external->height.load());
	return true;
}

ViewportStatus WxViewportHost::Impl::prepareX11(GtkWidget* widget, ViewportSurface& surface) {
	GdkWindow* window = gtk_widget_get_window(widget);
	if (window == nullptr) {
		gtk_widget_realize(widget);
		window = gtk_widget_get_window(widget);
	}
	if (window == nullptr || !GDK_IS_X11_WINDOW(window))
		return ViewportStatus::Retry;  // 还没 realize / 当前不是 X11
	auto* frameWidget = static_cast<GtkWidget*>(frame->GetHandle());
	if (frameWidget != nullptr && window == gtk_widget_get_window(frameWidget))
		return ViewportStatus::Fatal;  // 视口与顶层共用 X window：这条路径永远不行
	const uintptr_t xid = static_cast<uintptr_t>(gdk_x11_window_get_xid(window));
	const int scale = gdk_window_get_scale_factor(window);
	const int width = gdk_window_get_width(window) * scale;
	const int height = gdk_window_get_height(window) * scale;
	if (xid == 0 || width <= 0 || height <= 0)
		return ViewportStatus::Retry;
	surface.x11Window = xid;
	surface.windowWidth = width;
	surface.windowHeight = height;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("wx editor: XWayland 兜底视口 window=0x{:x} {}x{}", xid, width, height);
	return ViewportStatus::Ready;
}

}  // namespace Knodax
