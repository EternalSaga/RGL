module;
#ifdef KDX_WX_EDITOR
#include <wx/wx.h>
#include <wx/button.h>
#include <wx/choice.h>
#include <wx/collpane.h>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#endif
#include <fmt/format.h>
/**
 * editor_cell_style_panel —— CellMap 编辑器的「基础风格」wx 页（P4，kdxeditor）。
 *
 * 只经 `EditorProtocol` 提交 `submitStyle(optional<CellMapStyle>)`（与普通编辑同一条有序
 * FIFO，撤销/重做同栈），并把 `EditorObservation::style` 回显成控件；不 import registry /
 * Vulkan / 渲染图，也不写 `EditorIntents` / `ParamBridge`。空文本框 = 该字段不覆盖（沿用
 * scene.lua / 资产 sidecar 默认）；「清除覆盖」提交 nullopt 回到不覆盖态。
 * 接口面只有不透明 wxWindow* 前向声明；无 wx 构建的 build/refresh 为空实现（只报一次日志）。
 */
export module editor_cell_style_panel;

import kdxstd;
import editor_protocol;  // EditorProtocol / EditorCommandKind / EditorObservation / CellMapStyle
import mesh_cell_map;    // CellMapStyle（protocol 搬运的纯值类型）
import control_dispatch; // ControlMode（试玩下禁用编辑控件）
import kdxlogger;

#ifndef KDX_WX_EDITOR
class wxWindow;
class wxFrame;
#endif

namespace Knodax {

/** CellMap 基础风格编辑页（生命周期 = wx 外壳 frame；build 一次、refresh 多次）。 */
export class CellStylePanel {
public:
	/** 空壳构造：控件在 build() 里随父窗口创建。 */
	CellStylePanel() = default;
	/** 析构：控件由 wx 父窗口持有，这里只释放 pimpl。 */
	~CellStylePanel();
	/** 不可拷贝（独占 pimpl）。 */
	CellStylePanel(const CellStylePanel&) = delete;
	/** 不可赋值（同拷贝）。 */
	CellStylePanel& operator=(const CellStylePanel&) = delete;

