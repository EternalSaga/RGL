// selftest_gi_gt_direct.cpp —— `gi-gt` 直接辐照度 GT 臂的**纯函数自检**（无引擎、无磁盘）。
//
// ## 每条钉的是“直接积分算的是我说的那个量”
//  ① 均匀天空：方向与法线同轴时 E = πL（离散求积的精确锚；**不是**“任意 N 都等于 πL”——
//     6 条轴方向的和随 N 变，例如 N=(1,1,1)/√3 得 √3·πL）。另加一条密集均匀方向对任意 N
//     收敛到 πL（±1%），证明权重与 max(0,·) 没漏。
//  ② 全遮挡：包住像素的盒 ⟹ E_sky 恰 0、E_bounce ≈ ρπ（密集方向）。这是“可见性真的分流了
//     两个源”的锚；把 visible 取反会让 E_sky 非零，本测试当场红。
//  ③ 球冠投影立体角：放在 +y 的球遮住半顶角 α，E_sky = πL·cos²α（独立闭式：球冠上
//     ∫N·d dΩ = π sin²α）。用 rtgiExpectHit 的真几何，不是另写一套投影。
//  ④ 缝隙带：射线落在理想球与内接网格之间（`cand.uncertain`）⟹ 点值 0、gap 计数 +1、
//     上界 > 0；命中面项同样不贡献。不是静默当 miss。
//  ⑤ 变异：天空 contrib 的 G 通道 ×1.1 ⟹ 该通道 E_sky 恰 ×1.1。
//  ⑥ representation 阳性锚：δ 方向 + 常数天空 ⟹ SH9 求值与直接积分必须不相等（截断误差非零）。
//  ⑦ 范围门：proc（fullyModeled=true）不跳过；bistro（glb 无闭式模型）必须明确打印第二阶段。
#include "selftest.h"

#include "gi_gt_direct.h"
#include "rtgi_grid.h"
#include "rtgi_hits.h"
#include "selftest_rtgi_grid_common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

namespace RGL::imgqa {
namespace {

constexpr double kDirectTestPi = std::numbers::pi_v<double>;
constexpr uint32_t kUniformDirs = 4096u;

void pushDir(std::vector<RtgiGtSkySample>& sky, std::vector<RtgiRay>& rays, double x, double y,
    double z, double contrib)
{
    sky.push_back(RtgiGtSkySample{{x, y, z}, {contrib, contrib, contrib}});
    rays.push_back(RtgiRay{0.0f, 0.0f, 0.0f, static_cast<float>(x), static_cast<float>(y),
        static_cast<float>(z)});
}

/// 黄金角均匀球面方向（等权 4π/N；与引擎 golden 序列**无关**，是自检夹具）。
void pushUniformDirs(std::vector<RtgiGtSkySample>& sky, std::vector<RtgiRay>& rays, double l)
{
    const double weight = l * 4.0 * kDirectTestPi / static_cast<double>(kUniformDirs);
    const double golden = 2.39996322972865332;  // 黄金角
    for (uint32_t i = 0; i < kUniformDirs; ++i) {
        const double z = 1.0 - 2.0 * (static_cast<double>(i) + 0.5)
            / static_cast<double>(kUniformDirs);
        const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
        const double phi = golden * static_cast<double>(i);
        pushDir(sky, rays, r * std::cos(phi), z, r * std::sin(phi), weight);
    }
}

/// ±x/±y/±z 六条对称方向，每条 contrib = πL（N 与某条同轴时 E = πL）。
void pushAxisSky(std::vector<RtgiGtSkySample>& sky, std::vector<RtgiRay>& rays, double l)
{
    const double c = kDirectTestPi * l;
    const double axes[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1},
        {0, 0, -1}};
    for (const auto& d : axes)
        pushDir(sky, rays, d[0], d[1], d[2], c);
}

GiGtDirectInput directInput(const std::vector<RtgiGtSkySample>& sky,
    const std::vector<RtgiRay>& rays, const std::vector<RtgiInstanceGeom>& geom,
    const std::vector<std::array<double, 3>>& colors, double tMax = 200.0)
{
    return GiGtDirectInput{&sky, &rays, &geom, &colors, tMax};
}

std::vector<std::array<double, 3>> colorTable(double rho, uint32_t slots)
{
    std::vector<std::array<double, 3>> colors(slots, {rho, rho, rho});
    return colors;
}

/// 三路统计与现有 estimator 累加器的**同口径**检查（同一批样本必须逐位相等）。
void checkPairStats(Checker& c)
{
    GiGtAccumulator est;
    est.totalPixels = 3;
    GiGtPairAccumulator pair;
    const double rt[3][3] = {{1.1, 0.9, 2.0}, {0.5, 1.2, 0.7}, {3.0, 3.0, 3.0}};
    const double gt[3][3] = {{1.0, 1.0, 2.0}, {0.4, 1.5, 0.9}, {2.0, 3.5, 2.5}};
    for (int i = 0; i < 3; ++i) {
        GiGtPixelSample s;
        for (int ch = 0; ch < 3; ++ch) {
            s.eRt[ch] = rt[i][ch];
            s.eGt[ch] = gt[i][ch];
            s.eSurf[ch] = 0.0;
            s.eBounce[ch] = 0.0;
        }
        giGtAccumulate(est, s);
        giGtPairAccumulate(pair, rt[i], gt[i]);
    }
    const GiGtStats a = giGtFinish(est);
    const GiGtPairStats b = giGtPairFinish(pair);
    c.chk("gi-gt 直接臂：三路统计 relRms 与现有 estimator 逐位相同", a.relRms == b.relRms,
        std::to_string(a.relRms) + " vs " + std::to_string(b.relRms));
    c.chk("gi-gt 直接臂：三路统计 globalRms/absMean 与现有 estimator 逐位相同",
        a.globalRms == b.globalRms && a.absMean == b.absMean);
    c.chk("gi-gt 直接臂：三路统计 p50/p95/max 与现有 estimator 逐位相同",
        a.relP50 == b.relP50 && a.relP95 == b.relP95 && a.relMax == b.relMax);
    c.chk("gi-gt 直接臂：三路统计逐通道 relRms 与现有 estimator 逐位相同",
        a.chRelRms[0] == b.chRelRms[0] && a.chRelRms[1] == b.chRelRms[1]
            && a.chRelRms[2] == b.chRelRms[2]);
}

}  // namespace

