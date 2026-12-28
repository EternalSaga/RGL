module;
// wx 外壳的入口 TU：wxWidgets / GTK / SDL 三个第三方头只在本 GMF 里出现（输入翻译的
// wx 面在 wx_input 模块、UI 自截在 wx_ui_shot 模块，它们也是允许的 wx TU）。
// GTK 只为一件事而被 include：从 wx 的 wxWindow 拿 X11 Window id（gdk_x11_window_get_xid），
// 交给 SDLWindow::wrapX11 —— 视口 surface 仍走引擎既有的窗口路径，不另造外部 surface。
// KDX_WX_EDITOR 由 CMake 在找到 wxWidgets+GTK 时定义；未定义时本分区退化成
// “入口存在但举手拒绝”（Windows/无 wx 构建仍满足“每个 .cppm 必须登记”的门）。
#ifdef KDX_WX_EDITOR
#include <wx/wx.h>
#include <wx/button.h>    // 大厅按钮
#include <wx/listbox.h>   // 最近项目列表
#include <wx/msgdlg.h>    // wxMessageBox / wxMessageDialog（健康检查与保存确认）
#include <wx/panel.h>     // 右侧面板容器（控件本体住 game/editor）
#include <wx/stattext.h>  // 大厅标题/说明
#include <wx/textctrl.h>  // 大厅项目简报
#include <wx/utils.h>     // wxSetEnv（KDX_CONFIG_DIR 的进程级单一真相源）
#endif

/**
 * 入口模块 main 的 wx 外壳分区（module main:wx;）。
 *
 * ## 两种模式：项目大厅 ↔ 编辑器会话（同一 frame，可重入）
 * 编辑器**没有默认项目**：启动命令行给项目目录（`kdx --wx DIR` / `--project DIR` /
 * `just wx-editor DIR`）就直接打开该项目；不给则进项目大厅（最近项目、打开已有项目、
 * 从地形新建项目）。新建项目不是空白场景：编辑器不做 DCC，新项目必须先接入一份已导出的
 * 地形 glb + sidecar（校验后生成骨架，见 kdxgame/project_create）。
 * - 有项目目录（命令行 / `KDX_CONFIG_DIR`）→ 先做清单加载与 CPU 健康检查，再进入编辑器
 *   会话（Error 需显式确认，见设计 §2.4）。**不启动引擎线程**直到会话建立。
 * - 无项目目录 → 项目大厅：最近项目、打开项目目录、从地形新建、项目简报。
 * - 「返回项目大厅 / 切换项目」= 停止当前引擎会话（stopRequested → join → 销毁视口/面板），
 *   回到大厅重选目录；不做无重启的原地项目切换（设计 §2.4）。doc 有未保存更改时先问
 *   保存后继续 / 不保存继续 / 取消，保存走协议 Save 命令并等观测 dirty 清掉，不假保存。
 *
 * ## 线程模型（spike 定案，2026-11-22）
 * GUI（wx 主循环）住主线程；引擎（Vulkan + 帧循环）住独立线程。两侧只通过
 * `EditorUiLink`（原子计数/水平量）和状态行通信；没有每帧请求-应答，没有锁等待。
 * 关窗/切项目 = 置 `stopRequested` → 引擎下一帧退出 → join → Destroy 控件。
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
 * `SDL_PushEvent` 投进引擎唯一的轮询点。动作层（input_map）与相机零改动。键位翻译与
 * 鼠标转发壳住 `wx_input`（与 main:wx 同属允许 wx 的外壳 TU）。
 *
 * ## 本文件不做什么
 * 不持 doc、不做拾取、不直接改 session、不建编辑器 UI 内容：面板住 `game/editor` 的
 * `editor_cell_panel` / `editor_param_panel` 模块，编辑器语义住 `kdxgame`。项目检查、
 * 最近项目与引擎线程入口住 `main:shell_state`（非 wx）。这里只管窗口/视口/输入转发/会话。
 */
