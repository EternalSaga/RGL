module;
#ifdef RGL_WX_EDITOR
#include <wx/wx.h>       // wx 控件只在实现单元（本文件 GMF）出现，接口只前向声明 wxWindow
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/collpane.h>
#include <wx/panel.h>
#include <wx/radiobox.h>
#include <wx/scrolwin.h>
#include <wx/stattext.h>
#endif
#include <fmt/format.h>
/**
 * editor_cell_panel —— CellMap 编辑器的 wx 操作面板（rleditor：`game/editor` 编辑器 UI）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * `main:wx`（app 外壳）只负责窗口/视口/输入转发/引擎线程；本模块属于**编辑器 UI 内容**，
 * 住 game/editor（打包内核时可随编辑器层一起取舍）。每个控件只经 `EditorProtocol` 说话：
 * 工具/资产/跟随写**状态意图**，按钮提交**命令**，状态文字读**观测快照**。面板不 import、
 * 也不认识 `EditorUiLink`（设计稿 §4.6 第 1 条）。失效形态不同轴：面板按钮没接上（本模块）
 * vs doc 发布/应用链断（main:cell_map）。
 *
 * ## pimpl 为什么必要
 * 接口面只有 `wxWindow*`（前向声明），wx 控件类型全部藏在私有 `Impl` 里——wx 头只在
 * 本文件 GMF 出现，且无 wx 构建时仍满足"每个 .cppm 必须登记"的门（build/refresh 空实现）。
 */
export module editor_cell_panel;

import rlstd;
import editor_protocol;  // 意图 / 命令 / 观测（面板唯一的跨线程面）
import runtime_scene;    // SceneHostPhase
import editor_cell_panel_extra;  // 扩展区（场景/脚本/Portal/Link/摄像机/场景实体转换）
import control_dispatch; // ControlMode（观测里的当前模式，按钮启用/禁用按它）
import mode_stack;       // ShellModeCommand（外壳模式命令）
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
	void build(wxWindow* parent, EditorProtocol& protocol);
	/** 把观测快照（doc 版本/栈深/选中/状态行/拒绝原因）刷进状态文字。 */
	void refresh(EditorProtocol& protocol);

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
	kCellLevelUp, kCellLevelDown, kCellDelete, kCellUndo, kCellRedo, kCellSave,
	kCellFollow, kCellStartPlaytest, kCellStopPlaytest, kCellReturnEditor,

};

/** 观测里的场景相位 → 可读名。 */
const char* phaseName(SceneHostPhase phase) {
	switch (phase) {
		case SceneHostPhase::Unloaded: return "未加载";
		case SceneHostPhase::Loaded: return "已加载";
		case SceneHostPhase::Failed: return "失败";
	}
	return "?";
}

/** 工具单选顺序 = 面板只暴露的两个工具；其余 EditorTool 一律不出现在这里。 */
constexpr EditorTool kCellTools[] = {EditorTool::Select, EditorTool::Place};
constexpr const char* kCellToolNames[] = {"选择", "放置建筑"};

/** @return 工具在单选框里的下标（未知 = 0） */
int toolIndex(EditorTool tool) {
	for (size_t i = 0; i < std::size(kCellTools); ++i)
		if (kCellTools[i] == tool)
			return static_cast<int>(i);
	return 0;
}

/** wx 控件工厂：make_unique + release，满足禁裸 new 且所有权交父窗口/SetSizer。 */
template <typename T, typename... Args>
T* makeWx(Args&&... args) {
	return std::make_unique<T>(std::forward<Args>(args)...).release();
}

/**
 * 建一个可折叠分区：标题栏常驻、内容默认展开或折叠，避免低频控件常驻挤压视口。
 * @return 内容容器 sizer（调用方把控件加进去）
 */
