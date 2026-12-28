// selftest_region_table.cpp —— 「按区域算画质」这条链的**表装配层**闭式自检
// （`region_table.{h,cpp}` 的行建不建 / 三档口径 / JSON 形状，外加 `regions` 三个动作共用的
//   两枚解析件：阶梯档位表与 `--frames` 清单）。
//
// 缝 = 被测层（不是行数余量；本文件到 551 代码行被工具侧 500 上限逼出刀）：
//   · `selftest_region_geom.cpp`  = 量尺层（`raw_view` + `region_bands`：half 位模式 / 距离口径 /
//     三分位与压线归属 / 2×2 降采样「≥50%」）——量尺坏了表里每个数都是假的；
//   · 本文件                       = 表装配层——装配坏了数是真的但行错位、JSON 少一格；
//   · `selftest_region_motion.cpp` = 动态腿（往返推拉 × 区域，判据长在「同一档位出现两次」上）。
//   三层共用的输入夹具在 `selftest_region_geom_fixture.h`（单一出处；理由见那枚头注）。
//
// 入口 `checkRegionTableAll` 挂在 `checkRegionsAll` 体内（同族仪器的断言相邻排着；
// `cmdSelftest` 已正好 120 代码行上限，先例 = `checkGiAbAll` / `checkRtgiMotionAll`）。
// 全部闭式：合成图直打算子，**不读盘、不启引擎**。
//
// ## 任务钦定的「表结构」自检 ↔ 本文件的组
//   `checkTableRowsShape`（空区域不建行、`below_floor` 行存在且带标记、share 的分母 = 全帧像素、
//   mask_px = 材质类 ∩ 距离带、bbox 给裁剪图）+ `checkTableRowsTiers`（三级阶梯的网格口径各自
//   正确：行级 mask_px 走全分辨率、半分辨率档的 tier.maskPx 恰等于手算的降采样格数、两枚同图
//   同网格同掩膜的档读数逐字节相同、块 std 的块数按各自网格、窄带行过不了 50% 覆盖门时是 NaN
//   而不是 0）+ `checkTableGridGuard`（「说自己是半分辨率却给全分辨率 luma」→ 文案点名，且主算子
//   **抛**）+ `checkTableJson`（JSON 的 `grid.halfMaskRule` 带 ≥50% 规则原文、`bands` 段带切点与
//   归属规则、不可判落成 `null` 而不是 0、同一输入两次序列化逐字节相同）+ `checkLadderAndArgs`
//   （阶梯档位表逐枚钉，并与引擎落盘侧的 debug 附件白名单对账；`--frames` 的去重升序与五条非法）。
//
// ## 变异红线（每条都是「改哪一行 → 哪一条红」；实跑读数见本轮交付报告的台账文件）
//   · 空区域也建行 → `checkTableRowsShape` 的「空区域不建行」红；
//   · 把 `below_floor` 行直接不建（拿可读性阈值当统计有效性阈值）→ 行数与标记两条同时红；
//   · `share` 的分母换成「有标签的像素」→ 该条闭式 4/4096 红（占比会随规则表覆盖率漂）；
//   · 半分辨率档不做降采样、把全分辨率掩膜直接递进去 → 两条防线：`regionTierGridConsistent`
//     先红（尺寸不符），绕过它则由 `dcrMetric` 的 `requireSameSize` 抛。写下来：这一格有双层；
//   · 三档共用同一份块数（`block` 不跟档走）→ `checkTableRowsTiers` 的 far 行「两种网格各 1 块」
//     与 mid 行「两档都 blocks=0」两条同时红；
//   · 不可判补 0（`NaN` → `0.0`）→ `checkTableJson` 的「落成 null」与 `checkTableRowsTiers` 的
//     「mean 是 NaN 不是 0」同时红——「这块没噪声」与「这块量不了」在表里不能长一样；
//   · 阶梯档位表里把交付档半径从 (1,4) 改成 (1,2) → `checkLadderAndArgs` 红（采集与出表吃同一张
//     表，所以这一枚同时改两侧，跨表衔接的绝对值口径当场漂）；
//   · `--frames` 不去重 / 不升序 → `{64,256}` 那条红（同一帧目录被读两遍，表里就会出现两行同名
//     而 JSON 里没人解释）。
#include "selftest.h"

