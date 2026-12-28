#pragma once
//
// transparent_gi_metric.h — `transparent-gi` 的**度量口径层**（红度算子 + 区域均值）。
//
// 缝同 `shadow_cutout_metric.h`（「口径 vs 仪器」）：本层只吃已算好的 sRGB 图 / 区域
// 多边形，不认识引擎、不读 manifest。只有本层被 `imgqa selftest` 用闭式输入直接测
// （不启引擎、毫秒级，`just tools-check` 覆盖得到）。
//
// ## 红度为什么是 R/(R+G+B)（而不是亮度/色度）
//
// 判据要区分「透明板的漫反射来自 GI（红块弹射）」与「来自 IBL（中性天穹）」。亮度会被
// 曝光与 ACES 吃掉（同一个材质换个曝光就变），而**色相在合成之后仍然可辨**：红色弹射
// 把 R 抬得远高于 G+B，中性天穹三通道接近。`redness = R / max(R+G+B, ε)` 只用同一像素
// 的三个通道，曝光/tonemap 的单调压缩在比值里大部分相消，且两区用同一个算子。
//
// ## 变异红线（哪个变异让我红——全部由 `selftest_transparent_gi.cpp` 钉死）
//   · 把 R 读成 B（OpenCV 的 BGR 序）→ 50% 红 + 50% 白 的闭式锚点从 0.5 变 0（或 0.25），红。
//   · 分母写成 max(R, G, B) / 或只加 G+B → 闭式锚点 0.5 偏离。
//   · 不钳 eps：全黑像素 0/0 = NaN，区域均值被污染成 NaN。
//   · 区域均值改用外接盒面积 → 斜四边形/小区域的读数被域外像素稀释（多边形算子与
//     shadow-cutout **共用同一份** `cutoutRegionMean`，不在这边抄第二份）。
//
#include "imgqa.h"

#include <opencv2/core.hpp>

#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 单像素红度：`r / max(r+g+b, ε)`。入参是 **sRGB 字节域**的 0..255 浮点值
/// （与图像算子逐像素同式；selftest 用 50% 红 + 50% 白 的闭式锚点直接打它）。
[[nodiscard]] double transparentGiRednessRgb(double r, double g, double b);

/// 整图红度场：输入 **CV_8UC3 BGR**（readPngBgr 的输出），返回 CV_64FC1。
/// 通道序必须按 BGR 读：R = ch[2]。读错通道的失败形态见头注。
[[nodiscard]] cv::Mat transparentGiRedness(const cv::Mat& bgr);

/**
 * 区域均值 = 多边形内全部像素的场值之和 / 多边形内像素数。分母**不是**外接盒面积。
 * 多边形算子**复用** `shadow_cutout_metric` 的那一份（点-多边形 + 像素中心栅格化）：
 * 「同一件事只有一份实现」——本仪器只新增了红度这个**量**，没有新增多边形语义。
 * 区域内 0 像素 / 场类型不符 = 抛（0/0 的「没有信号」是假绿）。
 */
[[nodiscard]] double transparentGiRegionMean(const cv::Mat& field,
    const std::vector<cv::Point2d>& poly);

}  // namespace Knodax::imgqa
