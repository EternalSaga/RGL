module;
// wx 外壳的唯一 TU：wxWidgets / GTK / SDL 三个第三方头只在本 GMF 里出现。
// GTK 只为一件事而被 include：从 wx 的 wxWindow 拿 X11 Window id（gdk_x11_window_get_xid），
// 交给 SDLWindow::wrapX11 —— 视口 surface 仍走引擎既有的窗口路径，不另造外部 surface。
// RGL_WX_EDITOR 由 CMake 在找到 wxWidgets+GTK 时定义；未定义时本分区退化成
// “入口存在但举手拒绝”（Windows/无 wx 构建仍满足“每个 .cppm 必须登记”的门）。
#ifdef RGL_WX_EDITOR
#include <wx/wx.h>
#include <wx/dcclient.h>   // wxPaintDC（视口重绘）
#include <wx/msgdlg.h>     // wxMessageBox（后端未识别）
#include <wx/panel.h>      // 右侧面板容器（控件本体住 game/editor）
#include <wx/spinctrl.h>   // focusIsTextInput 的 wxSpinCtrl/wxSpinButton 判定
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <SDL3/SDL.h>
#endif

/**
 * 入口模块 main 的 wx 外壳分区（module main:wx;）。
 *
 * ## 线程模型（spike 定案，2026-11-22）
 * GUI（wx 主循环）住主线程；引擎（Vulkan + 帧循环）住独立线程。两侧只通过
 * `EditorUiLink`（原子计数/水平量）和状态行通信；没有每帧请求-应答，没有锁等待。
 * 关窗 = 置 `stopRequested` → 引擎下一帧退出 → join → Destroy frame。
 *
 * ## 视口 surface（两条后端，按 GdkDisplay 类型自动选）
 * · 原生 Wayland：wx 子控件没有独立 `wl_surface`（与顶层共用，spike §4.1），所以自建
 *   `wl_surface` + `wl_subsurface`（wx_wayland 模块），并在 **GTK 的 wl_display** 上建
 *   `VkSurfaceKHR`（`ExternalViewport` → `SDLWindow::wrapExternal`）。SDL 不能参与：
 *   它的 Wayland 后端是自己的连接，wl_surface 不能跨 display。
 * · X11/XWayland 兜底：视口在 X11 下是独立 X window，XID 交给 SDL 包装
 *   （`SDLWindow::wrapX11`），surface/swapchain/extent 走 SDL 的整条窗口路径。
 *
 * ## 输入
 * 鼠标/滚轮/ConfigureNotify 由 SDL 自己在包装窗口上 select（resize 才能更新 SDL 缓存的
 * 窗口尺寸）；键盘因为 X 焦点在顶层窗口，由本文件把 wx 键码翻成 SDL 键码后
 * `SDL_PushEvent` 投进引擎唯一的轮询点。动作层（input_map）与相机零改动。
 *
 * ## 本文件不做什么
 * 不持 doc、不做拾取、不直接改 session、不建编辑器 UI 内容：面板住 `game/editor` 的
 * `editor_cell_panel` / `editor_param_panel` 模块，编辑器语义住 `rlgame`。这里只管
 * 窗口/视口/输入转发/引擎线程——doc 的唯一写者仍是引擎侧的 CellMapSession。
 */
module main:wx;

import main;
import editor_cell_panel;  // CellMap 编辑器 wx 面板（rlgame: game/editor）
import editor_cell_style_panel;  // 基础风格编辑页（P4/P5，经 EditorProtocol submitStyle FIFO）
import editor_param_panel; // 渲染参数 wx 弹窗（rlgame: game/editor）
import param_bridge;       // 参数值通道（引擎侧发布快照，wx 侧提交写）
import rlstd;
import rllogger;
import editor_ui_link;  // EditorUiLink / EditorEngineState
import external_viewport;  // ExternalViewport（原生 Wayland 外部 surface 的共享尺寸描述）
import wx_wayland;  // WaylandViewport + wl_surface/wl_subsurface 桥（GTK 头隔离在该模块）
import wx_input;    // wx 键码 → SDL 键码 + 事件投递
import input_types; // KeyModifiers（修饰键随 SDL 事件携带，wx 不再特判快捷键）
import editor_protocol; // EditorProtocol（面板 ↔ 内核协议；wx 面板只认识它）

