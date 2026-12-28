// rtgi_dolly_report.cpp —— `imgqa rtgi-dolly` 的**派生读数 + 出表 + summary**（不判任何东西）。
//
// 缝 = 「算数并摆出来」（本文件）vs「判它能不能信」（`rtgi_dolly_guards.cpp`）。切这一刀的不是
// 行数，是「口径」与「判据」两种改动频率完全不同：表的列一换就是换口径（要连文档一起改），
// 守卫的红线随仪器演进反复改。先例 = `temporal_tail_camera.cpp`、`rtgi_grid_judge.cpp`。
//
// ## 「dolly 会让亮度真的变」这个混淆是怎么拆的（任务单第 2 条的口径选择）
//
// 沿视线推进时**没有任何一帧是「不该变」的**：可见面积 ∝ 1/depth²，透视在变、去遮挡在变。
// 于是相邻帧的 meanLuma 差里混着两笔账：「本该变的」（几何）与「时域链没跟上的」（闪烁/滞后）。
// 只看相邻帧差就会把前者读成闪烁。本命令**两种口径都出**，因为它们各自漏掉的失效不重叠：
//
//   (a) **同档位静态参考**：同一档位再沉降 `--ref-warm` 帧采一张 = 「这个位姿收敛后该是多少」。
//       `Δ(a) = meanLuma_dynamic − meanLuma_static` 把几何台阶显式化（静态那条本来就有这一档），
//       剩下的才是「运动中的偏离」。
//       ⚠ 它**分不开**「时域滞后」与「去遮挡露出的新内容」——两者都表现为运动帧偏离静态参考。
//         所以 Δ(a) 是「运动偏离」的总量纲，不是闪烁的同义词。它另有一职：G6 的静态端。
//   (b) **往返（进场 vs 出场）**：同一档位采两次，位姿**逐位相同**（位移由下标乘出来 →
//       `rtgiDollyDistance` 头注 ①）⟹ 几何完全同构 ⟹ `Δ(b) = in − out` 只剩时域链的状态差。
//       ⚠ 它是**相对**量：整条链若系统偏亮/偏暗，往返差看不见；所以它替不了 (a)。
//
// 只做 (a) 会把「滞后」与「新内容」并成一个数；只做 (b) 会把「系统性偏离」读成零。合起来才
// 能回答「相邻帧那零点几 LSB 里有多少是时域链的账」。两条腿的代价也差得远：(b) 免费（同一批
// 采集里多走一遍阶梯），(a) 每档多花 `--ref-warm` 帧 ⟹ 默认都跑，(a) 可以关掉，而关掉会让
// G6 失去静态端（那条守卫自己会说「判不了」，不会假装绿）。
//
// 滞后比 `lag/signal` 是 Δ(a) 的**归一化**版：分母 = 「相邻两档收敛态之间有多远」（一档的静态
// 台阶），所以它读的是「这一行离它的收敛态有几档远」。绝对 LSB 数在 `--step` 一变之后不可比，
// 而这个比值跨 step 可比——这是它存在的唯一理由。分母不足（两档看起来一样）或首档（没有前一档）
// 时是 **NaN**，由打印层出「—」。
//
// ## 没有任何画质阈值
//
// 本文件除了 NaN 纪律一个比较都不做。所有「线」在 `rtgi_dolly_guards.cpp`。
#include "rtgi_dolly.h"

#include "imgqa.h"
#include "rtgi_dolly_metric.h"
#include "rtgi_motion_metric.h"  // 字节域 luma 的统计算子 + 边缘带（唯一出处，不抄第二份）
#include "temporal_residual.h"   // sobelAbsGrad

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

/// 滞后比值分母的下限（LSB）：两档的静态参考看起来一样时，比值就是把噪声放大成读数。
/// 0.05 LSB 不是画质线，是「PNG 的 8bit 上这一点都显不出来」的量级（1 LSB 是字节域的最小格）。
constexpr double kSignalFloorLsb = 0.05;

