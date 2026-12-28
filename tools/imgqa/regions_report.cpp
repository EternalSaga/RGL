//
// regions_report.cpp —— `imgqa regions` 的报告面（表 / 审计行 / 读法行）。
// 缝与触发点（职责边界 + 贴墙的行数）→ `regions_report.h` 头注。
//
// 本文件**不碰引擎、不读盘、不起进程**：输入只有 `Labeling`（`region_labels.cpp` 的产物）+
// 规则表 + glb 材质表。因此"表长什么样"这件事可以脱离 GPU 单独改、单独读。
//
#include "regions_report.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

/// `other` 的 top 材质打印条数（问的是"规则漏了什么"，10 条够看清缺口在哪；
/// 全量清单一直在 JSON 的 `legend[].materialPx` 与 `unmatchedMaterials` 里，表只是摘要）。
constexpr size_t kOtherTopN = 10;

double ratio(int64_t num, int64_t den)
{
    return den > 0 ? static_cast<double>(num) / static_cast<double>(den) : 0.0;
}

std::string pct(double v)
{
    char b[32];
    std::snprintf(b, sizeof b, "%.3f%%", v * 100.0);
    return b;
}

std::string bboxText(const cv::Rect& r)
{
    return "[" + std::to_string(r.x) + "," + std::to_string(r.y) + ","
        + std::to_string(r.width) + "," + std::to_string(r.height) + "]";
}

/// 终端显示宽度（UTF-8 首字节 ≥ 0xE0 算 2 列）。表头是中文，按**字节**补空格会让表头少跑
/// 十几个空格、看起来像错列；数据行是 ASCII 所以只有表头需要它。口径与 `cli.cpp` 的
/// `displayWidth` 同一条（那枚是 CLI 注册表私有的匿名实现，这里不跨 TU 复用）。
size_t displayWidth(const std::string& s)
{
    size_t w = 0;
    for (const unsigned char ch : s) {
        if ((ch & 0xC0) == 0x80)
            continue;  // 续字节
        w += ch >= 0xE0 ? 2 : 1;
    }
    return w;
}

/// 按显示宽度左对齐补空格（表头专用）。
std::string pad(const std::string& s, size_t width)
{
    return displayWidth(s) >= width ? s : s + std::string(width - displayWidth(s), ' ');
}

void printLegendRow(const RegionLegend& r)
{
    std::string name = r.name + (r.isOther ? "*" : "");
    if (name.size() > 16)
        name = name.substr(0, 13) + "...";
    std::printf("    %-16s %10lld %8s  %-22s %7zu\n", name.c_str(),
        static_cast<long long>(r.pixels), pct(r.share).c_str(), bboxText(r.bbox).c_str(),
        r.materials.size());
}

void printCoverageLine(const Labeling& lab)
{
    std::printf("    %s %lld px ｜ %s %s（%lld px）｜ %s %lld px ｜ %s %lld px\n", "全帧",
        static_cast<long long>(lab.totalPixels), "objectID 覆盖",
        pct(ratio(lab.idPixels, lab.totalPixels)).c_str(), static_cast<long long>(lab.idPixels),
        "id 越界", static_cast<long long>(lab.idOutOfRange), "标签非零",
        static_cast<long long>(lab.labeledPixels));
}

/// 各区域的**头号材质**（以及"这个区域里还有几个材质"）。
/// 区域表只出区域级数字，而「这块区域里到底是谁在占面积」必须有落盘的载体——否则下一批又会
/// 回到 /tmp 里现写一份解码 object_id 的脚本（skill `kdx-diag` 点名的病）。全量逐材质账在
/// JSON 的 `materialPx` 里，这里只打每区一条。
void printRegionHeadlines(const Labeling& lab)
{
    std::printf("    各区域的头号材质（占比 = 该材质 / 本区域像素；全量账见 JSON 的 materialPx）：\n");
    for (const auto& r : lab.legend) {
        if (r.materialPx.empty()) {
            std::printf("      %s %s 本帧 0 像素（bbox = %s）\n", pad(r.name, 16).c_str(),
                "——", bboxText(r.bbox).c_str());
            continue;
        }
        const MaterialPixels& m = r.materialPx.front();
        std::printf("      %s %s %9lld px  占本区 %s  另有 %zu 个材质\n", pad(r.name, 16).c_str(),
            pad(m.material, 42).c_str(), static_cast<long long>(m.pixels),
            pct(ratio(m.pixels, r.pixels)).c_str(), r.materialPx.size() - 1);
    }
}

