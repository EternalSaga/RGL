//
// motion_noise_metric.cpp —— `motion_noise_metric.h` 的纯实现（不读盘、不启引擎）。
//
#include "motion_noise_metric.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kRelEps = 1e-4;

[[noreturn]] void badInput(const std::string& why)
{
    throw std::invalid_argument("motion_noise_metric: " + why);
}

void requireMat(const cv::Mat& m, int type, const char* name, cv::Size size, bool exact)
{
    if (m.empty() || m.type() != type)
        badInput(std::string(name) + " 为空或类型不符（需要 " + std::to_string(type)
            + "，收到 " + std::to_string(m.type()) + "）");
    if (exact && m.size() != size)
        badInput(std::string(name) + " 尺寸与 luma 不一致");
}

void validatePhase(const MotionNoisePhase& ph, size_t cycles, cv::Size& size)
{
    if (ph.lumas.size() < 2 || ph.lumas.size() != cycles)
        badInput("各相位的 luma 帧数必须一致且 ≥ 2（同相位回访至少两帧才有摆幅）");
    for (const auto& l : ph.lumas)
        requireMat(l, CV_32FC1, "phase.luma", {}, false);
    if (size.width == 0)
        size = ph.lumas.front().size();
    if (ph.lumas.front().size() != size)
        badInput("luma 帧尺寸不一致");
    const FireflyViews& v = ph.views;
    requireMat(v.albedoRgb, CV_32FC3, "views.albedoRgb", size, true);
    requireMat(v.metal, CV_32FC1, "views.metal", size, true);
    requireMat(v.rough, CV_32FC1, "views.rough", size, true);
    requireMat(v.normal, CV_32FC3, "views.normal", size, true);
    requireMat(v.worldPos, CV_32FC3, "views.worldPos", size, true);
    requireMat(v.valid, CV_8UC1, "views.valid", size, true);
    requireMat(v.materialClass, CV_8UC1, "views.materialClass", size, true);
    for (double c : v.camPos)
        if (!std::isfinite(c))
            badInput("views.camPos 含非有限值");
}

double percentile(std::vector<double>& sorted, double p)
{
    if (sorted.empty())
        return kNaN;
    if (sorted.size() == 1)
        return sorted[0];
    const double pos = p * static_cast<double>(sorted.size() - 1);
    const size_t i = static_cast<size_t>(std::floor(pos));
    const size_t j = std::min(sorted.size() - 1, i + 1);
    const double t = pos - static_cast<double>(i);
    return sorted[i] * (1.0 - t) + sorted[j] * t;
}

struct Accum {
    int64_t pixels = 0;
    double lumaSum = 0.0;
    std::vector<double> swing;
    std::vector<double> rel;
};

MotionNoiseStats closeAccum(const Accum& a)
{
    MotionNoiseStats s;
    s.pixels = a.pixels;
    if (a.pixels == 0)
        return s;
    s.lumaMean = a.lumaSum / static_cast<double>(a.pixels);
    double sum = 0.0;
    for (double v : a.swing)
        sum += v;
    s.swingMean = sum / static_cast<double>(a.pixels);
    std::vector<double> sw = a.swing;
    std::sort(sw.begin(), sw.end());
    s.swingP50 = percentile(sw, 0.50);
    s.swingP95 = percentile(sw, 0.95);
    s.swingP99 = percentile(sw, 0.99);
    s.swingMax = sw.back();
    std::vector<double> rl = a.rel;
    std::sort(rl.begin(), rl.end());
    s.relP95 = percentile(rl, 0.95);
    return s;
}

bool inFocus(const MotionNoiseFocusBox& box, const cv::Vec3f& p)
{
    if (!box.enabled)
        return false;
    for (int i = 0; i < 3; ++i)
        if (p[i] < box.mn[static_cast<size_t>(i)] || p[i] > box.mx[static_cast<size_t>(i)])
            return false;
    return true;
}

void addPixel(Accum& a, double median, double swing)
{
    ++a.pixels;
    a.lumaSum += median;
    a.swing.push_back(swing);
    a.rel.push_back(swing / std::max(std::fabs(median), kRelEps));
}

std::pair<double, double> medianAndSwing(const float* vals, size_t n)
{
    std::array<double, 16> v{};
    if (n == 0 || n > v.size())
        badInput("同相位帧数超出支持上限 16");
    double lo = vals[0], hi = vals[0];
    for (size_t i = 0; i < n; ++i) {
        v[i] = vals[i];
        lo = std::min(lo, v[i]);
        hi = std::max(hi, v[i]);
    }
    std::sort(v.begin(), v.begin() + static_cast<ptrdiff_t>(n));
    const double median = (n % 2 == 1) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
    return { median, hi - lo };
}

