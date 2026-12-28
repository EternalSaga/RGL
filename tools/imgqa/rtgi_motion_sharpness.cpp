// rtgi_motion_sharpness.cpp —— `imgqa rtgi-motion` 的**边宽列**（10–90% 上升宽度）：
// 剖面取样 + 逐帧/跨帧统计 + 两臂配对（口径与拆缝理由 → `rtgi_motion_sharpness.h`）+ 出表。
//
// 本文件的前半（匿名 namespace 到 `rtgiMotionSharpPair`）**不打印、不读文件、不启引擎**，
// 被 `selftest_edge_profile.cpp` 闭式直测（合成 luma 小图喂进去）；打印的三个入口在后半，
// 声明在 `rtgi_motion.h`（它们要 `RtgiMotionReport`，那枚在跨 TU 词汇头里，反过来让本头依赖
// 它会成环 ⟹ 缝就切在这里：纯度量的声明进 `rtgi_motion_sharpness.h`，出表的声明进
// `rtgi_motion.h`）。
#include "rtgi_motion_sharpness.h"

#include "rtgi_motion.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

#include "temporal_residual.h"  // percentileOf（分位下标口径与本命令其余读数同一支，不抄第二份）

namespace Knodax::imgqa {
namespace {

// `kNaN` = `kRtgiMotionNaN` 的别名（同 `rtgi_motion_metric.cpp` 的做法：口径只有一枚值，
// 本文件历史用法多，开第二枚常量才是错）。
constexpr double kNaN = kRtgiMotionNaN;

/// 三种「这批数根本没有」的形态各一条串；单条剖面测不到**不在这里**（那走 failureCounts，
/// 是这条边的性质而不是采集事故）。返回空串 = 这个窗口在这张图上可以量。
std::string sharpWindowGuard(const cv::Mat& first, const RtgiMotionSharpWindow& win)
{
    if (first.cols != kRtgiMotionSharpDesignWidth || first.rows != kRtgiMotionSharpDesignHeight) {
        std::ostringstream o;
        o << "rtgi-motion 边宽列：采集面尺寸 " << first.cols << "×" << first.rows
          << " ≠ 窗口标定的 " << kRtgiMotionSharpDesignWidth << "×" << kRtgiMotionSharpDesignHeight
          << "——窗口的像素坐标（列 " << win.colCenter << "、行 " << win.rowBegin << "–" << win.rowEnd
          << "）只在这个尺寸上对应那条竖直长边。**不按比例缩放**：缩放 = 用同一个名字（边宽 px）"
             "装两个刻度，跨臂与逐级读数会静默失去可比性。本级这一列不给数";
        return o.str();
    }
    if (win.linesPerProfile <= 0 || win.halfCols <= 0 || win.rowEnd <= win.rowBegin)
        return "rtgi-motion 边宽列：窗口参数非法（半窗 / 每剖面行数必须为正，且 rowEnd > rowBegin）"
               "——被改坏的是代码里的口径，不是画面";
    if (win.colCenter - win.halfCols < 0 || win.colCenter + win.halfCols >= first.cols
        || win.rowBegin < 0 || win.rowEnd > first.rows)
        return "rtgi-motion 边宽列：窗口越出画面（机位或采集面与窗口标定时不是同一个）——换机位"
               "就等于换被测对象；先重标窗口再谈读数，不许把窗口夹进画面里量半条边";
    return {};
}

/// 一条剖面 = 沿边方向平均 `linesPerProfile` 行（逐列对齐）。🔴 平均只在 y 上做：在 x
/// （剖面轴）上平滑 = 把被测量（过渡宽度）自己摊开，见 `RtgiMotionSharpWindow` 头注。
/// x 用**绝对屏幕列**（不是窗口内序号）：宽度是像素差，取绝对坐标后表里回显的过零位置才能
/// 与 `--attachment` 换面时的同一条边对上。
[[nodiscard]] EdgeProfile sharpProfile(
    const cv::Mat& luma, const RtgiMotionSharpWindow& win, int rowBegin)
{
    EdgeProfile prof;
    prof.reserve(static_cast<size_t>(2 * win.halfCols + 1));
    const double lines = static_cast<double>(win.linesPerProfile);
    for (int c = 0; c <= 2 * win.halfCols; ++c) {
        const int x = win.colCenter - win.halfCols + c;
        double sum = 0.0;
        for (int r = 0; r < win.linesPerProfile; ++r)
            sum += luma.at<double>(rowBegin + r, x);
        prof.emplace_back(static_cast<double>(x), sum / lines);
    }
    return prof;
}

/// 一帧之内：按窗口逐条剖面跑算子。**单条测不到在这里是合法读数**（进 `failureCounts`，不抛），
/// 与外面那层的三格「这批数根本没有」的抛是两件事 —— 拆出这个函数的判据就是这条：它的输入是
/// 一张已确认合法的图、输出是一帧的逐条读数，不认识「臂」「配对」这些上层概念。
[[nodiscard]] RtgiMotionSharpFrame sharpFrame(
    const cv::Mat& luma, const EdgeRiseWidthSpec& spec, const RtgiMotionSharpWindow& win)
{
    RtgiMotionSharpFrame f;
    f.failureCounts.assign(kRtgiMotionSharpFailureKinds, 0);
    double sum = 0.0;
    for (int r0 = win.rowBegin; r0 + win.linesPerProfile <= win.rowEnd;
         r0 += win.linesPerProfile) {
        const auto rw = edgeRiseWidth(sharpProfile(luma, win, r0), spec);
        f.widths.push_back(rw.measured() ? rw.width : kNaN);  // 不可测留 NaN，**不补 0**
        if (rw.measured()) {
            sum += rw.width;
            ++f.measuredPx;
        }
        else {
            ++f.failureCounts[static_cast<size_t>(rw.failure)];
        }
    }
    if (f.measuredPx > 0)
        f.meanPx = sum / static_cast<double>(f.measuredPx);
    return f;
}

/// 已升序样本的 mean / p50 / p95（分位下标口径 = `percentileOf`，与本命令其余读数同一支）。
void summarizeSorted(
    const std::vector<double>& sorted, double& mean, double& p50, double& p95)
{
    if (sorted.empty())
        return;  // 三格留 NaN：「没有可测剖面」不是「宽度为 0」
    double sum = 0.0;
    for (const double v : sorted)
        sum += v;
    mean = sum / static_cast<double>(sorted.size());
    p50 = percentileOf(sorted, 0.50);
    p95 = percentileOf(sorted, 0.95);
}

[[nodiscard]] std::vector<double> sortedCopy(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    return v;
}

}  // namespace

RtgiMotionSharpSeries rtgiMotionSharpSeries(
    const std::vector<cv::Mat>& lumas, const EdgeRiseWidthSpec& spec,
    const RtgiMotionSharpWindow& win)
{
    if (lumas.empty())
        throw std::runtime_error("rtgi-motion 边宽列：帧序列为空 = /shotburst 没交回图，不出数");
    if (lumas.front().empty() || lumas.front().type() != CV_64FC1)
        throw std::runtime_error("rtgi-motion 边宽列：luma 必须是 CV_64FC1 非空图（字节域 luma 由 "
                                 "byteLuma 产出，别喂 BGR）");
    if (const auto bad = sharpWindowGuard(lumas.front(), win); !bad.empty())
        throw std::runtime_error(bad);
    RtgiMotionSharpSeries s;
    s.failureCounts.assign(kRtgiMotionSharpFailureKinds, 0);
    std::vector<double> frameMeans;
    for (const auto& m : lumas) {
        if (m.size() != lumas.front().size())
            throw std::runtime_error("rtgi-motion 边宽列：同臂两帧尺寸不同 = 不是同一张网格，"
                                     "剖面序号配不上，逐帧统计没有定义");
        auto f = sharpFrame(m, spec, win);
        for (std::size_t i = 0; i < f.failureCounts.size(); ++i)
            s.failureCounts[i] += f.failureCounts[i];
        if (f.measuredPx > 0)
            frameMeans.push_back(f.meanPx);  // 每帧一个值 ⟹ 跨帧是「均值的再平均」，不是池化
        s.profiles += static_cast<int64_t>(f.widths.size());
        s.measuredPx += f.measuredPx;
        s.frames.push_back(std::move(f));
    }
    const auto means = sortedCopy(frameMeans);
    summarizeSorted(means, s.crossMean, s.crossP50, s.crossP95);
    return s;
}

double rtgiMotionSharpFrameP50(const RtgiMotionSharpFrame& f)
{
    std::vector<double> ok;
    ok.reserve(f.widths.size());
    for (const double w : f.widths)
        if (!std::isnan(w))
            ok.push_back(w);
    return ok.empty() ? kNaN : percentileOf(sortedCopy(std::move(ok)), 0.50);
}

RtgiMotionSharpPair rtgiMotionSharpPair(
    const RtgiMotionSharpSeries& a, const RtgiMotionSharpSeries& b)
{
    RtgiMotionSharpPair p;
    std::vector<double> deltas;
    const size_t frames = std::min(a.frames.size(), b.frames.size());
    for (size_t k = 0; k < frames; ++k) {
        const RtgiMotionSharpFrame& fa = a.frames[k];
        const RtgiMotionSharpFrame& fb = b.frames[k];
        const size_t n = std::min(fa.widths.size(), fb.widths.size());
        for (size_t i = 0; i < n; ++i) {
            const bool okA = !std::isnan(fa.widths[i]);
            const bool okB = !std::isnan(fb.widths[i]);
            if (okA && okB)
                deltas.push_back(fb.widths[i] - fa.widths[i]);
            else if (okA)
                ++p.onlyA;
            else if (okB)
                ++p.onlyB;
        }
    }
    p.both = static_cast<int64_t>(deltas.size());
    if (deltas.empty())
        return p;  // 一条都没配对上：三格 NaN（「无从求值」，打印层出「—」），不编 0
    summarizeSorted(sortedCopy(deltas), p.meanDelta, p.p50Delta, p.p95AbsDelta);
    std::vector<double> absD;
    absD.reserve(deltas.size());
    for (const double d : deltas)
        absD.push_back(std::abs(d));
    p.p95AbsDelta = percentileOf(sortedCopy(std::move(absD)), 0.95);
    // 幅度那一格要的是 |Δ| 的分位，`summarizeSorted` 给的是带符号 Δ 的 p95 —— 这里覆盖掉，
    // 留带符号的均值与中位数（方向）+ 无符号的 p95（幅度），三种读法各拿各的。
    return p;
}

// ── 出表 ─────────────────────────────────────────────────────────────────────────────
namespace {

/// 失败计数那一串：只列非零的类别（全零时出一句「无」，让读者知道这格是查过而不是漏了）。
[[nodiscard]] std::string failureTally(const std::vector<int64_t>& counts)
{
    std::string out;
    for (size_t i = 0; i < counts.size(); ++i) {
        if (counts[i] == 0)
            continue;
        out += (out.empty() ? "" : "｜")
            + std::string(edgeRiseWidthFailureName(static_cast<EdgeRiseWidthFailure>(i)))
            + " " + std::to_string(counts[i]);
    }
    return out.empty() ? "无" : out;
}

}  // namespace

std::string rtgiMotionSharpGeometryText()
{
    const RtgiMotionSharpWindow w;  // 缺省窗口 = 现行口径（数值唯一出处 = 结构体默认值）
    const int colLo = w.colCenter - w.halfCols;
    const int colHi = w.colCenter + w.halfCols;
    const int profiles = (w.rowEnd - w.rowBegin) / w.linesPerProfile;
    return "列 " + std::to_string(w.colCenter) + "（半窗 " + std::to_string(w.halfCols) + " ⟹ x ∈ ["
        + std::to_string(colLo) + "," + std::to_string(colHi) + "]，"
        + std::to_string(2 * w.halfCols + 1) + " 个采样）× 行 [" + std::to_string(w.rowBegin)
        + "," + std::to_string(w.rowEnd) + ")，每 " + std::to_string(w.linesPerProfile)
        + " 行沿边（y）平均成一条剖面 ⟹ " + std::to_string(profiles)
        + " 条/帧；剖面沿 x（垂直于竖直边），不在剖面轴上平滑";
}

void printRtgiMotionSharpSummary(
    RtgiMotionReport& r, const char* armName, const RtgiMotionSharpSeries& s,
    const std::string& unavailable)
{
    if (!unavailable.empty()) {
        r.print("  边宽（10–90%%）臂 %s：**不适用** —— %s\n", armName, unavailable.c_str());
        return;
    }
    r.print("  边宽（10–90%%）臂 %s：跨帧均值 = %s｜中位数 = %s｜p95 = %s px｜可测 %lld/%lld 条"
            "（不可测：%s）「—」= 一条都没测到；单位 = 采集面像素。读数不是守卫\n",
        armName, rtgiMotionNum(s.crossMean, 3).c_str(), rtgiMotionNum(s.crossP50, 3).c_str(),
        rtgiMotionNum(s.crossP95, 3).c_str(), static_cast<long long>(s.measuredPx),
        static_cast<long long>(s.profiles), failureTally(s.failureCounts).c_str());
}

void printRtgiMotionSharpTable(RtgiMotionReport& r, const RtgiMotionSharpSeries& a,
    const RtgiMotionSharpSeries& b, const RtgiMotionSharpPair& pair)
{
    r.print("\n── 边宽逐帧（10–90%% 上升宽度，px；同窗口同剖面序号配对，Δ = B − A，>0 = **B 更糊**）"
            "──\n");
    r.print("  窗口：%s\n", rtgiMotionSharpGeometryText().c_str());
    r.print("   k |   A宽 | A可测 |   B宽 | B可测 | 配对 |  Δ均值\n");
    const size_t frames = std::min(a.frames.size(), b.frames.size());
    for (size_t k = 0; k < frames; ++k) {
        const RtgiMotionSharpFrame& fa = a.frames[k];
        const RtgiMotionSharpFrame& fb = b.frames[k];
        const size_t n = std::min(fa.widths.size(), fb.widths.size());
        double sum = 0.0;
        int64_t both = 0;
        for (size_t i = 0; i < n; ++i) {
            if (std::isnan(fa.widths[i]) || std::isnan(fb.widths[i]))
                continue;
            sum += fb.widths[i] - fa.widths[i];
            ++both;
        }
        const double meanDelta = both > 0 ? sum / static_cast<double>(both) : kNaN;
        r.print("  %2zu | %6s | %4lld | %6s | %4lld | %4lld | %7s\n", k,
            rtgiMotionNum(fa.meanPx, 3).c_str(), static_cast<long long>(fa.measuredPx),
            rtgiMotionNum(fb.meanPx, 3).c_str(), static_cast<long long>(fb.measuredPx),
            static_cast<long long>(both), rtgiMotionNum(meanDelta, 3).c_str());
    }
    r.print("  配对汇总：两臂都可测 %lld 条｜只 A 可测 %lld｜只 B 可测 %lld——这两格非零就是"
            "**幸存者偏差的规模**（更糊的一臂会有更多剖面被守卫剔除，所以只比各自的中位数可以"
            "把方向读反）\n",
        static_cast<long long>(pair.both), static_cast<long long>(pair.onlyA),
        static_cast<long long>(pair.onlyB));
    r.print("  Δ(B−A)：均值 = %s｜中位 = %s｜|Δ|p95 = %s px\n",
        rtgiMotionNum(pair.meanDelta, 3).c_str(), rtgiMotionNum(pair.p50Delta, 3).c_str(),
        rtgiMotionNum(pair.p95AbsDelta, 3).c_str());
}

}  // namespace Knodax::imgqa
