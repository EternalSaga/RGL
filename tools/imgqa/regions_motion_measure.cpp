//
// regions_motion_measure.cpp —— `imgqa regions --labels --motion dolly --arm <臂目录>`：
// 读往返推拉的逐行产物，**逐区域**出三列。不起引擎。
//
// ## 三列各自的原料与口径（公式一律不在本 TU）
//
//   · **列① `lag/signal`** = `rtgiLagStat(out_i, in_i, in_{i−1}, 本格地板, 掩膜)`（`rtgi_dolly_metric`）
//     —— 同位姿往返残差 ÷ 相邻一档的台阶。🔴 **线性辐亮度域**（`.bin`），与列②③ 同一量纲：字节域
//     在交付面平均亮度 0.056 这一档把像素压进 0–14，地板与滞后同量级，换域理由全文 →
//     `region_motion.h`。PNG 那条路在这台量具上**没有调用点**了（`/shotburst` 只负责兑现帧锚）。
//   · **列② 运动中的 DCR** = `dcrMetric(线性 luma, 掩膜, (1,4)p2, median3→2×2)`（`region_metric`）
//     —— 与静态表的交付列**同一把尺子**（含输入精度：两边都喂 `rawViewLuma` 的 CV_32FC1），只是图
//     换成运动中每一行。最差那行 = 最小值（越小 = 抹得越平），由 `rtgiSummarize` 在取负序列上给 max
//     再翻回（`region_motion.cpp`）。
//   · **列③ 运动中的火点** = `fireflyMetric` 的 `#>1 / #>2 / #>4`，逐行取**最大**（不是相加：
//     相加会把 33 行混成一坨，而「最坏那一行有多坏」才是要问的）。
//
// ## 四条承重口径
//
//   1. **区域 id 与距离带一律取自静态那一跑的几何**（`<arm>/frame<--static-frame>` 的
//      `raw_gbuffer_position.bin`）。为什么不在 dolly 行上按本帧几何重算三分位：dolly 的相机在
//      **动**，每行的距离带都会漂 ⟹ 同一行号在三列里指的不再是同一批像素，而动态表的全部意义
//      就是「与静态表那一行同不平一样」。区域固定住，运动才是唯一变量。
//   2. **静态收敛参考 = 同一个静态帧目录**（它的 `raw_rtgi_diffuse_full.bin` 的线性 luma），
//      用来出「回到原位姿那一行 vs 静态收敛帧」这一列。🔴 不另发明第二个分母：滞后比的**分母
//      始终是相邻一档的差**（`rtgiLagStat` 的原口径），静态帧只提供一个分子形态的对照。
//   3. **每一行的位姿 / 位移 / 两个落帧都从 `rows.json` 读回并原样写进结果 JSON**：跨臂复现的
//      判据 = 「两臂的每一行都是同一个 `i×step` 与同一张锚点表」，而 dolly 行的 `.bin` 落帧比
//      PNG 的绝对锚晚几帧（`/readback` 没有帧锚，见 `regions_motion.cpp` 头注口径 2）—— 这件事
//      只能靠台账说清，表里那两个帧号就是它的证据。
//   4. **线性域里没有天然的 1 LSB 刻度，所以分母门用实测地板，不用常数**（`--floor-json`）：
//      地板 = 同机位 / 同标签 / 同静态帧、`--step 1e-11`（机位实际上不动）再跑一遍同样阶梯所得
//      **同一区域行**的 `lag`（时域链自己在两个不同帧之间的抖动）。本 TU 只负责「读那张表 + 裁决
//      它与本臂是不是同一把尺子」，逐区域怎么吃它 → `region_motion.cpp`。
//      🔴 可比性守卫不是客套：地板臂的 `tag` / 网格尺寸 / `--static-frame` / 距离带切点 / 阶梯
//      （hops·dwell·stride·行数）任一条不同 ⟹ 它的 lag 量的就不是同一批像素的同一件事，把它当
//      门 = 把「量不了」洗成「量到了」。**当场拒跑**，而不是记一句警告继续出表。
//
// ## 本 TU 的三刀（缝 = 装配输入的三个阶段，不是「哪个文件有空位」）
//
// `readLedger`（阶梯账本）→ `loadStaticRef`（静态帧给几何与静态收敛参考）→ `loadFloorTable`
// （地板臂那张同口径表 + 可比性裁决），最后 `runRegionsMotionMeasure` 只做「把三份输入喂给算子
// + 落盘」。三份输入来自三个**不同的产物**（本臂 dolly / 本臂静态帧 / 另一臂的表），各自的守卫
// 与非法形态互不相干：合成一个函数时，「地板臂不同尺子」这类失效会被别的分支的 return 路径吃掉。
//
// ## 退出码
//   2 = 用法（缺 `--arm`/`--labels`、`--motion` 值不认识、`--band-thresholds` 写坏）；3 = 跑挂
//   （读不到 rows.json / 阶梯没有可配对的行（只跑了进场）/ 行产物缺失 / 取景对不上 / 地板臂不是
//   同一把尺子）。同样**不裁决画质**，所以没有 1。
//
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

