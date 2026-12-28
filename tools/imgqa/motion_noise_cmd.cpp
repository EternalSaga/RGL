//
// motion_noise_cmd.cpp —— `imgqa motion-noise`：动态噪点指标（G-buffer 材质启发式分格 ×
// 同相位回访时域残差），起引擎头、按帧号往返推拉、绝对帧锚采集。
//
// 采集两趟（同一 profile，串行）：
//   ① 交付面：`/shotburst start_frame=anchor` 连拍 `cycles * period` 帧（camera.lua 的
//      `frame_dolly_amplitude/period` 帧驱动往返；周期 = 16 的倍数以对齐 TAA 抖动周期）。
//   ② G-buffer：同 profile 再起引擎，按 4 个相位各发一次 `/readback start_frame=...`
//      （目标帧与相位 ① 的对应帧 mod period/mod 16 相同 ⟹ 同机位、同抖动相位，掩膜逐像素对齐）。
// 逐相位同 cycle 帧取线性 luma 摆幅 max−min，按 7 材质格 × facing/grazing 汇总；可选
// `--focus-box` 额外聚合一个世界空间盒。**report-only**（只出数，无画质阈值）。
//
#include "motion_noise_metric.h"
#include "firefly_views.h"
#include "imgqa.h"
#include "imgqa_io.h"
#include "regions_instrument.h"  // readFrameManifest / FrameManifest

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr const char* kGbufAttachments[] = {"gbuffer_metalrough", "gbuffer_albedo",
    "gbuffer_emissive", "rtgi_di_out"};

std::string numText(double v, int prec = 5)
{
    if (!std::isfinite(v))
        return "n/a";
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.*f", prec, v);
    return buf;
}

json jsonNum(double v)
{
    return std::isfinite(v) ? json(v) : json(nullptr);
}

MotionNoiseFocusBox parseFocusBox(const std::string& s)
{
    MotionNoiseFocusBox box;
    if (s.empty())
        return box;
    std::array<double, 6> v{};
    std::stringstream ss(s);
    std::string tok;
    int n = 0;
    while (std::getline(ss, tok, ',')) {
        if (n >= 6)
            throw UsageError("--focus-box 要 6 个数：minx,miny,minz,maxx,maxy,maxz");
        size_t used = 0;
        v[static_cast<size_t>(n++)] = std::stod(tok, &used);
        if (used != tok.size())
            throw UsageError("--focus-box 第 " + std::to_string(n) + " 项不是数: " + tok);
    }
    if (n != 6)
        throw UsageError("--focus-box 要 6 个数：minx,miny,minz,maxx,maxy,maxz");
    box.enabled = true;
    for (int i = 0; i < 3; ++i) {
        box.mn[static_cast<size_t>(i)] = v[static_cast<size_t>(i)];
        box.mx[static_cast<size_t>(i)] = v[static_cast<size_t>(i + 3)];
    }
    return box;
}

void printStatsRow(const std::string& name, const MotionNoiseStats& s, int64_t totalValid)
{
    const double share = totalValid > 0 ? static_cast<double>(s.pixels) / totalValid : kNaN;
    std::printf("  %-16s %8lld %7s %10s %10s %10s %10s %10s %10s %10s\n", name.c_str(),
        static_cast<long long>(s.pixels), numText(share, 3).c_str(), numText(s.lumaMean).c_str(),
        numText(s.swingMean).c_str(), numText(s.swingP50).c_str(), numText(s.swingP95).c_str(),
        numText(s.swingP99).c_str(), numText(s.swingMax).c_str(), numText(s.relP95).c_str());
}

json statsJson(const MotionNoiseStats& s)
{
    return json{{"pixels", s.pixels}, {"luma_mean", jsonNum(s.lumaMean)},
        {"swing_mean", jsonNum(s.swingMean)}, {"swing_p50", jsonNum(s.swingP50)},
        {"swing_p95", jsonNum(s.swingP95)}, {"swing_p99", jsonNum(s.swingP99)},
        {"swing_max", jsonNum(s.swingMax)}, {"rel_p95", jsonNum(s.relP95)}};
}

