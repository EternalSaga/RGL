// selftest_region_motion.cpp —— `--motion dolly`（**往返推拉 × 区域**）那条动态腿的闭式自检
// （`region_motion.{h,cpp}`：阶梯配对 + 三列算到区域掩膜上 + 逐行聚合 + 地板门 + JSON 形状）。
//
// 另立一枚 TU 的理由（缝 = 静态口径 vs 动态口径，不是「哪个文件有空位」）：动态腿的判据全部
// 长在「同一个档位出现两次」这件事上（配不上对 ⟹ 减的是别的位姿），而静态表那一半的判据长在
// 「档位归属与网格」上。两族断言相邻排着时，改一条腿的口径要在 700 行里翻另一条腿的 fixture。
// 先例 = `selftest_rtgi_dolly.cpp`（采集）与 `selftest_rtgi_dolly_*`（判据）分文件。
// 生产代码侧同一条缝 = `region_table.*`（静态）↔ `region_motion.*`（动态）。
//
// 入口 `checkRegionMotionAll` 挂在 `checkRegionsAll` 体内、紧跟 `checkRegionTableAll`
// （`cmdSelftest` 已正好 120 代码行上限，先例 = `checkGiAbAll` / `checkRtgiMotionAll`）。
// 全部闭式：合成图与合成数字直打算子，**不读盘、不启引擎**。
//
// ## 本文件的四条阳性锚点（哪些改动会红）
//   · **掩膜没透传给滞后比的分子或分母** → `checkMotionCellsMask` 的两份 fixture 只差「+0.125 落在
//     掩膜外 / 内」，区域内 lag 必须从 0 变 0.125。只写「区域内 lag = 0.125」一条不够：掩膜完全没传
//     下去时全屏滞后也是 0.125，那条照样绿——所以配对的两条才是判据。
//   · **配对取错档位**（出场·档 1 去减进场·档 0）→ `checkMotionPairing` 的 pair3 点名两个下标；
//     「出场·档 0 不参与比值」那条同时挡住「把档 0 也算进去」（那会让 lag_rows 多一行而比值
//     看着仍然合理）。
//   · **地板门没接到分母上** → `checkMotionFloorGate` 的两份 fixture 只差地板值（0.02 < signal
//     < 0.3），`signal = 0.25` 时 ratio 必须从 0.5 变成 NaN 且 `gated_rows` 从 0 变 1。「没给地板」
//     那一条同时挡住两个反例：常数门（0.25 > 常数 ⟹ 照样出 ratio，看不出地板是实测的）与
//     「挡下就当 0」（那会让 lag/sig 变成 0 = 完美）。
//   · **火点逐行相加而不是取最大** → `checkMotionCellsQuality` 的 `#>1 = 64`（= 掩膜内那块亮斑的
//     像素数，不是 3 × 64）红；「列②③只统计运动中的行」那条挡住把静止的档 0 也算进 metricRows。
//
// ## fixture 的值为什么这么挑
// 全部是二进制精确的 2 的负幂（0.5 / 0.25 / 0.125 / 3.0）：CV_32FC1 存得下、升 CV_64FC1 无损、
// 512 个相同值求和再除也是精确的 ⟹ 断言可以写 `==` 而不是容差。字节域那套 `100 + 10i`（LSB）
// 换掉了：2026-11-17 起滞后比也在**线性辐亮度域**，量纲要与列②③ 一致。
#include "selftest.h"