#include "imgqa.h"
#include "raw_view.h"
#include "readback.h"
#include "region_bands.h"
#include "region_crops.h"
#include "region_motion.h"
#include "region_table.h"
#include "regions_motion_crops.h"
#include "regions_instrument.h"
#include "regions_pose.h"

namespace fs = std::filesystem;
namespace RGL::imgqa {
namespace {

using nlohmann::json;

const double kNaN = std::numeric_limits<double>::quiet_NaN();

/// 读 `dolly/rows.json` 的账本（阶梯参数 + 每一行的位姿/位移/两个落帧）。
struct Ledger {
    std::vector<MotionRow> rows;
    int hops = 0;
    double step = 0.0;
    bool stepAuto = false;
    double frameHeightPx = 0.0;
    double viewDepth = 0.0;
    uint32_t dwell = 0;
    uint32_t stride = 0;
    double taaClipMode = 0.0;   ///< 采集时透传的 `taa.clip_mode`（回显：读数属于哪一 TAA 态）
    double taaClipSoft = 1.0;
};

std::vector<uint8_t> readBytes(const fs::path& p, const std::string& who)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("regions --labels --motion dolly：读不到" + who + " " + p.string());
    return std::vector<uint8_t> { std::istreambuf_iterator<char> { in },
        std::istreambuf_iterator<char> {} };
}

[[noreturn]] void fail(const std::string& what)
{
    throw std::runtime_error("regions --labels --motion dolly：" + what);
}

Ledger readLedger(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        fail("读不到阶梯账本 " + path.string() + "（先跑 `--capture --motion dolly`）");
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("rows") || !j["rows"].is_array())
        fail("阶梯账本不是合法对象或缺 `rows` 数组: " + path.string());
    Ledger out;
    out.hops = j.value("hops", 0);
    out.step = j.value("step_m", 0.0);
    out.stepAuto = j.value("step_auto", false);
    out.frameHeightPx = j.value("frame_height_px", 0.0);
    out.viewDepth = j.value("view_depth_m", 0.0);
    out.dwell = static_cast<uint32_t>(j.value("dwell_frames", 0));
    out.stride = static_cast<uint32_t>(j.value("stride_frames", 0));
    if (j.contains("taa") && j["taa"].is_object()) {
        out.taaClipMode = j["taa"].value("clip_mode", 0.0);
        out.taaClipSoft = j["taa"].value("clip_soft", 1.0);
    }
    for (const auto& r : j["rows"]) {
        MotionRow row;
        row.slot = r.value("slot", 0);
        row.index = r.value("pose_index", 0);
        row.out = r.value("leg", std::string("in")) == "out";
        row.dist = r.value("dist_m", 0.0);
        row.anchor = static_cast<uint32_t>(r.value("anchor_frame", 0));
        row.dwell = static_cast<uint32_t>(r.value("dwell_frames", 0));
        row.gap = static_cast<uint32_t>(r.value("gap_frames", 0));
        row.readbackFrame = static_cast<uint32_t>(r.value("readback_frame", 0));
        row.dir = r.value("dir", std::string());
        row.png = r.value("png", std::string());
        row.bin = r.value("bin", std::string());
        const auto vec3 = [&r, &path](const char* key, std::array<double, 3>& dst) {
            if (!r.contains(key) || !r[key].is_array() || r[key].size() != 3)
                throw std::runtime_error("账本某行的 `" + std::string(key) + "` 不是三元素数组: "
                                         + path.string());
            for (int a = 0; a < 3; ++a)
                dst[a] = r[key][a].get<double>();
        };
        vec3("position", row.position);
        vec3("target", row.target);
        out.rows.push_back(std::move(row));
    }
    if (out.rows.empty())
        fail("阶梯账本里一行都没有: " + path.string());
    return out;
}

