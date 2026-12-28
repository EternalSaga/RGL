// selftest_shadow.cpp —— 阴影族两台量具（shadow-softness / shadow-kernel-scale）的
// **度量算子面**：`measureSoftArm` / `sunSensitivity` / 核宽扫描与取样的闭式期望。
//
// ## 本文件只剩这一条面（2026-11-06 拆刀，理由全文见 `selftest_shadow_profile.cpp` 头注）
//
// 判据 = **要不要磁盘**。本文件每个用例都**不碰磁盘、不启引擎**：期望全部来自闭式定义
// （阈值交叉位置是解析的、覆盖率是整数比），喂合成 `cv::Mat` 直接算。实机数字只能证明
// 「与上次一样」，闭式才能证明「算子算的是我说的那个量」（同 testAoMetrics 的纪律）。
// 另一半（`makeProfile` 的 lua 覆写门 + 一次性截图门 + `ensureRpcProfileForm`）在
// `selftest_shadow_profile.cpp`。
//
// 两条面本来就各自堵不同的失效：**臂塌缩**（生成的 shadow.lua 真的是那一臂）由那边管，
// **度量算子**（期望来自定义本身）由本文件管。
// selftest_shadow.cpp —— **阴影族两台量具**（shadow-softness / shadow-kernel-scale）。
//
// 两台量具各有两个面，四个块同处一个 TU 的理由是**它们的改动缝其实是同一条**（ProfileOpts
// 的覆写键 + 阴影路由枚举 + shadow.lua 的键形状）：一次改配置键要同时动这四个块，切成四个
// 文件只会把「漏改一处」变成静默漂移。
//   · profile 生成面（`testShadowSoftnessArms` / `…IzbForm` / `…CommentTrap` /
//     `testShadowLuaSpanLastScalar` / `testShadowKernelScaleInstrument`）—— 测 `makeProfile`
//     的 lua 覆写门：臂塌缩、矛盾组合拒绝、izb 的覆写形态（引擎只收子表；覆写器两种文本跨度
//     都吃）、注释陷阱、单行表末位标量的值跨度（债-110）、截图门、以及「门关态逐位不变」。
//   · 度量算子面（`testShadowSoftnessMetrics` / `testShadowKernelScale` / `…Sampling`）——
//     期望全部来自闭式（阈值交叉位置是解析的、覆盖率是整数比），不吃截图。
// 实机数字只能证明「与上次一样」，闭式才能证明「算子算的是我说的那个量」（同 testAoMetrics）。
//
// 搬动纪律：断言本体逐字搬自拆分前的 selftest.cpp（一条不多、一条不少、不改判定方向与阈值）。
#include "selftest.h"

#include "shadow_kernel_metric.h"
#include "imgqa.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

