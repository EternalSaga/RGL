//
// region_motion.cpp —— `region_motion.h` 的实现（阶梯配对 + 三列到区域掩膜上的调度 + 聚合）。
// **出表面**（JSON 形状与 stdout 表）在 `region_motion_report.cpp`：缝 = 「算子」vs「呈现」，
// 两种改动的频率不同（换列名/换文案 = 呈现；换配对与聚合 = 口径），先例 = `regions_report.cpp`
// 与 `rtgi_dolly_report.cpp`。
// 🔴 本文件**没有一条自己的公式**：滞后比走 `rtgiLagStat`、相邻差走 `rtgiTemporalResidual`、
// 逐行到逐行的聚合走 `rtgiSummarize`、DCR/火点走 `region_metric`、掩膜与距离带走 `region_bands`。
//
// 三列**同一量纲**（线性辐亮度域的 Rec.709 luma，`.bin` 的产物）；域为什么不再是 8-bit 字节域
// → `region_motion.h` 的「全部三列都在线性辐亮度域」那一节。本文件里唯一与域有关的代码就是
// `toLagSeries`：`rtgiTemporalResidual` / `rtgiLagStat` 那把尺子只吃 CV_64FC1（它的字节域出身），
// 而 `.bin` 解出来是 CV_32FC1 ⟹ 逐行**无损**升一次精度（float → double 不引入任何舍入），
// 升完即与列②③ 吃的是同一批数。
//
#include "region_motion.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/core/utility.hpp>  // parallel_for_ / ParallelLoopBody（两阶段并行，见 measureMotionRegions）

#include "rtgi_motion_metric.h"  // rtgiTemporalResidual（滞后比的分子分母都是它）

