// selftest_edge_profile.cpp —— **共用数值层**的闭式自检：被测 = `edge_profile_metric.cpp`
// （四件共用基元 + 新算子 `edgeRiseWidth`）。消费那一层（边宽列的采样 / 配对 / 输出面）在
// `selftest_edge_sharpness.cpp` —— 分文件的判据 = **被测层**：共用层坏了，`shadow-edge-ruler`
// 与边宽列两台仪器一起不可比，而没有任何一条既有判据会红（它们比的是各自的界）；而采样/配对
// 坏了只脏一台。两种红了排查路径不重叠。（行数只是顺带：合在一起是 502 代码行 > 500 红线。）
//
// 入口 `checkEdgeProfileAll` 挂在 `checkRtgiMotionAll` 体内（`cmdSelftest` 已正好 120 代码行
// 上限；先例 = `checkRtgiDollyAll` / `checkRtgiGatesAll`）。全部闭式：不读图、不启引擎、不碰磁盘。
//
// ## 分段与被测算子
//   ① `checkPrimitiveSpan` / `checkPrimitiveMedian` / `checkPrimitiveCrossings` /
//      `checkPrimitiveInterp` = 四件基元本体（过渡区定位 / 平台中位数 / 过零扫描 / 亚像素插值；
//      一件一段 = 缝与被测函数同轴）。🔴 这一段同时是「把 `shadow_edge_metric.cpp` 的数值本体抽到
//      共用层而没有伤到它」的**第二半**判据：前半是它自己那批自检一条不红（`selftest_edge.cpp`
//      按归因子串逐条钉着，本次一字未改），这一段钉的是搬过来的实现本身。
//   ② `checkRiseWidthClosedForm` / `checkRiseWidthFailures` = 新算子的**闭式锚**与**六类失败**。
//      闭式两条：线性斜坡宽度 = 0.8·W（斜率恒定 ⟹ 10%/90% 两个电平必然落在 0.1W/0.9W 处，插值
//      口径对不对这一格直接见血）；高斯边宽度 = 2·Φ⁻¹(0.9)·σ = 2.5631σ（Φ⁻¹ 在自检里用二分**独立
//      解方程**求出，不抄常数、也不复用被测函数的插值代码）。
//      失败侧的红线：六类**两两文案不同**、且**任何一条都不给宽度**。
//
// ## 变异红线（哪个变异让我红；已实跑过一轮，逐条读数见本轮交付说明）
//   · ① 的 argmax 由 `>` 改 `>=` → 「并列梯度取首个」红（两枚等高的边会跳到第二枚上定位）。
//   · ① 的中位数换成 max → 「平台里叠一枚尖峰」红（阈值被搬走，宽度跟着假）。
//   · ① 的严格符号变化写成 `>`（== 归未过零侧）→ 「样本恰等于阈值」那条括号段红。
//   · ① 的插值退化成取左端点 → 线性斜坡 0.8·W 红（误差到 step 量级）+ 高斯 2.5631σ 红。
//   · ② 的端点守卫删掉、或界从 `≤0 / ≥254` 弱化成 `<0 / >254` → 「上平台 255 必须不可测」红。
//   · ② 的走廊外扩挪到 0 → 高斯 σ=2 那条红（两个阈值都在 0.5·gmax 核心外 = 头注那条偏离的本体）。
//   · ② 把「不可测」也写成宽度 0 / 让某类失败复用别类文案 → 「六条一律 measured()==false」与
//      「文案两两不同」红。
//   （消费侧的变异红线（补 0、池化、Δ 反号、窗口常量与 `-h` 对账）→ `selftest_edge_sharpness.cpp`。）
#include "selftest.h"

#include "edge_profile_metric.h"
#include "rtgi_motion_sharpness.h"

