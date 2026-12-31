// seq_metrics.cpp —— `seq-metrics` 纯度量层实现（口径与缝 → `seq_metrics.h` 头注）。
#include "seq_metrics.h"

#include "half_bits.h"  // halfBitsToFloat（全仓唯一 half 解码）

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

constexpr const char* kWho = "seq-metrics";

[[noreturn]] void bad(const std::string& what)
{
    throw std::runtime_error(std::string(kWho) + ": " + what);
}

bool isFloatTag(const std::string& tag)
{
    return tag == "rgba16_sfloat" || tag == "rgba32_sfloat";
}

uint32_t scalarBytesOf(const std::string& tag)
{
    if (tag == "rgba16_sfloat")
        return 2;
    if (tag == "rgba32_sfloat")
        return 4;
    bad("不认识的浮点格式 `" + tag + "`（只吃 rgba16_sfloat / rgba32_sfloat）");
}

void requireImage(const SeqImage& img, const char* role)
{
    if (img.width == 0 || img.height == 0)
        bad(std::string(role) + " 尺寸为 0");
    if (!isFloatTag(img.formatTag))
        bad(std::string(role) + " 格式 `" + img.formatTag
            + "` 非浮点（只吃 rgba16_sfloat / rgba32_sfloat）");
    const size_t need = static_cast<size_t>(img.width) * img.height * 4u;
    if (img.rgba.size() != need)
        bad(std::string(role) + " 元素数 " + std::to_string(img.rgba.size()) + " ≠ w*h*4 "
            + std::to_string(need));
}

void validatePair(const SeqImage& a, const SeqImage& b, const char* what)
{
    requireImage(a, what);
    requireImage(b, what);
    if (a.width != b.width || a.height != b.height)
        bad(std::string(what) + " 尺寸不一致：" + std::to_string(a.width) + "x"
            + std::to_string(a.height) + " vs " + std::to_string(b.width) + "x"
            + std::to_string(b.height));
}

void validateMask(const cv::Mat& mask, uint32_t w, uint32_t h, const char* what)
{
    if (mask.empty())
        return;
    if (mask.channels() != 1 || mask.depth() != CV_8U)
        bad(std::string(what) + " mask 必须是 CV_8UC1");
    if (mask.cols != static_cast<int>(w) || mask.rows != static_cast<int>(h))
        bad(std::string(what) + " mask 尺寸 " + std::to_string(mask.cols) + "x"
            + std::to_string(mask.rows) + " ≠ " + std::to_string(w) + "x"
            + std::to_string(h));
}

bool maskAllows(const cv::Mat& mask, int x, int y)
{
    return mask.empty() || mask.at<uint8_t>(y, x) != 0;
}

uint32_t floatBitsOf(float v)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    return bits;
}

uint16_t halfBitsAt(const SeqImage& img, size_t pixel, int ch)
{
    uint16_t bits = 0;
    const size_t off = pixel * 8u + static_cast<size_t>(ch) * 2u;
    std::memcpy(&bits, img.raw.data() + off, sizeof bits);
    return bits;
}

uint32_t ulpBitsAt(const SeqImage& img, size_t pixel, int ch, bool half)
{
    if (half)
        return halfBitsAt(img, pixel, ch);
    return floatBitsOf(img.rgba[pixel * 4u + ch]);
}

void accumulateUlpScalar(uint32_t a, uint32_t b, uint32_t signBit, SeqSpatialMetrics& m)
{
    if ((a & signBit) != (b & signBit)) {
        ++m.ulpSignMismatch;
        return;
    }
    const uint64_t diff = a > b ? static_cast<uint64_t>(a - b)
                                : static_cast<uint64_t>(b - a);
    m.ulpMax = std::max(m.ulpMax, diff);
}

void accumulateUlpPixel(const SeqImage& pred, const SeqImage& gt, size_t pixel, bool half,
    uint32_t signBit, SeqSpatialMetrics& m)
{
    for (int c = 0; c < 3; ++c)
        accumulateUlpScalar(ulpBitsAt(pred, pixel, c, half), ulpBitsAt(gt, pixel, c, half),
            signBit, m);
}

