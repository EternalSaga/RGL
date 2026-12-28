//
// region_labels.cpp —— 「按材质分割 → 标签图 + 图例」的实现（口径与红线 → `region_labels.h`）。
//
// 本文件重复一遍不能改的两条：
//   1. 规则**按表序**求第一条命中（不是"最具体"命中）——排序的活儿归数据档，不归这里；
//   2. `other` 是图例的正式一行，且必须带像素数与材质清单——它是规则表的缺口清单。
//
#include "region_labels.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Knodax::imgqa {
namespace {

using nlohmann::json;

/// 固定色板的前 12 席（BGR）。为什么是手挑的 12 色而不是程序生成：这张图是**给人眼/多模态**
/// 读的分割图，相邻类别（湿面 / 干面都是灰调）必须在屏幕上分得开；生成色板会撞色，
/// 而"两块看起来一样"在读图时会被误读成"两类本来就一样"。第 13 席起走 `labelColor` 的
/// 黄金角生成（类别数早就超过 12 说明规则表已经在细分，肉眼区分不再是主要读法）。
const cv::Vec3b kPalette[] = {
    { 47, 128, 222 },   // 1 湿面：钢蓝
    { 96, 165, 214 },   // 2 干面：沙棕
    { 74, 193, 82 },    // 3 植被：绿
    { 200, 200, 232 },  // 4 矿物墙：浅灰蓝
    { 158, 158, 158 },  // 5 金属：中灰
    { 62, 92, 245 },    // 6 自发光：橙红
    { 226, 158, 92 },   // 7 玻璃：青
    { 134, 72, 186 },   // 8 紫
    { 64, 64, 224 },    // 9 玫红
    { 190, 210, 90 },   // 10 黄绿
    { 235, 140, 60 },   // 11 天蓝
    { 110, 220, 235 },  // 12 淡黄
};

/// 未分类 / 天空 = 标签 0 的颜色（近黑，但留 24 让"黑"不与任何类别色重合）。
/// 不是 `constexpr`：`cv::Vec` 带非 constexpr 构造函数（OpenCV 的 `Matx` 基类），只能 `const`。
const cv::Vec3b kUnlabeledColor { 24, 24, 24 };

/// 黄金角取色（色板容量之外的 id）。H 步进 137.5°、S/V 固定 ⟹ 相邻 id 的颜色在色轮上离得最远。
/// 自己写 HSV→RGB 而不调 `cv::cvtColor(HSV2BGR)`：那条路的 H 域是 [0,179]（OpenCV 把 8 位
/// H 折半存），差一个 2 倍是**静默**的色差，而这里的颜色是图例的一部分，必须算得明白。
cv::Vec3b hueColor(double hueDeg)
{
    constexpr double kValue = 0.85 * 255.0;
    constexpr double kSat = 0.85;
    const double h = std::fmod(hueDeg < 0 ? hueDeg + 360.0 : hueDeg, 360.0) / 60.0;
    const double c = kValue * kSat;
    const double x = c * (1.0 - std::abs(std::fmod(h, 2.0) - 1.0));
    const double m = kValue - c;
    const int sector = std::min(5, static_cast<int>(h));  // h==6.0（hue=360）夹回 5
    const double rgb[6][3] = { { c, x, 0 }, { x, c, 0 }, { 0, c, x },
        { x, 0, c }, { 0, x, c }, { c, 0, x } };
    return { static_cast<uchar>(rgb[sector][2] + m), static_cast<uchar>(rgb[sector][1] + m),
        static_cast<uchar>(rgb[sector][0] + m) };
}

/// 像素降序、同像素按名字升序（`other` 的 top 材质与"规则全量缺口"两份账共用这一把尺子，
/// 两处各自排序 = 两份表看着可比、其实不同序）。
std::vector<MaterialPixels> sortedByPixels(const std::map<std::string, MaterialPixels>& agg)
{
    std::vector<MaterialPixels> rows;
    rows.reserve(agg.size());
    for (const auto& [name, m]: agg)
        rows.push_back(m);
    std::sort(rows.begin(), rows.end(), [](const MaterialPixels& a, const MaterialPixels& b) {
        if (a.pixels != b.pixels)
            return a.pixels > b.pixels;
        return a.material < b.material;
    });
    return rows;
}

/// bbox 累加器（逐像素只更新 min/max，最后一次性折成 cv::Rect；空区域 = cv::Rect()）。
struct BBox {
    int x0 = INT_MAX, y0 = INT_MAX, x1 = -1, y1 = -1;
    void add(int x, int y)
    {
        x0 = std::min(x0, x);
        y0 = std::min(y0, y);
        x1 = std::max(x1, x);
        y1 = std::max(y1, y);
    }
    [[nodiscard]] cv::Rect rect() const
    {
        return x1 < x0 || y1 < y0 ? cv::Rect{}
                                  : cv::Rect{x0, y0, x1 - x0 + 1, y1 - y0 + 1};
    }
};

/// 一条规则的命中累加器（像素数 + bbox + 材质清单）。
struct RegionAcc {
    int64_t pixels = 0;
    BBox box;
};

/// 规则名不许重复：两条同名规则的图例会被读成"同一类被算了两次"，而标签图分不出来。
void requireRuleNamesDistinct(const std::vector<RegionRule>& rules)
{
    std::set<std::string> seen;
    for (const auto& r: rules) {
        if (r.name.empty())
            throw std::runtime_error("region_labels：规则表里有**空名**的区域（图例无名可指）");
        if (r.name == otherRegionName())
            throw std::runtime_error("region_labels：规则表里有一条区域名叫 other —— 它是缺口桶的"
                                     "保留名，自己登记会变成两条 other");
        if (!seen.insert(r.name).second)
            throw std::runtime_error("region_labels：规则表里有两条同名区域 " + r.name);
    }
}

/// objectID → 该 id 的标签值（越界的 id 不进这张表，由调用侧按 `other` 处理）。
std::vector<uint16_t> labelByOid(const std::vector<GlbPrim>& prims,
    const std::vector<RegionRule>& rules)
{
    std::vector<uint16_t> out(prims.size(), 0);
    for (size_t i = 0; i < prims.size(); ++i) {
        const size_t hit = regionIndexOfMaterial(prims[i].material, rules);
        out[i] = hit == kNoRegion ? 0 : static_cast<uint16_t>(hit + 1);
    }
    return out;
}

/// 逐像素写标签 + 记账（id 的像素数 / 各区域像素数与 bbox / 三笔覆盖率账）。
struct ScanTotals {
    int64_t idPixels = 0;
    int64_t idOutOfRange = 0;
};

/// 单格 id → 标签值（顺带把"这一格是越界 id"报出来）。
/// 抽出来不是为了好看：内联版让 `writeLabels` 的认知复杂度到 16（>15 警告线），而这段
/// 「三种 id 落三种标签」的分支正是最容易看错的地方——单独一个函数它才有自己的断言落点。
uint16_t labelOfOid(int32_t oid, const std::vector<uint16_t>& oidLabel, uint16_t otherId,
    bool& outOfRange)
{
    outOfRange = false;
    // objectID = objectSlot + 1（见 material_attribution.h 的 oidInRange/oidSlot）。
    if (oidInRange(oid, oidLabel.size())) {
        const uint16_t label = oidLabel[oidSlot(oid)];
        if (label != 0)
            return label;
    } else {
        outOfRange = true;  // id 超出 [1, prims.size()] ⟹ objectID 序与 glb 摊平序不一致
    }
    return otherId;  // 材质没被任何规则命中（或越界）⟹ other
}

/// 单遍扫描：`ids` → `labels`（0 保持 0；越界 id 记 `other`）。越界 id 的像素数按 id 记账，
/// 事后折成 `unnamed#<oid>` 进 `other` 的材质清单（`material_attribution.cpp` 同一条纪律）。
ScanTotals writeLabels(const cv::Mat& ids, const std::vector<uint16_t>& oidLabel, uint16_t otherId,
    cv::Mat& labels, std::map<int32_t, int64_t>& pixelsByOid, std::vector<RegionAcc>& acc)
{
    ScanTotals totals;
    for (int r = 0; r < ids.rows; ++r) {
        const int32_t* ip = ids.ptr<int32_t>(r);
        uint16_t* lp = labels.ptr<uint16_t>(r);
        for (int c = 0; c < ids.cols; ++c) {
            const int32_t oid = ip[c];
            if (oid <= 0)
                continue;  // 0 = 背景/天空：没有 primitive 写进这一格，不属于任何区域
            ++totals.idPixels;
            ++pixelsByOid[oid];
            bool outOfRange = false;
            const uint16_t label = labelOfOid(oid, oidLabel, otherId, outOfRange);
            if (outOfRange)
                ++totals.idOutOfRange;
            lp[c] = label;
            RegionAcc& a = acc[label - 1];
            ++a.pixels;
            a.box.add(c, r);
        }
    }
    return totals;
}

/// 逐区域「本帧哪个材质占了多少像素」的账（按 oid 汇总后折到材质名；越界 id 记
/// `unnamed#<oid>`，与 `material_attribution.cpp` 同一个表示）。
/// 每个区域一份，含 `other` ——「这个区域里是谁在占面积」必须有落盘的载体，否则每批都要
/// 再写一遍解码 object_id 的 /tmp 脚本（skill `kdx-diag` 点名的病）。
std::vector<std::vector<MaterialPixels>> materialPxByRegion(
    const std::map<int32_t, int64_t>& pixelsByOid, const std::vector<GlbPrim>& prims,
    const std::vector<RegionRule>& rules, uint16_t otherId)
{
    std::vector<std::map<std::string, MaterialPixels>> agg(rules.size() + 1);  // 下标 id-1
    for (const auto& [oid, px]: pixelsByOid) {
        const bool known = oidInRange(oid, prims.size());
        const std::string mat = known ? prims[oidSlot(oid)].material
                                      : "unnamed#" + std::to_string(oid);
        const size_t hit = known ? regionIndexOfMaterial(mat, rules) : kNoRegion;
        const uint16_t id = hit == kNoRegion ? otherId : static_cast<uint16_t>(hit + 1);
        MaterialPixels& m = agg[id - 1][mat];
        m.material = mat;
        m.pixels += px;
        ++m.prims;  // 有像素的 oid 条数（= 本帧可见的 primitive 条数）
    }
    std::vector<std::vector<MaterialPixels>> out;
    out.reserve(agg.size());
    for (auto& byMat : agg)
        out.push_back(sortedByPixels(byMat));
    return out;
}

/// glb 里**没有任何规则**收留的材质（含本帧 0 像素的）= 规则表的全量缺口。
/// 只数像素为 0 的行同样有用：它告诉下一轮"这张表离覆盖整个场景还差哪些条"。
std::vector<MaterialPixels> unmatchedMaterialRows(
    const std::vector<GlbPrim>& prims, const std::map<int32_t, int64_t>& pixelsByOid,
    const std::vector<RegionRule>& rules)
{
    std::map<std::string, MaterialPixels> agg;
    for (const auto& g: prims) {
        if (regionIndexOfMaterial(g.material, rules) != kNoRegion)
            continue;
        MaterialPixels& m = agg[g.material];
        m.material = g.material;
        ++m.prims;
    }
    // 像素数按 oid 归到材质名（越界 id 不在这张表里：它们已经有 unnamed# 那一行）
    for (size_t oid = 0; oid < prims.size(); ++oid) {
        const auto it = pixelsByOid.find(static_cast<int32_t>(oid));
        if (it == pixelsByOid.end())
            continue;
        const auto aggIt = agg.find(prims[oid].material);
        if (aggIt != agg.end())
            aggIt->second.pixels += it->second;
    }
    return sortedByPixels(agg);
}

/// 语义色 = **按区域名**固定（见 `RegionLegend::color` 的理由）。
/// 未登记的名字走「名字哈希 → 黄金角」：稳定（同一次构建、跨进程同值）且与规则表顺序无关，
/// 所以规则表插入新类时，**已有类的颜色不会变**。
cv::Vec3b colorForRegion(std::string_view name)
{
    struct NamedColor {
        std::string_view name;
        cv::Vec3b bgr;
    };
    static const NamedColor kNamed[] = {
        { "pavement_wet", { 47, 128, 222 } },   // 钢蓝
        { "pavement_dry", { 96, 165, 214 } },   // 沙棕
        { "foliage", { 74, 193, 82 } },         // 绿
        { "wall_mineral", { 200, 200, 232 } },  // 浅灰蓝
        { "wood_fabric", { 40, 170, 250 } },    // 芥黄（与沙棕/橙红都拉开）
        { "metal", { 158, 158, 158 } },         // 中灰
        { "emissive", { 230, 60, 230 } },       // 品红（与"其它"的砖红拉开）
        { "glass", { 226, 158, 92 } },          // 青
        { "other", { 60, 60, 170 } },           // 砖红（缺口桶）
    };
    for (const auto& c: kNamed)
        if (c.name == name)
            return c.bgr;
    // FNV-1a：不依赖 std::hash 的实现差异（同一张图要在不同机器上出同一个颜色）。
    uint32_t h = 2166136261u;
    for (const char ch: name)
        h = (h ^ static_cast<uint8_t>(ch)) * 16777619u;
    return hueColor(static_cast<double>(h % 3600u) / 10.0);
}

/// 图例的一行（区域材质名 = 该区域在 glb 里的全部材质，不按本帧可见性筛 ——
/// 它是**分类定义**的回显，不是统计；本帧谁有像素由 px 列说话）。
RegionLegend legendRow(size_t ruleIndex, const std::vector<RegionRule>& rules,
    const std::vector<RegionAcc>& acc, const std::vector<GlbPrim>& prims, int64_t totalPixels)
{
    RegionLegend row;
    row.id = static_cast<uint16_t>(ruleIndex + 1);
    row.name = rules[ruleIndex].name;
    row.color = colorForRegion(row.name);
    const RegionAcc& a = acc[row.id - 1];
    row.pixels = a.pixels;
    row.share = totalPixels > 0 ? static_cast<double>(a.pixels)
                                      / static_cast<double>(totalPixels)
                                : 0.0;
    row.bbox = a.box.rect();
    std::set<std::string> names;
    for (const auto& g: prims)
        if (regionIndexOfMaterial(g.material, rules) == ruleIndex)
            names.insert(g.material);
    row.materials.assign(names.begin(), names.end());
    return row;
}

/// `other` 那一行的 bbox/像素直接吃累加器；材质清单与逐材质像素由调用侧从
/// `materialPxByRegion` 的那一份填（区域行与缺口桶共用同一个算子，不分两条路）。
RegionLegend otherLegendRow(uint16_t otherId, const std::vector<RegionAcc>& acc,
    int64_t totalPixels)
{
    RegionLegend row;
    row.id = otherId;
    row.name = otherRegionName();
    row.isOther = true;
    row.color = colorForRegion(row.name);
    const RegionAcc& a = acc[otherId - 1];
    row.pixels = a.pixels;
    row.share = totalPixels > 0 ? static_cast<double>(a.pixels)
                                      / static_cast<double>(totalPixels)
                                : 0.0;
    row.bbox = a.box.rect();
    return row;
}

json bboxJson(const cv::Rect& r)
{
    return json{ { "x", r.x }, { "y", r.y }, { "w", r.width }, { "h", r.height } };
}

json materialRowsJson(const std::vector<MaterialPixels>& rows)
{
    json out = json::array();
    for (const auto& m: rows)
        out.push_back(
            json { { "material", m.material }, { "px", m.pixels }, { "prims", m.prims } });
    return out;
}

json legendJsonArray(const std::vector<RegionLegend>& legend)
{
    json out = json::array();
    for (const auto& r: legend) {
        char hex[8] = {};
        std::snprintf(hex, sizeof hex, "#%02X%02X%02X", static_cast<int>(r.color[2]),
            static_cast<int>(r.color[1]), static_cast<int>(r.color[0]));
        out.push_back(json { { "id", r.id }, { "name", r.name }, { "other", r.isOther },
            { "color", hex }, { "px", r.pixels }, { "share", r.share },
            { "bbox", bboxJson(r.bbox) }, { "materials", r.materials },
            { "materialPx", materialRowsJson(r.materialPx) } });
    }
    return out;
}

json rulesJson(const std::vector<RegionRule>& rules)
{
    json out = json::array();
    for (const auto& r: rules)
        out.push_back(json { { "name", r.name }, { "match", r.matchAny } });
    return out;
}

}  // namespace

