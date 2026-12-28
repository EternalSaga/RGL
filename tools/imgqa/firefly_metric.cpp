//
// firefly_metric.cpp —— `firefly_metric.h` 的纯实现（不读盘、不启引擎、不认具体材质名）。
//
// 算法顺序 = ① 分格计数 ② 候选判式（同表面中位背景 + 局部对比）③ 8 邻接连通域
// ④ 丢弃一像素宽细线后回填各格的火点计数/峰值。口径与变异红线全部住在 .h 头注。
#include "firefly_metric.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

[[noreturn]] void badInput(const std::string& why)
{
    throw std::invalid_argument("firefly_metric: " + why);
}

void requireMat(const cv::Mat& m, int type, const char* name, cv::Size size, bool exactSize)
{
    if (m.empty() || m.type() != type)
        badInput(std::string(name) + " 为空或类型不符（需要 " + std::to_string(type)
            + "，收到 " + std::to_string(m.type()) + "）");
    if (exactSize && m.size() != size)
        badInput(std::string(name) + " 尺寸与 luma 不一致");
}

void validateViews(const FireflyViews& v)
{
    requireMat(v.luma, CV_32FC1, "luma", {}, false);
    const cv::Size s = v.luma.size();
    requireMat(v.albedoRgb, CV_32FC3, "albedoRgb", s, true);
    requireMat(v.metal, CV_32FC1, "metal", s, true);
    requireMat(v.rough, CV_32FC1, "rough", s, true);
    requireMat(v.normal, CV_32FC3, "normal", s, true);
    requireMat(v.worldPos, CV_32FC3, "worldPos", s, true);
    requireMat(v.emissiveLuma, CV_32FC1, "emissiveLuma", s, true);
    requireMat(v.valid, CV_8UC1, "valid", s, true);
    requireMat(v.materialClass, CV_8UC1, "materialClass", s, true);
    for (double c : v.camPos)
        if (!std::isfinite(c))
            badInput("camPos 含非有限值（相机位置不是距离/朝向的合法锚点）");
}

inline void updateMax(double& slot, double v)
{
    if (!std::isfinite(slot) || v > slot)
        slot = v;
}

/// 像素法线/世界点/视线距离的轻量快照（同表面判式与分类共用）。
struct PixelGeom {
    double n[3] = {kNaN, kNaN, kNaN};
    double p[3] = {0.0, 0.0, 0.0};
    double dist = 0.0;
    double noV = 0.0;
    bool ok = false;
};

/// 读法线归一化 + 世界点 + 相机视线 n·v；零长度/非有限 = ok=false。
PixelGeom pixelGeom(const FireflyViews& v, int y, int x)
{
    PixelGeom g;
    const cv::Vec3f n = v.normal.ptr<const cv::Vec3f>(y)[x];
    const cv::Vec3f p = v.worldPos.ptr<const cv::Vec3f>(y)[x];
    const double nl = std::sqrt(double(n[0]) * n[0] + double(n[1]) * n[1] + double(n[2]) * n[2]);
    const double vx = v.camPos[0] - p[0], vy = v.camPos[1] - p[1], vz = v.camPos[2] - p[2];
    g.dist = std::sqrt(vx * vx + vy * vy + vz * vz);
    if (!(nl > 1e-12) || !(g.dist > 1e-9))
        return g;
    g.n[0] = n[0] / nl;
    g.n[1] = n[1] / nl;
    g.n[2] = n[2] / nl;
    g.p[0] = p[0];
    g.p[1] = p[1];
    g.p[2] = p[2];
    g.noV = std::clamp((g.n[0] * vx + g.n[1] * vy + g.n[2] * vz) / g.dist, 0.0, 1.0);
    g.ok = std::isfinite(g.n[0]) && std::isfinite(g.p[0]) && std::isfinite(g.noV);
    return g;
}

