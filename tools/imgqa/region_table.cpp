//
// region_table.cpp —— `region_table.h` 的实现（行装配 + 三档调度 + JSON / stdout 表）。
// 三条承重口径与「数字从哪把尺子来」→ 该头注。本文件**不写任何画质算子**：三个数全部
// 来自 `region_metric`，掩膜来自 `region_bands`，luma 均值来自 `raw_view`。
//
#include "region_table.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <opencv2/core/utility.hpp>  // parallel_for_ / ParallelLoopBody（区域之间彼此独立，见 measureRegionRows）

#include "raw_view.h"

namespace RGL::imgqa {
namespace {

using nlohmann::json;

[[noreturn]] void badInput(const std::string& what)
{
    throw std::runtime_error("region_table：" + what);
}

void requireSingleChannel(const cv::Mat& m, const std::string& what)
{
    if (m.empty() || m.channels() != 1)
        badInput(what + " 必须是单通道图");
}

/// 档位的下标（`allBands()` 的序 = near/mid/far）。
size_t bandIndex(Band band)
{
    switch (band) {
    case Band::Near:
        return 0;
    case Band::Mid:
        return 1;
    case Band::Far:
        return 2;
    }
    std::abort();  // 加了档位没回来补上面三行：当场挂掉，而不是返回一个像 near 的数
}

/// JSON 里的数：非有限（NaN/Inf）一律写成 `null`，**键恒在场**。
/// 为什么不用 nlohmann 的默认行为（它遇到 NaN 直接抛 type_error）：表里有 NaN 是**合法的**
/// 不可判形态（`region_metric` 的「NaN + maskPx 如实」），让整份 JSON 因为一格不可判而写不出来
/// = 把「这一行样本不够」升级成「这一帧没有表」，而下一帧的表照样能打——读的人会以为换了口径。
json jnum(double v)
{
    return std::isfinite(v) ? json(v) : json(nullptr);
}

json jrect(const cv::Rect& r)
{
    return json { { "x", r.x }, { "y", r.y }, { "w", r.width }, { "h", r.height } };
}

/// 一格里某一档的读数（JSON 的一个 tier 对象）。列名 = 任务点名的那些列。
json tierJson(const TierCell& cell)
{
    return json {
        { "mask_px", cell.maskPx },
        { "mean_luma", jnum(cell.meanLuma) },
        { "dcr_rms", jnum(cell.dcr.rms) },
        { "dcr_med", jnum(cell.dcr.med) },
        { "block32_std_mean", jnum(cell.blockStd.mean) },
        { "block32_std_p99", jnum(cell.blockStd.p99) },
        { "block32_std_max", jnum(cell.blockStd.max) },
        { "block32_blocks", cell.blockStd.blocks },
        { "firefly_p999", jnum(cell.firefly.p999) },
        { "firefly_max", jnum(cell.firefly.max) },
        { "firefly_over1", cell.firefly.over1 },
        { "firefly_over2", cell.firefly.over2 },
        { "firefly_over4", cell.firefly.over4 },
        { "firefly_over_top", cell.firefly.overTop },
        { "firefly_nonfinite", cell.firefly.nonFinite },
    };
}

/// 「%.6g」：表里的数要能一眼看出量级，定宽小数会把 1e-7 打成 0.000000（看起来像「干净」）。
std::string num6(double v)
{
    if (!std::isfinite(v))
        return "--";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.6g", v);
    return buf;
}

/// 行名 = `<材质类>/<band>`（材质名截断到 14 列，全名在 JSON）。
std::string rowLabel(const RegionRow& r)
{
    std::string name = r.region;
    if (name.size() > 14)
        name = name.substr(0, 11) + "...";
    return name + "/" + bandName(r.band);
}

/// stdout 表的一列 = 「取哪一格 + 取哪个字段」。用**自由函数指针**而不是成员指针：
/// 三个字段分属三个结构体（DcrResult / BlockStdResult / FireflyResult），成员指针要三套类型。
struct Column {
    const char* title;
    double (*pick)(const TierCell&);
};

double pickDcr(const TierCell& c) { return c.dcr.rms; }
double pickBlockP99(const TierCell& c) { return c.blockStd.p99; }
double pickFireflyMax(const TierCell& c) { return c.firefly.max; }

}  // namespace

std::string regionTierGridConsistent(const TierInput& tier, const cv::Size& fullSize)
{
    if (tier.luma.empty())
        return "档 `" + tier.name + "` 的 luma 是空的（附件没读到？）";
    if (!tier.halfGrid) {
        if (tier.luma.size() != fullSize)
            return "档 `" + tier.name + "` 说自己是全分辨率，但 luma 尺寸 "
                 + std::to_string(tier.luma.cols) + "x" + std::to_string(tier.luma.rows)
                 + " ≠ 标签图 " + std::to_string(fullSize.width) + "x"
                 + std::to_string(fullSize.height);
        return {};
    }
    const int halfW = (fullSize.width + 1) / 2;
    const int halfH = (fullSize.height + 1) / 2;
    if (tier.luma.cols != halfW || tier.luma.rows != halfH)
        return "档 `" + tier.name + "` 说自己是半分辨率（半径档 " + std::to_string(tier.radiusSmall)
             + "," + std::to_string(tier.radiusBig) + "），但 luma 尺寸 "
             + std::to_string(tier.luma.cols) + "x" + std::to_string(tier.luma.rows)
             + " ≠ 全分辨率 " + std::to_string(fullSize.width) + "x"
             + std::to_string(fullSize.height) + " 的一半 " + std::to_string(halfW) + "x"
             + std::to_string(halfH)
             + "——半径按错网格给 = 读数照样好看，而尺子已经不是那把（`region_metric.h` 变异红线）";
    return {};
}

namespace {

/// `TierSpec` → `TierInput`（block 一律 32：块 std 的块边长在两档网格里都按**本图**像素给，
/// 这正是「同网格才能比绝对值」的那条约束，所以不给它进登记表的机会）。
TierInput makeTier(const TierSpec& spec)
{
    TierInput tier;
    tier.name = std::string(spec.name);   // 格式不进 TierInput：它只在"读回时与容器头对账"那一跳用
    tier.file = std::string(spec.file);
    tier.radiusSmall = spec.radiusSmall;
    tier.radiusBig = spec.radiusBig;
    tier.halfGrid = spec.halfGrid;
    return tier;
}

}  // namespace

const std::vector<TierSpec>& regionTierRegistry()
{
    // 默认阶梯三枚 = 「去噪前信号 → 时域后 → 交付」，**顺序就是这张表的前三行**（`regionDefaultLadder`
    // 从这里取，不再各自字面量一份）。前两级在半分辨率网格上跑（RTGI 链就在那），第三级是 upsample
    // 之后的交付面 ⟹ 半径档与掩膜网格都跟着换（`region_metric.h`「域与网格」：两列绝对值不可比）。
    //
    // 后面四枚是「纹理到底是哪一级加进来的」那条隔离实验要的：`rtgi_signal` = trace 写的原始入射 L
    // （**只有对照臂 `rtgi.restir=false` 在图里**）；`rtgi_fixed2` = 二阶矩；`rtgi_nrd_radiance` =
    // 尾的 pack/适配器输出；`rtgi_nrd_accum` = 尾的时域之后、空间三轮之前。全是半分辨率 rgba16f，
    // 所以尺子与 `rtgi_fixed` 一字相同（可比）。名字必须在引擎落盘侧白名单里，否则 `/readback` 400
    // ——这条由 `selftest_region_table` 逐项钉住，不靠注释。
    // 格式列 = 引擎侧那张表的抄本（`kRtgiSignalFormat` = rgba16f、`kRtgiMomentFormat` = rgba32f）。
    // 🔴 `rtgi_fixed2` 是 **rgba32_sfloat**（`ensureRtgiFixed2Slot` 吃 `kRtgiMomentFormat`，实机
    //   `/state` 的 `capabilities.attachments` 也报 RGBA32F）——旧注释"后面四枚全是半分辨率
    //   rgba16f"是错的，那一站从没跑通过。对账点 = `requireLayerFormat`（读回时逐字比容器头）。
    static const std::vector<TierSpec> kRegistry {
        { "rtgi_fixed", "raw_rtgi_fixed.bin", 1, 2, true, "rgba16_sfloat" },
        { "rtgi_diffuse", "raw_rtgi_diffuse.bin", 1, 2, true, "rgba16_sfloat" },
        { "rtgi_diffuse_full", "raw_rtgi_diffuse_full.bin", 1, 4, false, "rgba16_sfloat" },
        { "rtgi_signal", "raw_rtgi_signal.bin", 1, 2, true, "rgba16_sfloat" },
        { "rtgi_fixed2", "raw_rtgi_fixed2.bin", 1, 2, true, "rgba32_sfloat" },
        { "rtgi_nrd_radiance", "raw_rtgi_nrd_radiance.bin", 1, 2, true, "rgba16_sfloat" },
        { "rtgi_nrd_accum", "raw_rtgi_nrd_accum.bin", 1, 2, true, "rgba16_sfloat" },
    };
    return kRegistry;
}

std::string regionTierFormatError(const std::string& name, const std::string& actualFormat)
{
    const auto found = std::find_if(regionTierRegistry().begin(), regionTierRegistry().end(),
        [&](const TierSpec& s) { return s.name == name; });
    if (found == regionTierRegistry().end())
        return {};   // 不在登记表的档（例如只采不表的 `rtgi_hitdist`）：这里不判，调用侧自己说清
    if (actualFormat == found->format)
        return {};
    return "附件 `" + name + "` 的容器格式是 `" + actualFormat + "`，而阶梯登记表声明它是 `"
        + std::string(found->format) + "` —— 引擎侧换了格式（或读错了附件名）。尺子与像素的"
          "字节宽度都跟着格式走，不许按「看着也是浮点」就继续算";
}

std::vector<TierInput> regionTiersFromNames(const std::vector<std::string>& names)
{
    std::vector<TierInput> out;
    for (const auto& name : names) {
        const auto found = std::find_if(regionTierRegistry().begin(), regionTierRegistry().end(),
            [&](const TierSpec& s) { return s.name == name; });
        if (found == regionTierRegistry().end()) {
            std::string known;
            for (const auto& s : regionTierRegistry())
                known += (known.empty() ? "" : " | ") + std::string(s.name);
            badInput("档位 `" + name + "` 不在阶梯登记表里（认识的只有 " + known
                + "）。不认识的档不静默跳过：少一档的表**看起来仍是完整的**，只是那一列没了");
        }
        if (std::any_of(out.begin(), out.end(),
                [&](const TierInput& t) { return t.name == name; }))
            badInput("档位 `" + name + "` 点了两次：同一列出现两遍会被读成两种口径");
        out.push_back(makeTier(*found));
    }
    return out;
}

std::vector<TierInput> regionDefaultLadder()
{
    const auto& reg = regionTierRegistry();
    std::vector<TierInput> out;
    out.reserve(3);
    for (size_t i = 0; i < 3 && i < reg.size(); ++i)
        out.push_back(makeTier(reg[i]));
    return out;
}

/// 输入契约（一次校验完 ⟹ 主函数里只剩「装配」，读的人不必同时装着两套心智）。
/// 🔴 每条都是「数字照样好看但整表不可信」的形态，所以是**抛**而不是跳过：
/// 尺寸不齐 = 掩膜与图像错位；名单为空 = 没读到图例；某档网格不符 = 那两列根本不可比。
void requireTableInput(const TableInput& in)
{
    requireSingleChannel(in.labels, "标签图");
    if (in.labels.depth() != CV_16U)
        badInput("标签图必须是 CV_16UC1（region_labels.cpp 的产物）");
    requireSingleChannel(in.distField, "距离场");
    if (in.distField.depth() != CV_32F)
        badInput("距离场必须是 CV_32FC1（raw_view.h 的产物）");
    if (in.distField.size() != in.labels.size())
        badInput("距离场 " + std::to_string(in.distField.cols) + "x"
                 + std::to_string(in.distField.rows) + " 与标签图 "
                 + std::to_string(in.labels.cols) + "x" + std::to_string(in.labels.rows)
                 + " 尺寸不同");
    if (in.tiers.empty())
        badInput("三级阶梯是空的（没有档位就没有表）");
    // 空区域名单 = 「没读到图例」，与「这一帧没有区域」是两件事：后者会在名单里有 id 而掩膜
    // 恒空时表现为**不建行**（正常），前者若放行就是一张空白表 + rc=0。
    if (in.regions.empty())
        badInput("区域名单是空的（图例里一个区域都没有？那是没读到图例，不是这一帧没有区域）");
    if (static_cast<int64_t>(in.labels.total()) <= 0)
        badInput("标签图没有像素");
    for (const auto& tier : in.tiers) {
        requireSingleChannel(tier.luma, "附件 `" + tier.name + "` 的 luma");
        if (tier.luma.depth() != CV_32F)
            badInput("附件 `" + tier.name + "` 的 luma 必须是 CV_32FC1");
        if (const auto why = regionTierGridConsistent(tier, in.labels.size()); !why.empty())
            badInput(why);
    }
}

/// 一行的三档共用输入（`regionBandMask` + 计数 + 包围盒），并行出图之前先串行走一遍：
/// 掩膜本身很便宜（每张 ~1 ms），而「哪些行有空掩膜」决定了并行任务的编号，必须先定下来。
struct RowTask {
    cv::Mat mask;       ///< 全分辨率区域∩带掩膜
    RegionRow head;     ///< 行头（id/名/带/像素数/占比/包围盒）
};

/// 每档一份的派生场（**每帧每档只算一次**）。为什么必须在这一层：`dcrMetric` 内部对整张图做
/// 中值去脉冲 + 两次可分离盒平滑，`blockStdMetric` 对整张图做块统计，而调用点是**逐区域**的
/// ⟹ 26 区域 × 3 档 = 156 次同样的全图滤波（本轮实测静态表 7.2 s、动态表 55–67 s 的主因）。
/// 场与掩膜无关，所以搬出来是**纯搬家**；老入口现在是「建场 + 聚合一次」的薄壳
/// （`region_metric.h` 里那条「一条实现、两个调用面」），等价性由 `selftest_regions.cpp` 逐区域
/// 对拍钉住。
struct TierFields {
    DcrField dcr;
    BlockStdField blocks;
    cv::Mat luma64;
};

TierFields makeTierFields(const TierInput& tier)
{
    DcrParams p;
    p.rSmall = tier.radiusSmall;
    p.rBig = tier.radiusBig;
    TierFields f;
    f.dcr = makeDcrFieldFromLuma(tier.luma, p);
    f.blocks = makeBlockStdField(tier.luma, tier.block);
    f.luma64 = toLuma64(tier.luma);
    return f;
}

/// 一行（一个材质类 × 一个距离带）在三档上各算一格。
/// 掩膜按**该档自己的**网格（半分辨率先过 `downsampleMaskHalf`），半径与 block 同档
/// （`region_metric.h`「域与网格」：两列绝对值不可比，所以只能各算各的）。
/// 🔴 只做**掩膜内聚合**：滤波与块统计全在 `TierFields` 里，这里一个像素滤波都不做。
std::vector<TierCell> measureRowTierCells(
    const cv::Mat& full, const TableInput& in, const std::vector<TierFields>& fields)
{
    std::vector<TierCell> cells;
    for (size_t t = 0; t < in.tiers.size(); ++t) {
        const TierInput& tier = in.tiers[t];
        const cv::Mat mask = tier.halfGrid ? downsampleMaskHalf(full) : full;
        TierCell cell;
        cell.maskPx = cv::countNonZero(mask);
        cell.meanLuma = rawViewMeanLuma(tier.luma, mask);
        cell.dcr = dcrFromField(fields[t].dcr, mask);
        cell.blockStd = blockStdFromField(fields[t].blocks, mask);
        cell.firefly = fireflyOnLuma64(fields[t].luma64, mask);
        cells.push_back(cell);
    }
    return cells;
}

/// `parallel_for_` 的体：每个区域行独立（读只读的场 + 各写一格），所以并行不改变任何读数。
/// 场与输入按引用带进来（不拷贝 `TableInput`：里面的 luma 是 3.7 MB/档的图）。
struct RegionTaskBody : public cv::ParallelLoopBody {
    RegionTaskBody(const TableInput& input, std::vector<TierFields>& tierFields,
        std::vector<RowTask>& tasks, std::vector<std::vector<TierCell>>& cellsPerTask)
        : input(input), tierFields(tierFields), tasks(tasks), cellsPerTask(cellsPerTask)
    {}
    void operator()(const cv::Range& range) const override
    {
        for (int k = range.start; k < range.end; ++k)
            cellsPerTask[static_cast<size_t>(k)]
                = measureRowTierCells(tasks[static_cast<size_t>(k)].mask, input, tierFields);
    }