/// 逐行读**唯一**的图像输入：`raw_rtgi_diffuse_full.bin` → 线性域 Rec.709 luma（三列都吃它）。
/// 🔴 不读 PNG：字节域那把尺子在这台量具上已经没有调用点（`/shotburst` 的 PNG 只是帧锚兑现物，
/// 路径留在 `rows.json` 里做溯源）。这里**不校验 PNG 在不在**：跑完出表允许把行目录整份清掉，
/// 复现口径靠的是 `rows.json` + 结果 JSON，不是几百 MB 的中间件。
void loadRowLinear(const Ledger& ledger, const cv::Size& fullSize, std::vector<cv::Mat>& outLinear)
{
    outLinear.clear();
    for (const auto& row : ledger.rows) {
        std::ifstream in(row.bin, std::ios::binary);
        if (!in)
            fail("行 " + std::to_string(row.slot) + " 的线性附件读不到: " + row.bin
                 + "（账本说它在，而它不在——dolly 行只删固定三项与出表后的 PNG，交付面那一枚"
                   "在出表时必须还在）");
        const auto bytes = readBytes(row.bin, "线性附件");
        outLinear.push_back(rawViewLuma(parseReadbackLayer(bytes, "rtgi_diffuse_full")));
        if (outLinear.back().size() != fullSize)
            fail("行 " + std::to_string(row.slot) + " 的线性附件是 "
                 + std::to_string(outLinear.back().cols) + "x"
                 + std::to_string(outLinear.back().rows) + "，与标签图尺寸不符");
    }
}

/// 阶梯里有没有至少一对可配对的行（只跑进场 ⟹ 三列全部无从定义，这时**拒跑**而不是出一张 NaN 表）。
void requirePairedLadder(const std::vector<MotionRow>& rows)
{
    for (size_t k = 0; k < rows.size(); ++k) {
        const auto [inNow, inPrev] = motionPair(rows, k);
        if (inNow >= 0 && inPrev >= 0)
            return;
    }
    fail("阶梯里**没有一对**可配对的行（出场腿缺失或只跑了进场）"
         "——「同位姿往返残差」这条立命点不成立，三列全是 NaN，别出表");
}

// ───────────────────── 静态帧：几何 + 静态收敛参考（口径 1、2）─────────────────────

/// 静态那一跑给动态表的两样东西：距离场（→ 距离带与三分位切点）与交付面附件的线性 luma
/// （→「回到原位姿 vs 静态收敛」那一格的静态一端）。两者**必须来自同一个帧目录**：切点与
/// 参考帧不同 ⟹ 每一行的像素集合与减的那张图各来自一次取景，表上没有任何一格会因此变红。
struct StaticRef {
    fs::path dir;
    cv::Mat distField;      ///< CV_32FC1（`rawViewDistanceField` 的产物）
    BandCuts cuts;
    cv::Mat linear;         ///< 静态帧 `raw_rtgi_diffuse_full.bin` 的线性 luma（CV_32FC1）
    int64_t validPx = 0;    ///< 距离场里的有效（有限）像素数（回显，不是判据）
};

/// `--band-thresholds` 的覆盖档（空串 = 用实算三分位）。非法 = 抛 `UsageError`（rc 2 = 你敲错了，
/// 与「跑挂了」分开：这一格写坏过就不会有任何一行是对的吗？会，整列都是）。
BandCuts applyBandOverride(BandCuts cuts, int64_t validPx, const std::string& bandArg)
{
    if (bandArg.empty())
        return cuts;
    std::string why;
    const auto over = parseBandThresholds(bandArg, why);
    if (!over)
        throw UsageError(why);
    BandCuts out = *over;
    out.samples = validPx;  // 覆盖档没有「参与分位的样本数」这个量，如实记几何的有效像素数
    return out;
}