#include <cmath>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Knodax::imgqa {
namespace {

constexpr double kNan = kRtgiMotionNaN;

/// 整数格点上的剖面：`xs[i] = i`（`step` 非 1 时给小数坐标，验证本层不认识单位）。
/// 约定与 `shadow_edge_metric.cpp` 的取数一致：`i ≤ rampLo` 是上平台、`i ≥ rampHi` 是下平台，
/// 故过渡梯度段 = [rampLo, rampHi − 1]，共 rampHi − rampLo 段。
[[nodiscard]] EdgeProfile rampProfile(std::size_t n, std::size_t rampLo, std::size_t rampHi,
    double low, double high, double step = 1.0)
{
    EdgeProfile prof;
    prof.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double v = i <= rampLo ? low
            : i >= rampHi                ? high
                                         : low + (high - low) * static_cast<double>(i - rampLo)
                    / static_cast<double>(rampHi - rampLo);
        prof.emplace_back(static_cast<double>(i) * step, v);
    }
    return prof;
}

/// 常函数剖面（x **仍严格升序**）：坏输入的守卫只认「电平没变化」，不许让「x 全相同」替它
/// 把这条判成 kBadProfile —— 那是两条不同守卫互相顶掉，测了个寂寞。
[[nodiscard]] EdgeProfile flatProfile(std::size_t n, double level)
{
    EdgeProfile prof;
    prof.reserve(n);
    for (std::size_t i = 0; i < n; ++i)
        prof.emplace_back(static_cast<double>(i), level);
    return prof;
}

/// 两枚**梯度幅值相等**的边（上升段 5..9、下降段 19..23，各 40 LSB/样本），中间隔一段平台。
/// 存在的理由 = 造出「并列最大梯度」这一形态：`>` 与 `>=` 的差别只在并列时看得见。
[[nodiscard]] EdgeProfile twoEdgeProfile()
{
    EdgeProfile prof;
    for (std::size_t i = 0; i < 37; ++i) {
        const double v = i <= 5
            ? 30.0
            : (i <= 10 ? 30.0 + 40.0 * static_cast<double>(i - 5)
                       : (i <= 19 ? 230.0
                                  : (i <= 24 ? 230.0 - 40.0 * static_cast<double>(i - 19) : 30.0)));
        prof.emplace_back(static_cast<double>(i), v);
    }
    return prof;
}

[[nodiscard]] std::string spanText(const std::optional<EdgeTransitionSpan>& sp)
{
    return sp ? std::to_string(sp->lo) + ".." + std::to_string(sp->hi) : std::string("nullopt");
}

/// 标准正态 CDF（自检侧的**独立**实现：erf 走 libm，与被测函数的线性插值不同源）。
[[nodiscard]] double normCdf(double z) { return 0.5 * (1.0 + std::erf(z / std::sqrt(2.0))); }

/// Φ⁻¹(0.9) 由二分**解方程**求出（不抄 1.2815516 那个常数：抄来的常数错了也算「闭式」）。
[[nodiscard]] double normInv09()
{
    double lo = 0.0, hi = 3.0;
    for (int it = 0; it < 200; ++it) {
        const double mid = 0.5 * (lo + hi);
        if (normCdf(mid) < 0.9)
            lo = mid;
        else
            hi = mid;
    }
    return 0.5 * (lo + hi);
}

/// 基元①：过渡区定位（argmax 的首个最大梯度 + 向两侧走行）。
void checkPrimitiveSpan(Checker& c)
{
    // 斜坡 10→16（6 段，斜率恒定）：argmax 取**首个**最大段 = 10；右走行到 g=0 的前一段 = 16。
    const auto sp = edgeTransitionSpan(rampProfile(37, 10, 16, 30.0, 230.0), 0.5);
    c.chk("基元①：过渡区 = [首个最大梯度段, 走行终点]（闭式 10..16）",
        sp && sp->lo == 10 && sp->hi == 16, spanText(sp));
    // 并列最大梯度取**首个**：`>` 改成 `>=` 会把过渡区搬到第二枚边 ⟹ 这条红。
    const auto sp2 = edgeTransitionSpan(twoEdgeProfile(), 0.5);
    c.chk("基元①：并列最大梯度取**首个**（argmax 的 `>` 改 `>=` 会定位到第二枚边）",
        sp2 && sp2->lo == 5 && sp2->hi == 10, spanText(sp2));
    c.chk("基元①：常函数 → nullopt（本层不猜「算不算失败」，那是调用方的判据）",
        !edgeTransitionSpan(flatProfile(20, 100.0), 0.5).has_value());
    c.chk("基元①：样本数 < 2 → nullopt（不抛：坏输入的归因也归调用方）",
        !edgeTransitionSpan(EdgeProfile { { 0.0, 1.0 } }, 0.5).has_value());
}

