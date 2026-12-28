// wxWidgets 进程内 + Vulkan 视口 spike —— wx 编排 + 判据调度 + 出报告。
//
// 死规矩（用户 2026-11-22 拍板；spike 同时验证这套用法在 wx 3.3 顺不顺）：
//   * 零 wx 宏：不用 wxIMPLEMENT_APP / wxDEFINE_EVENT / 事件表 / EVT_* 宏。
//     入口 = 显式 main + wxApp::SetInstance + wxEntry。
//   * 事件一律 Bind + lambda。定时器用 wxTimer 子类覆写 Notify()，连 wxEVT_TIMER 都不必绑。
//   * 内部只用 std 类型；wxString / wxSize 只在 wx API 边界上出现，进来立刻转成 std。
//
// 线程布局（按任务书的 applier 模式）：
//   GUI/GDK 线程：wx 主循环 + wxTimer(16ms) 当「帧边界」⟹ drain 带锁命令队列 → 渲染一帧 → present。
//   「引擎」线程：std::jthread，以 ~1kHz 持续 wxQueueEvent（引擎→界面），尾事件当收口哨兵。
//   命令生产者：GUI 侧另一个 wxTimer（模拟工具面板），入队 ⟹ 界面→引擎。
//   （真实引擎里渲染在引擎线程；这里按任务书由 wxTimer 扮演帧边界 → 见 REPORT §未验到。）

#include <wx/app.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/frame.h>
#include <wx/sizer.h>
#include <wx/timer.h>
#include <wx/utils.h>
#include <wx/window.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <format>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(__unix__)
#include <unistd.h>
#endif

#include "spike_gdk.h"
#include "spike_readouts.h"
#include "spike_vk.h"

namespace spike
{
namespace
{

using Clock = std::chrono::steady_clock;

double MsSince(Clock::time_point a, Clock::time_point b)
{
    return std::chrono::duration<double, std::milli>(b - a).count();
}

std::string EnvStr(char const* name)
{
    char const* v = std::getenv(name);
    return v != nullptr ? std::string{v} : std::string{"(unset)"};
}

std::string ToUtf8(wxString const& s)
{
    auto const u8 = s.ToUTF8();
    return std::string{u8.data()};
}

std::string ColorName(std::array<float, 3> c)
{
    auto const q = [](float v) { return v > 0.5f ? 255 : 0; };
    return std::format("rgb({},{},{})", q(c[0]), q(c[1]), q(c[2]));
}

struct Config
{
    int durationMs = 10000;  ///< 任务书：跑 ~10s 干净退出
    int postMs = 4000;       ///< 引擎→界面 线程运行时长
    int postPeriodUs = 1000; ///< ~1kHz
    int cmdPeriodMs = 20;    ///< 界面→引擎 生产者周期（50Hz）
    int cmdDurationMs = 6000;
    bool wantVvl = true;
    bool wantAnchor = true;
    bool enginePresent = true; ///< true = 渲染+present 在引擎线程（真实架构）; false = GUI 定时器里画（对照）
    bool mailbox = true;       ///< present mode：MAILBOX 默认，FIFO 作对照
    bool subsurface = false;   ///< true = 自建 wl_surface + wl_subsurface 当视口（原生 Wayland 同窗）
    bool chrome = true; ///< false ⟹ 视口铺满客户区：验证「顶层里没有别的 wx 控件重绘」能否活下来
    std::string reportPath = "REPORT.md";
    std::string tag = "run";
    int clientW = 900;
    int clientH = 650;
};

Config g_cfg;
int g_exitCode = 0;

enum EventIds : int
{
    kIdLatency = 6100,     ///< 载荷 = post 时刻（wxThreadEvent::SetPayload）
    kIdLatencyLast = 6101, ///< 收口哨兵：GUI 真处理到它才算「全部送达」
};

constexpr int kChromeHeight = 40; ///< 顶部留给 wx 自己画的高度（逻辑像素）
constexpr double kSettleMs = 700.0; ///< 请求尺寸后等尺寸事件落定的时间
constexpr double kStallWindowMs = 300.0; ///< 「刚停顿了」的判定窗口

/// 不用宏的定时器：覆写 Notify()，回调是 std::function。
class FnTimer : public wxTimer
{
  public:
    explicit FnTimer(std::function<void()> fn) : m_fn(std::move(fn)) {}
    ~FnTimer() override
    {
        if (IsRunning())
            Stop();
    }
    void Notify() override
    {
        if (m_fn)
            m_fn();
    }