namespace Knodax::imgqa {
namespace {

const double kNaN = std::numeric_limits<double>::quiet_NaN();

[[noreturn]] void badInput(const std::string& what)
{
    throw std::runtime_error("region_motion：" + what);
}

/// 交付档的 DCR 半径（全分辨率 `(1,4)`）——与静态表的第三列**同一套**（`regionDefaultLadder`
/// 里那一枚 `rtgi_diffuse_full`），不在此另定数值。
DcrParams deliveryDcrParams()
{
    DcrParams p;
    p.rSmall = 1;
    p.rBig = 4;
    return p;
}

/// 一整套逐行 luma 的尺寸 / 类型契约。
/// 🔴 深度写死 CV_32F 而不是「浮点就行」：`rawViewLuma` 给的就是 float，而列②③ 与静态表那条腿
/// **同一把尺子**的成立前提是「连输入精度也一样」（`region_metric.h` 实测 32F 进 vs 64F 进，
/// 同一个数差 2.7e-7 相对量）。哪天要改这一格，两张表一起改，别只改动态表。
void requireLumaSeries(const std::vector<cv::Mat>& lumas, const cv::Size& size,
    const std::string& producer)
{
    for (const auto& m : lumas)
        if (m.empty() || m.size() != size || m.depth() != CV_32F)
            badInput(producer + " 的产物必须是非空 CV_32FC1 且与标签图同尺寸（"
                     + std::to_string(size.width) + "x" + std::to_string(size.height)
                     + "）——逐行对不上号就别出表");
}

/// 列① 的原料：逐行把线性 luma **无损**升到 CV_64FC1（`rtgiTemporalResidual` 的刻度）。
/// 一次做完（而不是每区域每行做一次）的理由：一行 = 3.7 MB 的读 + 7.4 MB 的写，区域行数 26 ⟹
/// 逐区域各转一遍就是 26 × 33 次白拷贝。
std::vector<cv::Mat> toLagSeries(const std::vector<cv::Mat>& lumas)
{
    std::vector<cv::Mat> out;
    out.reserve(lumas.size());
    for (const auto& m : lumas) {
        cv::Mat d;
        m.convertTo(d, CV_64F);
        out.push_back(std::move(d));
    }
    return out;
}

/// 一格的地板（线性域）。「没有地板」这一态在本层是**如实**的：分母门退化成「只挡恰为 0」，
/// 而表里 `floor_linear_p50 = null` + `--` 会让读者看见它（不是悄悄按 0 扣）。
double floorGate(const MotionFloorCell& floor)
{
    return std::isfinite(floor.lagP50) ? floor.lagP50 : 0.0;
}

/// 一行一格的三列原料（先把逐行值收齐，最后一次性聚合：聚合口径只有一处）。
struct Accum {
    std::vector<double> lag;
    std::vector<double> signal;
    std::vector<double> ratio;
    std::vector<double> dcrRms;
    std::vector<double> dcrMed;
    std::vector<double> negDcrRms;  ///< 取负喂同一把尺子 ⟹ `min = −max(−x)`（不写第二份描述统计）
    int64_t gated = 0;    ///< 被本格地板挡下的配对行数（NaN 也是数出来的数）
    int64_t ffOver1Max = 0;
    int64_t ffOver2Max = 0;
    int64_t ffOver4Max = 0;
    double ffLumaMax = kNaN;
    int64_t metricRows = 0;
};

/// 把一列逐行值喂给 `rtgiSummarize`（NaN 剔除、空集全 NaN 的纪律都在那边），按需回填。
/// 「越大越坏」的列要中位 + p99 + 最大三件（行数只有十几行，单看一个数会被某一行带跑）。
void foldSummary(const std::vector<double>& xs, double* p50, double* p99, double* mx)
{
    const RtgiSummary s = rtgiSummarize(xs);
    if (p50 != nullptr)
        *p50 = s.p50;
    if (p99 != nullptr)
        *p99 = s.p99;
    if (mx != nullptr)
        *mx = s.max;
}

/// 把一格的所有行值折叠成 `MotionCell`（列①的三个数 + 地板 + 列②③的聚合）。
MotionCell foldCell(Accum& acc, double lagReturn, double returnVsStaticLinear,
    const MotionFloorCell& floor)
{
    MotionCell cell;
    foldSummary(acc.lag, &cell.lagP50, &cell.lagP99, nullptr);
    // 「回到原位姿」那一行的残差是**单独一个数**（不聚合）：阶梯末端只有一行，聚合它自己 = 装样子。
    cell.lagReturn = lagReturn;
    cell.returnVsStaticLinear = returnVsStaticLinear;
    foldSummary(acc.signal, &cell.signalP50, nullptr, nullptr);
    foldSummary(acc.ratio, &cell.ratioP50, nullptr, &cell.ratioMax);
    cell.ratioRows = static_cast<int64_t>(acc.ratio.size());
    cell.gatedRows = acc.gated;
    cell.floorP50 = floor.lagP50;
    cell.floorP99 = floor.lagP99;
    foldSummary(acc.dcrRms, &cell.dcrRmsP50, nullptr, nullptr);
    // 🔴 DCR 的「最差」是**最小**（越小 = 抹得越平），而 `RtgiSummary` 只给 max ⟹ 把同一列取负
    // 再喂同一把尺子（`min = −max(−x)`）。不另写一份描述统计（两份 min 的 NaN 处理迟早会漂）。
    const RtgiSummary neg = rtgiSummarize(acc.negDcrRms);
    cell.dcrRmsMin = std::isnan(neg.max) ? kNaN : -neg.max;
    foldSummary(acc.dcrMed, &cell.dcrMedP50, nullptr, nullptr);
    cell.ffOver1Max = acc.ffOver1Max;
    cell.ffOver2Max = acc.ffOver2Max;
    cell.ffOver4Max = acc.ffOver4Max;
    cell.ffLumaMax = acc.ffLumaMax;
    cell.metricRows = acc.metricRows;
    return cell;
}


}  // namespace

std::vector<int> motionLadder(int hops, bool roundtrip)
{
    return rtgiDollyLadder(hops, roundtrip);
}

MotionFloorCell findMotionFloor(const std::vector<MotionFloorRow>& floors, uint16_t id, Band band)
{
    for (const auto& f : floors)
        if (f.id == id && f.band == band)
            return { f.lagP50, f.lagP99 };
    return { kNaN, kNaN };
}

std::pair<int, int> motionPair(const std::vector<MotionRow>& rows, size_t k)
{
    if (k >= rows.size() || !rows[k].out)
        return { -1, -1 };
    const int i = rows[k].index;
    if (i <= 0)
        return { -1, -1 };  // 档 0 = 「回到原位姿」：没有「前一档」，比值无从定义（不是 0）
    int inNow = -1;
    int inPrev = -1;
    for (size_t j = 0; j < rows.size(); ++j) {
        if (rows[j].out)
            continue;
        if (rows[j].index == i)
            inNow = static_cast<int>(j);
        else if (rows[j].index == i - 1)
            inPrev = static_cast<int>(j);
    }
    if (inNow < 0 || inPrev < 0)
        return { -1, -1 };  // 阶梯被截断（只跑了进场）⟹ 这一行不配对，而不是拿错的行凑
    return { inNow, inPrev };
}

/// 输入契约（与静态表同一族守卫：类型 / 尺寸 / 条数一一对齐）。
/// 🔴 「行数与 luma 条数不等」必须抛：列①按 `k` 取图、按 `rows[k]` 取档位，
/// 装配错位时它减的是**另一个位姿**的图，而数字看着仍然是「残差」那种量级。
void requireMotionInput(const MotionInput& in)
{
    if (in.labels.empty() || in.labels.channels() != 1 || in.labels.depth() != CV_16U)
        badInput("标签图必须是单通道 CV_16UC1");
    if (in.distField.empty() || in.distField.channels() != 1 || in.distField.depth() != CV_32F
        || in.distField.size() != in.labels.size())
        badInput("距离场必须是与标签图同尺寸的单通道 CV_32FC1");
    if (in.rows.empty())
        badInput("阶梯行是空的（rows.json 没读到？）");
    if (in.linearLuma.size() != in.rows.size())
        badInput("行数（" + std::to_string(in.rows.size()) + "）与线性 luma 的条数（"
                 + std::to_string(in.linearLuma.size()) + "）不等 ⟹ 逐行对不上号，别出表");
    if (in.regions.empty())
        badInput("区域名单是空的（那是没读到图例，不是这一帧没有区域）");
    requireLumaSeries(in.linearLuma, in.labels.size(), "`rawViewLuma`");
    if (!in.staticLinearLuma.empty()
        && (in.staticLinearLuma.size() != in.labels.size()
               || in.staticLinearLuma.depth() != CV_32F))
        badInput("静态收敛参考必须是与标签图同尺寸的单通道 CV_32FC1（静态帧的 "
                 "`raw_rtgi_diffuse_full.bin` 的 luma）——🔴 不许换成 PNG：`/shotburst` 与 "
                 "`/readback` 的 PNG 是两套映射，相减得到的是曝光差而不是滞后");
}

/// 找「某档位 · 某条腿」的行下标（没有 = −1）。阶梯里同一个 (index, leg) 只应出现一次，
/// 出现多次是账本坏了 ⟹ 取**最后一个**并在调用侧表现为「配不上对」，而不是静默造一个平均。
int findMotionRow(const std::vector<MotionRow>& rows, int index, bool out)
{
    for (size_t j = 0; j < rows.size(); ++j)
        if (rows[j].index == index && rows[j].out == out)
            return static_cast<int>(j);
    return -1;
}

/// 列① 的原料（线性域）：可配对的出场行进 `lag/signal/ratio`；「回到原位姿」那一行
/// （出场 · 档 0）另外给两枚**单行值**（残差、以及与静态收敛帧的差）。
/// 🔴 掩膜同时透传给 `rtgiLagStat` 与 `rtgiTemporalResidual`：少传一边就是「全屏的滞后」
/// 顶着区域的名字进表。
void foldLagColumn(const MotionInput& in, const std::vector<cv::Mat>& lag, size_t k,
    const cv::Mat& mask, const MotionFloorCell& floor, Accum& acc, double& lagReturn,
    double& returnVsStaticLinear, const cv::Mat& staticLinear64, int retIndex)
{
    const MotionRow& mrow = in.rows[k];
    if (const auto [inNow, inPrev] = motionPair(in.rows, k); inNow >= 0) {
        // 分母门 = 本格的地板（线性域实测，见 `MotionFloorCell`）。地板缺席时它退化成 0 =
        // 「只挡两档逐位相同」，而那一格的 `floor_linear_p50` 会写成 null —— 门在哪儿读者看得见。
        const RtgiLagStat st
            = rtgiLagStat(lag[k], lag[size_t(inNow)], lag[size_t(inPrev)], floorGate(floor), mask);
        acc.lag.push_back(st.lag);
        acc.signal.push_back(st.signal);
        acc.ratio.push_back(st.ratio);  // NaN 也推进去：`rtgiSummarize` 自己剔
        if (std::isnan(st.ratio))
            ++acc.gated;  // 分母 ≤ 地板 ⟹ 「这一档的变化还没高出噪声」，如实计数而不是当 0
    }
    if (!mrow.out || mrow.index != 0)
        return;  // 「回到原位姿」的对照只在这一行成立（同位姿、历史最长）
    if (const int in0 = findMotionRow(in.rows, 0, /*out = */ false); in0 >= 0)
        lagReturn = rtgiTemporalResidual(lag[k], lag[size_t(in0)], mask);
    // 「vs 静态收敛」= 回到原位姿那一行 vs 静态帧的同一枚附件（两端同出自 `/readback`、同线性域）。
    // `retIndex` 由调用侧算一次（`findMotionRow(rows, 0, true)`）：这一格只在**那一行**有定义，
    // 逐行重新找下标 = 每行白扫一遍账本，而在账本坏掉（同一 (档,腿) 出现两次）时会给出不同答案。
    if (!staticLinear64.empty() && retIndex >= 0 && k == static_cast<size_t>(retIndex))
        returnVsStaticLinear = rtgiTemporalResidual(lag[k], staticLinear64, mask);
}

/// 一行 × 一个区域格的列②③原料（先算好、后聚合）。
/// `measured = false` = 这一行**不参与**列②③（档 0 = 静止位姿，那是静态表的活），
/// 与「参与但 DCR 不可测」（`measured = true` 且 `dcr` 全 NaN）是两件事，不能混。
struct RowQual {
    bool measured = false;
    DcrResult dcr;
    FireflyResult ff;
};

/// 把一行的列②③原料折进 `Accum`（**只做折**：滤波与块统计在 `RowQual` 里已经算完）。
/// 火点逐行取**最大**而不是相加：相加把 33 行混成一坨，而「最坏那一行有多坏」才是要问的。
void foldQualityColumns(const RowQual& q, Accum& acc)
{
    if (!q.measured)
        return;
    if (q.dcr.measurable()) {
        acc.dcrRms.push_back(q.dcr.rms);
        acc.negDcrRms.push_back(-q.dcr.rms);
        acc.dcrMed.push_back(q.dcr.med);
    }
    ++acc.metricRows;
    acc.ffOver1Max = std::max(acc.ffOver1Max, q.ff.over1);
    acc.ffOver2Max = std::max(acc.ffOver2Max, q.ff.over2);
    acc.ffOver4Max = std::max(acc.ffOver4Max, q.ff.over4);
    if (std::isfinite(q.ff.max))
        acc.ffLumaMax = std::isnan(acc.ffLumaMax) ? q.ff.max : std::max(acc.ffLumaMax, q.ff.max);
}

/// 一个区域格：把全部 dolly 行折进 `Accum`，再交 `foldCell` 聚合成三列。
MotionCell measureMotionCell(const MotionInput& in, const std::vector<cv::Mat>& lag,
    const cv::Mat& mask, const MotionFloorCell& floor, const cv::Mat& staticLinear64, int retIndex,
    const RowQual* qualColumn)
{
    Accum acc;
    double lagReturn = kNaN;
    double returnVsStaticLinear = kNaN;
    for (size_t k = 0; k < in.rows.size(); ++k) {
        foldLagColumn(in, lag, k, mask, floor, acc, lagReturn, returnVsStaticLinear, staticLinear64,
            retIndex);
        foldQualityColumns(qualColumn[k], acc);  // 列首 = 本格第 0 行（网格按 [格][行] 排布）
    }
    return foldCell(acc, lagReturn, returnVsStaticLinear, floor);
}

/// 阶段①的体：一行 = 一个任务。行的 `DcrField`（全图中值去脉冲 + 两次盒平滑）与 luma 的
/// double 副本**各算一次**，全部区域格共享 ⟹ 原来 33 行 × 26 格 = 858 次全图滤波降到 33 次。
/// 每个任务只读 `in`、只写自己那一列 ⟹ 并行与串行逐位同结果（没有共享累加器）。
struct QualityRowBody : public cv::ParallelLoopBody {
    QualityRowBody(const MotionInput& input, std::vector<cv::Mat> masks,
        std::vector<RowQual*> qualColumns)
        : input(input), masks(std::move(masks)), qualColumns(std::move(qualColumns))
    {}
    void operator()(const cv::Range& range) const override
    {
        for (int k = range.start; k < range.end; ++k) {
            const size_t row = static_cast<size_t>(k);
            if (input.rows[row].index == 0)
                continue;  // 档 0 不参与列②③（静止位姿 = 静态表的活）
            const DcrField field = makeDcrFieldFromLuma(input.linearLuma[row], deliveryDcrParams());
            const cv::Mat luma64 = toLuma64(input.linearLuma[row]);
            for (size_t c = 0; c < masks.size(); ++c) {
                RowQual& q = qualColumns[c][row];
                q.measured = true;
                q.dcr = dcrFromField(field, masks[c]);
                q.ff = fireflyOnLuma64(luma64, masks[c]);
            }
        }
    }

