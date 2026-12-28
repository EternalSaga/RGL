module;
#ifdef KDX_WX_EDITOR
#include <wx/wx.h>
#include <wx/frame.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#endif
#include <fmt/format.h>
/**
 * editor_param_panel —— 渲染参数页的 **wx 弹出窗口组**（kdxeditor：`game/editor` 编辑器 UI）。
 *
 * 与 `editor_cell_panel` 同形：接口只前向声明 wxFrame，wx 控件全部藏在 pimpl / GMF；
 * 引擎线程与 GUI 线程之间只经 `ParamBridge` 传纯值（参数快照 + 写请求），不跨线程
 * 碰回调或 registry。页面控件住 `editor_param_page`（单页），本模块只管“窗口”菜单、
 * 性能小窗与页面存在性/显隐：页面列表来自引擎每帧构建的 `ParamPage`，**没有的页就不出现**
 * （水面仅在 `water.enabled` 时出现；“选中”仅在选中实体时出现并在选中变化时自动弹出）。
 *
 * 性能读数（原 ImGui “Knodax Debug” 上半）同住一个“性能”弹窗；对话框/窗口可关闭再开，
 * 关闭只是隐藏并记住用户选择，不销毁控件（避免值/焦点丢失）。
 */
export module editor_param_panel;

import kdxstd;
import param_bridge;  // 快照 / 写请求（唯一跨线程面）
import frame_perf;    // FramePerfSummary（1Hz ticket 回执的汇总口径）
import editor_param_page;  // 单页 wx 控件（页面条目 ↔ 控件）
import kdxlogger;

#ifndef KDX_WX_EDITOR
class wxFrame;
#endif

namespace Knodax {

/** 渲染参数弹窗面板；生命周期 = wx 外壳的 frame（build 一次，refresh 多次）。 */
export class ParamPanel {
  public:
	/** 空壳构造；控件在 build() 里创建。 */
	ParamPanel();
	/** 析构：关闭并释放全部弹窗（幂等）。 */
	~ParamPanel();
	/** 不可拷贝（独占 pimpl）。 */
	ParamPanel(const ParamPanel&) = delete;
	/** 不可赋值（同拷贝）。 */
	ParamPanel& operator=(const ParamPanel&) = delete;

	/**
	 * 建窗口与“窗口”菜单（挂在 owner frame 上）；页面控件按快照懒创建。
	 * @param owner 主 wxFrame（弹窗父窗口 + 菜单栏宿主）
	 * @param bridge 参数值通道（wx 侧只读快照 / 提交写）
	 */
	void build(wxFrame* owner, ParamBridge& bridge);
	/** 定时刷新：读最新快照，更新页面可见性 / 控件值 / 菜单勾选（150ms 级）。 */
	void refresh(ParamBridge& bridge);
	/**
	 * 接收 1Hz 性能票据回执的汇总（wx 线程；下次 refresh 生效）。
	 * 口径唯一来源 = 引擎 `FramePerfTracker` 的汇总回执；UI 不重算 fps / 1% low。
	 * @param summary 引擎测量侧汇总
	 */
	void setPerfReceipt(const FramePerfSummary& summary);
	/** 性能小窗当前是否可见（不可见时编辑器不提交 1Hz ticket 查询）。 */
	[[nodiscard]] bool perfVisible() const;
	/** 关窗收口：关闭全部弹窗并摘掉菜单引用（主窗口退出前调用）。 */
	void shutdown();

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

#ifdef KDX_WX_EDITOR

namespace {

constexpr int kMenuIdBase = wxID_HIGHEST + 3000;
constexpr int kPerfWidth = 340;

}  // namespace

/** pimpl：菜单 + 性能小窗 + 页面窗口列表。 */
struct ParamPanel::Impl {
	wxFrame* owner = nullptr;
	ParamBridge* bridge = nullptr;
	wxMenu* menu = nullptr;
	wxFrame* perfFrame = nullptr;
	wxStaticText* perfText = nullptr;
	int perfMenuId = 0;
	int closeAllMenuId = 0;
	int nextMenuId = kMenuIdBase;
	std::vector<std::unique_ptr<ParamPageWindow>> pages;
	std::optional<FramePerfSummary> perfReceipt;  ///< 1Hz ticket 汇总回执（优先于快照 perf）
	bool closing = false;

