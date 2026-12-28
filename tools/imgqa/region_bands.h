#pragma once
//
// region_bands.h —— 「区域 = 材质类 × 距离带」里**距离带**那一半的纯度量层
// （无 IO、无引擎、除 OpenCV 外无依赖；先例 = `region_metric.h` / `raw_view.h` 那条缝）。
//
// ## 这一层答什么、不谈什么
//
// 输入 = 一张**逐像素相机欧氏距离**场（`raw_view.h` 的产物）+ 一张材质标签图
// （`region_labels.cpp` 的产物）；输出 = 「这一格属于 near / mid / far 哪一档」的掩膜，
// 以及把全分辨率掩膜搬到半分辨率网格的那一步。它**不回答**：
//   · 「这一片有多少细节 / 斑驳 / 火点」——`region_metric.{h,cpp}`；
//   · 「哪些行该进表」（占比地板、行排序、below_floor 标记）——`region_table.{h,cpp}`；
//   · 「读哪个 .bin、起哪台引擎」——`regions_measure.cpp` / `regions_capture.cpp`。
// 缝的判据仍是改动原因：改「三分位怎么算 / 边界归哪档 / 降采样算不算命中」只动这里。
//
// ## 三条承重口径
//
//   1. **三分位 = 名次线性插值**（`h = q·(n−1)`，落在两样本之间时按 `v[floor]+frac·(v[floor+1]−
//      v[floor])` 插值，即 numpy 默认的 type-7）。为什么不是本仓已有的两把尺子：
//      `percentileOf` 的 `floor(q·n)` 是**名次**口径、`region_metric::pctRef` 是 Python
//      `round(q(n−1))` 的**银行家舍入**名次口径——两把都只会指到**某个样本**上，而距离带要的是
//      「把样本切成三份」。6 个像素（0.1…0.6）三种口径的读数：type-7 = **0.265 / 0.435**
//      （切出 2/2/2，正是「三分位」那句话的意思）· `floor(q·n)` = 0.2 / 0.5（切出 1/3/2）·
//      `round(q(n−1))` = 0.3 / 0.4（切出 2/1/3）。插值出来的阈值不是任何像素的距离值 ⟹
//      **它是一把新尺子**，所以自带实现而不去复用那两把（复用 = 把「切三份」偷换成「取第 k 名」）。
//   2. **边界归属 = 等于阈值算更远那一档**：`d < p33` → near · `p33 ≤ d < p67` → mid ·
//      `d ≥ p67` → far。理由：距离场的 NaN 已经在上一层被剔掉，剩下的分歧只有「正好压线」，
//      而压线必须**只归一处**（两处都算 = 同一像素进两个区域，行相加 ≠ 总像素，表自洽性失效）。
//      🔴 `d = NaN` 不属于任何档（`bandMask` 只收有限值）。
//   3. **半分辨率掩膜的命中规则 = 「2×2 格里 ≥50% 命中」**（`hits * 2 >= 格面积`）。
//      为什么不是「多数」也不是「任一」：`任一` 会把掩膜**膨胀**一圈（一个像素的边缘毛刺点亮
//      整格，而掩膜膨胀 1px 就让 region_metric 的 DCR 动 31% —— 那是 /tmp 那批一次性
//      脚本（detail.py 的 mask_sensitivity，不在仓库）的实测数，量具口径见
//      region_metric.h 同一条；`多数(>50%)` 在恰好 2/4 时会把**整整半块**踢出掩膜，
//      与「这块区域本来就是斜边切过」的物理形状不符。边界格（奇数尺寸时右下角那圈）按
//      **截断后的实际面积**算，不补零（补零 = 白送 1/2 权重）。
//
// ## 不可判的形态
//
// 距离场没有任何有限值 ⟹ `tertileCuts` 给 NaN/NaN + `samples = 0`，`bandMask` 出**空掩膜**
// （全 0）而不是「全屏都是 far」。计数 `samples` 与 `invalidPx` 如实回显（同 `region_metric`
// 的「NaN + maskPx 如实」纪律）。
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {

/// 距离带的两个切点（米）。默认 NaN = 「没算出来」，与「切点恰为 0」长得不一样。
struct BandCuts {
    double p33 = std::numeric_limits<double>::quiet_NaN();
    double p67 = std::numeric_limits<double>::quiet_NaN();
    int64_t samples = 0;        ///< 参与分位的有限样本数（0 = 不可判）
    bool overridden = false;    ///< true = 来自 `--band-thresholds`，不是本帧实算
};

/// 距离带档位。
enum class Band { Near, Mid, Far };

/// 档位名（进表与 JSON 的 `band` 字段；三枚字面量的唯一出处）。
[[nodiscard]] const char* bandName(Band band);

/// 距离带三档的固定遍历序（表行与 JSON 数组的序 = 这个序，跨臂可比）。
[[nodiscard]] const std::vector<Band>& allBands();

/**
 * 三分位切点（口径 = 文件头第 1 条：type-7 名次线性插值）。
 * @param values 有限距离样本（**本函数自己排序副本**，入参不动）
 * @return 样本数 0 → 两个 NaN；1 → 两个切点同为该样本（该样本本身落 far，见 `bandOfDistance`）
 */
[[nodiscard]] BandCuts tertileCuts(const std::vector<double>& values);

/// 单个距离值归哪档（口径 = 文件头第 2 条：等于阈值算更远那档）。
[[nodiscard]] Band bandOfDistance(double distance, const BandCuts& cuts);

/// 距离场 → 某一档的 `CV_8UC1` 掩膜（255 = 命中；NaN 与非有限恒 0）。
/// 输入必须是 `CV_32FC1`（`raw_view.h` 的产物），否则抛。
[[nodiscard]] cv::Mat bandMask(const cv::Mat& distField, const BandCuts& cuts, Band band);

/// 全分辨率掩膜 → 半分辨率（2×2 格）掩膜，命中规则 = 文件头第 3 条。
/// 输入 `CV_8UC1`（非零 = 命中），输出同类型（**255** = 命中）；奇数尺寸时右下角按截断面积算。
[[nodiscard]] cv::Mat downsampleMaskHalf(const cv::Mat& mask);

/// 标签图（`CV_16UC1`）里等于 `id` 且 `band` 命中的交集掩膜（255 = 命中）。
/// 尺寸不符 = 抛（把另一幅的掩膜混进来 = 整表错位，宁可不出数）。
[[nodiscard]] cv::Mat regionBandMask(
    const cv::Mat& labels, uint16_t id, const cv::Mat& band);

/// 掩膜的像素包围盒（`x,y,w,h`）；空掩膜 → `cv::Rect()`（与 `RegionLegend::bbox` 同约定）。
[[nodiscard]] cv::Rect maskBBox(const cv::Mat& mask);

/**
 * `--band-thresholds a,b` 的解析（纯函数 ⟹ 能在闭式自检里钉住，不让它只在真机跑挂了才现形）。
 * 合法 = 两个有限数且 `a < b`，返回 `overridden = true` 的切点；
 * @return 空 optional = 非法（文案进 `why`），调用侧据此**拒跑**而不是回落实算。
 */
[[nodiscard]] std::optional<BandCuts> parseBandThresholds(const std::string& text, std::string& why);

}  // namespace Knodax::imgqa
