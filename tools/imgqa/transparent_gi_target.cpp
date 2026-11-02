// transparent_gi_target.cpp —— `transparent-gi` 的**靶侧**：manifest `measure` 块的读取 +
// 「世界角点 → 屏幕四边形」的投影 + 区域/红块互斥守卫 + 三个可单测的前置守卫。
// 缝 = 靶（改测量接口形状动本文件，改判决线动 transparent_gi_judge.cpp，改采集动
// transparent_gi.cpp）。
//
// 「区域来自几何」是 imgqa 的硬纪律：五个测量区与红块正面的屏幕多边形全部由 manifest 的
// 世界坐标角点经针孔投影得出，C++ 不重抄任何几何常量（重抄 = 第二真相，改靶必漂）。
// 红块允许**完全在画外/相机背后**（本靶的设计）：四个角全投不出 ⟹ 没有屏幕 footprint，
// 结构上不可能与测量区重叠；四个角全在画内 ⟹ 用完整 silhouette 做互斥；**部分可见 = 抛**
// （半片 silhouette 无法可靠判互斥，正是「挡了一半 ref 带而守卫看不见」的假绿形态）。
//
// ## 变异红线（哪个变异让我红）
//   · 把区域角点换成屏幕矩形 / 外接盒 → 区域均值会把域外像素算进来；本靶的 ref/neutral
//     是板旁同深度的小四边形，rect 化后红度被周围像素稀释。
//   · 删掉互斥守卫 → 红块与 ref 条在屏幕上重叠时仍照常出读数，量到的 ref 是红块本身
//     （红度 ≈ 1.0）⟹ 主判据的比值被抬到 1 附近，而它红的是「量具框错地方」。
//   · 前置守卫把负对比夹成 0（而不是抛）→ 场景摆反时 J2 读 0 不红（阈值恰好是 ≥0.05，
//     会红；但「负」被夹成「零」的形态会让归因指向错误方向）。
#include "transparent_gi.h"

#include "shadow_cutout_metric.h"  // cutoutPolygonBounds / cutoutRasterizePolygon（同一份多边形算子）
#include "shadow_kernel_metric.h"  // Projector / projectPoint3（投影口径唯一出处）

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace RGL::imgqa {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr const char* kRegionRoles[] = {
    "pane_blend", "pane_opaque", "ref_blend", "ref_opaque", "neutral"};

std::string readFileText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到文件: " + p.string());
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

std::array<double, 3> asVec3(const json& v, const std::string& what)
{
    if (!v.is_array() || v.size() != 3)
        throw std::runtime_error("manifest 的 " + what + " 不是 3 元数值数组——测量接口"
              "形状变了，本命令拒绝猜");
    return {v[0].get<double>(), v[1].get<double>(), v[2].get<double>()};
}

std::array<std::array<double, 3>, 4> asCorners(const json& v, const std::string& what)
{
    if (!v.is_array() || v.size() != 4)
        throw std::runtime_error("manifest 的 " + what + " 不是 4 角点——区域是四边形，"
              "形状不对拒绝求值");
    std::array<std::array<double, 3>, 4> out{};
    for (size_t i = 0; i < 4; ++i)
        out[i] = asVec3(v[i], what + "[]");
    return out;
}

void requireCapturePinned(int w, int h)
{
    if (w != kTransparentGiWidth || h != kTransparentGiHeight)
        throw std::runtime_error("manifest 的 measure.captureSize = " + std::to_string(w) + "x"
            + std::to_string(h) + " 与采集尺寸 " + std::to_string(kTransparentGiWidth) + "x"
            + std::to_string(kTransparentGiHeight)
            + " 不符——区域坐标是按画幅解析算的，换尺寸 = 换靶；要同时改 runtime.lua 的 "
              "headless_size / llm_shot.size、qa_scenes.py 的 TG_CAPTURE 与本常量");
}

}  // namespace

void requireTransparentGiTargetFiles(const fs::path& dir, const std::string& stem)
{
    const fs::path glb = dir / (stem + ".glb");
    const fs::path manifestPath = dir / (stem + ".manifest.json");
    const std::string gen = "python3 tools/qa_scenes.py --out build/rgl/models --only " + stem;
    if (!fs::exists(glb))
        throw std::runtime_error("靶不存在: " + glb.string() + "\n  生成：" + gen
            + "（缺靶必须 FAIL，不许 SKIP）");
    if (!fs::exists(manifestPath))
        throw std::runtime_error("靶的 manifest 不存在: " + manifestPath.string()
            + "\n  只有 .glb 没有 manifest ⟹ 测量接口（measure 块）没有来源，拒绝猜几何\n"
              "  生成：" + gen);
}