/// 读静态帧（帧目录 = `<arm>/frame<staticFrame>`）。任何一条对不上（目录不存在 / 取景与标签
/// 不同幅 / 附件尺寸不符 / 距离场全非有限）都**拒跑**：掩膜与图对不上时表照样好看，但每一行
/// 指的不是它名字上说的那块屏幕。
StaticRef loadStaticRef(
    const fs::path& armRoot, const RegionLabels& labels, uint32_t staticFrame, const std::string& bandArg)
{
    StaticRef sr;
    sr.dir = armRoot / ("frame" + std::to_string(staticFrame));
    if (!fs::is_directory(sr.dir))
        fail("找不到静态参考帧目录 " + sr.dir.string() + "（--static-frame 给的是 "
             + std::to_string(staticFrame)
             + "；它是距离带、区域 id 与「回到原位姿 vs 静态收敛」那一列的来源）");
    const FrameManifest manifest = readFrameManifest(sr.dir.string());
    requireSameFraming(labels, manifest, sr.dir.string());
    const ReadbackLayer pos = loadFrameLayer(sr.dir.string(), manifest, "gbuffer_position");
    if (static_cast<int>(pos.width) != labels.size.width || static_cast<int>(pos.height) != labels.size.height)
        fail("静态帧的 gbuffer_position 是 " + std::to_string(pos.width) + "x"
             + std::to_string(pos.height) + "，而标签图是 " + std::to_string(labels.size.width) + "x"
             + std::to_string(labels.size.height) + " —— 不是同一幅（掩膜与图像对不上）");
    int64_t invalidPx = 0;
    sr.distField
        = rawViewDistanceField(pos, manifest.cameraPosition, manifest.renderOrigin, invalidPx);
    const std::vector<double> distances = rawViewFiniteDistances(sr.distField);
    sr.validPx = static_cast<int64_t>(distances.size());
    if (sr.validPx == 0)
        fail("静态帧 " + sr.dir.string() + " 的距离场没有有效像素");
    sr.cuts = applyBandOverride(tertileCuts(distances), sr.validPx, bandArg);
    // 「回到原位姿 vs 静态收敛」那一格的静态一端 = 静态帧的**线性附件**（与 dolly 行的 .bin
    // 同一端点、同一映射、同一量纲）。刻意不吃静态帧的 PNG：那张出自 `/readback` 的可视化映射，
    // 而 dolly 行曾经那张出自 `/shotburst` 的交付外观映射 —— 两套映射相减得到的是曝光差
    // （第一轮实跑读到 68.32 LSB，而同位姿往返残差是 0.12 LSB）。
    const ReadbackLayer delivery = loadFrameLayer(sr.dir.string(), manifest, "rtgi_diffuse_full");
    if (static_cast<int>(delivery.width) != labels.size.width
        || static_cast<int>(delivery.height) != labels.size.height)
        fail("静态帧的 rtgi_diffuse_full 是 " + std::to_string(delivery.width) + "x"
             + std::to_string(delivery.height) + "，而标签图是 " + std::to_string(labels.size.width)
             + "x" + std::to_string(labels.size.height) + "（「vs 静态」那一格要逐像素相减）");
    sr.linear = rawViewLuma(delivery);
    return sr;
}

// ─────────────────────────── 地板臂那张表（口径 4）───────────────────────────

/// 本臂的「尺子指纹」：地板臂必须每一格都对得上，否则它的 lag 不是同一批像素的同一件事。
struct Caliber {
    std::string tag;
    cv::Size size { 0, 0 };
    int64_t staticFrame = -1;
    int hops = 0;
    uint32_t dwell = 0;
    uint32_t stride = 0;
    int64_t ladderRows = 0;
    BandCuts cuts;
};

/// 地板臂 JSON 里读回来的东西（逐区域 lag + 它是哪一臂、用的什么 step）。
struct FloorTable {
    std::vector<MotionFloorRow> rows;
    std::string arm;
    double step = kNaN;
    int64_t staticFrame = -1;
};

/// 两个切点是否同一把尺子（同静态帧同几何 ⟹ 本应逐位相同，这里只放 1e-9 的相对容差给
/// JSON 的十进制往返；再大就是「不同一帧」，而那必须红）。
bool sameCut(double a, double b)
{
    if (!std::isfinite(a) || !std::isfinite(b))
        return std::isnan(a) && std::isnan(b);
    const double scale = std::max(1.0, std::max(std::abs(a), std::abs(b)));
    return std::abs(a - b) <= 1e-9 * scale;
}

