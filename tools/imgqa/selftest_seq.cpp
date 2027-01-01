// selftest_seq.cpp —— `seq-metrics`（阶段 1C）的自检段：正反锚 + fail-fast。
//
// 缝 = 被测层（同 `selftest_rawdiff.cpp` 的拆法）：本 TU 先喂合成 `SeqImage`/depth 向量直打
// `seq_metrics.cpp` 的纯算子（不读盘、不启引擎），再用临时小样例端到端打 `seq_metrics_io` +
// `seq_metrics_cmd`（缺帧/错尺寸/非有限/预测缺帧必须抛；全天空帧必被点名、正常帧不误伤）。
//
// 正锚：identity 空间误差恰 0（含 ULP=0）；正确更新时域 warpL1 恰 0 / updateRatio 恰 1；
// 速度 warp 方向（prev−cur）正确时运动条带被对齐。反锚：模糊/位移/亮度偏移必检出并单调；
// 冻结历史（updateRatio≈0、frozenGhostShare→1、warpL1=GT 变化量）；错帧/ghosting（warpL1
// 大而 frozenGhostShare=0，与冻结历史可区分）；全天空/高天空帧被 `seqSkyFlagged` 点名，
// 65% 天空背景不被默认阈值误伤。
#include "selftest.h"

#include "cli.h"
#include "imgqa.h"
#include "imgqa_io.h"
#include "seq_metrics.h"
#include "seq_metrics_io.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

import raw_image;  // encodeRawImage（合成容器；与 parseRawImageHeader 同一份契约）

namespace Knodax::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr uint32_t kSeqW = 8;
constexpr uint32_t kSeqH = 6;
constexpr int kSeqFrames = 3;  // warmup=1 + window=2

SeqImage makeImage(uint32_t w, uint32_t h, float r, float g, float b)
{
    SeqImage img;
    img.width = w;
    img.height = h;
    img.formatTag = "rgba32_sfloat";
    img.rgba.assign(static_cast<size_t>(w) * h * 4u, 0.0f);
    for (size_t p = 0; p < static_cast<size_t>(w) * h; ++p) {
        img.rgba[p * 4u + 0u] = r;
        img.rgba[p * 4u + 1u] = g;
        img.rgba[p * 4u + 2u] = b;
        img.rgba[p * 4u + 3u] = 1.0f;
    }
    return img;
}

SeqImage makeGray(uint32_t w, uint32_t h, float v)
{
    return makeImage(w, h, v, v, v);
}

SeqImage stepEdge(uint32_t w, uint32_t h)
{
    SeqImage img = makeGray(w, h, 0.0f);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = w / 2; x < w; ++x)
            for (int c = 0; c < 3; ++c)
                img.rgba[(static_cast<size_t>(y) * w + x) * 4u + c] = 1.0f;
    return img;
}

void boxBlurPixel(const SeqImage& src, int x, int y, int radius, SeqImage& out)
{
    double acc[3] = {0.0, 0.0, 0.0};
    double n = 0.0;
    for (int dy = -radius; dy <= radius; ++dy)
        for (int dx = -radius; dx <= radius; ++dx) {
            const int sx = std::clamp(x + dx, 0, static_cast<int>(src.width) - 1);
            const int sy = std::clamp(y + dy, 0, static_cast<int>(src.height) - 1);
            n += 1.0;
            for (int c = 0; c < 3; ++c)
                acc[c] += src.rgba[(static_cast<size_t>(sy) * src.width + sx) * 4u + c];
        }
    for (int c = 0; c < 3; ++c)
        out.rgba[(static_cast<size_t>(y) * src.width + x) * 4u + c]
            = static_cast<float>(acc[c] / n);
}

SeqImage boxBlur(const SeqImage& src, int radius)
{
    SeqImage out = makeGray(src.width, src.height, 0.0f);
    for (int y = 0; y < static_cast<int>(src.height); ++y)
        for (int x = 0; x < static_cast<int>(src.width); ++x)
            boxBlurPixel(src, x, y, radius, out);
    return out;
}