/// ULP 只在 pred/gt 同标量格式时定义；rgba32 直接从 float 位模式取（解码无损），rgba16
/// 从 decoder 留下的原始 payload 取（float→half 重编码不是无损逆）。
void accumulateUlp(const SeqImage& pred, const SeqImage& gt, const cv::Mat& mask,
    SeqSpatialMetrics& m)
{
    if (pred.formatTag != gt.formatTag || !isFloatTag(pred.formatTag))
        return;
    const bool half = pred.formatTag == "rgba16_sfloat";
    const size_t needRaw = static_cast<size_t>(pred.width) * pred.height * 8u;
    if (half && (pred.raw.size() != needRaw || gt.raw.size() != needRaw))
        return;  // 手动构造/未经 decoder 的 half 图：没有原始位模式，不硬编
    m.ulpDefinable = true;
    const uint32_t signBit = half ? 0x8000u : 0x80000000u;
    for (uint32_t y = 0; y < pred.height; ++y) {
        for (uint32_t x = 0; x < pred.width; ++x) {
            if (maskAllows(mask, static_cast<int>(x), static_cast<int>(y)))
                accumulateUlpPixel(pred, gt, static_cast<size_t>(y) * pred.width + x, half,
                    signBit, m);
        }
    }
}

/// 双线性取 RGB 的 4 抽头权重；抽头权重非零且 maskPrev 为 0 时返回 false（该像素跳过）。
struct BilinearTap {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    double w00 = 0.0;
    double w10 = 0.0;
    double w01 = 0.0;
    double w11 = 0.0;
};

BilinearTap makeTap(double sx, double sy, uint32_t w, uint32_t h)
{
    const int x0 = static_cast<int>(std::floor(sx));
    const int y0 = static_cast<int>(std::floor(sy));
    const double wx = sx - x0;
    const double wy = sy - y0;
    BilinearTap t;
    t.x0 = x0;
    t.y0 = y0;
    t.x1 = std::min(x0 + 1, static_cast<int>(w) - 1);
    t.y1 = std::min(y0 + 1, static_cast<int>(h) - 1);
    t.w00 = (1.0 - wx) * (1.0 - wy);
    t.w10 = wx * (1.0 - wy);
    t.w01 = (1.0 - wx) * wy;
    t.w11 = wx * wy;
    return t;
}

bool tapMaskAllows(const BilinearTap& t, const cv::Mat& mask)
{
    if (mask.empty())
        return true;
    if (t.w00 > 0.0 && mask.at<uint8_t>(t.y0, t.x0) == 0)
        return false;
    if (t.w10 > 0.0 && mask.at<uint8_t>(t.y0, t.x1) == 0)
        return false;
    if (t.w01 > 0.0 && mask.at<uint8_t>(t.y1, t.x0) == 0)
        return false;
    if (t.w11 > 0.0 && mask.at<uint8_t>(t.y1, t.x1) == 0)
        return false;
    return true;
}

void sampleRgb(const SeqImage& img, const BilinearTap& t, double out[3])
{
    for (int c = 0; c < 3; ++c) {
        const auto at = [&](int x, int y) {
            return static_cast<double>(
                img.rgba[(static_cast<size_t>(y) * img.width + x) * 4u + c]);
        };
        out[c] = t.w00 * at(t.x0, t.y0) + t.w10 * at(t.x1, t.y0)
            + t.w01 * at(t.x0, t.y1) + t.w11 * at(t.x1, t.y1);
    }
}

struct VelSample {
    bool valid = true;
    double vx = 0.0;  ///< 已缩放到当前帧(out)像素
    double vy = 0.0;
};