#include "region_bands.h"
#include "region_crops.h"
#include "region_motion.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {
namespace {

const int kSide = 32;  ///< fixture 边长（16×32 的区域 = 恰一半 ⟹ share 可闭式预期）

/// 每档台阶（线性域）；出场腿在选定那半幅上再加 `kLagDelta`。
constexpr double kStepBase = 0.5;
constexpr double kStepPerHop = 0.25;
constexpr double kLagDelta = 0.125;
/// 静态收敛参考（线性域，全平）：与「出场·档 0」的区域内值差恰 `kStepPerHop`。
constexpr double kStaticValue = 0.25;
/// fixture 默认地板（< `kStepPerHop` ⟹ 门不开，ratio 可判）。
constexpr double kFloorLow = 0.02;
/// 高于 signal 的地板（> `kStepPerHop` ⟹ 门把这一档挡下）。
constexpr double kFloorHigh = 0.3;
/// 亮斑边长（8×8 = 64 px，全在区域内；每行同值 ⟹ lag/signal 在那 64 格上恒 0）。
constexpr int kPatchSide = 8;
constexpr double kPatchValue = 3.0;  ///< 落在火点阈值 2 与 4 之间
/// 掩膜内像素数（上半）与亮斑像素数：亮斑把 lag/signal 的均值**稀释**掉 64/512，
/// 这两个常数就是「亮斑不参与时域差」这件事的闭式预期值（0.109375 = 7/64、0.21875 = 7/32，
/// 都是二进制精确的）。
constexpr double kRegionPx = static_cast<double>(kSide) * kSide / 2.0;
constexpr double kPatchPx = static_cast<double>(kPatchSide) * kPatchSide;
constexpr double kLagPatched
    = kLagDelta * (kRegionPx - kPatchPx) / kRegionPx;          ///< 亮斑摊薄后的 lag
constexpr double kSignalPatched
    = kStepPerHop * (kRegionPx - kPatchPx) / kRegionPx;        ///< 同上摊薄后的 signal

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

/// 常量线性 luma（值可闭式预期；深度 = `rawViewLuma` 的 CV_32FC1）。
cv::Mat flatLinear(int side, double value)
{
    return cv::Mat(side, side, CV_32FC1, cv::Scalar(static_cast<float>(value)));
}

/// 区域 1 = 上半 16 行的标签图。
cv::Mat halfLabels()
{
    cv::Mat labels = cv::Mat::zeros(kSide, kSide, CV_16UC1);
    labels(cv::Rect(0, 0, kSide, kSide / 2)).setTo(1);
    return labels;
}

/// 动态表 fixture（hops=2 的往返阶梯 + 线性 luma + 一条地板）。
/**
 * 线性域：每档一个台阶 `0.5 + 0.25·i`，出场腿再加 `0.125` ⟹ 区域内的 lag 恰 0.125、signal 恰
 * 0.25、ratio 恰 0.5。`plusInside` 决定这 0.125 落在**掩膜内**（上半 = 区域 1）还是**掩膜外**
 * （下半）——两份 fixture 只差这一件事，而区域内的 lag 必须从 0 变 0.125（掩膜没透传时两份一样，
 * 两条同时红）。
 * `floor` 是**地板臂同区域行**的 lag（`MotionFloorRow`），它只当分母门：`signal ≤ floor` ⟹
 * ratio = NaN。`floors` 传空 = 本次没有地板（门退化成只挡 0）。
 * `withPatch` 在区域左上角盖一块 64 px 的 3.0 亮斑，**每行同值** ⟹ 它对 lag/signal 的贡献恒 0，
 * 只给火点那一列一个「逐行取最大 vs 相加」分得开的形状。
 * 距离场恒 0.5 且两个切点也恒 0.5 ⟹ 「等于阈值算更远」把全部像素推给 far（near/mid 恒空）。
 */
MotionInput makeMotionInput(bool plusInside, double floor = kFloorLow, bool withPatch = false)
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
    if (floor > 0.0)
        in.floors = { MotionFloorRow {
                          .id = 1, .band = Band::Far, .lagP50 = floor, .lagP99 = floor * 2.0 } };
    for (const auto& r : in.rows) {
        const double step = kStepBase + kStepPerHop * r.index;
        cv::Mat img = flatLinear(kSide, step);
        const int y0 = plusInside ? 0 : kSide / 2;
        for (int y = y0; y < y0 + kSide / 2; ++y) {
            float* row = img.ptr<float>(y);
            for (int x = 0; x < kSide; ++x)
                row[x] = static_cast<float>(step + (r.out ? kLagDelta : 0.0));
        }
        if (withPatch)
            img(cv::Rect(0, 0, kPatchSide, kPatchSide))
                .setTo(cv::Scalar(kPatchValue));  // 在上半 = 掩膜内
        in.linearLuma.push_back(img);
    }
    // 静态收敛参考给**线性域**的 0.25（与「出场·档 0」区域内的 0.625 差恰 0.375）：域或精度选错
    // 就会被下面那条守卫抓住。
    in.staticLinearLuma = flatLinear(kSide, kStaticValue);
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

// ── 列①：滞后比必须只吃这一批像素，而且是**线性域**的那批 ────────────────────────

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
    c.chk("动态表：lag/signal 的分子分母**都**吃掩膜 ⟹ 区域内的往返残差恰 0（+0.125 在区域外）",
        top.cell.lagP50 == 0.0 && top.cell.lagP99 == 0.0, std::to_string(top.cell.lagP50));
    c.chk("动态表：signal（相邻一档的台阶，**线性域**同量纲）与掩膜无关的部分仍在 ⟹ 恰 0.25、"
          "ratio 恰 0",
        top.cell.signalP50 == kStepPerHop && top.cell.ratioP50 == 0.0,
        std::to_string(top.cell.signalP50) + "/" + std::to_string(top.cell.ratioP50));
    // hops=2 的出场腿是「档 1 → 档 0」：档 0 不配对（没有前一档），所以只有 1 行进比值。
    c.chk("动态表：参与比值的行数 = 出场腿里档 ≥1 的行数（hops=2 ⟹ 只有档 1 那 1 行）",
        top.cell.ratioRows == 1 && top.cell.gatedRows == 0, std::to_string(top.cell.ratioRows));
    const std::vector<MotionRegionRow> inside
        = measureMotionRegions(makeMotionInput(/*plusInside = */ true));
    c.chk("动态表：同样 +0.125 但落在**区域内** ⟹ lag 恰 0.125、ratio 恰 0.5（与上面只差掩膜位置）",
        inside.front().cell.lagP50 == kLagDelta && inside.front().cell.ratioP50 == 0.5
            && inside.front().cell.ratioMax == 0.5,
        std::to_string(inside.front().cell.lagP50) + "/"
            + std::to_string(inside.front().cell.ratioP50));
    // 地板是**回显**的（不是只用来开门）：每行都得带着它，否则「lag 比地板高几倍」这句话没法复核。
    c.chk("动态表：本格地板逐行落进 cell（p50 用地板臂同区域的 lag p50、p99 同上）",
        inside.front().cell.floorP50 == kFloorLow
            && inside.front().cell.floorP99 == 2.0 * kFloorLow,
        std::to_string(inside.front().cell.floorP50));
}

