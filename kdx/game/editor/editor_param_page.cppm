module;
#ifdef KDX_WX_EDITOR
#include <wx/wx.h>
#include <wx/frame.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#endif
/**
 * editor_param_page —— 渲染参数**单个页面**的 wx 弹窗容器（kdxeditor：`game/editor` 编辑器 UI）。
 *
 * 从 `editor_param_panel` 拆出（拆的判据 = 职责边界，兼守 500 行上限）：
 * - 本模块负责一页的滚动窗口、结构签名（条目种类/标签/范围变了才重建）与行对象生命周期；
 * - 每一行的控件与事件住 `editor_param_row`（单条目 ↔ 一行 wx 控件）；
 * - `editor_param_panel` 负责“窗口”菜单、性能小窗与页面存在性/显隐。
 *
 * 接口只前向声明 wxFrame，wx 控件全部藏在 pimpl / GMF；跨线程只经 `ParamBridge` 传纯值。
 */
export module editor_param_page;

import kdxstd;
import param_bridge;  // 页面快照 / 写请求
import editor_param_row;  // 单行条目控件

#ifndef KDX_WX_EDITOR
class wxFrame;
#endif

namespace Knodax {

/**
 * 一个参数页窗口的容器与行生命周期。
 * 生命周期 = `editor_param_panel` 的页面槽（build 一次，sync 多次，destroy 一次）。
 */
export class ParamPageWindow {
  public:
	/**
	 * 空壳构造（尚未建 wx 窗口；首次 sync/show 时按 owner 懒创建）。
	 * @param name 页名（同时用作写回 `ParamWrite.page` 与窗口标题）
	 * @param menuId “窗口”菜单里的勾选项 id（由 `editor_param_panel` 分配）
	 * @param cascadeIndex 初始窗口层叠序号
	 */
	ParamPageWindow(std::string name, int menuId, int cascadeIndex);
	/** 析构：释放 pimpl（wx 窗口由父窗口/显式 destroy 收口）。 */
	~ParamPageWindow();
	/** 不可拷贝（独占 pimpl）。 */
	ParamPageWindow(const ParamPageWindow&) = delete;
	/** 不可赋值（同拷贝）。 */
	ParamPageWindow& operator=(const ParamPageWindow&) = delete;

	/** @return 页名（写回寻址 + 菜单/标题） */
	[[nodiscard]] const std::string& name() const;
	/** @return “窗口”菜单项 id */
	[[nodiscard]] int menuId() const;
	/** @return 本页当前是否由引擎快照提供（不存在 = 菜单禁用） */
	[[nodiscard]] bool available() const;
	/** @return 窗口当前是否显示（未创建 = false） */
	[[nodiscard]] bool shown() const;

	/**
	 * 设置页面可用性；变不可用 = 隐藏窗口并清掉用户关闭标记（下次出现可再弹）。
	 * @param available 引擎快照里是否存在本页
	 */
	void setAvailable(bool available);
	/** 显示并置前窗口（会清掉用户关闭标记；不可用 = 空转）。 */
	void show();
	/**
	 * 隐藏窗口。
	 * @param byUser true = 用户主动关闭（记住选择，不自动再弹）；false = 引擎侧隐藏
	 */
	void hide(bool byUser);
	/** 菜单切换可见性（不可用 = 空转）。 */
	void toggle();

	/**
	 * 用最新快照同步本页控件（结构签名变了才重建行对象，值变化只刷新控件）。
	 * @param owner 主 wxFrame（懒创建页面窗口的父窗口）
	 * @param view 本页纯值快照
	 * @param bridge 参数值通道（行控件事件提交写）
	 */
	void sync(wxFrame* owner, const ParamPageView& view, ParamBridge& bridge);

	/** 关闭并销毁本页 wx 窗口（主窗口退出前调用；幂等）。 */
	void destroy();

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

#ifdef KDX_WX_EDITOR

namespace {

constexpr int kPageWidth = 440;
constexpr int kPageHeight = 520;

}  // namespace

/** pimpl：一页的 wx 滚动窗口 + 行对象列表。 */
struct ParamPageWindow::Impl {
	std::string name;
	int menuId = 0;
	int cascadeIndex = 0;
	wxFrame* owner = nullptr;
	wxFrame* frame = nullptr;
	wxScrolledWindow* panel = nullptr;
	wxBoxSizer* root = nullptr;
	std::vector<std::unique_ptr<ParamEntryRow>> rows;
	std::string signature;
	ParamBridge* bridge = nullptr;
	bool available = false;
	bool userClosed = false;
	bool closing = false;

	/** 建一个漂浮小窗（不自动显示；样式 = 普通窗口去掉最大化/最小化 + 随父窗口浮层）。 */
	void ensureWindow() {
		if (frame != nullptr)
			return;
		const wxPoint origin = owner != nullptr ? owner->GetPosition() : wxPoint(80, 80);
		const long style = (wxDEFAULT_FRAME_STYLE & ~(wxMAXIMIZE_BOX | wxMINIMIZE_BOX))
			| wxFRAME_FLOAT_ON_PARENT;
		frame = std::make_unique<wxFrame>(owner, wxID_ANY,
			wxString::FromUTF8("参数 · " + name),
			origin + wxPoint(60 + cascadeIndex * 26, 70 + cascadeIndex * 26),
			wxSize(kPageWidth, kPageHeight), style).release();
		frame->SetMinSize(wxSize(360, 200));
		panel = std::make_unique<wxScrolledWindow>(frame, wxID_ANY).release();
		panel->SetScrollRate(0, 12);
		root = std::make_unique<wxBoxSizer>(wxVERTICAL).release();
		panel->SetSizer(root);
		frame->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& event) {
			if (closing) {
				event.Skip();
				return;
			}
			event.Veto();
			hidePage(true);
		});
	}