/// JSON 里的带名 → `Band`（三枚字面量的唯一出处仍是 `bandName`，本函数不抄第二份）。
bool bandFromJson(const std::string& text, Band& out)
{
    for (const Band b : allBands())
        if (text == bandName(b)) {
            out = b;
            return true;
        }
    return false;
}

/// 距离带切点必须逐位相同（同一静态帧 ⟹ 同一个几何分布）。不同 = 地板臂与本臂量的
/// 「同一行」根本不是同一批像素（near/mid/far 的边界挪了，整列的归因就换了）。
void requireSameBands(const json& bands, const Caliber& cal, const std::string& who)
{
    const double p33 = bands.value("p33", kNaN);
    const double p67 = bands.value("p67", kNaN);
    if (sameCut(p33, cal.cuts.p33) && sameCut(p67, cal.cuts.p67))
        return;
    fail(who + " 的距离带切点是 " + std::to_string(p33) + " / " + std::to_string(p67) + "，本臂是 "
         + std::to_string(cal.cuts.p33) + " / " + std::to_string(cal.cuts.p67)
         + "（同一静态帧本该逐位相同）");
}

/// 阶梯形状必须相同：hops / dwell / stride / 行数任一条不同 ⟹ 两条阶梯的「同位姿残差」不是
/// 同一件事（每行的历史帧数与档位数都换了）。`step_m` **必须不同**（地板臂就是靠 step ≈ 0 造
/// 地板），所以只回显、不比对。
void requireSameLadder(const json& lad, const Caliber& cal, const std::string& who)
{
    const int hops = lad.value("hops", -1);
    const auto dwell = static_cast<uint32_t>(lad.value("dwell_frames", 0));
    const auto stride = static_cast<uint32_t>(lad.value("stride_frames", 0));
    const int64_t rows = lad.value("rows", -1);
    if (hops == cal.hops && dwell == cal.dwell && stride == cal.stride && rows == cal.ladderRows)
        return;
    fail(who + " 的阶梯是 hops=" + std::to_string(hops) + " dwell=" + std::to_string(dwell)
         + " stride=" + std::to_string(stride) + " rows=" + std::to_string(rows) + "，本臂是 hops="
         + std::to_string(cal.hops) + " dwell=" + std::to_string(cal.dwell) + " stride="
         + std::to_string(cal.stride) + " rows=" + std::to_string(cal.ladderRows)
         + "（每行的历史帧数不同 ⟹ 两条阶梯的「同位姿残差」不是同一件事）");
}

/// 五件事必须一致（头注口径 4 的理由）：标签 `tag`、网格尺寸、`--static-frame`、距离带切点、
/// 阶梯形状。缺段 = 那压根不是本命令出的表（手改过的 / 别的子命令的），也拒。
void requireFloorCaliber(const json& j, const Caliber& cal, const std::string& who)
{
    if (j.value("tag", std::string()) != cal.tag)
        fail(who + " 的 tag 是 `" + j.value("tag", std::string()) + "`，本臂是 `" + cal.tag
             + "`（标签不同 ⟹ 每一行不是同一批像素）");
    if (!j.contains("grid") || !j.contains("ladder") || !j.contains("staticRef")
        || !j.contains("bands") || !j["rows"].is_array())
        fail(who + " 缺 `grid` / `ladder` / `staticRef` / `bands` / `rows` 之一（不是本命令出的表）");
    const auto& grid = j["grid"];
    if (grid.value("width", 0) != cal.size.width || grid.value("height", 0) != cal.size.height)
        fail(who + " 的网格是 " + std::to_string(grid.value("width", 0)) + "x"
             + std::to_string(grid.value("height", 0)) + "，本臂是 " + std::to_string(cal.size.width)
             + "x" + std::to_string(cal.size.height));
    const int64_t floorFrame = j["staticRef"].value("frame", -1);
    if (floorFrame != cal.staticFrame)
        fail(who + " 的 --static-frame 是 " + std::to_string(floorFrame) + "，本臂是 "
             + std::to_string(cal.staticFrame) + "（距离带与区域 id 的几何都由它给）");
    requireSameBands(j["bands"], cal, who);
    requireSameLadder(j["ladder"], cal, who);
}

