//
// material_mask.cpp —— material_mask.h 的纯实现（无 IO、无引擎；口径与变异红线见头注）。
//
#include "material_mask.h"
#include "imgqa.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

[[noreturn]] void shapeFail(const char* what)
{
    throw std::invalid_argument(std::string("material_mask: ") + what);
}

bool selectorMatches(const GlbPrim& g, const MaterialSelector& selector)
{
    if (!selector.material.empty() && g.material != selector.material)
        return false;
    return selector.hideGroup.empty() || g.hideGroup == selector.hideGroup;
}

/// 一个单通道浮点统计累加器（非有限值原样剔除，不进分子/分母）。
struct LumaAcc {
    std::vector<double> values;

    void add(float v)
    {
        if (std::isfinite(v))
            values.push_back(static_cast<double>(v));
    }
    [[nodiscard]] double mean() const
    {
        if (values.empty())
            return std::numeric_limits<double>::quiet_NaN();
        double s = 0.0;
        for (double v : values)
            s += v;
        return s / static_cast<double>(values.size());
    }
    [[nodiscard]] double p95() const
    {
        if (values.empty())
            return std::numeric_limits<double>::quiet_NaN();
        std::vector<double> sorted = values;
        std::sort(sorted.begin(), sorted.end());
        return percentile100(sorted, 95.0);
    }
};

/// 必填/可选层尺寸与格式守卫。
bool checkOptionalSize(const cv::Mat& layer, const cv::Size& size, int wantType, const char* name)
{
    if (layer.empty())
        return false;
    if (layer.size() != size || layer.type() != wantType)
        throw std::invalid_argument(std::string("material_mask: 层 ") + name + " 尺寸或类型不符");
    return true;
}

void requireMaskShape(const cv::Mat& mask)
{
    if (mask.empty() || mask.type() != CV_8UC1)
        shapeFail("mask 必须是非空 CV_8UC1");
}

/// G-buffer 累加器：`pixels` 在 mask 上数，其余只在 albedo.a>0 的 G-buffer 像素上数。
struct GbufAccum {
    int64_t pixels = 0;
    int64_t gbufPixels = 0;
    int64_t albedoCount = 0;
    double r = 0.0, g = 0.0, b = 0.0;
    double metal = 0.0, rough = 0.0;
    double roughMin = 1.0, roughMax = 0.0;
};

void addGbufPixel(const uint8_t* maskRow, int x, const cv::Vec4b* albedoRow,
    const cv::Vec4b* mrRow, GbufAccum& acc)
{
    if (maskRow[x] == 0u)
        return;
    ++acc.pixels;
    if (albedoRow == nullptr)
        return;
    const cv::Vec4b& a = albedoRow[x];
    if (a[3] == 0)
        return;
    ++acc.gbufPixels;
    // 原始 payload 内存序 = R,G,B,A；albedo 先 sRGB 解码再做线性平均。
    acc.r += srgbDecode(static_cast<double>(a[0]) / 255.0);
    acc.g += srgbDecode(static_cast<double>(a[1]) / 255.0);
    acc.b += srgbDecode(static_cast<double>(a[2]) / 255.0);
    ++acc.albedoCount;
    if (mrRow == nullptr)
        return;
    const cv::Vec4b& m = mrRow[x];
    acc.metal += static_cast<double>(m[0]) / 255.0;  // .r = metallic
    const double rv = static_cast<double>(m[1]) / 255.0;  // .g = roughness
    acc.rough += rv;
    acc.roughMin = std::min(acc.roughMin, rv);
    acc.roughMax = std::max(acc.roughMax, rv);
}

void accumulateGbuf(const cv::Mat& mask, const cv::Mat& albedo, const cv::Mat& mr,
    MaterialMaskStats& out)
{
    GbufAccum acc;
    for (int y = 0; y < mask.rows; ++y) {
        const auto* mp = mask.ptr<const uint8_t>(y);
        const auto* al = albedo.empty() ? nullptr : albedo.ptr<const cv::Vec4b>(y);
        const auto* mrRow = mr.empty() ? nullptr : mr.ptr<const cv::Vec4b>(y);
        for (int x = 0; x < mask.cols; ++x)
            addGbufPixel(mp, x, al, mrRow, acc);
    }
    out.pixels = acc.pixels;
    out.gbufPixels = acc.gbufPixels;
    out.gbufFraction = out.pixels > 0
        ? static_cast<double>(out.gbufPixels) / static_cast<double>(out.pixels) : 0.0;
    if (acc.albedoCount > 0) {
        out.albedoR = acc.r / static_cast<double>(acc.albedoCount);
        out.albedoG = acc.g / static_cast<double>(acc.albedoCount);
        out.albedoB = acc.b / static_cast<double>(acc.albedoCount);
    }
    if (acc.albedoCount > 0 && !mr.empty()) {
        out.metallicMean = acc.metal / static_cast<double>(acc.albedoCount);
        out.roughnessMean = acc.rough / static_cast<double>(acc.albedoCount);
        out.roughnessMin = acc.roughMin;
        out.roughnessMax = acc.roughMax;
    }
}

