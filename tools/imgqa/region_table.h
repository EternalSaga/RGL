#pragma once
//
// region_table.h —— 「材质类 × 距离带 × 三级阶梯」这张**表**的纯度量层
// （无 IO、无引擎、除 OpenCV 外无依赖；先例 = `region_metric.h` / `region_bands.h` 那条缝）。
//
// ## 这一层答什么、不谈什么
//
// 输入 = 标签图 + 距离场 + 切点 + 三档已解码好的 luma（`TierInput`）；输出 = 一组**行**
// （每行 = 一个材质类在一个距离带上，三档各带一组读数）+ 这张表的 JSON 文本。它**不回答**：
//   · 「这一片有多少细节」——每格数字来自 `region_metric.{h,cpp}`（🔴 本层一个算子都不重写，
//     只负责「哪个掩膜配哪套半径」这层调度）；
//   · 「这一格属于哪一档 / 半分辨率掩膜哪些格算命中」——`region_bands.{h,cpp}`；
//   · 「`.bin` 怎么解成 luma、附件从哪来」——`raw_view.{h,cpp}` + `regions_measure.cpp`；
//   · 「表打给谁看、退出码红不红」——`regions_measure.cpp`（唯一决定非零退出的地方）。
// 缝的判据照旧是改动原因：改「行排序 / 占比地板 / below_floor 怎么标 / JSON 有哪些键」只动这里。
//
// ## 三条承重口径
//
//   1. **`mask_px` 与 `share` 的分母只有一套 = 全分辨率（交付）网格与全帧像素**。
//      三档的 luma 网格不同（640×360 / 1280×720），但**区域的定义**只有一份（全分辨率标签图
//      ∩ 距离档），所以行与行之间、档与档之间可比；每档自己的 `tier_mask_px` 另出一列
//      （降采样后命中数），用来解释「为什么这一列的样本比上一列少 4 倍」。
//      `share` 的分母 = 全帧像素（与 `region_labels.h` 第 3 条同一条口径：占屏比清单，
//      天空也算屏幕）。
//   2. **半径按各自网格**：半分辨率档 `(1,2)`、全分辨率档 `(1,4)`（`region_metric.h` 头注
//      「域与网格」：两列绝对值不可比，跨表衔接必须重采样）。本层把「哪一档配哪套半径」做成
//      `TierInput` 的字段而不是常量，是因为**这件事由附件自己的分辨率决定**，而附件分辨率来自
//      manifest（运行期事实）——写死会让「有人换了 render_scale 采集」时静默拿错尺子。
//      仪器层负责校验 `halfGrid` 与 luma 实际尺寸一致（`regionTierGridConsistent`）。
//   3. **占比地板 `minShare`（默认 0.5%）只决定「上不上 stdout」，不决定「算不算」**：
//      低于地板的行照算照落 JSON，带 `below_floor = true`。理由：地板是**可读性**阈值，不是
//      统计有效性阈值；把它同时当后者用，会让「这一类只在远端占 0.4%」从表里彻底消失，
//      而下一个人无法区分「没有这一行」与「有但被滤掉」。
//      🔴 **空区域（`mask_px == 0`）根本不建行**——那是「这一帧看不到它」，与「太小」是两件事。
//
// ## 极性与读法（数字本身不裁决；`region_metric.h` 的头注是权威）
//   · `dcr_rms/med` 越大 = 面内细节越多；单独一条上升**不构成**「更好」。
//   · `block32` 越大 = 低频斑驳越多，但它必须与 DCR 并排读（「更平且细节没掉」才是改善）。
//   · `firefly` 全部字段单调越坏。
//   · 三级阶梯的读法：`rtgi_fixed` 差而 `rtgi_diffuse` 好 = 问题在**尾**；两档一起差 =
//     问题在**信号**（`rtgi_diffuse_full` 只是把 `rtgi_diffuse` 上采样，不修内容）。
#include <cstdint>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "region_bands.h"
#include "region_metric.h"