// ── 地板门（线性域里没有 1 LSB 的天然刻度 ⟹ 分母门只能是实测）────────────────────

void checkMotionFloorGate(Checker& c)
{
    // 同一份 fixture、同一个 signal = 0.25，**只差地板值**：门必须把 ratio 从 0.5 改成 NaN。
    const MotionCell open = measureMotionRegions(makeMotionInput(true, kFloorLow)).front().cell;
    const MotionCell shut = measureMotionRegions(makeMotionInput(true, kFloorHigh)).front().cell;
    c.chk("地板门：地板 0.02 < signal ⟹ ratio 判得出（0.5）、gated_rows = 0",
        open.ratioP50 == 0.5 && open.gatedRows == 0);
    c.chk("地板门：地板 0.3 > signal（同一批图，只差地板）⟹ ratio = NaN 而不是 0，"
          "且 lag/signal 照出、gated_rows 如实",
        std::isnan(shut.ratioP50) && std::isnan(shut.ratioMax) && shut.gatedRows == 1
            && shut.ratioRows == 1 && shut.lagP50 == kLagDelta && shut.signalP50 == kStepPerHop,
        std::to_string(shut.gatedRows));
    // 没给地板 ⟹ 门退化成「只挡两档逐位相同」，而表里必须**看得见**这件事（floor 那格是 null，
    // 不是一个像样的 0）。这一条同时挡住「偷偷留一枚常数门」：常数门下 ratio 也判得出，但 floor
    // 那格会写成常数，读者以为扣过地板了。
    const MotionCell bare = measureMotionRegions(makeMotionInput(true, /*floor = */ -1.0))
                                .front().cell;
    c.chk("没有地板臂 ⟹ floor 两格都是 NaN（不是 0、不是常数），ratio 仍可判（门只挡分母恰为 0）",
        std::isnan(bare.floorP50) && std::isnan(bare.floorP99) && bare.ratioP50 == 0.5
            && bare.gatedRows == 0,
        std::to_string(bare.floorP50));
    // 地板按 (区域 id, 带) 逐格对号：区域 1 有地板、区域 2 没有 ⟹ 找不到的那格是 NaN。
    const std::vector<MotionFloorRow> floors = { MotionFloorRow {
        .id = 1, .band = Band::Far, .lagP50 = 0.02, .lagP99 = 0.04 }, MotionFloorRow {
        .id = 1, .band = Band::Near, .lagP50 = 0.5, .lagP99 = 0.9 } };
    const MotionFloorCell hitFar = findMotionFloor(floors, 1, Band::Far);
    const MotionFloorCell hitNear = findMotionFloor(floors, 1, Band::Near);
    const MotionFloorCell miss = findMotionFloor(floors, 2, Band::Far);
    c.chk("地板对号：同区域**不同带**不许混用（far 拿 far 的、near 拿 near 的、缺的那格 NaN）",
        hitFar.lagP50 == 0.02 && hitNear.lagP50 == 0.5 && std::isnan(miss.lagP50)
            && std::isnan(miss.lagP99),
        std::to_string(hitNear.lagP50));
}