TransparentGiTarget loadTransparentGiTarget()
{
    const fs::path dir = fs::path(projectRoot()) / "build/rgl/models";
    const std::string stem = kTransparentGiGlbStem;
    requireTransparentGiTargetFiles(dir, stem);
    const fs::path manifestPath = dir / (stem + ".manifest.json");
    const json m = json::parse(readFileText(manifestPath));
    if (!m.contains("measure") || !m.at("measure").is_object())
        throw std::runtime_error("manifest 里没有 measure 块——它是场景生成器留给本命令的"
              "测量接口；没有它就得在 C++ 里重抄几何常量（第二真相），拒绝");
    const json& ms = m.at("measure");
    TransparentGiTarget t;
    const auto cs = ms.at("captureSize");
    if (!cs.is_array() || cs.size() != 2)
        throw std::runtime_error("manifest 的 measure.captureSize 不是 2 元数组");
    t.captureWidth = cs[0].get<int>();
    t.captureHeight = cs[1].get<int>();
    requireCapturePinned(t.captureWidth, t.captureHeight);
    t.alpha = ms.at("alpha").get<double>();
    if (!(t.alpha > 0.0 && t.alpha < 1.0))
        throw std::runtime_error("manifest 的 measure.alpha 不在 (0,1)——BLEND 板的 alpha 是"
              "闭式 1−alpha 的唯一来源，形状不对拒绝求值");
    const json& red = ms.at("redBlock");
    t.redCenter = asVec3(red.at("center"), "measure.redBlock.center");
    t.redCorners = asCorners(red.at("corners"), "measure.redBlock.corners");
    for (const char* role : kRegionRoles) {
        TransparentGiRegion r;
        r.role = role;
        r.corners = asCorners(ms.at(role), std::string("measure.") + role);
        t.regions.push_back(std::move(r));
    }
    const json& cam = m.at("cameras").at("transparent_gi");
    t.camera.position = asVec3(cam.at("position"), "cameras.transparent_gi.position");
    t.camera.target = asVec3(cam.at("target"), "cameras.transparent_gi.target");
    t.camera.fovDegrees = cam.value("fovDegrees", 45.0);
    return t;
}

void projectTransparentGiTarget(TransparentGiTarget& t, const Projector& proj)
{
    const auto projectQuad = [&](const std::array<std::array<double, 3>, 4>& corners,
                                 std::vector<cv::Point2d>& screen, const std::string& what) {
        screen.clear();
        for (size_t i = 0; i < 4; ++i) {
            double px = 0.0, py = 0.0;
            if (!projectPoint3(proj, corners[i], px, py))
                throw std::runtime_error(what + " 的角点 " + std::to_string(i)
                    + " 投到相机背后/屏外——机位或靶漂了，区域来自几何的前提已破，拒绝求值");
            screen.emplace_back(px, py);
        }
    };
    for (auto& r : t.regions) {
        projectQuad(r.corners, r.screen, "区域 " + r.role);
        r.bounds = cutoutPolygonBounds(r.screen, proj.cols, proj.rows);
    }
    std::vector<cv::Point2d> redScreen;
    int redOk = 0;
    for (size_t i = 0; i < 4; ++i) {
        double px = 0.0, py = 0.0;
        if (projectPoint3(proj, t.redCorners[i], px, py)) {
            ++redOk;
            redScreen.emplace_back(px, py);
        }
    }
    // 红块的两种合法形态：① 四个角全在画内 → 用完整 silhouette 做互斥守卫；② 四个角全
    // 投不出（相机背后/画外）→ 它没有屏幕 footprint，结构上不可能与测量区重叠，记为
    // redInFrame=false。**部分在画内 = 抛**：「部分 silhouette」无法与区域做可靠互斥，
    // 那正是「红块挡了一半 ref 带、而守卫看不见」的假绿形态。
    if (redOk == 0) {
        t.redInFrame = false;
        t.redScreen.clear();
        t.redBounds = {};
    } else if (redOk == 4) {
        t.redInFrame = true;
        t.redScreen = std::move(redScreen);
        t.redBounds = cutoutPolygonBounds(t.redScreen, proj.cols, proj.rows);
    } else {
        throw std::runtime_error("红块有 " + std::to_string(redOk) + "/4 个角点在画内——"
              "部分 silhouette 无法与测量区做可靠互斥守卫（会漏掉它遮住的那半边）。"
              "把红块完整移进画内，或完整移出画外/相机背后；本命令拒绝在「半可见」的"
              "几何上出读数");
    }
}