const std::string& otherRegionName()
{
    static const std::string kName = "other";
    return kName;
}

size_t regionIndexOfMaterial(const std::string& material, const std::vector<RegionRule>& rules)
{
    for (size_t i = 0; i < rules.size(); ++i)
        for (const auto& sub: rules[i].matchAny) {
            if (sub.empty())
                continue;  // 空子串会吃掉全部材质（一条规则变成总闸），按不命中处理
            if (material.find(sub) != std::string::npos)
                return i;
        }
    return kNoRegion;
}

Labeling labelRegions(const cv::Mat& ids, const std::vector<GlbPrim>& prims,
    const std::vector<RegionRule>& rules)
{
    if (ids.empty() || ids.type() != CV_32SC1)
        throw std::runtime_error("labelRegions：ids 必须是**非空** CV_32SC1（decodeObjectId 的产物）");
    if (prims.empty())
        throw std::runtime_error("labelRegions：glb primitive 表为空 —— 没有映射就没有分类，"
                                 "这里拒绝给一张全 other 的标签冒充结果");
    if (rules.size() + 1 > std::numeric_limits<uint16_t>::max())
        throw std::runtime_error("labelRegions：区域条数超过 16 位标签装得下的上限");
    requireRuleNamesDistinct(rules);

    const uint16_t otherId = static_cast<uint16_t>(rules.size() + 1);
    Labeling out;
    out.totalPixels = static_cast<int64_t>(ids.total());
    std::vector<RegionAcc> acc(otherId);  // 下标 id-1；id 0 不使用
    std::map<int32_t, int64_t> pixelsByOid;

    cv::Mat labels = cv::Mat::zeros(ids.size(), CV_16UC1);
    const auto oidLabel = labelByOid(prims, rules);
    const ScanTotals totals = writeLabels(ids, oidLabel, otherId, labels, pixelsByOid, acc);
    out.idPixels = totals.idPixels;
    out.idOutOfRange = totals.idOutOfRange;
    out.labels = labels;

    // 逐区域的材质像素账（含 other）。**先算它**：图例的每一行都要挂上自己那份，
    // `other` 的材质清单也从这里取，不留两份"谁属于哪一类"的算法。
    auto matPx = materialPxByRegion(pixelsByOid, prims, rules, otherId);
    for (size_t i = 0; i < rules.size(); ++i)
        out.legend.push_back(legendRow(i, rules, acc, prims, out.totalPixels));
    out.legend.push_back(otherLegendRow(otherId, acc, out.totalPixels));
    for (size_t i = 0; i < out.legend.size(); ++i)
        out.legend[i].materialPx = std::move(matPx[i]);

    out.unmatchedMaterials = unmatchedMaterialRows(prims, pixelsByOid, rules);
    // `other` 行的材质清单 = 本帧有像素的材质 ∪ glb 里没有任何规则收留的材质（后者含本帧
    // 0 像素的）。像素账在 materialPx 里，这里只补"这一类由谁组成"。
    {
        std::set<std::string> names;
        for (const auto& m : out.legend.back().materialPx)
            names.insert(m.material);
        for (const auto& m : out.unmatchedMaterials)
            names.insert(m.material);
        out.legend.back().materials.assign(names.begin(), names.end());
    }
    // 独立第二遍数出来的"有多少格被贴了标签"：与 idPixels 不等 ⟹ 写标签那条路有问题
    //（逐像素只扫一遍的话，这一列就只是 idPixels 的副本，对账当场失效）。
    out.labeledPixels = cv::countNonZero(out.labels != 0);
    return out;
}

