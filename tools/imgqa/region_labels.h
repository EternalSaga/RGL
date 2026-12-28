#pragma once
//
// region_labels.h —— 把「按材质分割」做成**标签图 + 区域清单**的纯度量层
// （无 IO、无引擎、除 OpenCV 外无依赖；先例 = `region_metric.h` 那条「口径 vs 仪器」的缝）。
//
// ## 这一层答的问题，与它不答的问题
//
// 输入 = 一张 objectID 图（`decodeObjectId` 的产物）+ 那份 glb 的 primitive 表
// （`parseGlbPrimitives` 的产物）+ 一张规则表；输出 = 一张 `CV_16UC1` 标签图 + 一份图例。
// 它**只回答**「这一格的材质属于哪一类」，不回答：
//   · 「这一类里有多少细节 / 多少噪声」——那是 `region_metric.{h,cpp}` 的事（它吃掩膜，
//     本层生产掩膜的来源），也**不回答**「这一类好不好看」（本轮刻意不出画质指标）；
//   · 「材质名是什么」——那是 `material_attribution.{h,cpp}` 的事（objectID → 名字的映射链
//     只有一份，本层只消费它给的 `GlbPrim`，🔴 不再写第二份 glb 解析）；
//   · 「规则表长什么样、从哪读」——数据住 `tools/imgqa/data/regions.lua`，装载与严格键校验
//     在**仪器层**（`regions.cpp`），本层的入参已经是 `std::vector<RegionRule>`。
// 这条缝的判据是**输入输出类型 + 改动原因**：改「分类语义 / 覆盖率口径 / 色板」只动这里；
// 改「跑哪台引擎、哪个位姿、产物落哪」只动仪器层。两族改动不互相淹。
//
// ## 三条承重口径（改了它们 = 改了所有下游读数）
//
//   1. **规则顺序 = 优先级，第一条命中即定类**（不是"最-specific 命中"）。理由：子串匹配
//      没有可靠的具体度排序（`Pavement_` 与 `Pavement_Ground_Wet` 谁更具体要人判断），
//      而"人判断"在数据上不可区分于"写错了"。表里把 wet 排在 dry 之前是**表的责任**，
//      本层只保证"按表序求第一条"。
//   2. **`other` 是图例里的正式一行**（id = 规则条数 + 1），不是"剩下的不管"。
//      没这一行，"规则漏了什么"就只能在图上肉眼找；有了它，`other` 的像素数与 top 材质名
//      就是规则表的缺口清单（仪器层每次都要打）。
//   3. **`share` 的分母 = 全帧像素**（不是"有 id 的像素"）。区域清单是**占屏比**清单，
//      天空/未分类也算屏幕；覆盖率（id≠0 占比）另出一列，两者不混。
//
// ## objectID 越界为什么单列一条计数
//
// objectID = 引擎分配的全局 primitive 序，而 `parseGlbPrimitives` 按 mesh-major /
// primitive-minor 摊平。两边序一旦不同，**名字会全部安错而数字照样好看**（`material_attribution.h`
// 头注同一条纪律）。本层把「id ≥ prims.size()」的像素数单独报出来（并把它们记成
// `unnamed#<oid>` 进 `other`）：这不是分类问题，是**映射链断了**的警报。
//
#include <cstdint>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "material_attribution.h"