/// 材质类 tag → 材质格（PBR 再按 GGX 启发式分金属档 × 粗糙度档）。
[[nodiscard]] FireflyMaterialClass classify(uint8_t materialClass, double metal, double rough,
    const FireflyParams& p)
{
    if (materialClass == 1u)
        return FireflyMaterialClass::Vegetation;
    if (materialClass == 2u)
        return FireflyMaterialClass::Light;
    if (materialClass == 3u)
        return FireflyMaterialClass::Unlit;
    const bool glossy = rough <= p.ssrRoughCutoff;
    const bool isMetal = metal >= 0.5;
    if (glossy)
        return isMetal ? FireflyMaterialClass::GgxMetal : FireflyMaterialClass::GgxDielectric;
    return isMetal ? FireflyMaterialClass::MatteMetal : FireflyMaterialClass::MatteDielectric;
}

/// 候选域 = PBR 的 GGX 光滑域（roughness ≤ cutoff，即 SSR 可作用的材质域）；
/// matte 行只作分母对照，不进火点判定（本机位实测 matte 上的高对比块是石墙纹理亮面）。
bool isGgxDomain(FireflyMaterialClass c)
{
    return c == FireflyMaterialClass::GgxMetal || c == FireflyMaterialClass::GgxDielectric;
}

/// 邻域像素与中心是否「同表面」：材质类 + 金属档 + 法线同向 + 共面（沿中心法线）。
bool sameSurface(const FireflyViews& v, const FireflyParams& p, int x, int y,
    uint8_t materialClass, double metal, const PixelGeom& c)
{
    if (!v.valid.ptr<const uint8_t>(y)[x]
        || v.materialClass.ptr<const uint8_t>(y)[x] != materialClass)
        return false;
    if ((v.metal.ptr<const float>(y)[x] >= 0.5f) != (metal >= 0.5))
        return false;
    const PixelGeom g = pixelGeom(v, y, x);
    if (!g.ok)
        return false;
    const double nd = g.n[0] * c.n[0] + g.n[1] * c.n[1] + g.n[2] * c.n[2];
    if (nd < p.sameNormalDot)
        return false;
    const double plane = (g.p[0] - c.p[0]) * c.n[0] + (g.p[1] - c.p[1]) * c.n[1]
        + (g.p[2] - c.p[2]) * c.n[2];
    return std::fabs(plane) <= p.samePlaneFrac * c.dist + 1e-5;
}

/// 局部同表面邻域的 luma 中位；支持数不足 = false（不出数）。
bool backgroundMedian(const FireflyViews& v, const FireflyParams& p, int cx, int cy,
    uint8_t materialClass, double metal, const PixelGeom& c, float& median)
{
    std::vector<float> samples;
    samples.reserve(static_cast<size_t>(2 * p.windowRadius + 1)
        * static_cast<size_t>(2 * p.windowRadius + 1));
    const int y0 = std::max(0, cy - p.windowRadius);
    const int y1 = std::min(v.luma.rows - 1, cy + p.windowRadius);
    const int x0 = std::max(0, cx - p.windowRadius);
    const int x1 = std::min(v.luma.cols - 1, cx + p.windowRadius);
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            if ((x == cx && y == cy)
                || !sameSurface(v, p, x, y, materialClass, metal, c))
                continue;
            const float l = v.luma.ptr<const float>(y)[x];
            if (std::isfinite(l))
                samples.push_back(l);
        }
    if (static_cast<int>(samples.size()) < p.minSupport)
        return false;
    const auto mid = samples.begin() + static_cast<ptrdiff_t>(samples.size() / 2);
    std::nth_element(samples.begin(), mid, samples.end());
    median = *mid;
    return true;
}