#include "selftest_region_geom_fixture.h"

#include "raw_view.h"
#include "readback.h"
#include "region_bands.h"
#include "region_table.h"
#include "regions_instrument.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

import raw_image;  // kRawReadbackOptionalAttachments（引擎落盘侧认识的 debug 附件白名单）

namespace Knodax::imgqa {
namespace {

/// 表结构 fixture：64×64 全分辨率。区域 1 = 上半 32 行；区域 2 = 行 40–41 × 列 4–5（4 个像素，
/// 恰是半分辨率网格的一整格）；区域 3 = 本帧 0 像素；区域 4 = 名单里有但标签里没有。
struct Fixture {
    cv::Mat labels;
    cv::Mat dist;
    std::vector<TierInput> tiers;
};

Fixture makeFixture()
{
    Fixture f;
    f.labels = cv::Mat::zeros(64, 64, CV_16UC1);
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 64; ++x)
            f.labels.at<uint16_t>(y, x) = 1;
    for (int y = 40; y < 42; ++y)
        for (int x = 4; x < 6; ++x)
            f.labels.at<uint16_t>(y, x) = 2;
    f.dist = rampField(64);
    TierInput halfA;
    halfA.name = "a_half";
    halfA.file = "raw_a.bin";
    halfA.radiusSmall = 1;
    halfA.radiusBig = 2;
    halfA.block = 16;  // 半分辨率 32×32 上开 16 块 ⟹ 块数与全分辨率档必然不同（正是要钉的）
    halfA.halfGrid = true;
    halfA.luma = cv::Mat(32, 32, CV_32FC1, cv::Scalar(1.0f));
    TierInput halfB = halfA;
    halfB.name = "b_half";
    TierInput full;
    full.name = "c_full";
    full.file = "raw_c.bin";
    full.radiusSmall = 1;
    full.radiusBig = 4;
    full.block = 32;
    full.halfGrid = false;
    full.luma = cv::Mat(64, 64, CV_32FC1, cv::Scalar(1.0f));
    f.tiers = { halfA, halfB, full };
    return f;
}

TableInput makeTableInput(const Fixture& f, const BandCuts& cuts)
{
    TableInput in;
    in.labels = f.labels;
    in.regions = { { 1, "big" }, { 2, "tiny" }, { 3, "absent" }, { 4, "empty" } };
    in.distField = f.dist;
    in.cuts = cuts;
    in.tiers = f.tiers;
    return in;
}

/// 找一行（找不到返回 nullptr）。
const RegionRow* findRow(const std::vector<RegionRow>& rows, uint16_t id, Band band)
{
    for (const auto& r : rows)
        if (r.id == id && r.band == band)
            return &r;
    return nullptr;
}

// ── ⑤ 表结构与网格口径 ──────────────────────────────────────────────────────────

/// 表结构（**行**这一层）：空区域不建行、`below_floor` 只是标记不是删行、share 的分母、
/// mask_px 是「材质类 ∩ 距离带」、bbox 给裁剪图。
void checkTableRowsShape(Checker& c)
{
    const Fixture f = makeFixture();
    const BandCuts cuts = tertileCuts(rawViewFiniteDistances(f.dist));
    const std::vector<RegionRow> rows = measureRegionRows(makeTableInput(f, cuts));
    bool hasAbsent = false;
    size_t bigRows = 0;
    size_t tinyRows = 0;
    for (const auto& r : rows) {
        hasAbsent = hasAbsent || r.id == 3 || r.id == 4;
        bigRows += r.id == 1 ? 1 : 0;
        tinyRows += r.id == 2 ? 1 : 0;
    }
    c.chk("表：本帧 0 像素的区域（id=3/4）**不建行**（与 below_floor 是两件事）", !hasAbsent);
    c.chk("表：区域 1 有三条带行（near/mid/far 各一）", bigRows == 3, std::to_string(bigRows));
    c.chk("表：区域 2 只在近档建行（它的 4 个像素都在近档）", tinyRows == 1,
        std::to_string(tinyRows));
    const RegionRow* tiny = findRow(rows, 2, Band::Near);
    const RegionRow* far = findRow(rows, 1, Band::Far);
    c.chk("表：小区域行存在且标 below_floor（占屏 4/4096 ≈ 0.098% < 0.5%）",
        tiny != nullptr && tiny->belowFloor);
    c.chk("表：大区域行不标 below_floor", far != nullptr && !far->belowFloor);
    c.chk("表：share 的分母 = 全帧像素（4/4096，不是「有标签的像素」）",
        tiny != nullptr && tiny->share == 4.0 / 4096.0);
    c.chk("表：区域 1/far 的 mask_px = 22 列 × 32 行 = 704（材质类 ∩ 距离带）",
        far != nullptr && far->maskPx == 704, far ? std::to_string(far->maskPx) : "无行");
    c.chk("表：区域 1/far 的 bbox = x=42 w=22 y=0 h=32（裁剪 PNG 吃它）",
        far != nullptr && far->bbox.x == 42 && far->bbox.width == 22 && far->bbox.y == 0
            && far->bbox.height == 32);
}

/// 表结构（**三档**这一层）：每档按自己的网格算掩膜与块数、同图同网格同掩膜的两档读数逐位
/// 相同、平图闭式、窄带行过不了 50% 覆盖门时是 NaN 而不是 0。
void checkTableRowsTiers(Checker& c)
{
    const Fixture f = makeFixture();
    const BandCuts cuts = tertileCuts(rawViewFiniteDistances(f.dist));
    const std::vector<RegionRow> rows = measureRegionRows(makeTableInput(f, cuts));
    const RegionRow* tiny = findRow(rows, 2, Band::Near);
    const RegionRow* far = findRow(rows, 1, Band::Far);
    c.chk("表：半分辨率档的 tier.maskPx = 手算的降采样格数（4 个像素 = 恰一整格 → 1）",
        tiny != nullptr && tiny->tiers.size() == 3 && tiny->tiers[0].maskPx == 1
            && tiny->tiers[1].maskPx == 1,
        tiny ? std::to_string(tiny->tiers[0].maskPx) : "无行");
    c.chk("表：全分辨率档的 tier.maskPx = 行级 mask_px（同网格 ⟹ 同数）",
        tiny != nullptr && tiny->tiers[2].maskPx == tiny->maskPx);
    // 用**可测**的那一行比（tiny 行样本不够 ⟹ 统计量全 NaN，而 `NaN == NaN` 恒假 —— 拿它比
    // 恒等会让一条真判据长得像假判据）。
    c.chk("表：两枚同图同网格同掩膜的档 ⟹ 六个读数逐位相同（阶梯不引入额外自由度）",
        far != nullptr && far->tiers[0].dcr.rms == far->tiers[1].dcr.rms
            && far->tiers[0].blockStd.mean == far->tiers[1].blockStd.mean
            && far->tiers[0].firefly.max == far->tiers[1].firefly.max
            && far->tiers[0].maskPx == far->tiers[1].maskPx
            && far->tiers[0].meanLuma == far->tiers[1].meanLuma
            && far->tiers[0].dcr.measurable());
    c.chk("表：交付档（全 1.0 平图）的闭式：firefly.max 恰 1.0、over1 = 0（1.0 **不** > 1.0）",
        tiny != nullptr && tiny->tiers[2].firefly.max == 1.0
            && tiny->tiers[2].firefly.over1 == 0 && tiny->tiers[2].firefly.nonFinite == 0);
    c.chk("表：平图（1.0）的块 std 恰 0 且 measurable() 真（样本够就出数，不把 0 当不可判）",
        far != nullptr && far->tiers[2].blockStd.blocks == 1 && far->tiers[2].blockStd.mean == 0.0,
        far ? std::to_string(far->tiers[2].blockStd.blocks) : "无行");
    // 每档按**自己的**网格数块（手算：far 行的全分辨率掩膜 = 列 42–63 × 行 0–31 = 704 px，
    // 64×64 上的 32 块里只有 (0,32) 覆盖 68.75% → 1 块；半分辨率掩膜 = 半列 21–31 × 半行 0–15
    // = 176 格，32×32 上的 16 块里只有 (0,16) 覆盖 68.75% → 1 块）。
    c.chk("表：块 std 按各自网格数块（far 行：半分辨率 16 块 → 1 块；全分辨率 32 块 → 1 块）",
        far != nullptr && far->tiers[0].blockStd.blocks == 1
            && far->tiers[2].blockStd.blocks == 1,
        far ? std::to_string(far->tiers[0].blockStd.blocks) + " vs "
                       + std::to_string(far->tiers[2].blockStd.blocks)
                 : "无行");
    // 同一张表的**另一行**：mid 行的掩膜是 21 列宽的窄带，两种网格下覆盖都不到 50% ⟹ 两个档
    // 都 blocks=0 且 mean=NaN（🔴 不是 0：否则「这块没噪声」与「这块量不了」在表里长一样）。
    const RegionRow* mid = findRow(rows, 1, Band::Mid);
    c.chk("表：窄带行（mid）在两种网格下都过不了 50% 覆盖门 ⟹ blocks=0 且 mean 是 NaN 不是 0",
        mid != nullptr && mid->tiers[0].blockStd.blocks == 0
            && mid->tiers[2].blockStd.blocks == 0
            && std::isnan(mid->tiers[0].blockStd.mean)
            && std::isnan(mid->tiers[2].blockStd.mean),
        mid ? std::to_string(mid->tiers[0].blockStd.blocks) + "/"
                       + std::to_string(mid->tiers[2].blockStd.blocks)
                 : "无行");
    c.chk("表：mean_luma 按档各自算（同图同掩膜 ⟹ 与全图均值 1.0 相同）",
        tiny != nullptr && tiny->tiers[2].meanLuma == 1.0);
}

void checkTableGridGuard(Checker& c)
{
    const Fixture f = makeFixture();
    TierInput lying = f.tiers[0];
    lying.luma = f.tiers[2].luma;  // 自称半分辨率，实际给全分辨率图
    const std::string why = regionTierGridConsistent(lying, f.labels.size());
    c.chk("网格守卫：说自己是半分辨率却给全分辨率 luma → 文案点名尺寸与「半径按错网格」",
        why.find("a_half") != std::string::npos && why.find("半分辨率") != std::string::npos
            && why.find("半径") != std::string::npos,
        why);
    c.chk("网格守卫：自洽的两枚（半给半、全给全）→ 空串",
        regionTierGridConsistent(f.tiers[0], f.labels.size()).empty()
            && regionTierGridConsistent(f.tiers[2], f.labels.size()).empty());
    const BandCuts cuts = tertileCuts(rawViewFiniteDistances(f.dist));
    TableInput bad = makeTableInput(f, cuts);
    bad.tiers[0] = lying;
    c.chk("网格守卫：不自洽的档进主算子 = 抛（不是静默算完一张看起来正常的表）",
        throwsStd([&] { (void)measureRegionRows(bad); }));
    TableInput wrongSize = makeTableInput(f, cuts);
    wrongSize.distField = rampField(32);
    c.chk("前提守卫：距离场与标签图尺寸不同 = 抛",
        throwsStd([&] { (void)measureRegionRows(wrongSize); }));
    TableInput emptyLuma = makeTableInput(f, cuts);
    emptyLuma.tiers[2].luma = cv::Mat();
    c.chk("前提守卫：附件 luma 是空的 = 抛（附件没读到不能出空表）",
        throwsStd([&] { (void)measureRegionRows(emptyLuma); }));
    TableInput noRegions = makeTableInput(f, cuts);
    noRegions.regions.clear();
    c.chk("前提守卫：区域名单是空的 = 抛（那是「没读到图例」而不是「这一帧没有区域」）",
        throwsStd([&] { (void)measureRegionRows(noRegions); }));
}

// ── ⑥ JSON 形状与确定性 ─────────────────────────────────────────────────────────

void checkTableJson(Checker& c)
{
    const Fixture f = makeFixture();
    const BandCuts cuts = tertileCuts(rawViewFiniteDistances(f.dist));
    const std::vector<RegionRow> rows = measureRegionRows(makeTableInput(f, cuts));
    TableProvenance prov;
    prov.tag = "selftest";
    prov.armDir = "/tmp/selftest/frame64";
    prov.manifestFrame = 65;
    prov.fullSize = { 64, 64 };
    prov.glbSha256 = "0123456789abcdef";
    TableContext ctx;
    ctx.validPx = 4096;
    ctx.invalidPx = 7;
    ctx.bandRule = "d < p33 → near ｜ p33 ≤ d < p67 → mid ｜ d ≥ p67 → far";
    ctx.maskRule = "半分辨率格命中 = 2×2 里命中数 ×2 ≥ 格面积（≥50%）";
    const std::string one = regionTableJson(rows, f.tiers, cuts, prov, ctx);
    c.chk("JSON：同一输入两次序列化**逐字节**相同（确定性重算的落盘物判据）",
        one == regionTableJson(rows, f.tiers, cuts, prov, ctx));
    c.chk("JSON：grid 段带 ≥50% 降采样规则原文（任务钦定：规则跟着数走）",
        one.find("halfMaskRule") != std::string::npos
            && one.find(ctx.maskRule) != std::string::npos);
    c.chk("JSON：每档带自己的尺寸/网格/半径/块边长（三级阶梯的口径可查）",
        one.find("\"a_half\"") != std::string::npos && one.find("\"half\"") != std::string::npos
            && one.find("\"full\"") != std::string::npos && one.find("\"radius\"") != std::string::npos
            && one.find("\"block\": 16") != std::string::npos
            && one.find("\"block\": 32") != std::string::npos);
    c.chk("JSON：bands 段有切点、归属规则、有效/无效像素数、overridden 标记与共用声明",
        one.find("\"p33\"") != std::string::npos && one.find(ctx.bandRule) != std::string::npos
            && one.find("\"validPx\": 4096") != std::string::npos
            && one.find("\"invalidPx\": 7") != std::string::npos
            && one.find("\"overridden\": false") != std::string::npos
            && one.find("sharedAcrossTiers") != std::string::npos);
    c.chk("JSON：行级带 mask_px / share / below_floor / bbox / region_id 与三档对象",
        one.find("\"mask_px\"") != std::string::npos && one.find("\"share\"") != std::string::npos
            && one.find("\"below_floor\": true") != std::string::npos
            && one.find("\"below_floor\": false") != std::string::npos
            && one.find("\"bbox\"") != std::string::npos && one.find("\"region_id\"") != std::string::npos);
    c.chk("JSON：每档带 DCR 两列、块 std 三列与块数、火点六列",
        one.find("dcr_rms") != std::string::npos && one.find("dcr_med") != std::string::npos
            && one.find("block32_std_mean") != std::string::npos
            && one.find("block32_std_p99") != std::string::npos
            && one.find("block32_std_max") != std::string::npos
            && one.find("firefly_p999") != std::string::npos
            && one.find("firefly_over1") != std::string::npos
            && one.find("firefly_over_top") != std::string::npos
            && one.find("firefly_nonfinite") != std::string::npos);
    c.chk("JSON：不可判的格落成 null 而不是 0，且 `nullMeans` 把这条读法写进产物",
        one.find(": null") != std::string::npos && one.find("\"nullMeans\"") != std::string::npos);
    c.chk("JSON：行数与 below_floor 行数的账在场",
        one.find("\"rowsTotal\"") != std::string::npos
            && one.find("\"rowsBelowFloor\": 1") != std::string::npos);
    c.chk("JSON：不含墙钟日期（两份产物要逐字节可比）", one.find("2026-") == std::string::npos);
}

// ── ⑦ 阶梯表与 CLI 共享件 ────────────────────────────────────────────────────────

void checkLadderAndArgs(Checker& c)
{
    const std::vector<TierInput> ladder = regionDefaultLadder();
    c.chk("阶梯：恰三档，序 = 信号 → 时域后 → 交付（采集与出表共用这张表）",
        ladder.size() == 3 && ladder[0].name == "rtgi_fixed"
            && ladder[1].name == "rtgi_diffuse" && ladder[2].name == "rtgi_diffuse_full");
    c.chk("阶梯：文件名 = 臂目录里的 `raw_<name>.bin`",
        ladder[0].file == "raw_rtgi_fixed.bin" && ladder[1].file == "raw_rtgi_diffuse.bin"
            && ladder[2].file == "raw_rtgi_diffuse_full.bin");
    c.chk("阶梯：半分辨率两枚用 (1,2)、交付枚用 (1,4)（`region_metric.h` 的网格档）",
        ladder[0].halfGrid && ladder[1].halfGrid && !ladder[2].halfGrid
            && ladder[0].radiusSmall == 1 && ladder[0].radiusBig == 2
            && ladder[1].radiusBig == 2 && ladder[2].radiusSmall == 1 && ladder[2].radiusBig == 4
            && ladder[0].block == 32);
    c.chk("阶梯：三枚名字都在引擎落盘侧的 debug 白名单里（否则 /readback 直接 400）",
        [&] {
            for (const auto& tier : ladder) {
                const std::string_view name(tier.name);
                const auto& whitelist = Knodax::kRawReadbackOptionalAttachments;
                if (std::find(whitelist.begin(), whitelist.end(), name) == whitelist.end())
                    return false;
            }
            return true;
        }());
    // ── 档位登记表（`--tiers` 的唯一合法值来源）──
    const auto& reg = regionTierRegistry();
    c.chk("登记表：认识 >=6 档，且**前三行就是默认阶梯**（默认名单不另抄一份）",
        reg.size() >= 6 && reg[0].name == "rtgi_fixed" && reg[1].name == "rtgi_diffuse"
            && reg[2].name == "rtgi_diffuse_full" && ladder.size() == 3
            && ladder[0].name == std::string(reg[0].name)
            && ladder[2].file == std::string(reg[2].file));
    c.chk("登记表：每一档的名字都在引擎落盘侧 debug 白名单里（否则 /readback 直接 400，表永远出不来）",
        [&] {
            for (const auto& spec : reg) {
                const auto& whitelist = Knodax::kRawReadbackOptionalAttachments;
                if (std::find(whitelist.begin(), whitelist.end(), spec.name) == whitelist.end())
                    return false;
            }
            return true;
        }());
    // 🔴 每档声明的容器格式（读回时与容器头对账的那个主人）。`rtgi_fixed2` = rgba32_sfloat
    //   是这组判据要的**修正**：旧注释写「后面四枚全是半分辨率 rgba16f」，而 `ensureRtgiFixed2Slot`
    //   吃 `kRtgiMomentFormat`（= rgba32f）⟹ 那一站在旧实现里从没跑通过（`rawViewLuma` 当时只吃 16f）。
    c.chk("登记表：`rtgi_fixed2` 声明 rgba32_sfloat、其余五档声明 rgba16_sfloat",
        [&] {
            for (const auto& spec : reg) {
                const std::string_view want
                    = spec.name == "rtgi_fixed2" ? "rgba32_sfloat" : "rgba16_sfloat";
                if (spec.format != want)
                    return false;
            }
            return true;
        }());
    c.chk("格式对账：与声明一致 = 通过；差一档 = 抛且文案同时点名实际与声明",
        regionTierFormatError("rtgi_fixed", "rgba16_sfloat").empty()
            && regionTierFormatError("rtgi_fixed2", "rgba32_sfloat").empty()
            && !regionTierFormatError("rtgi_fixed2", "rgba16_sfloat").empty());
    c.chk("格式对账（反向）：不认识的档名 = 不判（它不归登记表管，调用侧自己说清）",
        regionTierFormatError("rtgi_hitdist", "rgba16_sfloat").empty());
    // `rtgi_hitdist` **故意不进登记表**：区域的 DCR / 带通 / 火点三族算子的阈值语义是**线性辐亮度**
    // 的数（火点阈值 1/2/4/16），而它存的是米制距离（`.x` = m）——16 m 不是火点。给它出一列
    // 假数比不给它出列更坏，所以它只走「采集 + 单通道统计」那条路（`rawViewFieldStats`）。
    c.chk("`rtgi_hitdist` 在白名单里，但**不在**阶梯登记表里（不给距离场出辐亮度语义的假表）",
        Knodax::isRawReadbackOptionalAttachment("rtgi_hitdist")
            && std::find_if(reg.begin(), reg.end(), [](const TierSpec& x) {
                   return x.name == "rtgi_hitdist";
               })
                == reg.end());
    c.chk("登记表：链上游那三档都按半分辨率 (1,2) 记（与 rtgi_fixed 同尺子 ⟹ 绝对值才可比）",
        [&] {
            for (const auto& spec : reg) {
                if (spec.name == "rtgi_diffuse_full")
                    continue;
                if (!spec.halfGrid || spec.radiusSmall != 1 || spec.radiusBig != 2)
                    return false;
            }
            return true;
        }());
    const std::vector<TierInput> picked = regionTiersFromNames({ "rtgi_denoise_radiance", "rtgi_fixed" });
    c.chk("`--tiers` 按给定顺序装配（rtgi_denoise_radiance 在前就在前，不重排成字典序/登记表序）",
        picked.size() == 2 && picked[0].name == "rtgi_denoise_radiance"
            && picked[1].name == "rtgi_fixed"
            && picked[0].file == "raw_rtgi_denoise_radiance.bin" && picked[0].halfGrid
            && picked[0].radiusBig == 2 && picked[0].block == 32);
    c.chk("`--tiers`：不认识的名字抛、重名抛、空清单是**空**（默认三档是调用方的事，本层不猜）",
        throwsStd([] { (void)regionTiersFromNames({ "rtgi_nope" }); })
            && throwsStd([] { (void)regionTiersFromNames({ "rtgi_fixed", "rtgi_fixed" }); })
            && regionTiersFromNames({}).empty());
    c.chk("`--tiers` 的报错文案列出认识的名字（只说「不认识」= 逼人去翻源码）",
        [&] {
            try {
                (void)regionTiersFromNames({ "rtgi_nope" });
            } catch (const std::exception& e) {
                const std::string msg = e.what();
                return msg.find("rtgi_denoise_radiance") != std::string::npos
                    && msg.find("rtgi_diffuse_full") != std::string::npos;
            }
            return false;
        }());
    // ── 名字清单解析（--attachments / --tiers 共用一份拼法）──
    c.chk("`parseNameList`：剥首尾空白、空段抛、allowEmpty 决定空串是空列表还是用法错",
        [&] {
            const auto got = parseNameList(" a , b ", "--tiers", true);
            const bool trimmed = got.size() == 2 && got[0] == "a" && got[1] == "b";
            const bool emptyOk = parseNameList("  ", "--tiers", true).empty();
            const bool emptyBad = throwsStd([] { (void)parseNameList("", "--tiers", false); });
            const bool hole = throwsStd([] { (void)parseNameList("a,,b", "--tiers", true); });
            return trimmed && emptyOk && emptyBad && hole;
        }());
    const std::vector<uint32_t> frames = parseFrameList("256,64,64");
    c.chk("`--frames 256,64,64` → 升序去重 {64,256}（采的与读的是同一批帧目录）",
        frames.size() == 2 && frames[0] == 64 && frames[1] == 256);
    c.chk("`--frames` 空 / 0 / 非数 / 负数 / 空段 五条各抛 UsageError",
        throwsStd([] { (void)parseFrameList(""); })
            && throwsStd([] { (void)parseFrameList("0"); })
            && throwsStd([] { (void)parseFrameList("abc"); })
            && throwsStd([] { (void)parseFrameList("-5"); })
            && throwsStd([] { (void)parseFrameList("64,,256"); }));
    c.chk("`--frames` 的首尾空白放过（` 64 , 256 ` 仍得 {64,256}）",
        [] {
            const auto v = parseFrameList(" 64 , 256 ");
            return v.size() == 2 && v[0] == 64 && v[1] == 256;
        }());
    c.chk("路径展开：绝对路径原样、空串原样（= CWD，不拼成 `<root>/`）、相对路径按工程根"
          "（`--out` 两个动作认同一个目录）",
        regionPathUnderRoot("/abs/path") == "/abs/path" && regionPathUnderRoot("").empty()
            && regionPathUnderRoot("rel/path") == projectRoot() + "/rel/path");
}

}  // namespace

void checkRegionTableAll(Checker& c)
{
    checkTableRowsShape(c);
    checkTableRowsTiers(c);
    checkTableGridGuard(c);
    checkTableJson(c);
    checkLadderAndArgs(c);
}

}  // namespace Knodax::imgqa