SeqImage shiftRight(const SeqImage& src)
{
    SeqImage out = makeGray(src.width, src.height, 0.0f);
    for (uint32_t y = 0; y < src.height; ++y)
        for (uint32_t x = 1; x < src.width; ++x)
            for (int c = 0; c < 3; ++c)
                out.rgba[(static_cast<size_t>(y) * src.width + x) * 4u + c]
                    = src.rgba[(static_cast<size_t>(y) * src.width + (x - 1)) * 4u + c];
    return out;
}

SeqImage zeroVelocity(uint32_t w, uint32_t h, float z = 1.0f, float vx = 0.0f, float vy = 0.0f)
{
    SeqImage img;
    img.width = w;
    img.height = h;
    img.formatTag = "rgba16_sfloat";
    img.rgba.assign(static_cast<size_t>(w) * h * 4u, 0.0f);
    for (size_t p = 0; p < static_cast<size_t>(w) * h; ++p) {
        img.rgba[p * 4u + 0u] = vx;
        img.rgba[p * 4u + 1u] = vy;
        img.rgba[p * 4u + 2u] = z;
    }
    return img;
}

void checkSeqSpatial(Checker& c)
{
    const cv::Mat none;
    const SeqImage gt = stepEdge(8, 8);
    const SeqSpatialMetrics id = seqSpatialMetrics(gt, gt, none);
    c.chk("seq spatial：identity mae/l1/l2/maxAbs 恰 0",
        id.mae == 0.0 && id.l1PerPixel == 0.0 && id.l2 == 0.0 && id.maxAbs == 0.0);
    c.chk("seq spatial：identity ULP 可定义且 ulpMax=0", id.ulpDefinable && id.ulpMax == 0);

    const SeqImage bright = makeGray(8, 8, 0.3f);
    const SeqImage base = makeGray(8, 8, 0.2f);
    const SeqSpatialMetrics b = seqSpatialMetrics(bright, base, none);
    c.chk("seq spatial：+0.1 亮度偏移 → mae 闭式 0.1", std::abs(b.mae - 0.1) < 1e-6,
        std::to_string(b.mae));
    c.chk("seq spatial：l1PerPixel = 3×mae 且 maxAbs=0.1",
        std::abs(b.l1PerPixel - 0.3) < 1e-6 && std::abs(b.maxAbs - 0.1) < 1e-6);
    c.chk("seq spatial：亮度偏移 ULP 必检出（>0）", b.ulpDefinable && b.ulpMax > 0,
        std::to_string(b.ulpMax));

    const SeqImage blur1 = boxBlur(gt, 1);
    const SeqImage blur2 = boxBlur(gt, 2);
    const SeqSpatialMetrics m1 = seqSpatialMetrics(blur1, gt, none);
    const SeqSpatialMetrics m2 = seqSpatialMetrics(blur2, gt, none);
    c.chk("seq spatial：已知模糊必检出且 r=2 误差 > r=1", m1.mae > 0.05 && m2.mae > m1.mae,
        std::to_string(m1.mae) + " → " + std::to_string(m2.mae));
    const SeqSpatialMetrics sh = seqSpatialMetrics(shiftRight(gt), gt, none);
    c.chk("seq spatial：已知 1px 位移必检出", sh.mae > 0.05, std::to_string(sh.mae));

    cv::Mat keepLeft = cv::Mat::zeros(8, 8, CV_8UC1);
    keepLeft(cv::Rect(0, 0, 4, 8)).setTo(255);
    const SeqImage sameLeft = makeGray(8, 8, 0.4f);
    SeqImage diffRight = sameLeft;
    for (int y = 0; y < 8; ++y)
        for (int x = 4; x < 8; ++x)
            for (int c = 0; c < 3; ++c)
                diffRight.rgba[(static_cast<size_t>(y) * 8 + x) * 4u + c] = 0.9f;
    const SeqSpatialMetrics masked
        = seqSpatialMetrics(diffRight, sameLeft, keepLeft);
    const SeqSpatialMetrics unmasked = seqSpatialMetrics(diffRight, sameLeft, none);
    c.chk("seq spatial：mask 外差异不计入（mask 内 = 0，全图 > 0）",
        masked.mae == 0.0 && unmasked.mae > 0.1,
        std::to_string(masked.mae) + " / " + std::to_string(unmasked.mae));
    c.chk("seq spatial：全零 mask → 抛（空集不出 0 读数）",
        throwsStd([&] {
            const cv::Mat zero = cv::Mat::zeros(8, 8, CV_8UC1);
            (void)seqSpatialMetrics(diffRight, sameLeft, zero);
        }));

    const float next = std::nextafter(0.5f, 1.0f);
    const SeqSpatialMetrics oneUlp
        = seqSpatialMetrics(makeGray(2, 2, next), makeGray(2, 2, 0.5f), none);
    c.chk("seq spatial：1 ULP 差 → ulpMax 恰 1",
        oneUlp.ulpDefinable && oneUlp.ulpMax == 1, std::to_string(oneUlp.ulpMax));
    SeqImage posZero = makeGray(1, 1, 0.0f);
    SeqImage negZero = makeGray(1, 1, -0.0f);
    const SeqSpatialMetrics signMix = seqSpatialMetrics(posZero, negZero, none);
    c.chk("seq spatial：+0 vs −0 进 ulpSignMismatch 而不进 ulpMax",
        signMix.ulpMax == 0 && signMix.ulpSignMismatch == 3,
        std::to_string(signMix.ulpSignMismatch));
    SeqImage halfFmt = makeGray(1, 1, 0.5f);
    halfFmt.formatTag = "rgba16_sfloat";
    const SeqSpatialMetrics fmtDiff = seqSpatialMetrics(halfFmt, posZero, none);
    c.chk("seq spatial：格式不同 → ULP 不可定义（不硬编）", !fmtDiff.ulpDefinable);
    SeqImage nanImg = makeGray(1, 1, 0.5f);
    nanImg.rgba[0] = std::numeric_limits<float>::quiet_NaN();
    c.chk("seq spatial：非有限值 → 抛", throwsStd([&] {
        (void)seqSpatialMetrics(nanImg, makeGray(1, 1, 0.5f), none);
    }));
}