/// 一像素是否需要进候选掩膜；是则写出 contrast（≤1 为不候选）。
bool evaluateCandidate(const FireflyViews& v, const FireflyParams& p, int x, int y,
    FireflyMaterialClass cls, double metal, const PixelGeom& g, double& contrast)
{
    const bool pbr = isGgxDomain(cls);
    const float luma = v.luma.ptr<const float>(y)[x];
    const float em = v.emissiveLuma.ptr<const float>(y)[x];
    const bool emissive = std::isfinite(em) && em > 0.0f;
    if (!pbr || emissive || !g.ok || !std::isfinite(luma) || luma <= p.minLuma)
        return false;
    float bg = 0.0f;
    if (!backgroundMedian(v, p, x, y, v.materialClass.ptr<const uint8_t>(y)[x], metal, g, bg))
        return false;
    const double threshold = p.contrastRatio * std::max(0.0, double(bg));
    if (!(double(luma) > threshold))
        return false;
    contrast = double(luma) / std::max(double(bg), 1e-9);
    return true;
}

void measureCandidates(const FireflyViews& v, const FireflyParams& p, cv::Mat& mask,
    cv::Mat& contrastMap)
{
    mask = cv::Mat::zeros(v.luma.rows, v.luma.cols, CV_8UC1);
    contrastMap = cv::Mat::zeros(v.luma.rows, v.luma.cols, CV_32FC1);
    for (int y = 0; y < v.luma.rows; ++y) {
        const uint8_t* valid = v.valid.ptr<const uint8_t>(y);
        const uint8_t* mc = v.materialClass.ptr<const uint8_t>(y);
        const float* metalRow = v.metal.ptr<const float>(y);
        const float* roughRow = v.rough.ptr<const float>(y);
        uint8_t* outMask = mask.ptr<uint8_t>(y);
        float* outContrast = contrastMap.ptr<float>(y);
        for (int x = 0; x < v.luma.cols; ++x) {
            if (!valid[x])
                continue;
            const double metal = std::isfinite(metalRow[x]) ? metalRow[x] : 0.0;
            const double rough = std::isfinite(roughRow[x]) ? roughRow[x] : 1.0;
            const FireflyMaterialClass cls = classify(mc[x], metal, rough, p);
            const PixelGeom g = pixelGeom(v, y, x);
            double contrast = 0.0;
            if (!evaluateCandidate(v, p, x, y, cls, metal, g, contrast))
                continue;
            outMask[x] = 1u;
            outContrast[x] = static_cast<float>(contrast);
        }
    }
}

/// 8 邻域连通域的邻格入栈（不入已访/越界/非候选）。
void pushClusterNeighbors(const cv::Mat& mask, cv::Mat& seen, int y, int x,
    std::vector<int>& stack)
{
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0)
                continue;
            const int ny = y + dy, nx = x + dx;
            if (ny < 0 || ny >= mask.rows || nx < 0 || nx >= mask.cols)
                continue;
            if (!mask.ptr<const uint8_t>(ny)[nx] || seen.ptr<uint8_t>(ny)[nx])
                continue;
            seen.ptr<uint8_t>(ny)[nx] = 1u;
            stack.push_back(ny * mask.cols + nx);
        }
}

