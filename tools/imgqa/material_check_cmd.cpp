//
// material_check_cmd.cpp —— `imgqa material-check`：用 objectID 掩膜在**每个材质 / 隐藏组**上
// 读 G-buffer 通道与线性场景色（可带 baseline 臂做 A/B 配对差）。
//
// ## 为什么必须有这条仪器（而不是继续在 /tmp 里解码 objectID）
//
// 本批验收（标准 glTF 材质扩展 / 透射 / 剖视）的核心问题都是「**这一块像素的材质是什么、
// 在 G-buffer 里还在不在、前后两臂这块变了多少、掩膜外有没有泄漏**」。此前每次都在 /tmp 里
// 重写一份 objectID 解码 + glb primitive 解析 + raw 容器解码（skill `kdx-diag` 点名的病），
// 且每份都没有自检。本命令把这套读数收成仓库内常驻量具：
//   · 身份 → 掩膜：复用 `material_attribution.cpp::parseGlbPrimitives`（objectID → primitive →
//     材质名 / hide_group）与 `material_mask.cpp::selectorMask`（唯一一份 −1 口径）；
//   · G-buffer 读数：直接吃 `raw_gbuffer_albedo/metalrough`（以及可选的 `gbuffer_emissive` /
//     `scene_hdr`）的 raw 容器，不经过 8-bit 截断；G-buffer 存在判据 = `gbuffer_albedo.a > 0`
//     （口径与变异红线在 `material_mask.h`）；
//   · A/B：`--baseline-arm` + 两个 arm 的 object_id 各自算统计，并用同一张 baseline 掩膜做配对
//     线性 luma 差（漏掉「材质被路由出 G-buffer → target 掩膜为空」的情况仍能按 baseline
//     掩膜量最终画面改变）；另出「所有选择器掩膜外的全局改变」当作因果泄漏读数。
//
// ## 退出码
//   0 = 出了读数（report-only，不替人设画质阈值；验收阈值与判据形态见
//       `docs/室内场景验收_imgqa.md`）；2 = 用法（缺必填 flag / 选择器为空）；
//   3 = 跑挂（读不到 manifest/raw/PNG、尺寸或格式不符、请求的附件不在本帧 manifest 里）。
//
// ## 两处必须如实报错而不是猜
//
//   · 固定三项/`gbuffer_albedo`/`gbuffer_metalrough` 不存在 → 抛并说清要补哪个 `--attachments`；
//     静默当全黑或缺层会把「没采」读成「材质消失」。
//   · 层尺寸与 object_id 不一致 → 抛：掩膜与读数不是同一网格时数字仍像样，是典型漂移。
//
#include "material_mask.h"
#include "material_scene.h"
#include "imgqa.h"
#include "imgqa_io.h"
#include "raw_view.h"
#include "readback.h"
#include "regions_instrument.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

