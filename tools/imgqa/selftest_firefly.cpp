// selftest_firefly.cpp —— `firefly_metric` 口径层自检（纯函数、合成 cv::Mat、不读盘不启引擎）。
//
// 变异红线（改哪个 → 哪条红）：
//   M1 同表面判式去掉 n·n_c → 剪影/跨面用例红；
//   M2 背景中位改成均值 → 亮簇用例红（均值被簇拉高，同一颗火点读成不越界）；
//   M3 `L > ratio*bg` 的 > 改 >= → 边界锚点红；
//   M4 自发光 / 非 PBR / matte 排除删掉 → 灯芯/植被/matte 用例红；
//   M5 细长条簇过滤删掉 → 1px 线 / 长宽比 >4 用例红；
//   M6 金属档/粗糙度/朝向分格写错 → 分格用例红。
#include "firefly_metric.h"
#include "selftest.h"

#include <cmath>
#include <stdexcept>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

/// 合成一帧：默认 15×15 暗面（luma=0.001、metal=1、rough=0.25、法线朝相机、PBR、有效）。
FireflyViews makeViews()
{
    FireflyViews v;
    v.luma = cv::Mat(15, 15, CV_32FC1, cv::Scalar(0.001f));
    v.albedoRgb = cv::Mat(15, 15, CV_32FC3, cv::Scalar(0.5f, 0.5f, 0.5f));
    v.metal = cv::Mat(15, 15, CV_32FC1, cv::Scalar(1.0f));
    v.rough = cv::Mat(15, 15, CV_32FC1, cv::Scalar(0.25f));
    v.normal = cv::Mat(15, 15, CV_32FC3, cv::Scalar(0.0f, 0.0f, 1.0f));
    v.worldPos = cv::Mat(15, 15, CV_32FC3, cv::Scalar(0.0f, 0.0f, -1.0f));
    v.emissiveLuma = cv::Mat(15, 15, CV_32FC1, cv::Scalar(0.0f));
    v.valid = cv::Mat(15, 15, CV_8UC1, cv::Scalar(255));
    v.materialClass = cv::Mat(15, 15, CV_8UC1, cv::Scalar(0));
    v.camPos[0] = 0.0;
    v.camPos[1] = 0.0;
    v.camPos[2] = 0.0;
    return v;
}

/// 合成尺度参数：5×5 窗、支持 ≥ 8（15×15 内暗背景够多）。
FireflyParams smallParams()
{
    FireflyParams p;
    p.windowRadius = 2;
    p.minSupport = 8;
    return p;
}

void setLuma(FireflyViews& v, int x, int y, float l)
{
    v.luma.ptr<float>(y)[x] = l;
}

void setNormal(FireflyViews& v, int x, int y, float nx, float ny, float nz)
{
    v.normal.ptr<cv::Vec3f>(y)[x] = cv::Vec3f(nx, ny, nz);
}

/// 每组测试一个 helper（控制单函数代码行 < 120 / 认知复杂度 < 30；被测层仍是纯函数）。
/// 阳性锚点 + 边界 + 中位 vs 均值。
void checkFireflyBasics(Checker& c, const FireflyParams& p)
{
    {
        FireflyViews v = makeViews();
        setLuma(v, 7, 7, 1.0f);
        const FireflyReport r = computeFirefly(v, p);
        const FireflyBin& f = r.bins[0];
        c.chk("firefly.anchor.count", r.fireflyPixels == 1,
            std::to_string(r.fireflyPixels));
        c.chk("firefly.anchor.clusters", r.clusters.size() == 1);
        c.chk("firefly.anchor.bin", f.fireflyPixels == 1 && f.pixels == 225
                && f.peakLuma == 1.0);
        c.chk("firefly.anchor.contrast", std::nearbyint(r.peakContrast) >= 999.0
                && std::nearbyint(f.peakContrast) >= 999.0, std::to_string(r.peakContrast));
        c.chk("firefly.anchor.f0", r.clusters.size() == 1
                && std::fabs(r.clusters[0].meanF0 - 0.5) < 1e-6);
    }
    {
        FireflyViews v = makeViews();
        for (int y = 0; y < 15; ++y)
            for (int x = 0; x < 15; ++x)
                if (x != 7 || y != 7)
                    setLuma(v, x, y, 0.01f);
        setLuma(v, 7, 7, 0.06f);
        const FireflyReport eq = computeFirefly(v, p);
        c.chk("firefly.boundary.eqNotFirefly", eq.fireflyPixels == 0,
            std::to_string(eq.fireflyPixels));
        setLuma(v, 7, 7, 0.0601f);
        const FireflyReport gt = computeFirefly(v, p);
        c.chk("firefly.boundary.gtFirefly", gt.fireflyPixels == 1);
    }
}

