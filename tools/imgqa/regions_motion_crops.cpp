//
// regions_motion_crops.cpp —— `writeMotionCrops` 的实现（读每一行的可视化 PNG / 两帧线性 luma /
// 交付外观 PNG → 固定窗口 + 掩膜压暗 + 2× 最近邻 → 落盘 → 出清单 JSON）。画法本体全在
// `region_crops.cpp`，本文件只有 IO 与「哪一行 / 哪张图 / 落到哪」这三件事。
//
// 🔴 清单里每行都带 `window`（原图坐标）与两个落帧：读图的人要跨臂/跨行比两张图，先要对窗；
// 而窗口只从**静态那一跑**的几何算一次（`buildTargets` 每区域调一次，全部 slot 复用同一矩形），
// 所以「同区域跨臂跨行同窗」是**结构上**成立的，不是靠约定。
//
// ## 三类图各自回答什么（2026-11-17 换轨；写在这里免得下一个人又拿它们互问对方的问题）
//
//   · `dollyNN_*`（单帧）与 `beauty_*`（交付外观）—— 回答「**糊不糊 / 噪不噪**」。前者是 GI 附件的
//     log2 可视化（声明过尺度，但**不是**交付画面），后者是 `/shotburst` 无附件那张 = 用户真正
//     看到的那一帧。上一批只有前者，用户反馈「看不出好不好」有一半成因在此：拿一张去噪中间面
//     判最终画面。
//   · `lagdiff_p99_*` / `lagdiff_p50_*` —— 回答「**变没变**」。满量程取该区域该带的分位并把数值
//     画在图上（见 `region_crops.h` 第 4 条），所以两张同区域的图比的是「各自满量程的几倍」，
//     不是"谁更白"。
//   · `lagtriplet_*` —— 回答「**变了的那块原来是哪块**」。差分图单独看会飘（一串亮斑对不回砖缝），
//     三联把它自己的两个输入摆在旁边。
//
// 🔴 差分图**不回答**「好不好」，也不回答「是滞后还是噪声」：`|Δ|` 同时吃这两件事。要把它们分开
// 只有两条路：扣掉本臂自己的地板（`frame<N>_motion.json` 的 `floor_linear_p50`），或者给地板臂
// （`--step 1e-11` 那一跑）也出一张同样的差分图并排看。本轮未做后者。
//
#include "regions_motion_crops.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>

#include "imgqa.h"  // readPngBgr（PNG 的唯一读法，不自己 imdecode）
#include "rtgi_dolly_metric.h"  // rtgiSummarize（清单里的 mean/p50/p99/max 用它，不另写描述统计）