	/** 建一个漂浮小窗（不自动显示；样式 = 普通窗口去掉最大化/最小化 + 随父窗口浮层）。 */
	wxFrame* createFrame(const std::string& title, int width, int height, int cascadeIndex) {
		const wxPoint origin = owner != nullptr ? owner->GetPosition() : wxPoint(80, 80);
		const long style = (wxDEFAULT_FRAME_STYLE & ~(wxMAXIMIZE_BOX | wxMINIMIZE_BOX))
			| wxFRAME_FLOAT_ON_PARENT;
		return std::make_unique<wxFrame>(owner, wxID_ANY, wxString::FromUTF8(title),
			origin + wxPoint(60 + cascadeIndex * 26, 70 + cascadeIndex * 26),
			wxSize(width, height), style).release();
	}

	/** 性能窗口初始化（隐藏）。 */
	void ensurePerfWindow() {
		if (perfFrame != nullptr)
			return;
		perfFrame = createFrame("性能", kPerfWidth, 190, 0);
		auto* panel = std::make_unique<wxPanel>(perfFrame, wxID_ANY).release();
		auto* sizer = std::make_unique<wxBoxSizer>(wxVERTICAL).release();
		perfText = std::make_unique<wxStaticText>(panel, wxID_ANY,
			wxString::FromUTF8("等待引擎第一帧…")).release();
		perfText->Wrap(kPerfWidth - 32);
		sizer->Add(perfText, 1, wxALL | wxEXPAND, 12);
		panel->SetSizer(sizer);
		perfFrame->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& event) {
			if (closing) {
				event.Skip();
				return;
			}
			event.Veto();
			perfFrame->Hide();
			updateMenu();
		});
	}

	/** @return 已有 / 新建的页窗口槽（按页名唯一；菜单项在首次出现时追加）。 */
	ParamPageWindow* findOrCreatePage(const std::string& name) {
		for (const auto& existing : pages)
			if (existing->name() == name)
				return existing.get();
		const int menuId = nextMenuId++;
		auto page = std::make_unique<ParamPageWindow>(name, menuId,
			static_cast<int>(pages.size()));
		pages.push_back(std::move(page));
		ParamPageWindow* raw = pages.back().get();
		if (menu != nullptr) {
			menu->AppendCheckItem(menuId, wxString::FromUTF8(name));
			owner->Bind(wxEVT_MENU, [this, raw](wxCommandEvent&) {
				raw->toggle();
				updateMenu();
			}, menuId);
		}
		return raw;
	}

	/** 菜单切换性能窗口可见性。 */
	void togglePerf() {
		ensurePerfWindow();
		if (perfFrame->IsShown()) {
			perfFrame->Hide();
		} else {
			perfFrame->Show();
			perfFrame->Raise();
		}
		updateMenu();
	}

	/** 同步菜单勾选 / 可用态（不存在的页不可点开）。 */
	void updateMenu() {
		if (menu == nullptr)
			return;
		menu->Enable(perfMenuId, true);
		menu->Check(perfMenuId, perfFrame != nullptr && perfFrame->IsShown());
		for (const auto& page : pages) {
			menu->Enable(page->menuId(), page->available());
			menu->Check(page->menuId(), page->shown());
		}
	}

	/** 建“窗口”菜单（性能 + 全部关闭 + 之后按页面首次出现追加的勾选项）。 */
	void buildMenu() {
		auto* bar = std::make_unique<wxMenuBar>().release();
		menu = std::make_unique<wxMenu>().release();
		perfMenuId = nextMenuId++;
		menu->AppendCheckItem(perfMenuId, wxString::FromUTF8("性能"));
		owner->Bind(wxEVT_MENU, [this](wxCommandEvent&) { togglePerf(); }, perfMenuId);
		menu->AppendSeparator();
		closeAllMenuId = nextMenuId++;
		menu->Append(closeAllMenuId, wxString::FromUTF8("全部关闭"));
		owner->Bind(wxEVT_MENU, [this](wxCommandEvent&) {
			for (const auto& page : pages)
				page->hide(false);
			if (perfFrame != nullptr)
				perfFrame->Hide();
			updateMenu();
		}, closeAllMenuId);
		bar->Append(menu, wxString::FromUTF8("窗口"));
		owner->SetMenuBar(bar);
	}