void checkSeqTemporal(Checker& c)
{
    const cv::Mat none;
    const SeqImage gt0 = makeGray(4, 2, 0.2f);
    const SeqImage gt1 = makeGray(4, 2, 0.3f);
    const SeqImage pred1 = makeGray(4, 2, 0.3f);
    const SeqImage vel = zeroVelocity(4, 2);
    const SeqTemporalMetrics correct = seqTemporalMetrics(pred1, gt1, gt0, gt0, vel, none, none);
    c.chk("seq temporal：正确更新 warpL1=0 / updateRatio=1 / frozen=0 / flicker=0",
        correct.warpL1 == 0.0 && correct.updateRatio && std::abs(*correct.updateRatio - 1.0) < 1e-9
            && correct.frozenGhostShare == 0.0 && correct.flickerExcessL1 == 0.0);
    c.chk("seq temporal：正确更新 gtChangeL1=0.1（闭式）",
        std::abs(correct.gtChangeL1 - 0.1) < 1e-6, std::to_string(correct.gtChangeL1));

    const SeqTemporalMetrics frozen = seqTemporalMetrics(gt0, gt1, gt0, gt0, vel, none, none);
    c.chk("seq temporal：冻结历史 → warpL1=0.1 / updateRatio=0 / frozenGhostShare=1",
        std::abs(frozen.warpL1 - 0.1) < 1e-6 && frozen.updateRatio
            && std::abs(*frozen.updateRatio) < 1e-9
            && std::abs(frozen.frozenGhostShare - 1.0) < 1e-9);
    c.chk("seq temporal：冻结历史 flickerExcess=0（变化不足不是闪烁）",
        frozen.flickerExcessL1 == 0.0, std::to_string(frozen.flickerExcessL1));

    const SeqImage flicker = makeGray(4, 2, 0.4f);
    const SeqTemporalMetrics flick
        = seqTemporalMetrics(flicker, gt0, gt0, gt0, vel, none, none);
    c.chk("seq temporal：GT 静止 + 预测跳变 → flickerExcess=0.2 / warpL1=0.2",
        std::abs(flick.flickerExcessL1 - 0.2) < 1e-6 && std::abs(flick.warpL1 - 0.2) < 1e-6,
        std::to_string(flick.flickerExcessL1));
    c.chk("seq temporal：GT 无变化 → updateRatio=null",
        !flick.updateRatio.has_value());

    const SeqTemporalMetrics ghost
        = seqTemporalMetrics(gt0, gt1, gt1, gt0, vel, none, none);
    c.chk("seq temporal：错帧/ghosting（反向配对）→ warpL1=0.2 且 frozenGhostShare=0",
        std::abs(ghost.warpL1 - 0.2) < 1e-6 && ghost.frozenGhostShare == 0.0,
        std::to_string(ghost.warpL1));

    // 运动条带：prev 条在 x=1，当前条在 x=2，速度 prev−cur = (−1,0) ⟹ warp 对齐。
    SeqImage barPrev = makeGray(6, 1, 0.0f);
    SeqImage barCur = makeGray(6, 1, 0.0f);
    for (int ch = 0; ch < 3; ++ch) {
        barPrev.rgba[1 * 4 + ch] = 1.0f;
        barCur.rgba[2 * 4 + ch] = 1.0f;
    }
    const SeqImage mv = zeroVelocity(6, 1, 1.0f, -1.0f, 0.0f);
    const SeqTemporalMetrics moving
        = seqTemporalMetrics(barCur, barCur, barPrev, barPrev, mv, none, none);
    c.chk("seq temporal：速度 prev−cur 方向正确 → 运动条带 warpL1 恰 0",
        moving.warpL1 == 0.0 && moving.gtChangeL1 < 1e-9, std::to_string(moving.warpL1));
    const SeqTemporalMetrics frozenBar
        = seqTemporalMetrics(barPrev, barCur, barPrev, barPrev, mv, none, none);
    c.chk("seq temporal：运动场景冻结屏幕历史 → warpL1 > 0.1",
        frozenBar.warpL1 > 0.1, std::to_string(frozenBar.warpL1));

    const SeqImage curBright = makeGray(4, 2, 0.6f);
    const SeqImage curGt = makeGray(4, 2, 0.5f);
    const SeqImage badVel = zeroVelocity(4, 2, 0.0f);
    const SeqTemporalMetrics disocc
        = seqTemporalMetrics(curBright, curGt, curGt, curGt, badVel, none, none);
    c.chk("seq temporal：速度无效 → disoccShare=1 / pixels=0 / disoccMae=0.1",
        disocc.pixels == 0 && std::abs(disocc.disoccShare - 1.0) < 1e-12
            && disocc.disoccMae && std::abs(*disocc.disoccMae - 0.1) < 1e-6);
    const SeqImage oobVel = zeroVelocity(4, 2, 1.0f, 100.0f, 0.0f);
    const SeqTemporalMetrics oob
        = seqTemporalMetrics(curGt, curGt, curGt, curGt, oobVel, none, none);
    c.chk("seq temporal：速度出界 → disoccShare=1",
        std::abs(oob.disoccShare - 1.0) < 1e-12, std::to_string(oob.disoccShare));
}