void printReport(const MotionNoiseReport& r, const MotionNoiseFocusBox& focus,
    const std::string& configDir, double amplitude, int period, int cycles, uint32_t anchor)
{
    std::printf("\n── motion-noise｜动态噪点（G-buffer 材质启发式分格 × 同相位回访摆幅）──\n");
    std::printf("  config=%s｜往返推拉 amplitude=%.4f m period=%d 帧 cycles=%d｜anchor=%u"
                "｜相位=4（0, P/4, P/2, 3P/4）\n",
        configDir.c_str(), amplitude, period, cycles, anchor);
    std::printf("  口径：线性 luma（交付 PNG sRGB 解码 Rec.709）；swing=max−min（同相位 %d 帧）；"
                "rel=swing/max(median,1e-4)；越大越坏（report-only）\n", cycles);
    std::printf("  %-16s %8s %7s %10s %10s %10s %10s %10s %10s %10s\n", "材质格(G-buffer)", "px",
        "share", "lumaMean", "swingMean", "swingP50", "swingP95", "swingP99", "swingMax",
        "relP95");
    for (int c = 0; c < static_cast<int>(FireflyMaterialClass::Count); ++c) {
        for (int facing = 0; facing < 2; ++facing) {
            const size_t idx = static_cast<size_t>(c) * 2u + static_cast<size_t>(facing);
            const MotionNoiseStats& s = r.bins[idx];
            if (s.pixels == 0)
                continue;
            const std::string name = std::string(fireflyMaterialClassName(
                static_cast<FireflyMaterialClass>(c))) + (facing == 0 ? "/facing" : "/grazing");
            printStatsRow(name, s, r.totalValidPixels);
        }
    }
    printStatsRow("ALL", r.total, r.totalValidPixels);
    if (focus.enabled) {
        if (r.focus.pixels == 0)
            std::printf("  FOCUS（focus-box 内无有效像素；检查盒坐标）\n");
        else
            printStatsRow("FOCUS(well)", r.focus, r.totalValidPixels);
    }
}

void validateMotionNoiseOpts(double amplitude, int period, int cycles)
{
    if (!(amplitude >= 0.0))
        throw UsageError("--amplitude 必须 ≥ 0（0 = 静止对照）");
    if (period < 16 || period % 16 != 0)
        throw UsageError("--period 必须是 16 的倍数且 ≥16（对齐 TAA Halton 抖动周期）");
    if (cycles < 2 || cycles > 8)
        throw UsageError("--cycles 须在 [2,8]（同相位至少两帧才有摆幅）");
}

fs::path prepareMotionNoiseOutRoot(const std::string& buildRoot)
{
    const fs::path outRoot = fs::path(buildRoot) / "motion_noise";
    std::error_code ec;
    fs::remove_all(outRoot, ec);
    fs::create_directories(outRoot / "delivery", ec);
    if (ec)
        throw std::runtime_error("motion-noise: 建输出目录失败: " + ec.message());
    return outRoot;
}

std::vector<std::string> runDeliveryBurst(const std::string& profileDir, const fs::path& outRoot,
    int period, int cycles, uint32_t anchor)
{
    const uint32_t nFrames = static_cast<uint32_t>(period * cycles);
    std::vector<std::string> files;
    {
        Engine eng(profileDir);
        eng.advanceToFrame(anchor - kAnchorLead);
        files = eng.shotBurstAt((outRoot / "delivery").string(), nFrames, anchor, "f_", "");
        if (files.size() != nFrames)
            throw std::runtime_error("motion-noise: /shotburst 交回 "
                + std::to_string(files.size()) + " 张 != 请求 " + std::to_string(nFrames));
    }
    for (const auto& f : files)
        if (!fs::exists(f))
            throw std::runtime_error("motion-noise: burst 图不存在: " + f);
    return files;
}

uint32_t nextPhaseTarget(Engine& eng, uint32_t anchor, int phaseOff, int period, int j)
{
    uint32_t target = anchor + static_cast<uint32_t>(phaseOff)
        + static_cast<uint32_t>((j + 1) * period);
    // 前一次 /readback 写盘会继续推进引擎帧号：锚点须留在当前帧未来一个安全裕量；
    // 只按 period 的整数倍抬高 ⟹ 相位与抖动相位（period 是 16 的倍数）保持不变。
    const uint32_t margin = static_cast<uint32_t>(period * 2 + 8);
    while (target <= eng.frameCount() + margin)
        target += static_cast<uint32_t>(period);
    return target;
}