  private:
    std::function<void()> m_fn;
};

} // namespace

class SpikeApp : public wxApp
{
  public:
    bool OnInit() override
    {
        m_t0 = Clock::now(); // 必须在建窗口之前：构造/Show 期间就会来 wxSIZE
        CollectEnv();
        // 硬退出也要留读数：Wayland 的协议错误是 GDK 直接 exit()（实测），
        // 段错误更狠；读数只在正常退出时写就等于没有。
        s_inst = this;
        std::atexit(&SpikeApp::EmergencyDump);
        std::signal(SIGSEGV, &SpikeApp::OnFatalSignal);
        std::signal(SIGABRT, &SpikeApp::OnFatalSignal);
        std::signal(SIGBUS, &SpikeApp::OnFatalSignal);

        m_frame = new wxFrame(nullptr, wxID_ANY, wxString::FromUTF8("Knodax spike — wx + Vulkan 视口"),
                              wxDefaultPosition, wxSize(g_cfg.clientW + 16, g_cfg.clientH + 48));
        m_frame->SetClientSize(g_cfg.clientW, g_cfg.clientH);

        m_viewport = new wxWindow(m_frame, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxFULL_REPAINT_ON_RESIZE);
        m_viewport->SetBackgroundStyle(wxBG_STYLE_PAINT);

        // 不用 wxBoxSizer：实测「SetSizer 而不显式 Layout」时程序化改尺寸后子窗口不重排
        // （视口停在旧尺寸 ⟹ resize 判据会变成假绿）。手动排布反而把「视口是客户区里一块矩形」
        // 这件事表达得更清楚。
        m_chrome = g_cfg.chrome ? new wxWindow(m_frame, wxID_ANY) : nullptr;
        SetExtra("spike.chrome_strip", g_cfg.chrome ? "有（顶部 40px wx 控件）" : "无（视口铺满客户区）");
        // 实测：wxGTK3 里子控件的尺寸由容器分配，直接 m_viewport->SetSize() 不生效
        // （视口一直停在 900x610 ⟹ 「resize 判据」会变成假绿）。所以改回 sizer，
        // 并且「拖分割条」用**改相邻控件的最小尺寸 + Layout()** 来表达，这才动得到视口。
        if (m_chrome != nullptr)
        {
            auto* sizer = new wxBoxSizer(wxVERTICAL);
            sizer->Add(m_chrome, 0, wxEXPAND);
            sizer->Add(m_viewport, 1, wxEXPAND);
            m_frame->SetSizer(sizer);
        }
        Relayout();

        m_frame->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& e) {
            e.Skip();
            Finish("close-event");
        });
        // ⚠ wxGTK 的子窗口 wxEVT_SIZE 会冒泡到父窗口：在顶层绑的这个 handler 也会收到
        // 「视口自己变了尺寸」的事件。不区分来源就会把视口尺寸当成顶层实际拿到的尺寸
        // （实测：请求 1100x790 却读到 2000x1489）。所以按 GetEventObject() 分流。
        m_frame->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
            bool const fromFrame = e.GetEventObject() == m_frame;
            OnSizeEvent(e, fromFrame);
            e.Skip();
        });
        m_viewport->Bind(wxEVT_PAINT, [this](wxPaintEvent& e) {
            // 只数次数、不画东西：视口内容由 Vulkan 提供。
            // 「GTK 想重绘多少次」= 它与本 spike 抢同一块 surface 的直接证据。
            ++m_readouts.paintEvents;
            e.Skip();
        });
        m_viewport->Bind(wxEVT_THREAD, [this](wxThreadEvent& e) { OnLatencyEvent(e); }, kIdLatency);
        m_viewport->Bind(wxEVT_THREAD, [this](wxThreadEvent&) {
            ++m_readouts.eventsSentinelReceived;
            m_engineDone.store(true);
        }, kIdLatencyLast);

        m_renderTimer = std::make_unique<FnTimer>([this] { OnFrame(); });
        m_cmdTimer = std::make_unique<FnTimer>([this] { ProduceCommands(); });

        m_frame->Show(true);
        m_frame->Raise();
        if (g_cfg.subsurface)
        {
            // 必须在 wx 主循环之前绑定 wl_compositor / wl_subcompositor（一次 roundtrip）。
            std::string note;
            bool const ok = InitWlGlobals(m_viewport->GetHandle(), note);
            SetExtra("gdk.subsurface_init", ok ? "ok" : "FAILED");
            SetExtra("gdk.subsurface_init_note", note);
        }
        m_renderTimer->Start(16); // 未就绪时兼作重试节拍
        return true;
    }

    ~SpikeApp() override
    {
        // atexit 的 EmergencyDump 会在 wxEntryCleanup() delete 掉本对象之后才被调用；
        // 不清空 s_inst 就是 heap-use-after-free（实测 ASAN 报在 main.cpp 的 EmergencyDump）。
        s_inst = nullptr;
    }

    int OnExit() override
    {
        Finish("onexit");
        return g_exitCode;
    }

    /// 崩溃/被合成器踢掉时的最后一次读数落盘（best effort：不做 Vulkan 清理，只保数据）。
    static inline SpikeApp* s_inst = nullptr;

    static void EmergencyDump()
    {
        if (s_inst != nullptr && !s_inst->m_dumped)
            s_inst->WriteReadouts();
    }

    static void OnFatalSignal(int sig)
    {
        static char const msg[] = "SPIKE_FATAL_SIGNAL 收到致命信号，尽力落盘已有读数\n";
        ssize_t const ignored = write(2, msg, sizeof(msg) - 1);
        (void)ignored;
        EmergencyDump();
        _exit(128 + sig);
    }

  private:
    /// extra 是「同键覆盖」语义：读数表里不该出现两条同名键（上一次的值会误导复核）。
    void SetExtra(std::string key, std::string value)
    {
        for (auto& [k, v] : m_readouts.extra)
        {
            if (k == key)
            {
                v = std::move(value);
                return;
            }
        }
        m_readouts.extra.emplace_back(std::move(key), std::move(value));
    }

    // ------------------------------------------------------------ 环境
    void CollectEnv()
    {
        auto& ro = m_readouts;
        auto const vi = wxGetLibraryVersionInfo(); // 函数版（wxVERSION_STRING 是宏，按规矩不用）
        ro.wxVersion = std::format("{}.{}.{} ({})", vi.GetMajor(), vi.GetMinor(), vi.GetMicro(),
                                   ToUtf8(vi.GetDescription()));
        ro.gtkVersion = spike::GtkVersionString();
        ro.backendEnv = EnvStr("GDK_BACKEND");
        ro.sessionType = EnvStr("XDG_SESSION_TYPE");
        ro.waylandDisplay = EnvStr("WAYLAND_DISPLAY");
        ro.displayX11 = EnvStr("DISPLAY");
        ro.xdgRuntimeDir = EnvStr("XDG_RUNTIME_DIR");
        ro.osRelease = EnvStr("XDG_CURRENT_DESKTOP") + " / " + EnvStr("XDG_SESSION_DESKTOP");
        SetExtra("gtk.header_gdkwayland_h", GdkBuiltWithWayland() ? "yes" : "no");
        SetExtra("gtk.header_gdkx_h", GdkBuiltWithX11() ? "yes" : "no");
        SetExtra("wx.thread_event_payload", "SetPayload<Clock::time_point>（免自定义事件子类）");
        m_readouts.AddLog(std::format("启动 GDK_BACKEND={} WAYLAND_DISPLAY={} DISPLAY={}", ro.backendEnv,
                                      ro.waylandDisplay, ro.displayX11));
    }

    // ------------------------------------------------------------ 布局
    /// chrome 固定 40px，视口吃剩下客户区；视口有期望尺寸时按期望（模拟拖分割条）。
    void Relayout()
    {
        if (m_chrome != nullptr)
        {
            // 期望视口高度 → chrome 高度 = 客户区高 - 期望视口高（分割条的另一侧）
            auto const cl = m_frame->GetClientSize();
            int chromeH = kChromeHeight;
            if (m_viewportWantH > 0)
                chromeH = std::clamp(cl.GetHeight() - m_viewportWantH, 0, cl.GetHeight());
            m_chrome->SetMinSize(wxSize(-1, chromeH));
        }
        m_frame->Layout(); // 不显式 Layout 就不会重新分配（实测）
        // 不调 Refresh()：那会让 GTK 产生一次 draw/commit —— Wayland 上正是要避免它。
    }

    // ------------------------------------------------------------ 每帧
    void OnFrame()
    {
        auto const now = Clock::now();
        auto const tMs = MsSince(m_t0, now);

        if (!m_vkReady)
        {
            TryBringUp(tMs);
            return;
        }

        if (g_cfg.enginePresent)
        {
            OnFrameGuiOnly(tMs);
            return;
        }

        DrainCommands(); // 帧边界：界面→引擎 的命令在这里被执行
        RunSchedule(tMs);

        // 每帧重探原生窗口（全是本地 GTK 调用，无 round-trip）：尺寸/偏移变了要重建。
        auto const prevRect = ViewportRect();
        if (g_cfg.subsurface)
        {
            if (UpdateWlChildSurfaceGeometry(m_viewport->GetHandle(), m_wlChild))
            {
                m_native.surfaceW = m_wlChild.w * m_wlChild.scale;
                m_native.surfaceH = m_wlChild.h * m_wlChild.scale;
                m_native.childW = m_native.surfaceW;
                m_native.childH = m_native.surfaceH;
            }
        }
        else
        {
            m_native = ProbeNativeWindow(m_viewport->GetHandle());
        }
        auto const nextRect = ViewportRect();
        if (m_swapDirty || m_vk.NeedsRecreate() || nextRect.x != prevRect.x || nextRect.y != prevRect.y ||
            nextRect.w != prevRect.w || nextRect.h != prevRect.h)
        {
            RebuildSwapchain(m_swapDirty ? "size-event"
                                         : (m_vk.NeedsRecreate() ? "suboptimal" : "rect-changed"));
        }
        SettleSizeIfDue(tMs);

        std::string label;
        bool wantAnchor = false;
        if (!m_anchorPlan.empty() && tMs >= m_anchorPlan.front().atMs)
        {
            label = m_anchorPlan.front().label;
            wantAnchor = g_cfg.wantAnchor;
            m_anchorPlan.pop_front();
            if (!wantAnchor)
                m_readouts.AddLog(std::format("anchor「{}」被 --no-anchor 跳过（未验到）", label));
        }

        SpikeVk::DrawArgs args;
        args.viewport = ClampRect(ViewportRect(), m_vk.Readings().extent.w, m_vk.Readings().extent.h);
        args.triColor = m_triColor; // 只可能被 DrainCommands 里的 applier 改
        args.bgColor = m_bgColor;
        args.readback = wantAnchor;

        std::string err;
        ReadbackResult rb;
        auto const drawBeg = Clock::now();
        bool const drawOk = m_vk.Draw(args, wantAnchor ? &rb : nullptr, err);
        m_cpuMsInDraw += MsSince(drawBeg, Clock::now());
        ++m_drawCalls;
        if (!drawOk)
        {
            ++m_drawFails;
            if (m_vk.NeedsRecreate() || err.find("OUT_OF_DATE") != std::string::npos)
            {
                RebuildSwapchain("out-of-date");
                return;
            }
            m_readouts.AddLog(std::format("draw 失败 t={:.1f}ms: {}", tMs, err));
            if (m_fatal.empty())
                m_fatal = std::format("Draw 失败: {}", err);
            if (m_drawFails > 90)
                Finish("too-many-draw-fails");
            return;
        }
        ++m_readouts.framesPresented;
        if (m_firstPresent == Clock::time_point{})
            m_firstPresent = now;
        m_lastPresent = now;

        if (wantAnchor)
        {
            MarkStall(); // 读回那次 submit 等了 fence，同样是 GUI 线程上的停顿
            RecordAnchor(rb, std::move(label), tMs);
        }

        if (tMs >= g_cfg.durationMs)
            Finish("duration");
    }

    /// engine-present 模式下的 GUI 侧每帧：只做 GTK/命令/调度，不碰任何 Vulkan 对象。
    void OnFrameGuiOnly(double tMs)
    {
        DrainCommands(); // 命令在 GUI 侧 applier 里执行（改颜色等），再发布给渲染线程
        RunSchedule(tMs);

        // GTK 探测必须在 GUI 线程；渲染线程只吃快照。
        if (g_cfg.subsurface)
        {
            if (UpdateWlChildSurfaceGeometry(m_viewport->GetHandle(), m_wlChild))
            {
                m_native.surfaceW = m_wlChild.w * m_wlChild.scale;
                m_native.surfaceH = m_wlChild.h * m_wlChild.scale;
                m_native.childW = m_native.surfaceW;
                m_native.childH = m_native.surfaceH;
                m_swapDirty = true;
            }
            SetExtra("gdk.toplevel_origin_global", ToplevelOriginGlobal(m_viewport->GetHandle()));
        }
        else
        {
            m_native = ProbeNativeWindow(m_viewport->GetHandle());
        }
        PublishShared(m_swapDirty);
        m_swapDirty = false;

        if (!m_anchorPlan.empty() && tMs >= m_anchorPlan.front().atMs)
        {
            auto label = std::move(m_anchorPlan.front().label);
            m_anchorPlan.pop_front();
            if (g_cfg.wantAnchor)
                PublishAnchor(std::move(label));
            else
                m_readouts.AddLog(std::format("anchor「{}」被 --no-anchor 跳过（未验到）", label));
        }

        DrainRenderOutputs();
        SettleSizeIfDue(tMs);

        if (tMs >= g_cfg.durationMs)
            Finish("duration");
    }

    /// 探原生窗口 → 建 Vulkan → 建 swapchain。Wayland 下合成器还没 configure 时 swapchain 建不起来，
    /// 这里按帧重试并记下耗时/尝试次数（「从 Show 到能建 swapchain 要多久」本身就是读数）。
    void TryBringUp(double tMs)
    {
        ++m_probeAttempts;
        if (m_probeAttempts > 900)
        {
            m_fatal = "900 次尝试后仍未建立 swapchain";
            Finish("bring-up-timeout");
            return;
        }

        if (!m_nativeProbed)
        {
            void* handle = m_viewport->GetHandle();
            if (g_cfg.subsurface)
            {
                std::string err;
                if (!CreateWlChildSurface(handle, m_wlChild, err))
                {
                    m_fatal = std::format("CreateWlChildSurface 失败: {}", err);
                    m_readouts.AddLog(m_fatal);
                    Finish("subsurface-create-failed");
                    return;
                }
                m_native = NativeWindowInfo{};
                m_native.backend = NativeBackend::Wayland;
                m_native.backendName = "wayland";
                m_native.displayClass = "GdkWaylandDisplay";
                m_native.wlDisplay = m_wlChild.display;
                m_native.wlSurface = m_wlChild.surface;
                m_native.scale = m_wlChild.scale;
                m_native.logicalW = m_wlChild.w;
                m_native.logicalH = m_wlChild.h;
                m_native.surfaceW = m_wlChild.w * m_wlChild.scale;
                m_native.surfaceH = m_wlChild.h * m_wlChild.scale;
                m_native.childX = 0;
                m_native.childY = 0;
                m_native.childW = m_native.surfaceW;
                m_native.childH = m_native.surfaceH;
                m_native.handleSource = "自建 wl_surface + wl_subsurface（父=顶层）";
                m_native.notes = m_wlChild.notes;
                m_native.childOwnsGdkWindow = false;
                m_nativeProbed = true;
                auto& ro = m_readouts;
                ro.gdkBackend = "wayland";
                ro.gdkDisplayClass = "GdkWaylandDisplay";
                ro.surfaceHandleSource = m_native.handleSource;
                ro.surfaceNotes = m_native.notes;
                ro.scale = m_native.scale;
                SetExtra("gdk.subsurface", "yes");
                SetExtra("gdk.subsurface_notes", m_native.notes);
                SetExtra("gdk.toplevel_origin_global", ToplevelOriginGlobal(handle));
                m_readouts.AddLog(std::format("子 surface 建好: {}", m_native.notes));
            }
            else
            {
                m_native = ProbeNativeWindow(handle);
            bool const usable = m_native.backend != NativeBackend::Unknown &&
                                (m_native.wlSurface != nullptr || m_native.xid != 0);
            if (!usable)
            {
                if (m_probeAttempts % 30 == 1)
                    m_readouts.AddLog(std::format("原生窗口还没 ready（#{}）: {}", m_probeAttempts, m_native.notes));
                return;
            }
            auto& ro = m_readouts;
            ro.gdkBackend = m_native.backendName;
            ro.gdkDisplayClass = m_native.displayClass;
            ro.surfaceHandleSource = m_native.handleSource;
            ro.surfaceNotes = m_native.notes;
            ro.scale = m_native.scale;
            SetExtra("gdk.viewport_has_own_gdk_window", m_native.childOwnsGdkWindow ? "yes" : "no");
            SetExtra("gdk.viewport_has_own_gdk_window.note", m_native.handleSource);
            SetExtra("gdk.child_window_type", m_native.childWindowType);
            SetExtra("gdk.toplevel_window_type", m_native.toplevelWindowType);
            SetExtra("gdk.wl_surface_child_ptr", std::format("{}", m_native.wlSurfaceChild));
            SetExtra("gdk.wl_surface_toplevel_ptr", std::format("{}", m_native.wlSurfaceToplevel));
            SetExtra("gdk.child_surface_is_toplevel_surface",
                     m_native.sameSurfaceAsToplevel ? "yes（同一个对象）" : "no");
            SetExtra("gdk.viewport_rect_in_surface_px", RectText());
            SetExtra("gdk.surface_window_px", std::format("{}x{}", m_native.surfaceW, m_native.surfaceH));
            SetExtra("gdk.suppress_child_redraw", TrySetAppPaintable(handle));
            m_nativeProbed = true;
            m_readouts.AddLog(std::format("probe backend={} class={} source={}", ro.gdkBackend, ro.gdkDisplayClass,
                                          ro.surfaceHandleSource));
            }

            m_vk.PreferMailbox(g_cfg.mailbox);
            std::string err;
            if (!m_vk.Init(m_native, m_native.scale, g_cfg.wantVvl, err))
            {
                m_fatal = std::format("Vulkan Init 失败: {}", err);
                m_readouts.AddLog(m_fatal);
                Finish("vk-init-failed");
                return;
            }
        }

        std::string err;
        // 兜底尺寸 = GTK 自己报的窗口像素尺寸；currentExtent 有效时驱动说了算。
        if (!m_vk.RecreateSwapchain(m_native.surfaceW, m_native.surfaceH, err))
        {
            if (m_probeAttempts % 30 == 1)
                m_readouts.AddLog(std::format("等 surface 可用（#{} @ {:.1f}ms）: {}", m_probeAttempts, tMs, err));
            return;
        }
        m_vkReady = true;
        m_renderStart = Clock::now();
        m_readouts.surfaceExtension = m_vk.Readings().surfaceExtension;
        SetExtra("vk.swapchain_ready_after_ms", std::format("{:.1f}", tMs));
        SetExtra("vk.swapchain_ready_attempts", std::to_string(m_probeAttempts));
        m_readouts.AddLog(std::format("swapchain 就绪 {}x{}（t={:.1f}ms 尝试 #{}）", m_vk.Readings().extent.w,
                                      m_vk.Readings().extent.h, tMs, m_probeAttempts));
        PublishShared(/*bumpSeq=*/false);
        StartPosterThread();
        if (g_cfg.enginePresent)
            m_render = std::jthread([this] { RenderLoop(); });
        m_cmdTimer->Start(g_cfg.cmdPeriodMs);
        BuildSchedule();
    }

    std::string RectText() const
    {
        return std::format("{}+{} {}x{}", m_native.childX, m_native.childY, m_native.childW, m_native.childH);
    }

    /// 视口矩形 = GUI 线程探到的原生值（不夹取；夹取在消费侧按它那侧的 extent 做）。
    RectPx ViewportRect() const
    {
        return RectPx{m_native.childX, m_native.childY, m_native.childW, m_native.childH};
    }

    /// 按给定 extent 夹取视口矩形（GUI-present 用本线程的 extent，engine-present 用渲染线程那份）。
    static RectPx ClampRect(RectPx r, uint32_t extW, uint32_t extH)
    {
        if (r.w == 0 || r.h == 0 || extW == 0 || extH == 0)
            return RectPx{0, 0, extW, extH};
        r.x = std::min(r.x, extW);
        r.y = std::min(r.y, extH);
        r.w = std::min(r.w, extW - r.x);
        r.h = std::min(r.h, extH - r.y);
        if (r.w == 0 || r.h == 0)
            return RectPx{0, 0, extW, extH};
        return r;
    }

    /// GUI → 渲染线程的唯一通道（GTK 调用只在 GUI 线程；渲染线程只吃这份快照）。
    void PublishShared(bool bumpSeq)
    {
        std::lock_guard lk(m_sharedMutex);
        m_shared.rect = ViewportRect();
        m_shared.surfaceW = m_native.surfaceW;
        m_shared.surfaceH = m_native.surfaceH;
        m_shared.triColor = m_triColor;
        m_shared.bgColor = m_bgColor;
        if (bumpSeq)
            ++m_shared.extentSeq;
    }

    /// 下一帧做读回锚点（渲染线程取走即清）。
    void PublishAnchor(std::string label)
    {
        std::lock_guard lk(m_sharedMutex);
        m_shared.anchorLabel = std::move(label);
    }

    /// GUI 线程可用的 extent：engine-present 模式下 m_vk 归渲染线程，GUI 只读排水后的值。
    std::pair<uint32_t, uint32_t> CurrentExtent() const
    {
        if (g_cfg.enginePresent)
            return {m_drainedExtentW, m_drainedExtentH};
        auto const e = m_vk.Readings().extent;
        return {e.w, e.h};
    }

    // ------------------------------------------------------------ 尺寸
    void OnSizeEvent(wxSizeEvent& e, bool fromFrame)
    {
        auto const sz = e.GetSize();
        ++m_sizeEvents;
        if (!fromFrame)
        {
            // 子控件（视口）自己的尺寸事件：只标脏，不当成「WM 给了我这个尺寸」的证据。
            ++m_childSizeEvents;
            m_swapDirty = true;
            m_readouts.AddLog(std::format("wxSIZE(子控件冒泡) #{} → {}x{} t={:.1f}ms", m_childSizeEvents,
                                          sz.GetWidth(), sz.GetHeight(), MsSince(m_t0, Clock::now())));
            return;
        }
        if (m_pendingSize.index != 0)
        {
            auto const cl = m_frame->GetClientSize();
            m_pendingSize.gotW = static_cast<uint32_t>(cl.GetWidth());
            m_pendingSize.gotH = static_cast<uint32_t>(cl.GetHeight());
            m_pendingSize.note += std::format(" | wxSIZE#{} 距请求 {:.0f}ms 客户区={}x{}", m_sizeEvents,
                                              MsSince(m_lastReqAt, Clock::now()), cl.GetWidth(), cl.GetHeight());
        }
        m_swapDirty = true;
        Relayout(); // 客户区变了就重排视口（否则子窗口停在旧尺寸，resize 判据是假的）
        m_readouts.AddLog(std::format("wxSIZE #{} → 窗口 {}x{} 客户区 {}x{} 视口={} t={:.1f}ms", m_sizeEvents,
                                      sz.GetWidth(), sz.GetHeight(), m_frame->GetClientSize().GetWidth(),
                                      m_frame->GetClientSize().GetHeight(), RectText(),
                                      MsSince(m_t0, Clock::now())));
    }

    void MarkStall() { m_lastStallAt = Clock::now(); }

    void RebuildSwapchain(char const* why)
    {
        m_swapDirty = false;
        if (!m_vkReady)
            return;
        MarkStall(); // 里面有 vkDeviceWaitIdle：这段时间 GUI 线程不派发事件

        auto const before = m_vk.Creations();
        std::string err;
        if (!m_vk.RecreateSwapchain(m_native.surfaceW, m_native.surfaceH, err))
        {
            m_readouts.AddLog(std::format("重建 swapchain 失败 ({}): {}", why, err));
            ++m_rebuildFails;
            if (m_pendingSize.index != 0)
                m_pendingSize.note += std::format(" | 重建失败({}): {}", why, err);
            return;
        }
        m_readouts.swapchainRecreations = m_vk.Creations() - 1; // 首次不算重建
        if (m_pendingSize.index != 0)
        {
            m_pendingSize.recreated = m_vk.Creations() > before;
            m_pendingSize.gotSurfaceW = m_native.surfaceW;
            m_pendingSize.gotSurfaceH = m_native.surfaceH;
            m_pendingSize.extentW = m_vk.Readings().extent.w;
            m_pendingSize.extentH = m_vk.Readings().extent.h;
        }
        if (auto txt = RectText(); txt != m_lastRectText)
        {
            m_lastRectText = txt;
            SetExtra("gdk.viewport_rect_in_surface_px.current", txt);
        }
        m_readouts.AddLog(std::format("swapchain 重建完成 ({}) extent={}x{} 视口={}", why, m_vk.Readings().extent.w,
                                      m_vk.Readings().extent.h, RectText()));
    }

    /// 请求过尺寸就一定要有一行读数——**包括尺寸根本没变的情况**（extent 未变 + 原因），
    /// 否则「WM 不理会程序化改尺寸」这种结论会在表里凭空消失（实测就假绿过一次）。
    void SettleSizeIfDue(double tMs)
    {
        if (m_pendingSize.index == 0 || tMs - m_pendingSize.tMs < kSettleMs)
            return;
        auto sr = std::exchange(m_pendingSize, SizeReading{});
        if (g_cfg.enginePresent)
            sr.recreated = std::exchange(m_engineExtentChanged, false);
        if (sr.extentW == 0)
        {
            auto const [ew, eh] = CurrentExtent();
            sr.gotSurfaceW = m_native.surfaceW;
            sr.gotSurfaceH = m_native.surfaceH;
            sr.extentW = ew;
            sr.extentH = eh;
            sr.note += " | 期间没发生重建（尺寸请求未生效或被夹回原值）";
        }
        auto const v = TakeVvlSnapshot();
        sr.vvlErrorsAfter = v.errors;
        sr.vvlWarningsAfter = v.warnings;
        m_readouts.sizes.push_back(sr);
    }

    /// 只改视口控件的尺寸（顶层不变）：真实编辑器里这就是「拖分割条」，也是唯一决定
    /// swapchain extent 的东西 ⟹ resize 判据落在它身上。
    /// 直接改承载 surface 的子窗口尺寸（像素 = 逻辑 × scale）。
    void RequestChildResize(int wLogical, int hLogical)
    {
        SizeReading sr;
        sr.index = static_cast<int>(m_readouts.sizes.size()) + 1;
        sr.tMs = MsSince(m_t0, Clock::now());
        sr.reqW = static_cast<uint32_t>(wLogical);
        sr.reqH = static_cast<uint32_t>(hLogical);
        sr.note = "gdk_window_resize 直接改视口子窗口";
        m_pendingSize = sr;
        m_readouts.AddLog(std::format("请求子窗口 {}x{} t={:.1f}ms → {}", wLogical, hLogical, sr.tMs,
                                      ResizeWidgetWindow(m_viewport->GetHandle(),
                                                         static_cast<uint32_t>(wLogical) * m_native.scale,
                                                         static_cast<uint32_t>(hLogical) * m_native.scale)));
        m_swapDirty = true;
    }

    /// 用 GDK 请求顶层尺寸（真实 WM 路径）。视口矩形/surface/extent 三层都记进同一行，
    /// 这样「尺寸有没有真的变」是量出来的，不是从请求值推的。
    void RequestGdkResize(int w, int h, char const* note)
    {
        SizeReading sr;
        sr.index = static_cast<int>(m_readouts.sizes.size()) + 1;
        sr.tMs = MsSince(m_t0, Clock::now());
        sr.reqW = static_cast<uint32_t>(w);
        sr.reqH = static_cast<uint32_t>(h);
        sr.note = std::format("{} | {}", note, ResizeToplevel(m_viewport->GetHandle(), w, h));
        m_pendingSize = sr;
        m_swapDirty = true;
        m_readouts.AddLog(std::format("gtk_window_resize {}x{} t={:.1f}ms → 顶层 {}", w, h, sr.tMs,
                                      ToplevelGeometry(m_viewport->GetHandle())));
    }

    void RequestViewportResize(int w, int h)
    {
        SizeReading sr;
        sr.index = static_cast<int>(m_readouts.sizes.size()) + 1;
        sr.tMs = MsSince(m_t0, Clock::now());
        sr.reqW = static_cast<uint32_t>(w);
        sr.reqH = static_cast<uint32_t>(h);
        sr.note = "改视口尺寸（经相邻控件 + Layout）";
        m_viewportWantW = w;
        m_viewportWantH = h;
        Relayout();
        auto const vp = m_viewport->GetSize();
        sr.gotW = static_cast<uint32_t>(vp.GetWidth());
        sr.gotH = static_cast<uint32_t>(vp.GetHeight());
        m_pendingSize = sr;
        m_swapDirty = true;
        m_readouts.AddLog(std::format("请求视口 {}x{} t={:.1f}ms（顶层不变）→ wx 给的 {}x{} 原生 {}", w, h, sr.tMs,
                                      vp.GetWidth(), vp.GetHeight(), RectText()));
    }

    /// 改顶层窗口尺寸：能否如愿由 WM/合成器定，作为附带读数保留。
    void RequestToplevelResize(int w, int h)
    {
        m_lastReqW = w;
        m_lastReqH = h;
        m_lastReqAt = Clock::now();
        SizeReading sr;
        sr.index = static_cast<int>(m_readouts.sizes.size()) + 1;
        sr.tMs = MsSince(m_t0, Clock::now());
        sr.reqW = static_cast<uint32_t>(w);
        sr.reqH = static_cast<uint32_t>(h);
        sr.note = "wx SetClientSize（实测在本环境会把尺寸累加，见 REPORT §坑）";
        m_pendingSize = sr;
        m_readouts.AddLog(std::format("wx SetClientSize {}x{} t={:.1f}ms → 之前 {} / 之后 {}", w, h, sr.tMs,
                                      ToplevelGeometry(m_viewport->GetHandle()),
                                      (m_frame->SetClientSize(w, h), ToplevelGeometry(m_viewport->GetHandle()))));
    }

    // ------------------------------------------------------------ 锚点
    void RecordAnchor(ReadbackResult rb, std::string label, double tMs)
    {
        AnchorReading a;
        a.index = static_cast<int>(m_readouts.anchors.size()) + 1;
        a.tMs = tMs;
        a.label = std::move(label);
        a.rectW = rb.rectW;
        a.rectH = rb.rectH;
        a.triPixels = rb.triPixels;
        a.bgPixels = rb.bgPixels;
        a.otherPixels = rb.otherPixels;
        a.expectedTriPixels = (static_cast<uint64_t>(rb.rectW) * rb.rectH) / 8u; // 顶点表见 shaders/tri.vert
        a.triColor = std::format("{} = mem[{},{},{},{}]", ColorName(m_triColor), rb.expectedTri[0], rb.expectedTri[1],
                                 rb.expectedTri[2], rb.expectedTri[3]);
        a.bgColor = std::format("{} = mem[{},{},{},{}]", ColorName(m_bgColor), rb.expectedBg[0], rb.expectedBg[1],
                                rb.expectedBg[2], rb.expectedBg[3]);
        a.colorAsExpected = rb.ok && rb.triPixels > 0 && rb.bgPixels > 0;

        auto const area = static_cast<uint64_t>(rb.rectW) * rb.rectH;
        auto const slack = area / 100 + 64; // 容差：面积 1% + 64 像素（硬边界的取整）
        auto const lo = a.expectedTriPixels > slack ? a.expectedTriPixels - slack : 0u;
        a.ok = rb.ok && rb.otherPixels == 0 && rb.triPixels + rb.bgPixels == area && rb.triPixels >= lo &&
               rb.triPixels <= a.expectedTriPixels + slack;
        a.failReason = rb.failReason;
        if (!a.ok && a.failReason.empty())
            a.failReason = std::format("计数与闭式期望不符：tri={} 期望={} 容差={} other={} tri+bg={}/{}", rb.triPixels,
                                       a.expectedTriPixels, slack, rb.otherPixels, rb.triPixels + rb.bgPixels, area);

        m_readouts.anchors.push_back(a);
        m_readouts.AddLog(std::format("anchor#{} 「{}」 rect={}x{} tri={} (期望 {}) bg={} other={} 色={}", a.index,
                                      a.label, a.rectW, a.rectH, a.triPixels, a.expectedTriPixels, a.bgPixels,
                                      a.otherPixels, ColorName(m_triColor)));
    }

    // ------------------------------------------------------------ 双线程
    void StartPosterThread() { m_poster = std::jthread([this] { PosterLoop(); }); }

    /// 「引擎」线程：~1kHz 往 GUI 塞事件（引擎→界面）。
    /// 尾事件只有在 GUI 真处理到时才置位 ⟹ posted/handled 的收口不靠 sleep 猜。
    void PosterLoop()
    {
        auto const end = Clock::now() + std::chrono::milliseconds(g_cfg.postMs);
        auto next = Clock::now();
        while (Clock::now() < end)
        {
            auto const t0 = Clock::now();
            auto* ev = new wxThreadEvent(wxEVT_THREAD, kIdLatency);
            ev->SetPayload<Clock::time_point>(t0);
            ++m_readouts.eventsPosted;
            // wxQueueEvent 返回 void 并接管事件所有权（handler 为空时会直接 delete 事件）。
            // 事件到底有没有被 GUI 处理，用 handled 计数 + 尾哨兵判，不靠返回值猜。
            wxQueueEvent(m_viewport, ev);
            next += std::chrono::microseconds(g_cfg.postPeriodUs);
            std::this_thread::sleep_until(next);
        }
        ++m_readouts.eventsPosted;
        wxQueueEvent(m_viewport, new wxThreadEvent(wxEVT_THREAD, kIdLatencyLast));
    }

    /// 引擎线程：真实架构的渲染循环（独立于 GUI 线程；present 阻塞不拖事件处理）。
    void RenderLoop()
    {
        uint32_t seenSeq = 0; // 首个 swapchain 已由 GUI 线程建好（seq=0 ⟹ 不重复建）
        auto next = Clock::now();
        while (!m_renderStop.load(std::memory_order_relaxed))
        {
            RectPx rect;
            uint32_t surfW = 0, surfH = 0;
            std::array<float, 3> tri, bg;
            std::string anchorLabel;
            uint32_t seq = 0;
            {
                std::lock_guard lk(m_sharedMutex);
                rect = m_shared.rect;
                surfW = m_shared.surfaceW;
                surfH = m_shared.surfaceH;
                tri = m_shared.triColor;
                bg = m_shared.bgColor;
                seq = m_shared.extentSeq;
                anchorLabel.swap(m_shared.anchorLabel);
            }

            if (seq != seenSeq)
            {
                seenSeq = seq;
                std::string err;
                if (!m_vk.RecreateSwapchain(surfW, surfH, err))
                {
                    std::lock_guard lk(m_sharedMutex);
                    if (m_shared.logs.size() < 400)
                        m_shared.logs.push_back(std::format("渲染线程重建 swapchain 失败: {}", err));
                    std::this_thread::sleep_for(std::chrono::milliseconds(32));
                    continue;
                }
                std::lock_guard lk(m_sharedMutex);
                m_shared.extentW = m_vk.Readings().extent.w;
                m_shared.extentH = m_vk.Readings().extent.h;
                m_shared.logs.push_back(
                    std::format("渲染线程重建 swapchain extent={}x{}", m_shared.extentW, m_shared.extentH));
            }

            SpikeVk::DrawArgs args;
            args.viewport = ClampRect(rect, m_vk.Readings().extent.w, m_vk.Readings().extent.h);
            args.triColor = tri;
            args.bgColor = bg;
            args.readback = !anchorLabel.empty();

            auto const drawBeg = Clock::now();
            std::string err;
            ReadbackResult rb;
            bool const ok = m_vk.Draw(args, args.readback ? &rb : nullptr, err);
            auto const drawMs = MsSince(drawBeg, Clock::now());
            {
                std::lock_guard lk(m_sharedMutex);
                m_shared.cpuMsInDraw += drawMs;
                ++m_shared.drawCalls;
            }
            if (!ok)
            {
                ++m_renderDrawFails;
                if (m_vk.NeedsRecreate() || err.find("OUT_OF_DATE") != std::string::npos)
                {
                    std::lock_guard lk(m_sharedMutex);
                    ++m_shared.extentSeq; // 下一轮 seq != seenSeq ⟹ 自己重建
                    continue;
                }
                std::lock_guard lk(m_sharedMutex);
                if (m_shared.logs.size() < 400)
                    m_shared.logs.push_back(std::format("渲染线程 draw 失败: {}", err));
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
                continue;
            }
            ++m_renderFrames;
            {
                std::lock_guard lk(m_sharedMutex);
                auto const ms = MsSince(m_renderStart, Clock::now());
                if (m_shared.firstPresentMs < 0.0)
                    m_shared.firstPresentMs = ms;
                m_shared.lastPresentMs = ms;
                if (args.readback)
                    m_shared.doneAnchors.push_back(PendingAnchor{rb, std::move(anchorLabel), ms});
            }
            next += std::chrono::milliseconds(16);
            std::this_thread::sleep_until(next);
        }
    }

    /// 渲染线程产物排水（只在 GUI 线程调）：锚点/日志/fps/extent 搬进读数表。
    void DrainRenderOutputs()
    {
        std::lock_guard lk(m_sharedMutex);
        for (auto& p : m_shared.doneAnchors)
            RecordAnchor(p.rb, std::move(p.label), p.tMs);
        m_shared.doneAnchors.clear();
        for (auto& l : m_shared.logs)
            m_readouts.AddLog(std::move(l));
        m_shared.logs.clear();
        m_readouts.framesPresented = m_renderFrames.load();
        bool const extentChanged =
            (m_drainedExtentW != 0 && m_shared.extentW != m_drainedExtentW) ||
            (m_drainedExtentH != 0 && m_shared.extentH != m_drainedExtentH);
        if (extentChanged)
            m_engineExtentChanged = true; // 渲染线程重建过 swapchain（尺寸表据此填「重建」列）
        m_drainedExtentW = m_shared.extentW;
        m_drainedExtentH = m_shared.extentH;
        m_cpuMsInDraw = m_shared.cpuMsInDraw;
        m_drawCalls = m_shared.drawCalls;
        if (m_shared.firstPresentMs >= 0.0)
        {
            m_presentSpanMs = m_shared.lastPresentMs - m_shared.firstPresentMs;
            m_havePresentSpan = true;
        }
    }

    void OnLatencyEvent(wxThreadEvent& e)
    {
        auto const t0 = e.GetPayload<Clock::time_point>();
        auto const now = Clock::now();
        ++m_readouts.eventsHandled;
        auto const us = std::chrono::duration<double, std::micro>(now - t0).count();
        m_readouts.latenciesUs.push_back(us);

        // 分组：「刚做过 waitIdle 类操作（重建 swapchain / 读回等 fence）之后 300ms」算 stalled。
        // 分两组才能把「wxQueueEvent 本身多快」与「GUI 线程被 GPU 同步卡住的代价」分开。
        auto const sinceStall = MsSince(m_lastStallAt, now);
        if (m_lastStallAt != Clock::time_point{} && sinceStall < kStallWindowMs)
            m_readouts.latenciesStalledUs.push_back(us);
        else
            m_readouts.latenciesQuietUs.push_back(us);

        auto const sec = static_cast<int>(MsSince(m_renderStart, t0) / 1000.0);
        if (sec >= 0 && sec < kLatencySeconds)
            m_latencyPerSec[static_cast<size_t>(sec)].push_back(us);
    }

    void ProduceCommands()
    {
        auto const tMs = MsSince(m_renderStart, Clock::now());
        if (tMs > g_cfg.cmdDurationMs)
        {
            m_cmdTimer->Stop();
            return;
        }
        std::lock_guard lk(m_cmdMutex);
        m_cmds.push_back([this] { ++m_cmdApplied; }); // 空命令：只验「一条都不丢」
        ++m_readouts.cmdsProduced;
    }

    void DrainCommands()
    {
        std::deque<std::function<void()>> batch;
        {
            std::lock_guard lk(m_cmdMutex);
            batch.swap(m_cmds);
        }
        for (auto& fn : batch)
            fn();
        m_readouts.cmdsExecuted += batch.size();
    }

    // ------------------------------------------------------------ 调度表
    void BuildSchedule()
    {
        m_anchorPlan.push_back({600.0, "baseline-green"});
        if (g_cfg.subsurface)
        {
            // 自建 subsurface：resize 走容器布局（改相邻控件最小尺寸 + Layout），
            // 不碰 WM/合成器——视口尺寸由 wx 自己的布局决定。
            m_schedule = {
                {1000.0, [this] { EnqueueColorCmd({1.0f, 0.0f, 1.0f}); }},
                {2200.0, [this] { EnqueueAnchor("after-color-cmd-magenta"); }},
                {3600.0, [this] { EnqueueAnchor("steady-state"); }},
                {4600.0, [this] { RequestViewportResize(600, 400); }},
                {5400.0, [this] { EnqueueAnchor("after-resize-shrink"); }},
                {6400.0, [this] { RequestViewportResize(900, 610); }},
                {7300.0, [this] { EnqueueAnchor("after-resize-grow"); }},
                {8500.0, [this] { RequestViewportResize(700, 500); }},
                {9300.0, [this] { EnqueueAnchor("after-resize-third"); }},
                {9400.0, [this] { EnqueueAnchor("final"); }},
            };
            return;
        }
        // 顺序有讲究：Wayland 上的 resize 很可能把连接打死（见 REPORT），所以放后面，
        // 先让「事件延迟 / 命令队列 / 锚点」这些读数拿到手。
        m_schedule = {
            {1000.0, [this] { EnqueueColorCmd({1.0f, 0.0f, 1.0f}); }}, // 界面→引擎：改色（绿→洋红）
            {2200.0, [this] { EnqueueAnchor("after-color-cmd-magenta"); }},
            {3600.0, [this] { EnqueueAnchor("steady-state"); }},
            {4600.0, [this] { RequestGdkResize(g_cfg.clientW - 300, g_cfg.clientH - 200, "改小"); }},
            {5400.0, [this] { EnqueueAnchor("after-resize-shrink"); }},
            // 顶层改了但子窗口没跟上（见 REPORT §坑）⟹ 这一步直接改承载 surface 的子窗口，
            // 才能真的让 surface 变脏、逼出 swapchain 重建。
            {5900.0, [this] { RequestChildResize(g_cfg.clientW - 300, g_cfg.clientH - 250); }},
            {6700.0, [this] { EnqueueAnchor("after-child-resize"); }},
            {7300.0, [this] { RequestGdkResize(g_cfg.clientW + 200, g_cfg.clientH + 140, "改大"); }},
            {7900.0, [this] { EnqueueAnchor("after-resize-grow"); }},
            {8500.0, [this] { RequestToplevelResize(g_cfg.clientW, g_cfg.clientH); }},
            {9200.0, [this] { EnqueueAnchor("after-wx-setclientsize"); }},
            {9300.0, [this] { EnqueueAnchor("final"); }},
        };
    }

    void RunSchedule(double tMs)
    {
        for (auto& s : m_schedule)
        {
            if (!s.done && tMs >= s.atMs)
            {
                s.done = true;
                s.fn();
            }
        }
    }

    void EnqueueAnchor(std::string label)
    {
        m_anchorPlan.push_back({MsSince(m_renderStart, Clock::now()), std::move(label)});
    }

    /// 改色必须走命令队列（不是直接赋值）：锚点数到新颜色 = 「命令在帧边界真的被执行」的端到端证据。
    void EnqueueColorCmd(std::array<float, 3> c)
    {
        std::lock_guard lk(m_cmdMutex);
        ++m_readouts.cmdsProduced;
        m_cmds.push_back([this, c] {
            m_triColor = c;
            ++m_cmdApplied;
        });
    }

    // ------------------------------------------------------------ 收尾
    void Finish(char const* reason)
    {
        if (m_finished)
            return;
        m_finished = true;

        if (m_renderTimer)
            m_renderTimer->Stop();
        if (m_cmdTimer)
            m_cmdTimer->Stop();
        m_renderStop.store(true, std::memory_order_relaxed);
        if (m_render.joinable())
            m_render.join();
        if (m_poster.joinable())
            m_poster.join();
        if (g_cfg.enginePresent)
            DrainRenderOutputs(); // 收走渲染线程最后一批锚点/日志
        DrainCommands();          // 最后一轮：入队数应等于执行数

        if (m_pendingSize.index != 0)
        {
            m_pendingSize.tMs = 0.0; // 强制收口
            SettleSizeIfDue(kSettleMs * 10.0);
        }

        CollectVvl();
        if (g_cfg.enginePresent && m_havePresentSpan)
            m_readouts.runMs = m_presentSpanMs;
        else
            m_readouts.runMs = m_firstPresent != Clock::time_point{} ? MsSince(m_firstPresent, m_lastPresent)
                                                                     : MsSince(m_t0, Clock::now());
        m_readouts.AddLog(std::format("finish reason={} frames={} swapchain创建={} draw失败={} 重建失败={} wxSIZE={} "
                                      "paint={} 尾事件={}",
                                      reason, m_readouts.framesPresented, m_vk.Creations(), m_drawFails,
                                      m_rebuildFails, m_sizeEvents, m_readouts.paintEvents,
                                      m_engineDone.load() ? "收到" : "没收到"));
        // 对账口径：posted == handled + 哨兵数。不平就单独出声，别混进「lost」这种笼统列。
        auto const expect = m_readouts.eventsHandled + m_readouts.eventsSentinelReceived;
        if (expect != m_readouts.eventsPosted)
            m_readouts.AddLog(std::format("事件对账不平 posted={} handled={}+哨兵{}（差 {}）",
                                          m_readouts.eventsPosted, m_readouts.eventsHandled,
                                          m_readouts.eventsSentinelReceived, m_readouts.eventsPosted - expect));

        m_vk.Shutdown(); // 必须在 GdkWindow 销毁之前
        DestroyWlChildSurface(m_wlChild); // VkSurface 已销毁，再销毁自建 wl_surface
        WriteReadouts();
        bool anchorFailed = !m_readouts.anchors.empty() &&
                            std::ranges::any_of(m_readouts.anchors, [](auto const& a) { return !a.ok; });
        if (!m_fatal.empty() || anchorFailed)
            g_exitCode = 2;
        if (m_frame)
            m_frame->Destroy();
    }

    void CollectVvl()
    {
        auto const v = TakeVvlSnapshot();
        m_readouts.vvlErrors = v.errors;
        m_readouts.vvlWarnings = v.warnings;
        m_readouts.vvlInfos = v.infos;
    }

    void WriteReadouts()
    {
        auto& ro = m_readouts;
        for (size_t sec = 0; sec < m_latencyPerSec.size(); ++sec)
        {
            auto& v = m_latencyPerSec[sec];
            if (v.empty())
                continue;
            SetExtra(std::format("latency.sec{:02d}_n", sec), std::to_string(v.size()));
            SetExtra(std::format("latency.sec{:02d}_p50_us", sec), std::format("{:.1f}", Percentile(v, 0.5)));
            SetExtra(std::format("latency.sec{:02d}_max_us", sec), std::format("{:.1f}", Percentile(v, 1.0)));
        }
        auto const drawFails = g_cfg.enginePresent ? m_renderDrawFails.load() : m_drawFails;
        ro.extra.emplace_back("render.draw_fails", std::to_string(drawFails));
        ro.extra.emplace_back("render.rebuild_fails", std::to_string(m_rebuildFails));
        ro.extra.emplace_back("render.size_events", std::to_string(m_sizeEvents));
        ro.extra.emplace_back("render.size_events_from_child_bubbleup", std::to_string(m_childSizeEvents));
        ro.extra.emplace_back("commands.applied_total", std::to_string(m_cmdApplied));
        ro.extra.emplace_back("events.tail_sentinel", m_engineDone.load() ? "收到" : "没收到");
        ro.extra.emplace_back("threads.model",
                              g_cfg.enginePresent
                                  ? "GUI=wx 主循环 + wxTimer(16ms) drain 命令; 引擎线程=独立渲染+present; "
                                    "投递线程=std::jthread ~1kHz wxQueueEvent; 命令生产者=GUI wxTimer(20ms)"
                                  : "GUI=wxTimer(16ms)当帧边界+drain+渲染+present; 投递线程=std::jthread ~1kHz "
                                    "wxQueueEvent; 命令生产者=GUI wxTimer(20ms)");
        ro.extra.emplace_back("threads.present_on_engine_thread", g_cfg.enginePresent ? "yes" : "no（GUI 线程）");
        ro.extra.emplace_back("render.draw_calls", std::to_string(m_drawCalls));
        ro.extra.emplace_back("render.cpu_ms_inside_draw", std::format("{:.1f}", m_cpuMsInDraw));
        ro.extra.emplace_back(
            "render.cpu_ms_inside_draw_per_frame_us",
            m_readouts.framesPresented > 0
                ? std::format("{:.1f}", m_cpuMsInDraw * 1000.0 / static_cast<double>(m_readouts.framesPresented))
                : std::string{"n/a"});

        auto const& vr = m_vk.Readings();
        ro.surfaceExtension = vr.surfaceExtension;
        ro.surfaceFormat = vr.surfaceFormat;
        ro.deviceName = vr.deviceName;
        ro.deviceType = vr.deviceType;
        ro.deviceApiVersion = vr.deviceApiVersion;
        ro.driverName = vr.driverName;
        ro.presentMode = vr.presentMode;
        ro.validationEnabled = vr.validationEnabled;
        ro.extra.emplace_back("vk.swapchain_extent_px", std::format("{}x{}", vr.extent.w, vr.extent.h));
        ro.extra.emplace_back("vk.swapchain_images", std::to_string(vr.imageCount));
        ro.extra.emplace_back("vk.surface_format_why", vr.surfaceFormatWhy);
        ro.extra.emplace_back("vk.surface_capabilities", vr.surfaceExtentRaw);
        ro.extra.emplace_back("vk.extent_source", vr.extentSource);
        ro.extra.emplace_back("vk.pre_transform", vr.preTransform);
        ro.extra.emplace_back("vk.composite_alpha", vr.compositeAlpha);
        ro.extra.emplace_back("vk.anchor_byte_exact", vr.anchorFormatByteExact ? "yes" : "NO");
        ro.extra.emplace_back("vk.validation_layer", vr.validationLayerUsed);
        ro.extra.emplace_back("vk.swapchain_creations_total", std::to_string(m_vk.Creations()));
        for (size_t i = 0; i < vr.candidateDevices.size(); ++i)
            ro.extra.emplace_back(std::format("vk.physdev[{}]", i), vr.candidateDevices[i]);
        if (!m_fatal.empty())
            ro.extra.emplace_back("FATAL", m_fatal);

        ro.Dump("spike[" + g_cfg.tag + "]", g_cfg.reportPath);
        std::fflush(stdout);
    }

    // ------------------------------------------------------------ 状态
    wxFrame* m_frame = nullptr;
    wxWindow* m_viewport = nullptr;
    wxWindow* m_chrome = nullptr;
    std::unique_ptr<FnTimer> m_renderTimer;
    std::unique_ptr<FnTimer> m_cmdTimer;

    SpikeVk m_vk;
    NativeWindowInfo m_native;
    WlChildSurface m_wlChild;
    bool m_nativeProbed = false;
    bool m_vkReady = false;
    bool m_swapDirty = false;
    uint32_t m_probeAttempts = 0;
    uint32_t m_drawFails = 0;
    uint32_t m_rebuildFails = 0;
    uint32_t m_sizeEvents = 0;
    uint32_t m_childSizeEvents = 0; ///< 其中「子控件冒泡上来的」有几条
    int m_lastReqW = 0, m_lastReqH = 0;
    int m_viewportWantW = 0, m_viewportWantH = 0; ///< 视口期望尺寸（拖分割条的模拟）
    std::string m_lastRectText;
    Clock::time_point m_lastReqAt{};

    std::array<float, 3> m_triColor{0.0f, 1.0f, 0.0f}; // 纯原色 ⟹ 读回逐字节可比
    std::array<float, 3> m_bgColor{0.0f, 0.0f, 1.0f};

    std::mutex m_cmdMutex;
    std::deque<std::function<void()>> m_cmds;
    uint64_t m_cmdApplied = 0;

    std::jthread m_poster;                       ///< 引擎→界面：1kHz wxQueueEvent
    std::jthread m_render;                       ///< 引擎线程的渲染循环（仅 engine-present 模式）
    std::atomic<bool> m_engineDone{false};
    std::atomic<bool> m_renderStop{false};
    std::atomic<uint64_t> m_renderFrames{0};
    std::atomic<uint64_t> m_renderDrawFails{0};
    uint32_t m_drainedExtentW = 0, m_drainedExtentH = 0;
    bool m_engineExtentChanged = false;
    double m_cpuMsInDraw = 0.0;
    uint64_t m_drawCalls = 0;
    double m_presentSpanMs = 0.0;
    bool m_havePresentSpan = false;

    /// GUI 线程与渲染线程之间唯一的通道（GUI 探 GTK、渲染线程只吃这份快照）。
    /// GTK 调用不是线程安全的 ⟹ 探测必须留在 GUI 线程，渲染线程不碰 GtkWidget。
    struct PendingAnchor
    {
        ReadbackResult rb;
        std::string label;
        double tMs = 0.0;
    };
    struct Shared
    {
        RectPx rect;            ///< 视口在 surface 内的像素矩形
        uint32_t surfaceW = 0;  ///< 承载 surface 的窗口像素尺寸（extent 兜底）
        uint32_t surfaceH = 0;
        uint32_t extentSeq = 0; ///< 变了 ⟹ 渲染线程要重建 swapchain
        std::array<float, 3> triColor{0.0f, 1.0f, 0.0f};
        std::array<float, 3> bgColor{0.0f, 0.0f, 1.0f};
        std::string anchorLabel; ///< 非空 ⟹ 下一帧做读回锚点
        // 渲染线程回填
        uint32_t extentW = 0, extentH = 0;
        double firstPresentMs = -1.0;
        double lastPresentMs = -1.0;
        double cpuMsInDraw = 0.0;
        uint64_t drawCalls = 0;
        std::deque<PendingAnchor> doneAnchors;
        std::deque<std::string> logs;
    };
    std::mutex m_sharedMutex;
    Shared m_shared;

    Clock::time_point m_t0{};
    Clock::time_point m_renderStart{};
    Clock::time_point m_firstPresent{};
    Clock::time_point m_lastPresent{};
    Clock::time_point m_lastStallAt{};

    static constexpr int kLatencySeconds = 20;
    std::array<std::vector<double>, kLatencySeconds> m_latencyPerSec;

    struct ScheduleItem
    {
        double atMs;
        std::function<void()> fn;
        bool done = false;
    };
    struct AnchorPlanItem
    {
        double atMs;
        std::string label;
    };
    std::vector<ScheduleItem> m_schedule;
    std::deque<AnchorPlanItem> m_anchorPlan;
    SizeReading m_pendingSize;

    Readouts m_readouts;
    bool m_finished = false;
    bool m_dumped = false;
    std::string m_fatal;
};

} // namespace spike

