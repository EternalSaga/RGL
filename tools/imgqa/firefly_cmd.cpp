//
// firefly_cmd.cpp —— `imgqa firefly`：读一帧 `/readback` 目录的 G-buffer + 线性 luma
// （交付 PNG 或 `scene_hdr`），跑 `firefly_metric.h` 的火点指标并按材质启发式分格打表。
//
// 为什么输入是「readback 目录 + 可选 PNG」而不是引擎内采集：火点归因是**离线量具**
// （先同帧采 G-buffer 与交付图，再复跑不同档），不把阈值/切片逻辑塞进引擎或临时脚本。
// 本文件只做 IO/解码/打印，算子本体全部在 `firefly_metric.{h,cpp}`（selftest 直接打）。
//
// 退出码：0 = 出了读数（report-only，不设画质判决线）；2 = 用法；3 = 读盘/缺层/格式/尺寸不符。
#include "firefly_metric.h"
#include "grid_sample.h"     // octDecode（G-buffer 法线）
#include "half_bits.h"       // halfBitsToFloat（emissive.a = MaterialClass tag）
#include "imgqa.h"
#include "imgqa_io.h"        // writeTextFile（JSON 落盘）
#include "raw_view.h"        // rawViewLuma（scene_hdr / gbuffer_emissive）
#include "regions_instrument.h"  // FrameManifest / readFrameManifest / loadFrameLayer

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