/// 档位 → 静态参考图。往返腿上每个档位只有一张参考，所以这个映射是单值的。
std::map<int, const cv::Mat*> refIndex(const std::vector<RtgiDollyShot>& ref)
{
    std::map<int, const cv::Mat*> m;
    for (const auto& s : ref)
        m[s.pose] = &s.luma;
    return m;
}

const cv::Mat* refLuma(const std::map<int, const cv::Mat*>& byPose, int pose)
{
    const auto it = byPose.find(pose);
    return it == byPose.end() ? nullptr : it->second;
}

/// 一行的「帧内」读数：全屏均值 / 空间噪声 / 相邻行差 / 边缘带。
/// 拆出 `legStats` 的理由 = 让「帧内量」与「静态参考量」各自可读；口径不变。
void fillFrameStats(RtgiDollyRowStat& r, const cv::Mat& luma, const cv::Mat* prev, bool temporal,
    double edgePct)
{
    const auto clip = rtgiClipFractions(luma);
    r.clipHi = clip.first;
    r.clipLo = clip.second;
    r.mean = rtgiMeanLuma(luma);
    r.noise = rtgiSpatialNoise(luma);
    r.adj = temporal && prev != nullptr ? rtgiTemporalResidual(luma, *prev) : kNaN;
    // 边缘带定在**本行自身**梯度上（本量具无参考图，口径同 rtgi-motion 的差别 ①）
    const RtgiMotionBand band = rtgiEdgeBand(sobelAbsGrad(luma), edgePct);
    r.bandPx = band.pixels;
    r.bandNoise = band.empty() ? kNaN : rtgiSpatialNoise(luma, band.mask);
    r.bandAdj = temporal && prev != nullptr && !band.empty()
        ? rtgiTemporalResidual(luma, *prev, band.mask)
        : kNaN;
}

/// 一行的「静态参考」读数（口径 (a)/(b)）：参考均值、Δ(a)、滞后、信号、比值。
/// `before` 缺 = 首档没有「前一档」⟹ 分母无从取：只出 lag，比值 NaN（不是 0，也不是 lag/lag=1）。
void fillRefStats(RtgiDollyRowStat& r, const cv::Mat& luma, int pose,
    const std::map<int, const cv::Mat*>& byPose)
{
    const cv::Mat* self = refLuma(byPose, pose);
    if (self == nullptr || self->empty()) {
        r.refMean = r.delta = r.lag = r.signal = r.ratio = kNaN;
        return;
    }
    r.refMean = rtgiMeanLuma(*self);
    r.delta = r.mean - r.refMean;
    const cv::Mat* before = refLuma(byPose, pose - 1);
    if (before == nullptr || before->empty()) {
        r.lag = rtgiTemporalResidual(luma, *self);
        r.signal = r.ratio = kNaN;
        return;
    }
    const RtgiLagStat lg = rtgiLagStat(luma, *self, *before, kSignalFloorLsb);
    r.lag = lg.lag;
    r.signal = lg.signal;
    r.ratio = lg.ratio;
}

/// 一条腿的逐行读数。`temporal` = 要不要算「与上一行的差」（静态参考腿不算：它行与行之间
/// 隔着整条阶梯的位姿变化，那个差没有「相邻帧」的含义）。
std::vector<RtgiDollyRowStat> legStats(const std::vector<RtgiDollyShot>& shots, bool temporal,
    const std::map<int, const cv::Mat*>& byPose, double edgePct)
{
    std::vector<RtgiDollyRowStat> out;
    out.reserve(shots.size());
    for (size_t k = 0; k < shots.size(); ++k) {
        const RtgiDollyShot& s = shots[k];
        RtgiDollyRowStat r;
        fillFrameStats(r, s.luma, k > 0 ? &shots[k - 1].luma : nullptr, temporal, edgePct);
        fillRefStats(r, s.luma, s.pose, byPose);
        out.push_back(r);
    }
    return out;
}