/// 基元②：平台中位数（**不是**均值/最大值——平台里混进过渡尾巴或污染样本时阈值会被搬走）。
void checkPrimitiveMedian(Checker& c)
{
    const EdgeProfile ev = { { 0, 10 }, { 1, 20 }, { 2, 30 }, { 3, 40 } };
    c.chk("基元②：偶数个样本取中间两者均值（闭式 25）", edgeMedianRange(ev, 0, 4).value_or(-1) == 25.0);
    const EdgeProfile odd = { { 0, 10 }, { 1, 20 }, { 2, 30 } };
    c.chk("基元②：奇数个样本取中间那个（闭式 20）", edgeMedianRange(odd, 0, 3).value_or(-1) == 20.0);
    const EdgeProfile spike = { { 0, 10 }, { 1, 10 }, { 2, 10 }, { 3, 10 }, { 4, 90 } };
    c.chk("基元②：平台里叠一枚尖峰 → 中位数仍是 10（均值 26 / max 90 都会把 10–90% 的阈值搬走）",
        edgeMedianRange(spike, 0, 5).value_or(-1) == 10.0);
    c.chk("基元②：空区间 [3,3) → nullopt（不是 0：0 是合法电平，「无从取数」必须可区分）",
        !edgeMedianRange(odd, 3, 3).has_value());
}

/// 基元③：阈值过零扫描（严格符号变化；返回**全部**括号段，「几个算失败」归调用方）。
void checkPrimitiveCrossings(Checker& c)
{
    // 恰等于阈值的样本归「已过零」侧 ⟹ 括号段在**该样本之前**那一段。
    const EdgeProfile thr10 = { { 0, 0 }, { 1, 10 }, { 2, 20 }, { 3, 30 } };
    const auto cr = edgeCrossings(thr10, 10.0, 0, 3);
    c.chk("基元③：样本恰等于阈值归「已过零」侧 ⟹ 括号段 = [x0,x1]（写成 `>` 会挪到 [x1,x2]）",
        cr.size() == 1 && cr[0].x0 == 0.0 && cr[0].x1 == 1.0, std::to_string(cr.size()));
    const EdgeProfile wavy = { { 0, 0 }, { 1, 20 }, { 2, 0 }, { 3, 20 } };
    c.chk("基元③：多个过零**全部**返回（0→20→0→20 摆过 10 三次；「取第一个」= 把另一枚边当宽度）",
        edgeCrossings(wavy, 10.0, 0, 3).size() == 3);
    c.chk("基元③：lo/hi 越界夹到 [0,n−1] 不抛（越界是调用方的下标算术，不是坏剖面）",
        edgeCrossings(thr10, 10.0, 99, 999).empty() && edgeCrossings(wavy, 10.0, 0, 99).size() == 3);
    c.chk("基元③：区间容不下一对样本（lo==hi）→ 空表（不是失败：「几个算失败」归调用方）",
        edgeCrossings(thr10, 5.0, 2, 2).empty());
    c.chk("基元③：样本数 < 2 → 空表", edgeCrossings(EdgeProfile { { 0, 1.0 } }, 0.5, 0, 0).empty());
}

/// 基元④：括号段内的亚像素插值（这一格错了，闭式锚 0.8·W 会错到 step 量级）。
void checkPrimitiveInterp(Checker& c)
{
    // v 从 10 走到 30、阈值 15 ⟹ 走了 1/4 段。
    const EdgeCrossing bracket { 5.0, 6.0, 10.0, 30.0 };
    const double got = edgeCrossingX(bracket, 15.0);
    c.chk("基元④：括号段内线性插值闭式 5.25（退化成取整/取左端点会错到 step 量级）",
        std::abs(got - 5.25) < 1e-12, std::to_string(got));
    const EdgeCrossing eq { 5.0, 6.0, 20.0, 20.0 };
    c.chk("基元④：等值跨零（理论不可达）给**括号中点**兜底，不静默偏左", edgeCrossingX(eq, 20.0) == 5.5);
}