namespace RGL::imgqa {
namespace {

using nlohmann::json;

/// 8-bit RGBA raw 层 → CV_8UC4 原始字节（行紧凑 top-down）。格式不符 = 抛。
cv::Mat decodeRgba8(const ReadbackLayer& layer, const char* wantFormat)
{
    if (layer.formatTag != wantFormat || layer.bytesPerPixel != 4u)
        throw std::runtime_error("firefly: 附件 `" + layer.name + "` 需要 " + wantFormat
            + "（4B/px），收到 " + layer.formatTag + " / " + std::to_string(layer.bytesPerPixel)
            + "B");
    cv::Mat out(static_cast<int>(layer.height), static_cast<int>(layer.width), CV_8UC4);
    const size_t rowBytes = static_cast<size_t>(layer.width) * 4u;
    for (uint32_t y = 0; y < layer.height; ++y)
        std::memcpy(out.ptr<uint8_t>(static_cast<int>(y)),
            layer.payload.data() + static_cast<size_t>(y) * rowBytes, rowBytes);
    return out;
}

/// PNG（BGR）→ 线性域 Rec.709 luma；与 `material_check_cmd.cpp::pngLinearLuma` 同口径
/// （交付 PNG 是 sRGB 编码，先逐通道解码再取亮度，不能直接拿字节当线性量）。
cv::Mat pngLinearLuma(const std::string& path)
{
    const cv::Mat bgr = readPngBgr(path);
    cv::Mat out(bgr.size(), CV_32FC1);
    for (int y = 0; y < bgr.rows; ++y) {
        const auto* src = bgr.ptr<const uint8_t>(y);
        auto* dst = out.ptr<float>(y);
        for (int x = 0; x < bgr.cols; ++x) {
            const double b = srgbDecode(src[x * 3u + 0u] / 255.0);
            const double g = srgbDecode(src[x * 3u + 1u] / 255.0);
            const double r = srgbDecode(src[x * 3u + 2u] / 255.0);
            dst[x] = static_cast<float>(0.2126 * r + 0.7152 * g + 0.0722 * b);
        }
    }
    return out;
}

void requireSize(const ReadbackLayer& l, const cv::Size& size, const char* name)
{
    if (static_cast<int>(l.width) != size.width || static_cast<int>(l.height) != size.height)
        throw std::runtime_error("firefly: 附件 `" + std::string(name) + "` 尺寸 "
            + std::to_string(l.width) + "x" + std::to_string(l.height) + " 与主图 "
            + std::to_string(size.width) + "x" + std::to_string(size.height) + " 不一致");
}

/// 五件套原始层（格式/尺寸已在 loadFiveLayers 里校验完）。
struct FiveLayers {
    ReadbackLayer albedo, metalRough, normal, position, emissive;
    cv::Mat albedoRgba, mrRgba;
};

/// 读五件套并校验格式/尺寸（格式名不做隐式转换：拿 sRGB 当 unorm 读会悄悄改数）。
FiveLayers loadFiveLayers(const std::string& dir, const FrameManifest& man)
{
    for (const char* need : {"gbuffer_albedo", "gbuffer_metalrough", "gbuffer_normal",
             "gbuffer_position", "gbuffer_emissive"}) {
        if (man.indexOf(need) < 0)
            throw std::runtime_error("firefly: 帧目录缺 `" + std::string(need)
                + "`——采集时请把 gbuffer_albedo/gbuffer_metalrough/gbuffer_normal/"
                  "gbuffer_position/gbuffer_emissive 加进 attachments");
    }
    FiveLayers f;
    f.albedo = loadFrameLayer(dir, man, "gbuffer_albedo");
    f.metalRough = loadFrameLayer(dir, man, "gbuffer_metalrough");
    f.normal = loadFrameLayer(dir, man, "gbuffer_normal");
    f.position = loadFrameLayer(dir, man, "gbuffer_position");
    f.emissive = loadFrameLayer(dir, man, "gbuffer_emissive");
    f.albedoRgba = decodeRgba8(f.albedo, "rgba8_srgb");
    f.mrRgba = decodeRgba8(f.metalRough, "rgba8_unorm");
    requireSize(f.metalRough, f.albedoRgba.size(), "gbuffer_metalrough");
    if (f.normal.formatTag != "rg16_snorm" || f.normal.bytesPerPixel != 4u)
        throw std::runtime_error("firefly: gbuffer_normal 需要 rg16_snorm（4B/px）");
    if (f.position.formatTag != "rgba32_sfloat" || f.position.bytesPerPixel != 16u)
        throw std::runtime_error("firefly: gbuffer_position 需要 rgba32_sfloat（16B/px）");
    if (f.emissive.formatTag != "rgba16_sfloat" || f.emissive.bytesPerPixel != 8u)
        throw std::runtime_error("firefly: gbuffer_emissive 需要 rgba16_sfloat（8B/px）");
    requireSize(f.normal, f.albedoRgba.size(), "gbuffer_normal");
    requireSize(f.position, f.albedoRgba.size(), "gbuffer_position");
    requireSize(f.emissive, f.albedoRgba.size(), "gbuffer_emissive");
    return f;
}

/// 解码 albedo（sRGB→线性）+ valid + metalrough 两个 8-bit 通道。
void decodeAlbedoMetalRough(const FiveLayers& f, FireflyViews& v)
{
    const cv::Size size = f.albedoRgba.size();
    for (int y = 0; y < size.height; ++y) {
        const auto* a = f.albedoRgba.ptr<const cv::Vec4b>(y);
        const auto* mr = f.mrRgba.ptr<const cv::Vec4b>(y);
        auto* rgb = v.albedoRgb.ptr<cv::Vec3f>(y);
        auto* valid = v.valid.ptr<uint8_t>(y);
        auto* metal = v.metal.ptr<float>(y);
        auto* rough = v.rough.ptr<float>(y);
        for (int x = 0; x < size.width; ++x) {
            const cv::Vec4b& px = a[x];
            valid[x] = px[3] > 0 ? 1u : 0u;
            rgb[x] = cv::Vec3f(static_cast<float>(srgbDecode(px[0] / 255.0)),
                static_cast<float>(srgbDecode(px[1] / 255.0)),
                static_cast<float>(srgbDecode(px[2] / 255.0)));
            metal[x] = mr[x][0] / 255.0f;
            rough[x] = mr[x][1] / 255.0f;
        }
    }
}

/// 解码 normal（oct snorm）+ position（+renderOrigin）+ emissive.a（MaterialClass tag）。
void decodeNormalPositionClass(const FiveLayers& f, const FrameManifest& man,
    FireflyViews& v)
{
    const cv::Size size = f.albedoRgba.size();
    for (int y = 0; y < size.height; ++y) {
        const auto* nrm = f.normal.payload.data() + static_cast<size_t>(y) * size.width * 4u;
        const auto* pos = f.position.payload.data() + static_cast<size_t>(y) * size.width * 16u;
        const auto* em = f.emissive.payload.data() + static_cast<size_t>(y) * size.width * 8u;
        auto* normal = v.normal.ptr<cv::Vec3f>(y);
        auto* world = v.worldPos.ptr<cv::Vec3f>(y);
        auto* cls = v.materialClass.ptr<uint8_t>(y);
        for (int x = 0; x < size.width; ++x) {
            int16_t nx = 0, ny = 0;
            std::memcpy(&nx, nrm + x * 4, 2);
            std::memcpy(&ny, nrm + x * 4 + 2, 2);
            double d[3];
            octDecode(nx, ny, d);
            normal[x] = cv::Vec3f(static_cast<float>(d[0]), static_cast<float>(d[1]),
                static_cast<float>(d[2]));
            float raw[3];
            std::memcpy(raw, pos + x * 16, 12);
            world[x] = cv::Vec3f(raw[0] + static_cast<float>(man.renderOrigin[0]),
                raw[1] + static_cast<float>(man.renderOrigin[1]),
                raw[2] + static_cast<float>(man.renderOrigin[2]));
            uint16_t tagBits = 0;
            std::memcpy(&tagBits, em + x * 8 + 6, 2);
            const float tag = halfBitsToFloat(tagBits);
            cls[x] = static_cast<uint8_t>(std::isfinite(tag)
                ? std::clamp(static_cast<int>(tag + 0.5f), 0, 3) : 0);
        }
    }
}

/// luma：`--image` 交付 PNG 优先；否则目录内 scene_hdr。尺寸必须与 G-buffer 一致。
cv::Mat decodeLuma(const std::string& dir, const FrameManifest& man,
    const std::string& imagePath, const cv::Size& size)
{
    cv::Mat luma = imagePath.empty() ? cv::Mat() : pngLinearLuma(imagePath);
    if (luma.empty()) {
        if (man.indexOf("scene_hdr") < 0)
            throw std::runtime_error("firefly: 没有 --image，帧目录里也没有 scene_hdr"
                "（补采 scene_hdr 或给 --image <交付 PNG>）");
        luma = rawViewLuma(loadFrameLayer(dir, man, "scene_hdr"));
    }
    if (luma.size() != size)
        throw std::runtime_error("firefly: luma 图尺寸 " + std::to_string(luma.cols) + "x"
            + std::to_string(luma.rows) + " 与 G-buffer " + std::to_string(size.width) + "x"
            + std::to_string(size.height) + " 不一致（不同帧/不同渲染尺寸）");
    return luma;
}

/// 解码 G-buffer 五件套 + luma → `FireflyViews`。
FireflyViews buildViews(const std::string& dir, const FrameManifest& man,
    const std::string& imagePath)
{
    const FiveLayers f = loadFiveLayers(dir, man);
    const cv::Size size = f.albedoRgba.size();
    FireflyViews v;
    v.luma = decodeLuma(dir, man, imagePath, size);
    v.albedoRgb = cv::Mat(size, CV_32FC3);
    v.valid = cv::Mat(size, CV_8UC1);
    v.metal = cv::Mat(size, CV_32FC1);
    v.rough = cv::Mat(size, CV_32FC1);
    v.normal = cv::Mat(size, CV_32FC3);
    v.worldPos = cv::Mat(size, CV_32FC3);
    v.materialClass = cv::Mat(size, CV_8UC1);
    v.emissiveLuma = rawViewLuma(f.emissive);
    if (v.emissiveLuma.empty() || v.emissiveLuma.size() != size)
        throw std::runtime_error("firefly: gbuffer_emissive 解码失败");
    decodeAlbedoMetalRough(f, v);
    decodeNormalPositionClass(f, man, v);
    for (int i = 0; i < 3; ++i)
        v.camPos[i] = man.cameraPosition[static_cast<size_t>(i)];
    return v;
}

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
    const FireflyViews views = buildViews(dir, man, imagePath);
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

}  // namespace RGL::imgqa
