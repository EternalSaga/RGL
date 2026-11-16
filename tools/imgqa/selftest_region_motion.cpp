// selftest_region_motion.cpp —— `--motion dolly`（**往返推拉 × 区域**）那条动态腿的闭式自检
// （`region_motion.{h,cpp}`：阶梯配对 + 三列算到区域掩膜上 + 逐行聚合 + JSON 形状）。
//
// 另立一枚 TU 的理由（缝 = 静态口径 vs 动态口径，不是「哪个文件有空位」）：动态腿的判据全部
// 长在「同一个档位出现两次」这件事上（配不上对 ⟹ 减的是别的位姿），而静态表那一半的判据长在
// 「档位归属与网格」上。两族断言相邻排着时，改一条腿的口径要在 700 行里翻另一条腿的 fixture。
// 先例 = `selftest_rtgi_dolly.cpp`（采集）与 `selftest_rtgi_dolly_*`（判据）分文件。
// 生产代码侧的同一条缝 = `region_table.*`（静态）↔ `region_motion.*`（动态）。
//
// 入口 `checkRegionMotionAll` 挂在 `checkRegionsAll` 体内、紧跟 `checkRegionTableAll`
// （`cmdSelftest` 已正好 120 代码行上限，先例 = `checkGiAbAll` / `checkRtgiMotionAll`）。
// 全部闭式：合成图与合成数字直打算子，**不读盘、不启引擎**。
//
// ## 本文件的三条阳性锚点（哪些改动会红）
//   · **掩膜没透传给滞后比的分子或分母** → `checkMotionCellsMask` 的两份 fixture 只差「+5 落在
//     掩膜外 / 内」，区域内 lag 必须从 0 变成 5。只写「区域内 lag = 5」一条不够：掩膜完全没传
//     下去时全屏滞后也是 5，那条照样绿——所以配对的两条才是判据。
//   · **配对取错档位**（出场·档 1 去减进场·档 0）→ `checkMotionPairing` 的 pair3 点名两个下标；
//     「出场·档 0 不参与比值」那条同时挡住「把档 0 也算进去」（那会让 lag_rows 多一行而比值
//     看着仍然合理）。
//   · **火点逐行相加而不是取最大** → `checkMotionCellsQuality` 的 `#>1 = 512`（= 掩膜内像素数，
//     不是 3 × 512）红；「列②③只统计运动中的行」那条挡住把静止的档 0 也算进 metricRows。
#include "selftest.h"

