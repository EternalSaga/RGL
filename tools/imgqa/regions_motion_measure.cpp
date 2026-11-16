//
// regions_motion_measure.cpp —— `imgqa regions --labels --motion dolly --arm <臂目录>`：
// 读往返推拉的逐行产物，**逐区域**出三列。不起引擎。
//
// ## 三列各自的原料与口径（公式一律不在本 TU）
//
//   · **列① `lag/signal`** = `rtgiLagStat(out_i, in_i, in_{i−1}, floor, 掩膜)`（`rtgi_dolly_metric`）
//     —— 同位姿往返残差 ÷ 相邻一档的静态台阶，字节域 LSB。分子分母吃同一批像素（掩膜透传到两边
//     是本轮给 `rtgiLagStat` 加的那枚默认空参数；`rtgi-dolly` 不传 ⟹ 它的读数逐位不变）。
//   · **列② 运动中的 DCR** = `dcrMetric(线性 luma, 掩膜, (1,4)p2, median3→2×2)`（`region_metric`）
//     —— 与静态表的交付列**同一把尺子**，只是图换成运动中每一行。最差那行 = 最小值（越小 = 抹得
//     越平），由 `rtgiSummarize` 在取负序列上给 max 再翻回（`region_motion.cpp`）。
//   · **列③ 运动中的火点** = `fireflyMetric` 的 `#>1 / #>2 / #>4`，逐行取**最大**（不是相加：
//     相加会把 33 行混成一坨，而「最坏那一行有多坏」才是要问的）。
//
// ## 三条承重口径
//
//   1. **区域 id 与距离带一律取自静态那一跑的几何**（`<arm>/frame<--static-frame>` 的
//      `raw_gbuffer_position.bin`）。为什么不在 dolly 行上按本帧几何重算三分位：dolly 的相机在
//      **动**，每行的距离带都会漂 ⟹ 同一行号在三列里指的不再是同一批像素，而动态表的全部意义
//      就是「与静态表那一行同不平一样」。区域固定住，运动才是唯一变量。
//   2. **静态收敛参考 = 同一个静态帧目录**（它的 `raw_rtgi_diffuse_full.png` 的字节域 luma），
//      用来出「回到原位姿那一行 vs 静态收敛帧」这一列。🔴 不另发明第二个分母：滞后比的**分母
//      始终是相邻一档的差**（`rtgiLagStat` 的原口径），静态帧只提供一个分子形态的对照。
//   3. **每一行的位姿 / 位移 / 两个落帧都从 `rows.json` 读回并原样写进结果 JSON**：跨臂复现的
//      判据 = 「两臂的每一行都是同一个 `i×step` 与同一张锚点表」，而 dolly 行的 `.bin` 落帧比
//      PNG 的绝对锚晚几帧（`/readback` 没有帧锚，见 `regions_motion.cpp` 头注口径 2）—— 这件事
//      只能靠台账说清，表里那两个帧号就是它的证据。
//
// ## 退出码
//   2 = 用法（缺 `--arm`/`--labels`、`--motion` 值不认识）；3 = 跑挂（读不到 rows.json / 阶梯
//   没有可配对的行（只跑了进场）/ 行产物缺失 / 取景对不上）。同样**不裁决画质**，所以没有 1。
//
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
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
#include "region_motion.h"
#include "region_table.h"
#include "regions_instrument.h"
#include "regions_pose.h"