module main:wx;
import :contract_startup;
import :contract_scene_io;
import :contract_editor;

import :shell_state;  // 项目检查/最近项目/引擎线程入口（非 wx）
import editor_cell_panel;  // CellMap 编辑器 wx 面板（kdxgame: game/editor）
import editor_cell_style_panel;  // 基础风格编辑页（P4/P5，经 EditorProtocol submitStyle FIFO）
import editor_param_panel; // 渲染参数 wx 弹窗（kdxgame: game/editor）
import param_bridge;       // 参数值通道（引擎侧发布快照，wx 侧提交写）
import editor_ticket;      // EditorPerfTicketClient（1Hz 性能汇总票据查询）
import kdxstd;
import kdxlogger;
import editor_ui_link;  // EditorUiLink / EditorEngineState
import external_viewport;  // ExternalViewport（ViewportSurface 的共享尺寸描述）
import wx_input;    // wx 外壳底层桥：键位翻译 + 视口嵌入/输入转发
import wx_ui_shot;  // UI 自截（KDX_WX_UI_SHOT；调试/自动化）
import editor_protocol; // EditorProtocol（面板 ↔ 内核协议；wx 面板只认识它）
import wx_project_create;  // 项目大厅的目录/地形选择对话框与新建动作

#ifdef KDX_WX_EDITOR
namespace Knodax {
namespace {

/** wx 控件 id：两个定时器 + 菜单项。 */
enum : int {
	kIdStatusTimer = wxID_HIGHEST + 1,
	kIdEngineTimer,
	kIdUiShotTimer,
	kIdBackToLobby,
	kIdStyleWindow,
};

/** 等保存完成的轮询上限（150ms × 40 = 6 秒；超时只提示，不替用户决定）。 */
constexpr int kSaveWaitTicks = 40;

/** wx 应用：所有 wx 控件只在主线程创建/更新；引擎只碰 EditorUiLink 的原子量。 */
class WxEditorApp final : public wxApp {
public:
	/** 命令行传入的启动项目目录（空 = 进项目大厅；不设默认项目）。 */
	void setLaunchProject(std::string dir) { launchProject = std::move(dir); }
	/** 建 frame/菜单/定时器，然后按启动项目目录决定进大厅还是直接开项目。 */
	bool OnInit() override;
	/** 收尾：任何退出路都先让引擎线程停下再返回。 */
	int OnExit() override {
		if (link)
			link->stopRequested = true;
		if (engineThread.joinable())
			engineThread.join();
		return 0;
	}

private:
	// ── 项目大厅（会话外）────────────────────────────────────────────────
	/** 显示项目大厅（先停会话、销毁编辑器控件）。 */
	void showLobby();
	/** 销毁大厅控件（进入会话或重建大厅前）。 */
	void destroyLobby();
	/** 检查一个目录并把简报填进大厅详情框。 */
	void previewProject(const std::string& dir);
	/** 最近项目列表选中 → 记下路径 + 简报。 */
	void onLobbySelected();
	/** 打开大厅当前选中的项目。 */
	void openLobbyProject();
	/** 「打开项目目录…」（wxDirDialog）。 */
	void chooseProjectDir();
	/** 「从地形新建项目…」：选 sidecar + 空目录 → project_create → 打开。 */
	void createTerrainProject();

	// ── 项目/会话 ────────────────────────────────────────────────────────
	/** 检查并打开项目；失败/取消时留在当前模式。 */
	bool tryOpenProject(const std::string& dir, bool fromLaunch);
	/** 健康检查有 Error 时的显式确认（默认否）。 */
	bool confirmOpenWithErrors(const EditorProjectInfo& info);
	/** 打开成功后写最近项目（失败只提示）。 */
	void rememberRecent(const std::string& projectDir);
	/** 以项目目录为 configDir 启动编辑器会话（建控件 + 定时器；引擎线程随后启动）。 */
	bool startSession(const std::string& projectDir, const EditorProjectInfo& info);
	/** 安全收口：停定时器 → stopRequested → join → 销毁面板/视口/Wayland 资源。 */
	void stopSession();
	/** 「返回大厅 / 退出」统一入口：dirty 时先问（保存后继续 / 不保存继续 / 取消）。 */
	void requestLeaveSession(bool quit);
	/** 真的离开：停会话，然后回大厅或销毁窗口。 */
	void finishLeaveSession(bool quit);

