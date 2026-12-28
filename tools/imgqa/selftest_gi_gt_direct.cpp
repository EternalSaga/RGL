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
//  ⑧ 第四路（同位置探针截断）：常数天空 ⟹ E_SH9 == E_sky == πL（差为 float cell 舍入级）；
//     δ 天空 ⟹ 截断非零；探针位置挪 1 m ⟹ 直接天空积分变（证明它吃位置、不复用像素结果）。
#include "selftest.h"

#include "gi_gt_direct.h"
#include "gi_gt_truncation.h"
#include "rtgi_grid.h"
#include "rtgi_hits.h"
#include "selftest_rtgi_grid_common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

namespace Knodax::imgqa {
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

// 第四路子检查（非 `testXxx`：不占 `cmdSelftest` 的路由位，挂在本文件对应的直接臂测试里跑，
// 同 `checkPairStats` 的先例）。前向声明只为让缓存/顺序无关；定义在本文件末尾。
void checkRtgiL1Normals(Checker& c);
void checkGiGtTruncationConstantSky(Checker& c);
void checkGiGtTruncationPositiveAnchor(Checker& c);
void checkGiGtTruncationPosition(Checker& c);

void testGiGtDirectUniformSky(Checker& c)
{
    checkPairStats(c);
    checkRtgiL1Normals(c);
    checkGiGtTruncationConstantSky(c);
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
    checkGiGtTruncationPosition(c);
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
    checkGiGtTruncationPositiveAnchor(c);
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
    // bistro 段的闭式自检挂在本测试体内（不占 cmdSelftest 的路由位）：范围门说的就是
    // 「bistro 需要 GPU 路径」，落盘文件/三路统计/配置语义正是那第二条路的输入与口径。
    checkGiGtBistroDirectFile(c);
    checkGiGtBistroTriple(c);
    checkGiGtBistroConfigSemantics(c);
    checkGiGtBistroRegistration(c);
    // 同探针臂（2a：bistro 的纯 SH9 截断，`gi_gt_probe_direct.cpp`）同一条范围门的另一半——
    // bistro 没有闭式几何，直接侧由引擎 GPU 落盘；文件守卫/两路闭式/常数天空/阳性锚住这里。
    checkGiGtProbeFile(c);
    checkGiGtProbeArmStats(c);
    // 表面探针臂（阶段 3：表面位置上的纯 SH9 截断）——同一条范围门、同一把尺子的第二档；
    // 表面 cells / probes 头守卫 + 闭式两方向 + 「同一把尺子」逐位锚 + 三方互推反例 + 挂号。
    checkGiGtSurfaceProbeFiles(c);
    checkGiGtSurfaceProbeArm(c);
    // 2AFC 盲选仪（债-175 的**下一步**：数值口径 gi-gt → 感知口径 gi-ab，同一台范围门的两端）
    // 的纯算子自检也挂在这里，理由与上面两条逐字相同：`cmdSelftest` 已正好 120 代码行，
    // 新起一条 `testGiAb(c);` 就出界。断言与缝说明全文 → `selftest_gi_ab.cpp` 头注。
    checkGiAbAll(c);
}

// ── 第四路：同位置探针 SH9 截断（`gi_gt_truncation.cpp`）────────────────────────

void checkRtgiL1Normals(Checker& c)
{
    const auto normals = rtgiL1Normals();
    c.chk("rtgiL1Normals：恰好 10 条（rtgi-grid L1 与 gi-gt 截断臂共用同一份）",
        normals.size() == 10u);
    double worstUnit = 0.0;
    for (const auto& n : normals) {
        const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        worstUnit = std::max(worstUnit, std::abs(len - 1.0));
    }
    c.chk("rtgiL1Normals：全部单位长度", worstUnit < 1e-15, std::to_string(worstUnit));
    const double axes[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1},
        {0, 0, -1}};
    bool axesExact = true;
    for (int i = 0; i < 6; ++i)
        for (int k = 0; k < 3; ++k)
            axesExact = axesExact && normals[i][static_cast<size_t>(k)] == axes[i][k];
    c.chk("rtgiL1Normals：前 6 条逐位 = ±x/±y/±z", axesExact);
    const double tet[4][3] = {{1, 1, 1}, {1, -1, -1}, {-1, 1, -1}, {-1, -1, 1}};
    const double s = 1.0 / std::sqrt(3.0);
    bool tetExact = true;
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 3; ++k)
            tetExact = tetExact && normals[6 + i][static_cast<size_t>(k)] == tet[i][k] * s;
    c.chk("rtgiL1Normals：后 4 条 = (1,±1,±1)/√3（同一归一化常数）", tetExact);
}

namespace {

/// 常数天空的精确 SH9（只 l0 非零）：radiance L ⟹ c0 = 2L√π，`rtgiIrradianceAt` 给 πL。
void constantSkyCell(float cell[27], double l)
{
    for (int i = 0; i < 27; ++i)
        cell[i] = 0.0f;
    const double c0 = 2.0 * l * std::sqrt(kDirectTestPi);
    for (int ch = 0; ch < 3; ++ch)
        cell[ch] = static_cast<float>(c0);
}

}  // namespace

