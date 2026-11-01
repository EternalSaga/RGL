// shadow-cutout —— MASK 材质的阴影**必须做 alpha 镂空**（两臂同源、只差 shadow.lua 的 mode）。
//
// ── 这台仪器防的是哪一个真实缺陷 ────────────────────────────────────────────────
// commit 62bb181 给阴影 depth pass 补了 alpha-test（门控 SPV 变体
// `shadow.mesh/frag_SHADOW_ALPHA_TEST`，管线条目 spec 名 = `shadow_mask`，装配点 =
// `rgl/main_assets.cppm` 的 `if (prim.alphaModeMask)`）。它修的是「树荫/栅栏的镂空遮挡体
// 投出一整块实心影子」。补完之后**只有单测与三枚截图锚在管**：shader 里那行 `discard`
// 被删/写反/阈值挪走，没有任何像素级判据会喊——这正是本项目反复踩的「看起来已完工」。
//
// ── 靶 = 单变量对照（为什么比值能直接读成「有没有 alpha-test」）─────────────────
// 两张**完全相同**的水平卡片（0.6×0.6 m，y=1.0）、**共用同一张** 4×4 棋盘贴图
// （alpha 0/1 交替，不透明占比 = 0.5），唯一差别 = 材质上的 alphaMode：
//   · 左卡 MASK + cutoff 0.5 ⟹ 阴影 depth pass 必须采 A 并 discard ⟹ 影子**镂空**；
//   · 右卡 OPAQUE（不写键）⟹ A 被忽略 ⟹ 影子**实心**。
// 地面落区 = 卡片沿光方向落到 y=0 的平移（世界偏移由光向闭式给，见 qa_scenes 场景 11）。
// 两臂 = 同机位同帧、只差 `shadow.lua` 的 mode = csm / none（开关对拍，albedo / 曝光 /
// ACES / AO / env 全约掉，剩下只有阴影项）。于是：
//
//     cov = mean_RGB clip((L_none − L_csm)/(L_none + ε), 0, 1)   （线性域，同 shadow-grain）
//     ratio = covMask / covOpaque
//
// 两臂几何/阴影图/归一化分母全部相同 ⟹ 环境光与黑度在**比值**里相消；alpha-test 活着时
// 只有一半的 texel 写深度 ⟹ 落区平均覆盖度恰为 OPAQUE 的一半 ⟹ ratio ≈ alphaCoverage。
//
// ── 三条判决线为什么这样分（缺一条就退化成假绿）───────────────────────────────
// 1 `shadow-cutout-mask-ratio`（**主判据**）：ratio ∈ [f − 0.10, f + 0.10]，f = manifest
//    的 alphaCoverage。0.10 = f 的 20%：容差吸收 PCF 边缘带与两臂各自的纹素对齐差
//    （落区 0.6 m、棋盘格 0.15 m、c0 纹素毫米级），但 0.10 远小于「实心影」给出的
//    ratio = 1 的偏差（|1 − 0.5| = 0.5 = 5×容差）⟹ 它红的形态只能是 alpha-test 失效。
// 2 `shadow-cutout-opaque-anchor`（**阳性锚点**）：covOpaque ≥ 0.35。证明影子真的在，
//    否则 ratio 是 0/0 的假绿（本项目最忌的形态）。下限来自其它阴影仪器的实测：完全
//    遮挡的像素在 shadow-* 系列里落在 0.6–0.9；0.35 只当「影子存在」的地板。
// 3 `shadow-cutout-clean`（干净性）：两张落区各向外膨胀 8 px 后的补集里 cov 不得超 0.02，
//    同时区域内 cov 均值 ≥ 0.05（「区域内确实有影」）。没有它，ratio 对「落区框到了别的
//    地面」与「游离影污染了区域」是瞎的——比值可以很漂亮而量到的不是目标落区。
//
// ── 前置自检一律抛 rc=3（不许出 PASS；先例 = blend-sort / blend-lit）────────────
// 缺 .glb / .manifest.json（错误消息给生成命令）· 采集尺寸不符 · 两个落区互相重叠或与
// 任一卡片的屏幕四边形重叠 · covOpaque < 0.05（「这次测量没有意义」）· camera.lua 与
// manifest 机位不一致 · 贴图 alpha 覆盖率与 manifest 不一致（生成器漂了）。
// 这些都不是「判据红了」而是「量具不在它以为的位置上」，出 PASS/FAIL 都会骗人。
//
// ── 为什么没有 flag ────────────────────────────────────────────────────────────
// 靶、臂、帧号、阈值都是量具的组成部分：能调 = 能调绿。帧号走 llm_shot.delay_frames
// 钉死（RPC /shot 落在哪帧 = 墙钟）。冻结配置 = `qa/configs/shadow_cutout/`，工具只改
// **副本**（两臂的 shadow.lua 与 llm_shot.file），仓库里的冻结目录一个键不碰。
//
// ── 变异红线（哪个变异让我红；实跑读数见交付说明）──────────────────────────────
//   · 灵魂变异：把 `rgl/main_assets.cppm` 的 `if (prim.alphaModeMask)` 短路成
//     `if (false && prim.alphaModeMask)`（模拟「阴影不做 alpha-test」）→ MASK 卡片投出
//     实心影 → ratio → 1 ⟹ **主判据红**，J2/J3 仍绿（它们不测 alpha-test）。
//   · 把贴图的 A 全改成 255 → 贴图覆盖率 1.0 ≠ manifest 0.5 → 前置自检抛（rc=3）。
//   · 把 shadow.lua 两臂写成同值 → 引擎回显对账抛（静默换臂 = 全部读数作废）。
//   · 机位挪到落区与卡片重叠 → 四边形互斥守卫抛（rc=3）。
#include "imgqa.h"
#include "engine_lua_edit.h"
#include "shadow_cutout.h"
#include "shadow_grain_metric.h"  // grainCoverage：cov 口径与 shadow-grain 同式同序