	// ── 引擎 ───────────────────────────────────────────────────────────
	/** 第一次拿到视口 surface 后启动引擎线程（只一次）。 */
	void TryStartEngine();

	// ── 定时器/事件 ─────────────────────────────────────────────────────
	/** 状态定时器：先结算待保存的离开请求，再刷新面板快照。 */
	void OnStatusTimer();
	/** 把引擎侧状态刷进面板与参数弹窗（150ms 一次，足够看；不做每帧同步）。 */
	void RefreshStatus();
	/** 关窗：先问未保存更改，再停引擎并销毁窗口。 */
	void OnClose(wxCloseEvent& event);
	/**
	 * 重建菜单栏：项目菜单（返回项目大厅 / 退出）+ 可选的“窗口”菜单。
	 * ParamPanel::build 会用自己的菜单栏覆盖 frame 的，所以每次会话都重建一次。
	 * @param editorMode true = 会话在跑（“返回项目大厅”可点）
	 * @param windowMenu 参数面板的“窗口”菜单（从它刚建的菜单栏里摘下来，交给新菜单栏）
	 */
	void installMenuBar(bool editorMode, wxMenu* windowMenu = nullptr);
	/** 顶层窗口事件（关闭 + 键盘转发）；整个进程只绑一次。 */
	void bindFrameEvents();

	std::shared_ptr<EditorUiLink> link;      ///< 引擎内部状态面（gizmo/叠加层/停止旗标）
	std::shared_ptr<EditorProtocol> protocol; ///< wx 面板 ↔ 内核协议
	std::shared_ptr<ParamBridge> paramBridge; ///< 参数弹窗 ↔ 引擎值通道
	std::shared_ptr<EditorPerfTicketClient> perfTickets; ///< 性能汇总 1Hz 票据客户端
	std::unique_ptr<CellMapPanel> cellPanel;  ///< 右侧编辑器面板（CellMap）
	std::unique_ptr<CellStylePanel> stylePanel;  ///< 基础风格编辑页（P5 挂入外壳）
	std::unique_ptr<ParamPanel> paramPanel;   ///< 渲染参数弹窗（“窗口”菜单）
	wxFrame* frame = nullptr;
	wxPanel* cellPanelHost = nullptr;         ///< 右侧唯一侧栏容器（不再并排第二栏）
	wxTimer* statusTimer = nullptr;
	wxTimer engineTimer{this, kIdEngineTimer};
	wxTimer uiShotTimer{this, kIdUiShotTimer};  ///< UI 自截（KDX_WX_UI_SHOT；wx_ui_shot 调度）
	wxMenuItem* backToLobbyItem = nullptr;    ///< 菜单项：会话外禁用
	WxViewportHost viewportHost;             ///< 视口控件 + surface 嵌入 + 输入转发（wx_input）
	// 大厅控件（会话外才存在；进会话前销毁）。
	wxPanel* lobbyPanel = nullptr;
	wxListBox* lobbyRecent = nullptr;
	wxTextCtrl* lobbyDetails = nullptr;
	std::string lobbySelected;               ///< 大厅当前选中/选完的目录
	// 会话/保存等待。
	std::jthread engineThread;
	bool sessionActive = false;              ///< 编辑器会话在跑（引擎线程可能存在）
	bool engineStarted = false;              ///< 引擎线程已启动
	int probeAttempts = 0;                   ///< 视口 surface 就绪探测计数
	bool pendingLeave = false;               ///< 已请求保存，等观测 dirty 清掉
	bool pendingLeaveQuit = false;           ///< 上一条是退出（true）还是回大厅
	int pendingLeaveTicks = 0;               ///< 保存等待已过的状态定时器拍数
	std::string activeProjectDir;            ///< 当前会话项目（最近项目在引擎真正跑起来后记）
	bool recentRecorded = false;             ///< 本会话是否已写进最近项目
	std::string launchProject;               ///< 命令行启动项目（空 = 无默认项目，进大厅）
};

bool WxEditorApp::OnInit() {
	frame = new wxFrame(nullptr, wxID_ANY, wxString::FromUTF8("Knodax 项目大厅"),
		wxDefaultPosition, wxSize(1600, 900));
	frame->SetClientSize(1600, 900);
	installMenuBar(false);
	bindFrameEvents();
	statusTimer = new wxTimer(this, kIdStatusTimer);
	Bind(wxEVT_TIMER, [this](wxTimerEvent&) { OnStatusTimer(); }, kIdStatusTimer);
	Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
		if (sessionActive)
			TryStartEngine();
	}, kIdEngineTimer);
	frame->Show(true);
	const std::string launch = resolveLaunchProject(launchProject);
	if (launch.empty() || !tryOpenProject(launch, true))
		showLobby();
	scheduleUiShot(uiShotTimer, frame, viewportHost.window());  // KDX_WX_UI_SHOT 未设置 = 空操作
	return true;
}

