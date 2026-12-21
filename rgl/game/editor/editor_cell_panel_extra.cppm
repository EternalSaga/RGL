module;
#ifdef RGL_WX_EDITOR
#include <wx/wx.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/collpane.h>
#include <wx/file.h>
#include <wx/listbox.h>
#include <wx/scrolwin.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/utils.h>
#include <filesystem>  // 打开目录按钮的存在性检查（GMF 例外清单成员，同 main:cell_map）
#endif
#include <fmt/format.h>
/**
 * editor_cell_panel_extra —— CellMap 面板的扩展区（场景/脚本/Portal/Link/摄像机/场景实体转换）。
 * 自 editor_cell_panel 拆出（触发点 = 文件代码行 > 500）；接口只暴露 wxWindow/wxSizer 前向声明，
 * wx 控件类型全部藏在 pimpl，所有操作仍只经 EditorProtocol。
 */
export module editor_cell_panel_extra;

import rlstd;
import editor_protocol;
import mesh_cell_map;
import runtime_scene;
import rllogger;

#ifndef RGL_WX_EDITOR
class wxWindow;
class wxSizer;
#endif

namespace RGL {

/** 扩展区控件与状态（pimpl 藏 wx 类型）。 */
export class CellPanelExtra {
  public:
	/** 构造空扩展区（控件在 build 里创建）。 */
	CellPanelExtra();
	/** 析构：控件由 wx 父窗口持有，只释放 pimpl。 */
	~CellPanelExtra();
	/** 不可拷贝（独占 pimpl）。 */
	CellPanelExtra(const CellPanelExtra&) = delete;
	/** 不可赋值（同拷贝）。 */
	CellPanelExtra& operator=(const CellPanelExtra&) = delete;
	/** 在父窗口的竖排 sizer 上建全部扩展控件并绑事件。 */
	void build(wxWindow* parent, wxSizer* root, EditorProtocol& protocol);
	/** 刷新下拉/列表与启用态（只读观测快照）。 */
	void refresh(const EditorObservation& observation, bool editing);

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

#ifdef RGL_WX_EDITOR

namespace {

enum : int {
	kExtraSceneName = wxID_HIGHEST + 2000,
	kExtraLoadScene, kExtraUnloadScene, kExtraSceneList, kExtraConvert,
	kExtraScriptChoice, kExtraBindScript, kExtraClearScript, kExtraScriptName,
	kExtraNewScript, kExtraPortalX, kExtraPortalZ, kExtraPortalLevel, kExtraPortalRadius,
	kExtraPortalTarget, kExtraAddPortal, kExtraDoorPortal, kExtraRemovePortal,
	kExtraPortalList, kExtraLinkFrom, kExtraLinkFromLevel, kExtraLinkTo, kExtraLinkToLevel,
	kExtraLinkKind, kExtraAddLink, kExtraRemoveLink, kExtraLinkList, kExtraCamMode,
	kExtraCamFollow, kExtraCamHeight, kExtraCamDistance, kExtraCamYaw, kExtraCamPitch,
	kExtraCamRotate, kExtraCamApply, kExtraCamClear,
};

constexpr const char* kScriptTemplate = R"lua(-- entity script: on_start(id) / on_interact(id)
return {
    on_start = function(id) end,
    on_interact = function(id) end,
}
)lua";

/** 读取文本控件为 double（空串/非法 = nullopt）。 */
std::optional<double> textDouble(wxTextCtrl* ctrl) {
	double value = 0.0;
	const wxString text = ctrl->GetValue().Trim(true).Trim(false);
	return text.empty() || !text.ToDouble(&value) ? std::nullopt
		: std::optional<double>{value};
}

/** 读取文本控件为整数（空串/非法 = nullopt）。 */
std::optional<long> textLong(wxTextCtrl* ctrl) {
	long value = 0;
	const wxString text = ctrl->GetValue().Trim(true).Trim(false);
	return text.empty() || !text.ToLong(&value) ? std::nullopt : std::optional<long>{value};
}

/** 用 Zed 异步打开脚本文件。 */
void openInZed(const std::string& path) {
	const std::string cmd = "zed \"" + path + "\"";
	if (wxExecute(wxString::FromUTF8(cmd), wxEXEC_ASYNC) == 0)
		if (auto* logger = RLLogger::getInstance())
			logger->warn("wx editor: 启动 Zed 失败: {}", cmd);
}

/**
 * 建一个可折叠分区：标题栏常驻、内容默认展开或折叠，低频控件不常驻挤压视口。
 * @return 内容容器 sizer（调用方把控件加进去）
 */
wxBoxSizer* section(wxWindow* parent, wxSizer* root, const char* title, bool expanded) {
	auto* pane = std::make_unique<wxCollapsiblePane>(parent, wxID_ANY,
		wxString::FromUTF8(title), wxDefaultPosition, wxDefaultSize,
		wxCP_DEFAULT_STYLE | wxCP_NO_TLW_RESIZE).release();
	auto* content = std::make_unique<wxBoxSizer>(wxVERTICAL).release();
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

/** 场景实体逐字段相等（缓存判变用；EditorSceneEntityEntry 没有默认 operator==）。 */
bool sameSceneEntry(const EditorSceneEntityEntry& a, const EditorSceneEntityEntry& b) {
	return a.asset == b.asset && a.slot == b.slot && a.label == b.label
		&& a.position == b.position && a.yawDeg == b.yawDeg && a.scale == b.scale;
}

/**
 * 稳定刷新下拉/列表：内容变了才 Clear+重填；选中项按稳定 key 恢复（不整表闪）。
 * @param equal 内容相等判据（元素可能没有 operator==）
 * @param key 稳定 id（asset id / 全字段 / asset+slot / 脚本路径）
 * @param label 展示文本
 * @param force 列表外字段（如已转换集合）变化时也重建
 */
template <typename Widget, typename T, typename EqFn, typename KeyFn, typename LabelFn>
void rebuildItems(Widget* widget, const std::vector<T>& items, std::vector<T>& cache,
	EqFn equal, KeyFn key, LabelFn label, bool force = false) {
	if (!force && std::ranges::equal(items, cache, equal))
		return;
	using Key = decltype(key(std::declval<const T&>()));
	const int previousIndex = widget->GetSelection();
	const std::optional<Key> previous =
		previousIndex >= 0 && static_cast<size_t>(previousIndex) < cache.size()
		? std::optional<Key>{key(cache[static_cast<size_t>(previousIndex)])}
		: std::nullopt;
	cache = items;
	widget->Clear();
	for (const T& item : items)
		widget->Append(wxString::FromUTF8(label(item)));
	if (!previous)
		return;
	for (size_t i = 0; i < cache.size(); ++i)
		if (key(cache[i]) == *previous) {
			widget->SetSelection(static_cast<int>(i));
			return;
		}
}

}  // namespace

/** 扩展区 pimpl：控件指针 + 列表缓存 + 待确认转换 asset。 */
struct CellPanelExtra::Impl {
	wxTextCtrl* sceneName = nullptr;
	wxTextCtrl* scriptName = nullptr;
	wxChoice* scriptChoice = nullptr;
	wxChoice* camMode = nullptr;
	wxCheckBox* camFollow = nullptr;
	wxCheckBox* camRotate = nullptr;
	wxTextCtrl* camHeight = nullptr;
	wxTextCtrl* camDistance = nullptr;
	wxTextCtrl* camYaw = nullptr;
	wxTextCtrl* camPitch = nullptr;
	wxTextCtrl* portalX = nullptr;
	wxTextCtrl* portalZ = nullptr;
	wxTextCtrl* portalLevel = nullptr;
	wxTextCtrl* portalRadius = nullptr;
	wxTextCtrl* portalTarget = nullptr;
	wxListBox* portalList = nullptr;
	wxTextCtrl* linkFrom = nullptr;
	wxTextCtrl* linkFromLevel = nullptr;
	wxTextCtrl* linkTo = nullptr;
	wxTextCtrl* linkToLevel = nullptr;
	wxChoice* linkKind = nullptr;
	wxListBox* linkList = nullptr;
	wxListBox* sceneList = nullptr;
	std::vector<std::string> cachedScripts;
	std::vector<Portal> cachedPortals;
	std::vector<CellLink> cachedLinks;
	std::vector<EditorSceneEntityEntry> cachedSceneEntities;
	std::vector<uint32_t> cachedConvertedAssets;
	uint32_t pendingConvertAsset = 0;
	EditorProtocol* protocol = nullptr;