// ── 列②③ 与「回到原位姿」的两枚对照 ────────────────────────────────────────────

void checkMotionCellsQuality(Checker& c)
{
    const std::vector<MotionRegionRow> rows
        = measureMotionRegions(makeMotionInput(/*plusInside = */ true, kFloorLow,
              /*withPatch = */ true));
    const MotionCell& cell = rows.front().cell;
    c.chk("动态表：每行同值的 3.0 亮斑 ⟹ 火点 #>1 与 #>2 = 掩膜内亮斑像素数（逐行**取最大**不是"
          "相加 = 3×64）、#>4 = 0、max 恰 3.0",
        cell.ffOver1Max == kPatchSide * kPatchSide && cell.ffOver2Max == kPatchSide * kPatchSide
            && cell.ffOver4Max == 0 && cell.ffLumaMax == kPatchValue,
        std::to_string(cell.ffOver1Max));
    c.chk("动态表：列②③只统计运动中的行（档 ≥1 ⟹ 进 1、进 2、出 1 共 3 行；两条腿的档 0 不算）",
        cell.metricRows == 3, std::to_string(cell.metricRows));
    c.chk("动态表：DCR 可测且 min ≤ p50（`min = −max(−x)` 那一步的方向对）",
        std::isfinite(cell.dcrRmsP50) && cell.dcrRmsMin <= cell.dcrRmsP50
            && std::isfinite(cell.dcrRmsMin),
        std::to_string(cell.dcrRmsMin));
    c.chk("动态表：亮斑每行同值 ⟹ 它对线性域的 lag / signal 只贡献「摊薄」（恰 7/64 与 7/32），"
          "比值仍是 0.5（同一批数、同一把尺子）",
        cell.lagP50 == kLagPatched && cell.signalP50 == kSignalPatched && cell.ratioP50 == 0.5,
        std::to_string(cell.lagP50) + "/" + std::to_string(cell.signalP50));
    // 回到原位姿那一行（出场·档 0）与静态收敛帧：区域内 0.625 vs 进场·档 0 的 0.5 vs 静态的 0.25
    // ⟹ 两枚残差分别恰 0.125 与 0.375（静态参考只当**分子**的另一端，分母始终是相邻一档的差）。
    const MotionCell clean
        = measureMotionRegions(makeMotionInput(/*plusInside = */ true)).front().cell;
    c.chk("动态表：「回到原位姿」残差 = 0.625−0.5 恰 0.125，「vs 静态收敛」= |0.625−0.25| 恰 0.375"
          "（两者都是**线性域**的 luma 差）",
        clean.lagReturn == kLagDelta && clean.returnVsStaticLinear == 0.375,
        std::to_string(clean.lagReturn) + "/" + std::to_string(clean.returnVsStaticLinear));
}

// ── 前提守卫与「量不了」的形态 ──────────────────────────────────────────────────

