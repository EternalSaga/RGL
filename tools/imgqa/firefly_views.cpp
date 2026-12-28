//
// firefly_views.cpp —— `firefly_views.h` 的实现（IO/解码；纯度量算子仍在 firefly_metric.cpp）。
//
#include "firefly_views.h"

#include "half_bits.h"  // halfBitsToFloat（emissive.a = MaterialClass tag）
#include "grid_sample.h"  // octDecode（G-buffer 法线）
#include "imgqa.h"      // readPngBgr（PNG 唯一读法）
#include "raw_view.h"   // rawViewLuma（scene_hdr / gbuffer_emissive）

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>

namespace Knodax::imgqa {
namespace {

cv::Mat decodeRgba8(const ReadbackLayer& layer, const char* wantFormat)
{
    if (layer.formatTag != wantFormat || layer.bytesPerPixel != 4u)
        throw std::runtime_error("firefly_views: 附件 `" + layer.name + "` 需要 " + wantFormat
            + "（4B/px），收到 " + layer.formatTag + " / " + std::to_string(layer.bytesPerPixel)
            + "B");
    cv::Mat out(static_cast<int>(layer.height), static_cast<int>(layer.width), CV_8UC4);
    const size_t rowBytes = static_cast<size_t>(layer.width) * 4u;
    for (uint32_t y = 0; y < layer.height; ++y)
        std::memcpy(out.ptr<uint8_t>(static_cast<int>(y)),
            layer.payload.data() + static_cast<size_t>(y) * rowBytes, rowBytes);
    return out;
}

void requireSize(const ReadbackLayer& l, const cv::Size& size, const char* name)
{
    if (static_cast<int>(l.width) != size.width || static_cast<int>(l.height) != size.height)
        throw std::runtime_error("firefly_views: 附件 `" + std::string(name) + "` 尺寸 "
            + std::to_string(l.width) + "x" + std::to_string(l.height) + " 与主图 "
            + std::to_string(size.width) + "x" + std::to_string(size.height) + " 不一致");
}

struct FiveLayers {
    ReadbackLayer albedo, metalRough, normal, position, emissive;
    cv::Mat albedoRgba, mrRgba;
};

FiveLayers loadFiveLayers(const std::string& dir, const FrameManifest& man)
{
    for (const char* need : {"gbuffer_albedo", "gbuffer_metalrough", "gbuffer_normal",
             "gbuffer_position", "gbuffer_emissive"}) {
        if (man.indexOf(need) < 0)
            throw std::runtime_error("firefly_views: 帧目录缺 `" + std::string(need)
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
        throw std::runtime_error("firefly_views: gbuffer_normal 需要 rg16_snorm（4B/px）");
    if (f.position.formatTag != "rgba32_sfloat" || f.position.bytesPerPixel != 16u)
        throw std::runtime_error("firefly_views: gbuffer_position 需要 rgba32_sfloat（16B/px）");
    if (f.emissive.formatTag != "rgba16_sfloat" || f.emissive.bytesPerPixel != 8u)
        throw std::runtime_error("firefly_views: gbuffer_emissive 需要 rgba16_sfloat（8B/px）");
    requireSize(f.normal, f.albedoRgba.size(), "gbuffer_normal");
    requireSize(f.position, f.albedoRgba.size(), "gbuffer_position");
    requireSize(f.emissive, f.albedoRgba.size(), "gbuffer_emissive");
    return f;
}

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

cv::Mat decodeSceneHdr(const std::string& dir, const FrameManifest& man, const cv::Size& size)
{
    if (man.indexOf("scene_hdr") < 0)
        throw std::runtime_error("firefly_views: 没有 --image，帧目录里也没有 scene_hdr"
            "（补采 scene_hdr 或给 --image <交付 PNG>）");
    cv::Mat luma = rawViewLuma(loadFrameLayer(dir, man, "scene_hdr"));
    if (luma.size() != size)
        throw std::runtime_error("firefly_views: scene_hdr 尺寸 "
            + std::to_string(luma.cols) + "x" + std::to_string(luma.rows) + " 与 G-buffer "
            + std::to_string(size.width) + "x" + std::to_string(size.height) + " 不一致");
    return luma;
}

}  // namespace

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

FireflyViews loadSurfaceViews(const std::string& dir, const FrameManifest& man)
{
    const FiveLayers f = loadFiveLayers(dir, man);
    const cv::Size size = f.albedoRgba.size();
    FireflyViews v;
    v.albedoRgb = cv::Mat(size, CV_32FC3);
    v.valid = cv::Mat(size, CV_8UC1);
    v.metal = cv::Mat(size, CV_32FC1);
    v.rough = cv::Mat(size, CV_32FC1);
    v.normal = cv::Mat(size, CV_32FC3);
    v.worldPos = cv::Mat(size, CV_32FC3);
    v.materialClass = cv::Mat(size, CV_8UC1);
    v.emissiveLuma = rawViewLuma(f.emissive);
    if (v.emissiveLuma.empty() || v.emissiveLuma.size() != size)
        throw std::runtime_error("firefly_views: gbuffer_emissive 解码失败");
    decodeAlbedoMetalRough(f, v);
    decodeNormalPositionClass(f, man, v);
    for (int i = 0; i < 3; ++i)
        v.camPos[i] = man.cameraPosition[static_cast<size_t>(i)];
    return v;
}

FireflyViews buildFireflyViews(const std::string& dir, const FrameManifest& man,
    const std::string& imagePath)
{
    FireflyViews v = loadSurfaceViews(dir, man);
    const cv::Size size = v.albedoRgb.size();
    if (!imagePath.empty()) {
        v.luma = pngLinearLuma(imagePath);
        if (v.luma.size() != size)
            throw std::runtime_error("firefly_views: luma 图尺寸 " + std::to_string(v.luma.cols)
                + "x" + std::to_string(v.luma.rows) + " 与 G-buffer "
                + std::to_string(size.width) + "x" + std::to_string(size.height)
                + " 不一致（不同帧/不同渲染尺寸）");
    } else {
        v.luma = decodeSceneHdr(dir, man, size);
    }
    return v;
}

}  // namespace Knodax::imgqa