namespace Knodax::imgqa {

/// 占比地板（默认值）：低于它的行不进 stdout 表，仍进 JSON 并带标记。
inline constexpr double kRegionMinShare = 0.005;

/// 一级阶梯 = 一张**已有网格**上的附件读数源（luma 由调用方解好，本层不读盘）。
struct TierInput {
    std::string name;      ///< "rtgi_fixed" / "rtgi_diffuse" / "rtgi_diffuse_full"
    std::string file;      ///< "raw_rtgi_fixed.bin"（只进 JSON 溯源，本层不打开它）
    cv::Mat luma;          ///< CV_32FC1，**本档自己的网格**
    int radiusSmall = 1;   ///< 带通下沿半径（本图像素）
    int radiusBig = 4;     ///< 带通上沿 / 归一分母半径
    int block = 32;        ///< 块 std 的块边长（本图像素）
    bool halfGrid = false; ///< true = 全分辨率掩膜先 2×2 降采样（≥50% 规则）再进本档
};

/// 一行里某一档的读数（全部来自 `region_metric` 的三个算子，本层不加工数值）。
struct TierCell {
    int64_t maskPx = 0;              ///< 本档网格上的命中像素数（降采样后）
    double meanLuma = std::numeric_limits<double>::quiet_NaN();  ///< 本档掩膜内 luma 均值
    DcrResult dcr;
    BlockStdResult blockStd;
    FireflyResult firefly;
};

/// 一行 = 一个材质类 × 一个距离带。
struct RegionRow {
    uint16_t id = 0;
    std::string region;              ///< 图例里的材质类名
    Band band = Band::Near;
    int64_t maskPx = 0;              ///< **全分辨率**网格的命中数（口径见文件头第 1 条）
    double share = 0.0;              ///< maskPx / 全帧像素
    bool belowFloor = false;         ///< share < minShare（只影响上不上 stdout）
    cv::Rect bbox{};                 ///< 全分辨率掩膜的包围盒（裁剪 PNG 用它）
    std::vector<TierCell> tiers;     ///< 与 `TableInput::tiers` 同序
};

/// `measureRegionRows` 的全部入参（一次 = 一帧）。
struct TableInput {
    cv::Mat labels;                                   ///< CV_16UC1
    std::vector<std::pair<uint16_t, std::string>> regions;  ///< (id, 名)，按 id 升序
    cv::Mat distField;                                ///< CV_32FC1，与 labels 同尺寸
    BandCuts cuts;
    std::vector<TierInput> tiers;                     ///< 序 = 表里的列序（阶梯序）
    double minShare = kRegionMinShare;
};

/**
 * 主算子：出**全部非空**行（含 below_floor），行序 = 材质类按 id 升序 → 带按 near/mid/far。
 * 尺寸/类型不符 = 抛（把另一幅的标签混进来 = 整表错位，宁可不出数）。
 */
[[nodiscard]] std::vector<RegionRow> measureRegionRows(const TableInput& in);

/**
 * 档位与 luma 网格是否自洽：`halfGrid` 档说好的「尺寸 = 全分辨率的一半」是否成立。
 * 返回空串 = 一致；否则给可归因文案（仪器层据此拒跑——半径用错档时读数**照样好看**，
 * 这是 `region_metric.h` 变异红线里点名的那一格，只能在这里拦住）。
 */
[[nodiscard]] std::string regionTierGridConsistent(
    const TierInput& tier, const cv::Size& fullSize);

/// 表 → JSON 文本。**不含墙钟时间**（同 `legendJson`：两份 JSON 必须逐字节可比）。
/// `meta` 是调用方给的事实（机位 / 帧目录 / 附件清单指纹），本层不读盘。
struct TableProvenance {
    std::string tag;               ///< 机位名
    std::string labelsPath;        ///< 标签 .bin 绝对路径
    std::string labelsJson;        ///< 图例 .json 绝对路径（区域名的真相源）
    std::string armDir;            ///< 本次测量的帧目录（`--arm` 展开后的那一个）
    int64_t manifestFrame = -1;    ///< 帧目录 manifest 的 frame（回显，不进任何判据）
    std::array<int, 2> fullSize{0, 0};
    std::string distanceSource = "raw_gbuffer_position.bin";
    std::string cameraPosition;    ///< 人读形式（回显，不参与计算：距离在 raw_view 里算完）
    std::string renderOrigin;      ///< 同上
    std::string glbSha256;         ///< 图例 JSON 里带来的 glb 指纹（跨臂对账用）
    double minShare = kRegionMinShare;  ///< 本次实际生效的占比地板（回显，不靠常量猜）
};

/**
 * `regionTableJson` 的额外上下文（切点的来源读数：本层不数像素，那在 raw_view / bands）。
 * `invalidPx` / `validPx` 由仪器层给（它才读过距离场），只回显。
 */
struct TableContext {
    int64_t validPx = 0;
    int64_t invalidPx = 0;
    std::string bandRule;   ///< 档位归属规则原文（写进 JSON 的 `bands.edges`）
    std::string maskRule;   ///< 降采样命中规则原文（写进 JSON 的 `grid` 段）
};

[[nodiscard]] std::string regionTableJson(const std::vector<RegionRow>& rows,
    const std::vector<TierInput>& tiers, const BandCuts& cuts, const TableProvenance& prov,
    const TableContext& ctx);

/// stdout 表：三段（DCR / block32 / firefly），每段把三档**并排**成列。
/// 只打 `!belowFloor` 的行（口径 = 文件头第 3 条）；行序沿用 `rows`。
void printRegionMetricTable(const std::vector<RegionRow>& rows,
    const std::vector<TierInput>& tiers, const BandCuts& cuts);

/**
 * 三级阶梯的**默认档位表**（名字 / 附件文件名 / 半径档 / 网格）。唯一出处：`--capture` 按它
 * 点名要哪几枚 debug 附件，`--labels` 按它排阶梯 —— 两边各写一份就是「采的不是量的那三张」。
 *
 * 序 = 阶梯序（信号 → 时域后 → 交付），`rtgi_fixed` / `rtgi_diffuse` 是**半分辨率**
 * （半径 `(1,2)`）、`rtgi_diffuse_full` 是**全分辨率**（半径 `(1,4)`）。
 * 半径的出处 = `region_metric.h` 头注「域与网格」（两列绝对值不可比，跨表衔接必须重采样）。
 */
/**
 * 一档的**规格**（名字 → 落盘文件名 + 带通半径档 + 网格）。`--tiers` 的合法值只有登记表里的名字。
 *
 * 为什么不让 CLI 直接写「文件 + 半径 + 是否半网格」：那三样决定的是**尺子本身**
 * （`region_metric.h`「域与网格」：半分辨率档与全分辨率档的绝对值不可比，半径档错了同一张图
 * 会读出差一倍的 DCR）。把选择面收成「名字」= 填错尺子这件事在语法上就不存在；
 * 名字不认识 = 抛并列出认识的名字（不是跳过那一档，跳过的表看着仍是完整的）。
 */
struct TierSpec {
    std::string_view name;   ///< 附件名 = manifest 里的名字（`loadFrameLayer` 按它取）
    std::string_view file;   ///< `raw_<name>.bin`（只进 JSON 溯源）
    int radiusSmall = 1;     ///< 带通下沿半径（本图像素）
    int radiusBig = 2;       ///< 带通上沿 / 归一分母半径
    bool halfGrid = true;    ///< true = 半分辨率网格（掩膜先 2×2 ≥50% 降采样）
    /// 这档**声明**的容器格式（`rgba16_sfloat` / `rgba32_sfloat`）。加它的判据不是「顺手多一格」：
    /// `rawViewLuma` 以前只吃 rgba16f，而登记表把 `rtgi_fixed2`（引擎侧 `kRtgiMomentFormat`
    /// = **rgba32_sfloat**）当「全是半分辨率 rgba16f」收着 ⟹ 那一站在表上**从没跑通过**（必抛）。
    /// 现在格式是登记表的**声明**，读回时与容器头逐字对账（`requireLayerFormat`）：读错名字、
    /// 引擎换格式而工具没跟，两处都红，而不是「字节数不符」那种看着像文件坏了的错。
    std::string_view format = "rgba16_sfloat";
};

/// 认识的全部档位（**前三枚 = 默认阶梯**，其余是同一条链上更上游 / 中段的面，须先用
/// `--attachments` 点名采过才进得了表）。顺序有含义：JSON 里的 `tiers` 就按它排。
[[nodiscard]] const std::vector<TierSpec>& regionTierRegistry();

/// 容器头的格式与这一档**声明**的格式不符 = 返回一句归因（空串 = 通过）。
/// 为什么住在登记表这一侧而不是调用方：名字→格式这条事实只有一个主人 = `regionTierRegistry()`
/// （调用方各写一份 `== 「rgba16_sfloat」` 就是第二份真相，而且正是这次抓到的错法）。
[[nodiscard]] std::string regionTierFormatError(
    const std::string& name, const std::string& actualFormat);

/// 按名字装配阶梯（保持给定顺序；重名抛、不认识抛）。
[[nodiscard]] std::vector<TierInput> regionTiersFromNames(const std::vector<std::string>& names);

[[nodiscard]] std::vector<TierInput> regionDefaultLadder();

}  // namespace Knodax::imgqa