namespace Knodax::imgqa {
namespace {

// ── shadow-kernel-scale 的度量层（shadow_kernel_scale.cpp）────────────────────────
//
// 期望值一律来自**闭式**（线性斜坡的阈值交叉位置是解析的、覆盖率是整数比），不来自实机
// 截图——截图只能证明「与上次一样」，闭式才能证明「算子算的是我说的那个量」。每条都配
// **反向用例**（算子在应该无响应的地方必须无响应），并写明**变异红线**（把实现改坏成哪种
// 具体形态时本用例会红）。
/// 斜坡剖面：[lo, s0) 恒 v0、[s0, s1] 线性到 v1、(s1, hi] 恒 v1。
std::vector<ShadowScanSample> rampProfile(double s0, double v0, double s1, double v1,
    double step, double lo, double hi)
{
    std::vector<ShadowScanSample> out;
    const int n = static_cast<int>(std::llround((hi - lo) / step));
    for (int i = 0; i <= n; ++i) {
        ShadowScanSample p;
        p.s = lo + step * i;
        p.valid = true;
        const double t = p.s <= s0 ? 0.0 : (p.s >= s1 ? 1.0 : (p.s - s0) / (s1 - s0));
        p.value = v0 + (v1 - v0) * t;
        out.push_back(p);
    }
    return out;
}

/// 平坦剖面（可整片置为无效点，用来演「参照全黑」与「投出屏」）。
std::vector<ShadowScanSample> flatProfile(double v, double step, double lo, double hi,
    bool valid = true)
{
    std::vector<ShadowScanSample> out = rampProfile(lo, v, lo, v, step, lo, hi);
    for (auto& p : out)
        p.valid = valid;
    return out;
}

cv::Mat grayLuma(const cv::Size& sz, double v)
{
    return cv::Mat(sz.height, sz.width, CV_64FC1, cv::Scalar(v));
}

}  // namespace
/// 面 B：度量算子的闭式期望（不吃截图——实机数字只能证明「与上次一样」）
void testShadowSoftnessMetrics(Checker& c)
{
    // ⑥ 度量算子的闭式期望（字节域 luma + 四个差分统计 + 太阳角敏感度）
    const auto flat = [](double v) {
        cv::Mat m(2, 2, CV_64FC1, cv::Scalar(v));
        return m;
    };
    cv::Mat bgr = cv::Mat(1, 3, CV_8UC3, cv::Scalar(0, 0, 0));
    bgr.at<cv::Vec3b>(0, 1) = cv::Vec3b(0, 0, 255);  // 纯红
    bgr.at<cv::Vec3b>(0, 2) = cv::Vec3b(255, 255, 255);
    const cv::Mat lum = byteLuma(bgr);
    c.chk("softness byteLuma：黑=0 / 纯红=0.2126×255 / 白=255（权重与通道序）",
        std::abs(lum.at<double>(0, 0)) < 1e-9
            && std::abs(lum.at<double>(0, 1) - 0.2126 * 255.0) < 1e-6
            && std::abs(lum.at<double>(0, 2) - 255.0) < 1e-9);
    {
        const SoftArmMetrics same = measureSoftArm(flat(100.0), flat(100.0));
        c.chk("softness 度量：同图 = 覆盖 0 且带核比 NaN（分母 0 不假装是 0）",
            same.coverage == 0.0 && !std::isfinite(same.bandCore));
        const SoftArmMetrics deep = measureSoftArm(flat(100.0), flat(50.0));  // Δ=50 > 40
        c.chk("softness 度量：Δ=50 全落深本影（core=1、band=0、带核比 0）",
            deep.coverage == 1.0 && deep.core == 1.0 && deep.band == 0.0
                && deep.bandCore == 0.0 && std::abs(deep.meanDark - 50.0) < 1e-9);
        const SoftArmMetrics soft = measureSoftArm(flat(100.0), flat(70.0));  // 8<Δ=30≤40
        c.chk("softness 度量：Δ=30 全落过渡带（core=0 ⟹ 带核比 NaN）",
            soft.coverage == 1.0 && soft.band == 1.0 && soft.core == 0.0
                && !std::isfinite(soft.bandCore));
        cv::Mat mix = flat(70.0);
        mix.at<double>(1, 0) = 50.0;
        mix.at<double>(1, 1) = 50.0;
        const SoftArmMetrics both = measureSoftArm(flat(100.0), mix);
        c.chk("softness 度量：半带半核 ⟹ 带核比恰 1.0（比值口径的阳性锚点）",
            std::abs(both.band - 0.5) < 1e-12 && std::abs(both.core - 0.5) < 1e-12
                && std::abs(both.bandCore - 1.0) < 1e-12);
        // 区间开闭：8 不算、40 归带（定义是 8<Δ≤40）；写反 = 边界像素被算两次或一次不算
        c.chk("softness 度量：Δ=8 不计（严格 >）、Δ=40 归过渡带（≤40）",
            measureSoftArm(flat(100.0), flat(92.0)).coverage == 0.0
                && measureSoftArm(flat(100.0), flat(60.0)).core == 0.0
                && measureSoftArm(flat(100.0), flat(60.0)).band == 1.0);
        // 反向用例：变亮不得计入"影"（否则天穹/曝光变化之类的整体提亮会伪装成覆盖率暴涨）
        const SoftArmMetrics bright = measureSoftArm(flat(100.0), flat(120.0));
        c.chk("softness 度量：变亮不计入覆盖、平均变暗恒非负",
            bright.coverage == 0.0 && bright.meanDark == 0.0);
        c.chk("softness 太阳角敏感度：同图 0 / Δ=8 不计 / Δ=9 全计（与覆盖同一判定线）",
            sunSensitivity(flat(10.0), flat(10.0)) == 0.0
                && sunSensitivity(flat(10.0), flat(2.0)) == 0.0
                && sunSensitivity(flat(10.0), flat(1.0)) == 1.0);
        c.chk("softness 度量：尺寸不同立刻抛（两臂不同帧/不同尺寸不能被算成 0 差）",
            throwsStd([&] { (void)measureSoftArm(flat(1.0), cv::Mat(3, 3, CV_64FC1, cv::Scalar(1.0))); }));
    }

    // ⑦ 三条判决线必须在注册表里（改名而漏挂号 = verdictFor 运行期才炸，太晚）
    for (const char* name :
        { "shadow-softness-gauge-valid", "shadow-softness-sun-response", "shadow-softness-vs-csm" }) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("softness 判据已挂号进注册表", found, name);
    }
}

