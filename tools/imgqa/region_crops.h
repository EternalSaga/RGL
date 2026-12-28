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
// ## 差分图这一族的量程与上色（2026-11-17 换轨，理由记在这里免得被"顺手改回去"）
//
// 上一批用**跨图统一**的满量程 0.02，实跑的结论是「看不懂」：最脏的区域（湿面 mean|Δ| 0.0247、
// max 80）整片削顶成白，最安静的区域整片黑 —— 一张图里既没有中间调也没有刻度，肉眼读出来的
// 「二值化噪声」与好坏无关。所以本层改成：
//
//   4. **量程按图取分位、但把数值写进图与清单**：满量程 = 该区域该带 `|Δ|` 的 **p99**（看结构）
//      或 **p50**（看中位数量级）。🔴 取分位而不是 max：max 会被单颗火点（实测 80.0，而 p99 只有
//      0.198）把整张图压成看不见；取 mean 也没有刻度意义。分位的值**逐张写进图上的色标与清单
//      JSON**（`scaleQuantile` + `fullScaleLinear`）⟹ 自适应但可追溯，跨图比的是「各自满量程的
//      几倍」，不是"谁更白"。
//   5. **上色 = 自算的 viridis（9 锚点线性插值）**，灰度二值化是上一批"看不懂"的另一半成因。
//      🔴 不引新库：锚点是 matplotlib viridis 的公开取值，本层自己做分段线性插值；
//      本仓已链接的 OpenCV 自带 LUT 只当**测试参照**用（`selftest_regions.cpp` 里对拍，容差
//      ≤6/通道），产品路径不调它 —— 那样"色带是我算的"这句话才有机器判据。
//      非有限像素（NaN/Inf）= **品红** (255,0,255)，与引擎 raw 可视化的 `nonFiniteColor` 同一约定，
//      不许悄悄当 0 画成黑色。
//   6. **三联图** `[进场 | 出场 | |Δ|]`：差分图回答「哪里变了」，但它回答不了「原来是哪块」——
//      同一窗口的两张原图并排才能把亮斑对回砖缝/栏杆。两张原图**共用一把尺子**（两帧掩膜内取值
//      并集的 p99），否则并排比亮暗没有意义。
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