std::vector<double> pick(const std::vector<RtgiDollyRowStat>& rows, double RtgiDollyRowStat::*f)
{
    std::vector<double> v;
    v.reserve(rows.size());
    for (const auto& r : rows)
        v.push_back(r.*f);
    return v;
}

void summaryLine(RtgiDollyReport& r, const char* label, const std::vector<double>& xs)
{
    const RtgiSummary s = rtgiSummarize(xs);
    r.print("    %-24s n=%-3lld mean=%10s absMean=%10s std=%9s p50=%10s p99=%10s max=%10s\n",
        label, static_cast<long long>(s.n), rtgiDollyNum(s.mean).c_str(),
        rtgiDollyNum(s.absMean).c_str(), rtgiDollyNum(s.stddev).c_str(),
        rtgiDollyNum(s.p50).c_str(), rtgiDollyNum(s.p99).c_str(), rtgiDollyNum(s.max).c_str());
}

/// 往返配对（口径 (b)）：每个进场档位找**同档位**的出场行，`in − out`。
/// 配不上的（单向跑 / 阶梯不含出场）返回空，由调用侧出「无数」而不是出 0。
/// `worstPose` 带回「绝对值最大的那一对」的档位（只作定位，不作判据）。
std::vector<double> roundTrip(const std::vector<RtgiDollyShot>& dyn,
    const std::vector<RtgiDollyRowStat>& stats, int* worstPose)
{
    std::vector<double> v;
    double worst = 0.0;
    for (size_t k = 0; k < dyn.size(); ++k) {
        if (dyn[k].leg != RtgiDollyLeg::In)
            continue;
        for (size_t m = k + 1; m < dyn.size(); ++m)
            if (dyn[m].leg == RtgiDollyLeg::Out && dyn[m].pose == dyn[k].pose) {
                const double d = stats[k].mean - stats[m].mean;
                v.push_back(d);
                if (worstPose != nullptr && std::abs(d) >= worst) {
                    worst = std::abs(d);
                    *worstPose = dyn[k].pose;
                }
                break;
            }
    }
    return v;
}

void printDynTable(RtgiDollyReport& r, const char* name, const RtgiDollyArm& arm,
    const RtgiDollyStats& s)
{
    r.print("\n── 臂 %s：动态腿（byte 域 luma，LSB；「—」= 无定义：首行无前帧 / 空带 / 参考腿没采）"
            "──\n",
        name);
    r.print("   行 | 腿 | 档 | 位移(请求) | 引擎回显 position                | 帧号 |"
            " dwell | 帧距 | meanLuma |   相邻Δ |    spN | 削顶/黑 |  带px |  带spN |   带Δ |"
            " 参考mean |    Δ(a) | lag/sig\n");
    for (size_t k = 0; k < arm.dyn.size(); ++k) {
        const RtgiDollyShot& h = arm.dyn[k];
        const RtgiDollyRowStat& st = s.dyn[k];
        r.print("  %3zu | %3s | %2d | %s | (%s %s %s) | %6u | %4u | %4s | %8s | %9s |"
                " %6s | %s | %6lld | %6s | %6s | %9s | %8s | %7s\n",
            k, rtgiDollyLegName(h.leg), h.pose, rtgiDollyNum(h.dist, 6).c_str(),
            rtgiDollyNum(h.echoedPos[0], 6).c_str(), rtgiDollyNum(h.echoedPos[1], 6).c_str(),
            rtgiDollyNum(h.echoedPos[2], 6).c_str(), h.anchor, h.dwell,
            (h.gap == 0 ? "-" : rtgiDollyNum(static_cast<double>(h.gap), 0).c_str()),
            rtgiDollyNum(st.mean).c_str(), rtgiDollyNum(st.adj).c_str(),
            rtgiDollyNum(st.noise).c_str(),
            (rtgiDollyNum(st.clipHi, 3) + "/" + rtgiDollyNum(st.clipLo, 3)).c_str(),
            static_cast<long long>(st.bandPx),
            rtgiDollyNum(st.bandNoise).c_str(), rtgiDollyNum(st.bandAdj).c_str(),
            rtgiDollyNum(st.refMean).c_str(), rtgiDollyNum(st.delta).c_str(),
            rtgiDollyNum(st.ratio).c_str());
    }
    r.print("   「帧号」= 我们请求并由引擎闸门兑现的绝对帧锚（锚点已被越过时 /shotburst 直接抛，"
            "走不到打印）；「dwell」= 锚点 − 写完机位后读回的帧计数（本行的历史深度，分辨率 ±1 帧）；"
            "「帧距」首行无上一行 ⟹ `-`；「位移(请求)」只是命令行值，守卫 G1 吃的是**回显坐标**；"
            "「削顶/黑」= ≥254 与 ==0 的像素占比（G5 用它拦整幅削顶）\n");
}