	/**
	 * 建独立的“基础风格”弹窗（不自动显示；默认隐藏，由 toggle 开关）。
	 * @param owner 主 wxFrame（父窗口）
	 * @param protocol 编辑器协议
	 */
	void buildPopup(wxFrame* owner, EditorProtocol& protocol);
	/** 显示/隐藏弹窗（首次显示前刷新一次；关窗事件改为隐藏，不销毁）。 */
	void toggle(EditorProtocol& protocol);
	/** 销毁弹窗（会话收尾；幂等）。 */
	void shutdown();
	/** 观测 style 变化时回显控件（弹窗隐藏时跳过；不覆盖正在输入的同一版值）。 */
	void refresh(EditorProtocol& protocol);

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

#ifdef KDX_WX_EDITOR
namespace {

/** wx 控件工厂：make_unique + release，满足禁裸 new 且所有权交父窗口/SetSizer。 */
template <typename T, typename... Args>
T* makeWx(Args&&... args) {
	return std::make_unique<T>(std::forward<Args>(args)...).release();
}

/**
 * 建一个可折叠分区：标题栏常驻、内容默认展开或折叠，低频参数组不常驻挤压视口。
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

enum : int {
	kStyleEnvHdr = wxID_HIGHEST + 1200, kStyleEnvHdrSize, kStyleEnvIntensity,
	kStyleDirX, kStyleDirY, kStyleDirZ, kStyleColorX, kStyleColorY, kStyleColorZ,
	kStyleLightIntensity, kStyleAmbX, kStyleAmbY, kStyleAmbZ,
	kStyleExposure, kStyleAoStrength, kStyleHiddenGroups,
	kStyleCutawayEnabled, kStyleCutawayAuto, kStyleApply, kStyleClear,
};

/** 读 wxTextCtrl 的 UTF-8 文本副本（空指针 = 空串）。 */
std::string textOf(const wxTextCtrl* ctrl) {
	return ctrl == nullptr ? std::string{} : std::string{ctrl->GetValue().ToUTF8()};
}

/** 去掉首尾 ASCII 空白（面板输入框口径）。 */
std::string trim(std::string_view text) {
	const size_t begin = text.find_first_not_of(" \t\r\n");
	if (begin == std::string_view::npos)
		return {};
	const size_t end = text.find_last_not_of(" \t\r\n");
	return std::string{text.substr(begin, end - begin + 1)};
}

/** 完整字符串 → 有限 double（拒绝空串/尾随垃圾/NaN/Inf）。 */
bool parseDoubleText(const std::string& text, double& out) {
	if (text.empty())
		return false;
	char* end = nullptr;
	const double value = std::strtod(text.c_str(), &end);
	if (end == text.c_str() || *end != '\0' || !std::isfinite(value))
		return false;
	out = value;
	return true;
}

/** 读可选数字输入框：空串 = 不覆盖；非空必须是完整有限数字。 */
bool readOptDouble(const wxTextCtrl* ctrl, const char* label, std::optional<double>& out,
	std::string& error) {
	const std::string text = trim(textOf(ctrl));
	if (text.empty())
		return true;
	double value = 0.0;
	if (!parseDoubleText(text, value)) {
		error = fmt::format("{} 不是有限数字（'{}'）", label, text);
		return false;
	}
	out = value;
	return true;
}

/** 三枚文本控件 → 可选 vec3：全空 = 不覆盖；部分空/非数 = error。 */
bool readVec3(const wxTextCtrl* xCtrl, const wxTextCtrl* yCtrl, const wxTextCtrl* zCtrl,
	const char* label, std::optional<std::array<double, 3>>& out, std::string& error) {
	const std::string sx = trim(textOf(xCtrl));
	const std::string sy = trim(textOf(yCtrl));
	const std::string sz = trim(textOf(zCtrl));
	if (sx.empty() && sy.empty() && sz.empty())
		return true;
	double xyz[3] = {0.0, 0.0, 0.0};
	const std::string* parts[3] = {&sx, &sy, &sz};
	for (int i = 0; i < 3; ++i) {
		if (parts[i]->empty() || !parseDoubleText(*parts[i], xyz[i])) {
			error = fmt::format("{} 必须是完整的三分量有限数", label);
			return false;
		}
	}
	out = std::array<double, 3>{xyz[0], xyz[1], xyz[2]};
	return true;
}

}  // namespace

/** pimpl 的 wx 侧实现：控件指针 + 解析/回显 + 协议提交。 */
struct CellStylePanel::Impl {
	wxTextCtrl* envHdr = nullptr;
	wxTextCtrl* envHdrSize = nullptr;
	wxTextCtrl* envIntensity = nullptr;
	wxTextCtrl* dirX = nullptr; wxTextCtrl* dirY = nullptr; wxTextCtrl* dirZ = nullptr;
	wxTextCtrl* colorX = nullptr; wxTextCtrl* colorY = nullptr; wxTextCtrl* colorZ = nullptr;
	wxTextCtrl* lightIntensity = nullptr;
	wxTextCtrl* ambX = nullptr; wxTextCtrl* ambY = nullptr; wxTextCtrl* ambZ = nullptr;
	wxTextCtrl* exposure = nullptr;
	wxTextCtrl* aoStrength = nullptr;
	wxTextCtrl* hiddenGroups = nullptr;
	wxChoice* cutawayEnabled = nullptr;
	wxChoice* cutawayAuto = nullptr;
	wxButton* apply = nullptr;
	wxButton* clear = nullptr;
	wxStaticText* status = nullptr;
	wxFrame* popup = nullptr;  ///< 独立弹窗（隐藏 → toggle 显示；随会话销毁）
	bool closing = false;      ///< shutdown 中：允许真正关闭弹窗
	std::vector<wxWindow*> editable;
	std::optional<CellMapStyle> syncedStyle;
	std::string localStatus;
	std::string lastStatus;  ///< 上次写进状态控件的文本（只在变化时重排）

	static wxTextCtrl* addText(wxWindow* parent, wxBoxSizer* root, int id, const char* label,
		std::vector<wxWindow*>& editable) {
		auto* row = std::make_unique<wxBoxSizer>(wxHORIZONTAL).release();
		row->Add(makeWx<wxStaticText>(parent, wxID_ANY, wxString::FromUTF8(label)), 0, wxALIGN_CENTER_VERTICAL);
		auto* ctrl = makeWx<wxTextCtrl>(parent, id);
		row->Add(ctrl, 1, wxEXPAND | wxLEFT, 6);
		root->Add(row, 0, wxEXPAND | wxBOTTOM, 3);
		editable.push_back(ctrl);
		return ctrl;
	}