	void addWidget(wxSizer* root, wxWindow* control) {
		root->Add(control, 0, wxEXPAND | wxBOTTOM, 3);
	}
	wxButton* button(wxWindow* parent, wxSizer* root, const char* label,
		std::function<void()> fn) {
		auto* b = std::make_unique<wxButton>(parent, wxID_ANY,
			wxString::FromUTF8(label)).release();
		b->Bind(wxEVT_BUTTON, [fn](wxCommandEvent&) { fn(); });
		addWidget(root, b);
		return b;
	}
	void label(wxWindow* parent, wxSizer* root, const char* text) {
		addWidget(root, std::make_unique<wxStaticText>(parent, wxID_ANY,
			wxString::FromUTF8(text)).release());
	}
	wxTextCtrl* text(wxWindow* parent, wxSizer* root, int id, const char* hint) {
		auto* t = std::make_unique<wxTextCtrl>(parent, id,
			wxString::FromUTF8(hint)).release();
		addWidget(root, t);
		return t;
	}
	void noteRejected(std::string message) {
		if (protocol != nullptr)
			protocol->noteRejection(EditorRejection{.code = "panel.input_invalid",
				.detail = std::move(message), .sequence = 0});
	}
	/**
	 * 用桌面默认程序打开目录（与「打开脚本目录」同一条归因：wxLaunchDefaultApplication →
	 * xdg-open → noteRejected）。空路径 = 引擎还没发布；不存在 = 点名路径，不静默。
	 */
	void openDirectory(const std::string& dir, const char* what) {
		if (dir.empty())
			return noteRejected(fmt::format("打开{}：路径未发布（引擎会话尚未启动完成）", what));
		std::error_code ec;
		if (!std::filesystem::is_directory(dir, ec))
			return noteRejected(fmt::format("打开{}：目录不存在 {}", what, dir));
		if (wxLaunchDefaultApplication(wxString::FromUTF8(dir)))
			return;
		if (wxExecute(wxString::FromUTF8("xdg-open \"" + dir + "\""), wxEXEC_ASYNC) == 0)
			noteRejected(fmt::format("无法打开{}：{}", what, dir));
	}
	std::optional<Portal> makePortal() const {
		const auto x = textLong(portalX), z = textLong(portalZ), lv = textLong(portalLevel);
		const auto r = textDouble(portalRadius);
		const std::string target = portalTarget->GetValue().Trim(true).Trim(false).ToStdString();
		if (!x || !z || !lv || *x < 0 || *z < 0 || *lv < 0 || *lv > 255 || !r || *r <= 0.0
			|| target.empty())
			return std::nullopt;
		Portal p;
		p.cellX = static_cast<uint32_t>(*x);
		p.cellZ = static_cast<uint32_t>(*z);
		p.level = static_cast<uint8_t>(*lv);
		p.radiusM = *r;
		p.targetScene = target;
		return p;
	}
	std::optional<CellLink> makeLink() const {
		const auto from = textLong(linkFrom), fl = textLong(linkFromLevel);
		const auto to = textLong(linkTo), tl = textLong(linkToLevel);
		if (!from || !to || !fl || !tl || *from < 0 || *to < 0 || *fl < 0 || *fl > 255
			|| *tl < 0 || *tl > 255)
			return std::nullopt;
		CellLink link;
		link.fromCell = static_cast<uint32_t>(*from);
		link.toCell = static_cast<uint32_t>(*to);
		link.fromLevel = static_cast<uint8_t>(*fl);
		link.toLevel = static_cast<uint8_t>(*tl);
		switch (std::max(0, linkKind->GetSelection())) {
			case 0: link.kind = LinkKind::Ramp; break;
			case 1: link.kind = LinkKind::Stairs; break;
			case 2: link.kind = LinkKind::Ladder; break;
			case 3: link.kind = LinkKind::Drop; break;
			default: link.kind = LinkKind::Elevator; break;
		}
		return link;
	}
	void buildSceneSection(wxWindow* parent, wxSizer* root);
	void buildScriptSection(wxWindow* parent, wxSizer* root);
	void buildPortalLinkSection(wxWindow* parent, wxSizer* root);
	void buildCameraSection(wxWindow* parent, wxSizer* root);
	void syncScripts(const std::vector<std::string>& scripts);
	void syncPortals(const std::vector<Portal>& portals);
	void syncLinks(const std::vector<CellLink>& links);
	void syncSceneEntities(const EditorObservation& observation);
	void syncLists(const EditorObservation& observation);
};

void CellPanelExtra::Impl::buildSceneSection(wxWindow* parent, wxSizer* root) {
	label(parent, root, "场景（dirty doc 先保存再切换）");
	sceneName = text(parent, root, kExtraSceneName, "interior_ground");
	button(parent, root, "加载场景档", [this] {
		const std::string name = sceneName->GetValue().Trim(true).Trim(false).ToStdString();
		if (name.empty())
			return noteRejected("加载场景：场景档名不能为空");
		if (protocol->observation().dirty)
			return noteRejected("当前 doc 有未保存更改：请先保存（或撤销）再切换场景");
		SceneActivationIntent intent;
		intent.kind = SceneActivationKind::Load;
		intent.load.sceneProfile = name;
		protocol->submitSceneActivation(std::move(intent));
	});
	button(parent, root, "卸载场景", [this] {
		if (protocol->observation().dirty)
			return noteRejected("当前 doc 有未保存更改：请先保存再卸载场景");
		SceneActivationIntent intent;
		intent.kind = SceneActivationKind::Unload;
		protocol->submitSceneActivation(std::move(intent));
	});
	label(parent, root, "场景实体 → Placement（按 asset 整组；显著吸附需再点一次确认）");
	sceneList = std::make_unique<wxListBox>(parent, kExtraSceneList).release();
	addWidget(root, sceneList);
	button(parent, root, "转为 Placement", [this] {
		const int sel = sceneList->GetSelection();
		if (sel < 0 || static_cast<size_t>(sel) >= cachedSceneEntities.size())
			return noteRejected("转换场景实体：先在列表里选一条");
		const uint32_t asset = cachedSceneEntities[static_cast<size_t>(sel)].asset;
		const bool confirmed = pendingConvertAsset == asset;
		protocol->submitConvertSceneAsset(asset, confirmed);
		pendingConvertAsset = confirmed ? 0 : asset;
	});
	// 目录入口（编辑守则 §4.2.9「原始 Lua 与所在目录始终一键可达」）：路径由引擎启动观测发布。
	button(parent, root, "打开场景目录", [this] {
		openDirectory(protocol->observation().sceneDir, "场景目录");
	});
	button(parent, root, "打开资产目录", [this] {
		openDirectory(protocol->observation().assetDir, "资产目录");
	});
}

void CellPanelExtra::Impl::buildScriptSection(wxWindow* parent, wxSizer* root) {
	label(parent, root, "每实体脚本（绑定到选中摆放；外部编辑器默认 Zed）");
	scriptChoice = std::make_unique<wxChoice>(parent, kExtraScriptChoice).release();
	addWidget(root, scriptChoice);
	button(parent, root, "绑定选中摆放", [this] {
		const auto obs = protocol->observation();
		if (obs.selectedPlacement < 0)
			return noteRejected("绑定脚本：先选中一个摆放");
		const int sel = scriptChoice->GetSelection();
		if (sel < 0 || static_cast<size_t>(sel) >= cachedScripts.size())
			return noteRejected("绑定脚本：先在下拉里选一份脚本");
		protocol->submitPlacementScript(static_cast<uint32_t>(obs.selectedPlacement),
			cachedScripts[static_cast<size_t>(sel)]);
	});
	button(parent, root, "清除脚本绑定", [this] {
		const auto obs = protocol->observation();
		if (obs.selectedPlacement < 0)
			return noteRejected("清除脚本：先选中一个摆放");
		protocol->submitPlacementScript(static_cast<uint32_t>(obs.selectedPlacement),
			std::nullopt);
	});
	scriptName = text(parent, root, kExtraScriptName, "new_entity.lua");
	button(parent, root, "新建脚本并用 Zed 打开", [this] {
		const auto obs = protocol->observation();
		std::string name = scriptName->GetValue().Trim(true).Trim(false).ToStdString();
		if (name.empty() || obs.scriptsDir.empty())
			return noteRejected("新建脚本：脚本目录未就绪或文件名为空");
		if (!name.ends_with(".lua"))
			name += ".lua";
		const std::string path = obs.scriptsDir + "/" + name;
		wxFile file(wxString::FromUTF8(path), wxFile::write);
		if (!file.IsOpened())
			return noteRejected("新建脚本失败：无法写入 " + path);
		file.Write(kScriptTemplate);
		file.Close();
		openInZed(path);
	});
	button(parent, root, "打开脚本目录", [this] {
		openDirectory(protocol->observation().scriptsDir, "脚本目录");
	});
}

void CellPanelExtra::Impl::buildPortalLinkSection(wxWindow* parent, wxSizer* root) {
	label(parent, root, "Portal（E 交互；目标格/层/交互距离/目标场景）");
	portalX = text(parent, root, kExtraPortalX, "x");
	portalZ = text(parent, root, kExtraPortalZ, "z");
	portalLevel = text(parent, root, kExtraPortalLevel, "level");
	portalRadius = text(parent, root, kExtraPortalRadius, "1.5");
	portalTarget = text(parent, root, kExtraPortalTarget, "village_exterior");
	button(parent, root, "按格新增 Portal", [this] {
		auto p = makePortal();
		if (!p)
			return noteRejected("Portal：格 x/z、层、交互距离、目标场景须合法");
		protocol->submitAddPortal(std::move(*p));
	});
	button(parent, root, "选中摆放门口新增 Portal", [this] {
		const auto obs = protocol->observation();
		if (obs.selectedPlacement < 0)
			return noteRejected("门口 Portal：先选中一个摆放");
		auto p = makePortal();
		if (!p)
			return noteRejected("门口 Portal：交互距离/目标场景须合法");
		const bool rotated = obs.selectedYaw == 90 || obs.selectedYaw == 270;
		const uint32_t w = rotated ? obs.selectedDepth : obs.selectedWidth;
		const uint32_t d = rotated ? obs.selectedWidth : obs.selectedDepth;
		p->cellX = static_cast<uint32_t>(std::max(0, obs.selectedCellX)) + w / 2;
		p->cellZ = static_cast<uint32_t>(std::max(0, obs.selectedCellZ)) + d;
		p->level = static_cast<uint8_t>(obs.selectedLevel);
		protocol->submitAddPortal(std::move(*p));
	});
	portalList = std::make_unique<wxListBox>(parent, kExtraPortalList).release();
	addWidget(root, portalList);
	button(parent, root, "删除选中 Portal", [this] {
		const int sel = portalList->GetSelection();
		if (sel < 0 || static_cast<size_t>(sel) >= cachedPortals.size())
			return noteRejected("删除 Portal：先在列表里选一条");
		protocol->submitRemovePortal(cachedPortals[static_cast<size_t>(sel)].id);
	});
	label(parent, root, "Link（from/to = 格下标；kind=ramp/stairs/ladder/drop/elevator）");
	linkFrom = text(parent, root, kExtraLinkFrom, "from cell");
	linkFromLevel = text(parent, root, kExtraLinkFromLevel, "from level");
	linkTo = text(parent, root, kExtraLinkTo, "to cell");
	linkToLevel = text(parent, root, kExtraLinkToLevel, "to level");
	linkKind = std::make_unique<wxChoice>(parent, kExtraLinkKind).release();
	for (const char* kind : {"ramp", "stairs", "ladder", "drop", "elevator"})
		linkKind->Append(wxString::FromUTF8(kind));
	linkKind->SetSelection(1);
	addWidget(root, linkKind);
	button(parent, root, "新增 Link", [this] {
		auto link = makeLink();
		if (!link)
			return noteRejected("Link：from/to 格下标与层号须合法");
		protocol->submitAddLink(*link);
	});
	linkList = std::make_unique<wxListBox>(parent, kExtraLinkList).release();
	addWidget(root, linkList);
	button(parent, root, "删除选中 Link", [this] {
		const int sel = linkList->GetSelection();
		if (sel < 0 || static_cast<size_t>(sel) >= cachedLinks.size())
			return noteRejected("删除 Link：先在列表里选一条");
		protocol->submitRemoveLink(cachedLinks[static_cast<size_t>(sel)]);
	});
}

void CellPanelExtra::Impl::buildCameraSection(wxWindow* parent, wxSizer* root) {
	label(parent, root, "摄像机覆盖（场景默认/fps/trackball + 固定高度跟随 rig）");
	camMode = std::make_unique<wxChoice>(parent, kExtraCamMode).release();
	for (const char* m : {"场景默认", "fps", "trackball"})
		camMode->Append(wxString::FromUTF8(m));
	camMode->SetSelection(0);
	addWidget(root, camMode);
	camFollow = std::make_unique<wxCheckBox>(parent, kExtraCamFollow,
		wxString::FromUTF8("启用跟随 rig")).release();
	addWidget(root, camFollow);
	camHeight = text(parent, root, kExtraCamHeight, "height (m)");
	camDistance = text(parent, root, kExtraCamDistance, "distance (m)");
	camYaw = text(parent, root, kExtraCamYaw, "yaw (rad)");
	camPitch = text(parent, root, kExtraCamPitch, "pitch (rad)");
	camRotate = std::make_unique<wxCheckBox>(parent, kExtraCamRotate,
		wxString::FromUTF8("允许旋转")).release();
	addWidget(root, camRotate);
	button(parent, root, "应用摄像机覆盖", [this] {
		CellMapCameraOverride cam;
		if (camMode->GetSelection() == 1)
			cam.mode = std::string{"fps"};
		if (camMode->GetSelection() == 2)
			cam.mode = std::string{"trackball"};
		CellMapFollowCamera follow;
		if (camFollow->IsChecked())
			follow.enabled = true;
		if (auto v = textDouble(camHeight)) follow.height = *v;
		if (auto v = textDouble(camDistance)) follow.distance = *v;
		if (auto v = textDouble(camYaw)) follow.yaw = *v;
		if (auto v = textDouble(camPitch)) follow.pitch = *v;
		if (camRotate->IsChecked())
			follow.rotate = true;
		if (follow.hasAny())
			cam.follow = follow;
		if (!cam.hasAny())
			return noteRejected("摄像机覆盖为空：至少选模式或填跟随参数");
		protocol->submitCamera(std::move(cam));
	});
	button(parent, root, "清除摄像机覆盖", [this] {
		protocol->submitCamera(std::nullopt);
	});
}

/** 脚本下拉：内容变了才重填；选择按脚本路径恢复（不每 150ms 清空）。 */
void CellPanelExtra::Impl::syncScripts(const std::vector<std::string>& scripts) {
	rebuildItems(scriptChoice, scripts, cachedScripts,
		[](const std::string& a, const std::string& b) { return a == b; },
		[](const std::string& s) { return s; },
		[](const std::string& s) { return s; });
	// 下拉是动作入口：列表非空时必须有一项选中（原选中项消失时回第一项）。
	if (scriptChoice->GetSelection() < 0 && scriptChoice->GetCount() > 0)
		scriptChoice->SetSelection(0);
}

/** Portal 列表：内容变了才重填；选择按稳定 portal id 恢复。 */
void CellPanelExtra::Impl::syncPortals(const std::vector<Portal>& portals) {
	rebuildItems(portalList, portals, cachedPortals,
		[](const Portal& a, const Portal& b) { return a == b; },
		[](const Portal& p) { return p.id; },
		[](const Portal& p) {
			return fmt::format("id={} cell=({},{}) level={} r={:.2f} → {}", p.id, p.cellX,
				p.cellZ, static_cast<int>(p.level), p.radiusM, p.targetScene);
		});
}

/** Link 列表：内容变了才重填；选择按全字段相等恢复。 */
void CellPanelExtra::Impl::syncLinks(const std::vector<CellLink>& links) {
	rebuildItems(linkList, links, cachedLinks,
		[](const CellLink& a, const CellLink& b) { return a == b; },
		[](const CellLink& l) { return l; },
		[](const CellLink& l) {
			return fmt::format("{}:{} → {}:{} kind={}", l.fromCell,
				static_cast<int>(l.fromLevel), l.toCell, static_cast<int>(l.toLevel),
				static_cast<int>(l.kind));
		});
}

/** 场景实体列表：实体内容或已转换集合变了才重填；选择按 asset+slot 恢复。 */
void CellPanelExtra::Impl::syncSceneEntities(const EditorObservation& observation) {
	const bool convertedChanged = observation.convertedAssets != cachedConvertedAssets;
	rebuildItems(sceneList, observation.sceneEntities, cachedSceneEntities,
		[](const EditorSceneEntityEntry& a, const EditorSceneEntityEntry& b) {
			return sameSceneEntry(a, b);
		},
		[](const EditorSceneEntityEntry& e) { return std::pair{e.asset, e.slot}; },
		[&observation](const EditorSceneEntityEntry& e) {
			const bool converted = std::ranges::find(observation.convertedAssets, e.asset)
				!= observation.convertedAssets.end();
			return fmt::format("{} asset={} pos=({:.2f},{:.2f},{:.2f}) yaw={:.0f}°{}",
				e.label, e.asset, e.position[0], e.position[1], e.position[2], e.yawDeg,
				converted ? " [已转换]" : "");
		},
		convertedChanged);
	cachedConvertedAssets = observation.convertedAssets;
}

void CellPanelExtra::Impl::syncLists(const EditorObservation& observation) {
	syncScripts(observation.availableScripts);
	syncPortals(observation.portals);
	syncLinks(observation.links);
	syncSceneEntities(observation);
}

#else
/** 无 wx 构建的空 pimpl。 */
struct CellPanelExtra::Impl {};
#endif  // RGL_WX_EDITOR

CellPanelExtra::CellPanelExtra() : impl(std::make_unique<Impl>()) {}
CellPanelExtra::~CellPanelExtra() = default;

void CellPanelExtra::build(wxWindow* parent, wxSizer* root, EditorProtocol& protocol) {
#ifdef RGL_WX_EDITOR
	impl->protocol = &protocol;
	wxBoxSizer* scene = section(parent, root, "场景与脚本", false);
	impl->buildSceneSection(parent, scene);
	impl->buildScriptSection(parent, scene);
	wxBoxSizer* portalLink = section(parent, root, "Portal / Link", false);
	impl->buildPortalLinkSection(parent, portalLink);
	wxBoxSizer* camera = section(parent, root, "相机 / 跟随", false);
	impl->buildCameraSection(parent, camera);
#else
	(void)parent; (void)root; (void)protocol;
#endif
}

void CellPanelExtra::refresh(const EditorObservation& observation, bool editing) {
#ifdef RGL_WX_EDITOR
	impl->syncLists(observation);
	impl->scriptChoice->Enable(editing);
	impl->camMode->Enable(editing);
	impl->camFollow->Enable(editing);
	impl->camRotate->Enable(editing);
	impl->portalList->Enable(editing);
	impl->linkList->Enable(editing);
	impl->sceneList->Enable(editing);
#else
	(void)observation; (void)editing;
#endif
}

}  // namespace RGL
