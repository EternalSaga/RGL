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
constexpr const char* kCellToolNames[] = {"选择（左键拾取 / 拖动建筑 = 移动）",
	"放置建筑（左键放置，足迹自动）"};

/** @return 工具在单选框里的下标（未知 = 0） */
int toolIndex(EditorTool tool) {
	for (size_t i = 0; i < std::size(kCellTools); ++i)
		if (kCellTools[i] == tool)
			return static_cast<int>(i);
	return 0;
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
	// 下拉内容的本地缓存：size + 首条 label 判变，避免每 150ms 重建（选择会丢）。
	size_t assetCount = 0;
	std::string firstAssetLabel;
	std::vector<EditorAssetEntry> cachedAssets;
	// 命令队列满等“提交当场被拒”的原因：观测里还没有它，先显示在面板自己的状态区。
	std::string localStatus;

	/** 资产下拉：列表版本（size + 首条 label）变了才重填；选中按**稳定 asset id** 映射回下标。 */
	void syncAssets(const std::vector<EditorAssetEntry>& entries, uint32_t selectedAsset) {
		const std::string first = entries.empty() ? std::string{} : entries.front().label;
		if (entries.size() != assetCount || first != firstAssetLabel) {
			assetCount = entries.size();
			firstAssetLabel = first;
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

	/** 命令按钮组：旋转/缩放/适配/层/删除/撤销/重做/保存（试玩下由 refresh 整组禁用）。 */
	void buildCommandButtons(wxWindow* parent, wxBoxSizer* root, EditorProtocol& protocol) {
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
		for (const auto& spec : specs) {
			auto* button = std::make_unique<wxButton>(parent, spec.id,
				wxString::FromUTF8(spec.label)).release();
			button->Bind(wxEVT_BUTTON, [this, &protocol, kind = spec.kind](wxCommandEvent&) {
				submit(protocol, kind);
			}, spec.id);
			root->Add(button, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8);
			commandButtons.push_back(button);
		}
	}

	/** 建右侧竖排：标题 → 工具 → 命令按钮 → 跟随 → 状态 → 提示。 */
	void buildUi(wxWindow* parent, EditorProtocol& protocol) {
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

		// 外壳模式命令：按钮只提交协议，不 import/不认识 EditorUiLink（设计稿 §4.6）。
		// 启用状态按观测里的当前模式刷新（refresh）；提交被拒（队列满）显示原因。
		struct ShellSpec { int id; const char* label; ShellModeCommand command; };
		const ShellSpec shellSpecs[] = {
			{kCellStartPlaytest, "进入试玩", ShellModeCommand::StartPlaytest},
			{kCellStopPlaytest, "停止试玩", ShellModeCommand::StopPlaytest},
			{kCellReturnEditor, "返回编辑器", ShellModeCommand::ReturnToEditor},
		};
		for (const ShellSpec& spec : shellSpecs) {
			auto* button = std::make_unique<wxButton>(parent, spec.id,
				wxString::FromUTF8(spec.label)).release();
			button->Bind(wxEVT_BUTTON, [this, &protocol, command = spec.command](wxCommandEvent&) {
				submitShell(protocol, command);
			}, spec.id);
			add(button);
			switch (spec.command) {
				case ShellModeCommand::StartPlaytest: startPlaytest = button; break;
				case ShellModeCommand::StopPlaytest: stopPlaytest = button; break;
				case ShellModeCommand::ReturnToEditor: returnEditor = button; break;
			}
		}

		wxArrayString names;
		for (const char* name : kCellToolNames)
			names.Add(wxString::FromUTF8(name));
		tools = std::make_unique<wxRadioBox>(parent, kCellTool, wxString::FromUTF8("工具"),
			wxDefaultPosition, wxDefaultSize, names, 1, wxRA_SPECIFY_COLS).release();
		tools->SetSelection(toolIndex(protocol.intents().tool));
		add(tools);
		tools->Bind(wxEVT_RADIOBOX, [&protocol](wxCommandEvent& event) {
			const int selection = event.GetSelection();
			if (selection < 0 || selection >= static_cast<int>(std::size(kCellTools)))
				return;
			EditorIntents intents = protocol.intents();  // 读-改-写：整份 LWW
			intents.tool = kCellTools[selection];
			protocol.setIntent(intents);
		}, kCellTool);

		// 资产下拉：条目由引擎装配期发布（refresh 里按变更重填），这里只先建空控件。
		assetChoice = std::make_unique<wxChoice>(parent, kCellAsset).release();
		add(assetChoice);
		assetChoice->Bind(wxEVT_CHOICE, [this, &protocol](wxCommandEvent& event) {
			const int selection = event.GetSelection();
			if (selection < 0 || static_cast<size_t>(selection) >= cachedAssets.size())
				return;
			EditorIntents intents = protocol.intents();
			intents.placeAsset = cachedAssets[static_cast<size_t>(selection)].asset;  // 稳定 id
			protocol.setIntent(intents);
		}, kCellAsset);

		buildCommandButtons(parent, root, protocol);

		extra.build(parent, root, protocol);

		follow = std::make_unique<wxCheckBox>(parent, kCellFollow,
			wxString::FromUTF8("相机跟随选中摆放")).release();
		follow->SetValue(protocol.intents().followSelected);
		add(follow);
		follow->Bind(wxEVT_CHECKBOX, [&protocol](wxCommandEvent& event) {
			EditorIntents intents = protocol.intents();
			intents.followSelected = event.IsChecked();
			protocol.setIntent(intents);
		}, kCellFollow);

		auto* hint = std::make_unique<wxStaticText>(parent, wxID_ANY, wxString::FromUTF8(
			"左键 = 当前工具，右键拖 = 轨道，滚轮 = 缩放，WASD/方向键 = 移动。\n"
			"选择工具按住左键拖动建筑 = 移动摆放，松手落位。\n"
			"Ctrl+Z 撤销 / Ctrl+Y 重做 / Ctrl+S 保存。")).release();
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
	impl->syncAssets(observation.assets, intents.placeAsset);
	impl->extra.refresh(observation, observation.mode == ControlMode::Editor);
	// 当前模式（异步刷新最多落后 150ms；真正提交仍由模式宿主裁决，按钮只是先手提示）。
	const bool editing = observation.mode == ControlMode::Editor;
	std::string text = Impl::engineLine(observation.engineState);
	text += fmt::format("模式：{}\n", editing ? "编辑器" : "试玩");
	text += fmt::format("doc 版本：{}（{}）\n撤销栈：{}　重做栈：{}\n",
		observation.docGeneration, observation.dirty ? "有未保存更改" : "已保存",
		observation.undoDepth, observation.redoDepth);
	text += Impl::selectionLine(observation);
	if (!observation.selectedScript.empty())
		text += fmt::format("选中脚本：{}\n", observation.selectedScript);
	text += fmt::format("场景：{}（{}，gen {}）{}\n",
		observation.activeScene.empty() ? "<无>" : observation.activeScene,
		phaseName(observation.scenePhase), observation.sceneGeneration,
		observation.sceneError.empty() ? std::string{} : " 错误：" + observation.sceneError);
	if (!observation.statusLine.empty())
		text += "\n" + observation.statusLine;
	if (!impl->localStatus.empty())
		text += "\n" + impl->localStatus;
	if (observation.lastRejection) {
		text += fmt::format("\n最近拒绝：{}（累计 {}）",
			observation.lastRejection->detail, observation.rejectedCommands);
	}
	impl->status->SetLabel(wxString::FromUTF8(text));
	impl->status->Wrap(240);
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
	if (auto* parent = impl->status->GetParent())
		parent->Layout();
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