void checkGiGtTruncationConstantSky(Checker& c)
{
    // 三路统计的 GiGtPair 口径已在 checkPairStats 里与 estimator 逐位对拍；本层吃的正是
    // 同一对函数（giGtPairAccumulate/giGtPairFinish），这里再走一遍常数场验证数值为 0。
    const std::vector<RtgiInstanceGeom> geom;
    const auto colors = colorTable(1.0, 1u);
    float cell[27] = {};
    constantSkyCell(cell, 1.0);
    GiGtPairAccumulator acc;
    double worstSh9 = 0.0;
    double worstDirect = 0.0;
    for (const auto& n : rtgiL1Normals()) {
        // 单方向天空表（方向 = 该法向，权重 = πL）：对这条法向它是 πL 的**精确**求积夹具。
        // 表必须活到 `giGtDirectAt` 调用之后（`GiGtDirectInput` 只持指针，不持有）。
        const std::vector<RtgiGtSkySample> sky = {{{n[0], n[1], n[2]},
            {kDirectTestPi, kDirectTestPi, kDirectTestPi}}};
        const std::vector<RtgiRay> rays = {RtgiRay{0.0f, 0.0f, 0.0f,
            static_cast<float>(n[0]), static_cast<float>(n[1]), static_cast<float>(n[2])}};
        const GiGtDirectInput in = directInput(sky, rays, geom, colors);
        const double p[3] = {0.0, 0.0, 0.0};
        const GiGtTruncPoint pt = giGtTruncationAt(in, p, cell, n.data());
        for (int ch = 0; ch < 3; ++ch) {
            worstSh9 = std::max(worstSh9,
                std::abs(pt.eSh9[ch] - kDirectTestPi) / kDirectTestPi);
            worstDirect = std::max(worstDirect,
                std::abs(pt.eDirectSky[ch] - kDirectTestPi) / kDirectTestPi);
        }
        giGtPairAccumulate(acc, pt.eSh9, pt.eDirectSky);
    }
    const GiGtPairStats stats = giGtPairFinish(acc);
    // 容差 = float32 cell 的舍入（~1e-7）；"差为 0"在这里的可实现形态就是这一量级。
    c.chk("gi-gt 截断臂：常数天空（只 l0）⟹ E_SH9 == πL（float cell 舍入内）", worstSh9 < 1e-5,
        std::to_string(worstSh9));
    c.chk("gi-gt 截断臂：常数天空（单方向精确求积）⟹ E_sky_dir == πL", worstDirect < 1e-12,
        std::to_string(worstDirect));
    c.chk("gi-gt 截断臂：常数天空 ⟹ 截断统计 relRms == 0（同位置同场，差为 0）",
        stats.relRms < 1e-5, std::to_string(stats.relRms));
}

void checkGiGtTruncationPositiveAnchor(Checker& c)
{
    const std::vector<RtgiInstanceGeom> geom;
    const auto colors = colorTable(1.0, 1u);
    // δ 天空：+y 一条强样本。cell 由这条样本直接投影（非带限）⟹ SH9 截断必然非零。
    std::vector<RtgiGtSkySample> sky;
    std::vector<RtgiRay> rays;
    pushDir(sky, rays, 0.0, 1.0, 0.0, 100.0);
    float cell[27] = {};
    for (const auto& s : sky)
        for (int l = 0; l < 9; ++l) {
            const double y = rtgiSh9Basis(l, s.dir);
            for (int ch = 0; ch < 3; ++ch)
                cell[static_cast<size_t>(l) * 3u + static_cast<size_t>(ch)] +=
                    static_cast<float>(s.contrib[ch] * y);
        }
    const GiGtDirectInput in = directInput(sky, rays, geom, colors);
    const double p[3] = {0.0, 0.0, 0.0};
    const double n[3] = {0.0, 1.0, 0.0};  // 与 δ 同轴：直接积分 = 100，SH9 必然偏离
    const GiGtTruncPoint pt = giGtTruncationAt(in, p, cell, n);
    const double rel = std::abs(pt.eSh9[0] - pt.eDirectSky[0])
        / std::max(std::abs(pt.eDirectSky[0]), 1e-6);
    c.chk("gi-gt 截断臂阳性锚：δ 天空的 SH9 求值 ≠ 直接天空积分（截断非零）",
        pt.eDirectSky[0] > 0.0 && rel > 0.01, std::to_string(rel));
}

void checkGiGtTruncationPosition(Checker& c)
{
    // 盒在探针上方；探针挪 1 m ⟹ 遮挡锥变 ⟹ 直接天空积分必须变（它真的吃位置）。
    std::vector<RtgiInstance> inst = {gridTestBox(0u, 0.0, 1.0, 0.0, 0.5, 1.0)};
    const auto geom = gridTestGeoms(inst);
    std::vector<RtgiGtSkySample> sky;
    std::vector<RtgiRay> rays;
    pushUniformDirs(sky, rays, 1.0);
    const GiGtDirectInput in = directInput(sky, rays, geom, colorTable(1.0, 1u));
    float cell[27] = {};
    const double n[3] = {0.0, 1.0, 0.0};
    const double p0[3] = {0.0, 0.0, 0.0};
    const double p1[3] = {1.0, 0.0, 0.0};
    const GiGtTruncPoint a = giGtTruncationAt(in, p0, cell, n);
    const GiGtTruncPoint b = giGtTruncationAt(in, p1, cell, n);
    const double delta = std::abs(a.eDirectSky[0] - b.eDirectSky[0]);
    c.chk("gi-gt 截断臂：探针挪 1 m ⟹ 直接天空积分改变（吃位置，不复用像素结果）",
        delta > 1e-3, std::to_string(delta));
}

}  // namespace Knodax::imgqa
