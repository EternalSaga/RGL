//
// regions_measure.cpp —— `imgqa regions --labels`（静态腿）：逐帧逐区域（**材质类 × 距离带**）
// 对三级阶梯（`rtgi_fixed` → `rtgi_diffuse` → `rtgi_diffuse_full`）出画质表。
//
// ## 这台仪器补的是哪一格
//
// `region_metric` 能按掩膜量数，`--build-labels` 能产掩膜，`--capture` 能采附件——把三者接起来
// 的活儿此前只在 /tmp 的一次性 Python 里干过一遍（p2_detail/tables.py，不在仓库）。本命令把它变成一条**不起
// 引擎**的命令：只吃已经落盘的产物（标签 `.bin` + 图例 JSON + 臂帧目录），出 stdout 表 + JSON +
// 每行一张 2× 裁剪图。`--motion dolly` 在场时本 TU 只做转发（动态腿在 `regions_motion_measure.cpp`，
// 两者共用 `regions_instrument.cpp` 的标签读法 ⟹ 同一套区域 id）。
//
// ## 四条承重口径
//
//   1. **距离带按本帧实算**（`raw_gbuffer_position.bin` 的有效几何像素 → 三分位，`raw_view.h` 的
//      距离口径），写进 JSON 的 `bands` 段；三档共用**同一份**切点（几何与降噪器无关）。
//      `--band-thresholds a,b` 覆盖时 JSON 里 `overridden = true` 照实记 —— 跨机位比表时这是
//      「同一把尺子」的唯一证据。
//      ⚠ 多帧时逐帧各算各的并**逐帧打印切点**：静态机位下各帧的几何应当一致，不一致就是机位没
//      钉住（数字自己会说）。不做「拿第一帧的切点切后面几帧」那种顺手统一——帧号本身就是被测量
//      （64 vs 256 = 历史深度之差），把被测项写进口径等于换题。
//   2. **裁剪 PNG 从引擎写的那张交付可视化 PNG 上裁**（`raw_rtgi_diffuse_full.png`），本工具
//      **不重新做**一次「线性 → 8-bit」映射：引擎那条拉伸是**声明了尺度**的（参数与裁顶底计数
//      就落在同目录 manifest 的 `pngViz` 里），再造一条 = 同一块屏幕两套人眼通道，而图上没有任何
//      东西说明是哪套。裁剪 = 纯几何子窗 + 2× 最近邻（不插值：插值会把「糊」的一部分变成看图的人
//      自己造出来的）。🔴 判据一律吃 `.bin`，这张图只给肉眼/多模态定位用。
//   3. **取景与尺寸对账**（`requireSameFraming` + 距离场尺寸校验，都在 `regions_instrument.cpp`）：
//      标签图 JSON 的 `pose` 与帧目录 manifest 的 `camera` 必须同幅；`gbuffer_position` 的尺寸必须
//      等于标签图尺寸（半分辨率标签配全分辨率附件 = 掩膜整体错位四倍，而每行占比照样是个像样的小数）。
//   4. **表里的数一个都不在这台仪器里算**：三个算子来自 `region_metric`，掩膜与档位归属来自
//      `region_bands`，字节→数值来自 `raw_view`，行装配与 JSON 形状来自 `region_table`。
//      本 TU 只有「读盘 + 装配 + 落盘 + 退出码」。
//
// ## 退出码
//   2 = 用法（`--labels`/`--arm` 缺、`--band-thresholds`/`--motion` 写坏）；3 = 跑挂（读不到标签 /
//   缺帧目录 / 附件不齐 / 取景或尺寸对不上）。**没有** 1：本命令不出判据，只出数。
//
#include "regions_instrument.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include "imgqa.h"
#include "raw_view.h"
#include "readback.h"
#include "region_bands.h"
#include "region_crops.h"  // kCropScale（裁剪图放大倍数的唯一出处）
#include "region_table.h"
#include "regions_pose.h"  // `runRegionsMotionMeasure` 的声明在 `regions_instrument.h`（同一枚入口）