const RegionLegend* otherLegendOf(const Labeling& lab)
{
    for (const auto& r : lab.legend)
        if (r.isOther)
            return &r;
    return nullptr;
}

cv::Vec3b labelColor(uint16_t id)
{
    if (id == 0)
        return kUnlabeledColor;
    const size_t n = sizeof kPalette / sizeof kPalette[0];
    if (id <= n)
        return kPalette[id - 1];
    return hueColor(static_cast<double>(id) * 137.50885);
}

cv::Mat colorizeLabels(const cv::Mat& labels, const std::vector<RegionLegend>& legend)
{
    if (labels.empty() || labels.type() != CV_16UC1)
        throw std::runtime_error("colorizeLabels：输入必须是非空 CV_16UC1 标签图");
    cv::Mat bgr(labels.size(), CV_8UC3);
    std::vector<cv::Vec3b> cache(65536);
    for (size_t i = 0; i < cache.size(); ++i)
        cache[i] = labelColor(static_cast<uint16_t>(i));
    // 图例是颜色的唯一来源：下标色板只兜底图例里没有的 id（正常不会出现）。
    for (const auto& r: legend)
        if (r.id != 0)
            cache[r.id] = r.color;
    for (int r = 0; r < labels.rows; ++r) {
        const uint16_t* lp = labels.ptr<uint16_t>(r);
        cv::Vec3b* op = bgr.ptr<cv::Vec3b>(r);
        for (int c = 0; c < labels.cols; ++c)
            op[c] = cache[lp[c]];
    }
    return bgr;
}