#include <opencv2/core.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace RGL::imgqa {
namespace {

namespace fs = std::filesystem;

constexpr const char* kConfigDir = "qa/configs/shadow_cutout";
constexpr const char* kProfileDir = "build/rgl/imgqa_shadow_cutout_profile";

std::string readFileText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到文件: " + p.string());
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

void writeFileText(const fs::path& p, const std::string& text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error("写不进文件: " + p.string());
    out << text;
}

/// 两臂 = shadow.lua 的整份内容。只差 mode，其余键两臂逐字相同（单变量对照）。
const std::vector<CutoutArm>& cutoutArms()
{
    static const std::vector<CutoutArm> kArms = {
        {"none", "none", "return { mode = \"none\", izb = { on = false } }\n"},
        {"csm", "csm", "return { mode = \"csm\", izb = { on = false } }\n"},
    };
    return kArms;
}

/// 冻结 runtime.lua 的采集形态必须被钉死（帧号/尺寸是量具的组成部分，改 = 换靶）。
void requireRuntimePinned()
{
    const fs::path p = fs::path(projectRoot()) / kConfigDir / "runtime.lua";
    const std::string text = readFileText(p);
    const auto need = [&](const char* s) {
        if (text.find(s) == std::string::npos)
            throw std::runtime_error("冻结 runtime.lua 缺 `" + std::string(s) + "`——采集形态"
                "（headless 自截 / 帧号 / 尺寸）是量具的组成部分，改它必须重推判据："
                + p.string());
    };
    need("llm_debug = true");
    need("delay_frames = 8");
    need("size = { 1280, 720 }");
}

/// camera.lua ↔ manifest 的机位对账（同 blend_lit / blend_sort 的先例）：采样区域是按
/// manifest 那组相机解析投影的，而引擎实际用 camera.lua。不一致 = 区域框到别的几何上，
/// 而「比值 ≈ 0.5」照旧可能成立 = 假绿。不一致即抛。
void requireCameraAgreement(const CutoutTarget& t)
{
    const fs::path lua = fs::path(projectRoot()) / kConfigDir / "camera.lua";
    const std::string text = readFileText(lua);
    const std::string where = lua.string();
    const auto position = parseLuaVec3(topLevelValueOf(text, "position", where),
        "camera.lua 的 position");
    const auto target = parseLuaVec3(topLevelValueOf(text, "target", where),
        "camera.lua 的 target");
    const double fov = std::stod(topLevelValueOf(text, "fovDegrees", where));
    const auto same = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
    };
    if (!same(position, t.camera.position) || !same(target, t.camera.target)
        || fov != t.camera.fovDegrees)
        throw std::runtime_error(
            "camera.lua 与 manifest 的 cameras.cutout 不一致 ⟹ 区域会框到别的几何上，"
            "而比值照旧可能成立 = 假绿。拒跑。\n  两处必须一起改：qa/configs/shadow_cutout/"
            "camera.lua 与 tools/qa_scenes.py 的 CUTOUT_CAM");
}