void WxEditorApp::installMenuBar(bool editorMode, wxMenu* windowMenu) {
	auto* menuBar = new wxMenuBar();
	auto* projectMenu = new wxMenu();
	backToLobbyItem = projectMenu->Append(kIdBackToLobby,
		wxString::FromUTF8("返回项目大厅 / 切换项目"));
	backToLobbyItem->Enable(editorMode);
	projectMenu->AppendSeparator();
	projectMenu->Append(wxID_EXIT, wxString::FromUTF8("退出"));
	menuBar->Append(projectMenu, wxString::FromUTF8("项目"));
	if (editorMode) {
		if (windowMenu == nullptr)
			windowMenu = new wxMenu();
		windowMenu->Prepend(kIdStyleWindow, wxString::FromUTF8("基础风格…"));
		windowMenu->PrependSeparator();
	}
	if (windowMenu != nullptr)
		menuBar->Append(windowMenu, wxString::FromUTF8("窗口"));
	frame->SetMenuBar(menuBar);  // 旧菜单栏（含旧 handler 的菜单项）由 frame 删除
}

void WxEditorApp::bindFrameEvents() {
	frame->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& event) { OnClose(event); });
	bindFrameKeys(frame);
	// 菜单 id 跨会话稳定：绑定一次，菜单栏随会话重建。
	frame->Bind(wxEVT_MENU, [this](wxCommandEvent&) { requestLeaveSession(false); },
		kIdBackToLobby);
	frame->Bind(wxEVT_MENU, [this](wxCommandEvent&) {
		if (stylePanel && protocol)
			stylePanel->toggle(*protocol);
	}, kIdStyleWindow);
	frame->Bind(wxEVT_MENU, [this](wxCommandEvent&) { frame->Close(); }, wxID_EXIT);
}

void WxEditorApp::destroyLobby() {
	if (lobbyPanel) {
		lobbyPanel->Destroy();
		lobbyPanel = nullptr;
	}
	lobbyRecent = nullptr;
	lobbyDetails = nullptr;
	lobbySelected.clear();
	if (frame->GetSizer() != nullptr)
		frame->SetSizer(nullptr, true);
}