	static wxTextCtrl* addVec3(wxWindow* parent, wxBoxSizer* root, const char* label,
		int idX, int idY, int idZ, std::vector<wxWindow*>& editable, wxTextCtrl*& outY,
		wxTextCtrl*& outZ) {
		auto* row = std::make_unique<wxBoxSizer>(wxHORIZONTAL).release();
		row->Add(makeWx<wxStaticText>(parent, wxID_ANY, wxString::FromUTF8(label)), 0, wxALIGN_CENTER_VERTICAL);
		auto* x = makeWx<wxTextCtrl>(parent, idX);
		outY = makeWx<wxTextCtrl>(parent, idY);
		outZ = makeWx<wxTextCtrl>(parent, idZ);
		for (wxTextCtrl* c : {x, outY, outZ}) {
			row->Add(c, 1, wxEXPAND | wxLEFT, 4);
			editable.push_back(c);
		}
		root->Add(row, 0, wxEXPAND | wxBOTTOM, 3);
		return x;
	}

	static wxChoice* addChoice(wxWindow* parent, wxBoxSizer* root, const char* label, int id,
		std::vector<wxWindow*>& editable) {
		auto* row = std::make_unique<wxBoxSizer>(wxHORIZONTAL).release();
		row->Add(makeWx<wxStaticText>(parent, wxID_ANY, wxString::FromUTF8(label)), 0, wxALIGN_CENTER_VERTICAL);
		auto* choice = makeWx<wxChoice>(parent, id);
		for (const char* name : {"不覆盖", "开", "关"})
			choice->Append(wxString::FromUTF8(name));
		choice->SetSelection(0);
		row->Add(choice, 1, wxEXPAND | wxLEFT, 6);
		root->Add(row, 0, wxEXPAND | wxBOTTOM, 3);
		editable.push_back(choice);
		return choice;
	}

	static std::string optDoubleText(const std::optional<double>& v) {
		return v ? fmt::format("{}", *v) : std::string{};
	}
	static std::string optSizeText(const std::optional<uint32_t>& v) {
		return v ? std::to_string(*v) : std::string{};
	}
	static void setText(wxTextCtrl* ctrl, const std::string& text) {
		if (ctrl != nullptr && textOf(ctrl) != text)
			ctrl->ChangeValue(wxString::FromUTF8(text));
	}
	static void setVec(wxTextCtrl* x, wxTextCtrl* y, wxTextCtrl* z,
		const std::optional<std::array<double, 3>>& v) {
		setText(x, v ? fmt::format("{}", (*v)[0]) : std::string{});
		setText(y, v ? fmt::format("{}", (*v)[1]) : std::string{});
		setText(z, v ? fmt::format("{}", (*v)[2]) : std::string{});
	}
	static void setChoice(wxChoice* choice, const std::optional<bool>& v) {
		if (choice != nullptr)
			choice->SetSelection(!v ? 0 : (*v ? 1 : 2));
	}

	void loadFromStyle(const std::optional<CellMapStyle>& style) {
		const CellMapStyle s = style.value_or(CellMapStyle{});
		setText(envHdr, s.environmentHdr.value_or(std::string{}));
		setText(envHdrSize, optSizeText(s.environmentHdrSize));
		setText(envIntensity, optDoubleText(s.environmentIntensity));
		setVec(dirX, dirY, dirZ, s.lightDirection);
		setVec(colorX, colorY, colorZ, s.lightColor);
		setText(lightIntensity, optDoubleText(s.lightIntensity));
		setVec(ambX, ambY, ambZ, s.lightAmbient);
		setText(exposure, optDoubleText(s.exposure));
		setText(aoStrength, optDoubleText(s.aoStrength));
		setChoice(cutawayEnabled, s.cutawayEnabled);
		setChoice(cutawayAuto, s.cutawayAuto);
		std::string groups;
		if (s.cutawayHiddenGroups) {
			for (size_t i = 0; i < s.cutawayHiddenGroups->size(); ++i) {
				if (i > 0)
					groups += ", ";
				groups += (*s.cutawayHiddenGroups)[i];
			}
		}
		setText(hiddenGroups, groups);
		syncedStyle = style;
	}