namespace Knodax::imgqa {

/// 裁剪图放大倍数（**静态腿与动态腿共用这一枚**，理由见文件头第 3 条）。
inline constexpr int kCropScale = 2;
/// 窗口外扩（像素）。
inline constexpr int kCropPadPx = 8;
/// 区域外的压暗系数（0.25 = 只留 25% 亮度）。
inline constexpr double kCropOutsideFactor = 0.25;
/// 三联图面板之间的分隔条宽度（深色，避免两块图边缘被读成一条接缝）。
inline constexpr int kPanelGapPx = 4;
/// 色标里"色条"那一行的高度（像素）。
inline constexpr int kColorbarBarPx = 14;
/// 色标里"刻度文字 + 说明文字"那一块的高度（像素：一行刻度数字 + 一行说明）。
inline constexpr int kColorbarTextPx = 36;
/// 非有限像素的画法（BGR 品红）= 与引擎 raw 可视化 `nonFiniteColor: "#ff00ff"` 同一约定。
inline constexpr uint8_t kNonFiniteB = 255;
inline constexpr uint8_t kNonFiniteG = 0;
inline constexpr uint8_t kNonFiniteR = 255;
/**
 * 满量程取不出来时（该区域的 p99/p50 恰为 0 = 两帧逐像素完全相同）退化成 1.0。
 * 为什么不是"抛"也不是"跳过这张图"：全零差值是**真值**（"这块没有变化"），图该是整片最暗色，
 * 而刻度写 1.0 让人知道它是兜底档；`pickScaleLinear` 会同时给出这句兜底说明（进清单）。
 */
inline constexpr double kScaleFallbackLinear = 1.0;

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

/// 线性图 → `CV_8UC1`：`byte = round(255 · clamp(v / fullScale, 0, 1))`。`fullScale ≤ 0` 或非有限 = 抛
/// （分位量程是"按图自适应"，不是"这张图自己定一把看不见的尺子"：值必须逐张写进色标与清单）。
[[nodiscard]] cv::Mat grayFromLinear(const cv::Mat& src, double fullScale);

/**
 * viridis 色带（自算）：`t ∈ [0,1]` → BGR。9 锚点 + 分段线性插值（锚点 = matplotlib 公开取值）。
 * 越界 = 夹到 `[0,1]`；非有限 = 品红（与 `kNonFinite*` 一条约定）。
 */
[[nodiscard]] cv::Vec3b viridisBgr(double t);

/// 线性图 → `CV_8UC3`：先按 `fullScale` 落到字节，再过 `viridisBgr`；非有限像素 = 品红。
[[nodiscard]] cv::Mat colorizeLinear(const cv::Mat& src, double fullScale);

/// 线性图 → 三通道**灰度**面板（三联图里左右两格用它：同一 `fullScale` 下两块画面的亮度可比，
/// 而灰度不额外引入一层"这是什么色带"的疑问）。非有限像素 = 品红。
[[nodiscard]] cv::Mat grayPanelFromLinear(const cv::Mat& src, double fullScale);

/// 给图上的文字用的数字写法（4 位有效数字；`std::to_string` 的 6 位定点会把色标撑爆）。
[[nodiscard]] std::string scaleText(double v);

/**
 * 在图下方接一条色标：`[0 … fullScale]` 的 viridis 渐变 + 三档刻度（0 / 半程 / 满程）+ 说明文字。
 * 🔴 色标**画在图里**而不是只写进 JSON：读图的人（或多模态模型）拿到 PNG 就得能自证刻度，
 * 否则"自适应量程"就退化成"每张图一把看不见的尺子"（上一批被否掉的正是这件事）。
 */
[[nodiscard]] cv::Mat appendColorbar(const cv::Mat& bgr, double fullScale, const std::string& caption);

/// 横向拼面板（等高；宽度不等时按各自宽度拼），面板之间插 `gapPx` 深色分隔条。
[[nodiscard]] cv::Mat hstackPanels(const std::vector<cv::Mat>& panels, int gapPx = kPanelGapPx);

/// 在面板左上角写字（黑底托字，保证任何底色都读得清）。文字必须是 ASCII（内置 Hershey 字体）。
void drawPanelLabel(cv::Mat& bgr, const std::string& text);

/**
 * 满量程取哪个数（并把"为什么换档"说成一句话）。规则：`candidate`（分位值）是正有限数就用它；
 * 否则退到 `maxValue`（>0 时）；再否则 `kScaleFallbackLinear`（= 两帧逐像素相同，图整片最暗）。
 * @param why 非空 = 发生了退化，内容原样进清单（不许静默换档）
 */
[[nodiscard]] double pickScaleLinear(double candidate, double maxValue, std::string& why);

/// 掩膜内的全部有限样本（行优先序；喂给 `rtgiSummarize` 出 mean/p50/p99/max，**不在本层另写
/// 一份描述统计**）。空掩膜 = 全屏。三联图那两张原图的共享尺子 = 两次调用的结果首尾相接，
/// 不在本层再开一个"并集"重载（那只是 vector::insert，不是口径）。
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
/// 动态腿的行裁剪图名：`<臂>_<机位>_<腿><slot>_<区域>_<band>_x2.png`。
/// 🔴 图名里带**腿**（`dolly` / `truck`）而不是写死 `dolly`：truck 批的图上挂着 `dolly07` 的名字，
/// 事后按文件名拼读数就会把横移当推拉（两本的行号与区域名一模一样）。
[[nodiscard]] std::string motionCropName(
    const std::string& arm, const std::string& cam, int slot, const std::string& region,
    const char* bandText, const std::string& motion);

/**
 * 滞后差值图名：`<arm>_<cam>_lagdiff_<quantile>_<region>_<band>_x2.png`（`quantile` = `p99` / `p50`）。
 * 🔴 名字里**不带 slot** 是刻意的：这一张属于「位姿对」而不是某一行，写一个行号会被读成
 * 「这是那一行的图」。位姿对的两个 slot 进清单 JSON（`inSlot` / `outSlot` + 各自落帧）。
 * 🔴 量程档写进文件名：图上的色标已经写了同一个数，但文件名才是**跨批引用**的稳定句柄
 * （「把湿面 p99 那张拿来」比「把湿面那张拿来」少一次歧义）。
 */
[[nodiscard]] std::string motionLagDiffName(const std::string& arm, const std::string& cam,
    const std::string& region, const char* bandText, const char* quantileText);

/// 三联图名：`<arm>_<cam>_lagtriplet_<region>_<band>_x2.png`（`[进场 | 出场 | |Δ|]`）。
[[nodiscard]] std::string motionLagTripletName(const std::string& arm, const std::string& cam,
    const std::string& region, const char* bandText);

/// 交付外观裁剪图名：`<arm>_<cam>_beauty_<region>_<band>_x2.png`（像素来自 `/shotburst` 的交付帧）。
[[nodiscard]] std::string beautyCropName(const std::string& arm, const std::string& cam,
    const std::string& region, const char* bandText);

/**
 * `--crop-rows 0,16,24` → `{0,16,24}`（**升序去重**，全部 ≥ 0）。与 `parseFrameList` 的区别就是
 * 允许 0：slot 0 = 阶梯的起点档，正是要看的那一张。
 * 空串 = 返回空且 `why` 留空（= 「不裁剪」这个合法状态，调用侧据此跳过出图）；
 * 非法（空段 / 非数字 / 负号）= 返回空并写 `why`，调用侧据此**拒跑**而不是回落默认。
 */
[[nodiscard]] std::vector<int> parseCropSlots(const std::string& text, std::string& why);

}  // namespace Knodax::imgqa
