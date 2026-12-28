// selftest_edge_sharpness.cpp —— 边宽列**消费侧**的闭式自检：被测 = `rtgi_motion_sharpness.cpp`
// （采样窗口 / 逐帧与跨帧统计 / 两臂配对 / 出表）。共用数值层（四件基元 + `edgeRiseWidth`）的
// 自检在 `selftest_edge_profile.cpp`。
//
// 分文件的判据 = **被测层**（不是给行数找空位）：数值层坏了，`shadow-edge-ruler` 与这一列一起
// 不可比，而没有任何一条既有判据会红（它们比的是各自的界）；这一层坏了只脏一台，而且第一嫌疑是
// 「窗口 / 采集」而不是「算子」——两种红的排查路径不重叠。触发点照实记：合在一起是 502 代码行 >
// 工具侧 500 红线。
//
// 入口 `checkEdgeSharpnessAll` 挂在 `checkRtgiMotionAll` 体内（`cmdSelftest` 已正好 120 代码行
// 上限；先例 = `checkRtgiDollyAll` / `checkEdgeProfileAll`）。全部闭式：合成 1280×720 的字节域
// luma 图直打采样层，不读盘、不启引擎。
//
// ## 分段与被测算子
//   ③ `checkSharpSampling` = 采样窗口的口径（每帧条数、四格「这批数根本没有」的抛、不可测留
//      NaN **不补 0**、逐帧再平均不是池化）+ **阴性锚**（已知核再糊一刀 ⟹ 宽度单调变大）。
//   ③ `checkSharpPairing` = 两臂配对：**阳性锚**（同一份采集自比 ⟹ Δ 逐位恰 0）、符号约定
//      Δ = B − A 两侧都钉、onlyA/onlyB 计数（幸存者偏差的规模）、一条都没配上时三格 NaN。
//   ④ `checkSharpSurface` = 输出面：`-h` 文本与 `RtgiMotionSharpWindow` 的默认值逐枚对账、
//      表头/汇总行/「本面不适用」那几行在不在。判的是**打印形态**，只能从文本上断言
//      （先例 = `selftest_edge.cpp` 的 seam 表、`selftest_ao_noise.cpp` 的 captureStdout）。
//
// ## 变异红线（哪个变异让我红；实跑读数见本轮交付说明）
//   · 不可测剖面补 0（而不是 NaN）→ 「整幅常函数那张图 widths 全 NaN」红；跨帧三格不再是 NaN；
//      且配对的 Δ 分母会凭空多出一批「0 宽」的假配对（把「没有边」报成「边无限利」）。
//   · 跨帧统计改成池化 → 「两帧 ⟹ crossMean = (2.4+12)/2 = 7.2」红（池化是 5.66）。🔴 两帧的
//      **可测条数做成不等**才测得到这件事：条数相等时两种口径重合，那条断言就是摆设（第一版
//      就是这个形态，靠实算才发现）。
//   · Δ 改成 A − B → 符号约定那两条一起红。
//   · 配对不分 onlyA/onlyB → 手配那两条计数红（偏差规模被藏起来）。
//   · 窗口常量（712/18/320/600/8）改了而 `-h` 没跟着改 → 「usage 含窗口全部数值」那一组红。
//   · 采样把平均做到剖面轴（x）上 → 宽度整体变大 ⟹ 「0.8·3 = 2.4」的闭式锚红（那正是本列要防的
//      自欺：在测量轴上平滑 = 把被测量自己摊开）。这条本轮**未实跑**（改法不是单点替换），
//      留作后续变异的靶。
#include "selftest.h"

#include "cli.h"  // usageText()：④ 的「`-h` 与窗口常量对账」从这里取文本
#include "edge_profile_metric.h"
#include "rtgi_motion.h"
#include "rtgi_motion_sharpness.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

constexpr double kNan = kRtgiMotionNaN;

/// 合成采集面：一条**竖直**边在 `x0` 处、过渡宽 `rampPx` 像素、两侧平台 `low`/`high`。
/// 全图逐行相同（平均只做在 y 上 ⟹ 剖面 = 任取一行，闭式可推）。
[[nodiscard]] cv::Mat verticalEdgeFace(
    int cols, int rows, double x0, double rampPx, double low, double high)
{
    cv::Mat m(rows, cols, CV_64FC1);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const double x = c;
            m.at<double>(r, c)
                = x <= x0 ? low : (x >= x0 + rampPx ? high : low + (high - low) * (x - x0) / rampPx);
        }
    }
    return m;
}

