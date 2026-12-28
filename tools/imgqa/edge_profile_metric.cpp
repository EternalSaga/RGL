// edge_profile_metric.cpp —— 剖面上升沿的共用数值层（口径与变异红线 → `edge_profile_metric.h`）。
//
// 本文件不读图、不启引擎、不打印。
//
// ## 搬移纪律（「抽出来共用而没有伤到它」的证据）
// `edgeTransitionSpan` / `edgeMedianRange` / `edgeCrossings` / `edgeCrossingX` 四个函数体的
// **数值本体**逐字来自 `shadow_edge_metric.cpp`（原匿名 namespace 里的 `findTransition`、
// 自由函数 `medianRange`、匿名 `soleCrossing` 的扫描段、`edgePosition` 尾段的插值）。
// 搬前后「非注释行的数值语句多重集差 = 0」；两边的**错误文案留在各自 TU**（那边按「平台窗
// 退化」「个 50% 过零点」等子串被 `selftest_edge.cpp` 逐条钉着），所以它的 selftest 一条
// 不需要改——那条自检现在同时是这次搬移的判据。
//
// ## 失败一律「回不可测」而不是抛（这一条与 shadow 那边刻意不同）
// 那边一条扫描线出一个数，抛 = 整格红，合理；本算子一帧要量几十条剖面，「这条边太糊 / 太吵 /
// 削顶」是**这条剖面的合法读数**（它进失败计数表，而计数表就是交付物之一）。用异常控制流的
// 代价是把整表打断，并把「不可测」与「采集坏了」搅成一锅——后者另有 `kBadProfile` 一格。
// 但绝不给 0：宽度 0 与「没测到」在读者眼里是同一种粉饰。
#include "edge_profile_metric.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>