void WxEditorApp::showLobby() {
	if (sessionActive)
		stopSession();
	destroyLobby();
	frame->SetTitle(wxString::FromUTF8("Knodax 项目大厅"));
	lobbyPanel = new wxPanel(frame, wxID_ANY);
	auto* root = new wxBoxSizer(wxVERTICAL);
	auto* title = new wxStaticText(lobbyPanel, wxID_ANY, wxString::FromUTF8("Knodax 项目大厅"));
	wxFont font = title->GetFont();
	font.SetPointSize(font.GetPointSize() + 4);
	font.SetWeight(wxFONTWEIGHT_BOLD);
	title->SetFont(font);
	root->Add(title, 0, wxALL, 8);
	root->Add(new wxStaticText(lobbyPanel, wxID_ANY,
		wxString::FromUTF8("最近项目（选中看简报，双击打开）：")), 0, wxLEFT | wxRIGHT | wxTOP, 8);
	lobbyRecent = new wxListBox(lobbyPanel, wxID_ANY);
	root->Add(lobbyRecent, 0, wxEXPAND | wxALL, 8);
	auto* row = new wxBoxSizer(wxHORIZONTAL);
	auto* create = new wxButton(lobbyPanel, wxID_ANY, wxString::FromUTF8("从地形新建项目…"));
	auto* choose = new wxButton(lobbyPanel, wxID_ANY, wxString::FromUTF8("打开项目目录…"));
	auto* open = new wxButton(lobbyPanel, wxID_ANY, wxString::FromUTF8("打开项目"));
	row->Add(create, 0, wxRIGHT, 6);
	row->Add(choose, 0, wxRIGHT, 6);
	row->Add(open, 0);
	root->Add(row, 0, wxLEFT | wxRIGHT, 8);
	lobbyDetails = new wxTextCtrl(lobbyPanel, wxID_ANY,
		wxString::FromUTF8("没有默认项目：打开已有项目，或从一份已导出的地形（glb + .kdx.lua）"
			"新建项目。项目 = 目录 + project.lua；旧的配置目录也兼容。"),
		wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE | wxTE_READONLY);
	root->Add(lobbyDetails, 1, wxEXPAND | wxALL, 8);
	lobbyPanel->SetSizer(root);
	auto* frameSizer = new wxBoxSizer(wxVERTICAL);
	frameSizer->Add(lobbyPanel, 1, wxEXPAND);
	frame->SetSizer(frameSizer);
	create->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		CallAfter([this] { createTerrainProject(); });
	});
	choose->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { chooseProjectDir(); });
	// 打开会销毁大厅自己：排到当前事件之后，不在它的回调栈里析构它。
	open->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { CallAfter([this] { openLobbyProject(); }); });
	lobbyRecent->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { onLobbySelected(); });
	lobbyRecent->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) {
		onLobbySelected();
		CallAfter([this] { openLobbyProject(); });
	});
	for (const std::string& project : loadRecentProjects())
		lobbyRecent->Append(wxString::FromUTF8(project));
	frame->Layout();
}

void WxEditorApp::onLobbySelected() {
	const int selection = lobbyRecent ? lobbyRecent->GetSelection() : -1;
	if (selection < 0)
		return;
	lobbySelected = lobbyRecent->GetString(static_cast<unsigned int>(selection)).utf8_string();
	previewProject(lobbySelected);
}

void WxEditorApp::chooseProjectDir() {
	if (auto selected = chooseProjectDirectory(frame)) {
		lobbySelected = *selected;
		previewProject(lobbySelected);
	}
}

void WxEditorApp::createTerrainProject() {
	if (auto created = chooseAndCreateTerrainProject(frame)) {
		lobbySelected = *created;
		previewProject(lobbySelected);
		openLobbyProject();
	}
}

void WxEditorApp::openLobbyProject() {
	if (lobbySelected.empty())
		return;
	// 打开失败（例如视口后端不认识）时把大厅恢复出来，不留一个空 frame。
	if (!tryOpenProject(lobbySelected, false) && lobbyPanel == nullptr)
		showLobby();
}

void WxEditorApp::previewProject(const std::string& dir) {
	if (lobbyDetails)
		lobbyDetails->SetValue(wxString::FromUTF8(formatProjectPreview(dir)));
}