wxBoxSizer* section(wxWindow* parent, wxSizer* root, const char* title, bool expanded) {
	auto* pane = makeWx<wxCollapsiblePane>(parent, wxID_ANY, wxString::FromUTF8(title),
		wxDefaultPosition, wxDefaultSize, wxCP_DEFAULT_STYLE | wxCP_NO_TLW_RESIZE);
	auto* content = makeWx<wxBoxSizer>(wxVERTICAL);
	pane->GetPane()->SetSizer(content);
	pane->Collapse(!expanded);
	pane->Bind(wxEVT_COLLAPSIBLEPANE_CHANGED, [pane](wxCollapsiblePaneEvent&) {
		wxWindow* window = pane->GetParent();
		if (window == nullptr)
			return;
		window->Layout();
		if (auto* scrolled = wxDynamicCast(window, wxScrolledWindow))
			scrolled->FitInside();
	});
	root->Add(pane, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 4);
	return content;
}

}  // namespace

/** pimpl 的 wx 侧实现：控件指针 + 事件绑定，接口面看不到 wx 类型。 */
struct CellMapPanel::Impl {
	wxRadioBox* tools = nullptr;
	wxChoice* assetChoice = nullptr;
	wxCheckBox* follow = nullptr;
	wxStaticText* status = nullptr;
	wxButton* startPlaytest = nullptr;
	wxButton* stopPlaytest = nullptr;
	wxButton* returnEditor = nullptr;
	CellPanelExtra extra;
	std::vector<wxButton*> commandButtons;  ///< 编辑命令按钮（含保存；试玩下整组禁用）
	std::vector<EditorAssetEntry> cachedAssets;
	// 命令队列满等“提交当场被拒”的原因：观测里还没有它，先显示在面板自己的状态区。
	std::string localStatus;
	// 上次写进状态控件的完整文本：只在变化时 SetLabel+Wrap，避免每 150ms 重排。
	std::string lastStatus;

	/** 资产条目逐字段相等（缓存判变用；EditorAssetEntry 没有默认 operator==）。 */
	static bool sameAsset(const EditorAssetEntry& a, const EditorAssetEntry& b) {
		return a.asset == b.asset && a.label == b.label && a.widthM == b.widthM
			&& a.depthM == b.depthM && a.heightM == b.heightM
			&& a.poolCapacity == b.poolCapacity;
	}

