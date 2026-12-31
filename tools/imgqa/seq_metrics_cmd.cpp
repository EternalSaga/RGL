// seq_metrics_cmd.cpp —— `imgqa seq-metrics` 仪器层：读序列、逐帧算读数、聚合、出表 + JSON。
//
// ## 命令形状（唯一口径 = cli_table_seq.cpp + 本头注 + seq_metrics.h）
//   imgqa seq-metrics --seq DIR [--pred DIR] [--mask DIR] [--json PATH] [--per-frame]
//                      [--sky-threshold 0.9999] [--max-sky-fraction 1.0]
//
// dev-only **report-only**：只出读数、不判交付画质（PSNR/SSIM 不作判据，反模式见 judge.cpp）。
// 退出码 0 = 算完；缺帧/错尺寸/非有限/坏容器/坏 manifest 一律抛 → 3。`--max-sky-fraction`
// 只是把 `skyFraction >= 阈值` 的帧点名进 JSON `flaggedFrames` 与 stdout，不改退出码——
// 覆盖率筛选的「剔帧/剔序列」交给调用方（`tools/gt_dynamic_seq.py validate` 可显式接）。
#include "seq_metrics.h"
#include "seq_metrics_io.h"

#include "cli.h"
#include "fmt.h"
#include "imgqa.h"
#include "imgqa_io.h"  // writeTextFile（JSON 落盘唯一出口）

#include <cmath>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Knodax::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

struct Aggregate {
    int64_t frames = 0;
    int64_t pixels = 0;
    double sumAbs = 0.0;
    double sumSq = 0.0;
    double maxAbs = 0.0;
    bool ulpDefinable = true;
    uint64_t ulpMax = 0;
    int64_t ulpSignMismatch = 0;
    int64_t pairs = 0;
    int64_t tPixels = 0;
    double gtSum = 0.0;
    double predSum = 0.0;
    double warpSum = 0.0;
    double flickerSum = 0.0;
    double frozenEnergy = 0.0;
    int64_t disoccPixels = 0;
    int64_t curMaskPixels = 0;
    double disoccAbs = 0.0;
    int64_t covFrames = 0;
    int64_t covPixels = 0;
    int64_t skyPixels = 0;
    double maxSkyFraction = 0.0;
    double minGeometryFraction = 1.0;
    std::vector<int> flagged;
};

void addSpatial(Aggregate& a, const SeqSpatialMetrics& m)
{
    ++a.frames;
    a.pixels += m.pixels;
    const double channels = static_cast<double>(m.pixels) * 3.0;
    a.sumAbs += m.mae * channels;
    a.sumSq += m.l2 * m.l2 * channels;
    a.maxAbs = std::max(a.maxAbs, m.maxAbs);
    if (!m.ulpDefinable) {
        a.ulpDefinable = false;
    } else {
        a.ulpMax = std::max(a.ulpMax, m.ulpMax);
        a.ulpSignMismatch += m.ulpSignMismatch;
    }
}

void addTemporal(Aggregate& a, const SeqTemporalMetrics& m)
{
    ++a.pairs;
    a.tPixels += m.pixels;
    if (m.pixels > 0) {
        const double channels = static_cast<double>(m.pixels) * 3.0;
        a.gtSum += m.gtChangeL1 * channels;
        a.predSum += m.predChangeL1 * channels;
        a.warpSum += m.warpL1 * channels;
        a.flickerSum += m.flickerExcessL1 * channels;
        a.frozenEnergy += m.frozenGhostShare * m.gtChangeL1 * channels;
    }
    a.disoccPixels += m.disoccPixels;
    a.curMaskPixels += m.curMaskPixels;
    if (m.disoccMae && m.disoccPixels > 0)
        a.disoccAbs += *m.disoccMae * static_cast<double>(m.disoccPixels) * 3.0;
}

void addCoverage(Aggregate& a, const SeqCoverage& c, int idx, bool flagged)
{
    ++a.covFrames;
    a.covPixels += c.pixels;
    a.skyPixels += c.skyPixels;
    a.maxSkyFraction = std::max(a.maxSkyFraction, c.skyFraction);
    a.minGeometryFraction = std::min(a.minGeometryFraction, c.geometryFraction);
    if (flagged)
        a.flagged.push_back(idx);
}

SeqSpatialMetrics finalizeSpatialAgg(const Aggregate& a)
{
    SeqSpatialMetrics m;
    m.pixels = a.pixels;
    m.maxAbs = a.maxAbs;
    m.ulpMax = a.ulpMax;
    m.ulpSignMismatch = a.ulpSignMismatch;
    if (a.pixels > 0) {
        const double channels = static_cast<double>(a.pixels) * 3.0;
        m.mae = a.sumAbs / channels;
        m.l1PerPixel = a.sumAbs / static_cast<double>(a.pixels);
        m.l2 = std::sqrt(a.sumSq / channels);
        m.ulpDefinable = a.ulpDefinable;
    }
    return m;
}