#include "region_bands.h"
#include "region_motion.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {
namespace {

const int kSide = 32;  ///< fixture 边长（16×32 的区域 = 恰一半 ⟹ share 可闭式预期）

/// 造一行（只填配对与聚合要吃的字段）。
MotionRow motionRow(int slot, int index, bool out)
{
    MotionRow r;
    r.slot = slot;
    r.index = index;
    r.out = out;
    return r;
}

/// 造 `--motion dolly` 的阶梯行：进场 `0..hops` + 出场 `hops−1..0`（与采集侧同一个规则）。
std::vector<MotionRow> motionRows(int hops)
{
    std::vector<MotionRow> rows;
    for (int i = 0; i <= hops; ++i)
        rows.push_back(motionRow(static_cast<int>(rows.size()), i, false));
    for (int i = hops - 1; i >= 0; --i)
        rows.push_back(motionRow(static_cast<int>(rows.size()), i, true));
    return rows;
}

/// 常量字节域图（LSB 值可闭式预期）。
cv::Mat flatByte(int side, double value)
{
    return cv::Mat(side, side, CV_64FC1, cv::Scalar(value));
}

/// 区域 1 = 上半 16 行的标签图。
cv::Mat halfLabels()
{
    cv::Mat labels = cv::Mat::zeros(kSide, kSide, CV_16UC1);
    labels(cv::Rect(0, 0, kSide, kSide / 2)).setTo(1);
    return labels;
}

/// 动态表 fixture（hops=2 的往返阶梯 + 两件套 luma）。
/**
 * 字节域：每档一个台阶 `100 + 10·i`，出场腿再加 5 ⟹ 全屏量级的 lag 恰 5、signal 恰 10、
 * ratio 恰 0.5。`plusInside` 决定这 5 落在**掩膜内**（上半 = 区域 1）还是**掩膜外**（下半）——
 * 两份 fixture 只差这一件事，而区域内的 lag 必须从 0 变 5（掩膜没透传时两份一样，两条同时红）。
 * 线性域：恒 3.0（落在火点阈值 1/2 之间、4 之外 ⟹ `#>1`/`#>2` 数得着、`#>4` 为 0）。
 * 距离场恒 0.5 且两个切点也恒 0.5 ⟹ 「等于阈值算更远」把全部像素推给 far（near/mid 恒空）。
 */
MotionInput makeMotionInput(bool plusInside)
{
    MotionInput in;
    in.labels = halfLabels();
    in.regions = { { 1, "top" }, { 2, "absent" } };
    in.distField = cv::Mat(kSide, kSide, CV_32FC1, cv::Scalar(0.5f));
    in.cuts = BandCuts {};
    in.cuts.p33 = 0.5;
    in.cuts.p67 = 0.5;
    in.cuts.samples = kSide * kSide;
    in.rows = motionRows(2);
    for (const auto& r : in.rows) {
        const double step = 100.0 + 10.0 * r.index;
        cv::Mat img = flatByte(kSide, step);
        const int y0 = plusInside ? 0 : kSide / 2;
        for (int y = y0; y < y0 + kSide / 2; ++y) {
            double* row = img.ptr<double>(y);
            for (int x = 0; x < kSide; ++x)
                row[x] = step + (r.out ? 5.0 : 0.0);
        }
        in.byteLuma.push_back(img);
    }
    for (size_t k = 0; k < in.rows.size(); ++k)
        in.linearLuma.push_back(cv::Mat(kSide, kSide, CV_32FC1, cv::Scalar(3.0f)));
    // 静态收敛参考给**线性域**的 2.0（与行里的 3.0 差恰 1.0）：域选错就会被下面那条守卫抓住。
    in.staticLinearLuma = cv::Mat(kSide, kSide, CV_32FC1, cv::Scalar(2.0f));
    return in;
}

// ── 阶梯与配对（列① 的全部结构）─────────────────────────────────────────────────

void checkMotionPairing(Checker& c)
{
    const std::vector<int> ladder = motionLadder(2, true);
    c.chk("dolly 阶梯：hops=2 往返 = {0,1,2,1,0}（档 0 首尾各一次，峰值不重复采）",
        ladder == std::vector<int> { 0, 1, 2, 1, 0 });
    c.chk("dolly 阶梯：hops=16 往返 = 33 行（16 进 + 16 出 + 起点档 0）",
        motionLadder(16, true).size() == 33);
    const std::vector<MotionRow> rows = motionRows(2);
    c.chk("dolly 行序：hops=2 的行 = 5 行，其中出场 2 行",
        rows.size() == 5 && [&rows] {
            int out = 0;
            for (const auto& r : rows)
                out += r.out ? 1 : 0;
            return out == 2;
        }());
    // 配对：row3（出场·档 1）吃 row1（进场·档 1）与 row0（进场·档 0）。
    const auto pair3 = motionPair(rows, 3);
    c.chk("配对：出场·档 1 吃「进场·档 1」与「进场·档 0」两个行",
        pair3.first == 1 && pair3.second == 0,
        std::to_string(pair3.first) + "/" + std::to_string(pair3.second));
    const auto pair4 = motionPair(rows, 4);
    c.chk("配对：出场·档 0（回到原位姿）**不**参与 lag/signal（没有「前一档」，比值无从定义 ⟹ 不是 0）",
        pair4.first == -1 && pair4.second == -1);
    bool inLegUnpaired = true;
    for (size_t k = 0; k <= 2; ++k) {
        const auto p = motionPair(rows, k);
        inLegUnpaired = inLegUnpaired && p.first == -1 && p.second == -1;
    }
    c.chk("配对：进场腿自己不配对（分子是「出场 − 进场」，不是「进场 − 进场」）", inLegUnpaired);
    const std::vector<MotionRow> oneWay
        = { motionRow(0, 0, false), motionRow(1, 1, false), motionRow(2, 2, false) };
    bool none = true;
    for (size_t k = 0; k < oneWay.size(); ++k)
        none = none && motionPair(oneWay, k).first == -1;
    c.chk("配对：只跑了进场（没有出场腿）⟹ 一行都配不上（三列全 NaN 而不是拿进场自己减自己）", none);
    const std::vector<MotionRow> broken = { motionRow(0, 0, false), motionRow(1, 2, true) };
    c.chk("配对：阶梯被截断（出场档 2 没有对应的进场档 1/2）⟹ 不配对，而不是拿错的行凑",
        motionPair(broken, 1).first == -1);
}

// ── 列①：滞后比必须只吃这一批像素 ───────────────────────────────────────────────

void checkMotionCellsMask(Checker& c)
{
    const std::vector<MotionRegionRow> outside
        = measureMotionRegions(makeMotionInput(/*plusInside = */ false));
    // 距离场恒等于两个切点 ⟹ 「等于阈值算更远」把**全部**像素推给 far，near/mid 恒空不建行
    // （这条同时是「档位归属」在动态表里的端到端复现）。
    c.chk("动态表：距离场恒等于切点 ⟹ 只建 far 一档的行（near/mid 恒空、不建行）",
        outside.size() == 1 && outside[0].band == Band::Far && outside[0].id == 1,
        std::to_string(outside.size()));
    const MotionRegionRow& top = outside.front();
    c.chk("动态表：mask_px / share 与静态表同一套分母（16×32 = 512 / 1024）",
        top.maskPx == 512 && top.share == 0.5);
    c.chk("动态表：lag/signal 的分子分母**都**吃掩膜 ⟹ 区域内的往返残差恰 0（+5 在区域外）",
        top.cell.lagP50 == 0.0 && top.cell.lagP99 == 0.0, std::to_string(top.cell.lagP50));
    c.chk("动态表：signal（相邻一档的台阶）与掩膜无关的部分仍在 ⟹ 恰 10、ratio 恰 0",
        top.cell.signalP50 == 10.0 && top.cell.ratioP50 == 0.0,
        std::to_string(top.cell.signalP50) + "/" + std::to_string(top.cell.ratioP50));
    // hops=2 的出场腿是「档 1 → 档 0」：档 0 不配对（没有前一档），所以只有 1 行进比值。
    c.chk("动态表：参与比值的行数 = 出场腿里档 ≥1 的行数（hops=2 ⟹ 只有档 1 那 1 行）",
        top.cell.ratioRows == 1, std::to_string(top.cell.ratioRows));
    const std::vector<MotionRegionRow> inside
        = measureMotionRegions(makeMotionInput(/*plusInside = */ true));
    c.chk("动态表：同样 +5 但落在**区域内** ⟹ lag 恰 5、ratio 恰 0.5（与上面只差掩膜位置）",
        inside.front().cell.lagP50 == 5.0 && inside.front().cell.ratioP50 == 0.5
            && inside.front().cell.ratioMax == 0.5,
        std::to_string(inside.front().cell.lagP50) + "/"
            + std::to_string(inside.front().cell.ratioP50));
}

// ── 列②③ 与「回到原位姿」的两枚对照 ────────────────────────────────────────────

void checkMotionCellsQuality(Checker& c)
{
    const std::vector<MotionRegionRow> rows
        = measureMotionRegions(makeMotionInput(/*plusInside = */ true));
    const MotionCell& cell = rows.front().cell;
    c.chk("动态表：线性域恒 3.0 ⟹ 火点 #>1 与 #>2 = mask 内像素数（逐行**取最大**不是相加）、"
          "#>4 = 0、max 恰 3.0",
        cell.ffOver1Max == 512 && cell.ffOver2Max == 512 && cell.ffOver4Max == 0
            && cell.ffLumaMax == 3.0,
        std::to_string(cell.ffOver1Max));
    c.chk("动态表：列②③只统计运动中的行（档 ≥1 ⟹ 进 1、进 2、出 1 共 3 行；两条腿的档 0 不算）",
        cell.metricRows == 3, std::to_string(cell.metricRows));
    c.chk("动态表：常量的 DCR 可测但≈0，且 min ≤ p50（`min = −max(−x)` 那一步的方向对）",
        cell.dcrRmsP50 < 1e-6 && cell.dcrRmsMin <= cell.dcrRmsP50
            && std::isfinite(cell.dcrRmsMin),
        std::to_string(cell.dcrRmsMin));
    // 回到原位姿那一行（出场·档 0）：+5 在区域内的版本里它是 105，而进场·档 0 与静态参考都是 100
    // ⟹ 两枚残差都恰 5（静态参考只当**分子**的另一端，分母始终是相邻一档的差）。
    c.chk("动态表：「回到原位姿」残差 = 105−100 恰 5（字节域），「vs 静态收敛」= |3−2| 恰 1（线性域）",
        cell.lagReturn == 5.0 && cell.returnVsStaticLinear == 1.0,
        std::to_string(cell.lagReturn) + "/" + std::to_string(cell.returnVsStaticLinear));
}

// ── 前提守卫与「量不了」的形态 ──────────────────────────────────────────────────

void checkMotionCellsGuards(Checker& c)
{
    MotionInput badSize = makeMotionInput(/*plusInside = */ false);
    badSize.byteLuma.pop_back();
    c.chk("前提守卫：行数与两件套 luma 条数不等 = 抛（逐行对不上号就别出表）",
        throwsStd([&] { (void)measureMotionRegions(badSize); }));
    // 只跑进场（没有出场腿）：三列的立命点不成立 ⟹ 滞后那三格必须全 NaN + 行数 0。
    // 🔴 行截断到 2 行时两件套 luma 也必须一起截到 2 条：条数不等是**上一条**在测的错配，
    // 让它在这里悄悄抛出来，这条判据就变成「测了个异常」而不是「测了 NaN」。
    MotionInput noPairs = makeMotionInput(/*plusInside = */ false);
    noPairs.rows = { motionRow(0, 0, false), motionRow(1, 1, false) };
    noPairs.byteLuma.resize(noPairs.rows.size());
    noPairs.linearLuma.resize(noPairs.rows.size());
    noPairs.staticLinearLuma = cv::Mat();
    const std::vector<MotionRegionRow> rows = measureMotionRegions(noPairs);
    const MotionCell& cell = rows.front().cell;
    c.chk("没有可配对的行 ⟹ 滞后三列全 NaN 且 lag_rows = 0（不是「零滞后」那个 0）",
        cell.ratioRows == 0 && std::isnan(cell.ratioP50) && std::isnan(cell.lagP50)
            && std::isnan(cell.lagReturn));  // 连「回到原位姿」都没有：那条只在出场腿的档 0 上
    // 有出场腿、但没给静态收敛参考（`--static-frame` 那一帧的 PNG 读不到时上层会拒跑；这里
    // 直接测算子）：只有「vs 静态」那一格该 NaN，同位姿往返残差不受影响。
    MotionInput noStatic = makeMotionInput(/*plusInside = */ false);
    noStatic.staticLinearLuma = cv::Mat();
    const MotionCell& cell2 = measureMotionRegions(noStatic).front().cell;
    c.chk("静态参考缺席 ⟹「vs 静态收敛」那一格是 NaN，而同位姿残差照出（不拿 0 冒充已收敛）",
        std::isnan(cell2.returnVsStaticLinear) && cell2.lagReturn == 0.0,
        std::to_string(cell2.lagReturn));
    // 🔴 域守卫（本轮实跑抓到的形态）：把静态臂的 **PNG 字节域 luma**（CV_64FC1）当静态参考递进来
    // = 抛。`/shotburst` 的 PNG 与 `/readback` 的 PNG 是两套映射，相减读出来的是曝光差
    // （实跑 68.32 LSB，而同位姿往返残差 0.12 LSB），而那一格顶着「滞后」的名字。
    MotionInput wrongDomain = makeMotionInput(/*plusInside = */ false);
    wrongDomain.staticLinearLuma = flatByte(kSide, 100.0);
    c.chk("静态参考给成字节域（CV_64FC1，PNG 那条路）⟹ 抛：跨端点的两套映射相减不是滞后",
        throwsStd([&] { (void)measureMotionRegions(wrongDomain); }));
}

// ── JSON 形状与确定性 ───────────────────────────────────────────────────────────

void checkMotionJson(Checker& c)
{
    const MotionInput in = makeMotionInput(/*plusInside = */ false);
    const std::vector<MotionRegionRow> rows = measureMotionRegions(in);
    MotionProvenance prov;
    prov.tag = "selftest";
    prov.armDir = "/tmp/selftest/A";
    prov.rowsLedger = "/tmp/selftest/A/dolly/rows.json";
    prov.staticRefDir = "/tmp/selftest/A/frame256";
    prov.staticRefFrame = 256;
    prov.fullSize = { kSide, kSide };
    prov.step = 0.0002;
    prov.stepAuto = true;
    prov.hops = 2;
    prov.dwell = 8;
    prov.stride = 32;
    const std::string one = motionRegionJson(rows, in.rows, in.cuts, prov);
    c.chk("动态 JSON：同一输入两次序列化逐字节相同（确定性重算的落盘物判据）",
        one == motionRegionJson(rows, in.rows, in.cuts, prov));
    c.chk("动态 JSON：阶梯账在场（hops/step/step_auto/帧高/dwell/stride + 「乘出来不累加」的规则原文）",
        one.find("\"hops\": 2") != std::string::npos
            && one.find("\"step_auto\": true") != std::string::npos
            && one.find("同档位两条腿位姿逐位相同") != std::string::npos
            && one.find("\"dwell_frames\"") != std::string::npos);
    c.chk("动态 JSON：逐行的位姿 / 位移 / **两个落帧**（PNG 的 anchor 与 .bin 的 readback）都回显",
        one.find("\"anchor_frame\"") != std::string::npos
            && one.find("\"readback_frame\"") != std::string::npos
            && one.find("\"dist_m\"") != std::string::npos
            && one.find("\"pose_index\"") != std::string::npos
            && one.find("\"position\"") != std::string::npos);
    c.chk("动态 JSON：两域分开写明（滞后 = 字节域 LSB；DCR/火点 = 线性域）+ 配对不是同帧的告警",
        one.find("lagDomain") != std::string::npos && one.find("metricDomain") != std::string::npos
            && one.find("不是同一帧") != std::string::npos);
    c.chk("动态 JSON：距离带取自静态帧这件事写在 `bands.note`（动态表与静态表同一批区域 id 的依据）",
        one.find("距离带取自**静态帧**") != std::string::npos
            && one.find("\"staticRef\"") != std::string::npos
            && one.find("\"frame\": 256") != std::string::npos);
    c.chk("动态 JSON：三列的列名与行数账在场（lag_rows / metric_rows / rowsBelowFloor）+ 静态一端"
          "写明吃 .bin 不吃 PNG",
        one.find("lag_over_signal_p50") != std::string::npos
            && one.find("dcr_rms_min") != std::string::npos
            && one.find("firefly_over4_max") != std::string::npos
            && one.find("lag_rows") != std::string::npos
            && one.find("metric_rows") != std::string::npos
            && one.find("rowsBelowFloor") != std::string::npos
            && one.find("return_vs_static_linear") != std::string::npos
            && one.find("不**吃 PNG") != std::string::npos);
}

}  // namespace

void checkRegionMotionAll(Checker& c)
{
    checkMotionPairing(c);
    checkMotionCellsMask(c);
    checkMotionCellsQuality(c);
    checkMotionCellsGuards(c);
    checkMotionJson(c);
}

}  // namespace RGL::imgqa
