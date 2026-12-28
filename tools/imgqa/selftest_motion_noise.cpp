// selftest_motion_noise.cpp —— `motion_noise_metric` 口径层自检（纯函数、合成 cv::Mat、不启引擎）。
//
// 变异红线：
//   M1 摆幅改成 mean|Δ| 或漏掉 max−min → swing 精确锚点红；
//   M2 材质分格/facing 阈值写错 → bin 计数红；
//   M3 focus box 坐标换算错 → focus 像素数/均值红；
//   M4 不跳过 NaN luma → 像素计数与 mean 红；
//   M5 校验删掉 → 四条 guard 抛红。
#include "motion_noise_metric.h"
#include "selftest.h"

#include <cmath>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

void makeViews(FireflyViews& v, int w, int h)
{
    v.albedoRgb = cv::Mat(h, w, CV_32FC3, cv::Scalar(0.5f, 0.5f, 0.5f));
    v.metal = cv::Mat(h, w, CV_32FC1, cv::Scalar(0.0f));
    v.rough = cv::Mat(h, w, CV_32FC1, cv::Scalar(0.8f));
    v.normal = cv::Mat(h, w, CV_32FC3, cv::Scalar(0.0f, 0.0f, 1.0f));
    v.worldPos = cv::Mat(h, w, CV_32FC3);
    v.emissiveLuma = cv::Mat(h, w, CV_32FC1, cv::Scalar(0.0f));
    v.valid = cv::Mat(h, w, CV_8UC1, cv::Scalar(255));
    v.materialClass = cv::Mat(h, w, CV_8UC1, cv::Scalar(0));
    v.camPos[0] = 0.0;
    v.camPos[1] = 0.0;
    v.camPos[2] = 1.0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            v.worldPos.ptr<cv::Vec3f>(y)[x] = cv::Vec3f(x * 0.1f, y * 0.1f, 0.0f);
}

std::vector<cv::Mat> makeLumas(int w, int h, float base)
{
    // 四帧同值：摆幅只由个别像素的显式改写产生（夹具别自带时间漂移）。
    std::vector<cv::Mat> out;
    for (int k = 0; k < 4; ++k)
        out.push_back(cv::Mat(h, w, CV_32FC1, cv::Scalar(base)));
    return out;
}

void checkAnchors(Checker& c)
{
    FireflyViews v;
    makeViews(v, 4, 4);
    MotionNoisePhase ph;
    ph.views = v;
    ph.lumas = makeLumas(4, 4, 0.1f);
    // 单像素四帧摆幅 0.1（中位 0.15），其余像素摆幅 0（中位 0.115）
    ph.lumas[0].ptr<float>(1)[1] = 0.1f;
    ph.lumas[1].ptr<float>(1)[1] = 0.2f;
    ph.lumas[2].ptr<float>(1)[1] = 0.1f;
    ph.lumas[3].ptr<float>(1)[1] = 0.2f;
    MotionNoiseFocusBox box;
    box.enabled = true;
    // 世界坐标点 (1,1) 是 float 0.1f（略大于 double 0.1）⟹ 盒给区间而不是单点，避免
    // float/double 边界把夹具自己排掉。
    box.mn = { 0.09, 0.09, -0.1 };
    box.mx = { 0.11, 0.11, 0.1 };
    const MotionNoiseReport r = computeMotionNoise({ ph }, box);
    const size_t matte = static_cast<size_t>(FireflyMaterialClass::MatteDielectric) * 2;
    c.chk("motion_noise.anchor.total_pixels", r.totalValidPixels == 16
            && r.total.pixels == 16, std::to_string(r.totalValidPixels));
    c.chk("motion_noise.anchor.bin", r.bins[matte].pixels == 16
            && r.bins[matte + 1].pixels == 0 && r.bins[0].pixels == 0);
    c.chk("motion_noise.anchor.swing_mean",
        std::fabs(r.total.swingMean - 0.1 / 16.0) < 1e-7,
        std::to_string(r.total.swingMean));
    // 16 像素里 15 个 0 + 1 个 0.1 ⟹ 线性插值分位 p99 = 0.99·15 处 = 0.085。
    c.chk("motion_noise.anchor.swing_p99",
        std::fabs(r.total.swingP99 - 0.085) < 1e-7,
        std::to_string(r.total.swingP99));
    c.chk("motion_noise.anchor.focus", r.focus.pixels == 1
            && std::fabs(r.focus.swingMean - 0.1) < 1e-7
            && std::fabs(r.focus.lumaMean - 0.15) < 1e-6);
    c.chk("motion_noise.anchor.rel",
        std::fabs(r.focus.relP95 - (0.1 / 0.15)) < 1e-5,
        std::to_string(r.focus.relP95));
}

void checkBinsAndGuards(Checker& c)
{
    FireflyViews v;
    makeViews(v, 4, 4);
    // 像素 (0,0) 掠射 facing=0；像素 (1,0) 光滑金属；像素 (2,0) 植被
    v.normal.ptr<cv::Vec3f>(0)[0] = cv::Vec3f(1.0f, 0.0f, 0.0f);
    v.metal.ptr<float>(0)[1] = 1.0f;
    v.rough.ptr<float>(0)[1] = 0.2f;
    v.materialClass.ptr<uint8_t>(0)[2] = 1u;
    MotionNoisePhase ph;
    ph.views = v;
    ph.lumas = makeLumas(4, 4, 0.1f);
    const MotionNoiseReport r = computeMotionNoise({ ph });
    c.chk("motion_noise.bin.grazing",
        r.bins[static_cast<size_t>(FireflyMaterialClass::MatteDielectric) * 2 + 1].pixels == 1);
    c.chk("motion_noise.bin.ggxMetal",
        r.bins[static_cast<size_t>(FireflyMaterialClass::GgxMetal) * 2].pixels == 1);
    c.chk("motion_noise.bin.vegetation",
        r.bins[static_cast<size_t>(FireflyMaterialClass::Vegetation) * 2].pixels == 1);
    // NaN luma：该像素跳过，不毒整幅
    MotionNoisePhase nan = ph;
    nan.lumas = makeLumas(4, 4, 0.1f);
    nan.lumas[0].ptr<float>(0)[0] = std::nanf("");
    const MotionNoiseReport rn = computeMotionNoise({ nan });
    c.chk("motion_noise.nan.skip", rn.totalValidPixels == 15,
        std::to_string(rn.totalValidPixels));
    // 守卫
    c.chk("motion_noise.guard.emptyThrows",
        throwsStd([&] { (void)computeMotionNoise({}); }));
    MotionNoisePhase few = ph;
    few.lumas.resize(1);
    c.chk("motion_noise.guard.cyclesThrows",
        throwsStd([&] { (void)computeMotionNoise({ few }); }));
    MotionNoisePhase badSize = ph;
    badSize.lumas = makeLumas(3, 4, 0.1f);
    c.chk("motion_noise.guard.sizeThrows",
        throwsStd([&] { (void)computeMotionNoise({ badSize }); }));
    MotionNoiseFocusBox badBox;
    badBox.enabled = true;
    badBox.mn = { 1.0, 0.0, 0.0 };
    badBox.mx = { 0.0, 1.0, 1.0 };
    c.chk("motion_noise.guard.focusThrows",
        throwsStd([&] { (void)computeMotionNoise({ ph }, badBox); }));
}

}  // namespace

void testMotionNoiseMetric(Checker& c)
{
    checkAnchors(c);
    checkBinsAndGuards(c);
}

}  // namespace Knodax::imgqa
