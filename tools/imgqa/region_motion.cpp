//
// region_motion.cpp —— `region_motion.h` 的实现（阶梯配对 + 三列到区域掩膜上的调度 + 聚合）。
// 🔴 本文件**没有一条自己的公式**：滞后比走 `rtgiLagStat`、相邻差走 `rtgiTemporalResidual`、
// 逐行到逐行的聚合走 `rtgiSummarize`、DCR/火点走 `region_metric`、掩膜与距离带走 `region_bands`。
//
#include "region_motion.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

#include "rtgi_motion_metric.h"  // rtgiTemporalResidual（滞后比的分子分母都是它）

namespace RGL::imgqa {
namespace {

using nlohmann::json;

const double kNaN = std::numeric_limits<double>::quiet_NaN();

[[noreturn]] void badInput(const std::string& what)
{
    throw std::runtime_error("region_motion：" + what);
}

json jnum(double v)
{
    return std::isfinite(v) ? json(v) : json(nullptr);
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

/// 一行一格的三列原料（先把逐行值收齐，最后一次性聚合：聚合口径只有一处）。
struct Accum {
    std::vector<double> lag;
    std::vector<double> signal;
    std::vector<double> ratio;
    std::vector<double> dcrRms;
    std::vector<double> dcrMed;
    std::vector<double> negDcrRms;  ///< 取负喂同一把尺子 ⟹ `min = −max(−x)`（不写第二份描述统计）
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

/// 把一格的所有行值折叠成 `MotionCell`（列①的三个数 + 列②③的聚合）。
MotionCell foldCell(Accum& acc, double lagReturn, double returnVsStaticLinear)
{
    MotionCell cell;
    foldSummary(acc.lag, &cell.lagP50, &cell.lagP99, nullptr);
    // 「回到原位姿」那一行的残差是**单独一个数**（不聚合）：阶梯末端只有一行，聚合它自己 = 装样子。
    cell.lagReturn = lagReturn;
    cell.returnVsStaticLinear = returnVsStaticLinear;
    foldSummary(acc.signal, &cell.signalP50, nullptr, nullptr);
    foldSummary(acc.ratio, &cell.ratioP50, nullptr, &cell.ratioMax);
    cell.ratioRows = static_cast<int64_t>(acc.ratio.size());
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

json cellJson(const MotionCell& c)
{
    return json {
        { "lag_lsb_p50", jnum(c.lagP50) },
        { "lag_lsb_p99", jnum(c.lagP99) },
        { "signal_lsb_p50", jnum(c.signalP50) },
        { "lag_over_signal_p50", jnum(c.ratioP50) },
        { "lag_over_signal_max", jnum(c.ratioMax) },
        { "lag_return_lsb", jnum(c.lagReturn) },
        { "return_vs_static_linear", jnum(c.returnVsStaticLinear) },
        { "lag_rows", c.ratioRows },
        { "dcr_rms_p50", jnum(c.dcrRmsP50) },
        { "dcr_rms_min", jnum(c.dcrRmsMin) },
        { "dcr_med_p50", jnum(c.dcrMedP50) },
        { "firefly_over1_max", c.ffOver1Max },
        { "firefly_over2_max", c.ffOver2Max },
        { "firefly_over4_max", c.ffOver4Max },
        { "firefly_luma_max", jnum(c.ffLumaMax) },
        { "metric_rows", c.metricRows },
    };
}

std::string num6(double v)
{
    if (!std::isfinite(v))
        return "--";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.6g", v);
    return buf;
}

std::string rowLabel(const MotionRegionRow& r)
{
    std::string name = r.region;
    if (name.size() > 14)
        name = name.substr(0, 11) + "...";
    return name + "/" + bandName(r.band);
}

}  // namespace

std::vector<int> motionLadder(int hops, bool roundtrip)
{
    return rtgiDollyLadder(hops, roundtrip);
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

/// 一整套逐行 luma 的尺寸 / 类型契约（字节域与线性域共用一条式子，只是 depth 不同）。
/// 分两域写是因为动态表**同时**吃两域（滞后比 = 字节域 LSB；DCR/火点 = 线性辐亮度）：任一套
/// 条数或尺寸不齐 ⟹ 逐行对不上号，而数字看着仍是「残差 / DCR」那种量级。
void requireLumaSeries(const std::vector<cv::Mat>& lumas, const cv::Size& size, int depth,
    const std::string& typeText, const std::string& producer)
{
    for (const auto& m : lumas)
        if (m.empty() || m.size() != size || m.depth() != depth)
            badInput(producer + " 的产物必须是非空 " + typeText + " 且与标签图同尺寸（"
                     + std::to_string(size.width) + "x" + std::to_string(size.height)
                     + "）——逐行对不上号就别出表");
}

/// 输入契约（与静态表同一族守卫：类型 / 尺寸 / 条数一一对齐）。
/// 🔴 「行数与两件套 luma 条数不等」必须抛：列①按 `k` 取图、按 `rows[k]` 取档位，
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
    if (in.byteLuma.size() != in.rows.size() || in.linearLuma.size() != in.rows.size())
        badInput("行数（" + std::to_string(in.rows.size()) + "）与两件套 luma 的条数（字节域 "
                 + std::to_string(in.byteLuma.size()) + " / 线性域 "
                 + std::to_string(in.linearLuma.size()) + "）不等 ⟹ 逐行对不上号，别出表");
    if (in.regions.empty())
        badInput("区域名单是空的（那是没读到图例，不是这一帧没有区域）");
    requireLumaSeries(in.byteLuma, in.labels.size(), CV_64F, "CV_64FC1（字节域 luma）", "`byteLuma`");
    requireLumaSeries(in.linearLuma, in.labels.size(), CV_32F, "CV_32FC1（线性域 luma）",
        "`rawViewLuma`");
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

/// 列① 的原料（字节域）：可配对的出场行进 `lag/signal/ratio`；「回到原位姿」那一行
/// （出场 · 档 0）另外给两枚**单行值**（残差、以及与静态收敛帧的差）。
/// 🔴 掩膜同时透传给 `rtgiLagStat` 与 `rtgiTemporalResidual`：少传一边就是「全屏的滞后」
/// 顶着区域的名字进表。
void foldLagColumn(const MotionInput& in, size_t k, const cv::Mat& mask, Accum& acc,
    double& lagReturn, double& returnVsStaticLinear, const cv::Mat& returnRowLinear64,
    const cv::Mat& staticLinear64)
{
    const MotionRow& mrow = in.rows[k];
    if (const auto [inNow, inPrev] = motionPair(in.rows, k); inNow >= 0) {
        const RtgiLagStat st = rtgiLagStat(in.byteLuma[k], in.byteLuma[size_t(inNow)],
            in.byteLuma[size_t(inPrev)], in.signalFloor, mask);
        acc.lag.push_back(st.lag);
        acc.signal.push_back(st.signal);
        acc.ratio.push_back(st.ratio);  // NaN 也推进去：`rtgiSummarize` 自己剔
    }
    if (!mrow.out || mrow.index != 0)
        return;  // 「回到原位姿」的对照只在这一行成立（同位姿、历史最长）
    if (const int in0 = findMotionRow(in.rows, 0, /*out = */ false); in0 >= 0)
        lagReturn = rtgiTemporalResidual(in.byteLuma[k], in.byteLuma[size_t(in0)], mask);
    // 「vs 静态收敛」走**线性域**（两端同出自 `/readback`）；字节域那两枚只在 dolly 自己的
    // 两条腿之间比（同端点同映射），跨到静态臂就换域——见 `MotionInput::staticLinearLuma` 的
    // 那条实跑抓到的 68.32 LSB。
    if (!staticLinear64.empty() && !returnRowLinear64.empty())
        returnVsStaticLinear = rtgiTemporalResidual(returnRowLinear64, staticLinear64, mask);
}

/// 列②③ 的原料（线性域）：只统计**真在动**的行（档 ≥ 1；档 0 = 静止位姿，那是静态表的活）。
/// 火点逐行取**最大**而不是相加：相加把 33 行混成一坨，而「最坏那一行有多坏」才是要问的。
void foldQualityColumns(const MotionInput& in, size_t k, const cv::Mat& mask, Accum& acc)
{
    if (in.rows[k].index == 0)
        return;
    const cv::Mat& linear = in.linearLuma[k];
    const DcrResult dcr = dcrMetric(linear, mask, deliveryDcrParams());
    if (dcr.measurable()) {
        acc.dcrRms.push_back(dcr.rms);
        acc.negDcrRms.push_back(-dcr.rms);
        acc.dcrMed.push_back(dcr.med);
    }
    const FireflyResult ff = fireflyMetric(linear, mask);
    ++acc.metricRows;
    acc.ffOver1Max = std::max(acc.ffOver1Max, ff.over1);
    acc.ffOver2Max = std::max(acc.ffOver2Max, ff.over2);
    acc.ffOver4Max = std::max(acc.ffOver4Max, ff.over4);
    if (std::isfinite(ff.max))
        acc.ffLumaMax = std::isnan(acc.ffLumaMax) ? ff.max : std::max(acc.ffLumaMax, ff.max);
}

/// 一个区域格：把全部 dolly 行折进 `Accum`，再交 `foldCell` 聚合成三列。
MotionCell measureMotionCell(const MotionInput& in, const cv::Mat& mask,
    const cv::Mat& returnRowLinear64, const cv::Mat& staticLinear64)
{
    Accum acc;
    double lagReturn = kNaN;
    double returnVsStaticLinear = kNaN;
    for (size_t k = 0; k < in.rows.size(); ++k) {
        foldLagColumn(in, k, mask, acc, lagReturn, returnVsStaticLinear, returnRowLinear64,
            staticLinear64);
        foldQualityColumns(in, k, mask, acc);
    }
    return foldCell(acc, lagReturn, returnVsStaticLinear);
}

std::vector<MotionRegionRow> measureMotionRegions(const MotionInput& in)
{
    requireMotionInput(in);
    std::array<cv::Mat, 3> bandFull;
    const auto bandOrder = allBands();
    for (size_t b = 0; b < bandOrder.size(); ++b)
        bandFull[b] = bandMask(in.distField, in.cuts, bandOrder[b]);

    const int64_t totalPx = static_cast<int64_t>(in.labels.total());
    // 「vs 静态收敛」只在**出场 · 档 0** 那一行有定义，而 `rtgiTemporalResidual` 吃 CV_64FC1
    // ⟹ 这两张图在本帧内升一次精度就够了（逐区域各转一遍 = 26 次 3.7 MB 的白拷贝）。
    cv::Mat returnRowLinear64;
    cv::Mat staticLinear64;
    if (const int kReturn = findMotionRow(in.rows, 0, /*out = */ true);
        kReturn >= 0 && !in.staticLinearLuma.empty()) {
        in.linearLuma[size_t(kReturn)].convertTo(returnRowLinear64, CV_64F);
        in.staticLinearLuma.convertTo(staticLinear64, CV_64F);
    }
    std::vector<MotionRegionRow> rows;
    for (const auto& [id, name] : in.regions) {
        for (size_t b = 0; b < bandOrder.size(); ++b) {
            const cv::Mat mask = regionBandMask(in.labels, id, bandFull[b]);
            const int64_t px = cv::countNonZero(mask);
            if (px == 0)
                continue;  // 空区域不建行（与静态表同一条）
            MotionRegionRow row;
            row.id = id;
            row.region = name;
            row.band = bandOrder[b];
            row.maskPx = px;
            row.share = static_cast<double>(px) / static_cast<double>(totalPx);
            row.belowFloor = row.share < in.minShare;
            row.cell = measureMotionCell(in, mask, returnRowLinear64, staticLinear64);
            rows.push_back(std::move(row));
        }
    }
    return rows;
}

std::string motionRegionJson(const std::vector<MotionRegionRow>& rows,
    const std::vector<MotionRow>& ledger, const BandCuts& cuts, const MotionProvenance& prov)
{
    json led = json::array();
    for (const auto& r : ledger) {
        led.push_back(json {
            { "slot", r.slot },
            { "pose_index", r.index },
            { "leg", r.out ? "out" : "in" },
            { "dist_m", r.dist },
            { "anchor_frame", r.anchor },
            { "dwell_frames", r.dwell },
            { "gap_frames", r.gap },
            { "readback_frame", r.readbackFrame },
            { "position", json { r.position[0], r.position[1], r.position[2] } },
            { "target", json { r.target[0], r.target[1], r.target[2] } },
            { "dir", r.dir },
            { "png", r.png },
            { "bin", r.bin },
        });
    }
    json arr = json::array();
    for (const auto& r : rows) {
        arr.push_back(json {
            { "region", r.region },
            { "region_id", r.id },
            { "band", bandName(r.band) },
            { "mask_px", r.maskPx },
            { "share", r.share },
            { "below_floor", r.belowFloor },
            { "cell", cellJson(r.cell) },
        });
    }
    int64_t below = 0;
    for (const auto& r : rows)
        below += r.belowFloor ? 1 : 0;
    json doc {
        { "version", 1 },
        { "tag", prov.tag },
        { "arm", prov.armDir },
        { "rowsLedger", prov.rowsLedger },
        { "ladder", json { { "hops", prov.hops }, { "step_m", prov.step },
              { "step_auto", prov.stepAuto }, { "frame_height_px", prov.frameHeightPx },
              { "view_depth_m", prov.viewDepth }, { "dwell_frames", prov.dwell },
              { "stride_frames", prov.stride }, { "rows", static_cast<int64_t>(ledger.size()) },
              { "rule", "位移 = 档位下标 × step（乘出来，不累加 ⟹ 同档位两条腿位姿逐位相同）" } } },
        { "staticRef", json { { "dir", prov.staticRefDir }, { "frame", prov.staticRefFrame },
              { "used_for", "距离带与区域 id 的几何 + 「回到原位姿 vs 静态收敛」那一列（吃它的 "
                    "raw_rtgi_diffuse_full.bin = 线性域，与 dolly 行的 .bin 同一端点；**不**吃 PNG："
                    "静态臂的 PNG 出自 /readback 的可视化映射、dolly 行的 PNG 出自 /shotburst 的"
                    "交付外观映射，两套映射相减 = 曝光差）" } } },
        { "grid", json {
            { "tier", "rtgi_diffuse_full（交付面，全分辨率）" },
            { "width", prov.fullSize[0] },
            { "height", prov.fullSize[1] },
            { "radius", json { { "small", 1 }, { "big", 4 } } },
            { "block", 32 },
            { "despike", "median3 → 2x2 均值（region_metric 的交付档）" },
            { "lagDomain", "8-bit PNG 字节域 luma（LSB）——与 rtgi-dolly 同一个口径" },
            { "metricDomain", "线性辐亮度域 Rec.709 luma（raw_rtgi_diffuse_full.bin）" },
            { "rowPairing", "两条帧不是同一帧：PNG 落帧 = anchor（引擎闸门兑现），.bin 落帧 = readback_frame（实况回显，晚几帧）" },
        } },
        { "bands", json {
            { "p33", jnum(cuts.p33) },
            { "p67", jnum(cuts.p67) },
            { "source", prov.distanceSource },
            { "overridden", cuts.overridden },
            { "edges", "d < p33 → near ｜ p33 ≤ d < p67 → mid ｜ d ≥ p67 → far" },
            { "note", "距离带取自**静态帧**的几何 ⟹ 动态表与静态表是同一批区域 id" },
        } },
        { "signalFloorLsb", prov.signalFloor },
        { "taa", json { { "clip_mode", prov.taaClipMode }, { "clip_soft", prov.taaClipSoft },
              { "note", "从 rows.json 回显（0 = 不写键 = 引擎默认 0 = 门关硬盒）：表里的数属于哪一"
                        " TAA 态由它说，表本身看不出来" } } },
        { "minShare", prov.minShare },
        { "rows", arr },
        { "rowsTotal", static_cast<int64_t>(rows.size()) },
        { "rowsBelowFloor", below },
        { "ledger", led },
    };
    return doc.dump(2) + "\n";
}

void printMotionRegionTable(const std::vector<MotionRegionRow>& rows,
    const std::vector<MotionRow>& ledger, const MotionProvenance& prov)
{
    int outRows = 0;
    int movingRows = 0;
    for (const auto& r : ledger) {
        outRows += r.out && r.index > 0 ? 1 : 0;
        movingRows += r.index > 0 ? 1 : 0;
    }
    std::printf("  ┌ 动态区域表 · 往返推拉（hops=%d，step=%s m%s，锚点 dwell=%u / stride=%u）\n",
        prov.hops, num6(prov.step).c_str(), prov.stepAuto ? "＝1px 当量×0.5（自动）" : "（--step）",
        prov.dwell, prov.stride);
    std::printf("    可配对的出场行 %d 个（列①吃它）｜运动中的行 %d 个（列②③吃它们）｜静态收敛参考 = %s"
                "（线性域 .bin；不在本表打印，见 JSON 的 `return_vs_static_linear`）\n",
        outRows, movingRows, prov.staticRefDir.c_str());
    // 🔴 逐格用**同一个 printf 的宽度**打（第一版是 `line.resize(line.size() + 11 - len)` 拼串：
    // 那个 resize 没给填充字符 ⟹ `std::string` 补的是 `'\0'` ⟹ `printf("%s")` 在第一个 NUL 处
    // 截断，真机第一跑的表**只剩第一列**（而 JSON 是全的，所以只有肉眼看表才发现）。
    const char* const kRowFormat = "    %-22s %10s %10s %10s %10s %10s %10s %8lld %8lld %8lld\n";
    std::printf("    %-22s %10s %10s %10s %10s %10s %10s %8s %8s %8s\n", "区域/带", "lag p50",
        "lag p99", "signal", "lag/sig", "DCR p50", "DCR min", "#>1", "#>2", "#>4");
    for (const auto& r : rows) {
        if (r.belowFloor)
            continue;
        std::printf(kRowFormat, rowLabel(r).c_str(), num6(r.cell.lagP50).c_str(),
            num6(r.cell.lagP99).c_str(), num6(r.cell.signalP50).c_str(),
            num6(r.cell.ratioP50).c_str(), num6(r.cell.dcrRmsP50).c_str(),
            num6(r.cell.dcrRmsMin).c_str(), static_cast<long long>(r.cell.ffOver1Max),
            static_cast<long long>(r.cell.ffOver2Max), static_cast<long long>(r.cell.ffOver4Max));
    }
    std::printf("    `--` = 不可判（没有可配对的行 / 分母 ≤ %.2g LSB / 样本不够），**不是** 0。\n",
        prov.signalFloor);
    std::printf("    读法：`lag/sig` > 1 = 历史没跟上（出场比进场还差一整档的量）；`DCR min` 明显低于"
                "静态表的同区域值 = 运动中被抹平；`#>N` 高于静态 = 运动反而造出火点。\n");
}

}  // namespace RGL::imgqa
