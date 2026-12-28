#pragma once
//
// shadow_cutout_metric.h — `shadow-cutout` 的**度量口径层**（多边形区域 + 覆盖度统计）。
//
// 缝同 `shadow_grain_metric.h`（「口径 vs 仪器」）：本层只吃已算好的 cov 场 / 屏幕多边形 /
// RGBA 贴图，不认识引擎、不读 manifest；`shadow_cutout.cpp`（臂表 + 采集 + 前置自检）与
// `shadow_cutout_target.cpp`（manifest 几何 + 投影）改的是另一条缝。只有本层被
// `imgqa selftest` 用闭式输入直接测（不启引擎、毫秒级，`just tools-check` 覆盖得到）。
//
// ## 口径为什么是多边形而不是矩形
// 靶的落区是水平地面上的一块 0.6×0.6 m 正方形，但相机不是正对它（俯视 + 光向偏移）
// ⟹ 投影到屏幕是**任意四边形**。按外接矩形取均值会把区域外的像素算进来（那些像素
// 通常没有影子）⟹ covMask/covOpaque 的比值被稀释。点-多边形测试是"区域来自几何"的
// 必要条件：区域由 manifest 的世界角点投影得到，屏幕矩形只是它的外接盒。
//
// ## 变异红线（哪个变异让我红——全部由 `selftest_cutout.cpp` 钉死）
//   · 点-多边形测试把边界当内部/外部搞反 → 半像素平移锚点红（正方形内缩半像素的均值
//     与整格均值可区分）；射线法漏掉"点在边的右侧"分支 → 顶点附近锚点红。
//   · `cutoutRegionMean` 的分母写成 bbox 面积（不是多边形内像素数）→ 正方形 = 1/4 锚点红。
//   · `cutoutOutsideStat` 不跳过 keepMask → "区域内有影"也被算成域外 → 域外 over 锚点红。
//   · `cutoutAlphaCoverage` 读 RGB 通道而不是 A → 黑白棋盘的 RGB 也有 0.5，矩阵对称时测
//     不出；故锚点用"RGB 全白、仅 A 棋盘"的合成图（读错通道会给 1.0）。
//
#include "imgqa.h"

#include <opencv2/core.hpp>

#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 点是否在简单多边形内（射线法，边界不算内部）。多边形按顶点序给出，平面坐标 = 像素。
[[nodiscard]] bool cutoutPointInPolygon(const std::vector<cv::Point2d>& poly, double x, double y);

/// 多边形内像素的**外接盒**（像素中心在 [x, x+1] 的整数格）；越界 / 空 = 抛。
[[nodiscard]] cv::Rect cutoutPolygonBounds(const std::vector<cv::Point2d>& poly,
    int cols, int rows);

/**
 * 多边形栅格化：像素中心落在多边形内 → 255，否则 0。返回 **CV_8UC1**，尺寸 = cols×rows。
 * 用像素中心（x+0.5, y+0.5）而不是角点：投影给的是浮点屏幕坐标，取整方向不该进判据。
 * 多边形的顶点序不限（凸/凹都吃；本靶是四边形）。
 */
[[nodiscard]] cv::Mat cutoutRasterizePolygon(const std::vector<cv::Point2d>& poly,
    int cols, int rows);

/**
 * 区域 cov 均值 = 多边形内全部像素的 cov 和 / 多边形内像素数。
 * 分母**不是**外接盒面积：外接盒会把区域外的像素算进来（见头注「为什么不是矩形」）。
 * 区域内 0 像素 / cov 类型不符 / 尺寸不符 = 抛（0/0 的「没有影」是假绿）。
 */
[[nodiscard]] double cutoutRegionMean(const cv::Mat& cov,
    const std::vector<cv::Point2d>& poly);

/// 域外统计（干净性判据的读数）：跳过 keepMask 非零的像素，其余像素里 cov 的 max 与
/// 「cov > threshold」的计数。mask 尺寸/类型不符 = 抛。
struct CutoutOutsideStat {
    double maximum = 0.0;   ///< 域外 cov 最大值（无域外像素 = 0）
    int over = 0;           ///< 域外 cov > threshold 的像素数
    int pixels = 0;         ///< 实际参与统计的域外像素数（前提：必须 > 0）
};

[[nodiscard]] CutoutOutsideStat cutoutOutsideStat(const cv::Mat& cov,
    const cv::Mat& keepMask, double threshold);

/**
 * RGBA 贴图的 alpha 覆盖率 = 「A/255 ≥ cutoff」的像素数 / 总像素数。
 * A 通道是 MASK discard 的唯一载荷（RGB 不参与 alpha-test）；读错通道的失败形态是
 * 「黑白棋盘看起来也有 0.5」——见头注的变异红线。类型必须 CV_8UC4。
 */
[[nodiscard]] double cutoutAlphaCoverage(const cv::Mat& rgba, double cutoff);

}  // namespace Knodax::imgqa