namespace fs = std::filesystem;
namespace Knodax::imgqa {
namespace {

using nlohmann::json;

[[noreturn]] void fail(const std::string& what)
{
    throw std::runtime_error("regions --labels --motion dolly --crop-rows：" + what);
}

/// 一个「表行」在某张图上的画法：窗口 + **同一窗口内的**掩膜（压暗只在这块矩形里做，省两次
/// 全幅拷贝；数学与全幅压暗后裁剪逐像素相同，因为压暗是逐点的）。
struct DrawTarget {
    uint16_t id = 0;
    std::string region;
    Band band = Band::Near;
    cv::Rect window {};
    cv::Mat winMask;  ///< CV_8UC1，255 = 区域内（已经裁到 window）
};

/// 某一行的 GI 附件可视化 PNG（与它自己的 `.bin` 同一帧）+ 尺寸对账。缺文件 = 抛并点名行号：
/// 静默少出一张图，而清单里那条还在，读图的人会以为「这块区域没画出来是因为指标没意见」。
cv::Mat readRowPng(const MotionRow& row, const cv::Size& expected)
{
    const fs::path png = fs::path(row.dir) / "raw_rtgi_diffuse_full.png";
    cv::Mat img = readPngBgr(png.string());
    if (img.empty())
        fail("行 " + std::to_string(row.slot) + " 读不到可视化 PNG " + png.string()
             + "（单帧裁剪图的唯一来源；`/readback` 会连同 .bin 一起写它）");
    if (img.size() != expected)
        fail("行 " + std::to_string(row.slot) + " 的可视化 PNG 是 " + std::to_string(img.cols) + "x"
             + std::to_string(img.rows) + "，与标签图 " + std::to_string(expected.width) + "x"
             + std::to_string(expected.height) + " 不符（掩膜与图对不上就别出图）");
    return img;
}

/// slot → 账本里的那一行（`--crop-rows` 写了个不存在的 slot = 抛并点名，而不是跳过）。
const MotionRow& ledgerRowAt(const std::vector<MotionRow>& ledger, int slot)
{
    const auto it = std::find_if(ledger.begin(), ledger.end(),
        [slot](const MotionRow& r) { return r.slot == slot; });
    if (it == ledger.end())
        fail("账本里没有 slot " + std::to_string(slot) + "（--crop-rows 写坏了）");
    return *it;
}

/// slot → `spec.linear` 里的下标（该 vector 与 `spec.ledger` 同序）。
size_t indexOfSlot(const MotionCropSpec& spec, int slot)
{
    for (size_t k = 0; k < spec.ledger.size(); ++k)
        if (spec.ledger[k].slot == slot)
            return k;
    fail("账本里找不到 slot " + std::to_string(slot));
}

/// 表行 → 画法清单（窗口每区域只算一次）。
std::vector<DrawTarget> buildTargets(
    const MotionCropSpec& spec, const std::vector<size_t>& picked)
{
    std::array<cv::Mat, 3> bandFull;
    const auto bandOrder = allBands();
    for (size_t b = 0; b < bandOrder.size(); ++b)
        bandFull[b] = bandMask(spec.distField, spec.cuts, bandOrder[b]);
    std::vector<DrawTarget> targets;
    targets.reserve(picked.size());
    for (const size_t k : picked) {
        const MotionRegionRow& r = spec.rows[k];
        size_t bi = 0;
        for (; bi < bandOrder.size(); ++bi)
            if (bandOrder[bi] == r.band)
                break;
        if (bi >= bandOrder.size())
            fail("表行 `" + r.region + "` 的带名对不上 allBands()（内部不一致）");
        const cv::Mat mask = regionBandMask(spec.labels, r.id, bandFull[bi]);
        DrawTarget t;
        t.id = r.id;
        t.region = r.region;
        t.band = r.band;
        t.window = cropWindow(mask, spec.labels.size());
        t.winMask = mask(t.window).clone();
        targets.push_back(std::move(t));
    }
    return targets;
}

json windowJson(const cv::Rect& w)
{
    return json { { "x", w.x }, { "y", w.y }, { "w", w.width }, { "h", w.height } };
}

json num(double v)
{
    return std::isfinite(v) ? json(v) : json(nullptr);
}

/// 该区域该带的 `|Δ|` 描述统计（**只算一次**，三张图共用）：与表同一把尺子（`rtgiSummarize`），
/// 取的是图上看得到的那批像素（窗口内的掩膜），线性域。
RtgiSummary lagSummary(const DrawTarget& t, const cv::Mat& diff)
{
    return rtgiSummarize(maskedFiniteValues(diff(t.window), t.winMask));
}

/// 落盘前先压暗区域外，**再**接色标（顺序反了就会把色标一起压暗，或者把色标裁掉）。
void writeColoredCrop(const MotionCropSpec& spec, const std::string& file, const cv::Mat& content,
    const cv::Mat& winMask, double scale, const std::string& caption, const char* what)
{
    const cv::Mat dimmed = dimOutsideMask(content, winMask, kCropOutsideFactor);
    const cv::Mat withBar = appendColorbar(dimmed, scale, caption);
    if (!cv::imwrite((spec.cropDir / file).string(), upscaleNearest(withBar)))
        fail(std::string("写") + what + "失败: " + (spec.cropDir / file).string());
}

/// 一张差分值图（色带 + 画在图里的色标）。`quantileText` = `p99` / `p50`（量程档，进文件名与清单），
/// `candidate` = 该档的分位值（退化逻辑在 `pickScaleLinear`，退化原因进清单不换图）。
json drawLagColored(const MotionCropSpec& spec, const DrawTarget& t, const MotionRow& in,
    const MotionRow& out, const cv::Mat& diff, const RtgiSummary& st, const char* quantileText,
    double candidate)
{
    std::string why;
    const double scale = pickScaleLinear(candidate, st.max, why);
    MotionCropFile f;  // 复用同一个「图的事实」类型：清单里各类图逐条同构
    f.slot = out.slot;
    f.regionId = t.id;
    f.region = t.region;
    f.band = t.band;
    f.window = t.window;
    f.sourceFrame = out.readbackFrame;
    f.distM = out.dist;
    f.poseIndex = out.index;
    f.outLeg = true;
    f.file = motionLagDiffName(spec.arm, spec.cam, t.region, bandName(t.band), quantileText);
    // 🔴 图上画出来的每个字都得是 ASCII：OpenCV 内置 Hershey 字体没有 CJK / 希腊字母 / 全角竖线，
    // 画出来是方块 —— 一张带着"看不懂的方块"的色标比没有色标更坏（读者会以为刻度坏了）。
    const std::string caption = std::string("viridis 0 ... ") + quantileText + " = " + scaleText(scale)
        + "  linear luma   |d| = out f" + std::to_string(out.readbackFrame) + " - in f"
        + std::to_string(in.readbackFrame) + "   magenta = non-finite";
    writeColoredCrop(spec, f.file, colorizeLinear(diff(t.window), scale), t.winMask, scale, caption,
        "滞后差值图");
    json entry = { { "file", f.file }, { "kind", "lagdiff" }, { "region", t.region },
        { "region_id", t.id }, { "band", bandName(t.band) }, { "scaleQuantile", quantileText },
        { "fullScaleLinear", scale }, { "colormap", "viridis(9 锚点线性插值，本层自算)" },
        { "nonFiniteColor", "#ff00ff" }, { "window", windowJson(t.window) },
        { "inSlot", in.slot }, { "outSlot", out.slot }, { "inFrame", in.readbackFrame },
        { "outFrame", out.readbackFrame }, { "pose_index", out.index }, { "dist_m", out.dist },
        { "mean_abs_diff", num(st.mean) }, { "p50", num(st.p50) }, { "p99", num(st.p99) },
        { "max", num(st.max) }, { "samples", st.n } };
    if (!why.empty())
        entry["scaleFallback"] = why;
    return entry;
}

/**
 * 三联图 `[进场 | 出场 | |Δ|]`。
 * 左右两格 = 两帧的**线性 luma 灰度面板**，共用一把尺子（= 两帧掩膜内取值并集的 p99）——否则并排
 * 比亮暗没有意义；右格 = |Δ| 的 viridis，量程与 `lagdiff_p99_*` 同一档 ⟹ 三联里的色标与单张图
 * 逐字对得上。每格左上角的标签是 ASCII（见 `drawLagColored` 那条 🔴）。
 */
json drawLagTriplet(const MotionCropSpec& spec, const DrawTarget& t, const MotionRow& in,
    const cv::Mat& inLuma, const MotionRow& out, const cv::Mat& outLuma, const cv::Mat& diff,
    const RtgiSummary& st)
{
    std::string whyLuma;
    std::string whyDelta;
    std::vector<double> both = maskedFiniteValues(inLuma(t.window), t.winMask);
    const std::vector<double> second = maskedFiniteValues(outLuma(t.window), t.winMask);
    both.insert(both.end(), second.begin(), second.end());
    const RtgiSummary lumaSt = rtgiSummarize(both);
    const double lumaScale = pickScaleLinear(lumaSt.p99, lumaSt.max, whyLuma);
    const double deltaScale = pickScaleLinear(st.p99, st.max, whyDelta);

    const cv::Mat panelIn = grayPanelFromLinear(inLuma(t.window), lumaScale);
    const cv::Mat panelOut = grayPanelFromLinear(outLuma(t.window), lumaScale);
    const cv::Mat panelDelta = colorizeLinear(diff(t.window), deltaScale);
    std::vector<cv::Mat> panels;
    const std::array<std::pair<const cv::Mat*, std::string>, 3> labeled = {
        std::make_pair(&panelIn,
            "in  f" + std::to_string(in.readbackFrame) + "  luma 0..." + scaleText(lumaScale)),
        std::make_pair(&panelOut,
            "out f" + std::to_string(out.readbackFrame) + "  same scale"),
        std::make_pair(&panelDelta, "|d| p99 = " + scaleText(deltaScale)) };
    for (auto& [panel, label] : labeled) {
        cv::Mat one = dimOutsideMask(*panel, t.winMask, kCropOutsideFactor);  // 逐格压暗（同一掩膜）
        drawPanelLabel(one, label);
        panels.push_back(std::move(one));
    }
    cv::Mat trip = hstackPanels(panels);
    MotionCropFile f;
    f.slot = out.slot;
    f.regionId = t.id;
    f.region = t.region;
    f.band = t.band;
    f.window = t.window;
    f.sourceFrame = out.readbackFrame;
    f.distM = out.dist;
    f.poseIndex = out.index;
    f.outLeg = true;
    const std::string caption = "left/mid = linear luma gray, scale 0..." + scaleText(lumaScale)
        + " (p99 of both frames)   right = |d| viridis 0..." + scaleText(deltaScale)
        + "   magenta = non-finite";
    const cv::Mat withBar = appendColorbar(trip, deltaScale, caption);  // 色标只对右格成立，caption 里写明
    f.file = motionLagTripletName(spec.arm, spec.cam, t.region, bandName(t.band));
    if (!cv::imwrite((spec.cropDir / f.file).string(), upscaleNearest(withBar)))
        fail("写滞后三联图失败: " + (spec.cropDir / f.file).string());
    json entry = { { "file", f.file }, { "kind", "lagtriplet" }, { "region", t.region },
        { "region_id", t.id }, { "band", bandName(t.band) },
        { "panels", json::array({ "in", "out", "absdiff" }) },
        { "lumaFullScaleLinear", lumaScale }, { "lumaScaleQuantile", "p99(两帧并集)" },
        { "fullScaleLinear", deltaScale }, { "scaleQuantile", "p99" },
        { "colormap", "左右两格 = 灰度；右格 = viridis(自算 9 锚点)；非有限 = #ff00ff" },
        { "window", windowJson(t.window) }, { "inSlot", in.slot }, { "outSlot", out.slot },
        { "inFrame", in.readbackFrame }, { "outFrame", out.readbackFrame },
        { "pose_index", out.index }, { "dist_m", out.dist }, { "samples", st.n } };
    if (!whyLuma.empty())
        entry["lumaScaleFallback"] = whyLuma;
    if (!whyDelta.empty())
        entry["scaleFallback"] = whyDelta;
    return entry;
}

/**
 * 滞后差值图这一族（每区域三张：p99 量程、p50 量程、三联）。返回清单 JSON 的 `lagDiff` 段——
 * **没出图也返回**一段写明为什么没出（`drawn = false` + `whyNot`），而不是缺字段：读清单的人要能
 * 区分「这台仪器没这个图」与「这次没跑到」。
 */
json buildLagDiff(const MotionCropSpec& spec, const std::vector<DrawTarget>& targets)
{
    json out = json { { "drawn", false },
        { "whyNot", "没拿到与账本同序的线性 luma（`--labels` 那条腿本来就有，null 只在别的调用面"
                    "出现）" } };
    if (spec.linear == nullptr || spec.linear->size() != spec.ledger.size())
        return out;
    const auto [inSlot, outSlot] = farthestRoundTripPair(spec.ledger);
    if (inSlot < 0)
        fail("阶梯里没有「两条腿都出现过」的档位（只跑了进场？）⟹ 没有同位姿可对，lagdiff 无从定义");
    const MotionRow& in = ledgerRowAt(spec.ledger, inSlot);
    const MotionRow& outRow = ledgerRowAt(spec.ledger, outSlot);
    const cv::Mat& inLuma = (*spec.linear)[indexOfSlot(spec, inSlot)];
    const cv::Mat& outLuma = (*spec.linear)[indexOfSlot(spec, outSlot)];
    const cv::Mat diff = absDiffLinear(inLuma, outLuma);
    json entries = json::array();
    for (const auto& t : targets) {
        const RtgiSummary st = lagSummary(t, diff);
        entries.push_back(drawLagColored(spec, t, in, outRow, diff, st, "p99", st.p99));
        entries.push_back(drawLagColored(spec, t, in, outRow, diff, st, "p50", st.p50));
        entries.push_back(drawLagTriplet(spec, t, in, inLuma, outRow, outLuma, diff, st));
    }
    return json { { "drawn", true }, { "perRegion", 3 },
        { "pair", json { { "inSlot", inSlot }, { "outSlot", outSlot },
              { "pose_index", outRow.index }, { "inFrame", in.readbackFrame },
              { "outFrame", outRow.readbackFrame } } },
        { "basis", "两条腿都出现过的**最大**档位 = 最远的可配对位姿。阶梯 = 进场 0..hops + 出场 "
              "hops−1..0 ⟹ 峰值档只在进场出现一次、没有对家（`row16` 与 `row32` 不是同位姿：前者"
              "是档 16 的进场、后者是档 0 的出场），所以取档 "
              + std::to_string(outRow.index) + "（slot " + std::to_string(inSlot) + " 进 / slot "
              + std::to_string(outSlot) + " 出，位移同为 " + std::to_string(outRow.dist)
              + " m，位姿逐位相同 ⟹ 差里没有任何几何成分）" },
        { "sourceBins", "两行各自的 raw_rtgi_diffuse_full.bin（线性域 luma）；🔴 不用 PNG 相减" },
        { "scaleRule", "满量程 = 该区域该带 |Δ| 的 **p99**（结构档）或 **p50**（中位档）。不用 max："
              "实测最脏区域 max = 80.0 而 p99 只有 0.198 ⟹ 拿 max 当量程 = 整片看不见；也不用上一"
              "批那个跨图统一的 0.02：湿面整片削顶、安静区域整片黑，肉眼读出来是二值噪声。每档的"
              "数值**逐张写进图上的色标与本清单**（fullScaleLinear）⟹ 自适应但可追溯" },
        { "colormap", "viridis（9 锚点线性插值，本层自算；OpenCV 自带 LUT 只在 selftest 当参照物）；"
              "非有限像素 = 品红 #ff00ff（不当 0 画成黑）" },
        { "answerNote", "🔴 这一族回答「哪里变了」，**不**回答「好不好」，也不区分「滞后」与「噪声抖动」"
              "（|Δ| 同时吃两者）。分开读要靠地板：`frame<N>_motion.json` 的 floor_linear_p50"
              "（本臂自己的 `--step 1e-11` 那一跑），或给地板臂也出同样的差分图并排看" },
        { "statsNote", "mean/p50/p99/max 用 rtgiSummarize（与表同一把描述统计），在**该区域该带"
              "掩膜内**的 |Δ| 上算，线性域；samples = 有限样本数（非有限剔除并如实）" },
        { "files", entries } };
}

/**
 * 交付外观裁剪（`/shotburst` 无附件那张 = 用户真正看到的画面）。**只出静态收敛帧那一张**：
 * 阶梯里每行想要交付图就得**再多发一次** `/shotburst`，而一次 burst 会烧掉 ~10–12 帧
 * （`--crop-rows` 那批的实测：n=1 ≈ 150–190 ms），后续每一行的 `.bin` 落帧就整体后移
 * ⟹ 与已归档的基准臂不再是同一批像素。宁可少出图，不静默换口径（清单里 `whyNot` 写全）。
 */
json buildBeauty(const MotionCropSpec& spec, const std::vector<DrawTarget>& targets)
{
    if (spec.beautyPng.empty())
        return json { { "drawn", false },
            { "whyNot", "没有交付外观 PNG（臂目录下 `delivery/delivery.json` 不在）——`regions "
                        "--capture --delivery-shot <帧号>` 会采一张；动态行的交付图暂缺（多发一次 "
                        "/shotburst 会把后续行的落帧推走 ⟹ 与基准臂不可比，见本段理由）" } };
    cv::Mat img = readPngBgr(spec.beautyPng.string());
    if (img.empty())
        fail("读不到交付外观 PNG " + spec.beautyPng.string() + "（清单里记着它在，而它不在）");
    if (img.size() != spec.labels.size())
        fail("交付外观 PNG 是 " + std::to_string(img.cols) + "x" + std::to_string(img.rows)
             + "，与标签图 " + std::to_string(spec.labels.cols) + "x"
             + std::to_string(spec.labels.rows) + " 不符（窗口是从标签几何算的，对不上就不出图）");
    json entries = json::array();
    for (const auto& t : targets) {
        const std::string file = beautyCropName(spec.arm, spec.cam, t.region, bandName(t.band));
        const cv::Mat dimmed = dimOutsideMask(img(t.window), t.winMask, kCropOutsideFactor);
        if (!cv::imwrite((spec.cropDir / file).string(), upscaleNearest(dimmed)))
            fail("写交付外观裁剪图失败: " + (spec.cropDir / file).string());
        entries.push_back(json { { "file", file }, { "kind", "beauty" }, { "region", t.region },
            { "region_id", t.id }, { "band", bandName(t.band) }, { "window", windowJson(t.window) },
            { "source_frame", spec.beautyFrame } });
    }
    return json { { "drawn", true }, { "source", spec.beautyPng.string() },
        { "frame", spec.beautyFrame }, { "note", spec.beautyNote },
        { "answerNote", "这一族回答「糊不糊 / 噪不噪」（交付画面的观感）；判据仍吃 .bin，不吃这张图" },
        { "files", entries } };
}

json cropsJson(const MotionCropSpec& spec, const std::vector<MotionCropFile>& files,
    const std::vector<DrawTarget>& targets, const json& lagDiff, const json& beauty)
{
    json sel = json::array();
    for (const auto& t : targets)
        sel.push_back(json { { "region", t.region }, { "region_id", t.id },
            { "band", bandName(t.band) }, { "window", windowJson(t.window) } });
    json arr = json::array();
    for (const auto& f : files) {
        arr.push_back(json { { "file", f.file }, { "kind", "dolly" }, { "slot", f.slot },
            { "pose_index", f.poseIndex }, { "leg", f.outLeg ? "out" : "in" },
            { "dist_m", f.distM }, { "source_frame", f.sourceFrame }, { "region", f.region },
            { "region_id", f.regionId }, { "band", bandName(f.band) },
            { "window", windowJson(f.window) } });
    }
    json led = json::array();
    for (const auto& r : spec.ledger) {
        if (std::find(spec.slots.begin(), spec.slots.end(), r.slot) == spec.slots.end())
            continue;
        led.push_back(json { { "slot", r.slot }, { "pose_index", r.index },
            { "leg", r.out ? "out" : "in" }, { "dist_m", r.dist }, { "anchor_frame", r.anchor },
            { "readback_frame", r.readbackFrame }, { "dir", r.dir } });
    }
    return json { { "version", 2 }, { "kind", "regions-dolly-crops" }, { "tag", spec.tag },
        { "arm", spec.arm }, { "cam", spec.cam }, { "staticFrame", spec.staticFrame },
        { "dir", spec.cropDir.string() },
        { "rows", json { { "requested", spec.slots }, { "drawn", spec.slots } } },
        { "selection", json { { "rule", "占屏前 5 个材质类（取各类主带那一行）+ 三个指标各取最差一行"
                    "（lag p50 最大 / DCR p50 最小 / 火点 #>1 最大；全表无火点就不凑这一张）；只在"
                    "可打印行（非 below_floor）里挑；并列按行序取先 ⟹ 图名单可复现" },
              { "regions", sel } } },
        { "drawing", json {
              { "singleFrameSource",
                  "raw_rtgi_diffuse_full.png（与同一行的 .bin 同一帧）= **GI 附件的 log2 可视化**，"
                  "不是交付画面；尺度在同行目录 manifest 的 pngViz 里声明过" },
              { "beautySource", "delivery/bt_*.png = `/shotburst` 无附件那张 = 交付画面" },
              { "note", "图**只**给人眼/多模态定位用，判据一律吃 .bin。单帧图不能读绝对亮度（那是 "
                        "log2 拉伸后的量），交付外观图能读观感但不能当数值" },
              { "padPx", kCropPadPx }, { "outsideFactor", kCropOutsideFactor },
              { "scale", kCropScale },
              { "maskDrawing", "区域内原亮度、区域外压暗到 25%；**不描边界线**（描线正好盖住要看的"
                               "边界那一两像素）；色标条不被压暗（它在窗口外的拼接行里）" },
              { "sameWindow", "窗口从静态那一跑的几何算一次、全部 slot 复用 ⟹ 同区域跨臂跨行逐位同窗" } } },
        { "startRow", spec.wantStartRow ? json("drawn") : json("referenced") },
        { "startRowReference",
            spec.startRowReference.empty() ? json(nullptr) : json(spec.startRowReference) },
        { "lagDiff", lagDiff }, { "beauty", beauty }, { "files", arr },
        { "fileCount", static_cast<int64_t>(files.size()) } };
}

}  // namespace

std::vector<MotionCropFile> writeMotionCrops(const MotionCropSpec& spec)
{
    if (spec.rows.empty())
        fail("表是空的（没有行就没有可看的区域）");
    if (spec.slots.empty())
        fail("--crop-rows 给了空清单");
    const std::vector<size_t> picked = selectMotionCropRows(spec.rows);
    if (picked.empty())
        fail("全部区域行都低于占比地板 ⟹ 没有可出图的区域（这张图名单会是空的，别硬凑）");
    const std::vector<DrawTarget> targets = buildTargets(spec, picked);

    std::error_code ec;
    fs::create_directories(spec.cropDir, ec);
    if (ec)
        fail("建裁剪图目录失败: " + spec.cropDir.string() + "（" + ec.message() + "）");
    std::vector<MotionCropFile> files;
    for (const int slot : spec.slots) {
        if (slot == 0 && !spec.wantStartRow)
            continue;  // 起点档只出一份（其余臂在 startRowReference 里指过去）
        const MotionRow& row = ledgerRowAt(spec.ledger, slot);
        const cv::Mat png = readRowPng(row, spec.labels.size());
        for (const auto& t : targets) {
            MotionCropFile f;
            f.slot = slot;
            f.regionId = t.id;
            f.region = t.region;
            f.band = t.band;
            f.window = t.window;
            f.sourceFrame = row.readbackFrame;
            f.distM = row.dist;
            f.poseIndex = row.index;
            f.outLeg = row.out;
            f.file = motionCropName(
                spec.arm, spec.cam, slot, t.region, bandName(t.band), spec.motion);
            const cv::Mat dimmed = dimOutsideMask(png(t.window), t.winMask, kCropOutsideFactor);
            if (!cv::imwrite((spec.cropDir / f.file).string(), upscaleNearest(dimmed)))
                fail("写裁剪图失败: " + (spec.cropDir / f.file).string());
            files.push_back(std::move(f));
        }
    }
    const json lagDiff = buildLagDiff(spec, targets);
    const json beauty = buildBeauty(spec, targets);

    std::ofstream out(spec.listPath, std::ios::binary | std::ios::trunc);
    if (!out)
        fail("打不开裁剪图清单: " + spec.listPath.string());
    out << cropsJson(spec, files, targets, lagDiff, beauty).dump(2) << "\n";
    if (!out)
        fail("写裁剪图清单中途失败: " + spec.listPath.string());
    return files;
}

}  // namespace Knodax::imgqa