SeqTemporalMetrics finalizeTemporalAgg(const Aggregate& a)
{
    SeqTemporalMetrics m;
    m.pixels = a.tPixels;
    m.curMaskPixels = a.curMaskPixels;
    m.disoccPixels = a.disoccPixels;
    m.disoccShare = a.curMaskPixels > 0
        ? static_cast<double>(a.disoccPixels) / static_cast<double>(a.curMaskPixels)
        : 0.0;
    if (a.tPixels > 0) {
        const double channels = static_cast<double>(a.tPixels) * 3.0;
        m.gtChangeL1 = a.gtSum / channels;
        m.predChangeL1 = a.predSum / channels;
        m.warpL1 = a.warpSum / channels;
        m.flickerExcessL1 = a.flickerSum / channels;
        m.frozenGhostShare = a.gtSum > 0.0 ? a.frozenEnergy / a.gtSum : 0.0;
        if (a.gtSum > 0.0)
            m.updateRatio = a.predSum / a.gtSum;
    }
    if (a.disoccPixels > 0)
        m.disoccMae = a.disoccAbs / (static_cast<double>(a.disoccPixels) * 3.0);
    return m;
}

json spatialJson(const SeqSpatialMetrics& m)
{
    json j;
    j["pixels"] = m.pixels;
    j["channels"] = m.pixels * 3;
    j["mae"] = m.mae;
    j["l1PerPixel"] = m.l1PerPixel;
    j["l2"] = m.l2;
    j["maxAbs"] = m.maxAbs;
    j["ulpDefinable"] = m.ulpDefinable;
    if (m.ulpDefinable) {
        j["ulpMax"] = m.ulpMax;
        j["ulpSignMismatch"] = m.ulpSignMismatch;
    } else {
        j["ulpMax"] = nullptr;
        j["ulpSignMismatch"] = nullptr;
    }
    return j;
}

json temporalJson(const SeqTemporalMetrics& m)
{
    json j;
    j["pixels"] = m.pixels;
    j["curMaskPixels"] = m.curMaskPixels;
    j["disoccPixels"] = m.disoccPixels;
    j["disoccShare"] = m.disoccShare;
    j["gtChangeL1"] = m.gtChangeL1;
    j["predChangeL1"] = m.predChangeL1;
    j["warpL1"] = m.warpL1;
    j["updateRatio"] = m.updateRatio ? json(*m.updateRatio) : json(nullptr);
    j["frozenGhostShare"] = m.frozenGhostShare;
    j["flickerExcessL1"] = m.flickerExcessL1;
    j["disoccMae"] = m.disoccMae ? json(*m.disoccMae) : json(nullptr);
    return j;
}

json coverageJson(const SeqCoverage& c, uint32_t w, uint32_t h, bool flagged)
{
    json j;
    j["width"] = w;
    j["height"] = h;
    j["pixels"] = c.pixels;
    j["skyPixels"] = c.skyPixels;
    j["geometryPixels"] = c.geometryPixels;
    j["skyFraction"] = c.skyFraction;
    j["geometryFraction"] = c.geometryFraction;
    j["skyFlagged"] = flagged;
    return j;
}

json coverageSummaryJson(const Aggregate& a)
{
    json j;
    j["frames"] = a.covFrames;
    j["pixels"] = a.covPixels;
    j["skyPixels"] = a.skyPixels;
    j["meanSkyFraction"] = a.covPixels > 0
        ? static_cast<double>(a.skyPixels) / static_cast<double>(a.covPixels)
        : 0.0;
    j["maxSkyFraction"] = a.maxSkyFraction;
    j["minGeometryFraction"] = a.covFrames > 0 ? a.minGeometryFraction : 0.0;
    j["flaggedFrames"] = a.flagged;
    return j;
}

json summaryJson(const Aggregate& a)
{
    json j;
    j["frames"] = a.frames;
    j["pairs"] = a.pairs;
    j["spatial"] = spatialJson(finalizeSpatialAgg(a));
    j["temporal"] = temporalJson(finalizeTemporalAgg(a));
    j["coverage"] = coverageSummaryJson(a);
    return j;
}