void checkMotionCellsGuards(Checker& c)
{
    MotionInput badSize = makeMotionInput(/*plusInside = */ false);
    badSize.linearLuma.pop_back();
    c.chk("前提守卫：行数与线性 luma 条数不等 = 抛（逐行对不上号就别出表）",
        throwsStd([&] { (void)measureMotionRegions(badSize); }));
    // 🔴 深度守卫：喂进来的必须是 `rawViewLuma` 的 CV_32FC1。给成 CV_64FC1 只有两种来路——
    // 别处已经升过精度（与静态表那把尺子的输入精度不再一致），或**字节域那条 PNG 路**的产物
    // （`byteLuma` 就是 double）。两种都不许静默出数。
    MotionInput wrongDepth = makeMotionInput(/*plusInside = */ false);
    wrongDepth.linearLuma.front() = cv::Mat(kSide, kSide, CV_64FC1, cv::Scalar(kStepBase));
    c.chk("前提守卫：逐行 luma 给成 CV_64FC1（字节域那把尺子的输出面）⟹ 抛：三列必须同一把尺子",
        throwsStd([&] { (void)measureMotionRegions(wrongDepth); }));
    // 只跑进场（没有出场腿）：三列的立命点不成立 ⟹ 滞后那三格必须全 NaN + 行数 0。
    // 🔴 行截断到 2 行时线性 luma 也必须一起截到 2 条：条数不等是**上一条**在测的错配，
    // 让它在这里悄悄抛出来，这条判据就变成「测了个异常」而不是「测了 NaN」。
    MotionInput noPairs = makeMotionInput(/*plusInside = */ false);
    noPairs.rows = { motionRow(0, 0, false), motionRow(1, 1, false) };
    noPairs.linearLuma.resize(noPairs.rows.size());
    noPairs.staticLinearLuma = cv::Mat();
    const std::vector<MotionRegionRow> rows = measureMotionRegions(noPairs);
    const MotionCell& cell = rows.front().cell;
    c.chk("没有可配对的行 ⟹ 滞后三列全 NaN 且 lag_rows = 0（不是「零滞后」那个 0）",
        cell.ratioRows == 0 && cell.gatedRows == 0 && std::isnan(cell.ratioP50)
            && std::isnan(cell.lagP50) && std::isnan(cell.lagReturn));  // 连「回到原位姿」都没有
    // 有出场腿、但没给静态收敛参考（`--static-frame` 那一帧的 .bin 读不到时上层会拒跑；这里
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
    wrongDomain.staticLinearLuma = cv::Mat(kSide, kSide, CV_64FC1, cv::Scalar(100.0));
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
    prov.floorSource = "/tmp/selftest/floorA/A/frame256_motion.json";
    prov.floorArm = "/tmp/selftest/floorA/A";
    prov.floorStep = 1e-11;
    prov.floorStaticFrame = 256;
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
    // 🔴 量纲声明是判据的一部分：跨臂拿这张表的人必须先看见「线性辐亮度域」与可比前提，否则
    // 0.0003 与 0.0004 谁高谁低会被读成字节域那种「差 1 LSB」的说法。
    c.chk("动态 JSON：量纲写明 = 线性辐亮度域（旧字节域口径写明已删）+ PNG 只当锚点 + "
          "跨臂可比的两条前提（同一静态帧、同一套标签）",
        one.find("线性辐亮度域") != std::string::npos
            && one.find("8-bit PNG 字节域") != std::string::npos
            && one.find("pngRole") != std::string::npos
            && one.find("comparableIf") != std::string::npos
            && one.find("没有一列") != std::string::npos);
    c.chk("动态 JSON：距离带取自静态帧这件事写在 `bands.note`（动态表与静态表同一批区域 id 的依据）",
        one.find("距离带取自**静态帧**") != std::string::npos
            && one.find("\"staticRef\"") != std::string::npos
            && one.find("\"frame\": 256") != std::string::npos);
    c.chk("动态 JSON：三列的列名与行数账在场（lag_rows / gated_rows / metric_rows / "
          "rowsBelowFloor）+ 滞后那几列的键名带 linear（旧 `_lsb` 键名不许回来）",
        one.find("lag_linear_p50") != std::string::npos
            && one.find("signal_linear_p50") != std::string::npos
            && one.find("lag_return_linear") != std::string::npos
            && one.find("return_vs_static_linear") != std::string::npos
            && one.find("dcr_rms_min") != std::string::npos
            && one.find("firefly_over4_max") != std::string::npos
            && one.find("lag_rows") != std::string::npos
            && one.find("gated_rows") != std::string::npos
            && one.find("metric_rows") != std::string::npos
            && one.find("rowsBelowFloor") != std::string::npos
            && one.find("_lsb") == std::string::npos);
    c.chk("动态 JSON：地板段在场（来源 / 哪一臂 / 它的 step 与静态帧 / 缺几行 + 「门用实测不用常数」"
          "的规则原文）",
        one.find("\"floor\"") != std::string::npos
            && one.find("/tmp/selftest/floorA/A/frame256_motion.json") != std::string::npos
            && one.find("\"arm\": \"/tmp/selftest/floorA/A\"") != std::string::npos
            && one.find("floor_linear_p50") != std::string::npos
            && one.find("rowsMissing") != std::string::npos
            && one.find("1e-11") != std::string::npos);
}


// ── 裁剪图的画法与「看哪几行」（`region_crops.*` + `selectMotionCropRows`）──────────────
//
// 出图不是判据，但**图怎么画**与**该画哪几行**都是口径：掩膜方向反了 = 把要看的那块压暗、把别处
// 留亮；窗口不固定 = 跨臂比图没有意义；选行不可复现 = 同一份数据两次跑出两张名单。这几条全部
// 闭式可算（合成小图 + 合成表行），所以必须在这里钉住，而不是等真机跑完肉眼发现。