	/** 资产下拉：内容变了才重填；选中按**稳定 asset id** 映射回下标。 */
	void syncAssets(const std::vector<EditorAssetEntry>& entries, uint32_t selectedAsset) {
		bool changed = entries.size() != cachedAssets.size();
		for (size_t i = 0; !changed && i < entries.size(); ++i)
			changed = !sameAsset(entries[i], cachedAssets[i]);
		if (changed) {
			cachedAssets = entries;
			assetChoice->Clear();
			for (const EditorAssetEntry& entry : entries)
				assetChoice->Append(wxString::FromUTF8(entry.label.empty()
					? fmt::format("asset {}", entry.asset) : entry.label));
		}
		if (assetChoice->GetCount() == 0)
			return;
		int index = 0;
		for (size_t i = 0; i < cachedAssets.size(); ++i)
			if (cachedAssets[i].asset == selectedAsset) {
				index = static_cast<int>(i);
				break;
			}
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
	static std::string selectionLine(const EditorObservation& observation) {
		if (observation.selectedPlacement < 0)
			return "选中摆放 id：无（用“选择”工具左键点一栋建筑）\n";
		std::string line = fmt::format("选中摆放 id={}", observation.selectedPlacement);
		for (const EditorAssetEntry& entry : observation.assets)
			if (entry.asset == observation.selectedAsset) {
				line += fmt::format("（{}）", entry.label.empty()
					? fmt::format("asset {}", observation.selectedAsset) : entry.label);
				break;
			}
		return line + "\n";
	}

	/** 状态区文本：观测快照 + 面板本地拒绝原因（一行一块，紧凑显示）。 */
	std::string statusText(const EditorObservation& observation, bool editing) const {
		std::string text = engineLine(observation.engineState);
		text += fmt::format("模式：{} · doc {}（{}）· 撤销 {} / 重做 {}\n",
			editing ? "编辑器" : "试玩", observation.docGeneration,
			observation.dirty ? "未保存" : "已保存", observation.undoDepth,
			observation.redoDepth);
		text += selectionLine(observation);
		if (!observation.selectedScript.empty())
			text += fmt::format("选中脚本：{}\n", observation.selectedScript);
		text += fmt::format("场景：{}（{}，gen {}）{}\n",
			observation.activeScene.empty() ? "<无>" : observation.activeScene,
			phaseName(observation.scenePhase), observation.sceneGeneration,
			observation.sceneError.empty() ? std::string{} : " 错误：" + observation.sceneError);
		if (!observation.statusLine.empty())
			text += observation.statusLine + "\n";
		if (!localStatus.empty())
			text += localStatus + "\n";
		if (observation.lastRejection)
			text += fmt::format("最近拒绝：{}（累计 {}）",
				observation.lastRejection->detail, observation.rejectedCommands);
		return text;
	}

	/** 只在文本变化时写控件并按当前宽度重排（避免每 150ms 触发一次 Layout）。 */
	void updateStatus(const std::string& text) {
		if (text == lastStatus)
			return;
		lastStatus = text;
		status->SetLabel(wxString::FromUTF8(text));
		const int width = status->GetParent() == nullptr ? 240
			: std::max(120, status->GetParent()->GetClientSize().x - 16);
		status->Wrap(width);
		if (auto* parent = status->GetParent())
			parent->Layout();
	}

	/** 命令提交：被拒（队列满）时留下面板本地原因，并写进协议观测（不静默）。 */
	void submit(EditorProtocol& protocol, EditorCommandKind kind) {
		const SubmitResult result = protocol.submitCommand(kind);
		localStatus = result.accepted ? std::string{} : result.reason;
		if (!result.accepted)
			protocol.noteRejection(EditorRejection{.code = "command.queue_full",
				.detail = result.reason, .sequence = 0});
	}

	/** 外壳模式命令提交：拒绝（队列满）时同一条口径，不静默。 */
	void submitShell(EditorProtocol& protocol, ShellModeCommand command) {
		const SubmitResult result = protocol.submitShellCommand(command);
		localStatus = result.accepted ? std::string{} : result.reason;
		if (!result.accepted)
			protocol.noteRejection(EditorRejection{.code = "mode.queue_full",
				.detail = result.reason, .sequence = 0});
	}

	/** 命令按钮组：旋转/缩放/适配/层/删除/撤销/重做/保存（两列；试玩下由 refresh 整组禁用）。 */
	void buildCommandButtons(wxWindow* parent, wxSizer* content, EditorProtocol& protocol) {
		struct ButtonSpec { int id; const char* label; EditorCommandKind kind; };
		const ButtonSpec specs[] = {
			{kCellRotate, "旋转 90°", EditorCommandKind::Rotate},
			{kCellScaleUp, "缩放 +5%", EditorCommandKind::ScaleUp},
			{kCellScaleDown, "缩放 −5%", EditorCommandKind::ScaleDown},
			{kCellFit, "适配占格", EditorCommandKind::Fit},
			{kCellLevelUp, "层 +1", EditorCommandKind::LevelUp},
			{kCellLevelDown, "层 −1", EditorCommandKind::LevelDown},
			{kCellDelete, "删除", EditorCommandKind::DeleteSelected},
			{kCellUndo, "撤销", EditorCommandKind::Undo},
			{kCellRedo, "重做", EditorCommandKind::Redo},
			{kCellSave, "保存", EditorCommandKind::Save},
		};
		auto* grid = makeWx<wxGridSizer>(2, 4, 4);
		for (const auto& spec : specs) {
			auto* button = makeWx<wxButton>(parent, spec.id, wxString::FromUTF8(spec.label));
			button->Bind(wxEVT_BUTTON, [this, &protocol, kind = spec.kind](wxCommandEvent&) {
				submit(protocol, kind);
			}, spec.id);
			grid->Add(button, 1, wxEXPAND);
			commandButtons.push_back(button);
		}
		content->Add(grid, 0, wxEXPAND | wxBOTTOM, 4);
	}

	/** 工具单选 + 放置资产下拉（资产跨边界传稳定 asset id，不传下标）。 */
	void buildToolAndAsset(wxWindow* parent, wxSizer* content, EditorProtocol& protocol) {
		wxArrayString names;
		for (const char* name : kCellToolNames)
			names.Add(wxString::FromUTF8(name));
		tools = makeWx<wxRadioBox>(parent, kCellTool, wxString::FromUTF8("工具"),
			wxDefaultPosition, wxDefaultSize, names, 1, wxRA_SPECIFY_COLS);
		tools->SetSelection(toolIndex(protocol.intents().tool));
		content->Add(tools, 0, wxEXPAND | wxBOTTOM, 4);
		tools->Bind(wxEVT_RADIOBOX, [&protocol](wxCommandEvent& event) {
			const int selection = event.GetSelection();
			if (selection < 0 || selection >= static_cast<int>(std::size(kCellTools)))
				return;
			EditorIntents intents = protocol.intents();  // 读-改-写：整份 LWW
			intents.tool = kCellTools[selection];
			protocol.setIntent(intents);
		}, kCellTool);

		// 资产下拉：条目由引擎装配期发布（refresh 里按变更重填），这里只先建空控件。
		auto* row = makeWx<wxBoxSizer>(wxHORIZONTAL);
		row->Add(makeWx<wxStaticText>(parent, wxID_ANY, wxString::FromUTF8("放置资产")),
			0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);
		assetChoice = makeWx<wxChoice>(parent, kCellAsset);
		row->Add(assetChoice, 1, wxEXPAND);
		content->Add(row, 0, wxEXPAND | wxBOTTOM, 4);
		assetChoice->Bind(wxEVT_CHOICE, [this, &protocol](wxCommandEvent& event) {
			const int selection = event.GetSelection();
			if (selection < 0 || static_cast<size_t>(selection) >= cachedAssets.size())
				return;
			EditorIntents intents = protocol.intents();
			intents.placeAsset = cachedAssets[static_cast<size_t>(selection)].asset;  // 稳定 id
			protocol.setIntent(intents);
		}, kCellAsset);
	}

	/** 外壳模式按钮一行（进入试玩 / 停止试玩 / 返回编辑器）。 */
	void buildModeRow(wxWindow* parent, wxSizer* content, EditorProtocol& protocol) {
		struct ShellSpec { int id; const char* label; ShellModeCommand command; };
		const ShellSpec shellSpecs[] = {
			{kCellStartPlaytest, "进入试玩", ShellModeCommand::StartPlaytest},
			{kCellStopPlaytest, "停止试玩", ShellModeCommand::StopPlaytest},
			{kCellReturnEditor, "返回编辑器", ShellModeCommand::ReturnToEditor},
		};
		auto* row = makeWx<wxBoxSizer>(wxHORIZONTAL);
		for (const ShellSpec& spec : shellSpecs) {
			auto* button = makeWx<wxButton>(parent, spec.id, wxString::FromUTF8(spec.label));
			button->Bind(wxEVT_BUTTON, [this, &protocol, command = spec.command](wxCommandEvent&) {
				submitShell(protocol, command);
			}, spec.id);
			row->Add(button, 1, wxEXPAND | wxRIGHT, 4);
			switch (spec.command) {
				case ShellModeCommand::StartPlaytest: startPlaytest = button; break;
				case ShellModeCommand::StopPlaytest: stopPlaytest = button; break;
				case ShellModeCommand::ReturnToEditor: returnEditor = button; break;
			}
		}
		content->Add(row, 0, wxEXPAND | wxBOTTOM, 4);
	}

	/** 建右侧紧凑分区：状态条常驻，低频内容收进折叠分区，不逐控件加四边距。 */
	void buildUi(wxWindow* parent, EditorProtocol& protocol) {
		auto* root = makeWx<wxBoxSizer>(wxVERTICAL);
		auto* title = makeWx<wxStaticText>(parent, wxID_ANY, wxString::FromUTF8("CellMap 编辑器"));
		wxFont font = title->GetFont();
		font.SetPointSize(font.GetPointSize() + 3);
		font.SetWeight(wxFONTWEIGHT_BOLD);
		title->SetFont(font);
		root->Add(title, 0, wxLEFT | wxRIGHT | wxTOP, 6);

		auto* scroll = makeWx<wxScrolledWindow>(parent, wxID_ANY, wxDefaultPosition,
			wxDefaultSize, wxVSCROLL);
		scroll->SetScrollRate(0, 8);
		auto* sections = makeWx<wxBoxSizer>(wxVERTICAL);
		scroll->SetSizer(sections);
		root->Add(scroll, 1, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 4);

		wxBoxSizer* edit = section(scroll, sections, "编辑（工具 / 资产 / 命令 / 模式）", true);
		buildModeRow(scroll, edit, protocol);
		buildToolAndAsset(scroll, edit, protocol);
		buildCommandButtons(scroll, edit, protocol);
		follow = makeWx<wxCheckBox>(scroll, kCellFollow,
			wxString::FromUTF8("相机跟随选中摆放"));
		follow->SetValue(protocol.intents().followSelected);
		edit->Add(follow, 0, wxEXPAND | wxBOTTOM, 4);
		follow->Bind(wxEVT_CHECKBOX, [&protocol](wxCommandEvent& event) {
			EditorIntents intents = protocol.intents();
			intents.followSelected = event.IsChecked();
			protocol.setIntent(intents);
		}, kCellFollow);
		auto* hint = makeWx<wxStaticText>(scroll, wxID_ANY, wxString::FromUTF8(
			"左键 = 当前工具，右键拖 = 轨道，滚轮 = 缩放，WASD/方向键 = 移动。\n"
			"选择工具按住左键拖动建筑 = 移动摆放，松手落位；放置工具按足迹落点。\n"
			"Ctrl+Z 撤销 / Ctrl+Y 重做 / Ctrl+S 保存。"));
		hint->SetForegroundColour(wxColour(90, 90, 90));
		hint->Wrap(260);
		edit->Add(hint, 0, wxEXPAND | wxTOP, 4);

		extra.build(scroll, sections, protocol);
		scroll->FitInside();

		status = makeWx<wxStaticText>(parent, wxID_ANY, wxString::FromUTF8("引擎启动中…"));
		root->Add(status, 0, wxEXPAND | wxALL, 6);
		parent->SetSizer(root);
		parent->SetMinSize(wxSize(300, -1));
	}
};

CellMapPanel::~CellMapPanel() = default;

void CellMapPanel::build(wxWindow* parent, EditorProtocol& protocol) {
	impl = std::make_unique<Impl>();
	impl->buildUi(parent, protocol);
	if (auto* logger = RLLogger::getInstance())
		logger->info("wx editor: CellMap 面板已接上（选择/放置/旋转/缩放/适配/层/删除，经协议）");
}

void CellMapPanel::refresh(EditorProtocol& protocol) {
	if (impl == nullptr || impl->status == nullptr || impl->assetChoice == nullptr)
		return;
	// 一次 copy 拿整版观测：下面每个字段都来自同一 revision，不逐字段拼混合态。
	const EditorObservation observation = protocol.observation();
	const EditorIntents intents = protocol.intents();
	const bool editing = observation.mode == ControlMode::Editor;
	impl->syncAssets(observation.assets, intents.placeAsset);
	impl->extra.refresh(observation, editing);
	// 当前模式（异步刷新最多落后 150ms；真正提交仍由模式宿主裁决，按钮只是先手提示）。
	impl->updateStatus(impl->statusText(observation, editing));
	impl->follow->SetValue(intents.followSelected);
	// 试玩下停用编辑器交互（工具/资产/跟随/九个命令按钮）；外壳按钮按模式互斥启用。
	impl->tools->Enable(editing);
	impl->assetChoice->Enable(editing);
	impl->follow->Enable(editing);
	for (wxButton* button : impl->commandButtons)
		button->Enable(editing);
	impl->startPlaytest->Enable(editing);
	impl->stopPlaytest->Enable(!editing);
	impl->returnEditor->Enable(!editing);
}

#else  // !RGL_WX_EDITOR：无 wx 构建仍满足 CMake 的"每个 .cppm 必须登记"

struct CellMapPanel::Impl {};
CellMapPanel::~CellMapPanel() = default;
void CellMapPanel::build(wxWindow*, EditorProtocol&) {
	if (auto* logger = RLLogger::getInstance())
		logger->error("CellMap 面板需要 wxWidgets + GTK3（本次构建未找到）");
}
void CellMapPanel::refresh(EditorProtocol&) {}

#endif

}  // namespace RGL