	/** 隐藏窗口；byUser=true 记住用户主动关窗（选中变化前不自动再弹）。 */
	void hidePage(bool byUser) {
		if (frame != nullptr)
			frame->Hide();
		if (byUser)
			userClosed = true;
	}

	/** 控件结构签名：条目种类/标签/范围变了才重建行（值变化不重建，保住焦点/拖动）。 */
	static std::string signatureOf(const ParamPageView& page) {
		std::string out;
		for (const ParamEntryView& entry : page.entries) {
			out += std::to_string(static_cast<int>(entry.kind));
			out += '|';
			out += entry.label;
			out += '|';
			out += std::to_string(entry.minValue);
			out += '|';
			out += std::to_string(entry.maxValue);
			out += ';';
		}
		return out;
	}

	/** 用快照同步本页控件：结构变化才重建行，值变化逐行刷新。 */
	void updatePage(const ParamPageView& view) {
		ensureWindow();
		const std::string nextSignature = signatureOf(view);
		if (nextSignature != signature) {
			signature = nextSignature;
			root->Clear(true);
			rows.clear();
			for (const ParamEntryView& entry : view.entries)
				rows.push_back(std::make_unique<ParamEntryRow>(panel, root, entry, name,
					*bridge));
			panel->Layout();
			panel->FitInside();
		}
		const size_t count = std::min(view.entries.size(), rows.size());
		for (size_t i = 0; i < count; ++i)
			rows[i]->update(view.entries[i]);
		panel->Layout();
	}
};

ParamPageWindow::ParamPageWindow(std::string name, int menuId, int cascadeIndex) {
	impl = std::make_unique<Impl>();
	impl->name = std::move(name);
	impl->menuId = menuId;
	impl->cascadeIndex = cascadeIndex;
}

ParamPageWindow::~ParamPageWindow() = default;

const std::string& ParamPageWindow::name() const { return impl->name; }

int ParamPageWindow::menuId() const { return impl->menuId; }

bool ParamPageWindow::available() const { return impl != nullptr && impl->available; }

bool ParamPageWindow::shown() const {
	return impl != nullptr && impl->frame != nullptr && impl->frame->IsShown();
}

void ParamPageWindow::setAvailable(bool available) {
	if (impl == nullptr)
		return;
	impl->available = available;
	if (!available) {
		impl->userClosed = false;
		if (impl->frame != nullptr && impl->frame->IsShown())
			impl->frame->Hide();
	}
}

void ParamPageWindow::show() {
	if (impl == nullptr || !impl->available || impl->owner == nullptr)
		return;
	impl->ensureWindow();
	impl->userClosed = false;
	if (!impl->frame->IsShown())
		impl->frame->Show();
	impl->frame->Raise();
}

void ParamPageWindow::hide(bool byUser) {
	if (impl != nullptr)
		impl->hidePage(byUser);
}

void ParamPageWindow::toggle() {
	if (impl == nullptr || !impl->available)
		return;
	impl->ensureWindow();
	if (impl->frame->IsShown())
		impl->hidePage(true);
	else
		show();
}

void ParamPageWindow::sync(wxFrame* owner, const ParamPageView& view, ParamBridge& bridge) {
	if (impl == nullptr)
		return;
	impl->owner = owner;
	impl->bridge = &bridge;
	impl->updatePage(view);
}

void ParamPageWindow::destroy() {
	if (impl == nullptr || impl->frame == nullptr)
		return;
	impl->closing = true;
	impl->frame->Hide();
	impl->frame->Destroy();
	impl->frame = nullptr;
	impl->panel = nullptr;
	impl->root = nullptr;
	impl->owner = nullptr;
	impl->bridge = nullptr;
}

#else  // !KDX_WX_EDITOR：无 wx 构建仍满足 CMake 的“每个 .cppm 必须登记”

struct ParamPageWindow::Impl {};

ParamPageWindow::ParamPageWindow(std::string, int, int) {}
ParamPageWindow::~ParamPageWindow() = default;
const std::string& ParamPageWindow::name() const {
	static const std::string empty;
	return empty;
}
int ParamPageWindow::menuId() const { return 0; }
bool ParamPageWindow::available() const { return false; }
bool ParamPageWindow::shown() const { return false; }
void ParamPageWindow::setAvailable(bool) {}
void ParamPageWindow::show() {}
void ParamPageWindow::hide(bool) {}
void ParamPageWindow::toggle() {}
void ParamPageWindow::sync(wxFrame*, const ParamPageView&, ParamBridge&) {}
void ParamPageWindow::destroy() {}

#endif

}  // namespace Knodax