void checkCropDrawing(Checker& c)
{
    // 窗口 = bbox 外扩 8（两侧都扩：(10,10,4,4) → (2,2,20,20)）。写成只扩右下也会「看着像」，
    // 而跨臂比图时左右两块上下文不一样 = 两张图不同窗，而 JSON 里的 window 会跟着一起骗人。
    cv::Mat mask = cv::Mat::zeros(64, 64, CV_8UC1);
    mask(cv::Rect(10, 10, 4, 4)).setTo(255);
    const cv::Rect win = cropWindow(mask, cv::Size(64, 64));
    c.chk("裁剪窗口 = 掩膜 bbox 两侧各外扩 8 px（(10,10,4,4) → (2,2,20,20)）",
        win == cv::Rect(2, 2, 20, 20), std::to_string(win.x) + "," + std::to_string(win.y) + ","
            + std::to_string(win.width) + "x" + std::to_string(win.height));
    // 掩膜贴左边界：x0 夹到 0（不许越界：OpenCV 的 ROI 越界是崩，不是补黑）
    cv::Mat edge = cv::Mat::zeros(16, 16, CV_8UC1);
    edge(cv::Rect(0, 0, 2, 2)).setTo(255);
    c.chk("裁剪窗口：掩膜贴画面边界时夹回来（(0,0,2,2) → (0,0,10,10)，不是 (−8,−8,…)）",
        cropWindow(edge, cv::Size(16, 16)) == cv::Rect(0, 0, 10, 10));
    c.chk("空掩膜出图 = 抛（没有掩膜就没有「这块是区域」，压暗整幅是冒充判据图的灰图）",
        throwsStd([&] { (void)cropWindow(cv::Mat(), cv::Size(16, 16)); }));
    // 压暗方向（🔴 阳性锚点：反了就变成「把要看的那块压暗」，图上看着更像噪声而指标没意见）
    cv::Mat bgr(64, 64, CV_8UC3, cv::Scalar(200, 200, 200));
    const cv::Mat dimmed = dimOutsideMask(bgr, mask, kCropOutsideFactor);
    c.chk("压暗：区域内原亮度不动（200），区域外压到 25%（200→50）",
        dimmed.at<cv::Vec3b>(11, 11)[0] == 200 && dimmed.at<cv::Vec3b>(0, 0)[0] == 50,
        std::to_string(dimmed.at<cv::Vec3b>(0, 0)[0]));
    cv::Mat flipped;
    cv::bitwise_not(mask, flipped);
    const cv::Mat dimmedFlip = dimOutsideMask(bgr, flipped, kCropOutsideFactor);
    c.chk("同一张图给**反掩膜** ⟹ 区域内变 50、区域外仍 200（方向反了会红，而不是看着都像噪声）",
        dimmedFlip.at<cv::Vec3b>(11, 11)[0] == 50 && dimmedFlip.at<cv::Vec3b>(0, 0)[0] == 200);
    c.chk("区域外系数 >1 = 抛（那是把区域外**提亮**，另一种图）",
        throwsStd([&] { (void)dimOutsideMask(bgr, mask, 1.5); }));
    const cv::Mat big = upscaleNearest(dimmed(cv::Rect(0, 0, 4, 4)));
    c.chk("放大 = 2× 最近邻（4×4 → 8×8 且值原样，不插值 = 不造出图里没有的过渡）",
        big.rows == 8 && big.cols == 8 && big.at<cv::Vec3b>(7, 7)[0] == 50);
    c.chk("图名 = <arm>_<cam>_dolly<slot 两位>_<region>_<band>_x2.png",
        motionCropName("N2", "A", 16, "pavement_wet", bandName(Band::Far))
            == "N2_A_dolly16_pavement_wet_far_x2.png",
        motionCropName("N2", "A", 16, "pavement_wet", bandName(Band::Far)));
    std::string why;
    const std::vector<int> slots = parseCropSlots("24,0,16,0", why);
    c.chk("--crop-rows 解析：乱序 + 重复 → 升序去重（24,0,16,0 → 0,16,24）且不出声",
        why.empty() && slots == std::vector<int> { 0, 16, 24 }, why);
    c.chk("--crop-rows 空串 = 「不出图」这个合法状态（空清单 + 不出声），不是非法",
        parseCropSlots("", why).empty() && why.empty());
    c.chk("--crop-rows 写坏（空段 / 负号）= 拒跑并出声（静默少一个位置 = 图名单进 JSON 却是缺的）",
        parseCropSlots("0,,16", why).empty() && !why.empty()
            && parseCropSlots("0,-1", why).empty() && !why.empty(),
        why);
}

/// 造一行（只填选行要吃的字段）。
MotionRegionRow cropRow(uint16_t id, const char* name, Band band, double share, bool below,
    double lag, double dcr, int64_t ff)
{
    MotionRegionRow r;
    r.id = id;
    r.region = name;
    r.band = band;
    r.share = share;
    r.belowFloor = below;
    r.cell.lagP50 = lag;
    r.cell.dcrRmsP50 = dcr;
    r.cell.ffOver1Max = ff;
    return r;
}