/// 在当前帧像素 (x,y) 处采样速度：中心映射到 velocity 网格（render 分辨率）双线性取 .xy，
/// 有效性取最近像素的 `.z`（避免 bilinear 把有效/无效边缘糊掉）。`.xy = prev−cur`，
/// 因此上一帧采样点 = 当前 + (vx, vy)。
VelSample sampleVelocity(const SeqImage& vel, int x, int y, uint32_t curW, uint32_t curH)
{
    const double u = (x + 0.5) * static_cast<double>(vel.width) / curW - 0.5;
    const double v = (y + 0.5) * static_cast<double>(vel.height) / curH - 0.5;
    const double cu = std::clamp(u, 0.0, static_cast<double>(vel.width) - 1.0);
    const double cv = std::clamp(v, 0.0, static_cast<double>(vel.height) - 1.0);
    const BilinearTap t = makeTap(cu, cv, vel.width, vel.height);
    const int nx = std::clamp(static_cast<int>(std::floor(cu + 0.5)), 0,
        static_cast<int>(vel.width) - 1);
    const int ny = std::clamp(static_cast<int>(std::floor(cv + 0.5)), 0,
        static_cast<int>(vel.height) - 1);
    const float z = vel.rgba[(static_cast<size_t>(ny) * vel.width + nx) * 4u + 2];
    double out[3];
    sampleRgb(vel, t, out);
    VelSample s;
    s.valid = z >= 0.5f;
    s.vx = out[0] * static_cast<double>(curW) / vel.width;
    s.vy = out[1] * static_cast<double>(curH) / vel.height;
    return s;
}

struct TemporalAccum {
    int64_t pixels = 0;
    int64_t curMaskPixels = 0;
    int64_t disoccPixels = 0;
    double gtAbs = 0.0;
    double predAbs = 0.0;
    double warpAbs = 0.0;
    double flickerAbs = 0.0;
    double frozenEnergy = 0.0;
    double disoccAbs = 0.0;
};

void accumulateTemporalPixel(const SeqImage& predCur, const SeqImage& gtCur,
    const SeqImage& predPrev, const SeqImage& gtPrev, const BilinearTap& tap, int x, int y,
    TemporalAccum& acc)
{
    const size_t curBase = (static_cast<size_t>(y) * predCur.width + x) * 4u;
    double gtPrevRgb[3];
    double predPrevRgb[3];
    sampleRgb(gtPrev, tap, gtPrevRgb);
    sampleRgb(predPrev, tap, predPrevRgb);
    double gtPix = 0.0;
    double predPix = 0.0;
    for (int c = 0; c < 3; ++c) {
        const double dGt = static_cast<double>(gtCur.rgba[curBase + c]) - gtPrevRgb[c];
        const double dPr = static_cast<double>(predCur.rgba[curBase + c]) - predPrevRgb[c];
        const double aGt = std::abs(dGt);
        const double aPr = std::abs(dPr);
        gtPix += aGt;
        predPix += aPr;
        acc.gtAbs += aGt;
        acc.predAbs += aPr;
        acc.warpAbs += std::abs(dPr - dGt);
        acc.flickerAbs += std::max(0.0, aPr - aGt);
    }
    if (gtPix > 0.0 && predPix < 0.25 * gtPix)
        acc.frozenEnergy += gtPix;
    ++acc.pixels;
}

void accumulateCurPixelError(const SeqImage& predCur, const SeqImage& gtCur, int x, int y,
    TemporalAccum& acc)
{
    const size_t curBase = (static_cast<size_t>(y) * predCur.width + x) * 4u;
    for (int c = 0; c < 3; ++c)
        acc.disoccAbs += std::abs(static_cast<double>(predCur.rgba[curBase + c])
            - static_cast<double>(gtCur.rgba[curBase + c]));
    ++acc.disoccPixels;
}

SeqTemporalMetrics finalizeTemporal(const TemporalAccum& acc)
{
    SeqTemporalMetrics m;
    m.pixels = acc.pixels;
    m.curMaskPixels = acc.curMaskPixels;
    m.disoccPixels = acc.disoccPixels;
    m.disoccShare = acc.curMaskPixels > 0
        ? static_cast<double>(acc.disoccPixels) / static_cast<double>(acc.curMaskPixels)
        : 0.0;
    if (acc.pixels > 0) {
        const double denom = static_cast<double>(acc.pixels) * 3.0;
        m.gtChangeL1 = acc.gtAbs / denom;
        m.predChangeL1 = acc.predAbs / denom;
        m.warpL1 = acc.warpAbs / denom;
        m.flickerExcessL1 = acc.flickerAbs / denom;
        m.frozenGhostShare = acc.gtAbs > 0.0 ? acc.frozenEnergy / acc.gtAbs : 0.0;
        if (acc.gtAbs > 0.0)
            m.updateRatio = acc.predAbs / acc.gtAbs;
    }
    if (acc.disoccPixels > 0)
        m.disoccMae = acc.disoccAbs / (static_cast<double>(acc.disoccPixels) * 3.0);
    return m;
}

}  // namespace