constexpr size_t kInvalidBin = static_cast<size_t>(-1);

bool finiteLumas(const MotionNoisePhase& ph, int x, int y, size_t cycles,
    std::array<float, 16>& vals)
{
    for (size_t ci = 0; ci < cycles; ++ci) {
        const float lv = ph.lumas[ci].ptr<const float>(y)[x];
        if (!std::isfinite(lv))
            return false;
        vals[ci] = lv;
    }
    return true;
}

size_t binForPixel(const FireflyViews& v, int x, int y, const FireflyParams& params)
{
    if (!v.valid.ptr<const uint8_t>(y)[x])
        return kInvalidBin;
    const cv::Vec3f n = v.normal.ptr<const cv::Vec3f>(y)[x];
    const double nl = std::sqrt(static_cast<double>(n[0]) * n[0]
        + static_cast<double>(n[1]) * n[1] + static_cast<double>(n[2]) * n[2]);
    const cv::Vec3f p = v.worldPos.ptr<const cv::Vec3f>(y)[x];
    const double vx = v.camPos[0] - p[0];
    const double vy = v.camPos[1] - p[1];
    const double vz = v.camPos[2] - p[2];
    const double dl = std::sqrt(vx * vx + vy * vy + vz * vz);
    if (!(nl > 1e-12) || !(dl > 1e-9))
        return kInvalidBin;
    const double noV = (n[0] * vx + n[1] * vy + n[2] * vz) / (nl * dl);
    const float metalV = v.metal.ptr<const float>(y)[x];
    const float roughV = v.rough.ptr<const float>(y)[x];
    const FireflyMaterialClass cls = fireflyClassOf(v.materialClass.ptr<const uint8_t>(y)[x],
        std::isfinite(metalV) ? metalV : 0.0, std::isfinite(roughV) ? roughV : 1.0, params);
    return static_cast<size_t>(cls) * 2 + (noV >= params.facingNoV ? 0u : 1u);
}

void accumulatePhase(const MotionNoisePhase& ph, size_t cycles, const MotionNoiseFocusBox& focus,
    const FireflyParams& params, std::vector<Accum>& bins, Accum& total, Accum& focusAcc)
{
    const cv::Size size = ph.lumas.front().size();
    for (int y = 0; y < size.height; ++y) {
        for (int x = 0; x < size.width; ++x) {
            const size_t bin = binForPixel(ph.views, x, y, params);
            if (bin == kInvalidBin)
                continue;
            std::array<float, 16> vals{};
            if (!finiteLumas(ph, x, y, cycles, vals))
                continue;
            const auto [median, swing] = medianAndSwing(vals.data(), cycles);
            addPixel(bins[bin], median, swing);
            addPixel(total, median, swing);
            if (inFocus(focus, ph.views.worldPos.ptr<const cv::Vec3f>(y)[x]))
                addPixel(focusAcc, median, swing);
        }
    }
}

void validateFocusBox(const MotionNoiseFocusBox& focus)
{
    if (!focus.enabled)
        return;
    for (int i = 0; i < 3; ++i)
        if (!(std::isfinite(focus.mn[static_cast<size_t>(i)])
                && std::isfinite(focus.mx[static_cast<size_t>(i)])
                && focus.mn[static_cast<size_t>(i)] <= focus.mx[static_cast<size_t>(i)]))
            badInput("focusBox 非有限或 min > max");
}

}  // namespace

MotionNoiseReport computeMotionNoise(const std::vector<MotionNoisePhase>& phases,
    const MotionNoiseFocusBox& focus, const FireflyParams& params)
{
    if (phases.empty())
        badInput("phases 为空");
    validateFocusBox(focus);
    const size_t cycles = phases.front().lumas.size();
    cv::Size size;
    for (const auto& ph : phases)
        validatePhase(ph, cycles, size);
    constexpr size_t kBinCount = static_cast<size_t>(FireflyMaterialClass::Count) * 2;
    std::vector<Accum> bins(kBinCount);
    Accum total;
    Accum focusAcc;
    for (const auto& ph : phases)
        accumulatePhase(ph, cycles, focus, params, bins, total, focusAcc);
    MotionNoiseReport r;
    for (size_t i = 0; i < kBinCount; ++i)
        r.bins[i] = closeAccum(bins[i]);
    r.total = closeAccum(total);
    r.focus = closeAccum(focusAcc);
    r.totalValidPixels = total.pixels;
    return r;
}

}  // namespace Knodax::imgqa