#ifdef RGL_WX_EDITOR
namespace RGL {
namespace {

/** 本文件仍需的控件 id：视口 + 两个定时器；面板控件 id 全在 game/editor 的 editor_cell_panel / editor_param_panel。 */
enum : int {
	kIdViewport = wxID_HIGHEST + 1,
	kIdStatusTimer,
	kIdEngineTimer,
};

/** 当前焦点是不是文本输入控件（在 spin/text 里打字不能当成游戏键）。
 *  用 wx 自己的 RTTI（wxDynamicCast），不引 C++ RTTI。 */
bool focusIsTextInput(wxWindow* focus) {
	return wxDynamicCast(focus, wxTextCtrl) != nullptr
		|| wxDynamicCast(focus, wxSpinCtrl) != nullptr
		|| wxDynamicCast(focus, wxSpinButton) != nullptr;
}

/** 引擎线程入口（捕获异常并落到状态行，避免 std::terminate 把整个编辑器带走）。 */
void runEngineThread(EngineLaunchOptions options) {
	try {
		const int rc = runEngine(options);
		if (options.editorProtocol)
			options.editorProtocol->setEngineState(
				rc == 0 ? EditorEngineState::Stopped : EditorEngineState::Failed);
	} catch (const std::exception& error) {
		if (auto* logger = RLLogger::getInstance())
			logger->error("wx editor: engine thread 异常: {}", error.what());
		if (options.editorProtocol) {
			options.editorProtocol->setEngineState(EditorEngineState::Failed);
			options.editorProtocol->noteStatus(std::string("引擎启动失败: ") + error.what());
		}
	}
}

/** wx 应用：所有 wx 控件只在主线程创建/更新；引擎只碰 EditorUiLink 的原子量。 */
class WxEditorApp final : public wxApp {
public:
	/** 建 frame/视口/面板 + 定时器；引擎线程在视口 surface 就绪后才启动。 */
	bool OnInit() override {
		// 两条后端：原生 Wayland = 自建 wl_surface + wl_subsurface + 外部 VkSurfaceKHR；
		// X11/XWayland = SDL 包装视口已有的 X window（兜底）。类型名判定不需要额外的
		// gdkwayland.h（该头在 main:wx 与 gdkx.h 并排时宏容易互相咬，已隔离到 wx_wayland 模块）。
		GdkDisplay* display = gdk_display_get_default();
		const char* displayType = display != nullptr ? G_OBJECT_TYPE_NAME(display) : "";
		wayland = std::string_view(displayType) == "GdkWaylandDisplay";
		const bool x11 = std::string_view(displayType) == "GdkX11Display";
		if (!wayland && !x11) {
			wxMessageBox(wxString::FromUTF8(
				"未识别到 Wayland/X11 后端（GdkDisplay 类型未知）。wx 编辑器需要其中之一。"),
				wxString::FromUTF8("RGL 编辑器"), wxOK | wxICON_ERROR);
			return false;
		}
		link = std::make_shared<EditorUiLink>();
		protocol = std::make_shared<EditorProtocol>();
		paramBridge = std::make_shared<ParamBridge>();
		frame = new wxFrame(nullptr, wxID_ANY, wxString::FromUTF8("RGL 网格编辑器（wx + Vulkan）"),
			wxDefaultPosition, wxSize(1600, 900));
		frame->SetClientSize(1600, 900);

		viewport = new wxWindow(frame, kIdViewport, wxDefaultPosition, wxDefaultSize,
			wxFULL_REPAINT_ON_RESIZE | wxWANTS_CHARS);
		viewport->SetBackgroundStyle(wxBG_STYLE_PAINT);
		auto* panel = new wxPanel(frame, wxID_ANY);

		// 右侧 CellMap 操作面板 + 独立的参数弹窗（“窗口”菜单挂在 frame 上）。
		cellPanel = std::make_unique<CellMapPanel>();
		cellPanel->build(panel, *protocol);
		// P5：基础风格页挂在 CellMap 面板右侧（独立 wxPanel；内容仍住 game/editor，只认协议）。
		auto* stylePanelWindow = new wxPanel(frame, wxID_ANY);
		stylePanel = std::make_unique<CellStylePanel>();
		stylePanel->build(stylePanelWindow, *protocol);
		paramPanel = std::make_unique<ParamPanel>();
		paramPanel->build(frame, *paramBridge);
		auto* sizer = new wxBoxSizer(wxHORIZONTAL);
		sizer->Add(viewport, 1, wxEXPAND);
		sizer->Add(panel, 0, wxEXPAND);
		sizer->Add(stylePanelWindow, 0, wxEXPAND);
		frame->SetSizer(sizer);

		// GTK 不要重绘视口（Vulkan 的 present 才是内容来源；spike §4.2 的实测修复）。
		auto* widget = static_cast<GtkWidget*>(viewport->GetHandle());
		if (widget != nullptr)
			gtk_widget_set_app_paintable(widget, TRUE);
		BindInput();
		if (wayland)
			BindWaylandMouse();

		statusTimer = new wxTimer(this, kIdStatusTimer);
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) { RefreshStatus(); }, kIdStatusTimer);
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) { TryStartEngine(); }, kIdEngineTimer);

		frame->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& event) { OnClose(event); });
		SetTopWindow(frame);
		frame->Show(true);
		frame->Raise();
		statusTimer->Start(150);
		engineTimer.Start(50);
		return true;
	}

	/** 进程退出码（引擎失败已在状态行/日志里点名；这里只返回 0）。 */
	int OnExit() override {
		return 0;
	}