/// 把冻结目录整份复制到 build/rgl 下，只改副本的两处（**不碰仓库里的冻结目录**）：
/// 本臂的 shadow.lua 全文 + llm_shot.file。改不到键必须抛（没改到也照跑 = 两臂跑同一份
/// 场景/配置，然后对着一张图报数）。
std::string stageProfile(const CutoutArm& arm)
{
    const fs::path src = fs::path(projectRoot()) / kConfigDir;
    const fs::path dst = fs::path(projectRoot()) / kProfileDir;
    if (!fs::is_directory(src))
        throw std::runtime_error(std::string("找不到冻结配置目录 ") + src.string()
            + "——本命令的输入就是这份冻结配置，没有它无从可测");
    std::error_code ec;
    fs::remove_all(dst, ec);
    fs::create_directories(dst);
    for (const auto& e : fs::directory_iterator(src))
        fs::copy_file(e.path(), dst / e.path().filename(), fs::copy_options::overwrite_existing);

    writeFileText(dst / "shadow.lua", arm.shadowLua);
    const fs::path runtime = dst / "runtime.lua";
    std::string rt = readFileText(runtime);
    const std::string shot = "screenshots/imgqa_shadow_cutout_" + arm.name + ".png";
    replaceValueInBlock(rt, "runtime.lua", "llm_shot", "file", "\"" + shot + "\"");
    writeFileText(runtime, rt);
    if (readFileText(runtime).find("file = \"" + shot + "\"") == std::string::npos)
        throw std::runtime_error("改写后的 runtime.lua 里没有 llm_shot.file = " + shot
            + "——写后读回自检失败（写了不等于生效）");
    return dst.string();
}

/// 引擎回显对账：路线行 `shadow: mode=…` 证明 shadow.lua 覆写真的生效（静默换臂 = 全部
/// 读数作废）。两臂都必须留下这一行；拼错键/写法不生效时它会缺席。
void requireShadowEcho(const CutoutArm& a)
{
    const fs::path log = fs::path(projectRoot()) / "build/rgl/imgqa_run.log";
    const std::string txt = readFileText(log);
    const std::string want = "shadow: mode=" + a.wantMode;
    if (txt.find(want) == std::string::npos)
        throw std::runtime_error("臂 " + a.name + " 的引擎回显里没有 `" + want
            + "` ⟹ shadow.lua 覆写没生效（静默换臂），全部读数作废，见 " + log.string());
}

/// 采一臂：副本配置 → 引擎跑到自然退出（llm_debug 自截）→ 读图。
cv::Mat captureArm(const CutoutArm& a)
{
    const std::string profile = stageProfile(a);
    const std::string png = buildRglDir() + "/screenshots/imgqa_shadow_cutout_" + a.name
        + ".png";
    std::error_code ec;
    fs::remove(png, ec);  // 旧图留在原地 = 本臂没出图也照样「读图成功」= 假绿
    runEngineOnce(profile);
    requireShadowEcho(a);
    if (!fs::exists(png))
        throw std::runtime_error("臂 " + a.name + " 没出图: " + png
            + "（冻结 runtime.lua 的 llm_debug/llm_shot 被改了吗？本命令跑之前已把该文件删掉，"
              "所以这里不可能是上一轮的残留）");
    return readPngBgr(png);
}

/// 采集尺寸三方对账（manifest / 常量 / 实际 PNG）。区域坐标按 manifest 尺寸解析，
/// 对不上 = 「测量没有意义」，抛而不是判红。
void requireCaptureSizes(const std::array<cv::Mat, kCutoutArmCount>& img,
    const CutoutTarget& t)
{
    for (size_t i = 0; i < img.size(); ++i) {
        if (img[i].type() != CV_8UC3)
            throw std::runtime_error("臂 " + cutoutArms()[i].name + " 的截图不是 CV_8UC3");
        if (img[i].cols != t.captureWidth || img[i].rows != t.captureHeight)
            throw std::runtime_error("臂 " + cutoutArms()[i].name + " 的截图 " 
                + std::to_string(img[i].cols) + "x" + std::to_string(img[i].rows)
                + " != manifest captureSize " + std::to_string(t.captureWidth) + "x"
                + std::to_string(t.captureHeight)
                + "——区域坐标是按 manifest 尺寸解析算的，换画幅要同时改 runtime.lua / "
                  "llm_shot.size 与 qa_scenes.py 的 CUTOUT_CAPTURE");
        if (img[i].cols != kCutoutWidth || img[i].rows != kCutoutHeight)
            throw std::runtime_error("采集尺寸与钉死的 " + std::to_string(kCutoutWidth) + "x"
                + std::to_string(kCutoutHeight) + " 不符");
    }
}

/// 干净性判据的 keepMask：两落区栅格化后并集，再各向外膨胀 margin px。
cv::Mat buildCleanKeepMask(const CutoutTarget& t, int cols, int rows)
{
    cv::Mat keep = cv::Mat::zeros(rows, cols, CV_8UC1);
    for (const auto& r : t.regions) {
        const cv::Mat m = cutoutRasterizePolygon(r.screen, cols, rows);
        cv::bitwise_or(keep, m, keep);
    }
    return dilateMask(keep, kCutoutCleanMarginPx);
}

}  // namespace

