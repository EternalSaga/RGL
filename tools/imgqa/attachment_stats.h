#pragma once
//
// attachment_stats.{h,cpp} —— 「一张浮点附件 + 一张掩膜图 → 掩膜内速度中位/分位」的纯度量层。
//
// 拆的判据（inputs/outputs 类型）：本层只吃两张**已在内存里的同尺寸网格**（速度 = CV_32FC4，
// 掩膜 = 8UC1），输出一行统计；不读盘、不解析 raw 容器、不碰引擎。读盘与 half 解码由
// `attachment_stats.cpp` 的 CLI 命令做（复用 `half_bits.{h,cpp}` 的 halfBitsToFloat），调用/自检在
// `selftest_velocity.cpp`。失效形态不同轴：这里错了 = 分位数口径错；那里错了 = 读错文件/
// 解错半精度位模式。
//
// 口径（判据文档 = docs/在飞帧_plan.md §4.1）：
//   · 掩膜像素 = mask(y,x) != 0；速度 R/G = prev−cur 渲染像素；B = 有效位（>=0.5 才计入）；
//   · 分位数下标 = floor((n-1)·p)（n>=1），与 imgqa 既有 percentile 口径一致；
//   · 非有限速度一律剔除（与 velocity shader 的非有限兜底同语义），不进任何分子/分母。
//   · hits==0 → 三个中位数/分位数写 NaN（「没量到」不能写 0，0 会被读成「速度为 0」）。

#include <cstdint>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {

struct AttachmentStats {
    uint64_t maskPx = 0;   ///< 掩膜内像素数（不管有效位）
    uint64_t validPx = 0;  ///< 掩膜内且有效且有限的像素数（真正参与统计的样本数）
    double medX = 0.0;     ///< 速度 x 的中位数（px）
    double medY = 0.0;     ///< 速度 y 的中位数（px）
    double medMag = 0.0;   ///< |v| 的中位数（px）
    double p10Mag = 0.0;   ///< |v| 的 p10
    double p90Mag = 0.0;   ///< |v| 的 p90
};

/// 下标 = floor((n-1)·p)；空集给出 NaN（由调用方计数守卫，不在这里悄悄给 0）。
[[nodiscard]] double percentile100(const std::vector<float>& sorted, double p);

/// 掩膜内速度统计。vel 必须 CV_32FC4、mask 必须 8UC1、尺寸相同；否则抛 std::invalid_argument。
[[nodiscard]] AttachmentStats computeAttachmentStats(const cv::Mat& vel, const cv::Mat& mask);

}  // namespace RGL::imgqa