namespace Knodax::imgqa {
namespace {

using nlohmann::json;

/// `--glb` 解析口径（同 `regions.cpp::resolveGlb`）：只给文件名 → build/kdx/models/<name>；
/// 带目录的相对路径 → 工程根下；绝对路径 → 原样。
std::string resolveGlbArg(const std::string& arg)
{
    const std::filesystem::path p(arg);
    if (p.is_absolute())
        return arg;
    if (p.has_parent_path())
        return projectRoot() + "/" + arg;
    return (std::filesystem::path(projectRoot()) / "build/kdx/models" / arg).string();
}

/// 8-bit RGBA raw 层 → CV_8UC4（payload 内存序 = R,G,B,A；调用方按通道语义读，不交给
/// OpenCV 的色彩转换去猜顺序）。格式不对 = 抛（sRGB 与 unorm 不能对调）。
cv::Mat decodeRgba8Layer(const ReadbackLayer& layer, const char* wantFormat)
{
    if (layer.formatTag != wantFormat)
        throw std::runtime_error("material-check: 附件 `" + layer.name + "` 格式是 "
            + layer.formatTag + "，期望 " + wantFormat);
    if (layer.bytesPerPixel != 4u)
        throw std::runtime_error("material-check: 附件 `" + layer.name + "` 不是 4B/px");
    cv::Mat out(static_cast<int>(layer.height), static_cast<int>(layer.width), CV_8UC4);
    const size_t rowBytes = static_cast<size_t>(layer.width) * 4u;
    for (uint32_t y = 0; y < layer.height; ++y)
        std::copy_n(layer.payload.data() + static_cast<size_t>(y) * rowBytes, rowBytes,
            out.ptr<uint8_t>(static_cast<int>(y)));
    return out;
}

/// PNG（BGR）→ 线性域 Rec.709 luma（CV_32FC1）。仅在没采 `scene_hdr` 时当 --image 回落；
/// 只给肉眼/交付图的近似读数，验收的线性域首选仍是 scene_hdr。
cv::Mat pngLinearLuma(const std::string& path)
{
    const cv::Mat bgr = readPngBgr(path);
    cv::Mat out(bgr.size(), CV_32FC1);
    for (int y = 0; y < bgr.rows; ++y) {
        const auto* src = bgr.ptr<const uint8_t>(y);
        auto* dst = out.ptr<float>(y);
        for (int x = 0; x < bgr.cols; ++x) {
            const double b = srgbDecode(src[x * 3u + 0u] / 255.0);
            const double g = srgbDecode(src[x * 3u + 1u] / 255.0);
            const double r = srgbDecode(src[x * 3u + 2u] / 255.0);
            dst[x] = static_cast<float>(0.2126 * r + 0.7152 * g + 0.0722 * b);
        }
    }
    return out;
}

/// 一臂的原始输入（manifest + objectID + 解码后的层）。对象生命周期覆盖整次命令。
struct ArmData {
    FrameManifest manifest;
    cv::Mat ids;                 ///< CV_32SC1
    MaterialLayerViews layers{};
    cv::Mat pairLuma;            ///< scene_hdr 或 --image 的线性 luma（可空）
    std::string pairSource;      ///< "scene_hdr" / "image" / ""
    cv::Size size{0, 0};
};

bool hasManifestAttachment(const FrameManifest& m, const std::string& name)
{
    return m.indexOf(name) >= 0;
}

/// 主相机身份图：opaque object_id 必填；可选透明段 identity 在 opaque=0 处合并。
cv::Mat loadIdentityIds(const std::string& objectIdPath,
    const std::string& transparentObjectIdPath, const cv::Size& size, const char* role)
{
    cv::Mat ids = decodeObjectId(readPngBgr(objectIdPath));
    if (ids.size() != size)
        throw std::runtime_error("material-check: " + std::string(role)
            + " 臂 object_id PNG 尺寸与 G-buffer 不一致（object_id="
            + std::to_string(ids.cols) + "x" + std::to_string(ids.rows)
            + " gbuf=" + std::to_string(size.width) + "x"
            + std::to_string(size.height) + "）");
    if (transparentObjectIdPath.empty())
        return ids;
    const cv::Mat tids = decodeObjectId(readPngBgr(transparentObjectIdPath));
    if (tids.size() != size)
        throw std::runtime_error("material-check: " + std::string(role)
            + " 臂 objectid-transparent PNG 尺寸与 G-buffer 不一致");
    for (int y = 0; y < size.height; ++y) {
        auto* row = ids.ptr<int32_t>(y);
        const auto* trow = tids.ptr<int32_t>(y);
        for (int x = 0; x < size.width; ++x)
            if (row[x] == 0 && trow[x] > 0)
                row[x] = trow[x];
    }
    return ids;
}

/// 读一个 arm：对象文件必填、gbuffer_albedo/metalrough 必填、gbuffer_emissive/scene_hdr 可选。
/// @param imagePath 非空 = 没有 scene_hdr 时用它作 pairLuma 回落
ArmData loadArm(const std::string& dir, const std::string& objectIdPath,
    const std::string& imagePath, const char* role,
    const std::string& transparentObjectIdPath = {})
{
    ArmData a;
    a.manifest = readFrameManifest(dir);
    if (!hasManifestAttachment(a.manifest, "gbuffer_albedo")
        || !hasManifestAttachment(a.manifest, "gbuffer_metalrough"))
        throw std::runtime_error(std::string("material-check: ") + role + " 臂缺 "
            "gbuffer_albedo / gbuffer_metalrough——采集时请加 `--attachments "
            "gbuffer_albedo,gbuffer_metalrough`（可选再点 gbuffer_emissive,scene_hdr）");
    const ReadbackLayer albedo = loadFrameLayer(dir, a.manifest, "gbuffer_albedo");
    const ReadbackLayer mr = loadFrameLayer(dir, a.manifest, "gbuffer_metalrough");
    a.layers.albedoRgba8 = decodeRgba8Layer(albedo, "rgba8_srgb");
    a.layers.metalRoughRgba8 = decodeRgba8Layer(mr, "rgba8_unorm");
    a.size = a.layers.albedoRgba8.size();
    if (static_cast<int>(mr.width) != a.size.width || static_cast<int>(mr.height) != a.size.height)
        throw std::runtime_error("material-check: " + std::string(role)
            + " 臂 gbuffer_albedo 与 gbuffer_metalrough 尺寸不一致");
    if (hasManifestAttachment(a.manifest, "gbuffer_emissive"))
        a.layers.emissiveLuma = rawViewLuma(loadFrameLayer(dir, a.manifest, "gbuffer_emissive"));
    if (hasManifestAttachment(a.manifest, "scene_hdr")) {
        a.pairLuma = rawViewLuma(loadFrameLayer(dir, a.manifest, "scene_hdr"));
        a.pairSource = "scene_hdr";
    } else if (!imagePath.empty()) {
        a.pairLuma = pngLinearLuma(imagePath);
        a.pairSource = "image";
    }
    if (!a.pairLuma.empty() && a.pairLuma.size() != a.size)
        throw std::runtime_error("material-check: " + std::string(role)
            + " 臂的亮度图尺寸与 G-buffer 不一致（scene_hdr/image 与掩膜不同网格）");
    a.layers.sceneLuma = a.pairLuma;
    a.ids = loadIdentityIds(objectIdPath, transparentObjectIdPath, a.size, role);
    return a;
}

/// 收集 glb 里的全部材质名（按字典序，结果稳定）。
std::vector<std::string> allMaterialNames(const std::vector<GlbPrim>& prims)
{
    std::set<std::string> names;
    for (const auto& p : prims)
        if (!p.material.empty())
            names.insert(p.material);
    return { names.begin(), names.end() };
}

/// 构造选择器表：--materials 与 --groups 都空时用 glb 里的全部材质名。
std::vector<MaterialSelector> buildSelectors(const std::string& materialsArg,
    const std::string& groupsArg, const std::vector<GlbPrim>& prims)
{
    std::vector<MaterialSelector> out;
    for (const auto& m : parseNameList(materialsArg, "--materials", true))
        out.push_back(MaterialSelector{.material = m, .hideGroup = {}});
    for (const auto& g : parseNameList(groupsArg, "--groups", true))
        out.push_back(MaterialSelector{.material = {}, .hideGroup = g});
    if (out.empty())
        for (const auto& m : allMaterialNames(prims))
            out.push_back(MaterialSelector{.material = m, .hideGroup = {}});
    return out;
}

std::string fmtNum(double v)
{
    if (!std::isfinite(v))
        return "n/a";
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    return buf;
}

json nanOr(double v)
{
    return std::isfinite(v) ? json(v) : json(nullptr);
}

json armJson(const ArmData& a, const std::string& dir, const std::string& objectIdPath,
    const std::string& transObjectIdPath = {})
{
    return json{
        {"dir", dir}, {"object_id", objectIdPath},
        {"object_id_transparent", transObjectIdPath}, {"frame", a.manifest.frame},
        {"width", a.size.width}, {"height", a.size.height},
        {"pair_source", a.pairSource},
    };
}

json baselineStatsJson(const MaterialMaskStats& s)
{
    return json{
        {"pixels", s.pixels}, {"gbuf_pixels", s.gbufPixels},
        {"gbuf_fraction", s.gbufFraction},
        {"albedo_linear", {nanOr(s.albedoR), nanOr(s.albedoG), nanOr(s.albedoB)}},
        {"metallic_mean", nanOr(s.metallicMean)}, {"roughness_mean", nanOr(s.roughnessMean)},
        {"scene_mean", nanOr(s.sceneMean)},
    };
}

json diffJson(const PairedDiff& d)
{
    return json{
        {"pixels", d.pixels}, {"changed", d.changed}, {"changed_fraction", d.changedFraction},
        {"mean_abs_diff", nanOr(d.meanAbsDiff)},
    };
}

/// 一次命令的全部解析结果（输入路径展开 + 必填检查）。
struct ResolvedInputs {
    std::string armDir;
    std::string glbPath;
    std::string scenePath;
    std::string modelsDir;
    std::string oidPath;
    std::string transOidPath;
    std::string baseDir;
    std::string baseOidPath;
    std::string baseImagePath;
    bool multiScene = false;
};

ResolvedInputs resolveInputs(const std::string& armArg, const std::string& glbArg,
    const std::string& sceneArg, const std::string& modelsDirArg,
    const std::string& oidArg, const std::string& transOidArg,
    const std::string& baseArmArg, const std::string& baseOidArg,
    const std::string& imageArg, const std::string& baseImageArg)
{
    if (armArg.empty() || oidArg.empty())
        throw UsageError("material-check: 必填 --arm <帧目录>、--glb <glb> 或 --scene <scene.lua>、--objectid <PNG>");
    if (glbArg.empty() == sceneArg.empty())
        throw UsageError("material-check: --glb 与 --scene 必须恰好给一个");
    ResolvedInputs in;
    in.armDir = regionPathUnderRoot(armArg);
    in.multiScene = !sceneArg.empty();
    if (in.multiScene) {
        in.scenePath = regionPathUnderRoot(sceneArg);
        in.modelsDir = modelsDirArg.empty() ? std::string{} : regionPathUnderRoot(modelsDirArg);
    } else {
        in.glbPath = resolveGlbArg(glbArg);
    }
    in.oidPath = regionPathUnderRoot(oidArg);
    in.transOidPath = transOidArg.empty() ? std::string{} : regionPathUnderRoot(transOidArg);
    in.baseImagePath = regionPathUnderRoot(baseImageArg);
    if (!baseArmArg.empty()) {
        in.baseDir = regionPathUnderRoot(baseArmArg);
        in.baseOidPath = baseOidArg.empty() ? in.oidPath : regionPathUnderRoot(baseOidArg);
    }
    (void)imageArg;
    return in;
}

/// 一个选择器的读数（target + 可选 baseline + 配对差）。
struct SelectorResult {
    MaterialMaskStats target;
    MaterialMaskStats base;
    int64_t targetMaskPx = 0;
    int64_t basePx = 0;
    cv::Mat pairMask;
    PairedDiff diff;
    bool hasDiff = false;
};

SelectorResult evaluateSelector(const MaterialSelector& sel, const std::vector<GlbPrim>& prims,
    const ArmData& target, const ArmData& base, bool hasBaseline)
{
    SelectorResult r;
    const cv::Mat targetMask = selectorMask(target.ids, prims, sel);
    r.target = summarizeMask(targetMask, target.layers);
    r.targetMaskPx = cv::countNonZero(targetMask);
    if (!hasBaseline)
        return r;
    cv::Mat baseMask = selectorMask(base.ids, prims, sel);
    r.base = summarizeMask(baseMask, base.layers);
    r.basePx = cv::countNonZero(baseMask);
    r.pairMask = r.basePx > 0 ? baseMask : targetMask;
    const bool canDiff = r.targetMaskPx > 0 || r.basePx > 0;
    if (canDiff && !target.pairLuma.empty() && !base.pairLuma.empty()) {
        r.diff = pairedLumaDiff(base.pairLuma, target.pairLuma, r.pairMask);
        r.hasDiff = true;
    }
    return r;
}

void printTargetRow(const MaterialSelector& sel, const SelectorResult& r)
{
    std::string name = sel.label();
    if (name.size() > 28)
        name = name.substr(0, 25) + "...";
    const MaterialMaskStats& s = r.target;
    std::printf("  %-28s tPx=%-7lld gbuf=%-7lld(%s) alb=(%s,%s,%s) metal=%s rough=%s "
                "em=%s/%s sc=%s/%s",
        name.c_str(), static_cast<long long>(s.pixels), static_cast<long long>(s.gbufPixels),
        fmtNum(s.gbufFraction).c_str(), fmtNum(s.albedoR).c_str(), fmtNum(s.albedoG).c_str(),
        fmtNum(s.albedoB).c_str(), fmtNum(s.metallicMean).c_str(),
        fmtNum(s.roughnessMean).c_str(), fmtNum(s.emissiveMean).c_str(),
        fmtNum(s.emissiveP95).c_str(), fmtNum(s.sceneMean).c_str(),
        fmtNum(s.sceneP95).c_str());
    if (r.hasDiff)
        std::printf(" | pair px=%lld changed=%lld(%s) |d|=%s",
            static_cast<long long>(r.diff.pixels), static_cast<long long>(r.diff.changed),
            fmtNum(r.diff.changedFraction).c_str(), fmtNum(r.diff.meanAbsDiff).c_str());
    std::printf("\n");
}

void printBaselineRow(const SelectorResult& r)
{
    const MaterialMaskStats& s = r.base;
    std::printf("      baseline: bPx=%-7lld gbuf=%-7lld alb=(%s,%s,%s) metal=%s rough=%s scene=%s\n",
        static_cast<long long>(r.basePx), static_cast<long long>(s.gbufPixels),
        fmtNum(s.albedoR).c_str(), fmtNum(s.albedoG).c_str(), fmtNum(s.albedoB).c_str(),
        fmtNum(s.metallicMean).c_str(), fmtNum(s.roughnessMean).c_str(),
        fmtNum(s.sceneMean).c_str());
}

json selectorJson(const MaterialSelector& sel, const SelectorResult& r, bool hasBaseline)
{
    json row{
        {"selector", sel.label()}, {"material", sel.material}, {"hide_group", sel.hideGroup},
        {"pixels", r.target.pixels}, {"gbuf_pixels", r.target.gbufPixels},
        {"gbuf_fraction", r.target.gbufFraction},
        {"albedo_linear", {nanOr(r.target.albedoR), nanOr(r.target.albedoG),
            nanOr(r.target.albedoB)}},
        {"metallic_mean", nanOr(r.target.metallicMean)},
        {"roughness_mean", nanOr(r.target.roughnessMean)},
        {"roughness_min", nanOr(r.target.roughnessMin)},
        {"roughness_max", nanOr(r.target.roughnessMax)},
        {"emissive_mean", nanOr(r.target.emissiveMean)},
        {"emissive_p95", nanOr(r.target.emissiveP95)},
        {"scene_mean", nanOr(r.target.sceneMean)}, {"scene_p95", nanOr(r.target.sceneP95)},
    };
    if (r.hasDiff)
        row["paired_diff"] = diffJson(r.diff);
    if (hasBaseline) {
        row["target_mask_pixels"] = r.targetMaskPx;
        row["baseline_pixels"] = r.basePx;
        row["baseline"] = baselineStatsJson(r.base);
    }
    return row;
}

/// 掩膜外全局变化：全部选择器配对掩膜的并集之外，两臂线性 luma 的配对差。
json printOutsideDiff(const std::vector<cv::Mat>& pairMasks, const ArmData& target,
    const ArmData& base, bool hasBaseline, std::size_t selectorCount)
{
    if (!hasBaseline || target.pairLuma.empty() || base.pairLuma.empty())
        return nullptr;
    cv::Mat used = unionMask(pairMasks);
    if (used.empty())
        used = cv::Mat::zeros(target.pairLuma.size(), CV_8UC1);
    cv::Mat outside;
    cv::bitwise_not(used, outside);
    const PairedDiff od = pairedLumaDiff(base.pairLuma, target.pairLuma, outside);
    std::printf("\n  掩膜外（%zu 个选择器并集之外）pair 像素=%lld changed=%lld(%s) |d|=%s\n",
        selectorCount, static_cast<long long>(od.pixels), static_cast<long long>(od.changed),
        fmtNum(od.changedFraction).c_str(), fmtNum(od.meanAbsDiff).c_str());
    return diffJson(od);
}

void writeReportJson(const std::string& path, const ResolvedInputs& in, const ArmData& target,
    const ArmData& base, bool hasBaseline, const std::vector<json>& rows,
    const json& outside)
{
    json doc{
        {"version", 1}, {"kind", "material-check"},
        {"glb", in.multiScene ? std::string{} : in.glbPath},
        {"scene", in.multiScene ? in.scenePath : std::string{}},
        {"models_dir", in.multiScene ? in.modelsDir : std::string{}},
        {"arm", armJson(target, in.armDir, in.oidPath, in.transOidPath)},
        {"baseline_arm", hasBaseline ? armJson(base, in.baseDir, in.baseOidPath) : json(nullptr)},
        {"rows", rows}, {"outside_union_diff", outside},
    };
    const std::string out = regionPathUnderRoot(path);
    if (const auto slash = out.find_last_of('/'); slash != std::string::npos)
        std::filesystem::create_directories(out.substr(0, slash));
    writeTextFile(out, doc.dump(2) + "\n", "material-check: 写 JSON 失败: ");
    std::printf("  JSON → %s\n", out.c_str());
}

}  // namespace

int cmdMaterialCheck(const std::string& armArg, const std::string& glbArg,
    const std::string& objectIdArg, const std::string& baselineArmArg,
    const std::string& baselineObjectIdArg, const std::string& materialsArg,
    const std::string& groupsArg, const std::string& imageArg,
    const std::string& baselineImageArg, const std::string& jsonArg,
    const std::string& sceneArg, const std::string& modelsDirArg,
    const std::string& transparentObjectIdArg)
{
    const ResolvedInputs in = resolveInputs(armArg, glbArg, sceneArg, modelsDirArg, objectIdArg,
        transparentObjectIdArg, baselineArmArg, baselineObjectIdArg, imageArg, baselineImageArg);
    const std::vector<GlbPrim> prims = in.multiScene
        ? loadScenePrimitives(in.scenePath, in.modelsDir)
        : parseGlbPrimitives(in.glbPath);
    ArmData target = loadArm(in.armDir, in.oidPath, regionPathUnderRoot(imageArg), "target",
        in.transOidPath);
    const bool hasBaseline = !in.baseDir.empty();
    ArmData base;
    if (hasBaseline)
        base = loadArm(in.baseDir, in.baseOidPath, in.baseImagePath, "baseline");
    const auto selectors = buildSelectors(materialsArg, groupsArg, prims);
    if (selectors.empty())
        throw std::runtime_error("material-check: 没有可选的材质/隐藏组（--materials/--groups "
                                 "为空且 glb 里没有材质名）");
    std::printf("\n── material-check｜arm=%s（frame %lld）%s ──\n", in.armDir.c_str(),
        static_cast<long long>(target.manifest.frame),
        hasBaseline ? "｜有 baseline" : "｜无 baseline（单臂读数）");
    std::printf("  source=%s｜prims=%zu｜selectors=%zu｜pair lhs=%s rhs=%s\n",
        (in.multiScene ? in.scenePath : in.glbPath).c_str(),
        prims.size(), selectors.size(),
        target.pairSource.empty() ? "none" : target.pairSource.c_str(),
        hasBaseline && !base.pairSource.empty() ? base.pairSource.c_str() : "none");
    std::printf("  读法：gbuf=G-buffer 存在像素（albedo.a>0）；alb=线性 sRGB 均值；metal/rough=[0,1]；"
                "em/sc=线性 luma；pair 差只用 baseline 掩膜（无基线用 target）\n");

    std::vector<cv::Mat> pairMasks;
    std::vector<json> rows;
    for (const auto& sel : selectors) {
        SelectorResult r = evaluateSelector(sel, prims, target, base, hasBaseline);
        if (!r.pairMask.empty() && cv::countNonZero(r.pairMask) > 0)
            pairMasks.push_back(r.pairMask.clone());
        printTargetRow(sel, r);
        if (hasBaseline)
            printBaselineRow(r);
        rows.push_back(selectorJson(sel, r, hasBaseline));
    }
    const json outside = printOutsideDiff(pairMasks, target, base, hasBaseline, selectors.size());
    if (!jsonArg.empty())
        writeReportJson(jsonArg, in, target, base, hasBaseline, rows, outside);
    return 0;
}

}  // namespace Knodax::imgqa