SeqImage seqDecodeImage(std::span<const uint8_t> payload, uint32_t width, uint32_t height,
    const std::string& formatTag, const std::string& what)
{
    if (width == 0 || height == 0)
        bad(what + " 尺寸为 0");
    const uint32_t scalar = scalarBytesOf(formatTag);
    const size_t need = static_cast<size_t>(width) * height * scalar * 4u;
    if (payload.size() != need)
        bad(what + " payload " + std::to_string(payload.size()) + " B ≠ w*h*4*scalar "
            + std::to_string(need) + " B");
    SeqImage img;
    img.width = width;
    img.height = height;
    img.formatTag = formatTag;
    img.rgba.resize(static_cast<size_t>(width) * height * 4u);
    const size_t scalars = img.rgba.size();
    for (size_t i = 0; i < scalars; ++i) {
        float v = 0.0f;
        if (scalar == 2) {
            uint16_t bits = 0;
            std::memcpy(&bits, payload.data() + i * 2u, sizeof bits);
            v = halfBitsToFloat(bits);
        } else {
            std::memcpy(&v, payload.data() + i * 4u, sizeof v);
        }
        if (!std::isfinite(v))
            bad(what + " 含非有限值（标量索引 " + std::to_string(i) + "，通道 "
                + std::to_string(i % 4u) + "）");
        img.rgba[i] = v;
    }
    if (formatTag == "rgba16_sfloat")
        img.raw.assign(payload.begin(), payload.end());
    return img;
}

std::vector<float> seqDecodeDepth(std::span<const uint8_t> payload, uint32_t width,
    uint32_t height, const std::string& what)
{
    if (width == 0 || height == 0)
        bad(what + " 尺寸为 0");
    const size_t n = static_cast<size_t>(width) * height;
    if (payload.size() != n * 4u)
        bad(what + " depth payload " + std::to_string(payload.size()) + " B ≠ w*h*4 "
            + std::to_string(n * 4u) + " B");
    std::vector<float> out(n);
    for (size_t i = 0; i < n; ++i) {
        std::memcpy(&out[i], payload.data() + i * 4u, sizeof(float));
        if (!std::isfinite(out[i]))
            bad(what + " depth 含非有限值（像素索引 " + std::to_string(i) + "）");
    }
    return out;
}

cv::Mat seqDecodeMask(std::span<const uint8_t> payload, uint32_t width, uint32_t height,
    const std::string& what)
{
    if (width == 0 || height == 0)
        bad(what + " 尺寸为 0");
    const size_t n = static_cast<size_t>(width) * height;
    if (payload.size() != n)
        bad(what + " mask payload " + std::to_string(payload.size()) + " B ≠ w*h "
            + std::to_string(n) + " B（mask 容器只吃 r8_unorm）");
    cv::Mat mask(static_cast<int>(height), static_cast<int>(width), CV_8UC1);
    std::memcpy(mask.data, payload.data(), n);
    return mask;
}

SeqSpatialMetrics seqSpatialMetrics(const SeqImage& pred, const SeqImage& gt,
    const cv::Mat& mask)
{
    validatePair(pred, gt, "spatial");
    validateMask(mask, pred.width, pred.height, "spatial");
    SeqSpatialMetrics m;
    double sumAbs = 0.0;
    double sumSq = 0.0;
    for (uint32_t y = 0; y < pred.height; ++y) {
        for (uint32_t x = 0; x < pred.width; ++x) {
            if (!maskAllows(mask, static_cast<int>(x), static_cast<int>(y)))
                continue;
            const size_t base = (static_cast<size_t>(y) * pred.width + x) * 4u;
            ++m.pixels;
            for (int c = 0; c < 3; ++c) {
                const double a = pred.rgba[base + c];
                const double b = gt.rgba[base + c];
                if (!std::isfinite(a) || !std::isfinite(b))
                    bad("spatial: 像素 (" + std::to_string(x) + "," + std::to_string(y)
                        + ") 含非有限值");
                const double d = std::abs(a - b);
                sumAbs += d;
                sumSq += d * d;
                m.maxAbs = std::max(m.maxAbs, d);
            }
        }
    }
    if (m.pixels == 0)
        bad("spatial: 有效像素数为 0（mask 全灭？空集上的 MAE 没有意义）");
    const double denom = static_cast<double>(m.pixels) * 3.0;
    m.mae = sumAbs / denom;
    m.l1PerPixel = sumAbs / static_cast<double>(m.pixels);
    m.l2 = std::sqrt(sumSq / denom);
    accumulateUlp(pred, gt, mask, m);
    return m;
}

