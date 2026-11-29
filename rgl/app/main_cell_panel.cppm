module;
#ifdef RGL_WX_EDITOR
#include <wx/wx.h>       // wx 控件只在实现单元（本文件 GMF）出现，接口只前向声明 wxWindow
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/panel.h>
#include <wx/radiobox.h>
#include <wx/stattext.h>
#endif
#include <fmt/format.h>
/**
 * main:cell_panel —— CellMap 编辑器的 wx 操作面板（模块 main 的接口分区）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * `main_wx` 负责窗口/视口/输入转发/引擎线程；本分区只负责右侧面板的控件与可见状态：
 * 每个按钮只 `++EditorUiLink` 的计数信号，不读 doc、不碰会话、不碰设备。它和旧网格
 * 面板（仍在 main_wx 里逐字不动）是两条并存路径，由 `cellMapDocPresent()` 选一。
 * 失效形态不同轴：面板按钮没接上（本分区）vs doc 发布/应用链断（main:cell_map）。
 *
 * ## pimpl 为什么必要
 * 接口面只有 `wxWindow*`（前向声明），wx 控件类型全部藏在私有 `Impl` 里——wx 头只在
 * 本文件 GMF 出现，且无 wx 构建时仍满足"每个 .cppm 必须登记"的门（build/refresh 空实现）。
 */
export module main:cell_panel;

import main;
import rlstd;
import editor_ui_link;  // EditorUiLink / EditorTool（面板只写命令/读状态）
import rllogger;

#ifndef RGL_WX_EDITOR
class wxWindow;  ///< 无 wx 构建时仅作接口面的不透明父指针（有 wx 时 GMF 头已声明它）
#endif

namespace RGL {

/** CellMap 专用操作面板；生命周期 = wx 外壳的 frame（build 一次，refresh 多次）。 */
export class CellMapPanel {
public:
	/** 空壳构造：控件在 build() 里随父窗口创建。 */
	CellMapPanel() = default;
	/** 析构：控件由 wx 父窗口持有，这里只释放 pimpl。 */
	~CellMapPanel();
	/** 不可拷贝（独占 pimpl）。 */
	CellMapPanel(const CellMapPanel&) = delete;
	/** 不可赋值（同拷贝）。 */
	CellMapPanel& operator=(const CellMapPanel&) = delete;

	/**
	 * 模式分支：CellMap 模式建面板并接上命令面；否则返回 nullptr（外壳走旧面板）。
	 * 判据调用 `cellMapDocPresent()` 的唯一一处，外壳不再判断模式、也不写接线日志。
	 */
	static std::unique_ptr<CellMapPanel> buildForMode(wxWindow* parent, EditorUiLink& link);
	/** 建控件并绑事件；parent 由外壳提供（通常是右侧 wxPanel）。 */
	void build(wxWindow* parent, EditorUiLink& link);
	/** 把引擎侧状态（doc 版本/栈深/选中摆放/状态行）刷进状态文字。 */
	void refresh(EditorUiLink& link);

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

#ifdef RGL_WX_EDITOR

namespace {

/** 控件 id：与旧面板的 wxID_HIGHEST+1..+N 错开，同一 frame 里两套控件互不抢事件。 */
enum : int {
	kCellTool = wxID_HIGHEST + 1000,
	kCellRotate, kCellScaleUp, kCellScaleDown, kCellFit,
	kCellLevelUp, kCellLevelDown, kCellDelete, kCellUndo, kCellRedo,
	kCellFollow,
};

/** 工具单选顺序 = 面板只暴露的两个工具；其余 EditorTool 一律不出现在这里。 */
constexpr EditorTool kCellTools[] = {EditorTool::Select, EditorTool::Place};
constexpr const char* kCellToolNames[] = {"选择（左键拾取）", "放置建筑（左键放 2×3）"};

}  // namespace

/** pimpl 的 wx 侧实现：控件指针 + 事件绑定，接口面看不到 wx 类型。 */
struct CellMapPanel::Impl {
	wxRadioBox* tools = nullptr;
	wxCheckBox* follow = nullptr;
	wxStaticText* status = nullptr;

