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
//   · **列① `lag / signal`** = `rtgiLagStat(lin, refNow, refPrev, floor, mask)`
//     —— 分子 `mean|out_i − in_i|`（同位姿往返残差），分母 `mean|in_{i−1} − in_i|`（相邻一档的
//     静态台阶 = 「这一档该有多大变化」）。掩膜透传到**分子与分母两边**（`rtgiLagStat` 的那枚
//     默认空 `mask` 参数；`rtgi-dolly` 自己的调用点不传 ⟹ 读数逐位不变）。
//     分母 ≤ 本格地板 ⟹ ratio = NaN，**不是** 0（`rtgi_dolly_metric.h` 的原话：除以「两档看起来
//     一样」的分母 = 把噪声放大成读数）。地板是**逐区域实测**的数，见下面「地板从哪来」。
//   · **列② 运动中的 DCR** = `dcrMetric(线性 luma, 掩膜, (1,4)p2, median3→2×2)` —— 与静态表的
//     交付列**同一把尺子**（含**输入精度**：两边都喂 `rawViewLuma` 的 CV_32FC1），只是图换成
//     运动中每一行的交付面。
//   · **列③ 运动中的火点** = `fireflyMetric(线性 luma, 掩膜)` 的 `#>1 / #>2 / #>4 / max`。
//   · 逐行到逐区域的**聚合** = `rtgiSummarize`（`rtgi_dolly_metric.h` 的描述统计，NaN 剔除、
//     空集全 NaN）。🔴 DCR 那一列的「最差」是**最小值**（越小 = 越糊），而 `RtgiSummary` 只给
//     max ⟹ 本层把序列取负再喂同一把尺子（`min = −max(−x)`），不另写第二份描述统计。
//
// ## 全部三列都在**线性辐亮度域**（2026-11-17 换域；旧口径 = 8-bit PNG 字节域，已删）
//
// 为什么必须换：`rtgi_diffuse_full` 在 denoise 臂上的平均亮度只有 **0.056**（交付档 0.806，静态表实测），
// 换到 8-bit 字节域后大部分像素挤在 0–14 那一小段编码曲线里，**暗部的 1 LSB 就是 7% 的相对量**——
// 上一批实跑的逐区域地板（同位姿两帧之差）就是 0.004–1.18 LSB，与「滞后」本身同量级，字节域的
// `lag`/`signal` 有相当一部分读的是**编码台阶**而不是时域链。`.bin`（rgba16_sfloat）是线性辐亮度，
// 没有这条压缩，且与列②③、与「vs 静态」那一格**同一端点**（`/readback`）、**同一把 luma 尺子**
// （`rawViewLuma` 的线性 Rec.709）。
//
// 🔴 **跨臂可比的前提只有两条**：同一个 `--static-frame`（距离带切点 + 区域 id 的几何都取自它）
// 与**同一套标签**（`--labels` 指同一份 `labels_<tag>.bin`）。这两件任一不同 ⟹ 表里的每一行指的
// 就不是同一批像素，`lag` 的高低没法归因到被测参数。JSON 的 `staticRef` / `grid` / `bands` 三段
// 就是给这两条留的证据。
//
// PNG 那条路现在只剩**一件事**：`/shotburst` 是这张阶梯**唯一**的绝对帧锚（`start_frame` 闸门
// 兑现 dwell，锚被吃掉就当场抛），而 `/readback` 没有闸门。所以采集仍然逐行发一次 `/shotburst`
// 并把 PNG 路径记进 `rows.json`，但**没有任何一列吃它的像素**（理由与全文 → `regions_motion.cpp`
// 头注口径 2 与 `MotionRow::png`）。
//
// ## 地板从哪来（逐区域实测，不是一个常数）
//
// 线性域里「多少算跟上去了」没有字节域那种天然的 1 LSB 刻度，所以分母门**不许**自己定一枚常数
// （那是把「量不了」伪装成「量到了」的除法）。地板 = **另一臂的实测**：同一机位、同一标签、同一
// 静态帧，把 `--step` 给成 `1e-11`（机位实际上不动）再跑一遍同样的阶梯 ⟹ 它的 `lag` 就是
// 「同位姿、两个不同帧、时域链自己的抖动」。本层吃它那张表（`MotionFloorRow` 序列，由
// `regions_motion_measure.cpp` 从地板臂的 JSON 里读回并逐区域对上），做两件事：
//   · 分母门：本格 `signal ≤ floor.lagP50` ⟹ ratio = NaN（`gated_rows` 如实计数）；
//   · 读数旁边落盘 `floor_linear_p50/p99`，让「lag 3.1e-4」这句话能被读成「比地板高 2.6 倍」。
// 地板臂与被测臂的**尾配置可以不同**（本轮就只跑一臂当公共地板）——这件事由 JSON 里的
// `floor.source` / `floor.arm` 说清，表本身不假装地板是逐臂实测的。
//
// ## 不可判的形态一律 NaN + 计数如实
//
// 某区域没有可配对的行（阶梯没往返 / 全部被本格地板挡下）⟹ 相应列 NaN 且 `ratio_rows` /
// `gated_rows` 如实。0 会被读成「零滞后」（＝完美），而真相是「量不了」——同 `region_metric` 的
// 「NaN + maskPx 如实」。
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>

