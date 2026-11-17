//
// regions_motion_crops.cpp —— `writeMotionCrops` 的实现（读每一行的交付可视化 PNG → 固定窗口 +
// 掩膜压暗 + 2× 最近邻 → 落盘 → 出清单 JSON）。画法本体全在 `region_crops.cpp`，本文件只有 IO
// 与「哪一行 / 哪张图 / 落到哪」这三件事。
//
// 🔴 清单里每行都带 `window`（原图坐标）与两个落帧：读图的人要跨臂/跨行比两张图，先要对窗；
// 而窗口只从**静态那一跑**的几何算一次（`cropWindowFor` 每区域调一次，全部 slot 复用同一矩形），
// 所以「同区域跨臂跨行同窗」是**结构上**成立的，不是靠约定。
//
#include "regions_motion_crops.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>

#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>

#include "imgqa.h"  // readPngBgr（PNG 的唯一读法，不自己 imdecode）
#include "rtgi_dolly_metric.h"  // rtgiSummarize（清单里的 mean/p50/p99/max 用它，不另写描述统计）

namespace fs = std::filesystem;
namespace RGL::imgqa {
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

/// 某一行的可视化 PNG（与它自己的 `.bin` 同一帧）+ 尺寸对账。缺文件 = 抛并点名行号：静默少出
/// 一张图，而清单里那条还在，读图的人会以为「这块区域没画出来是因为指标没意见」。
cv::Mat readRowPng(const MotionRow& row, const cv::Size& expected)
{
    const fs::path png = fs::path(row.dir) / "raw_rtgi_diffuse_full.png";
    cv::Mat img = readPngBgr(png.string());
    if (img.empty())
        fail("行 " + std::to_string(row.slot) + " 读不到交付可视化 PNG " + png.string()
             + "（裁剪图的唯一来源；`/readback` 会连同 .bin 一起写它）");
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

/// 一张滞后差值图（原尺度或 ×10）。
json drawLagDiff(const MotionCropSpec& spec, const DrawTarget& t, const MotionRow& in,
    const MotionRow& out, const cv::Mat& diff, double fullScale, bool amplified)
{
    MotionCropFile f;  // 复用同一个「图的事实」类型：清单里两类图逐条同构
    f.slot = out.slot;
    f.regionId = t.id;
    f.region = t.region;
    f.band = t.band;
    f.window = t.window;
    f.sourceFrame = out.readbackFrame;
    f.distM = out.dist;
    f.poseIndex = out.index;
    f.outLeg = true;
    f.file = motionLagDiffName(spec.arm, spec.cam, t.region, bandName(t.band), amplified);
    const cv::Mat gray = grayFromLinear(diff, fullScale);
    const cv::Mat dimmed = dimOutsideMask(gray(t.window), t.winMask, kCropOutsideFactor);
    if (!cv::imwrite((spec.cropDir / f.file).string(), upscaleNearest(dimmed)))
        fail("写滞后差值图失败: " + (spec.cropDir / f.file).string());
    // 统计在**同一块窗口**上取（`t.winMask` 已经是窗口尺寸的），与图上看得到的像素逐字同一批；
    // 传全幅 diff 会让 `maskedFiniteValues` 的尺寸守卫直接抛（实跑撞到过一次）。
    const RtgiSummary st = rtgiSummarize(maskedFiniteValues(diff(t.window), t.winMask));
    const auto num = [](double v) { return std::isfinite(v) ? json(v) : json(nullptr); };
    return json { { "file", f.file }, { "region", t.region }, { "region_id", t.id },
        { "band", bandName(t.band) }, { "amplified", amplified },
        { "fullScaleLinear", fullScale }, { "window", windowJson(t.window) },
        { "inSlot", in.slot }, { "outSlot", out.slot }, { "inFrame", in.readbackFrame },
        { "outFrame", out.readbackFrame }, { "pose_index", out.index }, { "dist_m", out.dist },
        { "mean_abs_diff", num(st.mean) }, { "p50", num(st.p50) }, { "p99", num(st.p99) },
        { "max", num(st.max) }, { "samples", st.n } };
}

/**
 * 滞后差值图这一族（每区域两张：原尺度 + ×10）。返回清单 JSON 的 `lagDiff` 段——**没出图也返回**
 * 一段写明为什么没出（`drawn = false` + `whyNot`），而不是缺字段：读清单的人要能区分
 * 「这台仪器没这个图」与「这次没跑到」。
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
    const cv::Mat diff = absDiffLinear((*spec.linear)[indexOfSlot(spec, inSlot)],
        (*spec.linear)[indexOfSlot(spec, outSlot)]);
    json entries = json::array();
    for (const auto& t : targets) {
        entries.push_back(drawLagDiff(
            spec, t, in, outRow, diff, kLagDiffFullScaleLinear, /*amplified = */ false));
        entries.push_back(drawLagDiff(
            spec, t, in, outRow, diff, kLagDiffFullScaleLinear / kLagDiffAmplify, /*amplified = */ true));
    }
    return json { { "drawn", true },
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
        { "fullScaleLinear", kLagDiffFullScaleLinear }, { "amplify", kLagDiffAmplify },
        { "scaleNote", "byte = round(255·clamp(|Δ|/fullScale,0,1))，两张图各写明自己的 fullScale"
              "（×10 那张 = 满量程 ÷10）。**固定量程、不逐图自适应**：自适应 = 每张图一把尺子，"
              "跨图比亮暗就没意义" },
        { "statsNote", "mean/p50/p99/max 用 rtgiSummarize（与表同一把描述统计），在**该区域该带"
              "掩膜内**的 |Δ| 上算，线性域；samples = 有限样本数（非有限剔除并如实）" },
        { "files", entries } };
}

