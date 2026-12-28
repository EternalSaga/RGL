//
// region_motion_report.cpp —— `imgqa regions --labels --motion dolly` 那张**动态表的出表面**：
// 区域格 → JSON（`motionRegionJson`）与 → stdout 表（`printMotionRegionTable`）。
//
// 缝 = 「算出这些数」（`region_motion.cpp`，纯度量层）vs「把它们摆给人和机器读」（本文件）。
// 两种改动的频率与影响面完全不同：改列名 / 改量纲声明 / 改读法提示 = 呈现（只动这里，判据不动）；
// 改配对、掩膜透传、聚合 = 口径（必须连自检一起改）。先例 = `regions_report.cpp`（静态那一侧的
// 同一刀）与 `rtgi_dolly_report.cpp`（同一族仪器的出表 TU）。
//
// ## 出表面**必须**替判据说清的三件事（都在下面的字面量里，不是装饰）
//
//   1. **量纲**：三列全部是**线性辐亮度域**的 Rec.709 luma（`.bin` → `rawViewLuma`），表头与
//      JSON 的 `grid.lagDomain` 各写一次；旧口径（8-bit PNG 字节域 LSB）写明**已删**，理由是
//      交付面平均亮度 0.056 那一档下字节域把像素压进 0–14、地板与滞后同量级（`region_motion.h`）。
//      键名带 `_linear`、且整份 JSON 里不许再出现 `_lsb`（自检钉着）——留着旧键名 = 让读者按
//      LSB 读 3e-4 这个数。
//   2. **可比前提**：同一 `--static-frame` + 同一套标签。跨臂比 lag 的人默认它们是同一批像素，
//      所以这句必须出现在表头与 `grid.comparableIf`，而不是散在文档里。
//   3. **地板**：`floor` 那一列与 `floor` 段。没给地板时 stdout **出声**（否则读者会以为 lag
//      已经扣过噪声）。JSON **不含墙钟时间**（同 `legendJson`）⟹ 同一帧目录重算两遍逐字节相同。
//
#include "region_motion.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

#include "region_bands.h"  // bandName（带名三枚字面量的唯一出处）