#include "region_bands.h"
#include "region_crops.h"  // MotionCropFile（出图清单的类型；裁剪口径的唯一出处在那个头）
#include "region_metric.h"
#include "region_table.h"  // kRegionMinShare（同一条可读性地板，两张表必须同一个值）
#include "rtgi_dolly_metric.h"  // RtgiLagStat / RtgiSummary（🔴 公式与描述统计只在那边有）

namespace Knodax::imgqa {

/// 「这一格量不了 / 没有数」的唯一表示。**不许**用 0 代替：0 在滞后比里读成「地板完美」，
/// 于是分母门全开；NaN 在表与 JSON 里显形成 `null`，读者看得见「这里没数」。
/// 住共享层（而不是各 TU 各 `const double kNaN`）的理由：动态出表侧现在有两个 TU 要表示它
/// （measure 本体 + 它拆出去的地板臂裁决层 `regions_motion_floor`），两处必须同一个约定。
inline constexpr double kMotionNaN = std::numeric_limits<double>::quiet_NaN();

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
    std::string dir;              ///< 行目录（`.bin` 与 PNG 都在里面）
    std::string bin;              ///< `raw_rtgi_diffuse_full.bin`（**三列唯一的原料**）
    std::string png;              ///< 交付面 PNG：**只**是绝对帧锚的兑现物，不参与任何判定
};

/// 地板臂（机位不动那一臂）里**同一区域行**的两枚 lag 读数（线性域）。
/// 来源 = 地板臂自己的结果 JSON（`region_motion` 出的那张表），装配侧逐区域对得上号才进来。
struct MotionFloorRow {
    uint16_t id = 0;       ///< 区域 id（与 `MotionRegionRow::id` 同一套图例）
    Band band = Band::Near;
    double lagP50 = std::numeric_limits<double>::quiet_NaN();  ///< 地板臂同区域的 lag p50
    double lagP99 = std::numeric_limits<double>::quiet_NaN();  ///< 同上 p99
};

/// 动态表里某一格的地板（NaN = 地板臂没有这一行 ⟹ 分母门只挡「分母恰为 0」，
/// 而表里会如实写 `floor_linear_p50 = null`，读者知道这一格没扣过地板）。
struct MotionFloorCell {
    double lagP50 = std::numeric_limits<double>::quiet_NaN();
    double lagP99 = std::numeric_limits<double>::quiet_NaN();
};

/// 在地板序列里找某一区域格（没有 = 两个 NaN）。
[[nodiscard]] MotionFloorCell findMotionFloor(
    const std::vector<MotionFloorRow>& floors, uint16_t id, Band band);