void printRefTable(RtgiDollyReport& r, const char* name, const RtgiDollyArm& arm,
    const RtgiDollyStats& s, const RtgiDollyPlan& plan)
{
    if (arm.ref.empty()) {
        r.print("  静态参考腿：**未采**（--ref-warm 0）⟹ Δ(a) 列与 G6 的静态端都没有数\n");
        return;
    }
    r.print("── 臂 %s：静态参考腿（每档沉降 %u 帧；口径 (a) 的参考 + G6 的静态端）──\n", name,
        plan.refWarm);
    r.print("    档 | 位移 | 帧号 | dwell | meanLuma |     spN | 削顶/黑 |  带px |   带spN\n");
    for (size_t j = 0; j < arm.ref.size(); ++j) {
        r.print("   %3d | %s | %6u | %5u | %8s | %7s | %9s | %6lld | %6s\n", arm.ref[j].pose,
            rtgiDollyNum(arm.ref[j].dist, 6).c_str(), arm.ref[j].anchor, arm.ref[j].dwell,
            rtgiDollyNum(s.ref[j].mean).c_str(), rtgiDollyNum(s.ref[j].noise).c_str(),
            (rtgiDollyNum(s.ref[j].clipHi, 3) + "/" + rtgiDollyNum(s.ref[j].clipLo, 3)).c_str(),
            static_cast<long long>(s.ref[j].bandPx), rtgiDollyNum(s.ref[j].bandNoise).c_str());
    }
}

void printProbeTable(RtgiDollyReport& r, const RtgiDollyArm& arm, const RtgiDollyStats& s,
    const RtgiDollyPlan& plan)
{
    if (arm.probe.empty())
        return;
    r.print("── 探针腿（G6 的「历史死了」那一端；--probe = %s 世界单位，带符号）──\n",
        rtgiDollyNum(plan.probeDist, 4).c_str());
    r.print("    行 | 腿 | 位移 | 帧号 | dwell | meanLuma |  沉降差 |     spN | 削顶/黑\n");
    for (size_t j = 0; j < arm.probe.size(); ++j) {
        r.print("   %3zu | %12s | %s | %6u | %5u | %8s | %7s | %7s | %9s\n", j,
            rtgiDollyLegName(arm.probe[j].leg), rtgiDollyNum(arm.probe[j].dist, 6).c_str(),
            arm.probe[j].anchor, arm.probe[j].dwell,
            rtgiDollyNum(s.probe[j].mean).c_str(), rtgiDollyNum(s.probe[j].adj).c_str(),
            rtgiDollyNum(s.probe[j].noise).c_str(),
            (rtgiDollyNum(s.probe[j].clipHi, 3) + "/" + rtgiDollyNum(s.probe[j].clipLo, 3))
                .c_str());
    }
    r.print("   ⚠ 这一腿**不是**被测量，是量具自己的标定端；它的绝对值不进任何结论，"
            "只用来问「动态腿离哪一端更近」（G6）。「沉降差」= 大跳首帧与同位姿沉降帧的差\n");
}

}  // namespace

