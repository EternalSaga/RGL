// transparent-gi —— 透明（BLEND）段**必须消费 RTGI 探针网格**（债-181）。
//
// ── 这台仪器防的是哪一个真实缺陷 ────────────────────────────────────────────────
// commit 5ce2281 让透明段与不透明段共用 `rgl/shaders/rtgi.slang` 的 `rtgiGridReady` /
// `rtgiDiffuse`（口径 = GI 可消费时**整项移除 IBL 漫反射**再加 GI），但交付场景 bistro 的
// 132 个材质里 `BLEND = 0` ⟹ 这条行为在出厂图上**结构性不可见**。今天的唯一证据是一次性
// A/B（把透明段临时改回旧形态，`qa/configs/blend_lit` 上门开差 20.02% 像素）——改坏了
// 没有任何常驻判据会喊。本命令把「透明段吃了 GI」变成一条可重放的像素检查。
//
// ── 为什么用**颜色**做判据（而不是整体亮度比较）──────────────────────────────────
// GI 的色相在合成之后仍然可辨，而亮度会被曝光/tonemap 吃掉。靶里一块大红块
//（baseColor = (1,0,0)；RTGI 命中发射色 = baseColorFactor，债-169 的口径）把附近
// 板/参照条的 GI 染红。量
//     redness(p) = R(p) / max(R+G+B, ε)（逐像素，sRGB 图像；两区同一个算子）
//
// ── 靶的形状（三条非显然决定；理由全文 → qa_scenes.py 的 scene_transparent_gi）──
//   · 红块在**相机背后**（z=9、画外）：覆盖板/条 +Z 前半球的一大块，结构上不遮挡测量区。
//   · ref/neutral 是与板**同深度**（z=1）的独立不透明窄条，不是 z=−2 的后墙：
//     RTGI 把 BLEND 当不透明命中面，板会挡住后墙朝 +Z 的视线。
//   · 背景后墙是**暗中性 unlit**：不吃 GI ⟹ 旧形态的合成恒为中性。
//   · rtgi.grid 的 z 下界 = 1.0（板所在深度）：z<1 的探针在板背后，会先打到板本身。
//
// ── 三个区域与三条判决线（区域全部来自 manifest 的世界角点，不写屏幕矩形）──────
//   pane_blend   = BLEND 板（alpha = 0.5）的屏幕四边形（manifest 角点投影）
//   pane_opaque  = 同材质 OPAQUE 板的屏幕四边形
//   ref_blend / ref_opaque = 两块板左侧、**同深度**的不透明参照条
//   neutral      = 同深度、远左端的中性基线（离红块更远）
//
//   J1 `transparent-gi-consumed`（**主判据**）：redness(pane_blend)/redness(ref_blend) ≥ 0.75
//      闭式：吃 GI ⟹ 板自己的漫反射来自红色 GI（与 ref 同一张网格、同一深度）⟹ 比值 ≈ 1；
//            旧形态 ⟹ 板自己的漫反射不来自 GI（本靶 env intensity=0 ⟹ 板自身近黑），
//            合成 = 0.5·板自身 + 0.5·暗中性背板 ⟹ 中性 ⟹ 比值 ≈ (1/3)/ref。
//            0.75 = 两个假设的中点，**不由实测倒钉**。
//   J2 `transparent-gi-scene-contrast`（**阳性锚点**）：两条 ref 的红度都比 neutral 高 ≥ 0.05
//      （红块弹射确实存在）；它红时 J1 的绿**不作数**。
//   J3 `transparent-gi-opaque-twin`（**同画面对照**）：redness(pane_opaque)/redness(ref_opaque)
//      ≥ 0.75。不透明板没有混合稀释，理应 ≈ 1——证明「信号本身在该位置成立」。
//
// ── 实测读数（本机 8060S / RADV，2026-11-02，第 8 帧 1280×720）────────────────
//   修好（吃 GI）：pane_blend 0.8185 · ref_blend 0.7908 · J1 = **1.0350**；
//                 pane_opaque 0.8106 · ref_opaque 0.7717 · J3 = **1.0504**；
//                 neutral 0.6517 ⟹ J2 两条差 0.1391 / 0.1200。
//   变异（transparent.frag 改回旧形态 + 重编）：pane_blend 0.3333 · J1 = **0.4215（红）**；
//                 J2/J3 逐数不变（OPAQUE 对照走 light.frag，不随透明段变异）。
//
// ── 前置自检一律抛 rc=3（不许出 PASS；先例 = blend-lit / shadow-cutout）─────────
// 缺 `.glb` / manifest（错误消息给生成命令）· 采集尺寸不符 · 五个区域屏幕四边形互相重叠
// （红块完整在画内时也要求与它不交；红块完全在画外时它没有屏幕 footprint）·
// `redness(ref) − redness(neutral)` 为负（场景摆反了）· camera.lua 与 manifest 机位不一致 ·
// 区域红度低于「测量有意义」地板。
//
// ── 为什么没有 flag ────────────────────────────────────────────────────────────
// 靶、帧号、阈值都是量具的组成部分：能调 = 能调绿。冻结配置 = `qa/configs/transparent_gi/`，
// 工具只改**副本**的 llm_shot.file，仓库里的冻结目录一个键不碰。
//
// ── 变异红线（哪个变异让我红）──────────────────────────────────────────────────
//   把 `rgl/shaders/transparent.frag.slang` 临时改回旧形态（`diffuseWeight` 恒 1.0、
//   去掉 `color += rtgiDiffuse(...)`）→ J1 红（0.4215）、J2/J3 绿（OPAQUE 对照走
//   light.frag，不受透明段改动影响）。
#include "imgqa.h"
#include "engine_lua_edit.h"
#include "shadow_kernel_metric.h"  // Projector / makeProjector（投影口径唯一出处）
#include "transparent_gi.h"
#include "transparent_gi_metric.h"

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