void testGiGtDirectUniformSky(Checker& c)
{
    checkPairStats(c);
    const std::vector<RtgiInstanceGeom> geom;
    const std::vector<std::array<double, 3>> colors = colorTable(1.0, 1u);
    {
        std::vector<RtgiGtSkySample> sky;
        std::vector<RtgiRay> rays;
        pushAxisSky(sky, rays, 1.0);
        const GiGtDirectInput in = directInput(sky, rays, geom, colors);
        const double normals[3][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, -1}};
        double worst = 0.0;
        for (const auto& n : normals) {
            const double p[3] = {0.0, 0.0, 0.0};
            const GiGtDirectSample d = giGtDirectAt(in, p, n);
            for (int ch = 0; ch < 3; ++ch)
                worst = std::max(worst, std::abs(d.eSky[ch] - kDirectTestPi));
        }
        c.chk("gi-gt 直接臂：6 轴对称天空、N 与样本同轴 ⟹ E_sky = πL（精确锚）",
            worst < 1e-12, std::to_string(worst));
    }
    {
        std::vector<RtgiGtSkySample> sky;
        std::vector<RtgiRay> rays;
        pushUniformDirs(sky, rays, 1.0);
        const GiGtDirectInput in = directInput(sky, rays, geom, colors);
        const double normals[3][3] = {{0, 1, 0}, {0.5773502691896258, 0.5773502691896258,
                                           0.5773502691896258},
            {0.8, 0.0, -0.6}};
        double worst = 0.0;
        for (const auto& n : normals) {
            const double p[3] = {0.0, 0.0, 0.0};
            const GiGtDirectSample d = giGtDirectAt(in, p, n);
            for (int ch = 0; ch < 3; ++ch)
                worst = std::max(worst, std::abs(d.eSky[ch] - kDirectTestPi) / kDirectTestPi);
        }
        c.chk("gi-gt 直接臂：密集均匀天空、任意 N ⟹ E_sky ≈ πL（相对误差 < 1%）", worst < 0.01,
            std::to_string(worst));
    }
}