/// 一格里某一「材质类/距离带」的三列（逐行值先聚合再进表）。
/// 🔴 三列**同一量纲**：线性辐亮度域的 Rec.709 luma（`.bin`，`rawViewLuma` 的产物）。
/// 只有 `lag_over_signal_*` 是无量纲比值（同域相除）。
struct MotionCell {
    // ── 列① 滞后比（线性域）──
    double lagP50 = std::numeric_limits<double>::quiet_NaN();     ///< 同位姿往返残差的中位
    double lagP99 = std::numeric_limits<double>::quiet_NaN();     ///< 同上 p99（最坏那几行）
    double signalP50 = std::numeric_limits<double>::quiet_NaN();  ///< 分母的中位（这档该有多大变化）
    double ratioP50 = std::numeric_limits<double>::quiet_NaN();   ///< lag/signal 的中位
    double ratioMax = std::numeric_limits<double>::quiet_NaN();   ///< lag/signal 的最大（最差那行）
    double lagReturn = std::numeric_limits<double>::quiet_NaN();  ///< 回到原位姿那一行的残差（档 0）
    double returnVsStaticLinear = std::numeric_limits<double>::quiet_NaN();  ///< 同上 vs 静态收敛帧
    double floorP50 = std::numeric_limits<double>::quiet_NaN();  ///< 本格的地板（地板臂同区域 lag p50）
    double floorP99 = std::numeric_limits<double>::quiet_NaN();  ///< 同上 p99
    int64_t ratioRows = 0;   ///< 参与比值聚合的行数（0 = 滞后那一族无从判）
    int64_t gatedRows = 0;   ///< 其中被本格地板挡下（ratio = NaN）的行数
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

/**
 * 阶梯里「两条腿都出现过」的**最大档位** = 最远的可配对位姿（滞后差值图吃它）。
 * 🔴 不是「最后一行」：阶梯 = 进场 `0..hops` + 出场 `hops−1..0` ⟹ 峰值档 `hops` 只在进场出现
 * **一次**、没有对家（`row16` 与 `row32` 不是同位姿：前者是档 16 的进场、后者是档 0 的出场）。
 * 取「最大」而不是另挑一档：越远的累计位移越大 ⟹ 历史该跟上的量越大，肉眼最有机会看见，
 * 而同位姿这件事不变（差里没有任何几何成分 = 这台量具的立命点）。
 * @return {进场 slot, 出场 slot}；没有可配对档位（只跑了进场 / 全档 0）= `{-1, -1}`
 */
[[nodiscard]] std::pair<int, int> farthestRoundTripPair(const std::vector<MotionRow>& rows);

/// 出图时「占屏前几类」的默认档（任务钦定 5 类）。
inline constexpr size_t kCropTopClasses = 5;

/**
 * 从动态表里挑要出裁剪图的行（**「看哪几块」是判据**：图名单进 JSON，同一份数据两次跑必须给出
 * 同一张名单，所以规则写死在这里而不是随手挑，且并列全部按行序取先）。
 *   · 候选池 = **可打印行**（`!belowFloor`）——占比低于地板的行在图上就是一堆噪声，看不出结论；
 *   · ① 占屏前 `topClasses` 个**材质类**：每个类先取它 `share` 最大的那一行（= 它的主带；表是
 *     「材质类 × 距离带」粒度，「前 5 类」落到表上必须先定哪一带，取主带是最少假设的那条），
 *     再把类按主带 share 降序、并列按区域 id 升序；
 *   · ② **三个指标各取最差一行**：`lag p50` 最大（滞后最重）/ `DCR p50` 最小（抹得最平）/
 *     火点 `#>1` 最大（最脏）。三个而不是一行「综合最差」：它们是三种**不同的**坏法，混成一个数
 *     谁也不认得。火点那一列全表为 0 时**不硬凑**这一张（没有火点就没有「最脏的那块」可看）。
 *   · NaN 不参与「最差」（NaN = 无从判，不是最差）。
 * @return 表下标，升序（= 表的行序）；候选池为空 → 空数组（不硬凑）
 */
[[nodiscard]] std::vector<size_t> selectMotionCropRows(
    const std::vector<MotionRegionRow>& rows, size_t topClasses = kCropTopClasses);

/// 测量输入：行序列 + 每行的线性 luma + 区域定义 + 地板臂同表的 lag 列。
struct MotionInput {
    cv::Mat labels;            ///< CV_16UC1（全分辨率）
    std::vector<std::pair<uint16_t, std::string>> regions;
    cv::Mat distField;         ///< **几何取自静态那一跑**（见 `regions_motion.cpp` 头注口径 3）
    BandCuts cuts;
    std::vector<MotionRow> rows;
    /// 与 rows 同序，CV_32FC1（`rawViewLuma` 的产物）= 线性辐亮度域的 Rec.709 luma。
    /// 🔴 **唯一**的图像输入：列②③ 直接吃它（与静态表**同一把尺子、同一输入精度**），列① 在本层
    /// 内部把它无损升到 CV_64FC1 再喂 `rtgiTemporalResidual`（那张算子只吃 double，见其头注）。
    std::vector<cv::Mat> linearLuma;
    cv::Mat staticLinearLuma;  ///< 静态收敛参考 = **静态帧的** `raw_rtgi_diffuse_full.bin` 的
    /// 线性域 luma（CV_32FC1）；空 = 不评「vs 静态」那一格。
    /// 🔴 **不能**拿静态帧的 PNG 与 dolly 行的 PNG 相减：两条 PNG 出自**两个端点的两套映射**
    /// （`/shotburst` → `writeCapturePng` = 交付外观档；`/readback` → `writeRawAttachmentPng` =
    /// 声明尺度的原始附件可视化，参数就记在同目录 manifest 的 `pngViz` 里）。第一轮实跑就是这么
    /// 量的，读出来 68.32 LSB（而同一格的同端点往返残差是 0.12 LSB）——那 68 是**曝光映射之差**，
    /// 不是滞后。两边都走 `.bin`（同一个 `/readback` 出口、线性辐亮度）才是可减的。
    std::vector<MotionFloorRow> floors;  ///< 地板臂同表的 lag 列（空 = 本格没有地板，见上）
    double minShare = kRegionMinShare;
};

/**
 * 主算子：出**全部非空**行（含 below_floor），行序 = 材质类按 id 升序 → 带 near/mid/far。
 * 尺寸/类型/序不符 = 抛（`rows.size()` 与 luma 的条数不等 = 装配错了，逐行对不上号）。
 */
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
    /// 这一本账是哪条腿的（`dolly` / `truck`）。采集侧写进 `rows.json`，出表侧**逐字核对**它
    /// 与自己收到的 `--motion` —— 两本的阶梯参数长得一模一样、只有位移方向不同，拿错账本出的
    /// 表数字照样好看（`lag` / DCR / 火点都不认识相机往哪儿动）。空 = 旧账本（本字段之前采的），
    /// 出表时按 `dolly` 读并在表头出声。
    std::string motion;
    std::string axisText;            ///< 给人看的那一句（"truck（沿相机右向量横移）"）
    double step = 0.0;               ///< 每档位移（世界单位）
    int hops = 0;
    uint32_t dwell = 0;
    uint32_t stride = 0;
    bool stepAuto = false;           ///< true = step 由「1 像素当量 × 0.5」算出，不是 --step 给的
    double minShare = kRegionMinShare;  ///< 本次生效的占比地板（与静态表同一条，回显不靠常量猜）
    double taaClipMode = 0.0;        ///< 采集时透传的 `taa.clip_mode`（0 = 不写键 = 引擎默认）
    double taaClipSoft = 1.0;        ///< 同上 `taa.clip_soft`
    double frameHeightPx = 0.0;      ///< 算 step 时用的帧高（引擎回显的 renderHeight）
    double viewDepth = 0.0;          ///< |target − position|（1 像素当量换算要用）
    // ── 地板（逐区域实测，来源 = 另一张同口径的表）──
    std::string floorSource;         ///< 地板臂结果 JSON 的路径（空 = 本次没有地板）
    std::string floorArm;            ///< 那张 JSON 里记的臂目录（**哪个臂当的地板**由它说）
    double floorStep = std::numeric_limits<double>::quiet_NaN();  ///< 地板臂的 step（1e-11 =
    /// 「机位不动」那一档；NaN = 本次没有地板）
    int64_t floorStaticFrame = -1;   ///< 地板臂用的静态帧（与本次不同 = 装配侧当场拒）
};

[[nodiscard]] std::string motionRegionJson(const std::vector<MotionRegionRow>& rows,
    const std::vector<MotionRow>& ledger, const BandCuts& cuts, const MotionProvenance& prov);

/// stdout 表（只打非 below_floor 的行）。
void printMotionRegionTable(const std::vector<MotionRegionRow>& rows,
    const std::vector<MotionRow>& ledger, const MotionProvenance& prov);

}  // namespace Knodax::imgqa
