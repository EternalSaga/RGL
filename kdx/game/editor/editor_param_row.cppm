module;
#ifdef KDX_WX_EDITOR
#include <wx/wx.h>
#include <wx/clrpicker.h>
#include <wx/sizer.h>
#include <wx/slider.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#endif
#include <fmt/format.h>
/**
 * editor_param_row —— 渲染参数**单行条目**的 wx 控件（kdxeditor：`game/editor` 编辑器 UI）。
 *
 * 从 `editor_param_page` 拆出（拆的判据 = 职责边界，兼守 500 行上限）：
 * - 本模块只负责「一条 `ParamEntryView` ↔ 一行 wx 控件」：按 kind 建控件、绑事件、
 *   把控件值以 `ParamWrite` 提交回 `ParamBridge`、按快照刷新值；
 * - `editor_param_page` 负责一页的滚动窗口、结构签名重建与行生命周期；
 * - `editor_param_panel` 负责窗口菜单、性能小窗与页面存在性/显隐。
 *
 * 控件映射（条目/页面模型见 `editor_param_page.cppm` / `param_bridge.cppm` 文件头）：
 * - SliderEntry → wxSlider（1000 格）+ 数值框；数值框提交才写，拖动即时写；
 * - SliderIntEntry → wxSpinCtrl；BoolEntry → wxCheckBox；
 * - Color3Entry → wxColourPickerCtrl（8 位 sRGB 近似）+ 三个线性 HDR 数值框
 *   （颜色是线性域，取色器不能单独承担精确输入）；
 * - Drag3Entry → 三个数值框；TextEntry → 静态文本。
 *
 * 接口只前向声明 wxWindow/wxBoxSizer，wx 控件全部藏在 pimpl / GMF；跨线程只经
 * `ParamBridge` 传纯值。
 */
export module editor_param_row;

import kdxstd;
import param_bridge;  // 条目快照 / 写请求
import kdxlogger;

#ifndef KDX_WX_EDITOR
class wxWindow;
class wxBoxSizer;
#endif

namespace Knodax {

/**
 * 一行参数条目的 wx 控件与事件处理（`ParamPageWindow` 持有；生命周期 = 页面控件树）。
 */
export class ParamEntryRow {
  public:
	/**
	 * 按条目种类建一行控件并绑定事件（控件所有权交父窗口/父 sizer）。
	 * @param parent 父窗口（页面的 wxScrolledWindow）
	 * @param root 页面的竖向 sizer（本行控件挂到这里）
	 * @param entry 条目初始快照（kind/label/范围/值/文本）
	 * @param pageName 所属页名（事件写回 `ParamWrite.page`）
	 * @param bridge 参数值通道（事件提交写）
	 */
	ParamEntryRow(wxWindow* parent, wxBoxSizer* root, const ParamEntryView& entry,
		const std::string& pageName, ParamBridge& bridge);
	/** 析构：释放 pimpl（wx 控件由父窗口释放）。 */
	~ParamEntryRow();
	/** 不可拷贝（独占 pimpl）。 */
	ParamEntryRow(const ParamEntryRow&) = delete;
	/** 不可赋值（同拷贝）。 */
	ParamEntryRow& operator=(const ParamEntryRow&) = delete;