	/// 读 environment 控件。
	bool readEnvironmentUi(CellMapStyle& style, std::string& error) const {
		if (auto e = readOptDouble(envIntensity, "environment.intensity",
				style.environmentIntensity, error); !e)
			return false;
		const std::string hdr = trim(textOf(envHdr));
		if (!hdr.empty())
			style.environmentHdr = hdr;
		const std::string sizeText = trim(textOf(envHdrSize));
		if (sizeText.empty())
			return true;
		char* end = nullptr;
		const unsigned long value = std::strtoul(sizeText.c_str(), &end, 10);
		if (end == sizeText.c_str() || *end != '\0' || value > 0xFFFFFFFFul) {
			error = fmt::format("environment.hdr_size 不是合法非负整数（'{}'）", sizeText);
			return false;
		}
		style.environmentHdrSize = static_cast<uint32_t>(value);
		return true;
	}

	/// 读 light 控件。
	bool readLightUi(CellMapStyle& style, std::string& error) const {
		if (!readVec3(dirX, dirY, dirZ, "light.direction", style.lightDirection, error)
			|| !readVec3(colorX, colorY, colorZ, "light.color", style.lightColor, error)
			|| !readVec3(ambX, ambY, ambZ, "light.ambient", style.lightAmbient, error))
			return false;
		return readOptDouble(lightIntensity, "light.intensity", style.lightIntensity, error);
	}

	/// 读 exposure / ao.strength 控件。
	bool readScalarUi(CellMapStyle& style, std::string& error) const {
		if (!readOptDouble(exposure, "exposure", style.exposure, error))
			return false;
		return readOptDouble(aoStrength, "ao.strength", style.aoStrength, error);
	}

	/// hidden_groups 文本 → 升序唯一字符串列表。
	bool readHiddenGroupsUi(std::optional<std::vector<std::string>>& out,
		std::string& error) const {
		const std::string raw = trim(textOf(hiddenGroups));
		if (raw.empty())
			return true;
		std::vector<std::string> groups;
		size_t start = 0;
		while (start <= raw.size()) {
			const size_t comma = raw.find(',', start);
			const std::string part = trim(std::string_view{raw}.substr(
				start, comma == std::string::npos ? std::string::npos : comma - start));
			if (!part.empty())
				groups.push_back(part);
			if (comma == std::string::npos)
				break;
			start = comma + 1;
		}
		std::ranges::sort(groups);
		for (size_t i = 1; i < groups.size(); ++i)
			if (groups[i - 1] == groups[i]) {
				error = fmt::format("cutaway.hidden_groups 重复 '{}'", groups[i]);
				return false;
			}
		out = std::move(groups);
		return true;
	}

	/// 读 cutaway 控件（三态 choice：不覆盖/开/关）。
	bool readCutawayUi(CellMapStyle& style, std::string& error) const {
		const int cut = cutawayEnabled == nullptr ? 0 : cutawayEnabled->GetSelection();
		if (cut == 1 || cut == 2)
			style.cutawayEnabled = cut == 1;
		const int aut = cutawayAuto == nullptr ? 0 : cutawayAuto->GetSelection();
		if (aut == 1 || aut == 2)
			style.cutawayAuto = aut == 1;
		return readHiddenGroupsUi(style.cutawayHiddenGroups, error);
	}

	/// 读控件 → CellMapStyle；空文本字段 = 不覆盖；失败返回 nullopt + error。
	std::optional<CellMapStyle> readStyleFromUi(std::string& error) const {
		CellMapStyle style;
		if (!readEnvironmentUi(style, error) || !readLightUi(style, error)
			|| !readScalarUi(style, error) || !readCutawayUi(style, error))
			return std::nullopt;
		return style;
	}