constexpr const char* kConfigDir = "qa/configs/transparent_gi";
constexpr const char* kProfileDir = "build/rgl/imgqa_transparent_gi_profile";
constexpr const char* kShotFile = "screenshots/imgqa_transparent_gi.png";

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

/// 冻结 runtime.lua 的采集形态必须被钉死（帧号/尺寸/RTGI 门是量具的组成部分，
/// 改 = 换靶）。`rtgi.enabled = true` 尤其承重：本靶测的就是 GI 可消费时的行为。
void requireRuntimePinned()
{
    const fs::path p = fs::path(projectRoot()) / kConfigDir / "runtime.lua";
    const std::string text = readFileText(p);
    const auto need = [&](const char* s) {
        if (text.find(s) == std::string::npos)
            throw std::runtime_error("冻结 runtime.lua 缺 `" + std::string(s) + "`——采集形态"
                "（headless 自截 / 帧号 / 尺寸 / RTGI 门）是量具的组成部分，改它必须重推判据："
                + p.string());
    };
    need("headless = true");
    need("llm_debug = true");
    need("delay_frames = 8");
    need("size = { 1280, 720 }");
    need("rtgi = {");
    need("enabled = true");
    need("rays_per_probe = 256");

    // 环境 HDR 也是**同一次生成**的产物（暗中性程序化图）：缺了它，RTGI 天空表与 IBL
    // 都没有输入，引擎会静默回落/告警——本命令先在这里点名生成命令。
    const fs::path sceneLua = fs::path(projectRoot()) / kConfigDir / "scene.lua";
    if (readFileText(sceneLua).find("hdr = \"env/transparent_gi_dim.hdr\"") == std::string::npos)
        throw std::runtime_error("冻结 scene.lua 的 environment.hdr 不是 "
            "env/transparent_gi_dim.hdr——本靶依赖暗中性程序化 HDR 把 GI 天空项压小："
            + sceneLua.string());
    const fs::path envHdr = fs::path(buildRglDir()) / "env/transparent_gi_dim.hdr";
    if (!fs::exists(envHdr))
        throw std::runtime_error("环境 HDR 不存在: " + envHdr.string()
            + "\n  生成：python3 tools/qa_scenes.py --out build/rgl/models --only transparent_gi"
              "（该场景同时写 build/rgl/env/transparent_gi_dim.hdr）");
}

