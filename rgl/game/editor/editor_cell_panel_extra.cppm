module;
#ifdef RGL_WX_EDITOR
#include <wx/wx.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/file.h>
#include <wx/listbox.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/utils.h>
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
	std::vector<Portal> cachedPortals;
	std::vector<CellLink> cachedLinks;
	std::vector<EditorSceneEntityEntry> cachedSceneEntities;
	uint32_t pendingConvertAsset = 0;
	std::string localStatus;
	EditorProtocol* protocol = nullptr;

	void addWidget(wxWindow* parent, wxSizer* root, wxWindow* control) {
		root->Add(control, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8);
		(void)parent;
	}
	wxButton* button(wxWindow* parent, wxSizer* root, const char* label,
		std::function<void()> fn) {
		auto* b = std::make_unique<wxButton>(parent, wxID_ANY,
			wxString::FromUTF8(label)).release();
		b->Bind(wxEVT_BUTTON, [fn](wxCommandEvent&) { fn(); });
		addWidget(parent, root, b);
		return b;
	}
	void label(wxWindow* parent, wxSizer* root, const char* text) {
		addWidget(parent, root, std::make_unique<wxStaticText>(parent, wxID_ANY,
			wxString::FromUTF8(text)).release());
	}
	wxTextCtrl* text(wxWindow* parent, wxSizer* root, int id, const char* hint) {
		auto* t = std::make_unique<wxTextCtrl>(parent, id,
			wxString::FromUTF8(hint)).release();
		addWidget(parent, root, t);
		return t;
	}
	void noteRejected(std::string message) {
		localStatus = std::move(message);
		if (protocol != nullptr)
			protocol->noteRejection(EditorRejection{.code = "panel.input_invalid",
				.detail = localStatus, .sequence = 0});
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
	addWidget(parent, root, sceneList);
	button(parent, root, "转为 Placement", [this] {
		const int sel = sceneList->GetSelection();
		if (sel < 0 || static_cast<size_t>(sel) >= cachedSceneEntities.size())
			return noteRejected("转换场景实体：先在列表里选一条");
		const uint32_t asset = cachedSceneEntities[static_cast<size_t>(sel)].asset;
		const bool confirmed = pendingConvertAsset == asset;
		protocol->submitConvertSceneAsset(asset, confirmed);
		pendingConvertAsset = confirmed ? 0 : asset;
	});
}

void CellPanelExtra::Impl::buildScriptSection(wxWindow* parent, wxSizer* root) {
	label(parent, root, "每实体脚本（绑定到选中摆放；外部编辑器默认 Zed）");
	scriptChoice = std::make_unique<wxChoice>(parent, kExtraScriptChoice).release();
	addWidget(parent, root, scriptChoice);
	button(parent, root, "绑定选中摆放", [this] {
		const auto obs = protocol->observation();
		if (obs.selectedPlacement < 0)
			return noteRejected("绑定脚本：先选中一个摆放");
		const int sel = scriptChoice->GetSelection();
		if (sel < 0 || static_cast<size_t>(sel) >= obs.availableScripts.size())
			return noteRejected("绑定脚本：先在下拉里选一份脚本");
		protocol->submitPlacementScript(static_cast<uint32_t>(obs.selectedPlacement),
			obs.availableScripts[static_cast<size_t>(sel)]);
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
		localStatus = "已创建 " + path + "（刷新/重新加载场景后下拉可见）";
		openInZed(path);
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
	addWidget(parent, root, portalList);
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
	addWidget(parent, root, linkKind);
	button(parent, root, "新增 Link", [this] {
		auto link = makeLink();
		if (!link)
			return noteRejected("Link：from/to 格下标与层号须合法");
		protocol->submitAddLink(*link);
	});
	linkList = std::make_unique<wxListBox>(parent, kExtraLinkList).release();
	addWidget(parent, root, linkList);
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
	addWidget(parent, root, camMode);
	camFollow = std::make_unique<wxCheckBox>(parent, kExtraCamFollow,
		wxString::FromUTF8("启用跟随 rig")).release();
	addWidget(parent, root, camFollow);
	camHeight = text(parent, root, kExtraCamHeight, "height (m)");
	camDistance = text(parent, root, kExtraCamDistance, "distance (m)");
	camYaw = text(parent, root, kExtraCamYaw, "yaw (rad)");
	camPitch = text(parent, root, kExtraCamPitch, "pitch (rad)");
	camRotate = std::make_unique<wxCheckBox>(parent, kExtraCamRotate,
		wxString::FromUTF8("允许旋转")).release();
	addWidget(parent, root, camRotate);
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

void CellPanelExtra::Impl::syncLists(const EditorObservation& observation) {
	scriptChoice->Clear();
	for (const std::string& script : observation.availableScripts)
		scriptChoice->Append(wxString::FromUTF8(script));
	if (!observation.availableScripts.empty())
		scriptChoice->SetSelection(0);
	cachedPortals = observation.portals;
	portalList->Clear();
	for (const Portal& p : observation.portals)
		portalList->Append(wxString::FromUTF8(fmt::format(
			"id={} cell=({},{}) level={} r={:.2f} → {}", p.id, p.cellX, p.cellZ,
			static_cast<int>(p.level), p.radiusM, p.targetScene)));
	cachedLinks = observation.links;
	linkList->Clear();
	for (const CellLink& l : observation.links)
		linkList->Append(wxString::FromUTF8(fmt::format(
			"{}:{} → {}:{} kind={}", l.fromCell, static_cast<int>(l.fromLevel), l.toCell,
			static_cast<int>(l.toLevel), static_cast<int>(l.kind))));
	cachedSceneEntities = observation.sceneEntities;
	sceneList->Clear();
	for (const EditorSceneEntityEntry& e : observation.sceneEntities) {
		const bool converted = std::ranges::find(observation.convertedAssets, e.asset)
			!= observation.convertedAssets.end();
		sceneList->Append(wxString::FromUTF8(fmt::format(
			"{} asset={} pos=({:.2f},{:.2f},{:.2f}) yaw={:.0f}°{}", e.label, e.asset,
			e.position[0], e.position[1], e.position[2], e.yawDeg,
			converted ? " [已转换]" : "")));
	}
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
	impl->buildSceneSection(parent, root);
	impl->buildScriptSection(parent, root);
	impl->buildPortalLinkSection(parent, root);
	impl->buildCameraSection(parent, root);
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