void testGiGtDirectOcclusion(Checker& c)
{
    std::vector<RtgiInstance> inst = {gridTestBox(0u, 0.0, 0.0, 0.0, 1.0, 1.0)};
    const auto geom = gridTestGeoms(inst);
    const auto colors = colorTable(1.0, 1u);
    std::vector<RtgiRay> rays;
    std::vector<RtgiGtSkySample> sky;
    pushUniformDirs(sky, rays, 1.0);
    const GiGtDirectInput in = directInput(sky, rays, geom, colors);
    const double p[3] = {0.0, 0.0, 0.0};
    const double n[3] = {0.0, 1.0, 0.0};
    const GiGtDirectSample d = giGtDirectAt(in, p, n);
    c.chk("gi-gt 直接臂：包住像素的盒 ⟹ 天空项恰 0（可见性真的分流）",
        d.eSky[0] == 0.0 && d.eSky[1] == 0.0 && d.eSky[2] == 0.0);
    c.chk("gi-gt 直接臂：全遮挡时命中面 ≈ ρπ（密集均匀方向，相对误差 < 1%）",
        std::abs(d.eBounce[0] - kDirectTestPi) / kDirectTestPi < 0.01,
        std::to_string(d.eBounce[0]));
    c.chk("gi-gt 直接臂：E_direct = E_sky + E_bounce（逐通道）",
        d.eDirect[0] == d.eSky[0] + d.eBounce[0]
            && d.eDirect[1] == d.eSky[1] + d.eBounce[1]
            && d.eDirect[2] == d.eSky[2] + d.eBounce[2]);
    // 反证：把几何拿掉（全 miss）⟹ 同一批方向必须全进天空项、命中面项为 0。
    const GiGtDirectInput empty = directInput(sky, rays, std::vector<RtgiInstanceGeom>{}, colors);
    const GiGtDirectSample e = giGtDirectAt(empty, p, n);
    c.chk("gi-gt 直接臂：无几何 ⟹ E_bounce 恰 0、E_sky > 0（visible 取反会红在这一条）",
        e.eBounce[0] == 0.0 && e.eSky[0] > 0.0);
}

void testGiGtDirectCap(Checker& c)
{
    std::vector<RtgiInstance> inst = {gridTestSphere(0u, 5.0, 1.0, 1.0, 128u)};
    const auto geom = gridTestGeoms(inst);
    const auto colors = colorTable(1.0, 4u);
    std::vector<RtgiRay> rays;
    std::vector<RtgiGtSkySample> sky;
    pushUniformDirs(sky, rays, 1.0);
    const GiGtDirectInput in = directInput(sky, rays, geom, colors);
    const double p[3] = {0.0, 0.0, 0.0};
    const double n[3] = {0.0, 1.0, 0.0};
    const GiGtDirectSample d = giGtDirectAt(in, p, n);
    // 球心在 +y、距离 5、半径 1 ⟹ 半顶角 α = asin(1/5)；
    // 遮住的球冠 ∫N·d dΩ = π sin²α ⟹ 可见天空 E = πL(1−sin²α) = πL cos²α。
    const double sinA = 1.0 / 5.0;
    const double want = kDirectTestPi * (1.0 - sinA * sinA);
    c.chk("gi-gt 直接臂：+y 球冠遮住的方向 ⟹ E_sky = πL·cos²α（独立投影立体角闭式）",
        std::abs(d.eSky[0] - want) / want < 0.005, std::to_string(d.eSky[0])
            + " vs " + std::to_string(want));
    c.chk("gi-gt 直接臂：球冠测试的命中面项 > 0（球确实被射线打中）", d.eBounce[0] > 0.0);
    c.chk("gi-gt 直接臂：球冠测试 E_sky < πL（有遮挡，不是全天空）",
        d.eSky[0] < kDirectTestPi);
}

void testGiGtDirectGap(Checker& c)
{
    std::vector<RtgiInstance> inst = {gridTestSphere(0u, 0.0, 1.0, 1.0, 48u)};
    inst[0].pz = -10.0;
    const auto geom = gridTestGeoms(inst);
    const auto colors = colorTable(1.0, 1u);
    const double gap = rtgiSphereMaxGap(1.0, 48u, 48u);
    const double sinT = (1.0 - 0.5 * gap) / 10.0;
    const double cosT = std::sqrt(std::max(0.0, 1.0 - sinT * sinT));
    const double n[3] = {sinT, 0.0, -cosT};  // 法线 = 射线方向（保证 N·d > 0）
    std::vector<RtgiGtSkySample> sky = {{{n[0], n[1], n[2]}, {1.0, 1.0, 1.0}}};
    std::vector<RtgiRay> rays = {
        RtgiRay{0.0f, 0.0f, 0.0f, static_cast<float>(n[0]), 0.0f, static_cast<float>(n[2])}};
    const GiGtDirectInput in = directInput(sky, rays, geom, colors);
    const double p[3] = {0.0, 0.0, 0.0};
    const GiGtDirectSample d = giGtDirectAt(in, p, n);
    c.chk("gi-gt 直接臂：缝隙带天空样本不进点值（gap 1 / E_sky 0）",
        d.gapSky == 1u && d.eSky[0] == 0.0 && d.eSky[1] == 0.0 && d.eSky[2] == 0.0);
    c.chk("gi-gt 直接臂：缝隙带上界 > 0（不是静默丢）",
        d.gapBound[0] > 0.0 && d.gapBound[1] > 0.0 && d.gapBound[2] > 0.0);
    c.chk("gi-gt 直接臂：缝隙带命中面方向也不进点值（gap 1 / E_bounce 0）",
        d.gapBounce == 1u && d.eBounce[0] == 0.0);
}

