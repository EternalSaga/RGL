#pragma once
//
// raw_view.h —— `/readback` 的 raw 容器 → **数值视图**（IEEE half 解码 / 线性域 Rec.709 luma /
// 逐像素相机欧氏距离）。纯度量层：不读盘、不解析文件头、不碰引擎、除 OpenCV 外无依赖。
//
// ## 这条缝在哪（判据 = 输入输出类型 + 改动原因，不是「哪个文件有空位」）
//
// `readback.{h,cpp}` 负责的是「这三份文件来自同一帧、PNG 只是原字节的投影」（J1–J4，容器
// 契约与投影对账）；`region_metric.{h,cpp}` 负责「给一张已有网格上的亮度图 + 一个几何掩膜，
// 出三个数」。中间缺的正是**两者都不吃也不产**的那一步：把 `rgba16_sfloat` 的 2 字节 payload
// 变成能进 OpenCV 的单通道浮点图，以及把 `rgba32_sfloat` 的位置变成「这个像素离相机多远」。
// 两种写法此前都在 /tmp 的 Python 里（`p0_raw/analyze.py` 的 `load_bin`、`p2_detail/detail.py`
// 的 `load_position`），每批重写一份 = skill `rgl-diag` 点名的病。
//
// 缝成立的判据在这里说清：**改动原因不同轴**。改「half 的位怎么解 / luma 用哪套权重 / 距离加
// 不加渲染原点」只动这里；改「跑哪台引擎、点哪几枚附件、产物落哪」只动 `regions_capture.cpp`；
// 改「带通半径 / 分位刻度」只动 `region_metric.cpp`。三族 diff 互不淹没。
//
// ## 三条承重口径
//
//   1. **half 解码是工具侧独立第二实现**（与 `capture_sink_pixel.cppm::convRgba16Half` 的
//      编码侧、与 `struct.unpack('<e')` 的 Python 侧**同式不同源**）：NaN 保持 NaN、
//      ±Inf 保持 ±Inf、次正规按 `2^-14 · m/1024` 精确还原、最大有限值 = 65504。
//      🔴 **不许**「顺手」写成 saturate-to-zero 或丢掉次正规分支：`rtgi_fixed` 的稀疏噪声
//      与暗区反弹的真实量级就在次正规与 `2^-14` 附近（`1.0f/16384` 是闭式锚），一旦被吞成 0，
//      「这一片本来就没有反弹」与「反弹小到量不出来」在表里长得一样。
//   2. **luma = 线性辐亮度域的 Rec.709**（`0.2126 R + 0.7152 G + 0.0722 B`，与 `image.cpp`
//      的 `prepareLinear` / `analytic.cpp` 的 `observedLuma` 同一套权重同一条域），
//      **不做**任何色彩/编码转换、不假设值在 [0,1]——`region_metric` 的火点阈值 1/2/4/16
//      就是线性域的数。
//   3. **距离 = 欧氏，且先把渲染相对坐标搬回绝对层**：
//      `p_abs = pos_rel + manifest.renderOrigin`，`d = |p_abs − manifest.camera.position|`。
//      加 `renderOrigin` 这一步不是可选项：`raw_image.cppm` 的附件名单注释写明「position 需 +
//      RenderOrigin.position 才是绝对坐标」，既有消费方（`gi_gt_metric.cpp::giGtReadPixel`、
//      `ao_gt.cpp`）也都是「读三通道 → 加原点 → 判有限」这一条顺序。
//      ⚠ 交付配置开着 `coordinate.rebase`（渲染原点每帧 snap 到纹素粒度）⟹ 相机与原点几乎同值，
//      漏加原点只把**所有**距离平移同一个常量，表里看起来仍然像「近中远三档」——这条漏错不响，
//      所以「加原点」本身在本层而不是在调用方。
//
// ## 不可判的形态 = NaN + 计数如实，绝不给 0 当读数
//
// `rawViewDistanceField` 遇非有限位置 → 该格 `dist = NaN` 且 `invalidPx` +1（与
// `region_metric` 的「NaN + maskPx 如实」同一条纪律：0 会被下游读成「这个像素离相机 0 米」）。
#include <cstdint>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "readback.h"  // ReadbackLayer（已解析的容器，本层只吃它的 payload，不再解析头）

namespace RGL::imgqa {

/// IEEE binary16 → float（**工具侧独立第二实现**，口径见文件头第 1 条）。
/// 位模式 = 符号 1 | 指数 5（偏置 15）| 尾数 10；`e==31` 是 Inf/NaN；`e==0` 走次正规。
[[nodiscard]] float halfBitsToFloat(uint16_t bits);

/// 一个 rgba16_sfloat 层 → 单通道 `CV_32FC1` 线性域 Rec.709 luma（口径见文件头第 2 条）。
/// 附件格式不符 = **抛**并点名格式（把 `ao` 当 `rtgi_diffuse_full` 读是最省事的错法）。
/// 非有限颜色分量**原样进 luma**（NaN 传染 → 该格 NaN），由 `rawViewCountNonFinite` 单独计数：
/// 「这张图到底有多少非有限」本身就是判据要报的事，`region_metric::fireflyMetric` 也各数各的。
[[nodiscard]] cv::Mat rawViewLuma(const ReadbackLayer& layer);

/// 掩膜内的 luma 均值（**不含**非有限格：它们既不进分子也不进分母）。
/// `mask` 空 = 全屏；尺寸不符 = 抛。`hits == 0` → NaN（不是 0）。
[[nodiscard]] double rawViewMeanLuma(const cv::Mat& luma, const cv::Mat& mask);

/// 逐像素相机距离场（`CV_32FC1`，行紧凑，与附件同尺寸）。口径见文件头第 3 条。
/// `camPos` = manifest 的 `camera.position`（**绝对层**）；`renderOrigin` = manifest 的
/// `renderOrigin`（三元数组）。格式不符 = 抛。
/// @param invalid 出参：非有限位置的像素数（= 该格距离为 NaN 的格数）
[[nodiscard]] cv::Mat rawViewDistanceField(const ReadbackLayer& position,
    const std::array<double, 3>& camPos, const std::array<double, 3>& renderOrigin,
    int64_t& invalid);

/// 距离场里**有效**（有限）的距离值，按**行优先顺序**（不排序：三分位自己排序，
/// 而这里的顺序是「第几个像素」的证据，留给调用方点名）。
[[nodiscard]] std::vector<double> rawViewFiniteDistances(const cv::Mat& distField);

/// 数非有限格（给「这张附件有没有 NaN」那一条回显用；与 `fireflyMetric.nonFinite` 同定义）。
[[nodiscard]] int64_t rawViewCountNonFinite(const cv::Mat& luma);

}  // namespace RGL::imgqa
