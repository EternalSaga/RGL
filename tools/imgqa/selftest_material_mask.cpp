// selftest_material_mask.cpp —— `material-check` 纯度量层（material_mask.*）的自检段。
// 全部合成 cv::Mat，不读盘、不启引擎。变异红线声明在 material_mask.h 头注；
// 本文件逐条钉住：selectorMask 的 objectID−1 / 材质与 hide_group 过滤 / 越界排除，summarizeMask
// 的 G-buffer 存在判据 / sRGB 线性均值 / metalrough 统计 / 空掩膜 NaN，pairedLumaDiff 的掩膜
// 分区与非有限剔除，unionMask 的并集，以及坏尺寸/空选择器守卫。
#include "selftest.h"
#include "imgqa.h"
#include "material_mask.h"
#include "material_scene.h"

#include <opencv2/core.hpp>

#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

namespace Knodax::imgqa {
namespace {

std::vector<GlbPrim> samplePrims()
{
    return {
        GlbPrim{.index = 0, .mesh = "m0", .material = "A", .materialIndex = 0,
            .hideGroup = "ceiling", .hideKind = "ceiling"},
        GlbPrim{.index = 1, .mesh = "m1", .material = "B", .materialIndex = 1,
            .hideGroup = "wall", .hideKind = "wall"},
        GlbPrim{.index = 2, .mesh = "m2", .material = "A", .materialIndex = 0,
            .hideGroup = "wall", .hideKind = "wall"},
    };
}

cv::Mat sampleIds()
{
    cv::Mat ids(2, 3, CV_32SC1);
    const int32_t rows[2][3] = { { 1, 2, 3 }, { 0, 4, 2 } };
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 3; ++x)
            ids.at<int32_t>(y, x) = rows[y][x];
    return ids;
}

void selectorChecks(Checker& c)
{
    const auto prims = samplePrims();
    const cv::Mat ids = sampleIds();
    const cv::Mat mA = selectorMask(ids, prims, MaterialSelector{.material = "A", .hideGroup = {}});
    const cv::Mat mWall = selectorMask(ids, prims, MaterialSelector{.material = {}, .hideGroup = "wall"});
    const cv::Mat mAW = selectorMask(ids, prims, MaterialSelector{.material = "A", .hideGroup = "wall"});
    c.chk("material_mask: objectID 1/3→A 掩膜 2 像素（(0,0) 与 (0,2)）",
        cv::countNonZero(mA) == 2 && mA.at<uint8_t>(0, 0) == 255u
            && mA.at<uint8_t>(0, 2) == 255u,
        std::to_string(cv::countNonZero(mA)));
    c.chk("material_mask: hide_group=wall 掩膜 3 像素（(0,1)/(0,2)/(1,2)）",
        cv::countNonZero(mWall) == 3 && mWall.at<uint8_t>(0, 1) == 255u
            && mWall.at<uint8_t>(0, 2) == 255u && mWall.at<uint8_t>(1, 2) == 255u,
        std::to_string(cv::countNonZero(mWall)));
    c.chk("material_mask: material+hide_group 交集恰 1 像素（(0,2)）",
        cv::countNonZero(mAW) == 1 && mAW.at<uint8_t>(0, 2) == 255u,
        std::to_string(cv::countNonZero(mAW)));
    c.chk("material_mask: objectID 0 与越界 4 都不进任何掩膜",
        mA.at<uint8_t>(1, 0) == 0u && mA.at<uint8_t>(1, 1) == 0u
            && mWall.at<uint8_t>(1, 1) == 0u);
    bool threw = false;
    try {
        (void)selectorMask(ids, prims, MaterialSelector{});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    c.chk("material_mask: 空选择器抛", threw);
}

MaterialLayerViews sampleLayers()
{
    cv::Mat albedo(2, 2, CV_8UC4);
    const uint8_t raw[4][4] = { { 128, 0, 255, 255 }, { 0, 0, 0, 255 },
        { 255, 255, 255, 0 }, { 255, 255, 255, 255 } };
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k)
            albedo.at<cv::Vec4b>(i / 2, i % 2)[k] = static_cast<uint8_t>(raw[i][k]);
    cv::Mat mr(2, 2, CV_8UC4, cv::Scalar(0, 0, 0, 0));
    mr.at<cv::Vec4b>(0, 0) = cv::Vec4b(102, 204, 0, 1);
    mr.at<cv::Vec4b>(0, 1) = cv::Vec4b(204, 102, 0, 1);
    mr.at<cv::Vec4b>(1, 0) = cv::Vec4b(255, 255, 0, 1);
    mr.at<cv::Vec4b>(1, 1) = cv::Vec4b(255, 0, 0, 1);
    cv::Mat em(2, 2, CV_32FC1);
    em.at<float>(0, 0) = 1.0f;
    em.at<float>(0, 1) = 2.0f;
    em.at<float>(1, 0) = 99.0f;
    em.at<float>(1, 1) = 4.0f;
    cv::Mat scene(2, 2, CV_32FC1);
    scene.at<float>(0, 0) = 1.0f;
    scene.at<float>(0, 1) = 2.0f;
    scene.at<float>(1, 0) = 3.0f;
    scene.at<float>(1, 1) = std::numeric_limits<float>::quiet_NaN();
    return MaterialLayerViews{albedo, mr, em, scene};
}

void statsChecks(Checker& c)
{
    const cv::Mat mask(2, 2, CV_8UC1, cv::Scalar(255));
    const MaterialLayerViews layers = sampleLayers();
    const MaterialMaskStats st = summarizeMask(mask, layers);
    const double srgb128 = srgbDecode(128.0 / 255.0);
    c.chk("material_mask: pixels=4 gbufPixels=3（albedo.a=0 的 pixel2 不算）",
        st.pixels == 4 && st.gbufPixels == 3,
        std::to_string(st.pixels) + "/" + std::to_string(st.gbufPixels));
    c.chk("material_mask: gbufFraction=3/4", std::fabs(st.gbufFraction - 0.75) < 1e-12,
        std::to_string(st.gbufFraction));
    c.chk("material_mask: albedo R = (srgb(128)+0+1)/3（sRGB 解码后平均）",
        std::fabs(st.albedoR - (srgb128 + 0.0 + 1.0) / 3.0) < 1e-6,
        std::to_string(st.albedoR));
    c.chk("material_mask: albedo G = (0+0+1)/3",
        std::fabs(st.albedoG - 1.0 / 3.0) < 1e-6, std::to_string(st.albedoG));
    c.chk("material_mask: albedo B = (1+0+1)/3",
        std::fabs(st.albedoB - 2.0 / 3.0) < 1e-6, std::to_string(st.albedoB));
    c.chk("material_mask: metal 均值 (.4+.8+1)/3 且 rough 均值 (.8+.4+0)/3",
        std::fabs(st.metallicMean - (0.4 + 0.8 + 1.0) / 3.0) < 1e-6
            && std::fabs(st.roughnessMean - (0.8 + 0.4 + 0.0) / 3.0) < 1e-6,
        std::to_string(st.metallicMean) + "/" + std::to_string(st.roughnessMean));
    c.chk("material_mask: rough min=0 max=.8",
        std::fabs(st.roughnessMin - 0.0) < 1e-6 && std::fabs(st.roughnessMax - 0.8) < 1e-6);
    c.chk("material_mask: emissive 只算 G-buffer 像素 (1+2+4)/3、p95=2",
        std::fabs(st.emissiveMean - 7.0 / 3.0) < 1e-6 && std::fabs(st.emissiveP95 - 2.0) < 1e-6,
        std::to_string(st.emissiveMean) + "/" + std::to_string(st.emissiveP95));
    c.chk("material_mask: scene luma 跳过 NaN 后均值=2、p95=2（下标 floor(0.95*2)=1）",
        std::fabs(st.sceneMean - 2.0) < 1e-6 && std::fabs(st.sceneP95 - 2.0) < 1e-6,
        std::to_string(st.sceneMean) + "/" + std::to_string(st.sceneP95));
    const cv::Mat emptyMask = cv::Mat::zeros(2, 2, CV_8UC1);
    const MaterialMaskStats e = summarizeMask(emptyMask, layers);
    c.chk("material_mask: 空掩膜 pixels=0 且均值 NaN（不是 0）",
        e.pixels == 0 && e.gbufPixels == 0 && std::isnan(e.albedoR)
            && std::isnan(e.metallicMean) && std::isnan(e.sceneMean));
    bool threw = false;
    try {
        MaterialLayerViews bad = layers;
        bad.albedoRgba8 = cv::Mat(1, 2, CV_8UC4);
        (void)summarizeMask(mask, bad);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    c.chk("material_mask: 层尺寸与掩膜不符抛", threw);
}

void diffChecks(Checker& c)
{
    cv::Mat a(2, 2, CV_32FC1), b(2, 2, CV_32FC1);
    a.at<float>(0, 0) = 0.0f;  b.at<float>(0, 0) = 0.5f;
    a.at<float>(0, 1) = 1.0f;  b.at<float>(0, 1) = 9.0f;
    a.at<float>(1, 0) = 2.0f;  b.at<float>(1, 0) = 2.0f;
    a.at<float>(1, 1) = 3.0f;  b.at<float>(1, 1) = 4.0f;
    cv::Mat left = cv::Mat::zeros(2, 2, CV_8UC1);
    left.at<uint8_t>(0, 0) = 255u;
    left.at<uint8_t>(1, 0) = 255u;
    const PairedDiff d = pairedLumaDiff(a, b, left);
    c.chk("material_mask: paired 只算掩膜内 2 像素（掩膜外 8.0 差不算）",
        d.pixels == 2 && d.changed == 1 && std::fabs(d.changedFraction - 0.5) < 1e-12,
        std::to_string(d.pixels) + "/" + std::to_string(d.changed));
    c.chk("material_mask: paired meanAbsDiff = (0.5+0)/2 = 0.25",
        std::fabs(d.meanAbsDiff - 0.25) < 1e-9, std::to_string(d.meanAbsDiff));
    a.at<float>(1, 0) = std::numeric_limits<float>::quiet_NaN();
    const PairedDiff dn = pairedLumaDiff(a, b, left);
    c.chk("material_mask: paired 非有限像素不进分母（只剩 (0,0) 差 0.5 → 均值 0.5）",
        dn.pixels == 1 && std::fabs(dn.meanAbsDiff - 0.5) < 1e-9);
    cv::Mat m1 = cv::Mat::zeros(2, 2, CV_8UC1), m2 = m1.clone();
    m1.at<uint8_t>(0, 0) = 255u;
    m2.at<uint8_t>(1, 1) = 255u;
    const cv::Mat u = unionMask({ m1, m2 });
    c.chk("material_mask: unionMask 并集 2 像素",
        cv::countNonZero(u) == 2 && u.at<uint8_t>(0, 0) == 255u && u.at<uint8_t>(1, 1) == 255u);
    c.chk("material_mask: unionMask 空列表 = 空 Mat", unionMask({}).empty());
}

LuaValue tableValue()
{
    LuaValue t;
    t.kind = LuaValue::Kind::Table;
    return t;
}

LuaValue stringValue(std::string s)
{
    LuaValue v;
    v.kind = LuaValue::Kind::String;
    v.str = std::move(s);
    return v;
}

LuaValue entityWithFile(std::string file)
{
    LuaValue e = tableValue();
    e.names.push_back("type");
    e.vals.push_back(stringValue("model"));
    e.names.push_back("file");
    e.vals.push_back(stringValue(std::move(file)));
    return e;
}

LuaValue entityWithoutFile()
{
    LuaValue e = tableValue();
    e.names.push_back("type");
    e.vals.push_back(stringValue("light"));
    return e;
}

void sceneChecks(Checker& c)
{
    LuaValue root = tableValue();
    LuaValue entities = tableValue();
    entities.items.push_back(entityWithFile("models/a.glb"));
    entities.items.push_back(entityWithoutFile());
    entities.items.push_back(entityWithFile("models/b.glb"));
    root.names.push_back("entities");
    root.vals.push_back(entities);
    const auto files = sceneModelFiles(root);
    c.chk("material_scene: 声明序保序且无 file 实体不占模型槽",
        files.size() == 2 && files.at(0) == "models/a.glb" && files.at(1) == "models/b.glb",
        std::to_string(files.size()));
    bool threw = false;
    try {
        (void)sceneModelFiles(tableValue());
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    c.chk("material_scene: 缺 entities 表抛（不静默空表）", threw);
    LuaValue bad = tableValue();
    LuaValue badEntities = tableValue();
    badEntities.items.push_back(entityWithFile(""));
    bad.names.push_back("entities");
    bad.vals.push_back(badEntities);
    threw = false;
    try {
        (void)sceneModelFiles(bad);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    c.chk("material_scene: 空 file 字符串抛", threw);
}

}  // namespace

void testMaterialMask(Checker& c)
{
    selectorChecks(c);
    statsChecks(c);
    diffChecks(c);
    sceneChecks(c);
}

}  // namespace Knodax::imgqa