void checkSeqCoverage(Checker& c)
{
    const SeqCoverage sky = seqSkyCoverage(std::vector<float>(100, 1.0f), 0.9999);
    c.chk("seq coverage：全天空 → skyFraction=1 / geometryPixels=0",
        sky.skyPixels == 100 && sky.geometryPixels == 0 && sky.skyFraction == 1.0
            && sky.geometryFraction == 0.0);
    const SeqCoverage geom = seqSkyCoverage(std::vector<float>(100, 0.5f), 0.9999);
    c.chk("seq coverage：全几何 → skyFraction=0 / geometryFraction=1",
        geom.skyPixels == 0 && geom.geometryPixels == 100 && geom.skyFraction == 0.0);
    const SeqCoverage half = seqSkyCoverage(std::vector<float>{1.0f, 0.5f, 1.0f, 0.5f}, 0.9999);
    c.chk("seq coverage：半天空 → 0.5 / 0.5", half.skyFraction == 0.5
        && half.geometryFraction == 0.5);
    const SeqCoverage thresh = seqSkyCoverage(std::vector<float>{0.98f, 0.98f}, 0.99);
    c.chk("seq coverage：阈值可传（0.98 < 0.99 = 几何）", thresh.skyPixels == 0);
    c.chk("seq coverage：空 depth → 抛", throwsStd([] {
        (void)seqSkyCoverage({}, 0.9999);
    }));
    c.chk("seq coverage：非有限 depth → 抛", throwsStd([] {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        (void)seqSkyCoverage({1.0f, nan}, 0.9999);
    }));
    c.chk("seq coverage：全天空帧被默认阈值点名（>=1.0）", seqSkyFlagged(1.0, 1.0));
    c.chk("seq coverage：合理天空背景（65%）不被默认阈值误伤", !seqSkyFlagged(0.65, 1.0));
    c.chk("seq coverage：高天空（97%）配 0.95 阈值被点名", seqSkyFlagged(0.97, 0.95)
        && !seqSkyFlagged(0.5, 0.95));
}

