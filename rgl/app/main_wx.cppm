module;
// wx 外壳的唯一 TU：wxWidgets / GTK / SDL 三个第三方头只在本 GMF 里出现。
// GTK 只为一件事而被 include：从 wx 的 wxWindow 拿 X11 Window id（gdk_x11_window_get_xid），
// 交给 SDLWindow::wrapX11 —— 视口 surface 仍走引擎既有的窗口路径，不另造外部 surface。
// RGL_WX_EDITOR 由 CMake 在找到 wxWidgets+GTK 时定义；未定义时本分区退化成
// “入口存在但举手拒绝”（Windows/无 wx 构建仍满足“每个 .cppm 必须登记”的门）。
#ifdef RGL_WX_EDITOR
#include <wx/wx.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/dcclient.h>
#include <wx/msgdlg.h>
#include <wx/panel.h>
#include <wx/radiobox.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <SDL3/SDL.h>
#include <fmt/format.h>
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
 * 不持 doc、不做拾取、不直接改 session：那些都在引擎线程（`main:mesh_doc` /
 * `main:mesh_doc_ui`）。面板只发命令、显示状态——doc 的唯一写者仍是引擎侧的编辑器会话。
 */
module main:wx;

import main;
import :cell_panel;  // CellMap 专用面板（pimpl 藏 wx 类型；旧面板代码逐字不动）
import rlstd;
import rllogger;
import editor_ui_link;  // EditorUiLink / EditorTool
import mesh_grid_rules;  // GridDir（推箱方向；editor_ui_link 的公开字段类型）
import external_viewport;  // ExternalViewport（原生 Wayland 外部 surface 的共享尺寸描述）
import wx_wayland;  // WaylandViewport + wl_surface/wl_subsurface 桥（GTK 头隔离在该模块）
import wx_input;    // wx 键码 → SDL 键码 + 事件投递