/// 选行 fixture：6 个材质类（前 5 类进名单）+ 一个「指标最差但低于占比地板」的行（不许进）
/// + 一个「三个指标全 NaN」的行（NaN = 无从判，不许被当成最差而进）。
std::vector<MotionRegionRow> cropTable(int64_t ffId6)
{
    return {
        cropRow(1, "c1", Band::Near, 0.30, false, 0.10, 0.50, 0),
        cropRow(1, "c1", Band::Far, 0.02, false, 0.90, 0.50, 0),
        cropRow(2, "c2", Band::Near, 0.25, false, 0.20, 0.10, 0),
        cropRow(3, "c3", Band::Near, 0.20, false, 0.20, 0.50, 0),
        cropRow(4, "c4", Band::Near, 0.15, false, 0.20, 0.50, 0),
        cropRow(5, "c5", Band::Near, 0.10, false, 0.20, 0.50, 0),
        cropRow(6, "c6", Band::Near, 0.05, false, 0.20, 0.50, ffId6),
        cropRow(7, "tiny", Band::Near, 0.40, true, 9.90, 0.01, 8888),
        cropRow(8, "nan", Band::Near, 0.04, false, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(), 0),
    };
}

void checkCropSelection(Checker& c)
{
    const std::vector<MotionRegionRow> t = cropTable(999);
    const std::vector<size_t> picked = selectMotionCropRows(t);
    const std::vector<size_t> want = { 0, 1, 2, 3, 4, 5, 6 };
    c.chk("选行：前 5 类（各取主带）+ lag 最差(1) + DCR 最差(2，已在名单) + 火点最差(6)，"
          "去重后按表行序",
        picked == want, [&picked] {
            std::string s;
            for (const size_t k : picked)
                s += std::to_string(k) + ",";
            return s;
        }());
    const auto has = [&picked](size_t k) { return std::find(picked.begin(), picked.end(), k) != picked.end(); };
    c.chk("选行：占屏 0.40 但**低于占比地板**的行不进名单（图上那就是一堆噪声），哪怕三个指标都最差",
        !has(7) && !has(8));
    c.chk("选行：三个指标全 NaN 的行不被当成「最差」拉进名单（NaN = 无从判，不是最差）", !has(8));
    const std::vector<size_t> noFf = selectMotionCropRows(cropTable(0));
    c.chk("选行：全表火点为 0 ⟹ 火点那一张**不硬凑**（没有最脏的块可看；名单少一行）",
        noFf == std::vector<size_t> { 0, 1, 2, 3, 4, 5 }, std::to_string(noFf.size()));
    c.chk("选行：同一份表两次调用给出同一张名单（图名单要进 JSON，不可复现就没法比图）",
        selectMotionCropRows(cropTable(999)) == picked);
    c.chk("选行：候选池为空（全表都低于地板）= 空名单，而不是硬挑一行",
        selectMotionCropRows({ cropRow(1, "x", Band::Near, 0.9, true, 1.0, 1.0, 1) }).empty());
}


// ── 滞后差值图（`lag` 唯一能被肉眼核对的形态）：位姿对 + 线性域相减 + 固定量程 ──
//
// 为什么要有这类图：`lag` 的定义是「同一位姿、进场那张 vs 出场那张」的差，**单帧图里不存在**
// 这个东西。所以肉眼能核对的只有噪点（火点列）与糊（DCR 列），滞后列此前只能靠读数。

