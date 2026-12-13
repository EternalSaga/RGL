module;
#ifdef RGL_WX_EDITOR
#include <wx/wx.h>       // wx 控件只在实现单元（本文件 GMF）出现，接口只前向声明 wxWindow
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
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
 * 每个按钮只 `++EditorUiLink` 的计数信号，不读 doc、不碰会话、不碰设备。旧 4×4
 * 面板已随 P2b-2c 删除，这里是唯一的编辑器面板，由 `main_wx` 无条件建一次。
 * 失效形态不同轴：面板按钮没接上（本分区）vs doc 发布/应用链断（main:cell_map）。
 *
 * ## pimpl 为什么必要
 * 接口面只有 `wxWindow*`（前向声明），wx 控件类型全部藏在私有 `Impl` 里——wx 头只在
 * 本文件 GMF 出现，且无 wx 构建时仍满足"每个 .cppm 必须登记"的门（build/refresh 空实现）。
 */
export module main:cell_panel;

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

/** 控件 id：与外壳的视口/定时器 id 错开，同一 frame 里控件事件互不抢。 */
enum : int {
	kCellTool = wxID_HIGHEST + 1000,
	kCellAsset, kCellRotate, kCellScaleUp, kCellScaleDown, kCellFit,
	kCellLevelUp, kCellLevelDown, kCellDelete, kCellUndo, kCellRedo,
	kCellFollow,
};

/** 工具单选顺序 = 面板只暴露的两个工具；其余 EditorTool 一律不出现在这里。 */
constexpr EditorTool kCellTools[] = {EditorTool::Select, EditorTool::Place};
constexpr const char* kCellToolNames[] = {"选择（左键拾取 / 拖动建筑 = 移动）",
	"放置建筑（左键放置，足迹自动）"};

}  // namespace

/** pimpl 的 wx 侧实现：控件指针 + 事件绑定，接口面看不到 wx 类型。 */
struct CellMapPanel::Impl {
	wxRadioBox* tools = nullptr;
	wxChoice* assetChoice = nullptr;
	wxCheckBox* follow = nullptr;
	wxStaticText* status = nullptr;
	// 下拉内容的本地缓存：size + 首条 label 判变，避免每 150ms 重建（选择会丢）。
	size_t assetCount = 0;
	std::string firstAssetLabel;

	/** 资产下拉：列表版本（size + 首条 label）变了才重填；选择跟随 placeAssetIndex（夹界）。 */
	void syncAssets(EditorUiLink& link, const std::vector<EditorAssetEntry>& entries) {
		const std::string first = entries.empty() ? std::string{} : entries.front().label;
		if (entries.size() != assetCount || first != firstAssetLabel) {
			assetCount = entries.size();
			firstAssetLabel = first;
			assetChoice->Clear();
			for (const EditorAssetEntry& entry : entries)
				assetChoice->Append(wxString::FromUTF8(entry.label.empty()
					? fmt::format("asset {}", entry.asset) : entry.label));
		}
		if (assetChoice->GetCount() == 0)
			return;
		const int index = static_cast<int>(std::min<uint32_t>(link.placeAssetIndex.load(),
			static_cast<uint32_t>(assetChoice->GetCount()) - 1));
		if (assetChoice->GetSelection() != index)
			assetChoice->SetSelection(index);
	}

	/** 引擎状态行（穷尽 switch 不写 default）。 */
	static std::string engineLine(EditorEngineState state) {
		switch (state) {
			case EditorEngineState::Starting: return "引擎：启动中…\n";
			case EditorEngineState::Running: return "引擎：运行中\n";
			case EditorEngineState::Stopped: return "引擎：已停止\n";
			case EditorEngineState::Failed: return "引擎：失败（看日志）\n";
		}
		return {};
	}

	/** 选中摆放行：id + 资产 label（按 selectedAsset 在表里查，查不到只显示 id）。 */
	static std::string selectionLine(EditorUiLink& link,
		const std::vector<EditorAssetEntry>& entries) {
		const int64_t placement = link.selectedPlacement.load();
		if (placement < 0)
			return "选中摆放 id：无（用“选择”工具左键点一栋建筑）\n";
		std::string line = fmt::format("选中摆放 id={}", placement);
		const uint32_t asset = link.selectedAsset.load();
		for (const EditorAssetEntry& entry : entries)
			if (entry.asset == asset) {
				line += fmt::format("（{}）", entry.label.empty()
					? fmt::format("asset {}", asset) : entry.label);
				break;
			}
		return line + "\n";
	}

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

		// 资产下拉：条目由引擎装配期发布（refresh 里按变更重填），这里只先建空控件。
		assetChoice = std::make_unique<wxChoice>(parent, kCellAsset).release();
		add(assetChoice);
		assetChoice->Bind(wxEVT_CHOICE, [&link](wxCommandEvent& event) {
			const int selection = event.GetSelection();
			if (selection >= 0)
				link.placeAssetIndex = static_cast<uint32_t>(selection);  // 水平量
		}, kCellAsset);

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
			"选择工具按住左键拖动建筑 = 移动摆放，松手落位。\n"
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

void CellMapPanel::build(wxWindow* parent, EditorUiLink& link) {
	impl = std::make_unique<Impl>();
	impl->buildUi(parent, link);
	if (auto* logger = RLLogger::getInstance())
		logger->info("wx editor: CellMap 面板已接上（选择/放置/旋转/缩放/适配/层/删除）");
}

void CellMapPanel::refresh(EditorUiLink& link) {
	if (impl == nullptr || impl->status == nullptr || impl->assetChoice == nullptr)
		return;
	const std::vector<EditorAssetEntry> assets = link.assetList();
	impl->syncAssets(link, assets);
	std::string text = Impl::engineLine(link.engineState.load());
	text += fmt::format("doc 版本：{}\n撤销栈：{}　重做栈：{}\n",
		link.docGeneration.load(), link.undoDepth.load(), link.redoDepth.load());
	text += Impl::selectionLine(link, assets);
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
void CellMapPanel::build(wxWindow*, EditorUiLink&) {
	if (auto* logger = RLLogger::getInstance())
		logger->error("CellMap 面板需要 wxWidgets + GTK3（本次构建未找到）");
}
void CellMapPanel::refresh(EditorUiLink&) {}

#endif

}  // namespace RGL