void testShadowKernelScale(Checker& c)
{
    // ① 闭式：下降斜坡 S: 1→0 跨 [0,10] ⟹ 90% 交叉在 s=1、10% 在 s=9 ⟹ W = 0.8×10 = **8.0**。
    //    这条钉的是「宽度 = |s90 − s10| 且线性插值」，变异红线：把 10/90 写成 5/95 或把
    //    插值改成取整（返回 s0）都立刻红。
    const std::vector<ShadowScanSample> ramp = rampProfile(0.0, 1.0, 10.0, 0.0, 0.5, 0.0, 10.0);
    c.chk("kernelscale 交叉：下降斜坡的 90%/10% 交叉恰在 1.0 / 9.0（线性插值闭式）",
        std::abs(shadowCrossing(ramp, 0.9, 0.0, 10.0) - 1.0) < 1e-9
            && std::abs(shadowCrossing(ramp, 0.1, 0.0, 10.0) - 9.0) < 1e-9);
    c.chk("kernelscale 宽度：斜坡 W = 0.8×跨度 = 8.0（米，不做任何像素换算）",
        std::abs(shadowPenumbraWidth(ramp, 0.0, 10.0) - 8.0) < 1e-9,
        std::to_string(shadowPenumbraWidth(ramp, 0.0, 10.0)));

    // ② 反向（**缺陷态的算子级保证**）：全 0 剖面（影根本没画出来）必须给 **NaN**，
    //    既不是 0 也不是任何数。写成 0 = 「影缘无限硬」= 把缺陷读成满分；写成 1 = 「完美地平」。
    c.chk("kernelscale 宽度：无影剖面 → NaN（不是 0！）",
        !std::isfinite(shadowPenumbraWidth(flatProfile(0.0, 0.5, 0.0, 16.0), 0.0, 16.0)));
    c.chk("kernelscale 宽度：常数剖面（S 恒 0.5，无 10/90 交叉）→ NaN",
        !std::isfinite(shadowPenumbraWidth(flatProfile(0.5, 0.5, 0.0, 16.0), 0.0, 16.0)));
    c.chk("kernelscale 交叉：整片无效点（投出屏 / 参照全黑）→ NaN",
        !std::isfinite(shadowCrossing(flatProfile(1.0, 0.5, 0.0, 16.0, false), 0.5, 0.0, 16.0)));

    // ③ 窗口是判据的一部分：交叉落在 [lo,hi] 外**不许**被拿去用（否则「扫描窗随便放宽」
    //    就能把上游缘当成下游缘，宽度读数换的靶子都没人知道）。
    c.chk("kernelscale 交叉：窗口外的交叉不计（同一条剖面换窗即换读数）",
        !std::isfinite(shadowCrossing(ramp, 0.5, 6.0, 10.0))
            && std::abs(shadowCrossing(ramp, 0.5, 0.0, 10.0) - 5.0) < 1e-9);

    // ④ 取**第一个**交叉：窗口内先撞上板体轮廓（下穿）再撞上影缘（上穿）时，判据量的是
    //    先出现的那条。变异红线：改成从后往前扫 → 本条红。
    std::vector<ShadowScanSample> two = rampProfile(0.0, 1.0, 2.0, 0.0, 0.5, 0.0, 16.0);
    for (auto& p : two)
        if (p.s > 8.0)
            p.value = 1.0 - (p.s - 8.0) / 2.0;  // 8→10 再下一次（第二条缘）
    c.chk("kernelscale 交叉：两条缘都在窗口内时取**第一个**（板体轮廓不得冒充影缘）",
        std::abs(shadowCrossing(two, 0.5, 0.0, 16.0) - 1.0) < 1e-9,
        std::to_string(shadowCrossing(two, 0.5, 0.0, 16.0)));

    // ⑤ 影覆盖率（判据 1 的算子本体）。闭式：半幅 S=1、半幅 S=0 ⟹ 恰 0.5。
    const cv::Size sz(4, 4);
    cv::Mat ref = grayLuma(sz, 100.0);
    cv::Mat arm = grayLuma(sz, 100.0);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < sz.width; ++x)
            arm.at<double>(y, x) = 0.0;  // 上半幅全影（S=1），下半幅同参照（S=0）
    c.chk("kernelscale 覆盖率：半幅全影 → 恰 0.5（分母 = 全幅）",
        std::abs(shadowUmbraFraction(ref, arm) - 0.5) < 1e-12);
    c.chk("kernelscale 覆盖率：同图 → 恰 0（反向用例）",
        shadowUmbraFraction(ref, ref) == 0.0);
    cv::Mat bright = grayLuma(sz, 200.0);
    c.chk("kernelscale 覆盖率：变亮不计入影（反向用例，否则整体提亮伪装成覆盖率暴涨）",
        shadowUmbraFraction(ref, bright) == 0.0);
    // 🔴 分母下限是本判据最要紧的一条反向：env 全关（天穹随 env.intensity=0 一起关）时**背景就是黑的**，
    // S = (0−0)/0 会爆成 1 ⟹ 整屏算成「有影」= 缺陷态刷绿。变异红线：删掉 `>= 1 LSB`
    // 这个下限 → 下面两条同时红。
    c.chk("kernelscale 覆盖率：参照全黑（背景）不得算成影",
        shadowUmbraFraction(grayLuma(sz, 0.0), grayLuma(sz, 0.0)) == 0.0);
    c.chk("kernelscale 覆盖率：参照 0.5 LSB（低于 1 LSB 下限）→ 0 而不是 1",
        shadowUmbraFraction(grayLuma(sz, 0.5), grayLuma(sz, 0.0)) == 0.0);
    c.chk("kernelscale 覆盖率：S 恰为 0.5 不计（严格 >），0.5+ε 才计",
        shadowUmbraFraction(grayLuma(sz, 100.0), grayLuma(sz, 50.0)) == 0.0
            && shadowUmbraFraction(grayLuma(sz, 100.0), grayLuma(sz, 49.0)) == 1.0);
    c.chk("kernelscale 覆盖率：尺寸不同立刻抛（两臂不是同一帧/同一尺寸）",
        throwsStd([&] {
            (void)shadowUmbraFraction(ref, cv::Mat(3, 3, CV_64FC1, cv::Scalar(1.0)));
        }));
}

