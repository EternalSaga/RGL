// shadow_cutout_target.cpp —— `shadow-cutout` 的**靶侧**：manifest `measure` 块的读取 +
// 「世界角点 → 屏幕四边形」的投影 + 四边形互斥守卫。缝 = 靶（改测量接口形状动本文件，
// 改判决线动 shadow_cutout_judge.cpp，改臂/采集动 shadow_cutout.cpp）。
//
// 「区域来自几何」是 imgqa 的硬纪律：落区与卡片的屏幕多边形全部由 manifest 的世界坐标
// 角点经针孔投影得出，C++ 不重抄任何几何常量（重抄 = 第二真相，改靶必漂）。
//
// ## 变异红线（哪个变异让我红）
//   · 把落区角点换成外接矩形（不投影、直接用屏幕矩形）→ 四边形互斥守卫与区域均值都会
//     偏离；本靶是俯视 + 光向偏移，落区在屏幕上是斜四边形，矩形会把区域外算进来。
//   · 删掉 `requireCutoutScreenDisjoint` → 把机位挪到落区与卡片重叠的位置仍照常出读数，
//     而 covMask/covOpaque 量到的是「被卡片挡住的地面」——比值失去解释。
//   · `projectPoint3` 失败时夹到图像边缘（而不是抛）→ 角点出画仍能算均值（区域来自几何
//     的前提已破），这正是别的仪器踩过的假绿形态。
#include "shadow_cutout.h"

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

std::vector<CutoutQuad> parseQuads(const json& measure, const char* key, bool isRegion)
{
    const auto it = measure.find(key);
    if (it == measure.end() || !it->is_array() || it->size() != 2)
        throw std::runtime_error(std::string("manifest 的 measure.") + key
            + " 不是 2 元数组——本靶是「一张 MASK 卡片 + 一张 OPAQUE 卡片」的单变量对照，"
              "形状变了拒绝求值");
    std::vector<CutoutQuad> out;
    for (size_t i = 0; i < it->size(); ++i) {
        const json& q = (*it)[i];
        CutoutQuad outQuad;
        outQuad.role = q.at("role").get<std::string>();
        if (isRegion)
            outQuad.alphaMode = q.at("alphaMode").get<std::string>();
        outQuad.corners = asCorners(q.at("corners"),
            std::string("measure.") + key + "[" + std::to_string(i) + "].corners");
        if (isRegion) {
            outQuad.cardCenter = asVec3(q.at("cardCenter"),
                std::string("measure.") + key + "[" + std::to_string(i) + "].cardCenter");
        } else {
            outQuad.cardCenter = asVec3(q.at("center"),
                std::string("measure.") + key + "[" + std::to_string(i) + "].center");
        }
        out.push_back(std::move(outQuad));
    }
    return out;
}

const CutoutQuad* findByRole(const std::vector<CutoutQuad>& v, const std::string& role)
{
    for (const auto& q : v)
        if (q.role == role)
            return &q;
    return nullptr;
}

}  // namespace

CutoutTarget loadCutoutTarget()
{
    const fs::path dir = fs::path(projectRoot()) / "build/rgl/models";
    const fs::path glb = dir / (std::string(kCutoutGlbStem) + ".glb");
    const fs::path manifestPath = dir / (std::string(kCutoutGlbStem) + ".manifest.json");
    if (!fs::exists(glb))
        throw std::runtime_error("靶不存在: " + glb.string()
            + "\n  生成：python3 tools/qa_scenes.py --out build/rgl/models --only shadow_cutout"
              "（缺靶必须 FAIL，不许 SKIP）");
    if (!fs::exists(manifestPath))
        throw std::runtime_error("靶的 manifest 不存在: " + manifestPath.string()
            + "\n  只有 .glb 没有 manifest ⟹ 测量接口（measure 块）没有来源，拒绝猜几何\n"
              "  生成：python3 tools/qa_scenes.py --out build/rgl/models --only shadow_cutout");
    const json m = json::parse(readFileText(manifestPath));
    if (!m.contains("measure") || !m.at("measure").is_object())
        throw std::runtime_error("manifest 里没有 measure 块——它是场景生成器留给本命令的"
              "测量接口；没有它就得在 C++ 里重抄几何常量（第二真相），拒绝");
    const json& ms = m.at("measure");
    CutoutTarget t;
    t.regions = parseQuads(ms, "shadowRegions", true);
    t.cards = parseQuads(ms, "cards", false);
    t.lightDir = asVec3(ms.at("lightDir"), "measure.lightDir");
    t.alphaCoverage = ms.at("alphaCoverage").get<double>();
    t.cardHalfSize = ms.at("cardHalfSize").get<double>();
    t.height = ms.at("height").get<double>();
    const json& tex = ms.at("texture");
    if (!tex.at("size").is_array() || tex.at("size").size() != 2)
        throw std::runtime_error("manifest 的 measure.texture.size 不是 2 元数组");
    t.textureWidth = tex.at("size")[0].get<int>();
    t.textureHeight = tex.at("size")[1].get<int>();
    const auto cs = ms.at("captureSize");
    if (!cs.is_array() || cs.size() != 2)
        throw std::runtime_error("manifest 的 measure.captureSize 不是 2 元数组");
    t.captureWidth = cs[0].get<int>();
    t.captureHeight = cs[1].get<int>();
    if (t.captureWidth != kCutoutWidth || t.captureHeight != kCutoutHeight)
        throw std::runtime_error("manifest 的 measure.captureSize 与采集尺寸 "
            + std::to_string(kCutoutWidth) + "x" + std::to_string(kCutoutHeight)
            + " 不符——生成器的取景断言是按它算的，换尺寸 = 换靶，重推取景");
    const json& cam = m.at("cameras").at("cutout");
    t.camera.position = asVec3(cam.at("position"), "cameras.cutout.position");
    t.camera.target = asVec3(cam.at("target"), "cameras.cutout.target");
    t.camera.fovDegrees = cam.value("fovDegrees", 45.0);
    // 单变量对照的前提：一张 MASK、一张 OPAQUE，角色必须齐（缺一个 = 比值无意义）。
    const CutoutQuad* mask = findByRole(t.regions, "mask");
    const CutoutQuad* opaque = findByRole(t.regions, "opaque");
    if (mask == nullptr || opaque == nullptr)
        throw std::runtime_error("manifest 的 shadowRegions 缺 mask/opaque 角色——"
              "单变量对照不成立，拒跑");
    if (mask->alphaMode != "MASK" || opaque->alphaMode != "OPAQUE")
        throw std::runtime_error("manifest 的落区 alphaMode 不是 mask=MASK / opaque=OPAQUE"
              "——判据的语义（MASK 要镂空、OPAQUE 是实心对照）不成立，拒跑");
    return t;
}