/// 现行口径的采集面（窗口就标定在这一幅上；换个尺寸 = 「本列不适用」那条断言的输入）。
[[nodiscard]] cv::Mat designFace(double x0, double rampPx)
{
    return verticalEdgeFace(
        kRtgiMotionSharpDesignWidth, kRtgiMotionSharpDesignHeight, x0, rampPx, 30.0, 230.0);
}

/// 沿 x 的一维 [1,4,6,4,1]/16（σ = 1 px 的确定核；叠两次 ⟹ σ = √2）。
/// 自己写而不叫 `cv::filter2D`：本断言要钉的是「宽度随已知模糊单调变大」，取数面不该再依赖
/// 一层 OpenCV 的核语义。边界 = 复制（窗口离边界 694 px，处置不影响读数，但别写成「丢尾巴」）。
[[nodiscard]] cv::Mat blurX(const cv::Mat& src)
{
    static constexpr double w[5] = { 1.0, 4.0, 6.0, 4.0, 1.0 };
    cv::Mat dst(src.rows, src.cols, CV_64FC1);
    for (int r = 0; r < src.rows; ++r) {
        for (int c = 0; c < src.cols; ++c) {
            double sum = 0.0;
            for (int k = -2; k <= 2; ++k) {
                const int cc = std::min(src.cols - 1, std::max(0, c + k));
                sum += w[k + 2] * src.at<double>(r, cc);
            }
            dst.at<double>(r, c) = sum / 16.0;
        }
    }
    return dst;
}

/// 手工造一帧读数：配对层的用例要精确控制「哪几条可测」，那比造图便宜且不含取数噪声。
[[nodiscard]] RtgiMotionSharpFrame mkFrame(std::vector<double> widths)
{
    RtgiMotionSharpFrame f;
    f.widths = std::move(widths);
    f.failureCounts.assign(kRtgiMotionSharpFailureKinds, 0);
    return f;
}

[[nodiscard]] RtgiMotionSharpSeries mkSeries(std::vector<RtgiMotionSharpFrame> frames)
{
    RtgiMotionSharpSeries s;
    s.failureCounts.assign(kRtgiMotionSharpFailureKinds, 0);
    s.frames = std::move(frames);
    return s;
}