	void buildUi(wxWindow* parent, EditorProtocol& protocol) {
		auto* outer = makeWx<wxBoxSizer>(wxVERTICAL);
		auto* scroll = makeWx<wxScrolledWindow>(parent, wxID_ANY, wxDefaultPosition,
			wxDefaultSize, wxVSCROLL);
		scroll->SetScrollRate(0, 8);
		auto* root = makeWx<wxBoxSizer>(wxVERTICAL);
		scroll->SetSizer(root);
		outer->Add(scroll, 1, wxEXPAND);
		parent->SetSizer(outer);
		parent->SetMinSize(wxSize(320, 420));

		auto* title = makeWx<wxStaticText>(scroll, wxID_ANY, wxString::FromUTF8("基础风格"));
		wxFont font = title->GetFont();
		font.SetPointSize(font.GetPointSize() + 2);
		font.SetWeight(wxFONTWEIGHT_BOLD);
		title->SetFont(font);
		root->Add(title, 0, wxLEFT | wxRIGHT | wxTOP, 6);
		root->Add(makeWx<wxStaticText>(scroll, wxID_ANY, wxString::FromUTF8(
			"空输入框 = 不覆盖（沿用场景档/资产默认）")), 0, wxLEFT | wxRIGHT | wxTOP, 4);

		wxBoxSizer* environment = section(scroll, root, "环境", true);
		envHdr = addText(scroll, environment, kStyleEnvHdr, "environment.hdr", editable);
		envHdrSize = addText(scroll, environment, kStyleEnvHdrSize,
			"environment.hdr_size", editable);
		envIntensity = addText(scroll, environment, kStyleEnvIntensity,
			"environment.intensity", editable);

		wxBoxSizer* light = section(scroll, root, "光照", true);
		dirX = addVec3(scroll, light, "light.direction x/y/z", kStyleDirX, kStyleDirY,
			kStyleDirZ, editable, dirY, dirZ);
		colorX = addVec3(scroll, light, "light.color x/y/z", kStyleColorX, kStyleColorY,
			kStyleColorZ, editable, colorY, colorZ);
		lightIntensity = addText(scroll, light, kStyleLightIntensity, "light.intensity", editable);
		ambX = addVec3(scroll, light, "light.ambient x/y/z", kStyleAmbX, kStyleAmbY,
			kStyleAmbZ, editable, ambY, ambZ);

		wxBoxSizer* scalars = section(scroll, root, "曝光 / AO", false);
		exposure = addText(scroll, scalars, kStyleExposure, "exposure", editable);
		aoStrength = addText(scroll, scalars, kStyleAoStrength, "ao.strength", editable);

		wxBoxSizer* cutaway = section(scroll, root, "剖视", false);
		cutawayEnabled = addChoice(scroll, cutaway, "cutaway.enabled",
			kStyleCutawayEnabled, editable);
		cutawayAuto = addChoice(scroll, cutaway, "cutaway.auto", kStyleCutawayAuto, editable);
		hiddenGroups = addText(scroll, cutaway, kStyleHiddenGroups,
			"cutaway.hidden_groups（逗号分隔）", editable);

		auto* buttons = makeWx<wxBoxSizer>(wxHORIZONTAL);
		apply = makeWx<wxButton>(scroll, kStyleApply, wxString::FromUTF8("应用风格"));
		clear = makeWx<wxButton>(scroll, kStyleClear, wxString::FromUTF8("清除覆盖"));
		buttons->Add(apply, 1, wxEXPAND | wxRIGHT, 6);
		buttons->Add(clear, 1, wxEXPAND);
		root->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 6);
		status = makeWx<wxStaticText>(scroll, wxID_ANY, wxString::FromUTF8("风格：未覆盖"));
		root->Add(status, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 6);
		scroll->FitInside();