// 不用 wxIMPLEMENT_APP（那是宏）：显式 SetInstance + wxEntry。
int main(int argc, char** argv)
{
    spike::g_cfg.reportPath = "REPORT.md";
    for (int i = 1; i < argc; ++i)
    {
        std::string_view a{argv[i]};
        auto const opt = [&](std::string_view name) -> std::optional<std::string_view> {
            if (!a.starts_with(name))
                return std::nullopt;
            return a.substr(name.size());
        };
        auto const flag = [&](std::string_view name) { return a == name; };
        if (auto v = opt("--report="))
            spike::g_cfg.reportPath = std::string{*v};
        else if (auto v = opt("--tag="))
            spike::g_cfg.tag = std::string{*v};
        else if (auto v = opt("--duration-ms="))
            spike::g_cfg.durationMs = std::stoi(std::string{*v});
        else if (auto v = opt("--post-ms="))
            spike::g_cfg.postMs = std::stoi(std::string{*v});
        else if (auto v = opt("--cmd-ms="))
            spike::g_cfg.cmdDurationMs = std::stoi(std::string{*v});
        else if (flag("--no-anchor"))
            spike::g_cfg.wantAnchor = false;
        else if (flag("--no-chrome"))
            spike::g_cfg.chrome = false;
        else if (flag("--subsurface"))
            spike::g_cfg.subsurface = true;
        else if (flag("--no-vvl"))
            spike::g_cfg.wantVvl = false;
        else if (auto v = opt("--threads="))
            spike::g_cfg.enginePresent = (*v != "gui-present");
        else if (auto v = opt("--present="))
            spike::g_cfg.mailbox = (*v != "fifo");
        else
            std::fprintf(stderr, "SPIKE_WARN 未知参数（已忽略）: %.*s\n", int(a.size()), a.data());
    }

    std::printf("SPIKE tag=%s\nSPIKE report_path=%s\nSPIKE pid=%d\n", spike::g_cfg.tag.c_str(),
                spike::g_cfg.reportPath.c_str(), int(::getpid()));
    std::fflush(stdout);

    // wx 的主循环会自己解析 argv，且不认得的 -x 参数会直接报错退出。
    // 上面这些是 spike 的，全部摘掉，只留 argv[0]。
    std::vector<char*> kept{argv[0], nullptr};
    int keptArgc = 1;

    wxApp::SetInstance(new spike::SpikeApp());
    int const rc = wxEntry(keptArgc, kept.data());
    std::printf("SPIKE wxEntry_returned=%d final_exit=%d\n", rc, spike::g_exitCode);
    std::fflush(stdout);
    return spike::g_exitCode != 0 ? spike::g_exitCode : (rc < 0 ? 1 : 0);
}