void processTemporalPixel(const SeqImage& predCur, const SeqImage& gtCur,
    const SeqImage& predPrev, const SeqImage& gtPrev, const SeqImage& velocity,
    const cv::Mat& maskCur, const cv::Mat& maskPrev, uint32_t x, uint32_t y,
    TemporalAccum& acc)
{
    if (!maskAllows(maskCur, static_cast<int>(x), static_cast<int>(y)))
        return;
    ++acc.curMaskPixels;
    const VelSample vel = sampleVelocity(velocity, static_cast<int>(x), static_cast<int>(y),
        predCur.width, predCur.height);
    const double sx = static_cast<double>(x) + vel.vx;
    const double sy = static_cast<double>(y) + vel.vy;
    const bool outOfFrame = sx < 0.0 || sx > static_cast<double>(predCur.width - 1)
        || sy < 0.0 || sy > static_cast<double>(predCur.height - 1);
    if (!vel.valid || outOfFrame) {
        accumulateCurPixelError(predCur, gtCur, static_cast<int>(x), static_cast<int>(y), acc);
        return;
    }
    const BilinearTap tap = makeTap(sx, sy, predCur.width, predCur.height);
    if (!tapMaskAllows(tap, maskPrev))
        return;  // mask 排除不是 disocclusion：不进分子也不进分母
    accumulateTemporalPixel(predCur, gtCur, predPrev, gtPrev, tap, static_cast<int>(x),
        static_cast<int>(y), acc);
}

SeqTemporalMetrics seqTemporalMetrics(const SeqImage& predCur, const SeqImage& gtCur,
    const SeqImage& predPrev, const SeqImage& gtPrev, const SeqImage& velocity,
    const cv::Mat& maskCur, const cv::Mat& maskPrev)
{
    validatePair(predCur, gtCur, "temporal cur");
    validatePair(predPrev, gtPrev, "temporal prev");
    requireImage(velocity, "temporal velocity");
    if (predPrev.width != predCur.width || predPrev.height != predCur.height)
        bad("temporal: 上一帧与当前帧尺寸不一致");
    validateMask(maskCur, predCur.width, predCur.height, "temporal cur");
    validateMask(maskPrev, predCur.width, predCur.height, "temporal prev");
    TemporalAccum acc;
    for (uint32_t y = 0; y < predCur.height; ++y)
        for (uint32_t x = 0; x < predCur.width; ++x)
            processTemporalPixel(predCur, gtCur, predPrev, gtPrev, velocity, maskCur, maskPrev,
                x, y, acc);
    if (acc.curMaskPixels == 0)
        bad("temporal: 当前帧有效像素数为 0（mask 全灭？）");
    return finalizeTemporal(acc);
}

SeqCoverage seqSkyCoverage(const std::vector<float>& depth, double skyThreshold)
{
    if (depth.empty())
        bad("coverage: depth 为空（空集上的天空占比没有意义）");
    if (!std::isfinite(skyThreshold))
        bad("coverage: skyThreshold 非有限");
    SeqCoverage cov;
    cov.pixels = static_cast<int64_t>(depth.size());
    for (size_t i = 0; i < depth.size(); ++i) {
        if (!std::isfinite(depth[i]))
            bad("coverage: depth 含非有限值（像素索引 " + std::to_string(i) + "）");
        if (static_cast<double>(depth[i]) >= skyThreshold)
            ++cov.skyPixels;
    }
    cov.geometryPixels = cov.pixels - cov.skyPixels;
    cov.skyFraction = static_cast<double>(cov.skyPixels) / static_cast<double>(cov.pixels);
    cov.geometryFraction = static_cast<double>(cov.geometryPixels)
        / static_cast<double>(cov.pixels);
    return cov;
}

bool seqSkyFlagged(double skyFraction, double maxSkyFraction)
{
    return skyFraction >= maxSkyFraction;
}

}  // namespace Knodax::imgqa