uint32_t preparePhaseReadback(Engine& eng, uint32_t anchor, int phaseOff, int period, int j)
{
    const uint32_t target = nextPhaseTarget(eng, anchor, phaseOff, period, j);
    // 先异步空转到锚点前 lead 帧再发带锚 readback：readback 的 HTTP 读超时 20s，慢配置
    // （如关闭 DI 的 30ms/帧）直接等到 528 帧会超时；advanceToFrame 逐次 GET 轮询不超。
    constexpr uint32_t kLead = 24u;
    if (eng.frameCount() + kLead < target)
        eng.advanceToFrame(target - kLead);
    return target;
}

std::vector<cv::Mat> collectPhaseLumas(const std::vector<std::string>& files, int phaseOff,
    int period, int cycles, const cv::Size& expectedSize)
{
    std::vector<cv::Mat> lumas;
    for (int cyc = 0; cyc < cycles; ++cyc) {
        const int idx = cyc * period + phaseOff;
        if (idx < 0 || static_cast<size_t>(idx) >= files.size())
            throw std::runtime_error("motion-noise: 相位帧下标越界");
        cv::Mat luma = pngLinearLuma(files[static_cast<size_t>(idx)]);
        if (luma.size() != expectedSize)
            throw std::runtime_error("motion-noise: 交付帧尺寸 "
                + std::to_string(luma.cols) + "x" + std::to_string(luma.rows)
                + " 与 G-buffer 不一致");
        lumas.push_back(std::move(luma));
    }
    return lumas;
}

MotionNoisePhase readNoisePhase(Engine& eng, const fs::path& gdir,
    const std::vector<std::string>& files, int phaseOff, int period, int cycles,
    uint32_t anchor, int j, std::array<double, 3>& camOut)
{
    const uint32_t target = preparePhaseReadback(eng, anchor, phaseOff, period, j);
    const std::vector<std::string> attachments(kGbufAttachments,
        kGbufAttachments + sizeof(kGbufAttachments) / sizeof(kGbufAttachments[0]));
    const ReadbackBundle b = eng.readback(gdir.string(), "raw_", attachments, target);
    if (b.frame != target)
        throw std::runtime_error("motion-noise: /readback 落帧 " + std::to_string(b.frame)
            + " != 锚点 " + std::to_string(target));
    const FrameManifest man = readFrameManifest(gdir.string());
    if (man.frame != static_cast<int64_t>(target))
        throw std::runtime_error("motion-noise: manifest.frame 与回包不一致: " + gdir.string());
    MotionNoisePhase ph;
    ph.views = loadSurfaceViews(gdir.string(), man);
    camOut = man.cameraPosition;
    ph.lumas = collectPhaseLumas(files, phaseOff, period, cycles, ph.views.albedoRgb.size());
    return ph;
}

void collectNoisePhases(const std::string& profileDir, const fs::path& outRoot,
    const std::array<int, 4>& phaseOff, int period, int cycles, uint32_t anchor,
    const std::vector<std::string>& files, std::vector<MotionNoisePhase>& phases,
    std::array<std::array<double, 3>, 4>& phaseCam)
{
    Engine eng(profileDir);
    for (int j = 0; j < 4; ++j) {
        const fs::path gdir = outRoot / "gbuf"
            / ("phase" + std::to_string(phaseOff[static_cast<size_t>(j)]));
        phases.push_back(readNoisePhase(eng, gdir, files, phaseOff[static_cast<size_t>(j)],
            period, cycles, anchor, j, phaseCam[static_cast<size_t>(j)]));
    }
}

void verifyPhaseCameraMoved(double amplitude,
    const std::array<std::array<double, 3>, 4>& phaseCam)
{
    if (!(amplitude > 0.0))
        return;
    double maxMove = 0.0;
    for (size_t j = 1; j < phaseCam.size(); ++j)
        for (size_t i = 0; i < 3; ++i)
            maxMove = std::max(maxMove,
                std::fabs(phaseCam[j][i] - phaseCam[0][i]));
    if (maxMove < 1e-5)
        throw std::runtime_error("motion-noise: amplitude>0 但四个相位机位相同（相机往返注入没生效）");
}