void testGiGtDirectMutationAndAnchor(Checker& c)
{
    const std::vector<RtgiInstanceGeom> geom;
    const auto colors = colorTable(1.0, 1u);
    std::vector<RtgiGtSkySample> sky;
    std::vector<RtgiRay> rays;
    pushUniformDirs(sky, rays, 1.0);
    std::vector<RtgiGtSkySample> scaled = sky;
    for (auto& s : scaled)
        s.contrib[1] *= 1.1;
    const double p[3] = {0.0, 0.0, 0.0};
    const double n[3] = {0.0, 1.0, 0.0};
    const GiGtDirectSample base = giGtDirectAt(directInput(sky, rays, geom, colors), p, n);
    const GiGtDirectSample mut = giGtDirectAt(directInput(scaled, rays, geom, colors), p, n);
    c.chk("gi-gt 直接臂变异：天空 contrib G 通道 ×1.1 ⟹ E_sky.G 恰 ×1.1",
        std::abs(mut.eSky[1] - base.eSky[1] * 1.1) / base.eSky[1] < 1e-12,
        std::to_string(mut.eSky[1]) + " vs " + std::to_string(base.eSky[1] * 1.1));
    c.chk("gi-gt 直接臂变异：R/B 通道逐位不变",
        mut.eSky[0] == base.eSky[0] && mut.eSky[2] == base.eSky[2]);

    // representation 阳性锚：δ 方向（+y，强）+ 常数天空 ⟹ SH9 求值 ≠ 直接积分。
    std::vector<RtgiGtSkySample> delta;
    std::vector<RtgiRay> deltaRays;
    pushAxisSky(delta, deltaRays, 0.1);
    pushDir(delta, deltaRays, 0.0, 1.0, 0.0, 100.0);
    const GiGtDirectSample direct =
        giGtDirectAt(directInput(delta, deltaRays, geom, colors), p, n);
    float cell[27] = {};
    for (const auto& s : delta)
        for (int l = 0; l < 9; ++l) {
            const double y = rtgiSh9Basis(l, s.dir);
            for (int ch = 0; ch < 3; ++ch)
                cell[static_cast<size_t>(l) * 3u + static_cast<size_t>(ch)] +=
                    static_cast<float>(s.contrib[ch] * y);
        }
    double eSh9[3] = {};
    const double nx[3] = {1.0, 0.0, 0.0};
    rtgiIrradianceAt(cell, nx, eSh9);
    const double rel = std::abs(eSh9[0] - direct.eSky[0]) / std::max(direct.eSky[0], 1e-6);
    c.chk("gi-gt 直接臂阳性锚：δ 天空的 SH9 求值 ≠ 直接积分（representation 非零）",
        rel > 0.5, std::to_string(rel));
}

void testGiGtDirectRangeGate(Checker& c)
{
    const std::string root = projectRoot();
    const RtgiSceneFacts proc = loadRtgiSceneFacts(root + "/qa/configs/gi_gt");
    const RtgiSceneFacts bistro = loadRtgiSceneFacts(root + "/configs");
    c.chk("gi-gt 直接臂范围门：proc（fullyModeled=true）不跳过",
        proc.fullyModeled && giGtDirectSkipReason(proc).empty());
    const std::string why = giGtDirectSkipReason(bistro);
    c.chk("gi-gt 直接臂范围门：bistro（fullyModeled=false）明确跳过并点名第二阶段",
        !bistro.fullyModeled && why.find("fullyModeled=false") != std::string::npos
            && why.find("第二阶段") != std::string::npos);
    GiGtDirectArm skipped;
    skipped.skipReason = why;
    GiGtStats est;
    const std::string out = captureStdout([&] { giGtPrintTriple(est, skipped); });
    c.chk("gi-gt 直接臂范围门：跳过路径打印「直接 GT 臂：跳过」且不抛（estimator 仍可读）",
        out.find("直接 GT 臂：跳过") != std::string::npos
            && out.find("第二阶段") != std::string::npos);
}

}  // namespace RGL::imgqa