/// ② 闭式锚：线性斜坡 + 高斯边 + 走廊那条偏离的机器形态。
void checkRiseWidthClosedForm(Checker& c)
{
    // 线性斜坡 20 段、平台 30→230：10% 电平在 0.1·W、90% 在 0.9·W ⟹ 宽度 = 0.8·20 = 16.0。
    const auto lin = edgeRiseWidth(rampProfile(40, 10, 30, 30.0, 230.0));
    c.chk("闭式·线性斜坡宽度 = 0.8·W（W=20 ⟹ 恰 16，插值口径错了这一格立刻见血）",
        lin.measured() && std::abs(lin.width - 16.0) < 1e-9 && lin.message.empty(),
        std::to_string(lin.width));
    c.chk("闭式·两个平台中位数就是 30/230（分母不是从过渡区里取的）",
        lin.low == 30.0 && lin.high == 230.0, std::to_string(lin.low) + "/" + std::to_string(lin.high));
    c.chk("闭式·10% 过零在 12、90% 在 28（= 平台起点 10 + 0.1W / 0.9W，过零没跳到平台上）",
        std::abs(lin.xLow - 12.0) < 1e-9 && std::abs(lin.xHigh - 28.0) < 1e-9,
        std::to_string(lin.xLow) + "/" + std::to_string(lin.xHigh));

    // 同一条边反过来扫（230→30）：宽度必须**逐位相同**（亮暗方向不是两回事）。
    const auto rev = edgeRiseWidth(rampProfile(40, 10, 30, 230.0, 30.0));
    c.chk("反向·亮→暗与暗→亮是同一条边：宽度逐位相等（不做带符号宽度）",
        rev.measured() && rev.width == lin.width, std::to_string(rev.width));

    // 高斯边 σ=2，样本步长 0.25 px、范围 ±20 px（161 个样本）：期望 = 2·Φ⁻¹(0.9)·σ = 2.5631σ。
    // 范围必须铺到 ±10σ：平台上取的是**中位数**，尾巴只到 ±4σ 时中位数落在 Φ(−2)≈0.023 那一格，
    // 0%/100% 电平被自己的尾巴压低/抬高，量出的宽度比闭式少 0.074 px —— 那不是插值误差，是分母
    // 取错了地方（放宽到 ±10σ 后余 0.008；这两格都是实算出来的，不是估的）。
    // 容差 0.02 px = 余下的折线对曲线的插值误差量级；口径写错（0.5·W、全宽 4σ、单侧到 90% 等）
    // 差的是**整像素**，落不进这个容差。
    constexpr double sigma = 2.0, gstep = 0.25;
    EdgeProfile g;
    for (int i = 0; i < 161; ++i) {
        const double x = (i - 80) * gstep;
        g.emplace_back(x, 30.0 + 200.0 * normCdf(x / sigma));
    }
    const auto gw = edgeRiseWidth(g);
    const double expect = 2.0 * normInv09() * sigma;
    c.chk("闭式·高斯边 σ=2 宽度 = 2·Φ⁻¹(0.9)·σ = 2.5631σ（Φ⁻¹ 二分独立解，不抄常数）",
        gw.measured() && std::abs(gw.width - expect) < 0.02,
        "got=" + std::to_string(gw.width) + " expect=" + std::to_string(expect));
    auto noCorridor = kRtgiMotionRiseSpec;
    noCorridor.corridorPadSamples = 0;
    const auto gc = edgeRiseWidth(g, noCorridor);
    c.chk("走廊外扩挪到 0 → 高斯 σ=2 **不可测**（10%/90% 两点在 0.5·gmax 核心外：1.2816σ > 1.1774σ，"
          "这是「为什么必须外扩」那条偏离的机器形态）",
        !gc.measured() && gc.failure == EdgeRiseWidthFailure::kAmbiguousCrossing, gc.message);
}