namespace Knodax::imgqa {
namespace {

using nlohmann::json;

json jnum(double v)
{
    return std::isfinite(v) ? json(v) : json(nullptr);
}

json cellJson(const MotionCell& c)
{
    return json {
        { "lag_linear_p50", jnum(c.lagP50) },
        { "lag_linear_p99", jnum(c.lagP99) },
        { "signal_linear_p50", jnum(c.signalP50) },
        { "lag_over_signal_p50", jnum(c.ratioP50) },
        { "lag_over_signal_max", jnum(c.ratioMax) },
        { "lag_return_linear", jnum(c.lagReturn) },
        { "return_vs_static_linear", jnum(c.returnVsStaticLinear) },
        { "floor_linear_p50", jnum(c.floorP50) },
        { "floor_linear_p99", jnum(c.floorP99) },
        { "lag_rows", c.ratioRows },
        { "gated_rows", c.gatedRows },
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
            { "bin", r.bin },
            { "png", r.png },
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
    int64_t missing = 0;
    for (const auto& r : rows) {
        below += r.belowFloor ? 1 : 0;
        missing += std::isfinite(r.cell.floorP50) ? 0 : 1;
    }
    json doc {
        { "version", 2 },
        { "tag", prov.tag },
        { "arm", prov.armDir },
        { "rowsLedger", prov.rowsLedger },
        { "ladder", json { { "hops", prov.hops }, { "step_m", prov.step },
              // 🔴 `motion` = 这张表是哪条腿出的（dolly / truck）。地板臂的表要与它**逐字相同**
              //   才允许当分母（`requireSameLadder`）：dolly 的地板配 truck 的表，数字照样出，
              //   而分母量的是另一个方向的位移。
              { "motion", prov.motion }, { "axis", prov.axisText },
              { "step_auto", prov.stepAuto }, { "frame_height_px", prov.frameHeightPx },
              { "view_depth_m", prov.viewDepth }, { "dwell_frames", prov.dwell },
              { "stride_frames", prov.stride }, { "rows", static_cast<int64_t>(ledger.size()) },
              { "rule", "位移 = 档位下标 × step（乘出来，不累加 ⟹ 同档位两条腿位姿逐位相同）" } } },
        { "staticRef", json { { "dir", prov.staticRefDir }, { "frame", prov.staticRefFrame },
              { "used_for", "距离带与区域 id 的几何 + 「回到原位姿 vs 静态收敛」那一列 + 地板那一列"
                    "（都吃它的 raw_rtgi_diffuse_full.bin = 线性域，与 dolly 行的 .bin 同一端点；"
                    "**不**吃 PNG：静态臂的 PNG 出自 /readback 的可视化映射、dolly 行的 PNG 出自 "
                    "/shotburst 的交付外观映射，两套映射相减 = 曝光差）" } } },
        { "grid", json {
            { "tier", "rtgi_diffuse_full（交付面，全分辨率）" },
            { "width", prov.fullSize[0] },
            { "height", prov.fullSize[1] },
            { "radius", json { { "small", 1 }, { "big", 4 } } },
            { "block", 32 },
            { "despike", "median3 → 2x2 均值（region_metric 的交付档）" },
            { "lagDomain", "线性辐亮度域的 Rec.709 luma（raw_rtgi_diffuse_full.bin → rawViewLuma）。"
                  "🔴 旧口径 = 8-bit PNG 字节域 LSB，2026-11-17 已删（交付面平均亮度 0.056 时字节域"
                  "把大部分像素压进 0–14 一档，地板与滞后同量级）。`lag`/`signal`/`lag_return`/"
                  "`return_vs_static` 与 DCR/火点**现在是同一量纲**；只有 `lag_over_signal_*` 无量纲" },
            { "metricDomain", "线性辐亮度域 Rec.709 luma（raw_rtgi_diffuse_full.bin）" },
            { "comparableIf", "同一 --static-frame（距离带 + 区域 id 的几何）且同一套标签；两条任一"
                  "不同 ⟹ 每一行指的不是同一批像素，跨表的 lag 差不能归因到被测参数" },
            { "pngRole", "rows.json 里的 png 只是绝对帧锚的兑现物（/shotburst 有 start_frame 闸门、"
                  "/readback 没有）；本表**没有一列**吃它的像素" },
            { "rowPairing", "同一行的 PNG 与 .bin 不是同一帧：PNG 落帧 = anchor（引擎闸门兑现），"
                  ".bin 落帧 = readback_frame（实况回显，晚几帧）；判据只吃后者" },
        } },
        { "bands", json {
            { "p33", jnum(cuts.p33) },
            { "p67", jnum(cuts.p67) },
            { "source", prov.distanceSource },
            { "overridden", cuts.overridden },
            { "edges", "d < p33 → near ｜ p33 ≤ d < p67 → mid ｜ d ≥ p67 → far" },
            { "note", "距离带取自**静态帧**的几何 ⟹ 动态表与静态表是同一批区域 id" },
        } },
        { "floor", json {
            { "source", prov.floorSource.empty() ? json(nullptr) : json(prov.floorSource) },
            { "arm", prov.floorArm.empty() ? json(nullptr) : json(prov.floorArm) },
            { "step_m", jnum(prov.floorStep) },
            { "staticFrame", prov.floorStaticFrame },
            { "rowsMissing", missing },
            { "rule", "地板 = 同机位 / 同标签 / 同静态帧、把 --step 给成 1e-11（机位实际上不动）"
                  "再跑一遍同样阶梯所得的**同一区域行**的 lag p50（线性域）= 时域链自己在两个不同"
                  "帧之间的抖动。用途两件：① 分母门 signal ≤ 本格地板 ⟹ ratio = NaN（gated_rows "
                  "如实）；② 每行落盘 floor_linear_p50/p99，让 lag 那句读数能被读成「比地板高几倍」。"
                  "null = 本次没给 --floor-json（门退化成只挡 0，比值不能声称高于噪声）" },
            { "caveat", "地板是**一臂公共**的（本轮 = 地板臂那一档的尾配置）。换尾配置（帽子档、γ）"
                  "理论上也会换地板；跨臂比 lag 时把它当共同下界读，不要当逐臂实测读" },
        } },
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
    std::printf("  ┌ 动态区域表 · 往返阶梯 %s（hops=%d，step=%s m%s，锚点 dwell=%u / stride=%u）\n",
        prov.axisText.empty() ? "dolly（沿视线推拉）" : prov.axisText.c_str(), prov.hops,
        num6(prov.step).c_str(), prov.stepAuto ? "＝1px 当量×0.5（自动）" : "（--step）", prov.dwell,
        prov.stride);
    std::printf("    🔴 量纲 = **线性辐亮度域**的 Rec.709 luma（raw_rtgi_diffuse_full.bin / "
                "rawViewLuma）。lag / signal / 地板 同一量纲，lag/signal 无量纲。"
                "跨臂可比的前提：同一 --static-frame（%lld）与同一套标签（%s）\n",
        static_cast<long long>(prov.staticRefFrame), prov.tag.c_str());
    std::printf("    可配对的出场行 %d 个（列①吃它）｜运动中的行 %d 个（列②③吃它们）｜静态收敛参考 ="
                " %s\n",
        outRows, movingRows, prov.staticRefDir.c_str());
    if (prov.floorSource.empty())
        std::printf("    ⚠ **本次没有逐区域地板**（没给 --floor-json）⟹ 分母门只挡「两档逐位相同」，"
                    "ratio 不能声称高于噪声。地板臂 = 同机位再跑一次 `--capture --motion dolly "
                    "--step 1e-11`，它那张 JSON 就是本列的来源\n");
    else
        std::printf("    地板（逐区域，线性域）来自 %s ｜ 地板臂 %s ｜ step %s ｜ 静态帧 %lld\n",
            prov.floorSource.c_str(), prov.floorArm.c_str(), num6(prov.floorStep).c_str(),
            static_cast<long long>(prov.floorStaticFrame));
    // 🔴 逐格用**同一个 printf 的宽度**打（第一版是 `line.resize(line.size() + 11 - len)` 拼串：
    // 那个 resize 没给填充字符 ⟹ `std::string` 补的是 `'\0'` ⟹ `printf("%s")` 在第一个 NUL 处
    // 截断，真机第一跑的表**只剩第一列**（而 JSON 是全的，所以只有肉眼看表才发现）。
    const char* const kRowFormat = "    %-22s %10s %10s %10s %10s %8s %10s %10s %8lld %8lld %8lld\n";
    std::printf("    %-22s %10s %10s %10s %10s %8s %10s %10s %8s %8s %8s\n", "区域/带", "lag p50",
        "lag p99", "floor", "signal", "lag/sig", "DCR p50", "DCR min", "#>1", "#>2", "#>4");
    for (const auto& r : rows) {
        if (r.belowFloor)
            continue;
        std::printf(kRowFormat, rowLabel(r).c_str(), num6(r.cell.lagP50).c_str(),
            num6(r.cell.lagP99).c_str(), num6(r.cell.floorP50).c_str(),
            num6(r.cell.signalP50).c_str(), num6(r.cell.ratioP50).c_str(),
            num6(r.cell.dcrRmsP50).c_str(), num6(r.cell.dcrRmsMin).c_str(),
            static_cast<long long>(r.cell.ffOver1Max), static_cast<long long>(r.cell.ffOver2Max),
            static_cast<long long>(r.cell.ffOver4Max));
    }
    std::printf("    `--` = 不可判（没有可配对的行 / 分母 ≤ 本格地板（无地板时分母恰为 0）/ 样本不够）"
                "，**不是** 0。`floor` 那列 `--` = 地板臂没有这一行，此时该行的 lag **没扣过**地板。\n");
    std::printf("    读法：`lag` 与 `floor` 同一把尺子 ⟹ 「lag 比 floor 高几倍」就是历史没跟上的倍数；"
                "`lag/sig` > 1 = 出场比进场还差一整档的量；`DCR min` 明显低于静态表的同区域值 = "
                "运动中被抹平；`#>N` 高于静态 = 运动反而造出火点。\n");
}

}  // namespace Knodax::imgqa