int cmdShadowCutout()
{
    std::printf("shadow-cutout —— MASK 材质的阴影必须做 alpha 镂空（靶 = shadow_cutout）\n");
    std::printf("  两臂 = 同靶同机位同帧、只差 shadow.lua 的 mode：csm（被遮）vs none（分母）\n");
    std::printf("  帧号 = 第 %d 帧（llm_shot.delay_frames 写死）；采集 %dx%d\n",
        kCutoutDelayFrames, kCutoutWidth, kCutoutHeight);

    CutoutTarget t = loadCutoutTarget();  // 缺靶 = 抛（不 SKIP）
    std::printf("  靶 = %s（MASK 卡片 + OPAQUE 对照卡片，共用 4×4 alpha 棋盘；f = %.3f）\n",
        kCutoutGlbStem, t.alphaCoverage);

    // ── 前置自检（全部抛 rc=3，先于跑引擎；「这次测量没有意义」不配报 PASS）──────
    requireRuntimePinned();
    requireCameraAgreement(t);
    const double texCov = requireCutoutTextureAgreement(t);
    std::printf("  贴图自检：GLB 内嵌 baseColor 的 A 覆盖率 = %.3f（= manifest）\n", texCov);

    Projector proj = makeProjector(t.camera, t.captureWidth, t.captureHeight);
    projectCutoutTarget(t, proj);
    requireCutoutScreenDisjoint(t);
    std::printf("  几何自检：落区/卡片全部在画内、屏幕四边形两两不交（区域来自几何）\n");

    std::array<cv::Mat, kCutoutArmCount> img{};
    for (size_t i = 0; i < cutoutArms().size(); ++i) {
        img[i] = captureArm(cutoutArms()[i]);
        std::printf("  ✓ 臂 %-4s %dx%d\n", cutoutArms()[i].name.c_str(), img[i].cols, img[i].rows);
    }
    requireCaptureSizes(img, t);

    // 采集尺寸与 manifest 一致 ⟹ 用实际画幅重建投影器（与上面那次同值；口径不写死）。
    proj = makeProjector(t.camera, img[0].cols, img[0].rows);
    projectCutoutTarget(t, proj);

    const cv::Mat cov = grainCoverage(img[kCutoutArmCsm], img[kCutoutArmNone]);
    const CutoutQuad& maskRegion = cutoutRegion(t, "mask");
    const CutoutQuad& opaqueRegion = cutoutRegion(t, "opaque");
    const double covMask = cutoutRegionMean(cov, maskRegion.screen);
    const double covOpaque = cutoutRegionMean(cov, opaqueRegion.screen);
    std::printf("  落区 cov：mask = %.4f（%d px）  opaque = %.4f（%d px）\n", covMask,
        cv::countNonZero(cutoutRasterizePolygon(maskRegion.screen, cov.cols, cov.rows)),
        covOpaque,
        cv::countNonZero(cutoutRasterizePolygon(opaqueRegion.screen, cov.cols, cov.rows)));

    if (covOpaque < kCutoutMeasureFloor)
        throw std::runtime_error("covOpaque = " + cutoutFixed4(covOpaque) + " < "
            + cutoutFixed3(kCutoutMeasureFloor) + "——这次测量没有意义（分母太黑，比值无解释）。"
              "先查 shadow.lua 的 mode 回显、光源方向、卡片是否真的在画内；本命令拒绝在这个"
              "读数上出 PASS/FAIL");

    const cv::Mat keep = buildCleanKeepMask(t, cov.cols, cov.rows);
    const CutoutOutsideStat outside = cutoutOutsideStat(cov, keep, kCutoutCleanMaxCov);

    std::vector<Verdict> vs;
    pushCutoutRatioVerdict(vs, covMask, covOpaque, t.alphaCoverage);
    pushCutoutOpaqueAnchorVerdict(vs, covOpaque);
    pushCutoutCleanVerdict(vs, outside, covMask, covOpaque);

    std::printf("\n");
    for (const auto& v : vs)
        std::cout << "  " << v.line() << "\n";
    for (const auto& v : vs)
        std::printf("\n  [%s] 容差理由: %s\n", v.name.c_str(), v.whyTol.c_str());

    logCall("shadow-cutout",
        {{"glb", std::string(kCutoutGlbStem)}, {"delay_frames", std::to_string(kCutoutDelayFrames)},
            {"arms", "none,csm"}, {"alphaCoverage", cutoutFixed3(t.alphaCoverage)},
            {"covMask", cutoutFixed4(covMask)}, {"covOpaque", cutoutFixed4(covOpaque)},
            {"outsideMax", cutoutFixed4(outside.maximum)}},
        vs);
    const bool ok = std::ranges::all_of(vs, [](const Verdict& v) { return v.ok; });
    std::printf("\n%s\n", ok ? "全部判据绿" : "有判据红（正文点名先查哪一层）");
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