std::vector<uint8_t> bytesOfFloats(const std::vector<float>& v)
{
    std::vector<uint8_t> out(v.size() * sizeof(float));
    std::memcpy(out.data(), v.data(), out.size());
    return out;
}

std::vector<uint8_t> gtPayload(uint32_t w, uint32_t h, float value)
{
    std::vector<float> v(static_cast<size_t>(w) * h * 4u, value);
    for (size_t p = 0; p < static_cast<size_t>(w) * h; ++p)
        v[p * 4u + 3u] = 1.0f;
    return bytesOfFloats(v);
}

std::vector<uint8_t> depthPayload(uint32_t w, uint32_t h, float value)
{
    return bytesOfFloats(std::vector<float>(static_cast<size_t>(w) * h, value));
}

std::vector<uint8_t> velocityPayload(uint32_t w, uint32_t h)
{
    std::vector<uint16_t> bits(static_cast<size_t>(w) * h * 4u, 0u);
    for (size_t p = 0; p < static_cast<size_t>(w) * h; ++p)
        bits[p * 4u + 2u] = 0x3C00u;  // half 1.0 = .z valid
    std::vector<uint8_t> out(bits.size() * sizeof(uint16_t));
    std::memcpy(out.data(), bits.data(), out.size());
    return out;
}

void writeRawFile(const fs::path& p, uint32_t w, uint32_t h, const std::string& fmt,
    const std::vector<uint8_t>& payload)
{
    const std::vector<uint8_t> bytes = Knodax::encodeRawImage(w, h, fmt, payload);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
}

