#pragma once
//
// firefly_views.h —— `/readback` 帧目录 → `FireflyViews` 的唯一装载层。
//
// 被 `firefly`（单帧火点）与 `motion-noise`（动态 G-buffer 分格噪点）共用：两份各抄一遍
// G-buffer 解码 = 同一像素在两个指标里被解成不同的法线/材质，而两个数看起来仍然可比。
//
#include <string>

#include <opencv2/core.hpp>

#include "firefly_metric.h"
#include "regions_instrument.h"  // FrameManifest（调用侧已读出）

namespace Knodax::imgqa {

/// 交付 PNG（sRGB，BGR 读入）→ 线性域 Rec.709 luma（CV_32FC1）。
[[nodiscard]] cv::Mat pngLinearLuma(const std::string& path);

/// 读 G-buffer 五件套（albedo / metalrough / normal / position / emissive）→ FireflyViews。
/// 不读 luma（`luma` 留空；`firefly` 再自己填，`motion-noise` 直接用交付帧序列）。
[[nodiscard]] FireflyViews loadSurfaceViews(const std::string& dir, const FrameManifest& man);

/// `firefly` 的完整视图：loadSurfaceViews + luma（`imagePath` 交付 PNG 优先，否则 scene_hdr）。
[[nodiscard]] FireflyViews buildFireflyViews(const std::string& dir, const FrameManifest& man,
    const std::string& imagePath);

}  // namespace Knodax::imgqa