json frameJson(const SeqFrameRef& ref, const SeqSpatialMetrics& sp,
    const std::optional<SeqTemporalMetrics>& tm, const SeqCoverage& cov, uint32_t renderW,
    uint32_t renderH, bool flagged)
{
    json j;
    j["idx"] = ref.idx;
    j["phase"] = ref.phase;
    j["stepIndex"] = ref.stepIndex;
    j["spatial"] = spatialJson(sp);
    j["temporal"] = tm ? temporalJson(*tm) : json(nullptr);
    j["coverage"] = coverageJson(cov, renderW, renderH, flagged);
    return j;
}

std::string optStr(const std::optional<double>& v)
{
    return v ? fx6(*v) : std::string("n/a");
}

void printSpatial(const SeqSpatialMetrics& m)
{
    std::printf("spatial mae=%s l1=%s l2=%s max=%s ulp=%s", fx6(m.mae).c_str(),
        fx6(m.l1PerPixel).c_str(), fx6(m.l2).c_str(), fx6(m.maxAbs).c_str(),
        m.ulpDefinable ? std::to_string(m.ulpMax).c_str() : "n/a");
}

void printTemporal(const SeqTemporalMetrics& m)
{
    std::printf("temporal warpL1=%s gtChange=%s predChange=%s updateRatio=%s "
                "frozenGhostShare=%s flickerExcess=%s disoccShare=%s disoccMae=%s",
        fx6(m.warpL1).c_str(), fx6(m.gtChangeL1).c_str(), fx6(m.predChangeL1).c_str(),
        optStr(m.updateRatio).c_str(), fx6(m.frozenGhostShare).c_str(),
        fx6(m.flickerExcessL1).c_str(), fx6(m.disoccShare).c_str(), optStr(m.disoccMae).c_str());
}

void printSummary(const char* label, const Aggregate& a)
{
    const SeqSpatialMetrics sp = finalizeSpatialAgg(a);
    const SeqTemporalMetrics tm = finalizeTemporalAgg(a);
    std::printf("  [%s] frames=%lld pairs=%lld | ", label, static_cast<long long>(a.frames),
        static_cast<long long>(a.pairs));
    printSpatial(sp);
    std::printf("\n        ");
    printTemporal(tm);
    std::printf("\n        coverage meanSky=%s maxSky=%s minGeometry=%s flagged=[",
        fx6(a.covFrames > 0 ? static_cast<double>(a.skyPixels) / a.covPixels : 0.0).c_str(),
        fx6(a.maxSkyFraction).c_str(),
        fx6(a.covFrames > 0 ? a.minGeometryFraction : 0.0).c_str());
    for (size_t i = 0; i < a.flagged.size(); ++i)
        std::printf("%s%d", i ? "," : "", a.flagged[i]);
    std::printf("]\n");
}

void printFrame(const SeqFrameRef& ref, const SeqSpatialMetrics& sp,
    const std::optional<SeqTemporalMetrics>& tm, const SeqCoverage& cov, bool flagged)
{
    std::printf("  f[%02d] %-6s step=%d sky=%s geom=%s%s", ref.idx, ref.phase.c_str(),
        ref.stepIndex, fx6(cov.skyFraction).c_str(), fx6(cov.geometryFraction).c_str(),
        flagged ? " [SKY-FLAGGED]" : "");
    std::printf("\n        ");
    printSpatial(sp);
    if (tm) {
        std::printf("\n        ");
        printTemporal(*tm);
    }
    std::printf("\n");
}

}  // namespace

struct Options {
    std::string seq;
    std::string predArg;
    std::string maskArg;
    std::string jsonPath;
    fs::path seqDir;
    fs::path predDir;
    fs::path maskDir;
    bool perFrame = false;
    double skyThreshold = 0.9999;
    double maxSky = 1.0;
};

Options parseOptions(const Args& P)
{
    Options o;
    o.seq = P.get("--seq");
    if (o.seq.empty())
        throw std::runtime_error("seq-metrics: --seq 必须给 gt-dynamic-seq-v1 数据集目录");
    o.seqDir = fs::path(o.seq);
    o.predArg = P.get("--pred");
    o.maskArg = P.get("--mask");
    o.predDir = fs::path(o.predArg);
    o.maskDir = fs::path(o.maskArg);
    o.perFrame = P.has("--per-frame");
    o.skyThreshold = P.number("--sky-threshold");
    o.maxSky = P.number("--max-sky-fraction");
    if (!std::isfinite(o.skyThreshold))
        throw std::runtime_error("seq-metrics: --sky-threshold 必须有限");
    if (!std::isfinite(o.maxSky))
        throw std::runtime_error("seq-metrics: --max-sky-fraction 必须有限");
    o.jsonPath = P.get("--json");
    return o;
}