namespace fs = std::filesystem;
namespace Knodax::imgqa {
namespace {

// 裁剪图的放大倍数（任务钦定 2×）与最近邻口径的理由 → 文件头第 2 条。
// 🔴 常量不住这里：唯一出处 = `region_crops.h::kCropScale`（动态腿的裁剪图也吃它，见该头注）。
// 两条腿并排看同一区域时倍数必须一样，而两个 2 是会漂的（静态腿的「不插值」口径不变，只是把
// 出处并掉）。

/// 三元组的人读形式（只进 JSON 做溯源回显，不参与任何计算：距离在 `raw_view` 里就算完了）。
std::string vec3Text(const std::array<double, 3>& v)
{
    std::ostringstream o;
    o.precision(6);
    o << "(" << v[0] << ", " << v[1] << ", " << v[2] << ")";
    return o.str();
}

/// 一帧的输入（读盘只做一次：距离场 + 三档 luma + manifest 字段）。
struct FrameData {
    FrameManifest manifest;
    cv::Mat distField;
    std::vector<TierInput> tiers;
    int64_t validPx = 0;
    int64_t invalidPx = 0;
};

/// 组装一帧：几何 → 距离场；三档附件 → luma（每档先过 `regionTierGridConsistent`）。
FrameData loadFrame(const fs::path& dir, const cv::Size& fullSize,
    const std::vector<std::string>& tierNames)
{
    FrameData data;
    data.manifest = readFrameManifest(dir.string());
    const ReadbackLayer pos = loadFrameLayer(dir.string(), data.manifest, "gbuffer_position");
    if (static_cast<int>(pos.width) != fullSize.width
        || static_cast<int>(pos.height) != fullSize.height)
        throw std::runtime_error("帧目录 " + dir.string() + " 的 gbuffer_position 是 "
            + std::to_string(pos.width) + "x" + std::to_string(pos.height) + "，而标签图是 "
            + std::to_string(fullSize.width) + "x" + std::to_string(fullSize.height)
            + " —— 不是同一幅（掩膜与图像对不上）");
    data.distField = rawViewDistanceField(
        pos, data.manifest.cameraPosition, data.manifest.renderOrigin, data.invalidPx);
    data.validPx = static_cast<int64_t>(rawViewFiniteDistances(data.distField).size());
    if (data.validPx == 0)
        throw std::runtime_error("帧目录 " + dir.string() + " 的距离场一个有效像素都没有"
                                 "（invalidPx = " + std::to_string(data.invalidPx)
                                 + "）：距离带无从定义，表出不来");
    // `--tiers` 空 = 默认阶梯三枚（今天的表一字不变）；给了名字就按它排（登记表外的名字抛）。
    data.tiers = tierNames.empty() ? regionDefaultLadder() : regionTiersFromNames(tierNames);
    for (auto& tier : data.tiers) {
        // 先按登记表的声明对账容器格式，再解像素（`rawViewLuma` 只认"是浮点档"，认不出
        // "这个名字本该是哪一档"——那是登记表的事实，见 `TierSpec::format`）。
        ReadbackLayer layer = loadFrameLayer(dir.string(), data.manifest, tier.name);
        if (const std::string why = regionTierFormatError(tier.name, layer.formatTag); !why.empty())
            throw std::runtime_error(why);
        tier.luma = rawViewLuma(layer);
        if (const auto why = regionTierGridConsistent(tier, fullSize); !why.empty())
            throw std::runtime_error(why);
    }
    return data;
}

/// `--tiers` 的解析结果：档位名单 + 给人看的那一行回显。
/// 为什么单拎出来（而不是继续写在 `runRegionsMeasure` 里）：它把「解析清单 → 校验 → 拼回显文本」
/// 三件事收在一处，留在编排函数里就是把认知复杂度全记在它头上（本文件那条 15 的红线正是这样被
/// 顶穿的）。空名单 → 空回显 = 今天的一字不变（默认阶梯由调用方决定，本层不猜）。
struct TierSelection {
    std::vector<std::string> names;
    std::string echo;
};

TierSelection resolveTierSelection(const std::string& text)
{
    TierSelection sel { parseNameList(text, "--tiers", true), {} };
    for (const auto& name : sel.names)
        sel.echo += (sel.echo.empty() ? "" : " ") + name;
    return sel;
}

/// 一行的裁剪图名（`<材质类>_<band>.png`；材质类名是规则表里的 ASCII 小写）。
std::string cropName(const RegionRow& row)
{
    return row.region + "_" + bandName(row.band) + ".png";
}

/// 从交付可视化 PNG 上裁这一块并放大 2×（口径 = 文件头第 2 条）。
/// @return false = 包围盒与图无交集（掩膜本身有问题，这里不裁也不编一张假的）
bool writeCrop(const cv::Mat& src, const fs::path& cropDir, const RegionRow& row)
{
    const cv::Rect box = row.bbox & cv::Rect(0, 0, src.cols, src.rows);
    if (box.width <= 0 || box.height <= 0)
        return false;
    cv::Mat big;
    cv::resize(src(box), big, cv::Size(), kCropScale, kCropScale, cv::INTER_NEAREST);
    std::error_code ec;
    fs::create_directories(cropDir, ec);
    const fs::path out = cropDir / cropName(row);
    if (!cv::imwrite(out.string(), big))
        throw std::runtime_error("regions：写裁剪图失败: " + out.string());
    return true;
}

/// 一帧的全部输出：表（stdout）+ JSON + 每行一张裁剪 PNG。
void runOneFrame(const fs::path& dir, const fs::path& outDir, const RegionLabels& labels,
    const BandCuts& overrideCuts, uint32_t requestedFrame,
    const std::vector<std::string>& tierNames)
{
    FrameData data = loadFrame(dir, labels.size, tierNames);
    requireSameFraming(labels, data.manifest, dir.string());
    // 覆盖档在场就用它，否则逐帧实算（`overridden` 一字段说清是哪一种）。
    const BandCuts cuts = overrideCuts.overridden
        ? overrideCuts
        : tertileCuts(rawViewFiniteDistances(data.distField));

    TableInput in;
    in.labels = labels.labels;
    in.regions = labels.regions;
    in.distField = data.distField;
    in.cuts = cuts;
    in.tiers = data.tiers;
    const std::vector<RegionRow> rows = measureRegionRows(in);

    std::printf("\n  ── %s ｜ frame%u（manifest 落帧 %lld）｜非空区域行 %zu 条\n",
        dir.string().c_str(), requestedFrame, static_cast<long long>(data.manifest.frame),
        rows.size());
    printRegionMetricTable(rows, data.tiers, cuts);

    TableProvenance prov;
    prov.tag = labels.tag;
    prov.labelsPath = labels.binPath;
    prov.labelsJson = labels.legendPath;
    prov.armDir = dir.string();
    prov.manifestFrame = data.manifest.frame;
    prov.fullSize = { labels.labels.cols, labels.labels.rows };
    prov.cameraPosition = vec3Text(data.manifest.cameraPosition);
    prov.renderOrigin = vec3Text(data.manifest.renderOrigin);
    prov.glbSha256 = labels.glbSha256;
    prov.minShare = in.minShare;
    TableContext ctx;
    ctx.validPx = data.validPx;
    ctx.invalidPx = data.invalidPx;
    ctx.bandRule = "d < p33 → near ｜ p33 ≤ d < p67 → mid ｜ d ≥ p67 → far（等于阈值算更远那档）";
    ctx.maskRule = "半分辨率格命中 = 2×2 里命中数 ×2 ≥ 格面积（≥50%；末圈按截断后的实际面积）";
    const std::string stem = "frame" + std::to_string(requestedFrame);
    const fs::path jsonPath = outDir / (stem + "_regions.json");
    std::error_code ec;
    fs::create_directories(outDir, ec);
    std::ofstream js(jsonPath, std::ios::binary | std::ios::trunc);
    if (!js)
        throw std::runtime_error("regions：打不开 JSON 输出: " + jsonPath.string());
    js << regionTableJson(rows, data.tiers, cuts, prov, ctx);
    if (!js)
        throw std::runtime_error("regions：写 JSON 中途失败: " + jsonPath.string());

    const fs::path cropDir = outDir / stem;
    const cv::Mat deliveryPng = readPngBgr((dir / "raw_rtgi_diffuse_full.png").string());
    if (deliveryPng.empty())
        throw std::runtime_error("regions：读不到交付可视化 PNG "
            + (dir / "raw_rtgi_diffuse_full.png").string()
            + "（裁剪图的唯一来源；`--capture` 会连同它一起落盘）");
    size_t crops = 0;
    size_t skipped = 0;
    for (const auto& row : rows)
        writeCrop(deliveryPng, cropDir, row) ? ++crops : ++skipped;
    std::printf("    JSON → %s\n    裁剪图 %zu 张 → %s/<材质类>_<band>.png（%zu 行包围盒在图外未裁）\n",
        jsonPath.string().c_str(), crops, cropDir.string().c_str(), skipped);
}

}  // namespace

int runRegionsMeasure(const Args& args)
{
    requireMotionKnown(args.get("--motion"));
    // 两种往返腿（dolly / truck）走同一条出表路（区别只在账本目录与图名前缀）
    if (!args.get("--motion").empty())
        return runRegionsMotionMeasure(args);
    const std::string labelsArg = regionPathUnderRoot(args.get("--labels"));
    const std::string armRoot = regionPathUnderRoot(args.get("--arm"));
    if (labelsArg.empty() || armRoot.empty()) {
        std::fprintf(stderr,
            "--labels 与 --arm 都要给（前者 = 标签 `.bin` 或它所在目录，后者 = 含 `frame<N>/` 的"
            "臂目录）。本命令**不起引擎**，只吃已经采好的产物。\n");
        return 2;
    }
    const std::vector<uint32_t> frames = parseFrameList(args.get("--frames"));
    // `--tiers`：想给「链上更上游的那一手」（`rtgi_signal` / `rtgi_denoise_radiance` / …）出同一把
    // 尺子的表，就在这里点名。⚠ 只有**采过**的档才读得到（`--capture --attachments` 先点名），
    // 没采 = 这里抛并点名那枚附件，而不是那一列空着。
    const TierSelection tiers = resolveTierSelection(args.get("--tiers"));
    const RegionLabels labels = loadRegionLabels(labelsArg, args.get("--tag"), armRoot);

    BandCuts overrideCuts;
    const std::string bandArg = args.get("--band-thresholds");
    if (!bandArg.empty()) {
        std::string why;
        const auto cuts = parseBandThresholds(bandArg, why);
        if (!cuts) {
            std::fprintf(stderr, "%s\n", why.c_str());
            return 2;
        }
        overrideCuts = *cuts;
    }
    const fs::path outDir = fs::path(regionPathUnderRoot(args.get("--out"))) / labels.tag;

    std::printf("\n── 区域画质表 · 机位 %s ────────\n", labels.tag.c_str());
    std::printf("  标签 %s（%dx%d ｜ %zu 个材质类 ｜ glb sha256 %s…）\n", labels.binPath.c_str(),
        labels.labels.cols, labels.labels.rows, labels.regions.size(),
        labels.glbSha256.empty() ? "?" : labels.glbSha256.substr(0, 16).c_str());
    std::printf("  臂 %s ｜ 帧 %zu 个 ｜ %s\n", armRoot.c_str(), frames.size(),
        overrideCuts.overridden ? ("距离带 = **覆盖档** " + bandArg).c_str()
                                : "距离带 = 逐帧按几何实算三分位");
    if (!tiers.echo.empty())
        std::printf("  档位（--tiers 覆盖默认阶梯）：%s\n", tiers.echo.c_str());
    int rc = 0;
    for (const uint32_t f : frames) {
        const fs::path dir = fs::path(armRoot) / ("frame" + std::to_string(f));
        if (!fs::is_directory(dir)) {
            std::fprintf(stderr, "  [缺帧目录] %s（先跑 `--capture`，或核对 `--frames`）\n",
                dir.string().c_str());
            rc = 3;
            continue;
        }
        try {
            runOneFrame(dir, outDir, labels, overrideCuts, f, tiers.names);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "  [出表失败] %s\n", e.what());
            rc = 3;
        }
    }
    return rc;
}

}  // namespace Knodax::imgqa
