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
// 的 `load_position`），每批重写一份 = skill `kdx-diag` 点名的病。
//
// 缝成立的判据在这里说清：**改动原因不同轴**。改「half 的位怎么解 / luma 用哪套权重 / 距离加
// 不加渲染原点」只动这里；改「跑哪台引擎、点哪几枚附件、产物落哪」只动 `regions_capture.cpp`；
// 改「带通半径 / 分位刻度」只动 `region_metric.cpp`。三族 diff 互不淹没。
//
// ## 三条承重口径
//
//   1. **half 解码走 `half_bits.{h,cpp}`**（本层不再自带一份：它与 `rawdiff_metric.cpp` 的
//      旧第二实现已合并到那一处）；口径不变，仍是**工具侧独立实现**——与
//      `capture_sink_pixel.cppm::convRgba16Half` 的编码侧、与 `struct.unpack('<e')` 的
//      Python 侧**同式不同源**：NaN 保持 NaN、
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

#include "half_bits.h"  // halfBitsToFloat（全仓唯一 half 解码；本层 include 它是为了转出去）
#include "readback.h"   // ReadbackLayer（已解析的容器，本层只吃它的 payload，不再解析头）

namespace Knodax::imgqa {

/// 一个**浮点**附件层（`rgba16_sfloat` 或 `rgba32_sfloat`）→ 单通道 `CV_32FC1` 线性域
/// Rec.709 luma（口径见文件头第 2 条）。两种格式各解自己的 payload（half 位模式 / 原生 float），
/// **权重与域完全同一条** ⟹ 同一批数在两种容器里读出来可比。
/// 🔴 2026-11-18 前这一支只吃 rgba16f，而登记表里的 `rtgi_fixed2` 是 **rgba32_sfloat**
///   （`ensureRtgiFixed2Slot` 吃 `kRtgiMomentFormat`）⟹ 那一站在表上**必然抛**，是一处
///   从没跑通过的路径（登记表当时的注释写「其余四枚全是半分辨率 rgba16f」，那句是错的）。
/// 格式不符（`r8_unorm` / `rg16_snorm` / `rg16_sfloat`）= **抛**并点名格式（把 `ao` 当
/// `rtgi_diffuse_full` 读是最省事的错法）。⚠ 但**别把这条当「读对附件」的证据**：
/// `gbuffer_position` 也是 rgba32f，真正按名字钉格式的是 `region_table` 的登记表 +
/// `requireLayerFormat`（每档声明自己的格式，读错名字当场红）。
/// 非有限颜色分量**原样进 luma**（NaN 传染 → 该格 NaN），由 `rawViewCountNonFinite` 单独计数：
/// 「这张图到底有多少非有限」本身就是判据要报的事，`region_metric::fireflyMetric` 也各数各的。
[[nodiscard]] cv::Mat rawViewLuma(const ReadbackLayer& layer);

/// 掩膜内的 luma 均值（**不含**非有限格：它们既不进分子也不进分母）。
/// `mask` 空 = 全屏；尺寸不符 = 抛。`hits == 0` → NaN（不是 0）。
[[nodiscard]] double rawViewMeanLuma(const cv::Mat& luma, const cv::Mat& mask);

/**
 * 浮附件**某一通道**的描述统计（读回通路批）。存在理由：`rtgi_hitdist` 存的是
 * 「被选中样本到接收面的**原始米制**距离」（`.x` 存值、`.gba` = 0），它不是辐亮度 ⟹
 * 区域的 DCR / 火点 / 带通那三族算子的阈值语义对它**不成立**（火点阈值 1/2/4/16 是线性
 * 辐亮度域的数，16 m 不是火点）。所以它不进阶梯登记表（不给它出假表），只走这条统计：
 * 「这一帧的命中距离有没有真的写进去、是不是常数、量级对不对」三问各对应一格读数。
 *
 * `distinct` = 去重后的 R 值个数（`0x0000` 与 `+0.0` 同值；NaN 不进集合而进 `nonFinite`）。
 * 🔴 它的用途是把「全零」与「非常数」这两条**分开**：`nonZero = 0` = 没人写这张图（附件在图里
 *   但这条臂不写它，或写点被门关掉）；`distinct = 1` 而 nonZero > 0 = 写的是常数（那是"接上了
 *   但算错"，比全零更难发现）。两条都是阳性锚点的反向半边。
 * 🔴 **通道是参数而不是两个函数**：同一族统计既要吃 `rtgi_hitdist` 的 `.x`（原始米制距离）
 *   也要吃 `rtgi_fixed2` 的 `.a`（送进去噪器的那份归一化 hitDist）——「这两枚说的是不是同一件
 *   事」是本批要的阳性锚点，为每枚各写一个算子就是两份会各自漂的真相（分位口径尤其）。
 * 非浮点格式 = 抛（同 `rawViewLuma` 那条纪律）。
 */
struct RawFieldStats {
    int64_t pixels = 0;      ///< 样本总数（w·h）
    int64_t nonZero = 0;     ///< R != 0 的格数（含非有限：非有限也算"写过了"）
    int64_t distinct = 0;    ///< 有限 R 值去重后的个数
    int64_t nonFinite = 0;   ///< NaN / ±Inf 的格数（原样计数，不吞成 0）
    double mean = 0.0;       ///< 有限 R 的均值（无样本 = NaN）
    double p50 = 0.0;        ///< 有限 R 的 **p50 分位**（`percentile100`，**不是真中位**：偶数样本上比真中位低半个序）
    double p99 = 0.0;        ///< 有限 R 的 p99 分位（`percentile100`；无样本 = NaN）
    double maxAbs = 0.0;     ///< 有限 R 的 |x| 上界（同上）
};
[[nodiscard]] RawFieldStats rawViewFieldStats(const ReadbackLayer& layer, int channel = 0);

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

}  // namespace Knodax::imgqa