    const MotionInput& input;
    std::vector<cv::Mat> masks;          ///< 每格一个掩膜（阶段②也读它）
    std::vector<RowQual*> qualColumns;   ///< 网格的某一列（每线程只写自己那一行）
};

std::vector<MotionRegionRow> measureMotionRegions(const MotionInput& in)
{
    requireMotionInput(in);
    std::array<cv::Mat, 3> bandFull;
    const auto bandOrder = allBands();
    for (size_t b = 0; b < bandOrder.size(); ++b)
        bandFull[b] = bandMask(in.distField, in.cuts, bandOrder[b]);

    const int64_t totalPx = static_cast<int64_t>(in.labels.total());
    const std::vector<cv::Mat> lag = toLagSeries(in.linearLuma);
    // 「vs 静态收敛」只在**出场 · 档 0** 那一行有定义 ⟹ 那一张与静态参考各升一次精度就够了
    // （逐区域各转一遍 = 26 次 3.7 MB 的白拷贝）。
    const int retIndex = findMotionRow(in.rows, 0, /*out = */ true);
    cv::Mat staticLinear64;
    if (retIndex >= 0 && !in.staticLinearLuma.empty())
        in.staticLinearLuma.convertTo(staticLinear64, CV_64F);
    // ① 先串行把「有哪些非空格」与其掩膜定下来（便宜；且阶段①②的任务编号必须与最终行序一致）。
    struct Task {
        uint16_t id = 0;
        std::string name;
        Band band = Band::Near;
        int64_t px = 0;
        cv::Mat mask;
    };
    std::vector<Task> tasks;
    for (const auto& [id, name] : in.regions) {
        for (size_t b = 0; b < bandOrder.size(); ++b) {
            cv::Mat mask = regionBandMask(in.labels, id, bandFull[b]);
            const int64_t px = cv::countNonZero(mask);
            if (px == 0)
                continue;  // 空区域不建行（与静态表同一条）
            Task t;
            t.id = id;
            t.name = name;
            t.band = bandOrder[b];
            t.px = px;
            t.mask = std::move(mask);
            tasks.push_back(std::move(t));
        }
    }
    // ② 阶段①：每行一次全图滤波，全部格共享（网格 [格][行]：同一列连续，写起来就是本行的那些格）。
    std::vector<RowQual> grid(tasks.size() * in.rows.size());
    std::vector<RowQual*> columns(tasks.size(), nullptr);
    std::vector<cv::Mat> masks;
    masks.reserve(tasks.size());
    for (size_t c = 0; c < tasks.size(); ++c) {
        columns[c] = grid.data() + c * in.rows.size();
        masks.push_back(tasks[c].mask);
    }
    QualityRowBody body(in, masks, columns);
    cv::parallel_for_(cv::Range(0, static_cast<int>(in.rows.size())), body);
    // ③ 阶段②：逐格做滞后与聚合（滞后只吃 double luma，很便宜；逐格独立 ⟹ 串行也够快，
    // 保持单线程是为了让 `rows` 的装配序与静态表那一侧完全同形）。
    std::vector<MotionRegionRow> rows;
    rows.reserve(tasks.size());
    for (size_t c = 0; c < tasks.size(); ++c) {
        const Task& t = tasks[c];
        MotionRegionRow row;
        row.id = t.id;
        row.region = t.name;
        row.band = t.band;
        row.maskPx = t.px;
        row.share = static_cast<double>(t.px) / static_cast<double>(totalPx);
        row.belowFloor = row.share < in.minShare;
        const MotionFloorCell floor = findMotionFloor(in.floors, t.id, t.band);
        row.cell = measureMotionCell(in, lag, t.mask, floor, staticLinear64, retIndex,
            columns[c]);
        rows.push_back(std::move(row));
    }
    return rows;
}



std::pair<int, int> farthestRoundTripPair(const std::vector<MotionRow>& rows)
{
    int bestIndex = -1;
    int inSlot = -1;
    int outSlot = -1;
    for (const auto& a : rows) {
        if (a.out || a.index <= 0 || a.index <= bestIndex)
            continue;
        const auto mate = std::find_if(rows.begin(), rows.end(),
            [&](const MotionRow& b) { return b.out && b.index == a.index; });
        if (mate == rows.end())
            continue;
        bestIndex = a.index;
        inSlot = a.slot;
        outSlot = mate->slot;
    }
    return { inSlot, outSlot };
}

namespace {

/// 某个指标的「坏法」怎么读。`key` 取那一列（NaN = 这一行在这一列上无从判，不参与聚合），
/// `higherIsWorse` = 方向；`skipWhenZero` = 计数列全表为 0 时**不硬凑**这一张图（没有火点就
/// 没有「最脏的那块」可看）。
struct WorstRule {
    double (*key)(const MotionCell&);
    bool higherIsWorse;
    bool skipWhenZero = false;
};

/// 从候选里挑最坏的一行：并列**取先出现的**（严格 `>` / `<` + 线性扫，不排序 ⟹ 稳定可复现，
/// 而图名单是要进 JSON 的：并列随手挑 = 同一份数据两次跑出两张名单）。
int worstBy(const std::vector<size_t>& pool, const std::vector<MotionRegionRow>& rows,
    const WorstRule& rule)
{
    int best = -1;
    double bestKey = 0.0;
    for (const size_t k : pool) {
        const double v = rule.key(rows[k].cell);
        if (!std::isfinite(v))
            continue;
        if (best < 0 || (rule.higherIsWorse ? v > bestKey : v < bestKey)) {
            best = static_cast<int>(k);
            bestKey = v;
        }
    }
    if (best >= 0 && rule.skipWhenZero && bestKey == 0.0)
        return -1;
    return best;
}

double keyLag(const MotionCell& c) { return c.lagP50; }
double keyDcr(const MotionCell& c) { return c.dcrRmsP50; }
double keyFirefly(const MotionCell& c) { return static_cast<double>(c.ffOver1Max); }

}  // namespace

std::vector<size_t> selectMotionCropRows(
    const std::vector<MotionRegionRow>& rows, size_t topClasses)
{
    std::vector<size_t> pool;
    for (size_t k = 0; k < rows.size(); ++k)
        if (!rows[k].belowFloor)
            pool.push_back(k);
    if (pool.empty())
        return {};
    // ① 前 N 个**材质类**：每类先取它 share 最大的那一行（= 主带；表是「材质类 × 距离带」粒度，
    // 「前 5 类」落到表上必须先定哪一带，取主带是最少假设的那条），再把类按主带 share 降序、
    // 并列按区域 id 升序。
    std::vector<size_t> leaders;
    for (const size_t cand : pool) {
        const auto hit = std::find_if(leaders.begin(), leaders.end(),
            [&](size_t j) { return rows[j].id == rows[cand].id; });
        if (hit == leaders.end()) {
            leaders.push_back(cand);
            continue;
        }
        if (rows[cand].share > rows[*hit].share)
            *hit = cand;
    }
    std::sort(leaders.begin(), leaders.end(), [&](size_t a, size_t b) {
        if (rows[a].share != rows[b].share)
            return rows[a].share > rows[b].share;
        return rows[a].id < rows[b].id;
    });
    if (leaders.size() > topClasses)
        leaders.resize(topClasses);
    // ② 三个指标各一行（在**全部**候选里取，不限于前 N 类：它们是三种不同的坏法）。
    const WorstRule rules[] = { { keyLag, true, false }, { keyDcr, false, false },
        { keyFirefly, true, true } };
    std::vector<size_t> picked = leaders;
    for (const auto& rule : rules) {
        const int j = worstBy(pool, rows, rule);
        if (j >= 0)
            picked.push_back(static_cast<size_t>(j));
    }
    std::sort(picked.begin(), picked.end());
    picked.erase(std::unique(picked.begin(), picked.end()), picked.end());
    return picked;
}

}  // namespace Knodax::imgqa