		apply->Bind(wxEVT_BUTTON, [this, &protocol](wxCommandEvent&) {
			std::string error;
			const auto style = readStyleFromUi(error);
			if (!style) {
				localStatus = error;
				protocol.noteRejection(EditorRejection{.code = "style.invalid",
					.detail = std::move(error), .sequence = 0});
				return;
			}
			if (!style->hasAny()) {
				localStatus = "请至少填写一个字段（清空覆盖请用「清除覆盖」）";
				protocol.noteRejection(EditorRejection{.code = "style.empty",
					.detail = localStatus, .sequence = 0});
				return;
			}
			const SubmitResult result = protocol.submitStyle(style);
			localStatus = result.accepted ? std::string{} : result.reason;
			if (!result.accepted)
				protocol.noteRejection(EditorRejection{.code = "command.queue_full",
					.detail = result.reason, .sequence = 0});
		}, kStyleApply);
		clear->Bind(wxEVT_BUTTON, [this, &protocol](wxCommandEvent&) {
			const SubmitResult result = protocol.submitStyle(std::nullopt);
			localStatus = result.accepted ? std::string{} : result.reason;
			if (!result.accepted)
				protocol.noteRejection(EditorRejection{.code = "command.queue_full",
					.detail = result.reason, .sequence = 0});
		}, kStyleClear);
	}
};

CellStylePanel::~CellStylePanel() { shutdown(); }

void CellStylePanel::buildPopup(wxFrame* owner, EditorProtocol& protocol) {
	if (impl != nullptr || owner == nullptr)
		return;
	impl = std::make_unique<Impl>();
	impl->popup = makeWx<wxFrame>(owner, wxID_ANY, wxString::FromUTF8("基础风格"),
		wxDefaultPosition, wxSize(380, 700),
		wxDEFAULT_FRAME_STYLE | wxFRAME_FLOAT_ON_PARENT);
	Impl* state = impl.get();
	impl->popup->Bind(wxEVT_CLOSE_WINDOW, [state](wxCloseEvent& event) {
		if (state->closing) {
			event.Skip();
			return;
		}
		event.Veto();
		if (state->popup != nullptr)
			state->popup->Hide();
	});
	impl->buildUi(impl->popup, protocol);
	impl->loadFromStyle(protocol.observation().style);
	impl->popup->Layout();
	if (auto* logger = KDXLogger::getInstance())
		logger->info("wx editor: 基础风格弹窗已接上（窗口菜单开关；经协议 SetStyle FIFO）");
}

void CellStylePanel::toggle(EditorProtocol& protocol) {
	if (impl == nullptr || impl->popup == nullptr)
		return;
	if (impl->popup->IsShown()) {
		impl->popup->Hide();
		return;
	}
	refresh(protocol);
	impl->popup->Show();
	impl->popup->Raise();
}

void CellStylePanel::shutdown() {
	if (impl == nullptr)
		return;
	impl->closing = true;
	if (impl->popup != nullptr) {
		impl->popup->Destroy();
		impl->popup = nullptr;
	}
	impl.reset();
}

void CellStylePanel::refresh(EditorProtocol& protocol) {
	if (impl == nullptr || impl->status == nullptr || impl->popup == nullptr
		|| !impl->popup->IsShown())
		return;
	const EditorObservation observation = protocol.observation();
	if (!(observation.style == impl->syncedStyle))
		impl->loadFromStyle(observation.style);
	const bool editing = observation.mode == ControlMode::Editor;
	for (wxWindow* control : impl->editable)
		control->Enable(editing);
	impl->apply->Enable(editing);
	impl->clear->Enable(editing);
	std::string text = observation.style ? "当前 doc 有基础风格覆盖" : "当前 doc 未覆盖基础风格";
	if (!observation.statusLine.empty())
		text += "\n" + observation.statusLine;
	if (!impl->localStatus.empty())
		text += "\n" + impl->localStatus;
	if (observation.lastRejection)
		text += fmt::format("\n最近拒绝：{}", observation.lastRejection->detail);
	if (text != impl->lastStatus) {
		impl->lastStatus = text;
		impl->status->SetLabel(wxString::FromUTF8(text));
		const int width = impl->status->GetParent() == nullptr ? 240
			: std::max(120, impl->status->GetParent()->GetClientSize().x - 16);
		impl->status->Wrap(width);
		if (auto* parent = impl->status->GetParent())
			parent->Layout();
	}
}

#else  // !KDX_WX_EDITOR

/** pimpl 的 wx 侧实现：控件指针 + 解析/回显 + 协议提交。 */
struct CellStylePanel::Impl {};
CellStylePanel::~CellStylePanel() = default;
void CellStylePanel::buildPopup(wxFrame*, EditorProtocol&) {
	if (auto* logger = KDXLogger::getInstance())
		logger->error("基础风格弹窗需要 wxWidgets + GTK3（本次构建未找到）");
}
void CellStylePanel::toggle(EditorProtocol&) {}
void CellStylePanel::shutdown() {}
void CellStylePanel::refresh(EditorProtocol&) {}

#endif

}  // namespace Knodax