/// ③ 采样窗口：条数、四格守卫、不可测留 NaN、跨帧口径、阴性锚（已知核再糊一刀）。
void checkSharpSampling(Checker& c)
{
    const cv::Mat face = designFace(700.0, 3.0);
    const auto s = rtgiMotionSharpSeries({ face });
    c.chk("边宽列·每帧剖面条数 = (600−320)/8 = 35（条数是口径，别靠肉眼数）",
        s.frames.size() == 1 && s.frames[0].widths.size() == 35 && s.profiles == 35,
        std::to_string(s.profiles));
    c.chk("边宽列·合成竖直边（过渡 3 px）⟹ 35 条全可测且宽度 = 0.8·3 = 2.4 px（闭式锚，走的是"
          "采样层而不是直打算子）",
        s.frames[0].measuredPx == 35 && std::abs(s.frames[0].meanPx - 2.4) < 1e-9
            && std::abs(rtgiMotionSharpFrameP50(s.frames[0]) - 2.4) < 1e-9,
        std::to_string(s.frames[0].meanPx));
    c.chk("边宽列·全可测时失败计数表**每格为 0**（「没数」与「数都是 0」必须可区分）",
        s.failureCounts.size() == kRtgiMotionSharpFailureKinds
            && std::all_of(s.failureCounts.begin(), s.failureCounts.end(),
                [](int64_t v) { return v == 0; }));

    const cv::Mat half = verticalEdgeFace(640, 360, 350.0, 3.0, 30.0, 230.0);
    std::string sizeWhy;
    try {
        (void)rtgiMotionSharpSeries({ half });
    } catch (const std::exception& e) {
        sizeWhy = e.what();
    }
    c.chk("尺寸不符（半分辨率族 640×360）→ 整列**抛**（不给一个换了刻度的数），串里带实际尺寸与"
          "标定尺寸",
        sizeWhy.find("640×360") != std::string::npos
            && sizeWhy.find("≠ 窗口标定的") != std::string::npos,
        sizeWhy);
    c.chk("窗口越出画面（列 10 时半窗伸出左边界）→ 抛（夹进画面里量半条边 = 读数没有定义）",
        throwsStd([] {
            RtgiMotionSharpWindow w;
            w.colCenter = 10;
            (void)rtgiMotionSharpSeries({ designFace(700.0, 3.0) }, kRtgiMotionRiseSpec, w);
        }));
    c.chk("窗口参数被改坏（每剖面行数 0）→ 抛且串里写明「是代码里的口径坏了，不是画面」",
        throwsStd([] {
            RtgiMotionSharpWindow w;
            w.linesPerProfile = 0;
            (void)rtgiMotionSharpSeries({ designFace(700.0, 3.0) }, kRtgiMotionRiseSpec, w);
        }));
    c.chk("帧序列为空 → 抛（没采到图 ≠ 一帧全黑的分布）",
        throwsStd([] { (void)rtgiMotionSharpSeries({}); }));
    c.chk("喂错类型（CV_8UC1）→ 抛（byteLuma 的产出面是 double 装的整数值，BGR 更不行）",
        throwsStd([] {
            (void)rtgiMotionSharpSeries({ cv::Mat::zeros(
                kRtgiMotionSharpDesignHeight, kRtgiMotionSharpDesignWidth, CV_8UC1) });
        }));
    c.chk("同臂两帧尺寸不同 → 抛（不是同一张网格 ⟹ 剖面序号配不上，逐帧统计没有定义）",
        throwsStd([] {
            (void)rtgiMotionSharpSeries(
                { designFace(700.0, 3.0), verticalEdgeFace(1280, 719, 700.0, 3.0, 30.0, 230.0) });
        }));

    // 整幅常函数（窗口里没有边）：35 条全部不可测 ⟹ widths 全 NaN（**不补 0**）、计数归到那一类。
    const cv::Mat blank = cv::Mat::ones(
        kRtgiMotionSharpDesignHeight, kRtgiMotionSharpDesignWidth, CV_64FC1)
        * 128.0;
    const auto bs = rtgiMotionSharpSeries({ blank });
    c.chk("测不到的一条留 **NaN 不补 0**：整幅常函数 ⟹ 35 条全 NaN、measuredPx=0、meanPx=NaN、"
          "failureCounts[无梯度]=35（补 0 就是把「糊到没有边」报成「边无限利」）",
        bs.frames[0].measuredPx == 0 && std::isnan(bs.frames[0].meanPx)
            && bs.failureCounts[static_cast<size_t>(EdgeRiseWidthFailure::kNoGradient)] == 35
            && std::all_of(bs.frames[0].widths.begin(), bs.frames[0].widths.end(),
                [](double v) { return std::isnan(v); }),
        std::to_string(bs.frames[0].measuredPx));
    c.chk("一条都没测到时跨帧三格也是 NaN（不打印成 0.000，也不打印成「完美」）",
        std::isnan(bs.crossMean) && std::isnan(bs.crossP50) && std::isnan(bs.crossP95));

    // 阴性锚：同一张图叠已知模糊核（σ=1；叠两次 ⟹ σ=√2），宽度必须**单调变大**。
    // 🔴 靶故意做窄（过渡 3 px）：宽 15 px 的斜坡糊一刀只涨 0.07 px（实算），那种读数看不出刀；
    // 3 px 的边上同一刀涨 1.08 px、两刀涨 1.95 px（实算值；界取一半 = 0.5 / 1.0，留余量）。
    const cv::Mat b1 = blurX(face);
    const cv::Mat b2 = blurX(b1);
    const auto s1 = rtgiMotionSharpSeries({ b1 });
    const auto s2 = rtgiMotionSharpSeries({ b2 });
    c.chk("阴性锚·已知核再糊一刀 ⟹ 边宽单调变大（2.4 → 3.48 → 4.35）：「改动变好」若是靠把画面"
          "糊掉伪造的，这一列就是它的反证",
        s1.frames[0].measuredPx == 35 && s2.frames[0].measuredPx == 35
            && s1.frames[0].meanPx > s.frames[0].meanPx + 0.5
            && s2.frames[0].meanPx > s1.frames[0].meanPx
            && s2.frames[0].meanPx > s.frames[0].meanPx + 1.0,
        std::to_string(s.frames[0].meanPx) + " → " + std::to_string(s1.frames[0].meanPx) + " → "
            + std::to_string(s2.frames[0].meanPx));

    // 跨帧口径 = 逐帧均值的**再平均**，不是把所有可测剖面池化。两帧故意做成「可测条数不等」：
    // 第一帧 35 条全可测（窄边 2.4 px）；第二帧上半段抹成常函数（17 条不可测）、余下 18 条是
    // 宽边（12 px）。池化会得 (35·2.4 + 18·12)/53 = 5.66，再平均得 (2.4+12)/2 = 7.2。
    cv::Mat wide = designFace(700.0, 15.0);
    for (int r = 320; r < 456; ++r)
        wide.row(r).setTo(128.0);
    const auto s3 = rtgiMotionSharpSeries({ wide });
    c.chk("半幅常函数 + 半幅有边 ⟹ 同一帧里两类剖面各归各的：可测 18 条（宽边 12 px）、"
          "不可测 17 条记在「无梯度」那一格",
        s3.frames[0].measuredPx == 18 && std::abs(s3.frames[0].meanPx - 12.0) < 1e-9
            && s3.failureCounts[static_cast<size_t>(EdgeRiseWidthFailure::kNoGradient)] == 17,
        std::to_string(s3.frames[0].measuredPx) + "/"
            + std::to_string(s3.failureCounts[static_cast<size_t>(EdgeRiseWidthFailure::kNoGradient)]));
    const auto two = rtgiMotionSharpSeries({ face, wide });
    c.chk("跨帧口径 = **逐帧均值的再平均**（池化会得 5.66）：两帧时恰是 (2.4 + 12)/2 = 7.2",
        std::abs(two.crossMean - 7.2) < 1e-9 && two.profiles == 70 && two.measuredPx == 53,
        "mean=" + std::to_string(two.crossMean) + " 可测=" + std::to_string(two.measuredPx));
}