/// 逐区域行读 lag 两枚（p50 当分母门、p99 供落盘）。缺键 / null = **NaN 而不是 0**：
/// 「地板臂那一格量不了」与「地板是 0（= 完美）」是两件事，后者会让下一行的 ratio 全开。
void readFloorRow(const json& r, const std::string& who, std::vector<MotionFloorRow>& out)
{
    MotionFloorRow f;
    f.id = static_cast<uint16_t>(r.value("region_id", 0));
    const std::string bandText = r.value("band", std::string());
    if (!bandFromJson(bandText, f.band))
        fail(who + " 里有一条行的 band 是 `" + bandText + "`（不认识的名 ⟹ 对不上号）");
    const auto& cell = r["cell"];
    const auto pick = [&cell](const char* key) {
        return cell.contains(key) && cell[key].is_number() ? cell[key].get<double>() : kNaN;
    };
    f.lagP50 = pick("lag_linear_p50");
    f.lagP99 = pick("lag_linear_p99");
    out.push_back(f);
}

std::vector<MotionFloorRow> readFloorRows(const json& j, const std::string& who)
{
    std::vector<MotionFloorRow> out;
    for (const auto& r : j["rows"]) {
        if (!r.contains("cell") || !r["cell"].is_object())
            continue;  // 本命令的每一行都带 cell；不带 = 别处手改过的表，那格当「没有地板」
        readFloorRow(r, who, out);
    }
    if (out.empty())
        fail(who + " 里一行区域都没有（那张表本身就没出数，不能当门）");
    return out;
}

/**
 * 读地板臂的结果 JSON（同一台量具上一次 `--labels --motion dolly` 的产物）。
 * 版本必须是 2：version 1 = **旧口径**（滞后比在 8-bit 字节域）出的表，它的 lag 与现在的线性域
 * lag 不是同一个量纲，拿它当门 = 用一个别的单位的数去挡分母。
 */
/**
 * 读 `--capture --delivery-shot` 落的 `<arm>/delivery/delivery.json`（交付外观那一帧的回执）。
 * 不在场 = 返回空路径（出图侧据此在清单里写 `whyNot`，而不是静默少一族图）。
 * 帧号读的是 `anchor_frame` = `/shotburst` 的**绝对锚点**（闸门兑现 ⟹ 落帧就是它），
 * 🔴 不是 `frame<N>/manifest.json` 里那个落帧：判据附件要等这次 burst 烧掉的十来帧才结算，
 * 两个帧号说的是两件事，混谈就等于给交付图编了一个它没有的帧号。
 */
struct DeliveryShot {
    fs::path file;
    int64_t frame = -1;
    std::string note;
};

DeliveryShot loadDeliveryShot(const fs::path& armRoot)
{
    DeliveryShot shot;
    const fs::path rec = armRoot / "delivery" / "delivery.json";
    std::ifstream in(rec, std::ios::binary);
    if (!in)
        return shot;
    json j;
    try {
        j = json::parse(in);
    } catch (const std::exception& e) {
        fail("读 " + rec.string() + " 失败（" + e.what()
             + "）：交付外观的回执坏了就出不了 beauty 图，别拿别的帧凑");
    }
    shot.file = j.value("file", std::string());
    shot.frame = j.value("anchor_frame", -1);
    shot.note = j.value("note", std::string());
    if (shot.file.empty() || !fs::exists(shot.file))
        fail(rec.string() + " 记着交付外观在 " + shot.file.string() + "，而它不在");
    return shot;
}

FloorTable loadFloorTable(const fs::path& path, const Caliber& cal)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        fail("读不到地板臂的结果 JSON " + path.string()
             + "（地板臂 = 同机位再跑一次 `--capture --motion dolly --step 1e-11`，"
               "它出的 `frame<N>_motion.json` 就是本列的来源）");
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        fail("地板 JSON 不是合法对象: " + path.string());
    const int version = j.value("version", 0);
    if (version != 2)
        fail("地板 JSON 的 version = " + std::to_string(version)
             + "，本工具写的是 2 ⟹ 那是**旧口径**（滞后比在 8-bit 字节域）出的表，它的 lag 与现在的"
               "线性域 lag 不是同一个量纲，不能当门。重跑地板臂。");
    const std::string who = "地板臂 " + path.string();
    requireFloorCaliber(j, cal, who);
    FloorTable out;
    out.arm = j.value("arm", std::string());
    out.staticFrame = j["staticRef"].value("frame", -1);
    out.step = j["ladder"].value("step_m", kNaN);
    out.rows = readFloorRows(j, who);
    return out;
}