/// camera.lua ↔ manifest 的机位对账（同 blend_lit / shadow_cutout 的先例）：采样区是按
/// manifest 那组相机解析投影的，而引擎实际用 camera.lua。不一致 = 区域框到别的几何上，
/// 而「比值 ≥ 0.75」照旧可能成立 = 假绿。不一致即抛。
void requireCameraAgreement(const TransparentGiTarget& t)
{
    const fs::path lua = fs::path(projectRoot()) / kConfigDir / "camera.lua";
    const std::string text = readFileText(lua);
    const std::string where = lua.string();
    Engine::Camera actual;
    actual.position = parseLuaVec3(topLevelValueOf(text, "position", where),
        "camera.lua 的 position");
    actual.target = parseLuaVec3(topLevelValueOf(text, "target", where), "camera.lua 的 target");
    actual.fovDegrees = std::stod(topLevelValueOf(text, "fovDegrees", where));
    requireTransparentGiCameraAgreement(t.camera, actual);
}

/// 把冻结目录整份复制到 build/rgl 下，只改副本的 llm_shot.file（**不碰仓库里的冻结目录**）。
/// 改不到键必须抛：没改到也照跑 = 读上一轮的旧图（或读到不存在的路径），白跑一次引擎才出声。
std::string stageProfile()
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

    const fs::path runtime = dst / "runtime.lua";
    std::string rt = readFileText(runtime);
    replaceValueInBlock(rt, "runtime.lua", "llm_shot", "file", std::string("\"") + kShotFile + "\"");
    writeFileText(runtime, rt);
    const std::string want = std::string("file = \"") + kShotFile + "\"";
    if (readFileText(runtime).find(want) == std::string::npos)
        throw std::runtime_error("改写后的 runtime.lua 里没有 llm_shot.file = " + std::string(kShotFile)
            + "——写后读回自检失败（写了不等于生效）");
    return dst.string();
}

/// 跑一次引擎并读图。🔴 跑之前先删目标 PNG：上一轮的旧图留在原地时，本轮即使一帧都没截
/// 出来，读图也照样成功——判据会拿上一轮的图给这一轮发绿。
cv::Mat captureImage(const std::string& profile)
{
    const std::string png = buildRglDir() + "/" + kShotFile;
    std::error_code ec;
    fs::remove(png, ec);
    runEngineOnce(profile);
    if (!fs::exists(png))
        throw std::runtime_error("引擎跑完了但没有出图: " + png
            + "（冻结 runtime.lua 的 llm_debug / llm_shot 被改了吗？本命令跑之前已把该文件"
              "删掉，所以这里不可能是上一轮的残留）");
    return readPngBgr(png);
}

/// 「这次测量没有意义」的地板（前置抛）：区域红度太低 = 分子/分母接近 0/0，比值无解释。
void requireRednessMeasurable(double paneBlend, double refBlend, double paneOpaque,
    double refOpaque, double neutral)
{
    const auto need = [](const char* name, double v) {
        if (v < kTransparentGiRednessFloor)
            throw std::runtime_error(std::string("redness(") + name + ") = "
                + transparentGiFixed4(v) + " < " + transparentGiFixed3(kTransparentGiRednessFloor)
                + "——区域太暗，红度接近 0/0，比值无解释。先查采集图是否正常、区域投影是否"
                  "落在材质上；本命令拒绝在这个读数上出 PASS/FAIL");
    };
    need("pane_blend", paneBlend);
    need("ref_blend", refBlend);
    need("pane_opaque", paneOpaque);
    need("ref_opaque", refOpaque);
    need("neutral", neutral);
}

void printRegion(const TransparentGiTarget& t, const char* role)
{
    const auto& r = transparentGiRegion(t, role);
    std::printf("    %-12s x[%d,%d) y[%d,%d)\n", role, r.bounds.x,
        r.bounds.x + r.bounds.width, r.bounds.y, r.bounds.y + r.bounds.height);
}

}  // namespace