void writeSyntheticDataset(const fs::path& seq, float depthValue)
{
    std::error_code ec;
    fs::remove_all(seq, ec);
    fs::create_directories(seq, ec);
    json root;
    root["schema"] = "gt-dynamic-seq-v1";
    root["timing"] = {{"warmup", 1}, {"window", 2}, {"total_frames", kSeqFrames}};
    root["resolution"] = {{"output", {kSeqW, kSeqH}}, {"render", {kSeqW, kSeqH}}};
    root["frames"] = json::array();
    for (int idx = 0; idx < kSeqFrames; ++idx) {
        char dirBuf[32];
        std::snprintf(dirBuf, sizeof dirBuf, "frames/%04d", idx);
        const std::string dir(dirBuf);
        fs::create_directories(seq / dir / "inputs", ec);
        fs::create_directories(seq / dir / "gt", ec);
        const float value = 0.25f + 0.05f * static_cast<float>(idx);
        writeRawFile(seq / dir / "gt" / "gt_scene_hdr.bin", kSeqW, kSeqH, "rgba32_sfloat",
            gtPayload(kSeqW, kSeqH, value));
        writeRawFile(seq / dir / "inputs" / "velocity.bin", kSeqW, kSeqH, "rgba16_sfloat",
            velocityPayload(kSeqW, kSeqH));
        writeRawFile(seq / dir / "inputs" / "depth.bin", kSeqW, kSeqH, "d32_sfloat",
            depthPayload(kSeqW, kSeqH, depthValue));
        json fr;
        fr["idx"] = idx;
        fr["phase"] = idx == 0 ? "warmup" : "window";
        fr["stepIndex"] = 10 + idx;
        fr["gt"] = {{"file", dir + "/gt/gt_scene_hdr.bin"},
            {"format", "rgba32_sfloat"}, {"width", static_cast<int>(kSeqW)},
            {"height", static_cast<int>(kSeqH)}};
        fr["inputs"] = {
            {"velocity", {{"file", dir + "/inputs/velocity.bin"},
                {"format", "rgba16_sfloat"}, {"width", static_cast<int>(kSeqW)},
                {"height", static_cast<int>(kSeqH)}}},
            {"depth", {{"file", dir + "/inputs/depth.bin"},
                {"format", "d32_sfloat"}, {"width", static_cast<int>(kSeqW)},
                {"height", static_cast<int>(kSeqH)}}}};
        root["frames"].push_back(std::move(fr));
    }
    writeTextFile(seq / "manifest.json", root.dump(2) + "\n",
        "seq selftest: 写不出 manifest: ");
}

int runSeqCmd(const std::vector<std::string>& args)
{
    const SubcommandSpec* spec = findSubcommand("seq-metrics");
    if (spec == nullptr)
        return -99;
    Args a(args, *spec);
    a.rejectUnknown();
    int rc = -1;
    captureStdout([&] { rc = cmdSeqMetrics(a); });
    return rc;
}

json readJson(const fs::path& p)
{
    return json::parse(readTextFile(p, "seq selftest: 读不到: "));
}