namespace Knodax::imgqa {

std::optional<EdgeTransitionSpan> edgeTransitionSpan(
    const EdgeProfile& prof, double walkFraction)
{
    const std::size_t n = prof.size();
    if (n < 2)
        return std::nullopt;
    std::vector<double> g(n - 1);
    double gmax = 0.0;
    std::size_t k = 0;
    for (std::size_t i = 0; i + 1 < n; ++i) {
        g[i] = std::abs(prof[i + 1].second - prof[i].second);
        if (g[i] > gmax) {  // 严格 >：并列最大值取**首个**（与搬移前逐字同）
            gmax = g[i];
            k = i;
        }
    }
    if (!(gmax > 0.0))
        return std::nullopt;  // 常函数：定位不出来，但「怎么归因」是调用方的判据
    EdgeTransitionSpan sp;
    sp.lo = k;
    sp.hi = k + 1;
    while (sp.lo > 0 && g[sp.lo - 1] > walkFraction * gmax)
        --sp.lo;
    while (sp.hi + 1 < n && g[sp.hi] > walkFraction * gmax)
        ++sp.hi;
    return sp;
}

std::optional<double> edgeMedianRange(const EdgeProfile& prof, std::size_t lo, std::size_t hi)
{
    const std::size_t n = prof.size();
    lo = std::min(lo, n);
    hi = std::min(hi, n);
    if (hi <= lo)
        return std::nullopt;
    std::vector<double> vals;
    vals.reserve(hi - lo);
    for (std::size_t i = lo; i < hi; ++i)
        vals.push_back(prof[i].second);
    const std::size_t mid = vals.size() / 2;
    std::nth_element(vals.begin(), vals.begin() + static_cast<long>(mid), vals.end());
    const double hiMid = vals[mid];
    if (vals.size() % 2 == 1)
        return hiMid;
    const double loMid = *std::max_element(vals.begin(), vals.begin() + static_cast<long>(mid));
    return 0.5 * (loMid + hiMid);
}

std::vector<EdgeCrossing> edgeCrossings(
    const EdgeProfile& prof, double thr, std::size_t lo, std::size_t hi)
{
    std::vector<EdgeCrossing> out;
    const std::size_t n = prof.size();
    if (n < 2)
        return out;
    lo = std::min(lo, n - 1);
    hi = std::min(hi, n - 1);
    if (hi < lo)
        std::swap(lo, hi);
    for (std::size_t i = lo; i < hi; ++i) {
        const double a = prof[i].second;
        const double b = prof[i + 1].second;
        if ((a >= thr) != (b >= thr))  // 严格符号变化；恰等于阈值的样本归入「已过零」侧
            out.push_back({prof[i].first, prof[i + 1].first, a, b});
    }
    return out;
}

double edgeCrossingX(const EdgeCrossing& c, double thr)
{
    if (c.v1 == c.v0)
        return 0.5 * (c.x0 + c.x1);  // 等值跨零（理论不可达）：中点兜底，不偏左也不偏右
    return c.x0 + (thr - c.v0) * (c.x1 - c.x0) / (c.v1 - c.v0);
}

const char* edgeRiseWidthFailureName(EdgeRiseWidthFailure f)
{
    switch (f) {
    case EdgeRiseWidthFailure::kNone:
        return "可测";
    case EdgeRiseWidthFailure::kBadProfile:
        return "剖面坏";
    case EdgeRiseWidthFailure::kNoGradient:
        return "无梯度";
    case EdgeRiseWidthFailure::kPlateauDegenerate:
        return "平台窗退化";
    case EdgeRiseWidthFailure::kClipped:
        return "触量化端点";
    case EdgeRiseWidthFailure::kTooShallow:
        return "过渡过浅";
    case EdgeRiseWidthFailure::kAmbiguousCrossing:
        return "过零点不唯一";
    case EdgeRiseWidthFailure::kCount:
        break;
    }
    throw std::logic_error(
        "edgeRiseWidthFailureName: kCount 不是分类（把数组长度当分类送进来 = 越界读）");
}

namespace {

/// 归因文案里的数（三位小数，够认即可；口径同 `shadow_edge_metric.cpp` 的 mmStr）。
std::string num3(double v)
{
    std::ostringstream o;
    o.precision(3);
    o << std::fixed << v;
    return o.str();
}

/// 守卫「剖面本身坏」：样本数 / 有限值 / x 严格升序。**坏输入与测不到分开**——前者说明
/// 取数或窗口坏了，后者是这条边的性质；混在一格里会让「采到 NaN」被读成「边太糊」。
std::string badProfileReason(const EdgeProfile& prof, std::size_t plateauMinSamples)
{
    const std::size_t need = 2 * plateauMinSamples + 3;
    if (prof.size() < need)
        return "edgeRiseWidth: 剖面样本 " + std::to_string(prof.size()) + " < "
            + std::to_string(need) + "（两侧平台各 " + std::to_string(plateauMinSamples)
            + " 个样本 + 至少一段过渡都放不下 = 窗口摆错了，不是边糊了）";
    for (std::size_t i = 0; i < prof.size(); ++i) {
        if (!std::isfinite(prof[i].first) || !std::isfinite(prof[i].second))
            return "edgeRiseWidth: 剖面第 " + std::to_string(i) + " 个样本不是有限值——NaN 会污染"
                   "梯度、中位数与插值，绝不许让它参与定位（上游取数坏了，先查采集）";
        if (i > 0 && !(prof[i].first > prof[i - 1].first))
            return "edgeRiseWidth: 剖面 x 不严格升序（第 " + std::to_string(i) + " 个样本 ≤ 前一个）"
                   "——扫描方向乱了，或两条线被拼进同一条剖面；在这种序列上插值出的宽度没有意义";
    }
    return {};
}

/// 守卫「有没有梯度」。常函数的文案按电平给归因提示：全黑与全亮的处置不同。
bool failNoGradient(const EdgeProfile& prof, EdgeRiseWidth& out)
{
    out.failure = EdgeRiseWidthFailure::kNoGradient;
    const double level = prof.empty() ? 0.0 : prof[0].second;
    out.message = "edgeRiseWidth: 剖面在窗口内是常函数（电平 ≡ " + num3(level) + "，最大梯度 = 0）"
        "——找不到上升沿：要么窗口整幅落在平台上（该重摆窗口），要么这条边已被抹平到 8bit 看不出"
        "梯度（那正是本列要防的形态，但**宽度无从给出**：编一个数比不给数坏得多）";
    return false;
}

/// 守卫「平台窗 + 量化端点 + 过渡深度」：填好 `out.low/high`，任一失败写 message 回 false。
/// 🔴 端点在过浅**之前**判：削顶时上平台被压平，平台差可能仍然很大（分母却已经是截出来的假值），
/// 先判过浅会让这种剖面以「过渡够高」的身份蒙过去出数。
bool failPlateaus(const EdgeProfile& prof, const EdgeTransitionSpan& span,
    const EdgeRiseWidthSpec& spec, EdgeRiseWidth& out)
{
    const std::size_t n = prof.size();
    const std::size_t upCount = span.lo;
    const std::size_t downCount = n - (span.hi + 1);
    if (upCount < spec.plateauMinSamples || downCount < spec.plateauMinSamples) {
        out.failure = EdgeRiseWidthFailure::kPlateauDegenerate;
        out.message = "edgeRiseWidth: 平台窗退化（上游 " + std::to_string(upCount) + " 样本 / 下游 "
            + std::to_string(downCount) + " 样本，各需 " + std::to_string(spec.plateauMinSamples)
            + "）——过渡区几乎占满窗口，0%/100% 电平量不出来。要么窗口该重摆，要么这条边真的比"
              "窗口还宽：后者只能报「> 窗口」，报一个等于窗口宽度的数就是假读数";
        return false;
    }
    const auto medUp = edgeMedianRange(prof, 0, span.lo);
    const auto medDown = edgeMedianRange(prof, span.hi + 1, n);
    if (!medUp || !medDown) {  // 上一步已按样本数挡过；这一兜是为了本函数不依赖上一步的顺序
        out.failure = EdgeRiseWidthFailure::kPlateauDegenerate;
        out.message = "edgeRiseWidth: 平台窗退化（平台区间为空，中位数无从谈起）";
        return false;
    }
    out.low = std::min(*medUp, *medDown);
    out.high = std::max(*medUp, *medDown);
    if (spec.guardQuantization && (out.low <= spec.quantLo || out.high >= spec.quantHi)) {
        out.failure = EdgeRiseWidthFailure::kClipped;
        out.message = "edgeRiseWidth: 剖面触到量化端点（0% 平台中位数 " + num3(out.low)
            + "、100% 平台中位数 " + num3(out.high) + "；守卫界 = ≤" + num3(spec.quantLo) + " 或 ≥"
            + num3(spec.quantHi) + "）——8-bit 交付链上贴 0 是压黑、贴 254 是削顶，而**平台差正是"
              "10–90% 的分母**：分母被截出来的宽度不可信，这条剖面不给数";
        return false;
    }
    if (out.high - out.low < spec.minRise) {
        out.failure = EdgeRiseWidthFailure::kTooShallow;
        out.message = "edgeRiseWidth: 过渡过浅（平台差 " + num3(out.high - out.low) + " < 下界 "
            + num3(spec.minRise) + "，与剖面同单位）——这么浅的「边」是噪声级的：10%/90% 两个阈值"
            "离平台只剩一两格，宽度会被平台噪声搬走。不给数";
        return false;
    }
    return true;
}

/// 守卫「两个阈值各恰一个过零」+ 出宽度。走廊 = 过渡区向两侧各外扩 `corridorPadSamples`
/// 个样本（为什么必须外扩 → 头注「有意偏离」那段，带 1.1774σ vs 1.2816σ 的闭式）。
bool failCrossings(const EdgeProfile& prof, const EdgeTransitionSpan& span,
    const EdgeRiseWidthSpec& spec, EdgeRiseWidth& out)
{
    const std::size_t n = prof.size();
    const std::size_t lo
        = span.lo > spec.corridorPadSamples ? span.lo - spec.corridorPadSamples : 0;
    const std::size_t hi = std::min(n - 1, span.hi + spec.corridorPadSamples);
    const double rise = out.high - out.low;
    const double tLow = out.low + spec.lowFrac * rise;
    const double tHigh = out.low + spec.highFrac * rise;
    const auto cLow = edgeCrossings(prof, tLow, lo, hi);
    const auto cHigh = edgeCrossings(prof, tHigh, lo, hi);
    if (cLow.size() != 1 || cHigh.size() != 1) {
        std::ostringstream o;
        o << "edgeRiseWidth: 过零点不唯一（走廊 = 样本 [" << lo << "," << hi << "]，由过渡区 ["
          << span.lo << "," << span.hi << "] 向两侧各外扩 " << spec.corridorPadSamples
          << "；10% 阈 " << num3(tLow) << " 找到 " << cLow.size() << " 个、90% 阈 " << num3(tHigh)
          << " 找到 " << cHigh.size() << " 个，各需恰 1 个）——0 个 = 窗口没把整条上升沿包进来；"
          << ">1 个 = 走廊里还有第二枚边，或平台噪声摆到了阈值电平上。两种都不许「取第一个」："
             "那等于把另一枚边当这条的宽度";
        out.failure = EdgeRiseWidthFailure::kAmbiguousCrossing;
        out.message = o.str();
        return false;
    }
    out.xLow = edgeCrossingX(cLow[0], tLow);
    out.xHigh = edgeCrossingX(cHigh[0], tHigh);
    // 先减后取绝对值：扫描方向反过来（亮→暗 vs 暗→亮）是同一条边，宽度必须逐位不变。
    out.width = std::abs(out.xHigh - out.xLow);
    out.failure = EdgeRiseWidthFailure::kNone;
    out.message.clear();
    return true;
}

}  // namespace

EdgeRiseWidth edgeRiseWidth(const EdgeProfile& prof, const EdgeRiseWidthSpec& spec)
{
    EdgeRiseWidth out;
    if (const auto bad = badProfileReason(prof, spec.plateauMinSamples); !bad.empty()) {
        out.failure = EdgeRiseWidthFailure::kBadProfile;
        out.message = bad;
        return out;
    }
    const auto span = edgeTransitionSpan(prof, spec.walkFraction);
    if (!span)
        (void)failNoGradient(prof, out);
    else if (failPlateaus(prof, *span, spec, out))
        (void)failCrossings(prof, *span, spec, out);
    return out;
}

}  // namespace Knodax::imgqa