json buildBinsJson(const MotionNoiseReport& report)
{
    json bins = json::array();
    for (int c = 0; c < static_cast<int>(FireflyMaterialClass::Count); ++c) {
        for (int facing = 0; facing < 2; ++facing) {
            const size_t idx = static_cast<size_t>(c) * 2u + static_cast<size_t>(facing);
            bins.push_back({{"class", fireflyMaterialClassName(
                                 static_cast<FireflyMaterialClass>(c))},
                {"normal", facing == 0 ? "facing" : "grazing"},
                {"stats", statsJson(report.bins[idx])}});
        }
    }
    return bins;
}

void writeMotionNoiseJson(const std::string& jsonPath, const MotionNoiseReport& report,
    const MotionNoiseFocusBox& focus, const std::string& configDirArg, double amplitude,
    int period, int cycles, uint32_t anchor)
{
    if (jsonPath.empty())
        return;
    const json doc{{"version", 1}, {"kind", "motion-noise"}, {"config", configDirArg},
        {"amplitude", amplitude}, {"period", period}, {"cycles", cycles},
        {"anchor_frame", anchor}, {"total_valid_pixels", report.totalValidPixels},
        {"bins", buildBinsJson(report)}, {"total", statsJson(report.total)},
        {"focus", {{"enabled", focus.enabled},
            {"min", {focus.mn[0], focus.mn[1], focus.mn[2]}},
            {"max", {focus.mx[0], focus.mx[1], focus.mx[2]}},
            {"stats", statsJson(report.focus)}}}};
    writeTextFile(jsonPath, doc.dump(2) + "\n", "motion-noise: 写 JSON 失败: ");
    std::printf("  JSON: %s\n", jsonPath.c_str());
}

int runMotionNoise(const std::string& configDirArg, double amplitude, int period, int cycles,
    const std::string& focusBoxText, const std::string& jsonPath)
{
    validateMotionNoiseOpts(amplitude, period, cycles);
    const std::string configDir = pathUnderProjectRoot(configDirArg);
    const MotionNoiseFocusBox focus = parseFocusBox(focusBoxText);
    const fs::path outRoot = prepareMotionNoiseOutRoot(buildKdxDir());

    const std::string profileDir = projectRoot() + "/build/imgqa_motion_noise";
    std::error_code ec;
    fs::remove_all(profileDir, ec);
    ProfileOpts o;
    o.deliveryConfigDir = configDir;
    o.preserveSceneTaa = true;
    o.cameraFrameDollyAmplitude = amplitude;
    o.cameraFrameDollyPeriod = static_cast<double>(period);
    makeProfile(profileDir, o);

    const uint32_t anchor = kBurstAnchorBase;
    const std::array<int, 4> phaseOff{ 0, period / 4, period / 2, (3 * period) / 4 };
    const std::vector<std::string> files
        = runDeliveryBurst(profileDir, outRoot, period, cycles, anchor);
    std::vector<MotionNoisePhase> phases;
    std::array<std::array<double, 3>, 4> phaseCam{};
    collectNoisePhases(profileDir, outRoot, phaseOff, period, cycles, anchor, files, phases,
        phaseCam);
    verifyPhaseCameraMoved(amplitude, phaseCam);

    const MotionNoiseReport report = computeMotionNoise(phases, focus);
    if (report.totalValidPixels == 0)
        throw std::runtime_error("motion-noise: 有效 G-buffer 像素为 0（帧/配置不对）");
    printReport(report, focus, configDirArg, amplitude, period, cycles, anchor);
    writeMotionNoiseJson(jsonPath, report, focus, configDirArg, amplitude, period, cycles, anchor);
    return 0;
}

}  // namespace

int cmdMotionNoise(const std::string& configDir, double amplitude, int period, int cycles,
    const std::string& focusBox, const std::string& jsonPath)
{
    try {
        return runMotionNoise(configDir, amplitude, period, cycles, focusBox, jsonPath);
    } catch (const UsageError&) {
        throw;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "motion-noise: %s\n", e.what());
        return 3;
    }
}

}  // namespace Knodax::imgqa