int cmdTransparentGi()
{
    std::printf("transparent-gi —— 透明段必须消费 RTGI 探针网格（靶 = transparent_gi）\n");
    std::printf("  单帧自截：第 %d 帧，%dx%d；判据 = 红度比（吃 GI ⟹ ≈1，只吃 IBL ⟹ ≈1−alpha）\n",
        kTransparentGiDelayFrames, kTransparentGiWidth, kTransparentGiHeight);

    TransparentGiTarget t = loadTransparentGiTarget();  // 缺靶 = 抛（不 SKIP）
    std::printf("  靶 = %s（BLEND + OPAQUE 同材质板；alpha = %.3f；红块中心 = (%.2f, %.2f, %.2f)）\n",
        kTransparentGiGlbStem, t.alpha, t.redCenter[0], t.redCenter[1], t.redCenter[2]);

    // ── 前置自检（全部抛 rc=3，先于跑引擎；「这次测量没有意义」不配报 PASS）──────
    requireRuntimePinned();
    requireCameraAgreement(t);
    Projector proj = makeProjector(t.camera, t.captureWidth, t.captureHeight);
    projectTransparentGiTarget(t, proj);
    requireTransparentGiScreenDisjoint(t);
    std::printf("  几何自检：五个区域全在画内、屏幕四边形两两不交（区域来自几何）；红块 %s\n",
        t.redInFrame ? "完整在画内且与区域不交" : "完全在画外/相机背后（无屏幕 footprint）");
    for (const char* role : {"pane_blend", "pane_opaque", "ref_blend", "ref_opaque", "neutral"})
        printRegion(t, role);

    // ── 采集（副本配置，不改冻结目录）────────────────────────────────────────────
    const std::string profile = stageProfile();
    std::printf("\n  跑引擎（%s）\n", profile.c_str());
    const cv::Mat bgr = captureImage(profile);
    requireTransparentGiCaptureSize(bgr.cols, bgr.rows, t.captureWidth, t.captureHeight);
    std::printf("  ✓ 出图 %dx%d\n", bgr.cols, bgr.rows);

    // ── 度量：红度场 + 五个区域均值 ──────────────────────────────────────────────
    const cv::Mat redness = transparentGiRedness(bgr);
    const double paneBlend = transparentGiRegionMean(redness,
        transparentGiRegion(t, "pane_blend").screen);
    const double paneOpaque = transparentGiRegionMean(redness,
        transparentGiRegion(t, "pane_opaque").screen);
    const double refBlend = transparentGiRegionMean(redness,
        transparentGiRegion(t, "ref_blend").screen);
    const double refOpaque = transparentGiRegionMean(redness,
        transparentGiRegion(t, "ref_opaque").screen);
    const double neutral = transparentGiRegionMean(redness,
        transparentGiRegion(t, "neutral").screen);
    std::printf("  红度：pane_blend = %.4f  pane_opaque = %.4f  ref_blend = %.4f  "
                "ref_opaque = %.4f  neutral = %.4f\n",
        paneBlend, paneOpaque, refBlend, refOpaque, neutral);

    requireRednessMeasurable(paneBlend, refBlend, paneOpaque, refOpaque, neutral);
    requireTransparentGiContrastPositive(refBlend, refOpaque, neutral);

    std::vector<Verdict> vs;
    pushTransparentGiConsumedVerdict(vs, paneBlend, refBlend, t.alpha);
    pushTransparentGiContrastVerdict(vs, refBlend, refOpaque, neutral);
    pushTransparentGiOpaqueVerdict(vs, paneOpaque, refOpaque);

    std::printf("\n");
    for (const auto& v : vs)
        std::cout << "  " << v.line() << "\n";
    for (const auto& v : vs)
        std::printf("\n  [%s] 容差理由: %s\n", v.name.c_str(), v.whyTol.c_str());

    logCall("transparent-gi",
        {{"glb", std::string(kTransparentGiGlbStem)},
            {"delay_frames", std::to_string(kTransparentGiDelayFrames)},
            {"alpha", transparentGiFixed3(t.alpha)},
            {"paneBlend", transparentGiFixed4(paneBlend)},
            {"paneOpaque", transparentGiFixed4(paneOpaque)},
            {"refBlend", transparentGiFixed4(refBlend)},
            {"refOpaque", transparentGiFixed4(refOpaque)},
            {"neutral", transparentGiFixed4(neutral)},
            {"ratioBlend", transparentGiFixed4(refBlend > 0.0 ? paneBlend / refBlend : 0.0)},
            {"ratioOpaque", transparentGiFixed4(refOpaque > 0.0 ? paneOpaque / refOpaque : 0.0)}},
        vs);
    const bool ok = std::ranges::all_of(vs, [](const Verdict& v) { return v.ok; });
    std::printf("\n%s\n", ok ? "全部判据绿" : "有判据红（正文点名先查哪一层）");
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