#ifdef RGL_WX_EDITOR
namespace RGL {
namespace {

/** 面板控件 id（Bind 用；wx 不需要事件表，id 只用来分流）。 */
enum : int {
	kIdViewport = wxID_HIGHEST + 1,
	kIdTool,
	kIdHeight,
	kIdUndo,
	kIdRedo,
	kIdFollow,
	kIdPushNorth,
	kIdPushEast,
	kIdPushSouth,
	kIdPushWest,
	kIdStatusTimer,
	kIdEngineTimer,
};

/** 工具单选框的顺序 = EditorTool 的枚举序（两边同改，编译器不会替我们检查）。 */
constexpr EditorTool kTools[] = {EditorTool::Select, EditorTool::Raise, EditorTool::Lower,
	EditorTool::Set, EditorTool::Place};
constexpr const char* kToolNames[] = {"选择（左键拾取）", "抬高（+1 层）", "降低（−1 层）",
	"设高度", "放道具"};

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
		if (options.editorUi)
			options.editorUi->engineState = rc == 0 ? EditorEngineState::Stopped
												   : EditorEngineState::Failed;
	} catch (const std::exception& error) {
		if (auto* logger = RLLogger::getInstance())
			logger->error("wx editor: engine thread 异常: {}", error.what());
		if (options.editorUi) {
			options.editorUi->engineState = EditorEngineState::Failed;
			options.editorUi->setStatus(std::string("引擎启动失败: ") + error.what());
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
		frame = new wxFrame(nullptr, wxID_ANY, wxString::FromUTF8("RGL 网格编辑器（wx + Vulkan）"),
			wxDefaultPosition, wxSize(1600, 900));
		frame->SetClientSize(1600, 900);

		viewport = new wxWindow(frame, kIdViewport, wxDefaultPosition, wxDefaultSize,
			wxFULL_REPAINT_ON_RESIZE | wxWANTS_CHARS);
		viewport->SetBackgroundStyle(wxBG_STYLE_PAINT);
		auto* panel = new wxPanel(frame, wxID_ANY);

		// 模式分支与面板整段都在 main:cell_panel（本文件 495/500 贴线，不再长）。
		// 返回 nullptr = 旧 MeshDoc 模式：下面 BuildPanel 一行不改、逐字保留。
		cellPanel = CellMapPanel::buildForMode(panel, *link);
		if (!cellPanel)
			BuildPanel(panel);
		auto* sizer = new wxBoxSizer(wxHORIZONTAL);
		sizer->Add(viewport, 1, wxEXPAND);
		sizer->Add(panel, 0, wxEXPAND);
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
	/** 建右侧操作面板：工具、层高、撤销/重做、推箱方向、跟随、状态。 */
	void BuildPanel(wxWindow* panel) {
		auto* root = new wxBoxSizer(wxVERTICAL);
		auto add = [&](wxWindow* control, int flags = wxEXPAND) {
			root->Add(control, 0, flags | wxLEFT | wxRIGHT | wxTOP, 8);
		};

		auto* title = new wxStaticText(panel, wxID_ANY, wxString::FromUTF8("网格编辑器"));
		wxFont titleFont = title->GetFont();
		titleFont.SetPointSize(titleFont.GetPointSize() + 3);
		titleFont.SetWeight(wxFONTWEIGHT_BOLD);
		title->SetFont(titleFont);
		add(title);

		wxArrayString toolNames;
		for (const char* name : kToolNames)
			toolNames.Add(wxString::FromUTF8(name));
		auto* tools = new wxRadioBox(panel, kIdTool, wxString::FromUTF8("工具"),
			wxDefaultPosition, wxDefaultSize, toolNames, 1, wxRA_SPECIFY_COLS);
		tools->SetSelection(0);
		add(tools);
		tools->Bind(wxEVT_RADIOBOX, [this](wxCommandEvent& event) {
			const int selection = event.GetSelection();
			if (selection >= 0 && selection < static_cast<int>(std::size(kTools)))
				link->tool = kTools[selection];
		}, kIdTool);

		auto* heightLabel = new wxStaticText(panel, wxID_ANY,
			wxString::FromUTF8("层高（“设高度”工具使用）"));
		add(heightLabel);
		height = new wxSpinCtrl(panel, kIdHeight, "2", wxDefaultPosition, wxDefaultSize,
			wxSP_ARROW_KEYS, 0, 8, 2);
		add(height);
		height->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) {
			link->brushHeight = static_cast<uint32_t>(height->GetValue());
		}, kIdHeight);

		auto* editRow = new wxBoxSizer(wxHORIZONTAL);
		auto* undo = new wxButton(panel, kIdUndo, wxString::FromUTF8("撤销"));
		auto* redo = new wxButton(panel, kIdRedo, wxString::FromUTF8("重做"));
		editRow->Add(undo, 1, wxRIGHT, 6);
		editRow->Add(redo, 1);
		root->Add(editRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8);
		undo->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ++link->undoRequest; }, kIdUndo);
		redo->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ++link->redoRequest; }, kIdRedo);

		auto* pushLabel = new wxStaticText(panel, wxID_ANY,
			wxString::FromUTF8("推箱（选中格 → 方向一格）"));
		add(pushLabel);
		auto* pushRow = new wxBoxSizer(wxHORIZONTAL);
		const struct {
			int id;
			const char* label;
			GridDir dir;
		} pushButtons[] = {{kIdPushNorth, "北 ↑", GridDir::North},
			{kIdPushEast, "东 →", GridDir::East},
			{kIdPushSouth, "南 ↓", GridDir::South},
			{kIdPushWest, "西 ←", GridDir::West}};
		for (const auto& button : pushButtons) {
			auto* control = new wxButton(panel, button.id, wxString::FromUTF8(button.label));
			pushRow->Add(control, 1, wxRIGHT, 4);
			control->Bind(wxEVT_BUTTON, [this, dir = button.dir](wxCommandEvent&) {
				link->pushDir = dir;
				++link->pushRequest;
			}, button.id);
		}
		root->Add(pushRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8);

		follow = new wxCheckBox(panel, kIdFollow,
			wxString::FromUTF8("相机跟随选中格（平滑）"));
		add(follow);
		follow->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& event) {
			link->followSelected = event.IsChecked();
		}, kIdFollow);

		auto* hint = new wxStaticText(panel, wxID_ANY, wxString::FromUTF8(
			"视口：左键 = 当前工具，右键拖 = 轨道，滚轮 = 缩放，WASD/方向键 = 移动。\n"
			"Ctrl+Z 撤销 / Ctrl+Y 重做。"));
		hint->SetForegroundColour(wxColour(80, 80, 80));
		hint->Wrap(240);
		add(hint);

		status = new wxStaticText(panel, wxID_ANY, wxString::FromUTF8("引擎启动中…"),
			wxDefaultPosition, wxSize(240, 220));
		status->Wrap(240);
		root->Add(status, 1, wxEXPAND | wxALL, 8);

		panel->SetSizer(root);
		panel->SetMinSize(wxSize(270, -1));
	}

	/** 键盘转发 + 视口焦点。鼠标/滚轮不转发（SDL 自己在包装窗口上收）。 */
	void BindInput() {
		// 只投递一次：视口 handler **不 Skip**（否则同一事件会冒泡到 frame 的 handler
		// 再投一遍）。frame 上的 handler 只接“焦点不在视口”的那些键（如点在面板按钮上）。
		auto keyHandler = [this](wxKeyEvent& event, bool down) {
			wxWindow* focus = wxWindow::FindFocus();
			if (focusIsTextInput(focus))
				return;
			// Ctrl+Z / Ctrl+Y：编辑器命令走 UI 链路，不依赖 input.lua 的键位语法。
			if (down && event.ControlDown()) {
				const int code = event.GetKeyCode();
				if (code == 'Z' && !event.ShiftDown()) {
					++link->undoRequest;
					return;
				}
				if ((code == 'Z' && event.ShiftDown()) || code == 'Y') {
					++link->redoRequest;
					return;
				}
			}
			pushKey(event.GetKeyCode(), static_cast<uint32_t>(event.GetUnicodeKey()), down,
				event.IsAutoRepeat());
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
			link->setStatus("视口 surface 2 秒内没就绪（看日志里的 GDK/Wayland 错误）");
			return;
		}
		EngineLaunchOptions options;
		options.editorUi = link;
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
				link->setStatus("Wayland 初始化未就绪：" + note);
			return false;
		}
		std::string error;
		if (!waylandHost.create(widget, wl, error)) {
			if (probeAttempts % 40 == 1)
				link->setStatus("自建 wl_subsurface 未就绪：" + error);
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
			link->setStatus("视口与顶层共用 X window；X11 兜底路径需要独立子窗口");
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
			// 增量按缓冲像素给（相机 sensitivity 的口径是 rad/px）；绝对坐标保持逻辑点，
			// 拾取侧再乘 WindowScale（main:mesh_doc_ui 的 cursorPixel）。
			motion.motion.xrel = static_cast<float>((p.x - lastMouse.x) * wl.scale);
			motion.motion.yrel = static_cast<float>((p.y - lastMouse.y) * wl.scale);
			SDL_PushEvent(&motion);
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
			SDL_PushEvent(&event);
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
		viewport->Bind(wxEVT_MOUSEWHEEL, [](wxMouseEvent& e) {
			SDL_Event wheel{};
			wheel.type = SDL_EVENT_MOUSE_WHEEL;
			const int delta = e.GetWheelDelta() != 0 ? e.GetWheelDelta() : 120;
			wheel.wheel.y = static_cast<float>(e.GetWheelRotation())
				/ static_cast<float>(delta);
			wheel.wheel.x = 0.0f;
			wheel.wheel.mouse_x = static_cast<float>(e.GetX());
			wheel.wheel.mouse_y = static_cast<float>(e.GetY());
			SDL_PushEvent(&wheel);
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
			SDL_PushEvent(&resize);
		});
	}

	/** 把引擎侧状态刷进面板（100–150ms 一次，足够看；不做每帧同步）。 */
	void RefreshStatus() {
		if (cellPanel) { cellPanel->refresh(*link); return; }  // 状态行显示"选中摆放 id"
		if (!status)
			return;
		std::string text = wayland ? "后端：Wayland（自建 wl_subsurface）\n"
									 : "后端：XWayland（SDL 包装视口 X window）\n";
		switch (link->engineState.load()) {
			case EditorEngineState::Starting: text += "引擎：启动中…\n"; break;
			case EditorEngineState::Running: text += "引擎：运行中\n"; break;
			case EditorEngineState::Stopped: text += "引擎：已停止\n"; break;
			case EditorEngineState::Failed: text += "引擎：失败（看日志）\n"; break;
		}
		text += fmt::format("doc 版本：{}\n撤销栈：{}　重做栈：{}\n",
			link->docGeneration.load(), link->undoDepth.load(), link->redoDepth.load());
		const int64_t cell = link->selectedCell.load();
		if (cell >= 0)
			text += fmt::format("选中格：doc id {}\n", cell);
		else
			text += "选中格：无（用“选择”工具左键点一格）\n";
		const std::string statusText = link->statusLine();
		if (!statusText.empty())
			text += "\n" + statusText;
		status->SetLabel(wxString::FromUTF8(text));
		status->Wrap(240);
		if (follow)
			follow->SetValue(link->followSelected.load());
		frame->Layout();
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
		if (waylandReady) {
			waylandHost.destroy(wl);
			waylandReady = false;
		}
		frame->Destroy();
	}

	std::shared_ptr<EditorUiLink> link;
	std::unique_ptr<CellMapPanel> cellPanel;  ///< 非空 = CellMap 模式；空 = 旧网格面板
	wxFrame* frame = nullptr;
	wxWindow* viewport = nullptr;
	wxSpinCtrl* height = nullptr;
	wxCheckBox* follow = nullptr;
	wxStaticText* status = nullptr;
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