	/**
	 * 用最新条目快照刷新本行控件值（聚焦中的输入框不覆盖；值未变不碰控件）。
	 * @param entry 条目快照（kind/label/范围应与建行时一致）
	 */
	void update(const ParamEntryView& entry);

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

#ifdef KDX_WX_EDITOR

namespace {

constexpr int kSliderSteps = 1000;
constexpr int kPageWidth = 440;

/** @return 线性值 → sRGB 8 位（仅用于取色器展示；数值框保留 HDR 线性值） */
uint8_t linearToSrgb8(float value) {
	const double x = static_cast<double>(clampParamValue(value, 0.0f, 1.0f));
	const double s = x <= 0.0031308 ? 12.92 * x : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055;
	return static_cast<uint8_t>(std::clamp(std::round(s * 255.0), 0.0, 255.0));
}

/** @return sRGB 8 位 → 线性值（取色器只提供 8 位 sRGB） */
float srgb8ToLinear(uint8_t value) {
	const double s = static_cast<double>(value) / 255.0;
	const double x = s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
	return static_cast<float>(x);
}

/** @return 数值框格式（4 位有效数字；足够 HDR 颜色与滑条精度） */
std::string formatScalar(double value) { return fmt::format("{:.4g}", value); }

/** @return 浮点值的滑条位置（0..kSliderSteps） */
int sliderPosition(float value, float minValue, float maxValue) {
	if (maxValue <= minValue)
		return 0;
	const double t = (static_cast<double>(value) - minValue)
		/ (static_cast<double>(maxValue) - minValue);
	return static_cast<int>(std::clamp(std::lround(t * kSliderSteps), 0L, static_cast<long>(kSliderSteps)));
}

/** @return 滑条位置对应的值（夹在 [min, max]） */
float sliderValue(int position, float minValue, float maxValue) {
	const double t = static_cast<double>(position) / static_cast<double>(kSliderSteps);
	return static_cast<float>(
		static_cast<double>(minValue) + t * (static_cast<double>(maxValue) - minValue));
}

}  // namespace

/** pimpl：一行条目的控件指针 + 行状态。 */
struct ParamEntryRow::Impl {
	ParamEntryKind kind = ParamEntryKind::Text;
	std::string label;
	std::string pageName;
	float minValue = 0.0f;
	float maxValue = 1.0f;
	bool updating = false;
	wxStaticText* labelText = nullptr;
	wxSlider* slider = nullptr;
	wxTextCtrl* valueText = nullptr;      ///< 标量数值框
	wxTextCtrl* components[3] = {};       ///< Color3 / Drag3 三个分量框
	wxCheckBox* check = nullptr;
	wxColourPickerCtrl* picker = nullptr;
	wxSpinCtrl* intSpin = nullptr;
	wxStaticText* text = nullptr;
	std::array<float, 3> lastValue{0.0f, 0.0f, 0.0f};
	ParamBridge* bridge = nullptr;
	bool writeRejectedWarned = false;

	/** 提交一次写；队列满时只 warn 一次（不静默吞、不刷屏）。 */
	void submitWrite(ParamWrite write) {
		if (bridge == nullptr)
			return;
		if (bridge->submitWrite(std::move(write))) {
			writeRejectedWarned = false;
			return;
		}
		if (!writeRejectedWarned) {
			writeRejectedWarned = true;
			if (auto* logger = KDXLogger::getInstance())
				logger->warn("param_panel: 参数写队列满（{} 条），本次操作未生效",
					ParamBridge::kMaxPendingWrites);
		}
	}

	/** 数值框安全解析（空/非法 = false，控件值保持不变）。 */
	static bool parseText(const wxTextCtrl* control, double& out) {
		if (control == nullptr)
			return false;
		return control->GetValue().ToDouble(&out) && std::isfinite(out);
	}

	/** 标量框/滑条值更新到控件（不触发写回）。 */
	static void setTextIfIdle(wxTextCtrl* control, const std::string& textValue) {
		if (control == nullptr || wxWindow::FindFocus() == control)
			return;
		control->ChangeValue(wxString::FromUTF8(textValue));
	}

	/** 三个分量框写入当前值（聚焦中的框不覆盖）。 */
	static void setVectorTexts(Impl& row, const std::array<float, 3>& value) {
		for (size_t i = 0; i < 3; ++i)
			setTextIfIdle(row.components[i], formatScalar(value[i]));
	}

	/** 颜色条目：线性 RGB → wxColour（sRGB 8 位近似）。 */
	static wxColour toWxColour(const std::array<float, 3>& value) {
		return wxColour(linearToSrgb8(value[0]), linearToSrgb8(value[1]),
			linearToSrgb8(value[2]));
	}