/// 从种子出发抽一个 8 邻接连通域；`keepPixel` 用于最后丢弃细线簇后重写掩膜。
FireflyCluster growCluster(const FireflyViews& v, const cv::Mat& mask, const cv::Mat& contrast,
    cv::Mat& seen, int seedY, int seedX, std::vector<int>& pixels)
{
    FireflyCluster c;
    c.bboxX0 = c.bboxX1 = seedX;
    c.bboxY0 = c.bboxY1 = seedY;
    c.peakLuma = -1.0;
    c.peakContrast = -1.0;
    double sumMetal = 0.0, sumRough = 0.0, sumNoV = 0.0, sumF0 = 0.0;
    std::vector<int> stack{seedY * mask.cols + seedX};
    seen.ptr<uint8_t>(seedY)[seedX] = 1u;
    while (!stack.empty()) {
        const int idx = stack.back();
        stack.pop_back();
        pixels.push_back(idx);
        const int y = idx / mask.cols, x = idx % mask.cols;
        ++c.pixels;
        c.bboxX0 = std::min(c.bboxX0, x);
        c.bboxY0 = std::min(c.bboxY0, y);
        c.bboxX1 = std::max(c.bboxX1, x);
        c.bboxY1 = std::max(c.bboxY1, y);
        const double luma = v.luma.ptr<const float>(y)[x];
        const double ct = contrast.ptr<const float>(y)[x];
        if (luma > c.peakLuma) {
            c.peakLuma = luma;
            c.peakContrast = ct;
            c.peakX = x;
            c.peakY = y;
        }
        const double metal = v.metal.ptr<const float>(y)[x];
        const cv::Vec3f alb = v.albedoRgb.ptr<const cv::Vec3f>(y)[x];
        sumMetal += metal;
        sumRough += v.rough.ptr<const float>(y)[x];
        sumNoV += pixelGeom(v, y, x).noV;
        const double f0r = 0.04 + (alb[0] - 0.04) * metal;
        const double f0g = 0.04 + (alb[1] - 0.04) * metal;
        const double f0b = 0.04 + (alb[2] - 0.04) * metal;
        sumF0 += 0.2126 * f0r + 0.7152 * f0g + 0.0722 * f0b;
        pushClusterNeighbors(mask, seen, y, x, stack);
    }
    const double inv = c.pixels > 0 ? 1.0 / static_cast<double>(c.pixels) : 0.0;
    c.meanMetal = sumMetal * inv;
    c.meanRough = sumRough * inv;
    c.meanNoV = sumNoV * inv;
    c.meanF0 = sumF0 * inv;
    return c;
}

/// 细长条（1px 宽 × >4px，或长宽比 >4）= 几何/贴图边线，不是孤立火点；按簇剔除并重写掩膜。
bool isThinEdgeLine(const FireflyCluster& c)
{
    const int w = c.bboxX1 - c.bboxX0 + 1;
    const int h = c.bboxY1 - c.bboxY0 + 1;
    if ((w == 1 && h > 4) || (h == 1 && w > 4))
        return true;
    return std::max(w, h) > 4 * std::min(w, h);
}

void markCluster(const std::vector<int>& pixels, int cols, cv::Mat& keep)
{
    for (const int idx : pixels)
        keep.ptr<uint8_t>(idx / cols)[idx % cols] = 1u;
}

std::vector<FireflyCluster> extractClusters(const FireflyViews& v, const cv::Mat& rawMask,
    const cv::Mat& contrast, cv::Mat& keepMask)
{
    const int W = rawMask.cols, H = rawMask.rows;
    keepMask = cv::Mat::zeros(H, W, CV_8UC1);
    cv::Mat seen = cv::Mat::zeros(H, W, CV_8UC1);
    std::vector<FireflyCluster> out;
    std::vector<int> pixels;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            if (!rawMask.ptr<const uint8_t>(y)[x] || seen.ptr<const uint8_t>(y)[x])
                continue;
            pixels.clear();
            const FireflyCluster c = growCluster(v, rawMask, contrast, seen, y, x, pixels);
            if (isThinEdgeLine(c))
                continue;
            markCluster(pixels, W, keepMask);
            out.push_back(c);
        }
    std::sort(out.begin(), out.end(), [](const FireflyCluster& a, const FireflyCluster& b) {
        if (a.pixels != b.pixels)
            return a.pixels > b.pixels;
        if (a.peakContrast != b.peakContrast)
            return a.peakContrast > b.peakContrast;
        if (a.bboxY0 != b.bboxY0)
            return a.bboxY0 < b.bboxY0;
        return a.bboxX0 < b.bboxX0;
    });
    return out;
}