/// ③ 两臂配对：阳性锚（同图自比 Δ 恰 0）、符号约定、幸存者偏差的计数、无配对时不编 0。
void checkSharpPairing(Checker& c)
{
    const cv::Mat face = designFace(700.0, 3.0);
    // 阳性锚点 = 本命令 A/A 自检在边宽这一列上的形态：**同一批图独立量两次**（两个 series，
    // 不是拿同一个 series 自己比 —— 那样连被测函数都没多走一遍，恒真的断言不配计数）。
    const auto a = rtgiMotionSharpSeries({ face, blurX(face) });
    const auto a2 = rtgiMotionSharpSeries({ face, blurX(face) });
    c.chk("阳性锚·同一批图独立量两次 ⟹ 70 条宽度**逐位**相同（`==` 判据不用容差；静态累加器、"
          "半排序连带效应都会在这里现形）",
        a.frames.size() == 2 && a.frames[0].widths.size() == 35
            && std::equal(a.frames[0].widths.begin(), a.frames[0].widths.end(),
                a2.frames[0].widths.begin())
            && std::equal(a.frames[1].widths.begin(), a.frames[1].widths.end(),
                a2.frames[1].widths.begin()));
    const auto self = rtgiMotionSharpPair(a, a2);
    c.chk("阳性锚·同上 ⟹ 配对 70 条、Δ 的均值/中位/|Δ|p95 全部**恰 0.0**（不为 0 = 度量不确定，"
          "边宽这一列的跨臂读数全部作废）",
        self.both == 70 && self.onlyA == 0 && self.onlyB == 0 && self.meanDelta == 0.0
            && self.p50Delta == 0.0 && self.p95AbsDelta == 0.0,
        std::to_string(self.both) + " Δ=" + std::to_string(self.meanDelta));
    // 符号约定两向都钉：Δ = B − A，>0 = B 更糊。写成 A − B 时这两条一起红。
    const auto b = rtgiMotionSharpSeries({ blurX(face), blurX(blurX(face)) });
    const auto fwd = rtgiMotionSharpPair(a, b);
    const auto bwd = rtgiMotionSharpPair(b, a);
    c.chk("符号约定·A 清晰 B 糊 → Δ(B−A) > 0；两臂换序 → Δ < 0（同一条边、同一批剖面；"
          "界取 0.5 px = 实算增量 0.98 的一半）",
        fwd.meanDelta > 0.5 && bwd.meanDelta < -0.5 && fwd.both == 70,
        std::to_string(fwd.meanDelta) + " / " + std::to_string(bwd.meanDelta));

    // 幸存者偏差的规模：手工造「只 B 不可测」的剖面（B 更糊 ⟹ 更多剖面被守卫剔掉）。
    const auto ha = mkSeries({ mkFrame({ 10.0, 20.0 }) });
    const auto hb = mkSeries({ mkFrame({ 12.0, kNan }) });
    const auto hp = rtgiMotionSharpPair(ha, hb);
    c.chk("配对只统计**两臂都可测**的那条：both=1、onlyA=1（B 不可测被剔）、Δ = 12−10 = 2",
        hp.both == 1 && hp.onlyA == 1 && hp.onlyB == 0 && hp.meanDelta == 2.0
            && hp.p50Delta == 2.0 && hp.p95AbsDelta == 2.0,
        "both=" + std::to_string(hp.both) + " onlyA=" + std::to_string(hp.onlyA));
    const auto hp2 = rtgiMotionSharpPair(hb, ha);
    c.chk("换序后 onlyA/onlyB 跟着换边（这两格就是给读者看偏差规模的，不被配对藏起来）",
        hp2.onlyA == 0 && hp2.onlyB == 1 && hp2.meanDelta == -2.0);
    const auto none = rtgiMotionSharpPair(ha, mkSeries({ mkFrame({ kNan }) }));
    c.chk("一条都没配上 → both=0 且三格 NaN（「无从求值」，打印层出「—」），**不编 0**；"
          "两臂条数不等时按**前缀**配（`RtgiMotionSharpPair` 的对齐口径）：这里只比到第 1 条",
        none.both == 0 && std::isnan(none.meanDelta) && std::isnan(none.p50Delta)
            && std::isnan(none.p95AbsDelta) && none.onlyA == 1 && none.onlyB == 0,
        "onlyA=" + std::to_string(none.onlyA));
    const auto part = rtgiMotionSharpPair(mkSeries({ mkFrame({ 10.0 }), mkFrame({ 12.0 }) }), ha);
    c.chk("帧数不等时按 min 配（A 的第 2 帧没有对应帧 ⟹ 不参与配对，也不许按 B 的帧序错位配）："
          "只 frame0 的第 0 条配上 → both=1、Δ=0",
        part.both == 1 && part.meanDelta == 0.0 && part.onlyA == 0 && part.onlyB == 0,
        "both=" + std::to_string(part.both) + " Δ=" + std::to_string(part.meanDelta));

    // frameP50 的分位口径 = `percentileOf` 的 `p·n` 下标（本命令全篇同一支）。
    const auto fr = mkFrame({ 10.0, kNan, 20.0 });
    c.chk("frameP50 先剔 NaN 再按 `p·n` 下标取（n=2 ⟹ p50 = 20；插值口径会给 15，与 p95 那格"
          "不同源）",
        rtgiMotionSharpFrameP50(fr) == 20.0, std::to_string(rtgiMotionSharpFrameP50(fr)));
    c.chk("frameP50 全 NaN → NaN（空集不叫 percentileOf：它对空集给 0.0，那是「宽度 0」的假读数）",
        std::isnan(rtgiMotionSharpFrameP50(mkFrame({ kNan, kNan }))));
}

