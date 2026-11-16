#pragma once
//
// region_motion.h —— 「**往返推拉（dolly）× 区域**」这张动态表的纯度量层
// （无引擎、无 IO、除 OpenCV 外无依赖；先例 = `region_table.h` / `region_bands.h` 那条缝）。
//
// ## 这台量具的立命点（照抄 `rtgi_dolly_metric.h` 的 ①，一条公式都不另写）
//
// 往返阶梯 = 进场 `0..hops` 再出场 `hops−1..0`，同一个档位 `i` 在两条腿上出现**两次**，
// 而位移由 `i * step` **乘**出来（不是累加）⟹ 同档位的位姿逐位相同 ⟹ 「出场那张 − 进场那张」
// 里没有任何几何差，剩下的就是**纯时域量**（历史没跟上 = 滞后 / 历史跟上了 = 平）。
// 本层只回答两件事：① 阶梯的**配对**（哪个 out 行吃哪两个 in 行）；② 把三列算到**区域掩膜**上。
//
// ## 三列各自的口径来源（🔴 全是既有算子的调用点，本层不实现任何公式）
//
//   · **列① `lag / signal`** = `rtgiLagStat(dyn, refNow, refPrev, floor, mask)`
//     —— 分子 `mean|out_i − in_i|`（同位姿往返残差，字节域 LSB），分母 `mean|in_{i−1} − in_i|`
//     （相邻一档的静态台阶 = 「这一档该有多大变化」）。掩膜透传到**分子与分母两边**（本层给
//     `rtgiLagStat` 加了默认空的 `mask` 参数；`rtgi-dolly` 自己的调用点不传 ⟹ 读数逐位不变）。
//     分母 ≤ floor ⟹ ratio = NaN，**不是** 0（`rtgi_dolly_metric.h` 的原话：除以「两档看起来
//     一样」的分母 = 把噪声放大成读数）。
//   · **列② 运动中的 DCR** = `dcrMetric(线性 luma, 掩膜, (1,4)p2, median3→2×2)` —— 与静态表的
//     交付列**同一把尺子**，只是图换成运动中每一行的交付面。
//   · **列③ 运动中的火点** = `fireflyMetric(线性 luma, 掩膜)` 的 `#>1 / #>2 / #>4 / max`。
//   · 逐行到逐区域的**聚合** = `rtgiSummarize`（`rtgi_dolly_metric.h` 的描述统计，NaN 剔除、
//     空集全 NaN）。🔴 DCR 那一列的「最差」是**最小值**（越小 = 越糊），而 `RtgiSummary` 只给
//     max ⟹ 本层把序列取负再喂同一把尺子（`min = −max(−x)`），不另写第二份描述统计。
//
// ## 两条域不混（`rtgi_dolly_metric.h` 的头注同一条纪律）
//
// 列① 在 **8-bit PNG 字节域**（lag 与 signal 都是 LSB，比值无量纲）；列②③ 在**线性辐亮度域**
// （火点阈值 1/2/4 就是线性域的数）。两域各两把尺子，同一行里**不交叉**。因此每一行都要两件套：
// `/shotburst` 的 PNG（字节域，落帧 = 绝对锚，引擎闸门兑现）与 `/readback` 的 `.bin`（线性）。
// ⚠ 这两件**不是同一帧**：`/readback` 没有绝对帧锚，落帧比锚点晚几帧（引擎回显，逐行记进
// `rows.json`）。同一档位、同一位姿、同一张时域链，只是多累积了几帧 ⟹ 列①的读数不受影响
// （它只吃 PNG），列②③要按「同一位姿、历史略长」来读，JSON 里逐行给了两个帧号。
//
// ## 不可判的形态一律 NaN + 计数如实
//
// 某区域没有可配对的行（阶梯没往返 / 全被 `signalFloor` 挡下）⟹ 三个列全 NaN 且
// `ratio_rows = 0`。0 会被读成「零滞后」（＝完美），而真相是「量不了」——同 `region_metric` 的
// 「NaN + maskPx 如实」。
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "region_bands.h"
#include "region_metric.h"
#include "region_table.h"  // kRegionMinShare（同一条可读性地板，两张表必须同一个值）
#include "rtgi_dolly_metric.h"  // RtgiLagStat / RtgiSummary（🔴 公式与描述统计只在那边有）