	/** 建右侧竖排：标题 → 工具 → 九个命令按钮 → 跟随 → 状态 → 提示。 */
	void buildUi(wxWindow* parent, EditorUiLink& link) {
		// wx 控件由父窗口/SetSizer 接管所有权：make_unique 建完 release 交给 wx，
		// 既满足"禁裸 new"的护栏，也不在面板析构时二次释放。
		auto* root = std::make_unique<wxBoxSizer>(wxVERTICAL).release();
		auto add = [&](wxWindow* control, int flags = wxEXPAND) {
			root->Add(control, 0, flags | wxLEFT | wxRIGHT | wxTOP, 8);
		};
		auto* title = std::make_unique<wxStaticText>(parent, wxID_ANY,
			wxString::FromUTF8("CellMap 编辑器")).release();
		wxFont font = title->GetFont();
		font.SetPointSize(font.GetPointSize() + 3);
		font.SetWeight(wxFONTWEIGHT_BOLD);
		title->SetFont(font);
		add(title);

		wxArrayString names;
		for (const char* name : kCellToolNames)
			names.Add(wxString::FromUTF8(name));
		tools = std::make_unique<wxRadioBox>(parent, kCellTool, wxString::FromUTF8("工具"),
			wxDefaultPosition, wxDefaultSize, names, 1, wxRA_SPECIFY_COLS).release();
		tools->SetSelection(0);
		add(tools);
		tools->Bind(wxEVT_RADIOBOX, [&link](wxCommandEvent& event) {
			const int selection = event.GetSelection();
			if (selection >= 0 && selection < static_cast<int>(std::size(kCellTools)))
				link.tool = kCellTools[selection];  // 水平量：引擎侧 tick 每帧读
		}, kCellTool);
		link.tool = EditorTool::Select;

		struct ButtonSpec { int id; const char* label; std::atomic<uint32_t> EditorUiLink::*request; };
		const ButtonSpec specs[] = {
			{kCellRotate, "旋转 90°", &EditorUiLink::rotateRequest},
			{kCellScaleUp, "缩放 +5%", &EditorUiLink::scaleUpRequest},
			{kCellScaleDown, "缩放 −5%", &EditorUiLink::scaleDownRequest},
			{kCellFit, "适配占格", &EditorUiLink::fitRequest},
			{kCellLevelUp, "层 +1", &EditorUiLink::levelUpRequest},
			{kCellLevelDown, "层 −1", &EditorUiLink::levelDownRequest},
			{kCellDelete, "删除", &EditorUiLink::deleteRequest},
			{kCellUndo, "撤销", &EditorUiLink::undoRequest},
			{kCellRedo, "重做", &EditorUiLink::redoRequest},
		};
		for (const auto& spec : specs) {
			auto* button = std::make_unique<wxButton>(parent, spec.id,
				wxString::FromUTF8(spec.label)).release();
			button->Bind(wxEVT_BUTTON, [&link, request = spec.request](wxCommandEvent&) {
				++(link.*request);
			}, spec.id);
			add(button);
		}

		follow = std::make_unique<wxCheckBox>(parent, kCellFollow,
			wxString::FromUTF8("相机跟随选中摆放")).release();
		add(follow);
		follow->Bind(wxEVT_CHECKBOX, [&link](wxCommandEvent& event) {
			link.followSelected = event.IsChecked();
		}, kCellFollow);

		auto* hint = std::make_unique<wxStaticText>(parent, wxID_ANY, wxString::FromUTF8(
			"左键 = 当前工具，右键拖 = 轨道，滚轮 = 缩放，WASD/方向键 = 移动。\n"
			"Ctrl+Z 撤销 / Ctrl+Y 重做。")).release();
		hint->SetForegroundColour(wxColour(80, 80, 80));
		hint->Wrap(240);
		add(hint);

		status = std::make_unique<wxStaticText>(parent, wxID_ANY,
			wxString::FromUTF8("引擎启动中…"), wxDefaultPosition, wxSize(240, 240)).release();
		status->Wrap(240);
		root->Add(status, 1, wxEXPAND | wxALL, 8);
		parent->SetSizer(root);
		parent->SetMinSize(wxSize(270, -1));
	}
};

CellMapPanel::~CellMapPanel() = default;

std::unique_ptr<CellMapPanel> CellMapPanel::buildForMode(wxWindow* parent, EditorUiLink& link) {
	if (!cellMapDocPresent())
		return nullptr;
	auto panel = std::make_unique<CellMapPanel>();
	panel->build(parent, link);
	if (auto* logger = RLLogger::getInstance())
		logger->info("wx editor: CellMap 面板已接上（选择/放置/旋转/缩放/适配/层/删除）");
	return panel;
}

void CellMapPanel::build(wxWindow* parent, EditorUiLink& link) {
	impl = std::make_unique<Impl>();
	impl->buildUi(parent, link);
}

void CellMapPanel::refresh(EditorUiLink& link) {
	if (impl == nullptr || impl->status == nullptr)
		return;
	std::string text;
	switch (link.engineState.load()) {
		case EditorEngineState::Starting: text = "引擎：启动中…\n"; break;
		case EditorEngineState::Running: text = "引擎：运行中\n"; break;
		case EditorEngineState::Stopped: text = "引擎：已停止\n"; break;
		case EditorEngineState::Failed: text = "引擎：失败（看日志）\n"; break;
	}
	text += fmt::format("doc 版本：{}\n撤销栈：{}　重做栈：{}\n",
		link.docGeneration.load(), link.undoDepth.load(), link.redoDepth.load());
	const int64_t placement = link.selectedPlacement.load();
	if (placement >= 0)
		text += fmt::format("选中摆放 id={}\n", placement);
	else
		text += "选中摆放 id：无（用“选择”工具左键点一栋建筑）\n";
	const std::string line = link.statusLine();
	if (!line.empty())
		text += "\n" + line;
	impl->status->SetLabel(wxString::FromUTF8(text));
	impl->status->Wrap(240);
	impl->follow->SetValue(link.followSelected.load());
	if (auto* parent = impl->status->GetParent())
		parent->Layout();
}

#else  // !RGL_WX_EDITOR：无 wx 构建仍满足 CMake 的"每个 .cppm 必须登记"

struct CellMapPanel::Impl {};
CellMapPanel::~CellMapPanel() = default;
std::unique_ptr<CellMapPanel> CellMapPanel::buildForMode(wxWindow*, EditorUiLink&) {
	return nullptr;  // 无 wx：外壳不会走到这里；给出定义避免非 wx 构建链接缺符号
}
void CellMapPanel::build(wxWindow*, EditorUiLink&) {
	if (auto* logger = RLLogger::getInstance())
		logger->error("CellMap 面板需要 wxWidgets + GTK3（本次构建未找到）");
}
void CellMapPanel::refresh(EditorUiLink&) {}

#endif

}  // namespace RGL