void requireTransparentGiScreenDisjoint(const TransparentGiTarget& t)
{
    std::vector<cv::Mat> masks;
    std::vector<std::string> names;
    for (const auto& r : t.regions) {
        masks.push_back(cutoutRasterizePolygon(r.screen, kTransparentGiWidth, kTransparentGiHeight));
        names.push_back(r.role);
    }
    if (t.redInFrame) {
        masks.push_back(cutoutRasterizePolygon(t.redScreen, kTransparentGiWidth,
            kTransparentGiHeight));
        names.push_back("red_block");
    }
    for (size_t i = 0; i < masks.size(); ++i) {
        const int n = cv::countNonZero(masks[i]);
        if (n < 100)
            throw std::runtime_error("区域 " + names[i] + " 的屏幕多边形内只有 "
                + std::to_string(n) + " 像素——区域/投影漂了，比值无解释，拒跑");
        for (size_t j = i + 1; j < masks.size(); ++j) {
            cv::Mat both;
            cv::bitwise_and(masks[i], masks[j], both);
            if (const int overlap = cv::countNonZero(both); overlap != 0)
                throw std::runtime_error("区域 " + names[i] + " 与 " + names[j]
                    + " 的屏幕四边形相交（重叠 " + std::to_string(overlap)
                    + " 像素）——两个区域的读数互相污染/被红块遮挡，比值无解释，拒跑");
        }
    }
}

const TransparentGiRegion& transparentGiRegion(const TransparentGiTarget& t,
    const std::string& role)
{
    for (const auto& r : t.regions)
        if (r.role == role)
            return r;
    throw std::runtime_error("manifest 的 measure 里没有区域 " + role);
}

void requireTransparentGiCaptureSize(int cols, int rows, int manifestWidth,
    int manifestHeight)
{
    if (cols != manifestWidth || rows != manifestHeight)
        throw std::runtime_error("截图 " + std::to_string(cols) + "x" + std::to_string(rows)
            + " != manifest captureSize " + std::to_string(manifestWidth) + "x"
            + std::to_string(manifestHeight)
            + "——区域坐标是按 manifest 尺寸解析算的，换画幅要同时改 runtime.lua 的 "
              "headless_size / llm_shot.size 与 qa_scenes.py 的 TG_CAPTURE");
    requireCapturePinned(cols, rows);
}

void requireTransparentGiContrastPositive(double refBlend, double refOpaque, double neutral)
{
    if (refBlend - neutral < 0.0 || refOpaque - neutral < 0.0)
        throw std::runtime_error("redness(ref) − redness(neutral) 为负（ref_blend = "
            + transparentGiFixed4(refBlend) + "，ref_opaque = " + transparentGiFixed4(refOpaque)
            + "，neutral = " + transparentGiFixed4(neutral)
            + "）——场景摆反了（红块不在 ref 附近 / neutral 比 ref 更红），这次测量没有意义，"
              "拒绝出 PASS/FAIL。先查 manifest 的 ref/neutral 区域与红块落位是否同源");
}

void requireTransparentGiCameraAgreement(const Engine::Camera& manifest,
    const Engine::Camera& actual)
{
    const auto same = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
    };
    if (!same(manifest.position, actual.position) || !same(manifest.target, actual.target)
        || manifest.fovDegrees != actual.fovDegrees)
        throw std::runtime_error(
            "camera.lua 与 manifest 的 cameras.transparent_gi 不一致 ⟹ 区域会框到别的几何上，"
            "而比值照旧可能成立 = 假绿。拒跑。\n  两处必须一起改：qa/configs/transparent_gi/"
            "camera.lua 与 tools/qa_scenes.py 的 TG_CAM");
}

}  // namespace RGL::imgqa