void printHeader(const Options& o, const SeqManifest& man)
{
    std::printf("seq-metrics: seq=%s pred=%s mode=%s frames=%zu (warmup=%d window=%d) "
                "output=%ux%u render=%ux%u\n",
        o.seq.c_str(), o.predArg.empty() ? "(identity=GT)" : o.predArg.c_str(),
        o.predArg.empty() ? "identity_self" : "pred", man.frames.size(), man.warmup, man.window,
        man.outW, man.outH, man.renderW, man.renderH);
    std::printf("  domain=linear HDR pre-tonemap RGB (alpha excluded); sky = depth >= %s; "
                "maxSkyFraction=%s (report-only, rc unaffected)\n",
        fx6(o.skyThreshold).c_str(), fx6(o.maxSky).c_str());
}

json rootTemplate(const Options& o, const SeqManifest& man)
{
    json root;
    root["schema"] = "imgqa-seq-metrics-v1";
    root["report_only"] = true;
    root["domain"] = "linear_hdr_pre_tonemap_rgb";
    root["units"] = "scene_hdr linear radiance (per-channel mean abs; RGB average)";
    root["seq"] = o.seq;
    root["pred"] = o.predArg;
    root["mask"] = o.maskArg;
    root["mode"] = o.predArg.empty() ? "identity_self" : "pred";
    root["skyThreshold"] = o.skyThreshold;
    root["maxSkyFraction"] = o.maxSky;
    root["resolution"]
        = {{"output", {man.outW, man.outH}}, {"render", {man.renderW, man.renderH}}};
    root["frames"] = json::array();
    return root;
}

void addToAggregates(const SeqFrameRef& ref, const SeqSpatialMetrics& sp,
    const std::optional<SeqTemporalMetrics>& tm, const SeqCoverage& cov, bool flagged,
    Aggregate& all, Aggregate& window)
{
    addSpatial(all, sp);
    addCoverage(all, cov, ref.idx, flagged);
    if (ref.phase == "window") {
        addSpatial(window, sp);
        addCoverage(window, cov, ref.idx, flagged);
    }
    if (tm) {
        addTemporal(all, *tm);
        if (ref.phase == "window")
            addTemporal(window, *tm);
    }
}

void processFrame(const Options& o, const SeqManifest& man, const SeqFrameRef& ref, size_t i,
    SeqImage& prevPred, SeqImage& prevGt, cv::Mat& prevMask, Aggregate& all, Aggregate& window,
    json& root)
{
    SeqImage gt = seqLoadGt(o.seqDir, ref, man);
    SeqImage pred = o.predArg.empty() ? gt : seqLoadPred(o.predDir, ref.idx, man.outW, man.outH);
    cv::Mat maskCur = o.maskArg.empty() ? cv::Mat()
                                        : seqLoadMask(o.maskDir, ref.idx, man.outW, man.outH);
    const std::vector<float> depth = seqLoadDepth(o.seqDir, ref, man);
    const SeqCoverage cov = seqSkyCoverage(depth, o.skyThreshold);
    const SeqSpatialMetrics sp = seqSpatialMetrics(pred, gt, maskCur);
    std::optional<SeqTemporalMetrics> tm;
    if (i > 0) {
        const SeqImage vel = seqLoadVelocity(o.seqDir, ref, man);
        tm = seqTemporalMetrics(pred, gt, prevPred, prevGt, vel, maskCur, prevMask);
    }
    const bool flagged = seqSkyFlagged(cov.skyFraction, o.maxSky);
    addToAggregates(ref, sp, tm, cov, flagged, all, window);
    root["frames"].push_back(
        frameJson(ref, sp, tm, cov, man.renderW, man.renderH, flagged));
    if (o.perFrame)
        printFrame(ref, sp, tm, cov, flagged);
    prevPred = std::move(pred);
    prevGt = std::move(gt);
    prevMask = std::move(maskCur);
}

int cmdSeqMetrics(const Args& P)
{
    const Options o = parseOptions(P);
    const SeqManifest man = seqLoadManifest(o.seqDir);
    printHeader(o, man);
    Aggregate all;
    Aggregate window;
    json root = rootTemplate(o, man);
    SeqImage prevPred;
    SeqImage prevGt;
    cv::Mat prevMask;
    for (size_t i = 0; i < man.frames.size(); ++i)
        processFrame(o, man, man.frames[i], i, prevPred, prevGt, prevMask, all, window, root);
    root["summary"] = {{"all", summaryJson(all)}, {"window", summaryJson(window)}};
    printSummary("all", all);
    printSummary("window", window);
    if (!o.jsonPath.empty()) {
        writeTextFile(o.jsonPath, root.dump(2) + "\n", "seq-metrics: JSON 写不出去: ");
        std::printf("  JSON: %s\n", o.jsonPath.c_str());
    }
    return 0;
}

}  // namespace Knodax::imgqa