/// 掩膜排除：自发光 / 非 PBR / 跨面法线。
void checkFireflyExclusions(Checker& c, const FireflyParams& p)
{
    {
        FireflyViews v = makeViews();
        setLuma(v, 7, 7, 1.0f);
        v.emissiveLuma.ptr<float>(7)[7] = 2.0f;
        c.chk("firefly.emissive.excluded", computeFirefly(v, p).fireflyPixels == 0);
    }
    {
        FireflyViews v = makeViews();
        setLuma(v, 7, 7, 1.0f);
        v.materialClass.ptr<uint8_t>(7)[7] = 1u;
        const FireflyReport r = computeFirefly(v, p);
        c.chk("firefly.nonPbr.excluded", r.fireflyPixels == 0
                && r.bins[static_cast<size_t>(FireflyMaterialClass::Vegetation) * 2].pixels == 1);
    }
    {
        FireflyViews v = makeViews();
        setLuma(v, 7, 7, 1.0f);
        for (int y = 0; y < 15; ++y)
            for (int x = 0; x < 15; ++x)
                if (x != 7 || y != 7)
                    setNormal(v, x, y, 1.0f, 0.0f, 0.0f);
        c.chk("firefly.normalGuard.silhouette", computeFirefly(v, p).fireflyPixels == 0);
    }

}


/// 形状/背景过滤：细线簇、长宽比、均匀亮面、亮簇中位（不是均值）。
void checkFireflyShapeFilters(Checker& c, const FireflyParams& p)
{
    {
        FireflyViews v = makeViews();
        for (int y = 4; y <= 10; ++y)
            setLuma(v, 7, y, 1.0f);
        const FireflyReport r = computeFirefly(v, p);
        c.chk("firefly.thinEdge.filtered", r.fireflyPixels == 0 && r.clusters.empty(),
            std::to_string(r.fireflyPixels));
    }
    {
        FireflyViews v = makeViews();
        for (int y = 2; y <= 13; ++y)
            for (int x = 7; x <= 8; ++x)
                setLuma(v, x, y, 1.0f);
        const FireflyReport r = computeFirefly(v, p);
        c.chk("firefly.aspect.filtered", r.fireflyPixels == 0 && r.clusters.empty(),
            std::to_string(r.fireflyPixels));
    }
    {
        FireflyViews flat = makeViews();
        for (int y = 0; y < 15; ++y)
            for (int x = 0; x < 15; ++x)
                setLuma(flat, x, y, 1.0f);
        const FireflyReport rf = computeFirefly(flat, p);
        c.chk("firefly.flatBright.noFirefly", rf.fireflyPixels == 0,
            std::to_string(rf.fireflyPixels));
        FireflyViews cluster = makeViews();
        for (int y = 7; y <= 8; ++y)
            for (int x = 7; x <= 8; ++x)
                setLuma(cluster, x, y, 1.0f);
        const FireflyReport rc = computeFirefly(cluster, p);
        c.chk("firefly.cluster.medianNotMean", rc.fireflyPixels >= 1,
            std::to_string(rc.fireflyPixels));
    }
}

/// 材质/朝向分格 + 守卫。
void checkFireflyBinsAndGuards(Checker& c, const FireflyParams& p)
{
    {
        FireflyViews v = makeViews();
        for (int y = 0; y < 15; ++y)
            for (int x = 0; x < 15; ++x)
                setNormal(v, x, y, 1.0f, 0.0f, 0.0f);
        setLuma(v, 7, 7, 1.0f);
        const FireflyReport r = computeFirefly(v, p);
        c.chk("firefly.bin.grazing", r.fireflyPixels == 1
                && r.bins[0].fireflyPixels == 0 && r.bins[1].fireflyPixels == 1);
    }
    {
        FireflyViews v = makeViews();
        for (int y = 0; y < 15; ++y)
            for (int x = 0; x < 15; ++x) {
                v.metal.ptr<float>(y)[x] = 0.0f;
                v.rough.ptr<float>(y)[x] = 0.6f;
            }
        setLuma(v, 7, 7, 1.0f);
        const FireflyReport r = computeFirefly(v, p);
        const size_t bin = static_cast<size_t>(FireflyMaterialClass::MatteDielectric) * 2;
        c.chk("firefly.bin.matteDielectric", r.fireflyPixels == 0
                && r.bins[bin].pixels == 225 && r.bins[bin].fireflyPixels == 0);
    }
    {
        FireflyViews bad = makeViews();
        bad.metal = cv::Mat(3, 3, CV_32FC1, cv::Scalar(1.0f));
        c.chk("firefly.guard.sizeMismatchThrows",
            throwsStd([&] { (void)computeFirefly(bad, p); }));
        FireflyViews v = makeViews();
        FireflyParams badParams = p;
        badParams.windowRadius = 0;
        c.chk("firefly.guard.badParamsThrows",
            throwsStd([&] { (void)computeFirefly(v, badParams); }));
        FireflyViews nanCam = makeViews();
        nanCam.camPos[1] = std::nan("");
        c.chk("firefly.guard.nanCamThrows",
            throwsStd([&] { (void)computeFirefly(nanCam, p); }));
    }
}

}  // namespace

void testFireflyMetric(Checker& c)
{
    const FireflyParams p = smallParams();
    checkFireflyBasics(c, p);
    checkFireflyExclusions(c, p);
    checkFireflyShapeFilters(c, p);
    checkFireflyBinsAndGuards(c, p);
}

}  // namespace Knodax::imgqa