/// ② 失败分类：六类两两文案不同、一律不给宽度；端点守卫先于过浅守卫。
void checkRiseWidthFailures(Checker& c)
{
    std::vector<EdgeRiseWidth> fails;
    // 过渡区几乎占满 13 样本的窗口 ⟹ 上游只剩 2 个样本（< plateauMinSamples=5）。
    fails.push_back(edgeRiseWidth(rampProfile(13, 2, 8, 30.0, 230.0)));
    c.chk("失败·平台窗退化（过渡区占满窗口 ⟹ 0%/100% 电平量不出来）",
        fails.back().failure == EdgeRiseWidthFailure::kPlateauDegenerate
            && fails.back().message.find("平台窗退化") != std::string::npos,
        fails.back().message);
    fails.push_back(edgeRiseWidth(rampProfile(40, 10, 30, 100.0, 105.0)));
    c.chk("失败·过渡过浅（平台差 5 < 12 LSB：这么浅的边是噪声级的，出数就是给噪声定位）",
        fails.back().failure == EdgeRiseWidthFailure::kTooShallow
            && fails.back().message.find("过渡过浅") != std::string::npos, fails.back().message);
    fails.push_back(edgeRiseWidth(rampProfile(40, 10, 30, 30.0, 255.0)));
    c.chk("失败·上平台 255（8-bit 交付链上 = 削顶）必须**不可测**——10–90% 的分母是截出来的假值",
        fails.back().failure == EdgeRiseWidthFailure::kClipped
            && fails.back().message.find("触到量化端点") != std::string::npos, fails.back().message);
    fails.push_back(edgeRiseWidth(rampProfile(40, 10, 30, 0.0, 230.0)));
    c.chk("失败·下平台 0（压黑）同样不可测（守卫两端都判，`≤0` 而不是 `<0`）",
        fails.back().failure == EdgeRiseWidthFailure::kClipped);
    auto off = kRtgiMotionRiseSpec;
    off.guardQuantization = false;
    const auto clipped = edgeRiseWidth(rampProfile(40, 10, 30, 30.0, 255.0), off);
    c.chk("反向·把守卫关掉（线性 float 域的调用侧）同一条剖面就**可测**了：挡它的是端点守卫，"
          "不是别的东西",
        clipped.measured(), clipped.message);
    // 端点守卫必须**先于**过浅守卫：lo=0 且 hi=5 同时触端点与过浅，归 kClipped 才不粉饰削顶。
    fails.push_back(edgeRiseWidth(rampProfile(40, 10, 30, 0.0, 5.0)));
    c.chk("判据顺序·削顶 + 过浅同时成立时归「触量化端点」（先判过浅会让削顶以「过渡够高」蒙过去）",
        fails.back().failure == EdgeRiseWidthFailure::kClipped);
    // 走廊里第二枚边：上升沿之后跌一格再起来 ⟹ 90% 阈值在走廊里扫到 2 个过零（10% 仍恰 1 个）。
    // 🔴 那枚跌落的**幅度必须小于**主过渡的梯度（跌到 200 = 30 LSB，主过渡 33 LSB/样本）：否则
    // argmax 落到跌落处、过渡区整个搬走，量的就不是「走廊里有第二枚边」这件事了（第一版写 150
    // 就中了这一枪：实算变成 10% 阈 0 个 / 90% 阈 3 个，类别对上了、形态完全不是那件事）。
    EdgeProfile dual = rampProfile(37, 10, 16, 30.0, 230.0);
    for (std::size_t i = 19; i <= 21; ++i)
        dual[i].second = 200.0;
    fails.push_back(edgeRiseWidth(dual));
    c.chk("失败·过零点不唯一（走廊里 2 个 90% 过零）——不许「取第一个」把另一枚边当这条的宽度",
        fails.back().failure == EdgeRiseWidthFailure::kAmbiguousCrossing
            && fails.back().message.find("过零点不唯一") != std::string::npos, fails.back().message);
    fails.push_back(edgeRiseWidth(rampProfile(12, 3, 8, 30.0, 230.0)));
    c.chk("失败·剖面样本太少 → kBadProfile（**窗口摆错了**不是**边糊了**：两种处置相反）",
        fails.back().failure == EdgeRiseWidthFailure::kBadProfile
            && fails.back().message.find("剖面样本") != std::string::npos, fails.back().message);
    EdgeProfile unsorted = rampProfile(40, 10, 30, 30.0, 230.0);
    unsorted[22].first = unsorted[21].first;
    fails.push_back(edgeRiseWidth(unsorted));
    c.chk("失败·x 不严格升序 → kBadProfile（扫描方向乱了，插值出的宽度没有意义）",
        fails.back().failure == EdgeRiseWidthFailure::kBadProfile
            && fails.back().message.find("不严格升序") != std::string::npos);
    EdgeProfile withNan = rampProfile(40, 10, 30, 30.0, 230.0);
    withNan[17].second = kNan;
    fails.push_back(edgeRiseWidth(withNan));
    c.chk("失败·含非有限值 → kBadProfile（NaN 参与梯度/中位数/插值 = 读数是鬼数）",
        fails.back().failure == EdgeRiseWidthFailure::kBadProfile
            && fails.back().message.find("不是有限值") != std::string::npos);
    fails.push_back(edgeRiseWidth(flatProfile(24, 128.0)));
    c.chk("失败·常函数 → kNoGradient（与「过渡过浅」分开：浅**有**梯度、常**没有**，处置也不同）",
        fails.back().failure == EdgeRiseWidthFailure::kNoGradient
            && fails.back().message.find("常函数") != std::string::npos);

    // 「两两不同」与「绝不给宽度」是任务书的两条钦定判据，逐条断言太啰嗦 ⟹ 收成集合判据。
    std::set<std::string> msgs;
    std::set<EdgeRiseWidthFailure> kinds;
    bool anyMeasured = false;
    for (const auto& f : fails) {
        msgs.insert(f.message);
        kinds.insert(f.failure);
        if (f.measured())
            anyMeasured = true;
    }
    c.chk("失败文案**两两不同**（9 条失败用例、9 个不同串；混类 = 归因表读不出是哪一类坏了）",
        msgs.size() == fails.size(), std::to_string(msgs.size()) + "/" + std::to_string(fails.size()));
    c.chk("六类分类全部出现过（缺一类 = 有一条守卫根本没被这些用例走到）", kinds.size() == 6,
        std::to_string(kinds.size()));
    c.chk("不可测一律 measured()==false 且 message 非空 ⟹ 调用侧不可能把它读成一个宽度值"
          "（「没测到」与「宽度为 0」在读者眼里是同一种粉饰）",
        !anyMeasured && msgs.count(std::string {}) == 0);
    std::set<std::string> names;
    for (std::size_t i = 0; i < kRtgiMotionSharpFailureKinds; ++i)
        names.insert(edgeRiseWidthFailureName(static_cast<EdgeRiseWidthFailure>(i)));
    c.chk("失败短名逐类两两不同（计数表按它分列，撞名 = 两类并一格）",
        names.size() == kRtgiMotionSharpFailureKinds, std::to_string(names.size()));
    c.chk("把 kCount（数组长度）当分类送进来 → 抛（越界读会被读成一个正常分类）",
        throwsStd([] { (void)edgeRiseWidthFailureName(EdgeRiseWidthFailure::kCount); }));
    c.chk("边宽列的失败计数数组长度 == 枚举 kCount（下标错位 = 归因整体平移一格）",
        kRtgiMotionSharpFailureKinds == 7, std::to_string(kRtgiMotionSharpFailureKinds));
}

}  // namespace

void checkEdgeProfileAll(Checker& c)
{
    // 四件共用基元各一段（缝 = 被测函数本体；合成一个函数会在加断言时先撞认知复杂度红线）。
    checkPrimitiveSpan(c);
    checkPrimitiveMedian(c);
    checkPrimitiveCrossings(c);
    checkPrimitiveInterp(c);
    checkRiseWidthClosedForm(c);
    checkRiseWidthFailures(c);
}

}  // namespace Knodax::imgqa
