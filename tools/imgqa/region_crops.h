#pragma once
//
// region_crops.h —— 「**把某个区域画给人看**」这一族呈现口径的纯算子
// （无 IO、无引擎、除 OpenCV 外无依赖；先例 = `region_bands.h` / `region_metric.h` 那条缝）。
//
// ## 这条缝在哪（判据 = 改动原因，不是「哪个文件有空位」）
//
// 量完一块区域的 DCR / 滞后 / 火点之后，最后一步是**出图**，让人眼（和多模态模型）核对「指标说的
// 和看见的是不是同一件事」。这一步有三件事是口径、不是装饰，而且**静态腿与动态腿迟早都要用**：
//
//   1. **窗口**：同一区域在不同臂、不同行上必须裁**同一个窗口**，否则「这张比那张干净」这句话
//      里没有可比性（两张图压根不是同一块屏幕）。窗口 = 该区域掩膜的包围盒**外扩 `kCropPadPx`**
//      并夹到画面内 —— 外扩是为了让读者看见「这块区域的边界外面是什么」，夹到画面内是因为越界的
//      矩形在 OpenCV 上是越界访问（不是补黑）。
//   2. **掩膜要画进图里**：区域内保持原亮度，区域外**压暗到 `kCropOutsideFactor`**。
//      🔴 **不描边界线**：描一条 1 px 的线正好压在掩膜边界上，而要看的就是边界两侧各那一两像素
//      （糊没糊、有没有接缝、滞后看不看得见）。压暗是**逐通道乘法**，不动掩膜形状。
//   3. **放大 = 2× 最近邻**（`kCropScale`）：插值会把「糊」的一部分变成看图的人自己造出来的。
//      `kCropScale` 的唯一出处在本头 —— 静态腿 `regions_measure.cpp` 也吃它（改这里 = 两条腿
//      一起改，这是刻意的：两张表并排看时，同一区域必须同一个倍数）。
//
// ## 与静态腿 `writeCrop` 的关系（一处不同，写清楚）
//
// 静态腿那张裁剪图**没有掩膜、没有外扩**（历史形状：先出图，后来才要求「这块是区域」）。本层是
// 「掩膜 + 固定窗 + 压暗」那一版的唯一实现，动态腿用它（`regions_motion_crops.cpp`）。以后要把
// 静态那批也统一成同一形态，处置 = 让 `regions_measure.cpp::writeCrop` 调本层，**不是**在静态腿
// 再抄一份压暗与开窗。
//
// ## 不可判的形态
//
// 空掩膜 → **抛**（没有掩膜就画不出「这块是区域」，压暗整幅 = 一张全灰图冒充判据图）；
// 系数不在 `[0,1]` → 抛（`>1` 是把区域外**提亮**，那是另一种图）；窗口外扩后与画面无交集 → 抛。
//
// 本层只到「一张图该长什么样」。「**该出哪几行**」是判据（图名单要进 JSON，必须可复现），
// 住在 `region_motion.h::selectMotionCropRows`；「读哪张 PNG、落到哪」住在 `regions_motion_crops.cpp`。
#include <cstdint>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "region_bands.h"  // Band（图名与窗口都按「材质类 × 距离带」那一行走，与表同一套 id）