RtgiDollyStats computeRtgiDollyStats(const RtgiDollyArm& arm, const RtgiDollyPlan& plan)
{
    const std::map<int, const cv::Mat*> byPose = refIndex(arm.ref);
    RtgiDollyStats s;
    s.dyn = legStats(arm.dyn, true, byPose, plan.edgePct);
    s.ref = legStats(arm.ref, false, byPose, plan.edgePct);
    s.probe = legStats(arm.probe, true, byPose, plan.edgePct);
    return s;
}

void printRtgiDollyArm(RtgiDollyReport& r, const char* name, const RtgiDollyArm& arm,
    const RtgiDollyStats& s, const RtgiDollyPlan& plan)
{
    printDynTable(r, name, arm, s);
    printRefTable(r, name, arm, s, plan);
    printProbeTable(r, arm, s, plan);

    r.print("── 臂 %s：summary（全屏 / 边缘带；LSB。🔴 只出数，不设画质线）──\n", name);
    summaryLine(r, "全屏 相邻|Δluma|", pick(s.dyn, &RtgiDollyRowStat::adj));
    summaryLine(r, "边缘带 相邻|Δluma|", pick(s.dyn, &RtgiDollyRowStat::bandAdj));
    summaryLine(r, "全屏 spN", pick(s.dyn, &RtgiDollyRowStat::noise));
    summaryLine(r, "边缘带 spN", pick(s.dyn, &RtgiDollyRowStat::bandNoise));
    summaryLine(r, "meanLuma 全程", pick(s.dyn, &RtgiDollyRowStat::mean));
    summaryLine(r, "削顶占比(≥254)", pick(s.dyn, &RtgiDollyRowStat::clipHi));
    summaryLine(r, "压黑占比(==0)", pick(s.dyn, &RtgiDollyRowStat::clipLo));
    summaryLine(r, "Δ(a) 动态−同档参考", pick(s.dyn, &RtgiDollyRowStat::delta));
    summaryLine(r, "lag/signal 滞后比", pick(s.dyn, &RtgiDollyRowStat::ratio));
    int worstPose = -1;
    const std::vector<double> rt = roundTrip(arm.dyn, s.dyn, &worstPose);
    if (rt.empty())
        r.print("    Δ(b) 进场−出场：本次**没有**可配对的出场行（--no-roundtrip）⟹ 往返口径无数\n");
    else {
        summaryLine(r, "Δ(b) 进场−出场(同档)", rt);
        const RtgiSummary rs = rtgiSummarize(rt);
        r.print("    Δ(b) 绝对值最大 = %s LSB（档位 %d；负 = 出场比进场**暗**）｜"
                "同档位姿两腿逐位相同由 G1 的回显位移核对\n",
            rtgiDollyNum(std::abs(rs.mean) > std::abs(rs.max) ? rs.mean : rs.max).c_str(),
            worstPose);
    }
}

const char* rtgiDollyLegName(RtgiDollyLeg leg)
{
    switch (leg) {  // 穷尽 switch 不写 default（AGENTS 哲学第 4 条：漏分支由编译器点名）
    case RtgiDollyLeg::In:
        return "进场";
    case RtgiDollyLeg::Out:
        return "出场";
    case RtgiDollyLeg::Static:
        return "静态";
    case RtgiDollyLeg::ProbeHop:
        return "探针大跳";
    case RtgiDollyLeg::ProbeSettled:
        return "探针沉降";
    }
    return "?";
}

std::string rtgiDollyNum(double v, int digits)
{
    if (std::isnan(v))
        return "—";
    char b[48];
    std::snprintf(b, sizeof b, "%.*f", digits, v);
    return b;
}

}  // namespace Knodax::imgqa
