#include "firefly_metric.h"
#include "firefly_views.h"
#include "imgqa.h"
#include "imgqa_io.h"        // writeTextFile（JSON 落盘）
#include "regions_instrument.h"  // FrameManifest / readFrameManifest

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

using nlohmann::json;

json jsonNum(double v)
{
    return std::isfinite(v) ? json(v) : json(nullptr);
}

std::string textNum(double v, int prec = 3)
{
    if (!std::isfinite(v))
        return "n/a";
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.*f", prec, v);
    return buf;
}

void printReport(const FireflyReport& r, const FireflyParams& p, const std::string& dir,
    const std::string& image, const FrameManifest& man)
{
    std::printf("\n── firefly｜dir=%s（frame %lld）｜luma=%s ──\n", dir.c_str(),
        static_cast<long long>(man.frame), image.empty() ? "scene_hdr" : image.c_str());
    std::printf("  口径：窗口=%dx%d  对比>%.1f×局部中位  luma>%.3f  同表面(n·n≥%.2f, "
                "共面≤%.1f%%距离, 支持≥%d)  光滑域 rough≤%.2f  facing n·v≥%.2f\n",
        2 * p.windowRadius + 1, 2 * p.windowRadius + 1, p.contrastRatio, p.minLuma,
        p.sameNormalDot, p.samePlaneFrac * 100.0, p.minSupport, p.ssrRoughCutoff,
        p.facingNoV);
    std::printf("  %-16s %10s %10s %12s %12s %12s %12s\n", "材质格(G-buffer)", "facing_px",
        "face_ff", "grazing_px", "grazing_ff", "peak_contrast", "peak_luma");
    for (int c = 0; c < static_cast<int>(FireflyMaterialClass::Count); ++c) {
        const auto cls = static_cast<FireflyMaterialClass>(c);
        const FireflyBin& f = r.bins[static_cast<size_t>(c) * 2u];
        const FireflyBin& g = r.bins[static_cast<size_t>(c) * 2u + 1u];
        double pc = f.peakContrast, pl = f.peakLuma;
        if (std::isfinite(g.peakContrast) && (!std::isfinite(pc) || g.peakContrast > pc))
            pc = g.peakContrast;
        if (std::isfinite(g.peakLuma) && (!std::isfinite(pl) || g.peakLuma > pl))
            pl = g.peakLuma;
        std::printf("  %-16s %10lld %10lld %12lld %12lld %12s %12s\n",
            fireflyMaterialClassName(cls), static_cast<long long>(f.pixels),
            static_cast<long long>(f.fireflyPixels), static_cast<long long>(g.pixels),
            static_cast<long long>(g.fireflyPixels), textNum(pc, 2).c_str(),
            textNum(pl, 4).c_str());
    }
    std::printf("  合计火点像素 = %lld，簇 = %zu，峰值对比 = %s，峰值 luma = %s\n",
        static_cast<long long>(r.fireflyPixels), r.clusters.size(),
        textNum(r.peakContrast, 2).c_str(), textNum(r.peakLuma, 4).c_str());
    const size_t top = std::min<size_t>(r.clusters.size(), 8u);
    for (size_t i = 0; i < top; ++i) {
        const FireflyCluster& c = r.clusters[i];
        std::printf("    #%zu 像素=%lld bbox=[%d,%d]-[%d,%d] peak=(%d,%d) 对比=%s luma=%s "
                    "metal=%.2f rough=%.2f noV=%.2f f0=%.3f\n",
            i + 1, static_cast<long long>(c.pixels), c.bboxX0, c.bboxY0, c.bboxX1, c.bboxY1,
            c.peakX, c.peakY, textNum(c.peakContrast, 2).c_str(),
            textNum(c.peakLuma, 4).c_str(), c.meanMetal, c.meanRough, c.meanNoV, c.meanF0);
    }
}

json reportJson(const FireflyReport& r, const FireflyParams& p, const std::string& dir,
    const std::string& image, const FrameManifest& man)
{
    json bins = json::array();
    for (int c = 0; c < static_cast<int>(FireflyMaterialClass::Count); ++c)
        for (int facing = 0; facing < 2; ++facing) {
            const FireflyBin& b = r.bins[static_cast<size_t>(c) * 2u
                + static_cast<size_t>(facing)];
            bins.push_back({{"class", fireflyMaterialClassName(static_cast<FireflyMaterialClass>(c))},
                {"normal", facing == 0 ? "facing" : "grazing"}, {"pixels", b.pixels},
                {"firefly_pixels", b.fireflyPixels},
                {"peak_contrast", jsonNum(b.peakContrast)}, {"peak_luma", jsonNum(b.peakLuma)}});
        }
    json clusters = json::array();
    for (const auto& c : r.clusters)
        clusters.push_back({{"pixels", c.pixels},
            {"bbox", {c.bboxX0, c.bboxY0, c.bboxX1, c.bboxY1}},
            {"peak", {c.peakX, c.peakY}}, {"peak_contrast", jsonNum(c.peakContrast)},
            {"peak_luma", jsonNum(c.peakLuma)}, {"mean_metal", jsonNum(c.meanMetal)},
            {"mean_rough", jsonNum(c.meanRough)}, {"mean_noV", jsonNum(c.meanNoV)},
            {"mean_f0", jsonNum(c.meanF0)}});
    return json{
        {"version", 1}, {"kind", "firefly"}, {"dir", dir}, {"image", image},
        {"frame", man.frame},
        {"params", {{"window_radius", p.windowRadius}, {"contrast_ratio", p.contrastRatio},
            {"min_luma", p.minLuma}, {"same_normal_dot", p.sameNormalDot},
            {"same_plane_frac", p.samePlaneFrac}, {"min_support", p.minSupport},
            {"ssr_rough_cutoff", p.ssrRoughCutoff}, {"facing_noV", p.facingNoV}}},
        {"total", {{"firefly_pixels", r.fireflyPixels}, {"clusters", r.clusters.size()},
            {"peak_contrast", jsonNum(r.peakContrast)}, {"peak_luma", jsonNum(r.peakLuma)}}},
        {"bins", bins}, {"cluster_list", clusters}};
}

}  // namespace

int cmdFirefly(const std::string& dir, const std::string& imagePath, const std::string& jsonPath)
{
    if (dir.empty())
        throw UsageError("firefly: 必填 --dir <readback 帧目录>");
    const FrameManifest man = readFrameManifest(dir);
    const FireflyViews views = buildFireflyViews(dir, man, imagePath);
    const FireflyParams params;
    const FireflyReport report = computeFirefly(views, params);
    printReport(report, params, dir, imagePath, man);
    if (!jsonPath.empty()) {
        const json doc = reportJson(report, params, dir, imagePath, man);
        writeTextFile(jsonPath, doc.dump(2) + "\n", "firefly: 写 JSON 失败: ");
        std::printf("  JSON: %s\n", jsonPath.c_str());
    }
    return 0;
}

}  // namespace Knodax::imgqa