namespace Knodax::imgqa {

/// 一条区域规则：区域名 + 「材质名命中其中任一子串就算这一类」的集合。
/// 🔴 没有 `depthBand` 字段 = 本轮只按材质分。加了没人消费的键就是"配置里写了、没人读"。
struct RegionRule {
    std::string name;
    std::vector<std::string> matchAny;
};

/// `regionIndexOfMaterial` 的"都不命中"哨兵。
inline constexpr size_t kNoRegion = static_cast<size_t>(-1);

/// `other` 这一行的固定区域名（图例里恒在最后）。
[[nodiscard]] const std::string& otherRegionName();

/// 该材质命中的**第一条**规则下标（按表序）；都不命中 = `kNoRegion`。
/// 大小写敏感子串匹配；空子串按"不命中"处理（空串会吃掉全部材质 = 一条规则变成总闸）。
[[nodiscard]] size_t regionIndexOfMaterial(const std::string& material,
    const std::vector<RegionRule>& rules);

/// 一个材质在本帧/本表里的像素账（`legend[].materialPx` 与"glb 里哪些材质没有规则"都吃它）。
struct MaterialPixels {
    std::string material;
    int64_t pixels = 0;
    int64_t prims = 0;  ///< 计入本行的 glb primitive 条数（`materialPx` 只数本帧有像素的）
};

/// 图例里的一行 = 一条规则（或最后那条 `other`）。
struct RegionLegend {
    uint16_t id = 0;               ///< 标签图里的值；0（未分类/天空）不进这张表
    std::string name;
    bool isOther = false;          ///< true = `other`（缺口桶，不是规则行）
    std::vector<std::string> materials;  ///< 归到本区域的材质名（升序去重，**含本帧 0 像素的**）
    ///< 本帧**有像素**的材质逐条账（按像素降序）。加这一列的判据 = 没有它，「这个区域里是谁在
    /// 占面积」只能再写一遍 /tmp 里的 Python 去解码 object_id（skill `kdx-diag` 点名的病）。
    std::vector<MaterialPixels> materialPx;
    int64_t pixels = 0;
    double share = 0.0;            ///< pixels / **全帧**像素
    cv::Rect bbox{};               ///< 像素包围盒（x,y,w,h）；空区域 = cv::Rect()
    /// 彩色分割图上这一类的颜色（BGR）。**按名字定色**，不按 id：规则表插一条新类会让
    /// 后续 id 整体后移，按 id 取色会让「同一块区域在两版图里颜色不同」——读图的人（和
    /// 多模态）会把颜色当成区域身份，颜色一漂，跨版本的图就不能并排读了。
    cv::Vec3b color{24, 24, 24};
};

/// 一次分割的全部产物（标签图 + 图例 + 三笔覆盖率账）。
struct Labeling {
    cv::Mat labels;                ///< CV_16UC1，0 = 未分类/天空，1..N = 区域
    std::vector<RegionLegend> legend;            ///< 按 id 升序，最后一条恒是 `other`
    ///< glb 里**不被任何规则命中**的材质（含本帧 0 像素的）= 规则表的全量缺口，按像素降序。
    ///< ⚠ 与 `legend[other].materialPx` 的分工：那份只数**本帧有像素**的（是测量），这一份数
    /// **整张表覆盖不到的材质**（是缺口），两个数问的不是一个问题。
    std::vector<MaterialPixels> unmatchedMaterials;
    int64_t totalPixels = 0;    ///< 全帧像素（share 的分母）
    int64_t idPixels = 0;       ///< objectID ≠ 0 的像素数（全帧覆盖率分子）
    int64_t idOutOfRange = 0;   ///< objectID ≥ prims.size() 的像素数（映射链断了的警报）
    int64_t labeledPixels = 0;  ///< labels ≠ 0 的像素数 = 各区域 pixels 之和（对账用）
};

/**
 * 主算子：objectID 图 + glb primitive 表 + 规则表 → 标签图 + 图例 + 账。
 *
 * @param ids   CV_32SC1（`decodeObjectId` 产物；0 = 背景/天空，不参与材质匹配）
 * @param prims `parseGlbPrimitives` 产物（下标 = objectSlot = **objectID 减 1**，见 `oidSlot`）
 * @param rules 规则表（表序 = 优先级；可以为空 = 全部进 `other`，那是合法的"先看有哪些材质"）
 * @throws ids 类型/形状不符、规则名重复、区域条数超过 16 位标签能装下的上限
 */
[[nodiscard]] Labeling labelRegions(const cv::Mat& ids, const std::vector<GlbPrim>& prims,
    const std::vector<RegionRule>& rules);

/// id → 固定颜色（BGR）。同一个 id **永远**同一个颜色（跨机位、跨轮次可比）；0 = 近黑。
[[nodiscard]] cv::Vec3b labelColor(uint16_t id);

/// 图例里 `other` 那一行（缺口桶）；没有则 nullptr。表里打「other 的 top 材质」只吃它的
/// `materialPx`，不再另存一份别的账。
[[nodiscard]] const RegionLegend* otherLegendOf(const Labeling& lab);

/// 标签图 → 8UC3 彩色图（给肉眼/多模态读；数值判据一律吃 `.bin`，不吃这张图）。
/// 标签图 → BGR 彩色图。颜色取自 `legend`（每行自带 `color`），**不再按下标查固定色板**：
/// 规则表加一条类时色板下标会整体后移，图例与图上颜色就会错位（实测发生过：`wood_fabric`
/// 插进第 5 席后，金属被画成了自发光色）。图例里没有的 id 走黄金角兜底。
[[nodiscard]] cv::Mat colorizeLabels(
    const cv::Mat& labels, const std::vector<RegionLegend>& legend);

/// `legendJson` 的元信息（产物指纹）。字段全是**调用方给的事实**，本层不读盘、不起引擎。
struct RegionProvenance {
    std::string tag;               ///< 产物名里的 `<tag>`
    std::string glbPath;           ///< glb 绝对路径（材质名的唯一真相源）
    int64_t glbBytes = 0;
    std::string glbSha256;         ///< 全量十六进制（481 MB 的文件，图例里只截前 16 位）
    std::string rulesPath;         ///< 规则表文件路径
    std::string configDir;         ///< 这次跑的是哪份配置（本轮 object_id 与 GI 门无关，仍要回显）
    std::string poseSource;        ///< 位姿来源（manifest 路径 / 机位预设名）
    std::array<double, 3> position{};
    std::array<double, 3> target{};
    double fovDegrees = 0.0;
    int64_t manifestFrame = -1;    ///< manifest 里的帧号（无则 -1；只回显，不进锚点，理由见仪器层头注）
    int64_t captureFrame = -1;     ///< 实际采集所在的绝对帧号
    std::array<int, 2> size{0, 0};
};

/// 图例 + 规则表原文 + 指纹 → JSON 文本。**不含墙钟时间**：两份 JSON 必须逐字节可比，
/// 否则"同一位姿建两遍"的对账会被时间戳自己弄红。
[[nodiscard]] std::string legendJson(const Labeling& lab, const std::vector<RegionRule>& rules,
    const RegionProvenance& prov);

}  // namespace Knodax::imgqa
