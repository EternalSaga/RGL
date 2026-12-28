#ifndef KDX_IMGQA_GI_AB_ARTIFACT_H
#define KDX_IMGQA_GI_AB_ARTIFACT_H
// gi_ab_artifact.h —— 2AFC 的**交付物层**：差异度量、并排图、答案键、README（无引擎）。
//
// ## 这条缝
// 本层坏在「图拼错 / 键写错 / 差异算错」，`gi_ab.cpp` 坏在「四趟采集的编排与判据口径」，
// `gi_ab_capture.cpp` 坏在「跑不成 / 注入没生效」。三者红了排查路径不重叠（同
// `readback_metric` / `readback` 那条缝）。本层的三个算子都不碰引擎 ⟹ selftest 直接打。
//
// ## 配对图的两条硬约束（都是 2AFC 成立的前提，不是审美）
//  · **两侧完全对等**：同一尺寸、同一条缝居中、**图上没有任何标记/文字/水印**。任何一侧
//    多一个像素的边距，被试就会学到「有边的那边是 X」——那就不叫盲选了。
//  · **答案键与图同源**：`key.json` 里的 `left` 必须就是这张 `pair_XX.png` 的左半。
//    所以键的写入与图的写出在**同一次循环**里完成（分两处写 = 中间任何一次改动的错位
//    都不会让任何东西变红，而人答的是图、算分吃的是键）。
//
// ## 差异统计为什么是「字节域」
// 交付给人眼的是 8-bit sRGB 字节，「看不看得出」就在这张图上发生。线性域的相对误差是
// `gi-gt` 那台仪器的口径（它要的是物理量），2AFC 要的是**可辨性**，两者刻意不同：
// 这里 1 LSB 就是 1 LSB，不乘任何权重。
#include <opencv2/core.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 一对图的字节域差异统计（两侧尺寸/类型必须相同，见 `giAbMeasureDiff`）。
struct GiAbDiffStats {
    uint64_t diffPixels = 0;   ///< 任一通道不同的像素数
    double diffFraction = 0.0; ///< diffPixels / (W·H)
    int maxLsb = 0;            ///< 三通道 |Δ字节| 的最大值
    int width = 0;
    int height = 0;
};

/// 一对配对图的答案键条目（`key.json` 的 `pairs` 数组元素）。
struct GiAbKeyEntry {
    uint32_t pair = 0;      ///< 1 基配对号（= 文件名 pair_%02d）
    uint32_t pose = 0;      ///< 0 基机位号（= 机位表下标）
    bool gtOnLeft = false;  ///< 🔴 答案：true = 左半是 GT 臂（false = 左半是 bake）
    GiAbDiffStats diff;
};

/// 一份答案键（`key.json` 的全部）。
struct GiAbKeyFile {
    uint64_t seed = 0;
    uint32_t poseCount = 0;
    uint32_t gtLeftCount = 0;
    int sideWidth = 0;
    int sideHeight = 0;
    int seamPx = 0;
    std::vector<GiAbKeyEntry> pairs;
};

/// 逐像素差异统计（字节域）。尺寸或类型不同 = **抛**（两侧不同尺寸 = 配对本身错了，
/// 拿错位像素算差异会给出一个看起来合理的百分比）。
[[nodiscard]] GiAbDiffStats giAbMeasureDiff(const cv::Mat& bake, const cv::Mat& gt);

/// 并排：左 | `kGiAbSeamPx` 列纯黑 | 右。尺寸/类型不同 = 抛。
[[nodiscard]] cv::Mat giAbSideBySide(const cv::Mat& left, const cv::Mat& right);

/// 把答案键序列化成 `key.json` 文本（键序稳定：同一份输入必须逐字节相同，
/// 否则「重跑一次 gi-ab 什么都没变」这件事没法用 diff 检查）。
[[nodiscard]] std::string giAbKeyJson(const GiAbKeyFile& key);

/// 读回 `key.json`。形状不对 / 条数与 poseCount 不符 / 出现非法的 `left` 值 = 抛。
[[nodiscard]] GiAbKeyFile giAbReadKey(const std::string& path);

/// 给被试看的一句话说明（中文、**无暗示性文字**：不点名哪边是什么、不给画质倾向）。
[[nodiscard]] std::string giAbReadmeText();

/// 配对图与答案键的固定落盘路径（相对 `build/kdx`）。
[[nodiscard]] std::string giAbPairsDir();
[[nodiscard]] std::string giAbKeyPath();
[[nodiscard]] std::string giAbReadmePath();
/// 人作答的文件（`gi-ab-score` 的唯一输入；**工具永不写它**，写了就等于工具自己造答案）。
[[nodiscard]] std::string giAbAnswersPath();

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_AB_ARTIFACT_H