void checkLagDiffOps(Checker& c)
{
    // 位姿对 = 两条腿都出现过的**最大**档位（hops=2 的阶梯 {0,1,2,1,0} ⟹ 档 1 = slot 1 与 3；
    // 峰值档 2 只在进场出现一次，没有对家）
    const std::vector<MotionRow> r2 = motionRows(2);
    const auto pair2 = farthestRoundTripPair(r2);
    c.chk("滞后图位姿对 = 两条腿都出现过的最大档位（hops=2 ⟹ 档 1 = slot 1(进) 与 3(出)，不是峰值档 2）",
        pair2.first == 1 && pair2.second == 3,
        std::to_string(pair2.first) + "/" + std::to_string(pair2.second));
    const auto pair16 = farthestRoundTripPair(motionRows(16));
    c.chk("同一规则在 hops=16（本批实跑的阶梯）上给出档 15 = slot 15(进) 与 17(出) ⟹ 图与表的"
          "「同位姿」定义逐字一致",
        pair16.first == 15 && pair16.second == 17,
        std::to_string(pair16.first) + "/" + std::to_string(pair16.second));
    std::vector<MotionRow> onlyIn;
    for (int i = 0; i <= 3; ++i)
        onlyIn.push_back(motionRow(i, i, false));
    const auto none = farthestRoundTripPair(onlyIn);
    c.chk("只跑了进场（没有出场腿）⟹ 位姿对无从定义（−1/−1），而不是拿两个进场行凑一对",
        none.first == -1 && none.second == -1);
    // 线性域相减（🔴 不许用 PNG：两套映射之差实测 68 LSB，而同位姿往返残差 0.12 LSB）
    cv::Mat a(4, 4, CV_32FC1, cv::Scalar(0.1f));
    cv::Mat b(4, 4, CV_32FC1, cv::Scalar(0.075f));
    const cv::Mat d = absDiffLinear(a, b);
    c.chk("|出场 − 进场| 在线性域算（0.1 − 0.075 = 0.025，CV_32FC1），尺寸对不上 = 抛",
        d.depth() == CV_32F && std::abs(d.at<float>(2, 2) - 0.025f) < 1e-8f
            && throwsStd([&] { (void)absDiffLinear(a, cv::Mat(5, 4, CV_32FC1, cv::Scalar(0.f))); }),
        std::to_string(d.at<float>(0, 0)));
    c.chk("差值图喂字节域（CV_64FC1）= 抛：那说明相减的两端不是同一个来源",
        throwsStd([&] {
            (void)absDiffLinear(cv::Mat(4, 4, CV_64FC1), cv::Mat(4, 4, CV_64FC1));
        }));
    // 固定量程（自适应 = 每张图一把尺子，跨图比亮暗就没意义）
    cv::Mat v(2, 2, CV_32FC1);
    v.at<float>(0, 0) = 0.0f;
    v.at<float>(0, 1) = static_cast<float>(kLagDiffFullScaleLinear);
    v.at<float>(1, 0) = static_cast<float>(kLagDiffFullScaleLinear / kLagDiffAmplify);
    v.at<float>(1, 1) = static_cast<float>(kLagDiffFullScaleLinear * 100.0);
    const cv::Mat gray = grayFromLinear(v, kLagDiffFullScaleLinear);
    c.chk("灰度映射 = 固定满量程（0 → 0、满量程 → 255、超量程 → 削到 255、量程的 1/10 → 25）",
        gray.type() == CV_8UC1 && gray.at<uint8_t>(0, 0) == 0 && gray.at<uint8_t>(0, 1) == 255
            && gray.at<uint8_t>(1, 1) == 255 && gray.at<uint8_t>(1, 0) == 26,
        std::to_string(gray.at<uint8_t>(1, 0)));
    c.chk("满量程非正数 = 抛（自适应量程就是本层禁止的那件事）",
        throwsStd([&] { (void)grayFromLinear(v, 0.0); })
            && throwsStd([&] { (void)grayFromLinear(v, -1.0); }));
    // 掩膜内的 |Δ| 统计（喂给表用的同一把描述统计）
    cv::Mat src(4, 4, CV_32FC1, cv::Scalar(0.02f));
    src.at<float>(0, 0) = std::numeric_limits<float>::quiet_NaN();
    cv::Mat mask = cv::Mat::zeros(4, 4, CV_8UC1);
    mask(cv::Rect(0, 0, 2, 2)).setTo(255);
    const std::vector<double> vals = maskedFiniteValues(src, mask);
    c.chk("掩膜内取值只收掩膜内、且非有限剔除并如实（4 格里 1 格是 NaN ⟹ 3 个样本）",
        vals.size() == 3, std::to_string(vals.size()));
    c.chk("滞后图命名（不带 slot：它属于位姿对而不是一行）与 ×10 变体只差 `_x10`",
        motionLagDiffName("N0", "A", "pavement_wet", bandName(Band::Near), false)
                == "N0_A_lagdiff_pavement_wet_near_x2.png"
            && motionLagDiffName("N0", "A", "pavement_wet", bandName(Band::Near), true)
                == "N0_A_lagdiff_pavement_wet_near_x10_x2.png",
        motionLagDiffName("N0", "A", "pavement_wet", bandName(Band::Near), true));
}

}  // namespace

void checkRegionMotionAll(Checker& c)
{
    checkMotionPairing(c);
    checkMotionCellsMask(c);
    checkMotionFloorGate(c);
    checkMotionCellsQuality(c);
    checkMotionCellsGuards(c);
    checkMotionJson(c);
    checkCropDrawing(c);
    checkCropSelection(c);
    checkLagDiffOps(c);
}

}  // namespace RGL::imgqa