/// 可选 luma 层在 mask 上统计（gbufOnly = 只收 albedo.a>0 的像素）。
void accumulateLuma(const cv::Mat& mask, const cv::Mat& luma, const cv::Mat& albedo,
    bool gbufOnly, LumaAcc& acc)
{
    for (int y = 0; y < mask.rows; ++y) {
        const auto* mp = mask.ptr<const uint8_t>(y);
        const auto* lp = luma.ptr<const float>(y);
        const auto* al = albedo.empty() ? nullptr : albedo.ptr<const cv::Vec4b>(y);
        for (int x = 0; x < mask.cols; ++x) {
            if (mp[x] == 0u)
                continue;
            if (gbufOnly && (al == nullptr || al[x][3] == 0))
                continue;
            acc.add(lp[x]);
        }
    }
}

/// pairedLumaDiff 的单行累加。
void accumulatePairRow(const uint8_t* mp, const float* ap, const float* bp, int cols,
    double eps, PairedDiff& out, double& sum)
{
    for (int x = 0; x < cols; ++x) {
        if (mp[x] == 0u)
            continue;
        if (!std::isfinite(ap[x]) || !std::isfinite(bp[x]))
            continue;
        ++out.pixels;
        const double d = std::fabs(static_cast<double>(ap[x]) - static_cast<double>(bp[x]));
        sum += d;
        if (d > eps)
            ++out.changed;
    }
}

}  // namespace

std::string MaterialSelector::label() const
{
    if (!material.empty() && !hideGroup.empty())
        return material + "+" + hideGroup;
    if (!material.empty())
        return material;
    if (!hideGroup.empty())
        return "group:" + hideGroup;
    return "all";
}

cv::Mat selectorMask(const cv::Mat& ids, const std::vector<GlbPrim>& prims,
    const MaterialSelector& selector)
{
    if (ids.type() != CV_32SC1 || ids.empty())
        throw std::invalid_argument("material_mask: ids 必须是非空 CV_32SC1");
    if (selector.material.empty() && selector.hideGroup.empty())
        throw std::invalid_argument("material_mask: selector 至少给 material 或 hideGroup 之一");
    cv::Mat mask = cv::Mat::zeros(ids.size(), CV_8UC1);
    for (int r = 0; r < ids.rows; ++r) {
        const auto* ip = ids.ptr<int32_t>(r);
        auto* mp = mask.ptr<uint8_t>(r);
        for (int c = 0; c < ids.cols; ++c) {
            const int32_t oid = ip[c];
            if (!oidInRange(oid, prims.size()))
                continue;
            if (selectorMatches(prims[oidSlot(oid)], selector))
                mp[c] = 255u;
        }
    }
    return mask;
}

MaterialMaskStats summarizeMask(const cv::Mat& mask, const MaterialLayerViews& layers)
{
    requireMaskShape(mask);
    const cv::Size size = mask.size();
    const bool hasAlbedo = checkOptionalSize(layers.albedoRgba8, size, CV_8UC4, "albedo");
    const bool hasMr = checkOptionalSize(layers.metalRoughRgba8, size, CV_8UC4, "metalrough");
    const bool hasEmissive = checkOptionalSize(layers.emissiveLuma, size, CV_32FC1, "emissive");
    const bool hasScene = checkOptionalSize(layers.sceneLuma, size, CV_32FC1, "scene");
    if (!hasAlbedo)
        shapeFail("gbuffer_albedo 是必填层（G-buffer 存在判据与 albedo 均值都靠它）");
    MaterialMaskStats out;
    accumulateGbuf(mask, layers.albedoRgba8, hasMr ? layers.metalRoughRgba8 : cv::Mat(), out);
    if (hasEmissive) {
        LumaAcc acc;
        accumulateLuma(mask, layers.emissiveLuma, layers.albedoRgba8, true, acc);
        out.emissiveMean = acc.mean();
        out.emissiveP95 = acc.p95();
    }
    if (hasScene) {
        LumaAcc acc;
        accumulateLuma(mask, layers.sceneLuma, layers.albedoRgba8, false, acc);
        out.sceneMean = acc.mean();
        out.sceneP95 = acc.p95();
    }
    return out;
}

PairedDiff pairedLumaDiff(const cv::Mat& a, const cv::Mat& b, const cv::Mat& mask, double eps)
{
    requireMaskShape(mask);
    if (a.size() != mask.size() || b.size() != mask.size() || a.type() != CV_32FC1
        || b.type() != CV_32FC1)
        shapeFail("pairedLumaDiff 输入须为同尺寸 CV_32FC1 + CV_8UC1 mask");
    PairedDiff out;
    double sum = 0.0;
    for (int y = 0; y < mask.rows; ++y)
        accumulatePairRow(mask.ptr<const uint8_t>(y), a.ptr<const float>(y),
            b.ptr<const float>(y), mask.cols, eps, out, sum);
    out.changedFraction = out.pixels > 0
        ? static_cast<double>(out.changed) / static_cast<double>(out.pixels) : 0.0;
    out.meanAbsDiff = out.pixels > 0 ? sum / static_cast<double>(out.pixels)
                                     : std::numeric_limits<double>::quiet_NaN();
    return out;
}

cv::Mat unionMask(const std::vector<cv::Mat>& masks)
{
    if (masks.empty())
        return {};
    const cv::Mat& first = masks.front();
    requireMaskShape(first);
    cv::Mat out = cv::Mat::zeros(first.size(), CV_8UC1);
    for (const auto& m : masks) {
        if (m.size() != first.size() || m.type() != CV_8UC1)
            shapeFail("unionMask 输入须为同尺寸 CV_8UC1");
        cv::bitwise_or(out, m, out);
    }
    return out;
}

}  // namespace Knodax::imgqa
