// 读数收集与落盘 —— spike 的唯一「产物出口」。
//
// 为什么单独一个文件（职责边界 = 只吃数据、只出文本，不碰渲染也不碰 GUI）：
// 所有判据的落盘格式（stdout 的 `SPIKE key=value` 行 + Markdown 表）必须与渲染代码无关，
// 否则「这个数到底是跑出来的还是推出来的」没法独立复核。
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace spike
{

/// 一次「读回锚点」的原始统计：present 前把视口那块图像拷回 CPU 侧数出来的。
struct AnchorReading
{
    int index = 0;
    double tMs = 0.0;
    std::string label;              ///< "baseline" / "after-color-cmd" / …
    uint32_t rectW = 0, rectH = 0;  ///< 读回矩形（视口在 surface 内的像素矩形）
    uint64_t triPixels = 0;
    uint64_t bgPixels = 0;
    uint64_t otherPixels = 0;       ///< 无 MSAA、无混合 ⟹ 期望恰好 0
    uint64_t expectedTriPixels = 0; ///< 闭式期望 = rectW*rectH/8
    std::string triColor;           ///< 逐字节判定的期望值（内存序），形如 mem[0,255,0,255]
    std::string bgColor;
    bool colorAsExpected = false;   ///< 三角形与背景都真的数到了（>0）
    bool ok = false;
    std::string failReason;         ///< 「未验到」时写清为什么，不许留空
};

/// 一次尺寸变化的原始读数。Wayland 下「请求的尺寸」只是请求，
/// 合成器可以给出别的值 —— 所以这里三列都要报：请求 / wx 实际 / surface 实际。
struct SizeReading
{
    int index = 0;
    double tMs = 0.0;
    uint32_t reqW = 0, reqH = 0;         ///< 程序请求的 client 尺寸（逻辑像素）
    uint32_t gotW = 0, gotH = 0;         ///< wxSIZE 事件实际给的尺寸（逻辑像素）
    uint32_t gotSurfaceW = 0, gotSurfaceH = 0; ///< 承载 surface 的窗口像素尺寸
    uint32_t extentW = 0, extentH = 0;   ///< 重建后 swapchain 的 extent（像素）
    uint32_t vvlErrorsAfter = 0;
    uint32_t vvlWarningsAfter = 0;
    bool recreated = false;
    bool recreateFailed = false;
    std::string note;
};

struct Readouts
{
    // --- 环境 / 版本 ---
    std::string osRelease;
    std::string wxVersion;
    std::string gtkVersion;
    std::string backendEnv;   ///< 启动时 GDK_BACKEND 的值
    std::string sessionType;
    std::string waylandDisplay;
    std::string displayX11;
    std::string xdgRuntimeDir;

    // --- GDK / surface ---
    std::string gdkBackend;
    std::string gdkDisplayClass;
    std::string surfaceExtension;
    std::string surfaceHandleSource; ///< surface 句柄取自哪个 GdkWindow
    std::string surfaceNotes;
    std::string surfaceFormat;
    uint32_t scale = 1;

    // --- Vulkan 设备 ---
    std::string deviceName;
    std::string deviceApiVersion;
    std::string deviceType;
    std::string driverName;
    std::string presentMode;
    bool validationEnabled = false;
    uint32_t vvlErrors = 0;
    uint32_t vvlWarnings = 0;
    uint32_t vvlInfos = 0;

    // --- 渲染循环 ---
    uint64_t framesPresented = 0;
    double runMs = 0.0;
    uint64_t swapchainRecreations = 0;
    uint64_t paintEvents = 0; ///< wx 视口收到多少次 paint（GTK 与本 spike 抢 surface 的证据）

    // --- 双线程通知 ---
    uint64_t eventsPosted = 0;
    uint64_t eventsHandled = 0;
    uint64_t eventsSentinelReceived = 0; ///< 尾哨兵：单独计，对账口径是 posted == handled + 本项
    std::vector<double> latenciesUs;
    /// 「安静期」样本：该事件被处理前 300ms 内没有发生过 swapchain 重建 / 读回等待。
    /// 分两组是为了把「wxQueueEvent 本身有多快」与「GUI 线程被 GPU 同步卡住的代价」分开。
    std::vector<double> latenciesQuietUs;
    std::vector<double> latenciesStalledUs;
    uint64_t cmdsProduced = 0;
    uint64_t cmdsExecuted = 0;

    std::deque<AnchorReading> anchors;
    std::deque<SizeReading> sizes;
    std::vector<std::string> logs;
    ///< 其它自由键值（顺不顺的逐条结论、物理设备清单等）。
    std::vector<std::pair<std::string, std::string>> extra;

    void AddLog(std::string line) { logs.push_back(std::move(line)); }

    /// stdout 上以 `SPIKE key=value` 逐行打印（供 grep 复核），
    /// 并把 Markdown 段**追加**到 reportPath（不存在则新建）。
    /// 重跑一次就多出新一段 ⟹ 主 agent 复跑能留下可见痕迹，而不是覆盖掉证据。
    void Dump(std::string const& stdoutPrefix, std::string const& reportPath);
};

/// 分位数（p ∈ [0,1]，线性插值）；空数组返回 0。**会就地排序**。
double Percentile(std::vector<double>& values, double p);

} // namespace spike