	/** 性能窗口文本（与旧 ImGui “Knodax Debug” 同口径；汇总口径来自 1Hz 票据回执）。 */
	void updatePerf(const ParamPanelSnapshot& snapshot) {
		if (perfText == nullptr)
			return;
		if (snapshot.revision == 0 && !perfReceipt.has_value()) {
			perfText->SetLabel(wxString::FromUTF8("等待引擎第一帧…"));
			return;
		}
		const ParamPerfView& perf = snapshot.perf;
		std::string text;
		if (perfReceipt) {
			text = fmt::format("fps {:.1f}   {:.2f} ms/frame\n", perfReceipt->fps,
				perfReceipt->frameMs);
			if (perfReceipt->onePercentLowValid)
				text += fmt::format("1% low {:.1f} fps   {:.2f} ms\n"
					"窗口 {} 帧（最慢 {} 帧平均）\n",
					perfReceipt->onePercentLowFps, perfReceipt->onePercentLowFrameMs,
					perfReceipt->sampleFrames, perfReceipt->onePercentLowSlowFrames);
			else
				text += fmt::format("1% low 等待足够样本（{} / {} 帧）\n",
					perfReceipt->sampleFrames, kFramePerfOnePercentMinSamples);
		} else if (perf.fps > 0.0f || perf.frameMs > 0.0f) {
			// 兼容旧快照发布者（测试/非标准装配）：正式路径优先用 1Hz 票据回执。
			text = fmt::format("fps {:.1f}   {:.2f} ms/frame\n", perf.fps, perf.frameMs);
		} else {
			text = "等待性能回执（1Hz ticket）…\n";
		}
		if (!perf.profilerEnabled) {
			text += "profiler = 0（configs/diagnostics.lua 设 profiler=N 出读数）";
		} else {
			text += fmt::format("frame {} / 窗口样本 {} 帧\n"
				"frame      last {:.2f} ms   avg {:.2f} ms\n"
				"cpu.record avg {:.2f} ms\n"
				"gpu.frame  avg {:.2f} ms",
				perf.frame, perf.sampleFrames, perf.lastFrameMs, perf.frameAvgMs,
				perf.cpuRecordAvgMs, perf.gpuFrameAvgMs);
		}
		perfText->SetLabel(wxString::FromUTF8(text));
		perfText->Wrap(kPerfWidth - 32);
	}
};

ParamPanel::ParamPanel() = default;
ParamPanel::~ParamPanel() { shutdown(); }

void ParamPanel::build(wxFrame* owner, ParamBridge& bridge) {
	if (impl == nullptr)
		impl = std::make_unique<Impl>();
	impl->owner = owner;
	impl->bridge = &bridge;
	impl->closing = false;
	impl->buildMenu();
}

void ParamPanel::refresh(ParamBridge& bridge) {
	if (impl == nullptr || impl->owner == nullptr)
		return;
	impl->bridge = &bridge;
	const ParamPanelSnapshot snapshot = bridge.snapshot();
	impl->updatePerf(snapshot);

	std::vector<ParamPageWindow*> present;
	present.reserve(snapshot.pages.size());
	for (const ParamPageView& pageView : snapshot.pages) {
		ParamPageWindow* page = impl->findOrCreatePage(pageView.name);
		page->setAvailable(true);
		present.push_back(page);
		page->sync(impl->owner, pageView, bridge);
		if (pageView.selectOnPick) {
			page->show();
			impl->updateMenu();
		}
	}
	for (const auto& page : impl->pages) {
		if (std::ranges::find(present, page.get()) != present.end())
			continue;
		if (page->available())
			page->setAvailable(false);
	}
	impl->updateMenu();
}

void ParamPanel::setPerfReceipt(const FramePerfSummary& summary) {
	if (impl == nullptr)
		return;
	impl->perfReceipt = summary;
}

bool ParamPanel::perfVisible() const {
	if (impl == nullptr || impl->perfFrame == nullptr)
		return false;
	return impl->perfFrame->IsShown();
}

void ParamPanel::shutdown() {
	if (impl == nullptr)
		return;
	impl->closing = true;
	impl->owner = nullptr;
	impl->bridge = nullptr;
	impl->menu = nullptr;
	if (impl->perfFrame != nullptr) {
		impl->perfFrame->Hide();
		impl->perfFrame->Destroy();
		impl->perfFrame = nullptr;
	}
	impl->perfText = nullptr;
	for (const auto& page : impl->pages)
		page->destroy();
	impl->pages.clear();
}

#else  // !KDX_WX_EDITOR：无 wx 构建仍满足 CMake 的“每个 .cppm 必须登记”

struct ParamPanel::Impl {};
ParamPanel::ParamPanel() = default;
ParamPanel::~ParamPanel() = default;
void ParamPanel::build(wxFrame*, ParamBridge&) {}
void ParamPanel::refresh(ParamBridge&) {}
void ParamPanel::setPerfReceipt(const FramePerfSummary&) {}
bool ParamPanel::perfVisible() const { return false; }
void ParamPanel::shutdown() {}

#endif

}  // namespace Knodax