/// ⑥ 取样层（`shadowScanPoint`）的闭式：合成图 + 合成机位，**不启引擎**。
/// 单独成函数的理由 = 认知复杂度护栏（合成进上一条 19 > 15）；缝也正当：上面测的是
/// 「剖面 → 读数」的算子，这里测的是「两张图 → 一条剖面」的取样。
void testShadowKernelScaleSampling(Checker& c)
{
    // 机位：(0, 9.5, 16.5) → 原点，fov 40°，画幅 320×180 ⟹ 地面 1 m ≈ 13 px，
    // 五条取样线（dv = 0/±1/±2 m）彼此相距 ≈13 px，互不污染。
    Engine::Camera cam;
    cam.position = {0.0, 9.5, 16.5};
    cam.target = {0.0, 0.0, 0.0};
    cam.fovDegrees = 40.0;
    const Projector proj = makeProjector(cam, 320, 180);
    ScanLine line;
    line.origin = {0.0, 0.0};
    line.u = {1.0, 0.0};
    line.v = {0.0, 1.0};
    line.lo = -1.0;
    line.hi = 1.0;
    line.step = 0.5;
    const cv::Mat refFlat = grayLuma(cv::Size(320, 180), 100.0);
    const cv::Mat armFlat = grayLuma(cv::Size(320, 180), 100.0);
    const ShadowScanSample same = shadowScanPoint(refFlat, armFlat, proj, line, 0.0);
    c.chk("kernelscale 取样：两图相同 → S 恰为 0（零点）", same.valid && same.value == 0.0);
    // 五条线里**只有一条**被涂黑（3×3 块盖住它的 2×2 双线性足迹）⟹ 平均后 S **恰为 1/5**。
    // 🔴 这条就是 kVLineOffsets 的存在性证明：把五线平均删掉（退回单线）这里读到的是 1.0。
    cv::Mat armOne = armFlat.clone();
    {
        double fx = 0.0, fy = 0.0;
        const bool ok = projectTo(proj, 0.0, 0.0, fx, fy);
        c.chk("kernelscale 取样：机位视线扫得到影心（合成机位不是随手取的）", ok,
            ok ? "" : "投影落在屏外");
        const int cx0 = static_cast<int>(std::lround(fx));
        const int cy0 = static_cast<int>(std::lround(fy));
        for (int y = cy0 - 1; y <= cy0 + 1; ++y)
            for (int x = cx0 - 1; x <= cx0 + 1; ++x)
                armOne.at<double>(y, x) = 0.0;
    }
    const ShadowScanSample one = shadowScanPoint(refFlat, armOne, proj, line, 0.0);
    c.chk("kernelscale 取样：五条线只有一条全黑 → S 恰为 1/5（沿 v 平均在起作用）",
        one.valid && std::abs(one.value - 0.2) < 1e-12, std::to_string(one.value));
    // 阳性锚点（反向）：**整条竖带**涂黑 = 真影缘 ⟹ 五条线一起读到 0 ⟹ S 恰为 1。
    // 平均不许把真的缘也摊掉；把 v 偏移放大到越出板宽（±8 m）就是靠这条变红。
    cv::Mat armBand = armFlat.clone();
    {
        double fx = 0.0, fy = 0.0;
        projectTo(proj, 0.0, 0.0, fx, fy);
        const int cx0 = static_cast<int>(std::lround(fx));
        for (int y = 0; y < armBand.rows; ++y)
            for (int x = cx0 - 1; x <= cx0 + 1; ++x)
                armBand.at<double>(y, x) = 0.0;
    }
    const ShadowScanSample band = shadowScanPoint(refFlat, armBand, proj, line, 0.0);
    c.chk("kernelscale 取样：整条竖带全黑（真影缘）→ S 恰为 1（平均不摊平缘）",
        band.valid && band.value == 1.0, std::to_string(band.value));
    // 投出屏的样本必须**作废**而不是夹到边缘像素（夹 = 把屏外读成边缘，剖面会凭空多出端点）。
    ScanLine far2 = line;
    far2.origin = {5000.0, 5000.0};
    const ShadowScanSample off = shadowScanPoint(refFlat, armFlat, proj, far2, 0.0);
    c.chk("kernelscale 取样：投出屏 → valid=false（不夹到边缘像素）", !off.valid);
}

}  // namespace Knodax::imgqa