bool WxEditorApp::confirmOpenWithErrors(const EditorProjectInfo& info) {
	wxMessageDialog dialog(frame,
		wxString::FromUTF8(formatProjectSummary(info) + "\n健康检查有 Error：仍然打开（不推荐）？"),
		wxString::FromUTF8("项目健康检查"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
	return dialog.ShowModal() == wxID_YES;
}

bool WxEditorApp::tryOpenProject(const std::string& dir, bool fromLaunch) {
	const std::string projectDir = absoluteEditorProjectDir(dir);
	auto inspected = inspectEditorProject(projectDir);
	if (!inspected) {
		wxMessageBox(wxString::FromUTF8(std::string{"项目打不开：\n"} + inspected.error()),
			wxString::FromUTF8("Knodax 编辑器"), wxOK | wxICON_ERROR, frame);
		return false;
	}
	if (!inspected->ok() && !confirmOpenWithErrors(*inspected))
		return false;
	if (!startSession(projectDir, *inspected))
		return false;
	if (fromLaunch && !inspected->ok())
		protocol->noteStatus("项目有健康检查 Error：已按用户确认打开（见日志）");
	if (auto* logger = KDXLogger::getInstance())
		logger->info("project: 打开 {}（{} Error / {} Warning）", projectDir, inspected->errors,
			inspected->warnings);
	return true;
}

void WxEditorApp::rememberRecent(const std::string& projectDir) {
	std::vector<std::string> projects = loadRecentProjects();
	rememberRecentProject(projects, projectDir);
	if (saveRecentProjects(projects))
		return;
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("最近项目写入失败（不影响打开）: {}", editorRecentProjectsPath());
}

bool WxEditorApp::startSession(const std::string& projectDir, const EditorProjectInfo& info) {
	if (sessionActive)
		return false;
	// 上一会话的面板对象拖到这时才析构：它的 wx 控件早已在 idle 里删完（事件 handler 指向它）。
	paramPanel.reset();
	cellPanel.reset();
	stylePanel.reset();
	if (!wxSetEnv("KDX_CONFIG_DIR", wxString::FromUTF8(projectDir))) {
		wxMessageBox(wxString::FromUTF8("无法设置 KDX_CONFIG_DIR，编辑器没有启动。"),
			wxString::FromUTF8("Knodax 编辑器"), wxOK | wxICON_ERROR, frame);
		return false;
	}
	destroyLobby();
	link = std::make_shared<EditorUiLink>();
	protocol = std::make_shared<EditorProtocol>();
	paramBridge = std::make_shared<ParamBridge>();
	perfTickets = std::make_shared<EditorPerfTicketClient>();
	if (!viewportHost.create(frame)) {
		protocol.reset();
		link.reset();
		paramBridge.reset();
		perfTickets.reset();
		return false;
	}
	cellPanelHost = new wxPanel(frame, wxID_ANY);
	cellPanel = std::make_unique<CellMapPanel>();
	cellPanel->build(cellPanelHost, *protocol);
	paramPanel = std::make_unique<ParamPanel>();
	paramPanel->build(frame, *paramBridge);
	// 基础风格是独立弹窗（窗口菜单开关），不再并排挤在右栏成为第二列。
	stylePanel = std::make_unique<CellStylePanel>();
	stylePanel->buildPopup(frame, *protocol);
	// ParamPanel::build 把 frame 的菜单栏换成了只有“窗口”的那份：摘下来交给我们的新栏。
	wxMenu* windowMenu = nullptr;
	if (wxMenuBar* bar = frame->GetMenuBar(); bar != nullptr) {
		const int index = bar->FindMenu(wxString::FromUTF8("窗口"));
		if (index != wxNOT_FOUND)
			windowMenu = bar->Remove(static_cast<size_t>(index));
	}
	installMenuBar(true, windowMenu);
	auto* sizer = new wxBoxSizer(wxHORIZONTAL);
	sizer->Add(viewportHost.window(), 1, wxEXPAND);
	sizer->Add(cellPanelHost, 0, wxEXPAND);
	frame->SetSizer(sizer);
	engineStarted = false;
	probeAttempts = 0;
	pendingLeave = false;
	activeProjectDir = projectDir;
	recentRecorded = false;
	sessionActive = true;
	frame->SetTitle(wxString::FromUTF8("Knodax 网格编辑器 - " + info.name));
	frame->Layout();
	statusTimer->Start(150);
	engineTimer.Start(50);
	if (!info.ok())
		protocol->noteStatus("项目有健康检查 Error：已按用户确认打开");
	else if (info.warnings > 0)
		protocol->noteStatus("项目健康检查有 " + std::to_string(info.warnings)
			+ " 个 Warning（不阻止打开）");
	return true;
}

void WxEditorApp::stopSession() {
	if (!sessionActive)
		return;
	sessionActive = false;
	pendingLeave = false;
	activeProjectDir.clear();
	recentRecorded = false;
	engineTimer.Stop();
	if (statusTimer)
		statusTimer->Stop();
	if (link)
		link->stopRequested = true;
	if (engineThread.joinable())
		engineThread.join();
	engineStarted = false;
	if (paramPanel)
		paramPanel->shutdown();
	if (stylePanel) {
		stylePanel->shutdown();
		stylePanel.reset();
	}
	installMenuBar(false);  // 丢掉“窗口”菜单（它的 handler 指向已 shutdown 的 ParamPanel/stylePopup）
	viewportHost.destroy();
	if (cellPanelHost) {
		cellPanelHost->Destroy();
		cellPanelHost = nullptr;
	}
	if (frame->GetSizer() != nullptr)
		frame->SetSizer(nullptr, true);
	protocol.reset();
	link.reset();
	paramBridge.reset();
	perfTickets.reset();
}

void WxEditorApp::requestLeaveSession(bool quit) {
	if (!sessionActive) {
		frame->Destroy();
		return;
	}
	if (protocol && protocol->observation().dirty) {
		wxMessageDialog dialog(frame, wxString::FromUTF8("当前文档有未保存更改。"),
			wxString::FromUTF8(quit ? "退出编辑器" : "切换项目"),
			wxYES_NO | wxCANCEL | wxICON_QUESTION);
		dialog.SetYesNoLabels(wxString::FromUTF8("保存后继续"),
			wxString::FromUTF8("不保存继续"));
		const int choice = dialog.ShowModal();
		if (choice == wxCANCEL)
			return;
		if (choice == wxYES) {
			const SubmitResult submitted = protocol->submitCommand(EditorCommandKind::Save);
			if (!submitted.accepted) {
				wxMessageBox(wxString::FromUTF8("保存命令没有入队：" + submitted.reason),
					wxString::FromUTF8("Knodax 编辑器"), wxOK | wxICON_ERROR, frame);
				return;
			}
			pendingLeave = true;
			pendingLeaveQuit = quit;
			pendingLeaveTicks = 0;
			protocol->noteStatus("正在保存：保存完成后继续（最多等 6 秒）…");
			return;
		}
	}
	// 菜单事件里不直接销毁菜单栏/控件：回大厅排到本事件之后（退出仍走既有的 close 路径）。
	if (quit)
		finishLeaveSession(true);
	else
		CallAfter([this] { finishLeaveSession(false); });
}

void WxEditorApp::finishLeaveSession(bool quit) {
	stopSession();
	if (quit)
		frame->Destroy();
	else
		showLobby();
}

void WxEditorApp::OnStatusTimer() {
	if (!sessionActive || !protocol)
		return;
	if (pendingLeave) {
		if (!protocol->observation().dirty) {
			const bool quit = pendingLeaveQuit;
			pendingLeave = false;
			finishLeaveSession(quit);
			return;
		}
		if (++pendingLeaveTicks > kSaveWaitTicks) {
			pendingLeave = false;
			wxMessageBox(wxString::FromUTF8(
				"保存没有在 6 秒内完成（可能被拒绝或引擎已停止）。请查看状态行后重试。"),
				wxString::FromUTF8("Knodax 编辑器"), wxOK | wxICON_WARNING, frame);
		}
	}
	RefreshStatus();
}

void WxEditorApp::RefreshStatus() {
	if (!cellPanel || !protocol)
		return;
	// 最近项目只在引擎真正跑起来后记（打开失败/半启动的项目不该冒充“最近打开”）。
	if (!recentRecorded && protocol->observation().engineState == EditorEngineState::Running) {
		recentRecorded = true;
		rememberRecent(activeProjectDir);
	}
	cellPanel->refresh(*protocol);  // 观测快照（doc 版本/栈深/选中/状态行/拒绝原因）
	if (stylePanel)
		stylePanel->refresh(*protocol);  // 弹窗隐藏时 refresh 早退
	if (paramPanel && perfTickets) {
		// 性能汇总 = 1Hz 票据回执（测量在引擎 owner；这里只消费，不重算 1% low）。
		if (auto receipt = perfTickets->pollAndMaybeSubmit(paramPanel->perfVisible());
			receipt && receipt->ok)
			paramPanel->setPerfReceipt(receipt->perf);
	}
	if (paramPanel && paramBridge)
		paramPanel->refresh(*paramBridge);  // 参数页快照（不存在的页不出现）
}

void WxEditorApp::OnClose(wxCloseEvent& event) {
	event.Veto();
	requestLeaveSession(true);
}

void WxEditorApp::TryStartEngine() {
	if (!sessionActive || engineStarted || viewportHost.window() == nullptr)
		return;
	if (++probeAttempts > 200) {
		engineTimer.Stop();
		protocol->noteStatus("视口 surface 2 秒内没就绪（看日志里的 GDK/Wayland 错误）");
		return;
	}
	const ViewportSurface surface = viewportHost.prepare(*protocol, probeAttempts);
	if (surface.status == ViewportStatus::Retry)
		return;
	if (surface.status == ViewportStatus::Fatal) {
		engineTimer.Stop();
		protocol->noteStatus("视口 surface 无法准备（X11 兜底需要独立子窗口；见日志）");
		return;
	}
	EngineLaunchOptions options;
	options.editorUi = link;
	options.editorProtocol = protocol;
	options.paramBridge = paramBridge;
	options.perfTickets = perfTickets;
	options.editorInput = true;
	options.externalViewport = surface.external;
	options.x11Window = surface.x11Window;
	options.windowWidth = surface.windowWidth;
	options.windowHeight = surface.windowHeight;
	engineTimer.Stop();
	engineStarted = true;
	engineThread = std::jthread(runEngineThread, std::move(options));
}

}  // namespace

/**
 * wx 外壳入口（声明见 main.cppm）。**不强制 GDK_BACKEND**：Wayland 会话走原生 Wayland
 * （自建 wl_subsurface + 外部 VkSurfaceKHR），X11 会话走 SDL 包装视口 X window 的兜底路径。
 * 两条路由 `WxViewportHost::create`（wx_input）的 GdkDisplay 类型判定；项目目录来自命令行
 * （`--project DIR` / `--config-dir DIR` / 位置目录）或环境 `KDX_CONFIG_DIR`，都没有 = 大厅。
 */
int runWxEditor(int argc, char** argv) {
	WxLaunchArgs cli = parseWxLaunchArgs(argc, argv);
	if (!cli.error.empty()) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("wx editor: {}", cli.error);
		return 2;
	}
	auto* app = new WxEditorApp();
	app->setLaunchProject(std::move(cli.project));
	wxApp::SetInstance(app);
	int wxArgc = static_cast<int>(cli.argv.size() - 1);
	return wxEntry(wxArgc, cli.argv.data());
}

}  // namespace Knodax
#else
namespace Knodax {

/** 无 wx 构建的兜底：`--wx` 是明确的用户意图，不能静默退回普通窗口。 */
int runWxEditor(int, char**) {
	if (auto* logger = KDXLogger::getInstance())
		logger->error("--wx 需要 wxWidgets + GTK3（本次构建未找到；见 vcpkg.json / CMake 日志）");
	return -1;
}

}  // namespace Knodax
#endif
