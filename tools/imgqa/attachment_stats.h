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
//   · 中位数 = **真中位**（`imgqa.h::medianSorted`：奇数取中间，偶数取两中间的平均）；
//   · 分位数下标 = floor((n-1)·p)（n>=1），与 imgqa 既有 percentile 口径一致；
//     ⚠ 因此 `medX/medY/medMag` 与 `p10Mag/p90Mag` **不是同一套名次约定**（偶数样本上 p50
//     分位比真中位低半个序），历史读数不可互相换算，也不要"顺手统一"成一套。
//   · 非有限速度一律剔除（与 velocity shader 的非有限兜底同语义），不进任何分子/分母。
//   · hits==0 → 三个中位数/分位数写 NaN（「没量到」不能写 0，0 会被读成「速度为 0」）。

#include <cstdint>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {

struct AttachmentStats {
    uint64_t maskPx = 0;   ///< 掩膜内像素数（不管有效位）
    uint64_t validPx = 0;  ///< 掩膜内且有效且有限的像素数（真正参与统计的样本数）
    double medX = 0.0;     ///< 速度 x 的真中位（`medianSorted`，px）
    double medY = 0.0;     ///< 速度 y 的真中位（`medianSorted`，px）
    double medMag = 0.0;   ///< |v| 的真中位（`medianSorted`，px）
    double p10Mag = 0.0;   ///< |v| 的 p10（分位，`percentileFraction` 口径 **0..1**，非中位）
    double p90Mag = 0.0;   ///< |v| 的 p90（同上）
};

/// 下标 = floor((n-1)·p)，`p` 是 **0..1** 分数（不是 0..100 百分数）；空集给出 NaN（由调用方
/// 计数守卫，不在这里悄悄给 0）。
/// ⚠ 与 `imgqa.h::percentile100`（`p` 是 **0..100**）刻意不同名：此前两枚同名重载只靠样本容器
/// 类型（`vector<float>` vs `vector<double>`）区分，传错容器不报错、只静默换刻度（债-221）。
/// 名字分开后，本文件的样本容器仍是 `float`（不为了少一次转换改 `double`）：`percentile100`
/// 只吃 `vector<double>`，改类型会静默改选另一个接口的旧形态从编译期就不可能再发生。
[[nodiscard]] double percentileFraction(const std::vector<float>& sorted, double p);

/// 掩膜内速度统计。vel 必须 CV_32FC4、mask 必须 8UC1、尺寸相同；否则抛 std::invalid_argument。
[[nodiscard]] AttachmentStats computeAttachmentStats(const cv::Mat& vel, const cv::Mat& mask);

}  // namespace Knodax::imgqa