    const TableInput& input;
    std::vector<TierFields>& tierFields;
    std::vector<RowTask>& tasks;
    std::vector<std::vector<TierCell>>& cellsPerTask;
};

std::vector<RegionRow> measureRegionRows(const TableInput& in)
{
    requireTableInput(in);
    const int64_t totalPx = static_cast<int64_t>(in.labels.total());

    // 三个距离档的**全分辨率**掩膜：每帧各算一次、全部材质共用（口径只有一份；逐材质重算除了
    // 白跑，还会让「哪天有人改了 bandMask 只改到一半行」这种错变得不可见）。
    std::array<cv::Mat, 3> bandFull;
    for (const Band band : allBands())
        bandFull[bandIndex(band)] = bandMask(in.distField, in.cuts, band);

    // 每档建一次场（3 档 = 3 次全图滤波，而不是 3 × 区域数 次）。
    std::vector<TierFields> fields;
    fields.reserve(in.tiers.size());
    for (const auto& tier : in.tiers)
        fields.push_back(makeTierFields(tier));

    // 先串行把「有哪些非空行」定下来（掩膜便宜，且并行任务的编号必须与最终行序一致）。
    std::vector<RowTask> tasks;
    for (const auto& [id, name] : in.regions) {
        for (const Band band : allBands()) {
            cv::Mat full = regionBandMask(in.labels, id, bandFull[bandIndex(band)]);
            const int64_t px = cv::countNonZero(full);
            if (px == 0)
                continue;  // 空区域不建行（与 below_floor 是两件事，见头注第 3 条）
            RowTask task;
            task.mask = std::move(full);
            task.head.id = id;
            task.head.region = name;
            task.head.band = band;
            task.head.maskPx = px;
            task.head.share = static_cast<double>(px) / static_cast<double>(totalPx);
            task.head.belowFloor = task.head.share < in.minShare;
            task.head.bbox = maskBBox(task.mask);
            tasks.push_back(std::move(task));
        }
    }
    // 再并行出每行的三档格：每个任务只读场、只写自己那一格 ⟹ 并行与串行逐位同结果
    // （没有共享累加器，`pctRef` 排的是各自那份 vector）。
    std::vector<std::vector<TierCell>> tierCells(tasks.size());
    RegionTaskBody body(in, fields, tasks, tierCells);
    cv::parallel_for_(cv::Range(0, static_cast<int>(tasks.size())), body);
    std::vector<RegionRow> rows;
    rows.reserve(tasks.size());
    for (size_t k = 0; k < tasks.size(); ++k) {
        RegionRow row = std::move(tasks[k].head);
        row.tiers = std::move(tierCells[k]);
        rows.push_back(std::move(row));
    }
    return rows;
}

std::string regionTableJson(const std::vector<RegionRow>& rows, const std::vector<TierInput>& tiers,
    const BandCuts& cuts, const TableProvenance& prov, const TableContext& ctx)
{
    json tierArr = json::array();
    for (const auto& t : tiers) {
        tierArr.push_back(json {
            { "name", t.name },
            { "file", t.file },
            { "width", t.luma.cols },
            { "height", t.luma.rows },
            { "grid", t.halfGrid ? "half" : "full" },
            { "radius", json { { "small", t.radiusSmall }, { "big", t.radiusBig } } },
            { "block", t.block },
        });
    }
    // 「≥50% 覆盖」这条降采样规则**必须**写在 grid 段里：半分辨率那一列的样本集不是
    // 「全分辨率掩膜 ÷4」，而表里那两个数会差出一截 —— 解释只能跟着数走。
    json grid {
        { "tiers", tierArr },
        { "halfMaskRule", ctx.maskRule },
        { "maskPxColumn", "行级 mask_px = 全分辨率网格；每档 tier 里的是本档网格" },
        { "shareDenominator", "全帧像素（含天空与未分类），与 region_labels 的 share 同一条" },
        { "despike", "median3 → 2x2 均值（region_metric 的交付档）" },
        { "passes", 2 },
        { "darkFloor", 0.02 },
        { "nullMeans", "null = 不可判（样本不够 / 全非有限），**不是** 0" },
    };
    json bands {
        { "p33", jnum(cuts.p33) },
        { "p67", jnum(cuts.p67) },
        { "source", prov.distanceSource },
        { "metric", "相机位置到像素世界坐标的欧氏距离；position 已加 renderOrigin 搬回绝对层" },
        { "cameraPosition", prov.cameraPosition },
        { "renderOrigin", prov.renderOrigin },
        { "tertile", "名次线性插值（type-7，h = q(n−1)）" },
        { "edges", ctx.bandRule },
        { "validPx", ctx.validPx },
        { "invalidPx", ctx.invalidPx },
        { "overridden", cuts.overridden },
        { "sharedAcrossTiers", true },
    };
    json arr = json::array();
    for (const auto& r : rows) {
        json t = json::object();
        for (size_t k = 0; k < r.tiers.size() && k < tiers.size(); ++k)
            t[tiers[k].name] = tierJson(r.tiers[k]);
        arr.push_back(json {
            { "region", r.region },
            { "region_id", r.id },
            { "band", bandName(r.band) },
            { "mask_px", r.maskPx },
            { "share", r.share },
            { "below_floor", r.belowFloor },
            { "bbox", jrect(r.bbox) },
            { "tiers", t },
        });
    }
    int64_t below = 0;
    for (const auto& r : rows)
        below += r.belowFloor ? 1 : 0;
    json doc {
        { "version", 1 },
        { "tag", prov.tag },
        { "arm", prov.armDir },
        { "manifestFrame", prov.manifestFrame },
        { "labels", json { { "bin", prov.labelsPath }, { "legendJson", prov.labelsJson },
              { "width", prov.fullSize[0] }, { "height", prov.fullSize[1] },
              { "glbSha256", prov.glbSha256 } } },
        { "minShare", prov.minShare },
        { "grid", grid },
        { "bands", bands },
        { "rows", arr },
        { "rowsTotal", static_cast<int64_t>(rows.size()) },
        { "rowsBelowFloor", below },
    };
    return doc.dump(2) + "\n";
}

void printRegionMetricTable(const std::vector<RegionRow>& rows,
    const std::vector<TierInput>& tiers, const BandCuts& cuts)
{
    std::string cols;
    for (const auto& t : tiers) {
        std::string n = t.name;
        if (n.size() > 14)
            n = n.substr(0, 11) + "...";
        cols += " " + n;
    }
    std::printf("  ┌ 区域画质表 · 材质类/距离带 × 三级阶梯（只出占屏 ≥%.1f%% 的行；全部行见 JSON）\n",
        kRegionMinShare * 100.0);
    std::printf("    距离带切点 p33 = %s ｜ p67 = %s ｜ 有效几何像素 %lld\n",
        num6(cuts.p33).c_str(), num6(cuts.p67).c_str(),
        static_cast<long long>(cuts.samples));
    const std::array<Column, 3> kColumns { {
        Column { "DCR_rms（大 = 面内细节多）", &pickDcr },
        Column { "block32_std_p99（大 = 低频斑驳多）", &pickBlockP99 },
        Column { "firefly_max（线性域，大 = 尾越坏）", &pickFireflyMax },
    } };
    for (const auto& col : kColumns) {
        std::printf("    %s\n      %s%s\n", col.title, "区域/带", cols.c_str());
        for (const auto& r : rows) {
            if (r.belowFloor)
                continue;
            std::string line = "      " + rowLabel(r);
            line.resize(22, ' ');
            for (const auto& cell : r.tiers)
                line += " " + num6(col.pick(cell));
            std::printf("%s\n", line.c_str());
        }
    }
    std::printf("    `--` = 该格不可判（样本不够 / 全非有限），**不是** 0。\n");
    std::printf("    读法：`rtgi_fixed` 差而 `rtgi_diffuse` 好 = 问题在**尾**；两档一起差 = 问题在"
                "**信号**（`rtgi_diffuse_full` 只把时域后的那张上采样，不修内容）。\n");
    std::printf("    其余列（DCR_med / block32 mean·max / 火点 p99.9 与四个计数 / 每档网格与掩膜"
                "口径 / below_floor 行）全在 JSON。\n");
}

}  // namespace RGL::imgqa