namespace fs = std::filesystem;
namespace RGL::imgqa {
namespace {

using nlohmann::json;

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

Ledger readLedger(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("regions --labels --motion dolly：读不到阶梯账本 " + path.string()
            + "（先跑 `--capture --motion dolly`）");
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("rows") || !j["rows"].is_array())
        throw std::runtime_error("regions --labels --motion dolly：账本不是合法对象或缺 `rows` 数组: "
                                 + path.string());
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
        throw std::runtime_error("regions --labels --motion dolly：账本里一行都没有: " + path.string());
    return out;
}

/// 逐行读两件套：PNG → 字节域 luma（列①的原料）；`.bin` → 线性域 luma（列②③的原料）。
void loadRowImages(const Ledger& ledger, const cv::Size& fullSize,
    std::vector<cv::Mat>& outByte, std::vector<cv::Mat>& outLinear)
{
    outByte.clear();
    outLinear.clear();
    for (const auto& row : ledger.rows) {
        const cv::Mat png = readPngBgr(row.png);
        if (png.empty() || png.size() != fullSize)
            throw std::runtime_error("行 " + std::to_string(row.slot) + " 的 PNG 读不到或尺寸是 "
                + std::to_string(png.cols) + "x" + std::to_string(png.rows) + "（要 "
                + std::to_string(fullSize.width) + "x" + std::to_string(fullSize.height)
                + "）：字节域那把尺子没有原料 —— " + row.png);
        outByte.push_back(byteLuma(png));  // `byteLuma` = `imgqa.h` 的字节域 Rec.709 luma
        std::ifstream in(row.bin, std::ios::binary);
        if (!in)
            throw std::runtime_error("行 " + std::to_string(row.slot) + " 的线性附件读不到: "
                                     + row.bin + "（账本说它在，而它不在——dolly 行只删固定三项，"
                                       "交付面那一枚是保留的）");
        const auto bytes = readBytes(row.bin, "线性附件");
        outLinear.push_back(rawViewLuma(parseReadbackLayer(bytes, "rtgi_diffuse_full")));
        if (outLinear.back().size() != fullSize)
            throw std::runtime_error("行 " + std::to_string(row.slot) + " 的线性附件是 "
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
    throw std::runtime_error(
        "regions --labels --motion dolly：阶梯里**没有一对**可配对的行（出场腿缺失或只跑了进场）"
        "——「同位姿往返残差」这条立命点不成立，三列全是 NaN，别出表");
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
        const RegionLabels labels
            = loadRegionLabels(labelsArg, args.get("--tag"), armRoot);

        // 几何与静态收敛参考都来自静态帧（口径 1、2）。
        const uint32_t staticFrame = static_cast<uint32_t>(args.integer("--static-frame"));
        const fs::path staticDir = fs::path(armRoot) / ("frame" + std::to_string(staticFrame));
        if (!fs::is_directory(staticDir))
            throw std::runtime_error("找不到静态参考帧目录 " + staticDir.string()
                + "（--static-frame 给的是 " + std::to_string(staticFrame)
                + "；它是距离带、区域 id 与「回到原位姿 vs 静态收敛」那一列的来源）");
        const FrameManifest staticManifest = readFrameManifest(staticDir.string());
        requireSameFraming(labels, staticManifest, staticDir.string());
        const ReadbackLayer pos
            = loadFrameLayer(staticDir.string(), staticManifest, "gbuffer_position");
        if (static_cast<int>(pos.width) != labels.size.width
            || static_cast<int>(pos.height) != labels.size.height)
            throw std::runtime_error("静态帧的 gbuffer_position 是 " + std::to_string(pos.width)
                + "x" + std::to_string(pos.height) + "，而标签图是 "
                + std::to_string(labels.size.width) + "x" + std::to_string(labels.size.height)
                + " —— 不是同一幅（掩膜与图像对不上）");
        int64_t invalidPx = 0;
        const cv::Mat distField = rawViewDistanceField(
            pos, staticManifest.cameraPosition, staticManifest.renderOrigin, invalidPx);
        const int64_t validPx = static_cast<int64_t>(rawViewFiniteDistances(distField).size());
        if (validPx == 0)
            throw std::runtime_error("静态帧 " + staticDir.string() + " 的距离场没有有效像素");
        BandCuts cuts = tertileCuts(rawViewFiniteDistances(distField));
        const std::string bandArg = args.get("--band-thresholds");
        if (!bandArg.empty()) {
            std::string why;
            const auto over = parseBandThresholds(bandArg, why);
            if (!over) {
                std::fprintf(stderr, "%s\n", why.c_str());
                return 2;
            }
            cuts = *over;
            cuts.samples = validPx;  // 覆盖档没有「参与分位的样本数」这个量，如实记几何的有效像素数
        }
        // 「回到原位姿 vs 静态收敛」那一格的静态一端 = 静态帧的**线性附件**（与 dolly 行的 .bin
        // 同一端点、同一映射）。刻意不吃静态帧的 PNG：那张出自 `/readback` 的可视化映射，而
        // dolly 行那张出自 `/shotburst` 的交付外观映射 —— 两套映射相减得到的是曝光差
        // （第一轮实跑读到 68.32 LSB，而同位姿往返残差是 0.12 LSB）。
        const ReadbackLayer staticDelivery
            = loadFrameLayer(staticDir.string(), staticManifest, "rtgi_diffuse_full");
        if (staticDelivery.width != static_cast<uint32_t>(labels.size.width)
            || staticDelivery.height != static_cast<uint32_t>(labels.size.height))
            throw std::runtime_error("静态帧的 rtgi_diffuse_full 是 "
                + std::to_string(staticDelivery.width) + "x"
                + std::to_string(staticDelivery.height) + "，而标签图是 "
                + std::to_string(labels.size.width) + "x" + std::to_string(labels.size.height)
                + "（「vs 静态」那一格要逐像素相减）");
        const cv::Mat staticLinear = rawViewLuma(staticDelivery);

        std::vector<cv::Mat> rowByte;
        std::vector<cv::Mat> rowLinear;
        loadRowImages(ledger, labels.size, rowByte, rowLinear);

        MotionInput in;
        in.labels = labels.labels;
        in.regions = labels.regions;
        in.distField = distField;
        in.cuts = cuts;
        in.rows = ledger.rows;
        in.byteLuma = rowByte;
        in.linearLuma = rowLinear;
        in.staticLinearLuma = staticLinear;
        const std::vector<MotionRegionRow> rows = measureMotionRegions(in);

        MotionProvenance prov;
        prov.tag = labels.tag;
        prov.armDir = armRoot;
        prov.rowsLedger = (fs::path(armRoot) / "dolly" / "rows.json").string();
        prov.staticRefDir = staticDir.string();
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

        std::printf("\n── 动态区域表 · 机位 %s（往返推拉）────────\n", labels.tag.c_str());
        printMotionRegionTable(rows, ledger.rows, prov);
        const fs::path outDir = fs::path(regionPathUnderRoot(args.get("--out"))) / labels.tag;
        std::error_code ec;
        fs::create_directories(outDir, ec);
        const fs::path jsonPath = outDir / ("frame" + std::to_string(staticFrame) + "_motion.json");
        std::ofstream js(jsonPath, std::ios::binary | std::ios::trunc);
        if (!js)
            throw std::runtime_error("打不开 JSON 输出: " + jsonPath.string());
        js << motionRegionJson(rows, ledger.rows, cuts, prov);
        if (!js)
            throw std::runtime_error("写 JSON 中途失败: " + jsonPath.string());
        std::printf("    JSON → %s（含逐行阶梯账本的回显：位姿 / 位移 / 两个落帧）\n",
            jsonPath.string().c_str());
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
