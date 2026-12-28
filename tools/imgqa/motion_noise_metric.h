#pragma once
//
// motion_noise_metric.h —— 动态噪点指标（G-buffer 材质启发式分格 × 同相位回访时域残差）。
//
// 口径：相机按帧号做周期 P（默认 16，TAA 抖动周期）的快速往返推拉；同一相位 k 的第
// cycle 帧机位/抖动相位完全相同（G-buffer 逐像素对齐）。逐像素取各 cycle 的线性 luma
// `L_0..L_{C-1}`（交付真值帧 sRGB 解码后的 Rec.709 亮度），`swing = max(L) − min(L)` =
// 该像素在动态过程中的时域噪声摆幅。**越大越坏**（无量纲绝对刻度 = 线性 luma 摆幅）。
// 按 G-buffer 材质启发式（与 `firefly` 同一份 7 材质格 × facing/grazing）分格，回答
// 「噪点落在什么材质/朝向上」；可选 `focusBox` 额外聚合一世界空间盒（如中央水井）。
//
// 为什么不用单帧空间高频：材质纹理（砖缝/木纹）本身就是高频，分不开；同相位跨 cycle 的
// 差把静态几何/纹理/光照全部消掉，只剩时域随机采样（ReSTIR DI / TAA 历史）残差。
//
#include <array>
#include <cstdint>
#include <limits>
#include <vector>

#include <opencv2/core.hpp>

#include "firefly_metric.h"

namespace Knodax::imgqa {

/// 一个世界空间矩形盒（G-buffer worldPos 含 renderOrigin；`mn`/`mx` 世界坐标）。
struct MotionNoiseFocusBox {
    bool enabled = false;
    std::array<double, 3> mn{};
    std::array<double, 3> mx{};
};

/// 一个相位（同一机位/抖动相位）的输入：C 张同相位回访帧的线性 luma + 该相位 G-buffer。
struct MotionNoisePhase {
    std::vector<cv::Mat> lumas;  ///< CV_32FC1，尺寸一致，长度 ≥ 2
    FireflyViews views;          ///< 只用 albedo/metal/rough/normal/worldPos/valid/materialClass
};

/// 一支汇总读数（全为 NaN = 没有像素/无定义，不拿 0 冒充）。
struct MotionNoiseStats {
    int64_t pixels = 0;
    double lumaMean = std::numeric_limits<double>::quiet_NaN();
    double swingMean = std::numeric_limits<double>::quiet_NaN();
    double swingP50 = std::numeric_limits<double>::quiet_NaN();
    double swingP95 = std::numeric_limits<double>::quiet_NaN();
    double swingP99 = std::numeric_limits<double>::quiet_NaN();
    double swingMax = std::numeric_limits<double>::quiet_NaN();
    double relP95 = std::numeric_limits<double>::quiet_NaN();  ///< swing / max(median, eps) 的 p95
};

struct MotionNoiseReport {
    /// bins[class * 2 + (facing ? 0 : 1)]，与 firefly 同一分格/顺序。
    std::array<MotionNoiseStats,
        static_cast<size_t>(FireflyMaterialClass::Count) * 2>
        bins{};
    MotionNoiseStats total;  ///< 全部有效 G-buffer 像素（含 focus）
    MotionNoiseStats focus;  ///< focusBox 内像素（未启用 = 0 像素全 NaN）
    int64_t totalValidPixels = 0;
};

/// 计算动态噪点读数。输入尺寸/类型/周期数不符或 camPos 非有限 = 抛 invalid_argument。
[[nodiscard]] MotionNoiseReport computeMotionNoise(const std::vector<MotionNoisePhase>& phases,
    const MotionNoiseFocusBox& focus = {}, const FireflyParams& params = {});

}  // namespace Knodax::imgqa