void checkSeqLoaderRoot(Checker& c, const fs::path& tmp)
{
    const fs::path seq = tmp / "seq_ok";
    writeSyntheticDataset(seq, 0.5f);
    const fs::path out = tmp / "out.json";
    const int rc = runSeqCmd({"--seq", seq.string(), "--json", out.string()});
    c.chk("seq cmd：合成序列 identity 模式 rc=0", rc == 0, std::to_string(rc));
    const json j = readJson(out);
    c.chk("seq cmd：identity 空间误差恰 0 且 temporal warpL1=0",
        j["summary"]["all"]["spatial"]["mae"].get<double>() == 0.0
            && j["summary"]["all"]["temporal"]["warpL1"].get<double>() == 0.0);
    c.chk("seq cmd：正常帧天空占比 0 且默认阈值不点名",
        j["summary"]["all"]["coverage"]["maxSkyFraction"].get<double>() == 0.0
            && j["summary"]["all"]["coverage"]["flaggedFrames"].empty());

    const fs::path depth1 = seq / "frames" / "0001" / "inputs" / "depth.bin";
    writeRawFile(depth1, kSeqW, kSeqH, "d32_sfloat", depthPayload(kSeqW, kSeqH, 1.0f));
    const fs::path out2 = tmp / "out_sky.json";
    const int rc2 = runSeqCmd({"--seq", seq.string(), "--max-sky-fraction", "0.9",
        "--json", out2.string()});
    c.chk("seq cmd：高天空帧（100%）配 0.9 阈值 rc=0", rc2 == 0, std::to_string(rc2));
    const json j2 = readJson(out2);
    const auto& fr1 = j2["frames"][1]["coverage"];
    const auto& flagged = j2["summary"]["all"]["coverage"]["flaggedFrames"];
    c.chk("seq cmd：全天空帧被点名（skyFraction=1 且 flaggedFrames=[1]）",
        fr1["skyFraction"].get<double>() == 1.0 && flagged.size() == 1
            && flagged[0].get<int>() == 1);
    c.chk("seq cmd：其余正常帧不被误点名",
        j2["frames"][0]["coverage"]["skyFlagged"].get<bool>() == false
            && j2["frames"][2]["coverage"]["skyFlagged"].get<bool>() == false);
}

void checkSeqLoaderFailFast(Checker& c, const fs::path& tmp)
{
    const fs::path seq = tmp / "seq_bad";
    writeSyntheticDataset(seq, 0.5f);
    const fs::path depth0 = seq / "frames" / "0000" / "inputs" / "depth.bin";
    const fs::path gt0 = seq / "frames" / "0000" / "gt" / "gt_scene_hdr.bin";
    fs::remove(depth0);
    c.chk("seq fail-fast：缺帧文件 → 抛",
        throwsStd([&] { (void)runSeqCmd({"--seq", seq.string()}); }));
    writeRawFile(depth0, kSeqW, kSeqH, "d32_sfloat", depthPayload(kSeqW, kSeqH, 0.5f));
    const std::vector<uint8_t> okGt = gtPayload(kSeqW, kSeqH, 0.25f);
    writeRawFile(gt0, kSeqW - 1, kSeqH, "rgba32_sfloat",
        gtPayload(kSeqW - 1, kSeqH, 0.25f));
    c.chk("seq fail-fast：GT 尺寸不符 → 抛",
        throwsStd([&] { (void)runSeqCmd({"--seq", seq.string()}); }));
    std::vector<float> nan = std::vector<float>(static_cast<size_t>(kSeqW) * kSeqH * 4u, 0.25f);
    nan[0] = std::numeric_limits<float>::quiet_NaN();
    writeRawFile(gt0, kSeqW, kSeqH, "rgba32_sfloat", bytesOfFloats(nan));
    c.chk("seq fail-fast：GT 非有限值 → 抛",
        throwsStd([&] { (void)runSeqCmd({"--seq", seq.string()}); }));
    writeRawFile(gt0, kSeqW, kSeqH, "rgba32_sfloat", okGt);
    const fs::path predDir = tmp / "pred_missing";
    fs::create_directories(predDir);
    c.chk("seq fail-fast：预测帧缺失 → 抛", throwsStd([&] {
        (void)runSeqCmd({"--seq", seq.string(), "--pred", predDir.string()});
    }));
}

}  // namespace

void testSeqMetrics(Checker& c)
{
    checkSeqSpatial(c);
    checkSeqTemporal(c);
    checkSeqCoverage(c);
    const fs::path tmp = fs::temp_directory_path() / "imgqa_seq_metrics_selftest";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);
    checkSeqLoaderRoot(c, tmp);
    checkSeqLoaderFailFast(c, tmp);
    fs::remove_all(tmp, ec);
    // 数学视图阶段 2：`sensitivity-report` 口径层 + 合成夹具端到端（同族 report-only 仪器）。
    checkSensitivityAll(c);
}

}  // namespace Knodax::imgqa