/// ④ 输出面：`-h` 与窗口常量对账、表头/汇总行/「不适用」那几行在不在。
void checkSharpSurface(Checker& c)
{
    const RtgiMotionSharpWindow w;
    const std::string geo = rtgiMotionSharpGeometryText();
    c.chk("几何回显含窗口全部数值（读表的人必须知道数是屏幕上哪块取的）",
        geo.find(std::to_string(w.colCenter)) != std::string::npos
            && geo.find(std::to_string(w.halfCols)) != std::string::npos
            && geo.find(std::to_string(w.rowBegin)) != std::string::npos
            && geo.find(std::to_string(w.rowEnd)) != std::string::npos
            && geo.find(std::to_string(w.linesPerProfile)) != std::string::npos
            && geo.find("35 条/帧") != std::string::npos,
        geo);
    const std::string usage = usageText();
    // 🔴 这一组是「窗口常量改了而 `-h` 没跟着改」的唯一机器判据：常量改了，usage 里找不到**新**
    // 数值就红（旧数值留着不算数）。窗口不给 flag 的理由（能给 = 能调绿）→ 头注。
    c.chk("-h 讲清边宽列（10–90%）与它是「防糊」的那根秤砣",
        usage.find("边宽") != std::string::npos && usage.find("10–90%") != std::string::npos
            && usage.find("并排读") != std::string::npos);
    c.chk("-h 里的窗口数值与 `RtgiMotionSharpWindow` 的默认值逐枚对账（两处各写一遍迟早漂）",
        usage.find(std::to_string(w.colCenter)) != std::string::npos
            && usage.find("[" + std::to_string(w.colCenter - w.halfCols) + ","
                + std::to_string(w.colCenter + w.halfCols) + "]")
                != std::string::npos
            && usage.find("[" + std::to_string(w.rowBegin) + "," + std::to_string(w.rowEnd) + ")")
                != std::string::npos
            && usage.find("每 **" + std::to_string(w.linesPerProfile) + "**") != std::string::npos
            && usage.find("35 条/帧") != std::string::npos,
        std::to_string(w.colCenter) + "/" + std::to_string(w.halfCols));
    c.chk("-h 写明数据源为什么是 PNG 字节域而不是 raw（否则下一个人先去补 raw 通路）",
        usage.find("kRawReadbackCandidates") != std::string::npos
            && usage.find("rtgi_diffuse_full` 不在名单") != std::string::npos);
    c.chk("-h 写明不可测「各自计数、绝不给 0」与端点守卫的界（0/254）与过浅下界（12 LSB）",
        usage.find("绝不给 0") != std::string::npos && usage.find("≥ 254") != std::string::npos
            && usage.find("12 LSB") != std::string::npos);
    c.chk("-h 写明跨臂只读**配对**那几格（Δ = B − A，>0 = B 更糊）与幸存者偏差",
        usage.find("Δ = B − A") != std::string::npos && usage.find("幸存者偏差") != std::string::npos);

    const cv::Mat face = designFace(700.0, 3.0);
    const auto sharp = rtgiMotionSharpSeries({ face });
    const auto blurred = rtgiMotionSharpSeries({ blurX(face) });
    RtgiMotionReport rep;
    (void)captureStdout([&] { printRtgiMotionSharpSummary(rep, "A", sharp); });
    c.chk("汇总行出「边宽（10–90%）臂 A」+ 三个跨帧分位 + 可测条数 +「读数不是守卫」"
          "（这一列不进退出码，写进每一行免得被读成闸门）",
        rep.text.find("边宽（10–90%）臂 A") != std::string::npos
            && rep.text.find("可测 35/35") != std::string::npos
            && rep.text.find("读数不是守卫") != std::string::npos
            && rep.text.find("不可测：无") != std::string::npos,
        rep.text);
    RtgiMotionReport rep2;
    (void)captureStdout(
        [&] { printRtgiMotionSharpSummary(rep2, "B", sharp, "采集面尺寸 640×360 ≠ 标定尺寸"); });
    c.chk("整列不适用时打「不适用」并把原因原文带上（缺省开的一列不许静默少掉）",
        rep2.text.find("不适用") != std::string::npos
            && rep2.text.find("640×360") != std::string::npos,
        rep2.text);
    RtgiMotionReport rep3;
    (void)captureStdout([&] {
        printRtgiMotionSharpTable(rep3, sharp, blurred, rtgiMotionSharpPair(sharp, blurred));
    });
    c.chk("逐帧表出「Δ = B − A」与「>0 = B 更糊」的表头（符号约定写在表上，不写在源码里）",
        rep3.text.find("Δ = B − A") != std::string::npos && rep3.text.find("B 更糊") != std::string::npos);
    c.chk("逐帧表按帧出行（两臂帧数的 min），并把配对分母与 onlyA/onlyB 一起打出来",
        rep3.text.find("   0 |") != std::string::npos && rep3.text.find("   1 |") == std::string::npos
            && rep3.text.find("两臂都可测 35 条") != std::string::npos
            && rep3.text.find("幸存者偏差的规模") != std::string::npos,
        rep3.text);
    c.chk("表头回显采样窗口那一句（同一支函数 = 唯一出处，不与 -h 各写一份）",
        rep3.text.find(rtgiMotionSharpGeometryText()) != std::string::npos);
}

}  // namespace

void checkEdgeSharpnessAll(Checker& c)
{
    checkSharpSampling(c);
    checkSharpPairing(c);
    checkSharpSurface(c);
}

}  // namespace Knodax::imgqa