namespace RGL::imgqa {

/// 滞后比的分母下限（LSB）。**沿用 `rtgi_dolly_metric.h` 的默认值**，不在本层另定一枚：
/// 换 floor = 换「哪一档算量不了」的集合，而表里那一格会变成 NaN。
inline constexpr double kMotionSignalFloor = 0.05;

/// 阶梯的档位序列（= 采集序）。这里只是 `rtgiDollyLadder` 的**转发**——写这一行的理由是
/// 「本层的配对判据要求 in 腿恰为 0..hops、out 腿恰为 hops−1..0」，配对函数据此校验；
/// 🔴 不在本层另写一份阶梯生成（那才会漂）。
[[nodiscard]] std::vector<int> motionLadder(int hops, bool roundtrip);

/// 一个 dolly 行的事实（采集侧回显 → `rows.json` → 测量侧读回）。
/// 🔴 位姿与帧号全部逐行落盘：跨臂复现的判据 = 「两臂的每一行都是同一个 i×step 与同一张锚点表」。
struct MotionRow {
    int slot = 0;        ///< 全局采集序（= 打印序）
    int index = 0;       ///< 阶梯档位 i（同 i ⟹ 同位姿，`rtgiDollyDistance` 由下标乘出来）
    bool out = false;    ///< false = 进场腿，true = 出场腿
    double dist = 0.0;   ///< 沿相机前向的位移（世界单位）
    uint32_t anchor = 0;      ///< `/shotburst` 的绝对帧锚（引擎闸门兑现）
    uint32_t dwell = 0;       ///< anchor − 写完机位后的帧计数（= 本行有几帧历史）
    uint32_t gap = 0;         ///< 与上一行锚点的帧距（首行 = 0）
    uint32_t readbackFrame = 0;  ///< `/readback` 的落帧（**实况回显**，比 anchor 晚几帧）
    std::array<double, 3> position{};  ///< 本行请求的相机位置（绝对层）
    std::array<double, 3> target{};    ///< 本行请求的相机目标（与 position 同步平移）
    std::string dir;              ///< 行目录（PNG 与线性 .bin 都在里面）
    std::string png;              ///< 交付面 PNG（字节域那把尺子的原料）
    std::string bin;              ///< `raw_rtgi_diffuse_full.bin`（线性域那把尺子的原料）
};

/// 一格里某一「材质类/距离带」的三列（逐行值先聚合再进表）。
struct MotionCell {
    // ── 列① 滞后比（字节域）──
    double lagP50 = std::numeric_limits<double>::quiet_NaN();     ///< 同位姿往返残差的中位
    double lagP99 = std::numeric_limits<double>::quiet_NaN();     ///< 同上 p99（最坏那几行）
    double signalP50 = std::numeric_limits<double>::quiet_NaN();  ///< 分母的中位（这档该有多大变化）
    double ratioP50 = std::numeric_limits<double>::quiet_NaN();   ///< lag/signal 的中位
    double ratioMax = std::numeric_limits<double>::quiet_NaN();   ///< lag/signal 的最大（最差那行）
    double lagReturn = std::numeric_limits<double>::quiet_NaN();  ///< 回到原位姿那一行的残差（档 0，字节域 LSB）
    double returnVsStaticLinear = std::numeric_limits<double>::quiet_NaN();  ///< 同上 vs 静态收敛帧（**线性域**）
    int64_t ratioRows = 0;   ///< 参与比值聚合的行数（0 = 三列无从判）
    // ── 列② 运动中的 DCR（线性域，越大 = 面内细节越多）──
    double dcrRmsP50 = std::numeric_limits<double>::quiet_NaN();
    double dcrRmsMin = std::numeric_limits<double>::quiet_NaN();  ///< 最差那行（= 抹得最狠）
    double dcrMedP50 = std::numeric_limits<double>::quiet_NaN();
    // ── 列③ 运动中的火点（线性域，全部单调越坏）──
    int64_t ffOver1Max = 0;   ///< 各行的 `#>1` 取最大（不是相加：相加会把 33 行混成一坨）
    int64_t ffOver2Max = 0;
    int64_t ffOver4Max = 0;
    double ffLumaMax = std::numeric_limits<double>::quiet_NaN();  ///< 各行 luma 最大里最大的那个
    int64_t metricRows = 0;   ///< 参与列②③聚合的行数
};

/// 动态表的一行 = 一个材质类 × 一个距离带（与静态表**同一套**区域 id）。
struct MotionRegionRow {
    uint16_t id = 0;
    std::string region;
    Band band = Band::Near;
    int64_t maskPx = 0;
    double share = 0.0;
    bool belowFloor = false;   ///< 与静态表同一条可读性地板（不影响 JSON 在场）
    MotionCell cell;
};

/// 测量输入：行序列 + 每行的两件套 luma + 区域定义。
struct MotionInput {
    cv::Mat labels;            ///< CV_16UC1（全分辨率）
    std::vector<std::pair<uint16_t, std::string>> regions;
    cv::Mat distField;         ///< **几何取自静态那一跑**（见 `regions_motion.cpp` 头注口径 3）
    BandCuts cuts;
    std::vector<MotionRow> rows;
    std::vector<cv::Mat> byteLuma;    ///< 与 rows 同序，CV_64FC1（`byteLuma` 的产物）
    std::vector<cv::Mat> linearLuma;  ///< 与 rows 同序，CV_32FC1（`rawViewLuma` 的产物）
    cv::Mat staticLinearLuma;  ///< 静态收敛参考 = **静态帧的** `raw_rtgi_diffuse_full.bin` 的
    /// 线性域 luma（CV_32FC1）；空 = 不评「vs 静态」那一格。
    /// 🔴 **不能**拿静态帧的 PNG 与 dolly 行的 PNG 相减：两条 PNG 出自**两个端点的两套映射**
    /// （`/shotburst` → `writeCapturePng` = 交付外观档；`/readback` → `writeRawAttachmentPng` =
    /// 声明尺度的原始附件可视化，参数就记在同目录 manifest 的 `pngViz` 里）。第一轮实跑就是这么
    /// 量的，读出来 68.32 LSB（而同一格的同端点往返残差是 0.12 LSB）——那 68 是**曝光映射之差**，
    /// 不是滞后。两边都走 `.bin`（同一个 `/readback` 出口、线性辐亮度）才是可减的。
    double signalFloor = kMotionSignalFloor;
    double minShare = kRegionMinShare;
};

/// 主算子：出**全部非空**行（含 below_floor），行序 = 材质类按 id 升序 → 带 near/mid/far。
/// 尺寸/类型/序不符 = 抛（`rows.size()` 与两件套 luma 的条数不等 = 装配错了，逐行对不上号）。
[[nodiscard]] std::vector<MotionRegionRow> measureMotionRegions(const MotionInput& in);

/**
 * 阶梯配对（纯函数，闭式自检直测）：第 `k` 行（out 腿、档位 `i`）应当吃哪两个 in 行。
 * @return `{outIndex, prevInIndex}`；`prevInIndex = −1` = 这一行**不该**参与 lag/signal
 *   （不是 out 腿 / 档 0「回到原位姿」没有「前一档」/ 阶梯没往返）。
 * 这条式子是列①的全部结构：配对错了，表里的「同位姿残差」就把两个不同位姿的图相减，
 * 而数字看着仍是「残差」那种量级。
 */
[[nodiscard]] std::pair<int, int> motionPair(
    const std::vector<MotionRow>& rows, size_t k);

/// 动态表 → JSON。**不含墙钟时间**（同 `legendJson`：两份 JSON 要逐字节可比）。
struct MotionProvenance {
    std::string tag;
    std::string armDir;              ///< 臂目录（`--arm`）
    std::string rowsLedger;          ///< `rows.json` 绝对路径
    std::string staticRefDir;        ///< 静态收敛参考所在的帧目录
    int64_t staticRefFrame = -1;     ///< 参考帧号（回显）
    std::array<int, 2> fullSize{0, 0};
    std::string distanceSource = "静态帧的 raw_gbuffer_position.bin";
    std::string glbSha256;
    double step = 0.0;               ///< 每档位移（世界单位）
    double signalFloor = kMotionSignalFloor;
    int hops = 0;
    uint32_t dwell = 0;
    uint32_t stride = 0;
    bool stepAuto = false;           ///< true = step 由「1 像素当量 × 0.5」算出，不是 --step 给的
    double minShare = kRegionMinShare;  ///< 本次生效的占比地板（与静态表同一条，回显不靠常量猜）
    double taaClipMode = 0.0;        ///< 采集时透传的 `taa.clip_mode`（0 = 不写键 = 引擎默认）
    double taaClipSoft = 1.0;        ///< 同上 `taa.clip_soft`
    double frameHeightPx = 0.0;      ///< 算 step 时用的帧高（引擎回显的 renderHeight）
    double viewDepth = 0.0;          ///< |target − position|（1 像素当量换算要用）
};

[[nodiscard]] std::string motionRegionJson(const std::vector<MotionRegionRow>& rows,
    const std::vector<MotionRow>& ledger, const BandCuts& cuts, const MotionProvenance& prov);

/// stdout 表（只打非 below_floor 的行）。
void printMotionRegionTable(const std::vector<MotionRegionRow>& rows,
    const std::vector<MotionRow>& ledger, const MotionProvenance& prov);

}  // namespace RGL::imgqa