// ─────────────────────────────── 落盘 ───────────────────────────────

/// 结果 JSON 的落点 = `<--out>/<tag>/frame<静态帧>_motion.json`。
/// 🔴 文件名里带静态帧号（不带时间戳）⟹ 同一帧目录重算两遍**写在同一个文件上**，逐字节相同
/// 才是可复核的（写两个文件名 = 让「确定性」这件事没有判据）。
fs::path writeMotionJson(const std::string& outArg, const std::string& tag, uint32_t staticFrame,
    const std::string& text)
{
    const fs::path outDir = fs::path(regionPathUnderRoot(outArg)) / tag;
    std::error_code ec;
    fs::create_directories(outDir, ec);
    const fs::path jsonPath = outDir / ("frame" + std::to_string(staticFrame) + "_motion.json");
    std::ofstream js(jsonPath, std::ios::binary | std::ios::trunc);
    if (!js)
        throw std::runtime_error("打不开 JSON 输出: " + jsonPath.string());
    js << text;
    if (!js)
        throw std::runtime_error("写 JSON 中途失败: " + jsonPath.string());
    return jsonPath;
}

}  // namespace

int runRegionsMotionMeasure(const Args& args)
{
    const std::string armRoot = regionPathUnderRoot(args.get("--arm"));
    const std::string labelsArg = regionPathUnderRoot(args.get("--labels"));
    if (armRoot.empty() || labelsArg.empty()) {
        std::fprintf(stderr,
            "--arm 与 --labels 都要给（臂目录里有 `dolly/rows.json` 与逐行产物；标签图给区域 id"
            "与尺寸）。本命令**不起引擎**。\n");
        return 2;
    }
    int rc = 0;
    try {
        const Ledger ledger = readLedger(fs::path(armRoot) / "dolly" / "rows.json");
        requirePairedLadder(ledger.rows);
        const RegionLabels labels = loadRegionLabels(labelsArg, args.get("--tag"), armRoot);
        // `--crop-rows` 先解析：slot 写坏是**用法**错误（rc 2），不该在读完 33 张共几百 MB 附件
        // 之后才响（下面那几条守卫都是「跑挂了」rc 3 的形态，两类不能混）。
        std::string cropWhy;
        const std::vector<int> cropSlots = parseCropSlots(args.get("--crop-rows"), cropWhy);
        if (!cropWhy.empty())
            throw UsageError(cropWhy);
        const uint32_t staticFrame = static_cast<uint32_t>(args.integer("--static-frame"));
        const StaticRef sr
            = loadStaticRef(armRoot, labels, staticFrame, args.get("--band-thresholds"));

        // 地板（口径 4）：`--floor-json` 不给就是「没有地板」——本层不自己编一枚常数当门。
        // 🔴 顺序承重：**先**裁地板臂是不是一把尺子，**再**去读 33 张共 ~250 MB 的附件。反过来
        // 排的话，一个打错的 `--floor-json`（别的机位 / 别的静态帧）要先把整幅读进内存才红。
        const std::string floorArg = regionPathUnderRoot(args.get("--floor-json"));
        FloorTable floor;
        if (!floorArg.empty()) {
            Caliber cal;
            cal.tag = labels.tag;
            cal.size = labels.size;
            cal.staticFrame = staticFrame;
            cal.hops = ledger.hops;
            cal.dwell = ledger.dwell;
            cal.stride = ledger.stride;
            cal.ladderRows = static_cast<int64_t>(ledger.rows.size());
            cal.cuts = sr.cuts;
            floor = loadFloorTable(floorArg, cal);
        }

        std::vector<cv::Mat> rowLinear;
        loadRowLinear(ledger, labels.size, rowLinear);

        MotionInput in;
        in.labels = labels.labels;
        in.regions = labels.regions;
        in.distField = sr.distField;
        in.cuts = sr.cuts;
        in.rows = ledger.rows;
        in.linearLuma = rowLinear;
        in.staticLinearLuma = sr.linear;
        in.floors = floor.rows;
        const std::vector<MotionRegionRow> rows = measureMotionRegions(in);

        MotionProvenance prov;
        prov.tag = labels.tag;
        prov.armDir = armRoot;
        prov.rowsLedger = (fs::path(armRoot) / "dolly" / "rows.json").string();
        prov.staticRefDir = sr.dir.string();
        prov.staticRefFrame = staticFrame;
        prov.fullSize = { labels.size.width, labels.size.height };
        prov.glbSha256 = labels.glbSha256;
        prov.step = ledger.step;
        prov.stepAuto = ledger.stepAuto;
        prov.frameHeightPx = ledger.frameHeightPx;
        prov.viewDepth = ledger.viewDepth;
        prov.hops = ledger.hops;
        prov.dwell = ledger.dwell;
        prov.stride = ledger.stride;
        prov.taaClipMode = ledger.taaClipMode;
        prov.taaClipSoft = ledger.taaClipSoft;
        prov.floorSource = floorArg;
        prov.floorArm = floor.arm;
        prov.floorStep = floor.step;
        prov.floorStaticFrame = floor.staticFrame;

        std::printf("\n── 动态区域表 · 机位 %s（往返推拉）────────\n", labels.tag.c_str());
        printMotionRegionTable(rows, ledger.rows, prov);
        const fs::path jsonPath = writeMotionJson(
            args.get("--out"), labels.tag, staticFrame, motionRegionJson(rows, ledger.rows, sr.cuts, prov));
        std::printf("    JSON → %s（含逐行阶梯账本的回显：位姿 / 位移 / 两个落帧 + 每行的地板）\n",
            jsonPath.string().c_str());
        if (!cropSlots.empty()) {
            MotionCropSpec cs;
            cs.labels = labels.labels;
            cs.distField = sr.distField;
            cs.cuts = sr.cuts;
            cs.rows = rows;
            cs.ledger = ledger.rows;
            cs.slots = cropSlots;
            // 图落哪：默认 `<arm>/dollycrops`。**地板臂要出同一套图时必须换目录**
            // （`--crop-dir`）：地板臂的差分图与主阶梯的差分图同名（同区域同带同量程档），
            // 落进同一目录就互相覆盖 —— 而这两张并排看正是「变化比自身抖动大几倍」的唯一读法。
            const std::string cropDirArg = regionPathUnderRoot(args.get("--crop-dir"));
            cs.cropDir = cropDirArg.empty() ? fs::path(armRoot) / "dollycrops" : fs::path(cropDirArg);
            cs.listPath = jsonPath.parent_path()
                / ("frame" + std::to_string(staticFrame) + "_motion_crops.json");
            // 图名里的臂名 = 臂目录的**上一级**目录名（`<sweep>/N0/A` → `N0`），机位 = 标签 tag。
            cs.arm = fs::path(armRoot).parent_path().filename().string();
            cs.cam = labels.tag;
            cs.tag = labels.tag;
            cs.staticFrame = staticFrame;
            cs.linear = &rowLinear;  // 出表已经读好的 33 张线性 luma（滞后差值图不再读第二遍）
            // 起点档（slot 0）只出一份：`--crop-shared-start` 时本臂不重复画，清单里指到 N0 那一叠。
            cs.wantStartRow = !args.has("--crop-shared-start");
            if (!cs.wantStartRow) {
                const fs::path ref = fs::path(armRoot).parent_path().parent_path() / "N0"
                    / labels.tag / "dollycrops";
                cs.startRowReference = ref.string() + "/（同机位 N0 臂的 dolly00_* 那一批）";
            }
            const DeliveryShot delivery = loadDeliveryShot(armRoot);
            cs.beautyPng = delivery.file;
            cs.beautyFrame = delivery.frame;
            cs.beautyNote = delivery.note;
            const std::vector<MotionCropFile> crops = writeMotionCrops(cs);
            std::printf("    裁剪图 %zu 张（单帧）+ 差分/三联/交付外观（见清单 lagDiff / beauty 段）"
                        " → %s ｜ 清单（含每区域窗口与逐张量程）→ %s\n",
                crops.size(), cs.cropDir.string().c_str(), cs.listPath.string().c_str());
        }
    } catch (const UsageError& e) {
        std::fprintf(stderr, "  [用法] %s\n", e.what());
        rc = 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "  [出表失败] %s\n", e.what());
        rc = 3;
    }
    return rc;
}

}  // namespace RGL::imgqa