namespace RGL::imgqa {

/// 裁剪图放大倍数（**静态腿与动态腿共用这一枚**，理由见文件头第 3 条）。
inline constexpr int kCropScale = 2;
/// 窗口外扩（像素）。
inline constexpr int kCropPadPx = 8;
/// 区域外的压暗系数（0.25 = 只留 25% 亮度）。
inline constexpr double kCropOutsideFactor = 0.25;
/**
 * `|出场 − 进场|` 那张图的**声明满量程**（线性辐亮度）。为什么必须声明而不是「自动拉伸」：
 * 逐图自适应 = 每张图自己一把尺子，两张图的亮暗就没法比，而这两张图的存在意义就是比。
 * 取 0.02 = 本批实测最脏区域（湿面）的往返残差量级，于是「铺满灰阶」≈「达到湿面那一档」；
 * `×10` 那张把满量程除 10（= 把差放大 10 倍显示），用来看 faint 结构。**两张都写进清单**
 * （`fullScaleLinear`），读图的人据此知道亮度值对应多少线性量。
 */
inline constexpr double kLagDiffFullScaleLinear = 0.02;
/// `×10` 那张的系数（满量程 ÷ 10）。
inline constexpr double kLagDiffAmplify = 10.0;

/// 区域掩膜的包围盒 → 固定窗口：外扩 `kCropPadPx` 后夹到 `frame` 内（只夹一次）。
/// `mask` 必须是非空 `CV_8UC1`（非零 = 区域内），否则抛；空掩膜也抛（见文件头）。
[[nodiscard]] cv::Rect cropWindow(const cv::Mat& mask, const cv::Size& frame);

/// 区域内原样、区域外按 `outsideFactor` 压暗（逐通道乘法，8-bit 饱和取整）。
/// `mask` 必须非空 `CV_8UC1`（非零 = 区域内）且与 `bgr` 同尺寸，否则抛。
/// 🔴 不描边、不画框（理由见文件头第 2 条）。
[[nodiscard]] cv::Mat dimOutsideMask(const cv::Mat& bgr, const cv::Mat& mask, double outsideFactor);

/// `kCropScale`× 最近邻放大。
[[nodiscard]] cv::Mat upscaleNearest(const cv::Mat& src);

/**
 * `|a − b|`（线性域，两图同尺寸同类型 CV_32FC1；输出 CV_32FC1）。
 * 🔴 滞后是**两个位姿相同、帧号不同的 .bin** 之差，单帧图里根本不存在这个东西 ⟹ 想要肉眼能查
 * 「历史没跟上」，就必须出这张差值图。不许拿 PNG 相减（`/shotburst` 与 `/readback` 是两套映射，
 * 实跑那个差值 = 68 LSB，而同位姿往返残差只有 0.12 LSB）。
 */
[[nodiscard]] cv::Mat absDiffLinear(const cv::Mat& a, const cv::Mat& b);

/// 线性差值图 → `CV_8UC1` 灰度：`byte = round(255 · clamp(v / fullScale, 0, 1))`（**固定**满量程，
/// 理由见 `kLagDiffFullScaleLinear`）。`fullScale ≤ 0` 或非有限 = 抛。
[[nodiscard]] cv::Mat grayFromLinear(const cv::Mat& src, double fullScale);

/// 掩膜内的全部有限样本（行优先序；喂给 `rtgiSummarize` 出 mean/p50/p99/max，**不在本层另写
/// 一份描述统计**）。空掩膜 = 全屏。
[[nodiscard]] std::vector<double> maskedFiniteValues(const cv::Mat& src, const cv::Mat& mask);

/// 一张裁剪图的事实（进结果 JSON 的 `crops` 段：「同区域同窗」的唯一证据 = `window`，不是文件名）。
struct MotionCropFile {
    std::string file;          ///< 文件名（不含目录）
    int slot = -1;             ///< dolly 行的采集序（= `rows.json` 的 `slot`，也是图名里的 dollyNN）
    uint16_t regionId = 0;     ///< 区域 id（与表同一套图例）
    std::string region;        ///< 区域名
    Band band = Band::Near;
    cv::Rect window {};        ///< **原图**上的窗口（未放大；同一区域跨臂跨行必须逐位相同）
    int64_t sourceFrame = -1;  ///< 这一行 `.bin` / 可视化 PNG 的落帧（同一帧，实况回显）
    double distM = 0.0;        ///< 这一行的位移（世界单位）
    int poseIndex = 0;         ///< 阶梯档位
    bool outLeg = false;       ///< 出场腿？（`slot 0` 与 `档位相同` 的两条腿差的就是历史）
};

/// 动态图名：`<arm>_<cam>_dolly<slot>_<region>_<band>_x2.png`（slot 零填充两位 = 与行目录同名）。
[[nodiscard]] std::string motionCropName(
    const std::string& arm, const std::string& cam, int slot, const std::string& region,
    const char* bandText);

/**
 * 滞后差值图名：`<arm>_<cam>_lagdiff_<region>_<band>_x2.png`，`×10` 那张是
 * `<arm>_<cam>_lagdiff_x10_<region>_<band>_x2.png`。
 * 🔴 名字里**不带 slot** 是刻意的：这一张属于「位姿对」而不是某一行，写一个行号会被读成
 * 「这是那一行的图」。位姿对的两个 slot 进清单 JSON（`inSlot` / `outSlot` + 各自落帧）。
 */
[[nodiscard]] std::string motionLagDiffName(const std::string& arm, const std::string& cam,
    const std::string& region, const char* bandText, bool amplified);

/**
 * `--crop-rows 0,16,24` → `{0,16,24}`（**升序去重**，全部 ≥ 0）。与 `parseFrameList` 的区别就是
 * 允许 0：slot 0 = 阶梯的起点档，正是要看的那一张。
 * 空串 = 返回空且 `why` 留空（= 「不裁剪」这个合法状态，调用侧据此跳过出图）；
 * 非法（空段 / 非数字 / 负号）= 返回空并写 `why`，调用侧据此**拒跑**而不是回落默认。
 */
[[nodiscard]] std::vector<int> parseCropSlots(const std::string& text, std::string& why);

}  // namespace RGL::imgqa
