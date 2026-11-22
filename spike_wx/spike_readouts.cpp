// 读数的落盘格式。与渲染/GUI 无关：只吃 Readouts，吐 stdout 行 + Markdown 段。
#include "spike_readouts.h"

#include <algorithm>
#include <cstdio>
#include <format>
#include <fstream>
#include <iostream>
#include <ranges>

namespace spike
{

double Percentile(std::vector<double>& values, double p)
{
    if (values.empty())
        return 0.0;
    std::ranges::sort(values);
    if (p <= 0.0)
        return values.front();
    if (p >= 1.0)
        return values.back();
    double const idx = p * static_cast<double>(values.size() - 1);
    auto const lo = static_cast<size_t>(idx);
    auto const hi = std::min(lo + 1, values.size() - 1);
    double const frac = idx - static_cast<double>(lo);
    return values[lo] * (1.0 - frac) + values[hi] * frac;
}

namespace
{

using KV = std::pair<std::string, std::string>;

std::vector<KV> CoreRows(Readouts const& r)
{
    std::vector<KV> rows;
    auto add = [&](std::string k, std::string v) { rows.emplace_back(std::move(k), std::move(v)); };

    add("wx.version", r.wxVersion);
    add("gtk.version", r.gtkVersion);
    add("env.GDK_BACKEND", r.backendEnv);
    add("env.XDG_SESSION_TYPE", r.sessionType);
    add("env.WAYLAND_DISPLAY", r.waylandDisplay);
    add("env.DISPLAY", r.displayX11);
    add("env.XDG_RUNTIME_DIR", r.xdgRuntimeDir);
    add("desktop", r.osRelease);

    add("gdk.backend", r.gdkBackend);
    add("gdk.display_class", r.gdkDisplayClass);
    add("gdk.scale_factor", std::to_string(r.scale));
    add("gdk.surface_handle_source", r.surfaceHandleSource);
    add("gdk.surface_notes", r.surfaceNotes);

    add("vk.surface_extension", r.surfaceExtension);
    add("vk.surface_format", r.surfaceFormat);
    add("vk.gpu.deviceName", r.deviceName);
    add("vk.gpu.deviceType", r.deviceType);
    add("vk.gpu.apiVersion", r.deviceApiVersion);
    add("vk.gpu.driver", r.driverName);
    add("vk.present_mode", r.presentMode);
    add("vk.validation.enabled", r.validationEnabled ? "yes" : "no");
    add("vk.vvl.errors", std::to_string(r.vvlErrors));
    add("vk.vvl.warnings", std::to_string(r.vvlWarnings));
    add("vk.vvl.infos", std::to_string(r.vvlInfos));

    add("render.frames", std::to_string(r.framesPresented));
    add("render.run_ms", std::format("{:.1f}", r.runMs));
    add("render.fps", r.runMs > 0.0 ? std::format("{:.2f}", double(r.framesPresented) / (r.runMs / 1000.0))
                                    : std::string{"n/a"});
    add("render.swapchain_recreations", std::to_string(r.swapchainRecreations));
    add("render.wx_paint_events_on_viewport", std::to_string(r.paintEvents));

    add("events.posted", std::to_string(r.eventsPosted));
    add("events.handled", std::to_string(r.eventsHandled));
    add("events.sentinel_received", std::to_string(r.eventsSentinelReceived));
    add("events.lost", std::to_string(r.eventsPosted > r.eventsHandled + r.eventsSentinelReceived
                                          ? r.eventsPosted - r.eventsHandled - r.eventsSentinelReceived
                                          : 0));
    auto lat = r.latenciesUs; // Percentile 要排序，别动原始样本
    add("events.latency_p50_us", std::format("{:.1f}", Percentile(lat, 0.50)));
    add("events.latency_p95_us", std::format("{:.1f}", Percentile(lat, 0.95)));
    add("events.latency_p99_us", std::format("{:.1f}", Percentile(lat, 0.99)));
    add("events.latency_max_us", std::format("{:.1f}", Percentile(lat, 1.0)));
    add("events.latency_min_us", std::format("{:.1f}", Percentile(lat, 0.0)));

    auto quiet = r.latenciesQuietUs;
    auto stalled = r.latenciesStalledUs;
    add("events.quiet_samples", std::to_string(quiet.size()));
    add("events.quiet_latency_p50_us", std::format("{:.1f}", Percentile(quiet, 0.50)));
    add("events.quiet_latency_p99_us", std::format("{:.1f}", Percentile(quiet, 0.99)));
    add("events.quiet_latency_max_us", std::format("{:.1f}", Percentile(quiet, 1.0)));
    add("events.stalled_samples", std::to_string(stalled.size()));
    add("events.stalled_latency_p50_us", std::format("{:.1f}", Percentile(stalled, 0.50)));
    add("events.stalled_latency_max_us", std::format("{:.1f}", Percentile(stalled, 1.0)));

    add("commands.produced", std::to_string(r.cmdsProduced));
    add("commands.executed_at_frame_boundary", std::to_string(r.cmdsExecuted));
    add("commands.lost", std::to_string(r.cmdsProduced > r.cmdsExecuted ? r.cmdsProduced - r.cmdsExecuted : 0));

    for (auto const& [k, v] : r.extra)
        add(k, v);
    return rows;
}

void DumpAnchors(Readouts const& r, std::ostream& out, bool markdown)
{
    if (!markdown)
    {
        for (auto const& a : r.anchors)
        {
            out << std::format("SPIKE anchor[{}].label={}\n", a.index, a.label);
            out << std::format("SPIKE anchor[{}].t_ms={:.1f}\n", a.index, a.tMs);
            out << std::format("SPIKE anchor[{}].readback_rect={}x{}\n", a.index, a.rectW, a.rectH);
            out << std::format("SPIKE anchor[{}].tri_pixels={}\n", a.index, a.triPixels);
            out << std::format("SPIKE anchor[{}].expected_tri_pixels={}\n", a.index, a.expectedTriPixels);
            out << std::format("SPIKE anchor[{}].bg_pixels={}\n", a.index, a.bgPixels);
            out << std::format("SPIKE anchor[{}].other_pixels={}\n", a.index, a.otherPixels);
            out << std::format("SPIKE anchor[{}].tri_color={}\n", a.index, a.triColor);
            out << std::format("SPIKE anchor[{}].bg_color={}\n", a.index, a.bgColor);
            out << std::format("SPIKE anchor[{}].color_as_expected={}\n", a.index, a.colorAsExpected ? "yes" : "no");
            out << std::format("SPIKE anchor[{}].verdict={}\n", a.index, a.ok ? "PASS" : "FAIL");
            if (!a.failReason.empty())
                out << std::format("SPIKE anchor[{}].fail_reason={}\n", a.index, a.failReason);
        }
        return;
    }

    out << "### 读回锚点（present 前 `vkCmdCopyImageToBuffer` 把视口矩形读回 CPU）\n\n";
    out << "闭式期望 = 矩形面积 / 8（顶点表见 `shaders/tri.vert`）；容差 = 面积的 1% + 64px；"
           "无 MSAA、无混合 ⟹ `other_pixels` 期望恰为 0。\n\n";
    out << "| # | t(ms) | 标签 | 读回矩形 | 三角形像素 | 闭式期望 | 背景像素 | 其它像素 | 期望三角形色(内存序) | 期望背景色 | 判定 |\n";
    out << "|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (auto const& a : r.anchors)
    {
        out << std::format("| {} | {:.1f} | {} | {}x{} | {} | {} | {} | {} | {} | {} | **{}** |\n",
                           a.index, a.tMs, a.label, a.rectW, a.rectH, a.triPixels, a.expectedTriPixels, a.bgPixels,
                           a.otherPixels, a.triColor, a.bgColor, a.ok ? "PASS" : "FAIL");
        if (!a.failReason.empty())
            out << "| | | | | | | | | | | 未验到原因: " << a.failReason << " |\n";
    }
}

void DumpSizes(Readouts const& r, std::ostream& out, bool markdown)
{
    if (!markdown)
    {
        for (auto const& s : r.sizes)
        {
            out << std::format("SPIKE size[{}].t_ms={:.1f}\n", s.index, s.tMs);
            out << std::format("SPIKE size[{}].requested_logical={}x{}\n", s.index, s.reqW, s.reqH);
            out << std::format("SPIKE size[{}].wx_actual_logical={}x{}\n", s.index, s.gotW, s.gotH);
            out << std::format("SPIKE size[{}].surface_px={}x{}\n", s.index, s.gotSurfaceW, s.gotSurfaceH);
            out << std::format("SPIKE size[{}].swapchain_extent_px={}x{}\n", s.index, s.extentW, s.extentH);
            out << std::format("SPIKE size[{}].recreated={}\n", s.index, s.recreated ? "yes" : "no");
            out << std::format("SPIKE size[{}].recreate_failed={}\n", s.index, s.recreateFailed ? "yes" : "no");
            out << std::format("SPIKE size[{}].vvl_after={}/{}\n", s.index, s.vvlErrorsAfter, s.vvlWarningsAfter);
            if (!s.note.empty())
                out << std::format("SPIKE size[{}].note={}\n", s.index, s.note);
        }
        return;
    }

    out << "### 尺寸变化（请求 / wx 实际 / surface 实际 三列分开报）\n\n";
    out << "| # | t(ms) | 请求(逻辑) | wxSIZE 实际 | surface 像素 | 重建后 extent | 重建 | VVL err/warn | 备注 |\n";
    out << "|---|---|---|---|---|---|---|---|---|\n";
    for (auto const& s : r.sizes)
    {
        out << std::format("| {} | {:.1f} | {}x{} | {}x{} | {}x{} | {}x{} | {} | {}/{} | {} |\n", s.index, s.tMs,
                           s.reqW, s.reqH, s.gotW, s.gotH, s.gotSurfaceW, s.gotSurfaceH, s.extentW, s.extentH,
                           s.recreateFailed ? "失败" : (s.recreated ? "是" : "否"), s.vvlErrorsAfter,
                           s.vvlWarningsAfter, s.note);
    }
}

} // namespace

void Readouts::Dump(std::string const& stdoutPrefix, std::string const& reportPath)
{
    auto const rows = CoreRows(*this);

    std::printf("\n==== %s 读数（machine-readable，可直接 grep） ====\n", stdoutPrefix.c_str());
    for (auto const& [k, v] : rows)
        std::printf("SPIKE %s=%s\n", k.c_str(), v.c_str());
    DumpAnchors(*this, std::cout, false);
    DumpSizes(*this, std::cout, false);
    // 运行日志也上 stdout：崩溃时 markdown 可能根本没写，读数不能只活在文件里。
    for (auto const& l : logs)
        std::printf("SPIKE_LOG %s\n", l.c_str());
    std::fflush(stdout);

    std::ofstream f(reportPath, std::ios::app);
    if (!f)
    {
        std::fprintf(stderr, "SPIKE_ERROR cannot_open_report=%s\n", reportPath.c_str());
        return;
    }
    f << std::format("\n---\n\n## 机器读数快照（tag={}，GDK_BACKEND={}）\n\n", stdoutPrefix, backendEnv);
    f << "| 读数 | 值 |\n|---|---|\n";
    for (auto const& [k, v] : rows)
        f << "| `" << k << "` | " << v << " |\n";
    f << "\n";
    DumpAnchors(*this, f, true);
    f << "\n";
    DumpSizes(*this, f, true);
    if (!logs.empty())
    {
        f << "\n<details><summary>运行日志（" << logs.size() << " 行）</summary>\n\n```\n";
        for (auto const& l : logs)
            f << l << "\n";
        f << "\n```\n\n</details>\n";
    }
}

} // namespace spike