	/** 建控件并绑定交互回调。 */
	void build(wxWindow* parent, wxBoxSizer* root, const ParamEntryView& entry) {
		kind = entry.kind;
		label = entry.label;
		minValue = entry.minValue;
		maxValue = entry.maxValue;
		lastValue = entry.value;

		if (entry.kind == ParamEntryKind::Text) {
			text = std::make_unique<wxStaticText>(parent, wxID_ANY,
				wxString::FromUTF8(entry.text)).release();
			text->SetForegroundColour(wxColour(90, 90, 90));
			text->Wrap(kPageWidth - 64);
			root->Add(text, 0, wxLEFT | wxRIGHT | wxTOP, 8);
			return;
		}

		auto* rowSizer = std::make_unique<wxBoxSizer>(wxHORIZONTAL).release();
		auto* labelWidget = std::make_unique<wxStaticText>(parent, wxID_ANY,
			wxString::FromUTF8(entry.label.empty() ? " " : entry.label)).release();
		labelWidget->SetMinSize(wxSize(170, -1));
		labelWidget->Wrap(170);
		labelText = labelWidget;
		rowSizer->Add(labelWidget, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);

		switch (entry.kind) {
			case ParamEntryKind::Slider: {
				slider = std::make_unique<wxSlider>(parent, wxID_ANY,
					sliderPosition(entry.value[0], entry.minValue, entry.maxValue), 0,
					kSliderSteps).release();
				rowSizer->Add(slider, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
				valueText = std::make_unique<wxTextCtrl>(parent, wxID_ANY,
					wxString::FromUTF8(formatScalar(entry.value[0])), wxDefaultPosition,
					wxSize(84, -1), wxTE_PROCESS_ENTER).release();
				rowSizer->Add(valueText, 0, wxALIGN_CENTER_VERTICAL);
				break;
			}
			case ParamEntryKind::SliderInt: {
				intSpin = std::make_unique<wxSpinCtrl>(parent, wxID_ANY,
					wxString::FromUTF8(std::to_string(entry.intValue)), wxDefaultPosition,
					wxSize(100, -1), wxSP_ARROW_KEYS | wxTE_PROCESS_ENTER,
					static_cast<int>(entry.minValue), static_cast<int>(entry.maxValue),
					entry.intValue).release();
				rowSizer->Add(intSpin, 0, wxALIGN_CENTER_VERTICAL);
				break;
			}
			case ParamEntryKind::Bool: {
				check = std::make_unique<wxCheckBox>(parent, wxID_ANY, wxEmptyString).release();
				check->SetValue(entry.boolValue);
				rowSizer->Add(check, 0, wxALIGN_CENTER_VERTICAL);
				break;
			}
			case ParamEntryKind::Color3: {
				picker = std::make_unique<wxColourPickerCtrl>(parent, wxID_ANY,
					toWxColour(entry.value), wxDefaultPosition, wxSize(46, -1)).release();
				rowSizer->Add(picker, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
				for (size_t i = 0; i < 3; ++i) {
					components[i] = std::make_unique<wxTextCtrl>(parent, wxID_ANY,
						wxString::FromUTF8(formatScalar(entry.value[i])), wxDefaultPosition,
						wxSize(64, -1), wxTE_PROCESS_ENTER).release();
					rowSizer->Add(components[i], 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);
				}
				break;
			}
			case ParamEntryKind::Drag3: {
				for (size_t i = 0; i < 3; ++i) {
					components[i] = std::make_unique<wxTextCtrl>(parent, wxID_ANY,
						wxString::FromUTF8(formatScalar(entry.value[i])), wxDefaultPosition,
						wxSize(72, -1), wxTE_PROCESS_ENTER).release();
					rowSizer->Add(components[i], 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);
				}
				break;
			}
			case ParamEntryKind::Text:
				break;  // 上面已早退；穷尽枚举
		}
		root->Add(rowSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 6);
		bind();
	}

	/** 绑定一行控件的交互回调（按 kind 分派；写请求在事件里提交）。 */
	void bind() {
		switch (kind) {
			case ParamEntryKind::Slider:
				slider->Bind(wxEVT_SLIDER, [this](wxCommandEvent&) { onSlider(); });
				valueText->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { onScalarCommit(); });
				valueText->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& e) {
					onScalarCommit();
					e.Skip();
				});
				break;
			case ParamEntryKind::SliderInt:
				intSpin->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) { onIntChange(); });
				intSpin->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { onIntChange(); });
				break;
			case ParamEntryKind::Bool:
				check->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { onBoolChange(); });
				break;
			case ParamEntryKind::Color3:
				picker->Bind(wxEVT_COLOURPICKER_CHANGED,
					[this](wxColourPickerEvent&) { onPickerChange(); });
				for (size_t c = 0; c < 3; ++c) {
					components[c]->Bind(wxEVT_TEXT_ENTER,
						[this](wxCommandEvent&) { onVectorCommit(); });
					components[c]->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& e) {
						onVectorCommit();
						e.Skip();
					});
				}
				break;
			case ParamEntryKind::Drag3:
				for (size_t c = 0; c < 3; ++c) {
					components[c]->Bind(wxEVT_TEXT_ENTER,
						[this](wxCommandEvent&) { onVectorCommit(); });
					components[c]->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& e) {
						onVectorCommit();
						e.Skip();
					});
				}
				break;
			case ParamEntryKind::Text:
				break;  // 文本行无交互
		}
	}

	/** 滑条拖动：值映射 + 更新数值框 + 提交写（高频，bridge 合并最新值）。 */
	void onSlider() {
		if (updating)
			return;
		const float value = sliderValue(slider->GetValue(), minValue, maxValue);
		lastValue[0] = value;
		setTextIfIdle(valueText, formatScalar(value));
		submitWrite(ParamWrite{.page = pageName, .label = label,
			.kind = ParamEntryKind::Slider, .value = {value, 0.0f, 0.0f}});
	}

	/** 标量数值框提交：解析 / 夹取 / 同步滑条 / 提交写。 */
	void onScalarCommit() {
		if (updating)
			return;
		double raw = 0.0;
		if (!parseText(valueText, raw)) {
			valueText->ChangeValue(wxString::FromUTF8(formatScalar(lastValue[0])));
			return;
		}
		const float value = clampParamValue(static_cast<float>(raw), minValue, maxValue);
		lastValue[0] = value;
		valueText->ChangeValue(wxString::FromUTF8(formatScalar(value)));
		updating = true;
		slider->SetValue(sliderPosition(value, minValue, maxValue));
		updating = false;
		submitWrite(ParamWrite{.page = pageName, .label = label,
			.kind = ParamEntryKind::Slider, .value = {value, 0.0f, 0.0f}});
	}

	/** 整型滑条事件：读 wxSpinCtrl 值并提交。 */
	void onIntChange() {
		if (updating)
			return;
		submitWrite(ParamWrite{.page = pageName, .label = label,
			.kind = ParamEntryKind::SliderInt, .intValue = intSpin->GetValue()});
	}

	/** 布尔开关切换。 */
	void onBoolChange() {
		if (updating)
			return;
		submitWrite(ParamWrite{.page = pageName, .label = label,
			.kind = ParamEntryKind::Bool, .boolValue = check->GetValue()});
	}

	/** 取色器变化：sRGB 8 位 → 线性 RGB，同步数值框并提交。 */
	void onPickerChange() {
		if (updating)
			return;
		const wxColour colour = picker->GetColour();
		const std::array<float, 3> value{srgb8ToLinear(colour.Red()),
			srgb8ToLinear(colour.Green()), srgb8ToLinear(colour.Blue())};
		lastValue = value;
		for (size_t c = 0; c < 3; ++c)
			components[c]->ChangeValue(wxString::FromUTF8(formatScalar(value[c])));
		submitWrite(ParamWrite{.page = pageName, .label = label,
			.kind = ParamEntryKind::Color3, .value = value});
	}

	/** 颜色 / 三维分量框提交：解析三者、按 kind 夹取/更新取色器并提交。 */
	void onVectorCommit() {
		if (updating)
			return;
		std::array<float, 3> value = lastValue;
		for (size_t c = 0; c < 3; ++c) {
			double raw = 0.0;
			if (!parseText(components[c], raw)) {
				setVectorTexts(*this, lastValue);
				return;
			}
			if (kind == ParamEntryKind::Drag3)
				value[c] = clampParamValue(static_cast<float>(raw), minValue, maxValue);
			else
				value[c] = static_cast<float>(raw);
		}
		lastValue = value;
		setVectorTexts(*this, value);
		if (kind == ParamEntryKind::Color3 && picker != nullptr)
			picker->SetColour(toWxColour(value));
		submitWrite(ParamWrite{.page = pageName, .label = label, .kind = kind,
			.value = value});
	}

	/** 刷新滑条控件（位置 + 数值框）。 */
	void updateSlider(const ParamEntryView& entry) {
		const int pos = sliderPosition(entry.value[0], entry.minValue, entry.maxValue);
		if (slider->GetValue() != pos)
			slider->SetValue(pos);
		lastValue[0] = entry.value[0];
		setTextIfIdle(valueText, formatScalar(entry.value[0]));
	}

	/** 刷新一行控件（按 kind；值未变不碰控件，保住焦点/拖动）。 */
	void update(const ParamEntryView& entry) {
		updating = true;
		switch (entry.kind) {
			case ParamEntryKind::Slider:
				if (slider != nullptr)
					updateSlider(entry);
				break;
			case ParamEntryKind::SliderInt:
				if (intSpin != nullptr && intSpin->GetValue() != entry.intValue)
					intSpin->SetValue(entry.intValue);
				break;
			case ParamEntryKind::Bool:
				if (check != nullptr && check->GetValue() != entry.boolValue)
					check->SetValue(entry.boolValue);
				break;
			case ParamEntryKind::Color3:
				if (picker != nullptr) {
					lastValue = entry.value;
					setVectorTexts(*this, entry.value);
					const wxColour wanted = toWxColour(entry.value);
					if (picker->GetColour() != wanted)
						picker->SetColour(wanted);
				}
				break;
			case ParamEntryKind::Drag3:
				lastValue = entry.value;
				setVectorTexts(*this, entry.value);
				break;
			case ParamEntryKind::Text:
				if (text != nullptr) {
					text->SetLabel(wxString::FromUTF8(entry.text));
					text->Wrap(kPageWidth - 64);
				}
				break;
		}
		updating = false;
	}
};

ParamEntryRow::ParamEntryRow(wxWindow* parent, wxBoxSizer* root, const ParamEntryView& entry,
	const std::string& pageName, ParamBridge& bridge) {
	impl = std::make_unique<Impl>();
	impl->pageName = pageName;
	impl->bridge = &bridge;
	impl->build(parent, root, entry);
}

ParamEntryRow::~ParamEntryRow() = default;

void ParamEntryRow::update(const ParamEntryView& entry) {
	if (impl != nullptr)
		impl->update(entry);
}

#else  // !KDX_WX_EDITOR：无 wx 构建仍满足 CMake 的“每个 .cppm 必须登记”

struct ParamEntryRow::Impl {};
ParamEntryRow::ParamEntryRow(wxWindow*, wxBoxSizer*, const ParamEntryView&, const std::string&,
	ParamBridge&) {}
ParamEntryRow::~ParamEntryRow() = default;
void ParamEntryRow::update(const ParamEntryView&) {}

#endif

}  // namespace Knodax