/// `other` 的 top 材质 = 缺口桶里谁最该补进规则表（只打摘要，全量在 JSON）。
void printOtherMaterials(const Labeling& lab)
{
    const RegionLegend* other = otherLegendOf(lab);
    if (other == nullptr)
        return;
    std::printf("    other 里像素最多的 %zu 个材质（= 规则表的缺口，按像素降序）：\n", kOtherTopN);
    for (size_t i = 0; i < std::min(kOtherTopN, other->materialPx.size()); ++i) {
        const MaterialPixels& m = other->materialPx[i];
        std::printf("      %2zu. %-42s %9lld px %9s  prims=%lld\n", i + 1, m.material.c_str(),
            static_cast<long long>(m.pixels),
            pct(ratio(m.pixels, lab.totalPixels)).c_str(), static_cast<long long>(m.prims));
    }
}

}  // namespace

void printRegionTable(const Labeling& lab, const std::string& tag, const std::string& pngPath)
{
    std::vector<RegionLegend> rows = lab.legend;
    std::sort(rows.begin(), rows.end(),
        [](const RegionLegend& a, const RegionLegend& b) { return a.pixels > b.pixels; });
    std::printf("  ┌ 区域清单 · %s\n", tag.c_str());
    std::printf("    %s %s %s  %s %s\n", pad("区域", 16).c_str(), pad("像素", 10).c_str(),
        pad("占屏比", 8).c_str(), pad("bbox(x,y,w,h)", 22).c_str(), pad("材质数", 7).c_str());
    for (const auto& r : rows)
        printLegendRow(r);
    printCoverageLine(lab);
    printRegionHeadlines(lab);
    printOtherMaterials(lab);
    std::printf("    glb 里没有任何规则收留的材质 = %zu 条（含本帧看不到的；全量清单见 JSON 的 "
                "unmatchedMaterials）\n",
        lab.unmatchedMaterials.size());
    std::printf("    彩色标签图 → %s\n", pngPath.c_str());
    std::printf("    读法：`*` = other（缺口桶，**不是**一个区域）；占屏比的分母 = 全帧像素，"
                "所以各区域相加 = objectID 覆盖率，不是 100%%。\n");
}

void auditRulesAgainstGlb(const std::vector<RegionRule>& rules, const std::vector<GlbPrim>& prims,
    const std::string& rulesPath)
{
    std::set<std::string> materials;
    for (const auto& g : prims)
        materials.insert(g.material);
    std::printf("  规则表 %s：%zu 条 ｜ glb 材质 %zu 个（primitive %zu 条）\n", rulesPath.c_str(),
        rules.size(), materials.size(), prims.size());
    for (size_t i = 0; i < rules.size(); ++i) {
        size_t hit = 0;
        for (const auto& m : materials)
            if (regionIndexOfMaterial(m, rules) == i)
                ++hit;
        std::printf("    %s %3zu 条材质  match = {", pad(rules[i].name, 16).c_str(), hit);
        for (size_t k = 0; k < rules[i].matchAny.size(); ++k)
            std::printf("%s\"%s\"", k == 0 ? "" : ", ", rules[i].matchAny[k].c_str());
        std::printf(" }\n");
    }
    size_t unmatched = 0;
    for (const auto& m : materials)
        if (regionIndexOfMaterial(m, rules) == kNoRegion)
            ++unmatched;
    std::printf("    没有规则收留的材质 = %zu 条（有没有像素另说：other 行的 materialPx 会带）\n",
        unmatched);
}

}  // namespace Knodax::imgqa