/// 保留簇的像素回填到 bins（分格计数已在 `accumulateBins` 的第一遍完成）。
void classifyAllPixels(const FireflyViews& v, const FireflyParams& p, cv::Mat& binMap,
    FireflyReport& report)
{
    binMap = cv::Mat::zeros(v.luma.rows, v.luma.cols, CV_8UC1);
    for (int y = 0; y < v.luma.rows; ++y) {
        for (int x = 0; x < v.luma.cols; ++x) {
            if (!v.valid.ptr<const uint8_t>(y)[x])
                continue;
            const double metal = v.metal.ptr<const float>(y)[x];
            const double rough = v.rough.ptr<const float>(y)[x];
            const FireflyMaterialClass cls = classify(v.materialClass.ptr<const uint8_t>(y)[x],
                std::isfinite(metal) ? metal : 0.0, std::isfinite(rough) ? rough : 1.0, p);
            const bool facing = pixelGeom(v, y, x).noV >= p.facingNoV;
            const uint8_t bin = static_cast<uint8_t>(static_cast<int>(cls) * 2
                + (facing ? 0 : 1));
            binMap.ptr<uint8_t>(y)[x] = bin;
            ++report.bins[bin].pixels;
        }
    }
}

void accumulateFireflyBins(const FireflyViews& v, const cv::Mat& binMap,
    const cv::Mat& keepMask, const cv::Mat& contrast, FireflyReport& report)
{
    for (int y = 0; y < v.luma.rows; ++y) {
        const uint8_t* keep = keepMask.ptr<const uint8_t>(y);
        const uint8_t* bins = binMap.ptr<const uint8_t>(y);
        const float* luma = v.luma.ptr<const float>(y);
        const float* ct = contrast.ptr<const float>(y);
        for (int x = 0; x < v.luma.cols; ++x) {
            if (!keep[x])
                continue;
            const size_t b = bins[x];
            ++report.bins[b].fireflyPixels;
            ++report.fireflyPixels;
            updateMax(report.bins[b].peakContrast, ct[x]);
            updateMax(report.bins[b].peakLuma, luma[x]);
            updateMax(report.peakContrast, ct[x]);
            updateMax(report.peakLuma, luma[x]);
        }
    }
}

}  // namespace

FireflyMaterialClass fireflyClassOf(uint8_t materialClass, double metal, double rough,
    const FireflyParams& p)
{
    if (materialClass == 1u)
        return FireflyMaterialClass::Vegetation;
    if (materialClass == 2u)
        return FireflyMaterialClass::Light;
    if (materialClass == 3u)
        return FireflyMaterialClass::Unlit;
    const bool glossy = rough <= p.ssrRoughCutoff;
    const bool isMetal = metal >= 0.5;
    if (glossy)
        return isMetal ? FireflyMaterialClass::GgxMetal : FireflyMaterialClass::GgxDielectric;
    return isMetal ? FireflyMaterialClass::MatteMetal : FireflyMaterialClass::MatteDielectric;
}

const char* fireflyMaterialClassName(FireflyMaterialClass c)
{
    switch (c) {
    case FireflyMaterialClass::GgxMetal: return "ggx-metal";
    case FireflyMaterialClass::GgxDielectric: return "ggx-dielectric";
    case FireflyMaterialClass::MatteMetal: return "matte-metal";
    case FireflyMaterialClass::MatteDielectric: return "matte-dielectric";
    case FireflyMaterialClass::Vegetation: return "vegetation";
    case FireflyMaterialClass::Light: return "light";
    case FireflyMaterialClass::Unlit: return "unlit";
    case FireflyMaterialClass::Count: break;
    }
    return "?";
}

FireflyReport computeFirefly(const FireflyViews& views, const FireflyParams& params)
{
    validateViews(views);
    if (params.windowRadius < 1 || params.contrastRatio <= 0.0 || params.minSupport < 1)
        badInput("params 非法（windowRadius/contrastRatio/minSupport 必须为正）");
    FireflyReport report;
    cv::Mat binMap, rawMask, contrast, keepMask;
    classifyAllPixels(views, params, binMap, report);
    measureCandidates(views, params, rawMask, contrast);
    report.clusters = extractClusters(views, rawMask, contrast, keepMask);
    accumulateFireflyBins(views, binMap, keepMask, contrast, report);
    return report;
}

}  // namespace Knodax::imgqa