private:
	/** 键盘转发 + 视口焦点。鼠标/滚轮不转发（SDL 自己在包装窗口上收）。 */
	void BindInput() {
		// 只投递一次：视口 handler **不 Skip**（否则同一事件会冒泡到 frame 的 handler
		// 再投一遍）。frame 上的 handler 只接“焦点不在视口”的那些键（如点在面板按钮上）。
		auto keyHandler = [](wxKeyEvent& event, bool down) {
			wxWindow* focus = wxWindow::FindFocus();
			if (focusIsTextInput(focus))
				return;
			// 修饰键随事件走：Ctrl+Z/Y 现在由 input.lua 的 editor.undo/redo 动作消费，
			// wx 不再特判快捷键。
			const KeyModifiers modifiers{event.ControlDown(), event.ShiftDown(),
				event.AltDown(), event.MetaDown()};
			if (!pushKey(event.GetKeyCode(), static_cast<uint32_t>(event.GetUnicodeKey()), down,
					event.IsAutoRepeat(), modifiers)) {
				if (auto* logger = RLLogger::getInstance())
					logger->warn("wx editor: SDL_PushEvent(key {}) 失败（事件队列满或未初始化）",
						event.GetKeyCode());
			}
		};
		viewport->Bind(wxEVT_KEY_DOWN, [keyHandler](wxKeyEvent& e) { keyHandler(e, true); });
		viewport->Bind(wxEVT_KEY_UP, [keyHandler](wxKeyEvent& e) { keyHandler(e, false); });
		frame->Bind(wxEVT_KEY_DOWN, [keyHandler](wxKeyEvent& e) {
			keyHandler(e, true);
			e.Skip();
		});
		frame->Bind(wxEVT_KEY_UP, [keyHandler](wxKeyEvent& e) {
			keyHandler(e, false);
			e.Skip();
		});
		viewport->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			viewport->SetFocus();
			e.Skip();
		});
		viewport->Bind(wxEVT_RIGHT_DOWN, [this](wxMouseEvent& e) {
			viewport->SetFocus();
			e.Skip();
		});
		viewport->Bind(wxEVT_MIDDLE_DOWN, [this](wxMouseEvent& e) {
			viewport->SetFocus();
			e.Skip();
		});
		viewport->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			// GTK 只在显式重绘时进来；涂黑比留脏缓冲安全。正常画面由 Vulkan present 覆盖。
			wxPaintDC dc(viewport);
			dc.SetBackground(*wxBLACK_BRUSH);
			dc.Clear();
		});
	}

	/** 第一次拿到视口 surface 后启动引擎线程（只一次）。 */
	void TryStartEngine() {
		if (engineStarted)
			return;
		auto* widget = static_cast<GtkWidget*>(viewport->GetHandle());
		if (widget == nullptr)
			return;
		if (++probeAttempts > 200) {
			engineTimer.Stop();
			protocol->noteStatus("视口 surface 2 秒内没就绪（看日志里的 GDK/Wayland 错误）");
			return;
		}
		EngineLaunchOptions options;
		options.editorUi = link;
		options.editorProtocol = protocol;
		options.paramBridge = paramBridge;
		options.editorInput = true;
		if (wayland) {
			if (!waylandReady)
				if (!prepareWaylandSurface(widget))
					return;
			options.externalViewport = external;
		} else {
			if (!prepareX11Window(widget, options))
				return;
		}
		engineTimer.Stop();
		engineStarted = true;
		engineThread = std::jthread(runEngineThread, std::move(options));
	}

	/**
	 * 原生 Wayland：自建 wl_surface + wl_subsurface（父 = 顶层），外部 VkSurfaceKHR。
	 * 视口没有自己的 GdkWindow，这是 Wayland 官方的同窗嵌入机制（spike §4.1.2）。
	 */
	bool prepareWaylandSurface(GtkWidget* widget) {
		std::string note;
		if (!waylandHost.init(widget, note)) {
			if (probeAttempts % 40 == 1)
				protocol->noteStatus("Wayland 初始化未就绪：" + note);
			return false;
		}
		std::string error;
		if (!waylandHost.create(widget, wl, error)) {
			if (probeAttempts % 40 == 1)
				protocol->noteStatus("自建 wl_subsurface 未就绪：" + error);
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
		if (auto* logger = RLLogger::getInstance())
			logger->info("wx editor: 原生 Wayland 视口 wl_surface={} 逻辑 {}x{} scale={} 缓冲 {}x{}",
				wl.surface, wl.logicalWidth, wl.logicalHeight, wl.scale,
				external->width.load(), external->height.load());
		return true;
	}

	/** XWayland 兜底：视口有独立 X window，交给 SDL 包装（surface/swapchain 走 SDL）。 */
	bool prepareX11Window(GtkWidget* widget, EngineLaunchOptions& options) {
		GdkWindow* window = gtk_widget_get_window(widget);
		if (window == nullptr) {
			gtk_widget_realize(widget);
			window = gtk_widget_get_window(widget);
		}
		if (window == nullptr || !GDK_IS_X11_WINDOW(window))
			return false;
		auto* frameWidget = static_cast<GtkWidget*>(frame->GetHandle());
		if (frameWidget != nullptr && window == gtk_widget_get_window(frameWidget)) {
			engineTimer.Stop();
			protocol->noteStatus("视口与顶层共用 X window；X11 兜底路径需要独立子窗口");
			return false;
		}
		const uintptr_t xid = static_cast<uintptr_t>(gdk_x11_window_get_xid(window));
		const int scale = gdk_window_get_scale_factor(window);
		const int width = gdk_window_get_width(window) * scale;
		const int height = gdk_window_get_height(window) * scale;
		if (xid == 0 || width <= 0 || height <= 0)
			return false;
		options.x11Window = xid;
		options.windowWidth = width;
		options.windowHeight = height;
		if (auto* logger = RLLogger::getInstance())
			logger->info("wx editor: XWayland 兜底视口 window=0x{:x} {}x{}", xid, width, height);
		return true;
	}

	/**
	 * 原生 Wayland 的鼠标/滚轮转发：SDL 没有窗口可 select，全部由 wx 事件翻成 SDL 事件，
	 * 投到引擎唯一的轮询点。键盘复用 BindInput 的转发。
	 */
	void BindWaylandMouse() {
		viewport->Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent& e) {
			lastMouse = e.GetPosition();
			haveMouse = true;
			e.Skip();
		});
		viewport->Bind(wxEVT_MOTION, [this](wxMouseEvent& e) {
			const wxPoint p = e.GetPosition();
			if (!haveMouse) {
				lastMouse = p;
				haveMouse = true;
			}
			SDL_Event motion{};
			motion.type = SDL_EVENT_MOUSE_MOTION;
			motion.motion.x = static_cast<float>(p.x);
			motion.motion.y = static_cast<float>(p.y);
			// 增量只给**前端逻辑点**增量，与 SDL 原生路径的 xrel 同口径（SDL 鼠标坐标恒为
			// 逻辑点）。这里再乘 wl.scale 会让 wx Wayland 与原生 SDL/X11 差一个显示缩放，
			// 同一个手势在两条入口上转出不同角度。像素换算统一在 eventSystem 的 Pointer 处做。
			motion.motion.xrel = static_cast<float>(p.x - lastMouse.x);
			motion.motion.yrel = static_cast<float>(p.y - lastMouse.y);
			pushEvent(motion, "mouse motion");
			lastMouse = p;
			e.Skip();
		});
		auto button = [this](wxMouseEvent& e, uint8_t sdlButton, bool down) {
			viewport->SetFocus();
			SDL_Event event{};
			event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
			event.button.button = sdlButton;
			event.button.down = down;
			event.button.x = static_cast<float>(e.GetX());
			event.button.y = static_cast<float>(e.GetY());
			pushEvent(event, "mouse button");
			// 只有 Wayland 转发路径需要 wx 抓鼠标：拖出视口后仍收得到 motion/up。
			// X11 下鼠标由 SDL 自己 select，wx 抓指针会把 SDL 的事件截走。
			if (wayland) {
				if (down && !viewport->HasCapture())
					viewport->CaptureMouse();
				else if (!down && viewport->HasCapture())
					viewport->ReleaseMouse();
			}
			e.Skip();
		};
		viewport->Bind(wxEVT_LEFT_DOWN, [button](wxMouseEvent& e) {
			button(e, SDL_BUTTON_LEFT, true);
		});
		viewport->Bind(wxEVT_LEFT_UP, [button](wxMouseEvent& e) {
			button(e, SDL_BUTTON_LEFT, false);
		});
		viewport->Bind(wxEVT_RIGHT_DOWN, [button](wxMouseEvent& e) {
			button(e, SDL_BUTTON_RIGHT, true);
		});
		viewport->Bind(wxEVT_RIGHT_UP, [button](wxMouseEvent& e) {
			button(e, SDL_BUTTON_RIGHT, false);
		});
		viewport->Bind(wxEVT_MIDDLE_DOWN, [button](wxMouseEvent& e) {
			button(e, SDL_BUTTON_MIDDLE, true);
		});
		viewport->Bind(wxEVT_MIDDLE_UP, [button](wxMouseEvent& e) {
			button(e, SDL_BUTTON_MIDDLE, false);
		});
		viewport->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& e) {
			SDL_Event wheel{};
			wheel.type = SDL_EVENT_MOUSE_WHEEL;
			const int delta = e.GetWheelDelta() != 0 ? e.GetWheelDelta() : 120;
			wheel.wheel.y = static_cast<float>(e.GetWheelRotation())
				/ static_cast<float>(delta);
			wheel.wheel.x = 0.0f;
			wheel.wheel.mouse_x = static_cast<float>(e.GetX());
			wheel.wheel.mouse_y = static_cast<float>(e.GetY());
			pushEvent(wheel, "mouse wheel");
			e.Skip();
		});
		// resize：Wayland 没有 X ConfigureNotify；wx SIZE 是唯一来源。先同步 subsurface
		// 位置/scale，再把新的缓冲尺寸写进 ExternalViewport + 推一条 SDL resize 事件
		// （eventSystem 的 WindowPixelQuery 读的就是 ExternalViewport，不信任事件携带值）。
		viewport->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
			e.Skip();
			if (!waylandReady || !external)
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
			pushEvent(resize, "window resized");
		});
	}

	/** 投递一条 SDL 事件并归因失败（队列满/未初始化不得静默丢事件）。 */
	void pushEvent(SDL_Event event, const char* what) {
		if (SDL_PushEvent(&event))
			return;
		if (auto* logger = RLLogger::getInstance())
			logger->warn("wx editor: SDL_PushEvent({}) 失败（事件队列满或未初始化）", what);
	}

	/** 把引擎侧状态刷进面板与参数弹窗（150ms 一次，足够看；不做每帧同步）。 */
	void RefreshStatus() {
		cellPanel->refresh(*protocol);  // 观测快照（doc 版本/栈深/选中/状态行/拒绝原因）
		if (stylePanel)
			stylePanel->refresh(*protocol);  // 基础风格回显（撤销/重做/载入后跟随观测）
		paramPanel->refresh(*paramBridge);  // 参数页快照（不存在的页不出现）
	}

	/** 关窗：先让引擎退出并 join，再销毁窗口（SDL 包的是视口窗口，不能反过来）。 */
	void OnClose(wxCloseEvent& event) {
		event.Veto();
		engineTimer.Stop();
		if (statusTimer)
			statusTimer->Stop();
		link->stopRequested = true;
		if (engineThread.joinable())
			engineThread.join();
		paramPanel->shutdown();
		if (waylandReady) {
			waylandHost.destroy(wl);
			waylandReady = false;
		}
		frame->Destroy();
	}

	std::shared_ptr<EditorUiLink> link;      ///< 引擎内部状态面（gizmo/叠加层/停止旗标）
	std::shared_ptr<EditorProtocol> protocol; ///< wx 面板 ↔ 内核协议
	std::shared_ptr<ParamBridge> paramBridge; ///< 参数弹窗 ↔ 引擎值通道
	std::unique_ptr<CellMapPanel> cellPanel;  ///< 右侧编辑器面板（CellMap）
	std::unique_ptr<CellStylePanel> stylePanel;  ///< 基础风格编辑页（P5 挂入外壳）
	std::unique_ptr<ParamPanel> paramPanel;   ///< 渲染参数弹窗（“窗口”菜单）
	wxFrame* frame = nullptr;
	wxWindow* viewport = nullptr;
	wxTimer* statusTimer = nullptr;
	wxTimer engineTimer{this, kIdEngineTimer};
	std::jthread engineThread;
	bool engineStarted = false;
	int probeAttempts = 0;
	bool wayland = false;        ///< GDK 后端 = 原生 Wayland（自建 wl_subsurface 路径）
	bool waylandReady = false;
	std::shared_ptr<ExternalViewport> external;  ///< 引擎线程读的 surface/尺寸描述
	WaylandHost waylandHost;          ///< wl_compositor/subcompositor 绑定（实例成员，非全局）
	WaylandViewport wl;               ///< 自建 wl_surface/wl_subsurface 句柄
	wxPoint lastMouse{0, 0};
	bool haveMouse = false;
};

}  // namespace

/**
 * wx 外壳入口（声明见 main.cppm）。**不强制 GDK_BACKEND**：Wayland 会话走原生 Wayland
 * （自建 wl_subsurface + 外部 VkSurfaceKHR），X11 会话走 SDL 包装视口 X window 的兜底路径。
 * 两条路由 `WxEditorApp::OnInit` 的 GdkDisplay 类型判定。
 */
int runWxEditor(int argc, char** argv) {
	wxApp::SetInstance(new WxEditorApp());
	return wxEntry(argc, argv);
}

}  // namespace RGL
#else
namespace RGL {

/** 无 wx 构建的兜底：`--wx` 是明确的用户意图，不能静默退回普通窗口。 */
int runWxEditor(int, char**) {
	if (auto* logger = RLLogger::getInstance())
		logger->error("--wx 需要 wxWidgets + GTK3（本次构建未找到；见 vcpkg.json / CMake 日志）");
	return -1;
}

}  // namespace RGL
#endif