std::string legendJson(const Labeling& lab, const std::vector<RegionRule>& rules,
    const RegionProvenance& prov)
{
    const json j{ { "tag", prov.tag },
        { "size", json { { "width", prov.size[0] }, { "height", prov.size[1] } } },
        { "pose", json { { "source", prov.poseSource },
                         { "position", prov.position },
                         { "target", prov.target },
                         { "fovDegrees", prov.fovDegrees } } },
        { "frame",
            json { { "manifest", prov.manifestFrame }, { "capture", prov.captureFrame } } },
        { "config", prov.configDir },
        { "labels", json { { "dtype", "CV_16UC1" }, { "byteOrder", "little-endian" },
            { "bytesPerPixel", 2 }, { "layout", "row-compact，无文件头（尺寸见本文件 size 键）" },
            { "unlabeled", "0 = 未分类/天空" } } },
        { "glb", json { { "path", prov.glbPath }, { "bytes", prov.glbBytes },
            { "sha256", prov.glbSha256 }, { "sha256Prefix16", prov.glbSha256.substr(0, 16) } } },
        { "rules", json { { "path", prov.rulesPath }, { "order", "优先级：第一条命中即定类" },
            { "table", rulesJson(rules) } } },
        { "coverage", json { { "totalPixels", lab.totalPixels }, { "idPixels", lab.idPixels },
            { "idShare", lab.totalPixels > 0
                             ? static_cast<double>(lab.idPixels)
                                   / static_cast<double>(lab.totalPixels)
                             : 0.0 },
            { "idOutOfRange", lab.idOutOfRange }, { "labeledPixels", lab.labeledPixels } } },
        { "legend", legendJsonArray(lab.legend) },
        { "unmatchedMaterials", materialRowsJson(lab.unmatchedMaterials) } };
    return j.dump(1);
}

}  // namespace Knodax::imgqa