json cropsJson(const MotionCropSpec& spec, const std::vector<MotionCropFile>& files,
    const std::vector<DrawTarget>& targets, const json& lagDiff)
{
    json sel = json::array();
    for (const auto& t : targets)
        sel.push_back(json { { "region", t.region }, { "region_id", t.id },
            { "band", bandName(t.band) }, { "window", windowJson(t.window) } });
    json arr = json::array();
    for (const auto& f : files) {
        arr.push_back(json { { "file", f.file }, { "slot", f.slot },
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
            { "leg", r.out ? "out" : "in" },
            { "dist_m", r.dist }, { "anchor_frame", r.anchor },
            { "readback_frame", r.readbackFrame }, { "dir", r.dir } });
    }
    return json { { "version", 1 }, { "kind", "regions-dolly-crops" }, { "tag", spec.tag },
        { "arm", spec.arm }, { "cam", spec.cam }, { "staticFrame", spec.staticFrame },
        { "dir", spec.cropDir.string() },
        { "rows", json { { "requested", spec.slots }, { "drawn", spec.slots } } },
        { "selection", json { { "rule", "占屏前 5 个材质类（取各类主带那一行）+ 三个指标各取最差一行"
                    "（lag p50 最大 / DCR p50 最小 / 火点 #>1 最大；全表无火点就不凑这一张）；只在"
                    "可打印行（非 below_floor）里挑；并列按行序取先 ⟹ 图名单可复现" },
              { "regions", sel } } },
        { "drawing", json { { "sourcePng", "raw_rtgi_diffuse_full.png（与同一行的 .bin 同一帧）" },
              { "note", "图**只**给人眼/多模态定位用：亮度来自引擎声明过尺度的 log2 拉伸（参数在同"
                        "目录 manifest 的 pngViz 里），不能拿来读绝对亮度。判据一律吃 .bin" },
              { "padPx", kCropPadPx }, { "outsideFactor", kCropOutsideFactor },
              { "scale", kCropScale },
              { "maskDrawing", "区域内原亮度、区域外压暗到 25%；**不描边界线**（描线正好盖住要看的"
                               "边界那一两像素）" },
              { "sameWindow", "窗口从静态那一跑的几何算一次、全部 slot 复用 ⟹ 同区域跨臂跨行逐位同窗" } } },
        { "startRow", spec.wantStartRow ? json("drawn") : json("referenced") },
        { "startRowReference",
            spec.startRowReference.empty() ? json(nullptr) : json(spec.startRowReference) },
        { "lagDiff", lagDiff }, { "files", arr },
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
            f.file = motionCropName(spec.arm, spec.cam, slot, t.region, bandName(t.band));
            const cv::Mat dimmed = dimOutsideMask(png(t.window), t.winMask, kCropOutsideFactor);
            if (!cv::imwrite((spec.cropDir / f.file).string(), upscaleNearest(dimmed)))
                fail("写裁剪图失败: " + (spec.cropDir / f.file).string());
            files.push_back(std::move(f));
        }
    }
    const json lagDiff = buildLagDiff(spec, targets);

    std::ofstream out(spec.listPath, std::ios::binary | std::ios::trunc);
    if (!out)
        fail("打不开裁剪图清单: " + spec.listPath.string());
    out << cropsJson(spec, files, targets, lagDiff).dump(2) << "\n";
    if (!out)
        fail("写裁剪图清单中途失败: " + spec.listPath.string());
    return files;
}

}  // namespace RGL::imgqa