void projectCutoutTarget(CutoutTarget& t, const Projector& proj)
{
    const auto projectQuad = [&](CutoutQuad& q, const std::string& what) {
        q.screen.clear();
        for (size_t i = 0; i < 4; ++i) {
            double px = 0.0, py = 0.0;
            if (!projectPoint3(proj, q.corners[i], px, py))
                throw std::runtime_error(what + " 的角点 " + std::to_string(i)
                    + " 投到相机背后/屏外——机位或靶漂了，区域来自几何的前提已破，拒绝求值");
            q.screen.emplace_back(px, py);
        }
        q.bounds = cutoutPolygonBounds(q.screen, proj.cols, proj.rows);
    };
    for (auto& r : t.regions)
        projectQuad(r, "落区 " + r.role);
    for (auto& c : t.cards)
        projectQuad(c, "卡片 " + c.role);
}

void requireCutoutScreenDisjoint(const CutoutTarget& t)
{
    std::vector<cv::Mat> regionMasks;
    for (const auto& r : t.regions)
        regionMasks.push_back(cutoutRasterizePolygon(r.screen, kCutoutWidth, kCutoutHeight));
    const auto overlap = [](const cv::Mat& a, const cv::Mat& b) {
        cv::Mat both;
        cv::bitwise_and(a, b, both);
        return cv::countNonZero(both);
    };
    for (size_t i = 0; i < regionMasks.size(); ++i) {
        if (cv::countNonZero(regionMasks[i]) == 0)
            throw std::runtime_error("落区 " + t.regions[i].role
                + " 的屏幕多边形内 0 像素——区域/投影漂了，比值的分母是空的");
        for (size_t j = i + 1; j < regionMasks.size(); ++j)
            if (const int n = overlap(regionMasks[i], regionMasks[j]); n != 0)
                throw std::runtime_error("两个落区的屏幕四边形相交（重叠 " + std::to_string(n)
                    + " 像素）——covMask 与 covOpaque 互相污染，比值无解释，拒跑");
    }
    for (const auto& c : t.cards) {
        const cv::Mat cardMask = cutoutRasterizePolygon(c.screen, kCutoutWidth, kCutoutHeight);
        for (size_t i = 0; i < regionMasks.size(); ++i)
            if (const int n = overlap(regionMasks[i], cardMask); n != 0)
                throw std::runtime_error("落区 " + t.regions[i].role + " 与卡片 " + c.role
                    + " 的屏幕四边形相交（重叠 " + std::to_string(n)
                    + " 像素）——落区被卡片本身遮挡，量到的不是地面，拒跑");
    }
}

const CutoutQuad& cutoutRegion(const CutoutTarget& t, const std::string& role)
{
    for (const auto& r : t.regions)
        if (r.role == role)
            return r;
    throw std::runtime_error("manifest 的 shadowRegions 里没有角色 " + role);
}

const CutoutQuad& cutoutCard(const CutoutTarget& t, const std::string& role)
{
    for (const auto& c : t.cards)
        if (c.role == role)
            return c;
    throw std::runtime_error("manifest 的 cards 里没有角色 " + role);
}

}  // namespace RGL::imgqa
