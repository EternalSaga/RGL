// selftest_rtgi_grid.cpp —— `rtgi-grid` 口径层自检的**闭式几何层**（RTGI 批 2 刀 5；全闭式）。
//
// 缝按被测层切，本 TU = `rtgi_grid_sh.cpp` 那一条（几何 → 立体角/球面矩 → 精确 SH 系数）；
// 累加与判决那一层（重放 / 方差 / 紧容差 / 注入器）在 `selftest_rtgi_grid_replay.cpp`。
// 共用的几何夹具在 `selftest_rtgi_grid_common.h`（只造输入、不含判据，理由见其头注释）。
//
// 三段：
//   · testRtgiGridBasis   = SH 基：数值 ∫Y_lY_m = δ_lm（正交归一）、**分量顺序** y,z,x（换序
//     变异 ① 的等价物在这里就红，不必等实机）、max|Y_l| 是真上界。
//   · testRtgiGridMoments = 球面多边形矩的三个闭式锚：八分球（Ω=π/2、M1=(π/4)(1,1,1)）、
//     球冠（Ω=2π(1−cosα)、M1=πsin²α·ŝ，多边形逼近且误差按 1/n² 收敛）、裁剪/相交。
//   · testRtgiGridExact   = 精确系数：① **原点对称两枚盒** ⟹ 奇数 l 恒 0（只依赖对称性，
//     抓矩公式与基的符号错）② 球在正上方 ⟹ M1 只有 y 分量、且 Ω/M1 对**独立闭式**球冠公式
//     ③ 前后两盒遮挡 ⟹ 与参考求积（另一套独立实现）一致 ④ 探针在几何内必抛。
//
//   · testRtgiGridWeak（刀 5b 浅臂）= `rtgi_grid_weak.cpp` 的**合成字节靶面**：
//     互推（正常组合 → 空串 + 五处尺寸各扰动一处）/ 非全零（全零 → 0、单点 −2.5 → 2.5）/
//     命中三计数（合成 hits 精确值 + 全零反向）/ 方向性（只填 l=0 → 恰 0 = 「高阶被丢」的
//     阳性锚点；c0=c1=1 → 恰 1 = 闭式）/ 通道（全灰 → 0、单点 r≠g → 1 且 firstProbe 点名）/
//     读盘安全谓词 + 两条判决包装（非全零的红绿界、文件计数≠回显的红）。全部不启引擎。
//
// 🔴 变异红线（本文件每条 chk 都能红）：基换序 / 归一化常数 / 矩公式符号 / 裁剪半平面方向 /
// 深度序判据 / 容斥符号 / 浅臂五道的计数与阈值（浅臂函数若恒返回 0/空串，「正常组合 → 空串」
// 与「合成 hits 计数恰 4」两条阳性锚点各红各的——恒空/恒零过不了阳性锚点）。实机侧的五条变异
// （①l=1 换序 ②π 漏乘 ③颜色恒取第一枚 ④参考采样数改坏 ⑤注入器停用）的读数 →
// git:docs/rtgi批2_场景TLAS.md §1.11；浅臂的三条实机变异（产物全写零 / SH 截到只剩 l=0 /
// rgb 强制灰）→ §1.12（在途读数住批文档；台账行由主 agent 收账时写）。
#include "selftest.h"

#include "rtgi_grid.h"
#include "rtgi_grid_judge.h"
#include "selftest_rtgi_grid_common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

/// 球面积分 ∫ f dω 的**独立**做法：z 向 3 点 Gauss–Legendre + φ 向 16 点中点（= 周期梯形）。
///
/// 为什么这对 Y_l·Y_m 是**精确**的（不是"够准"）：把被积函数按 x = r·cosφ、y = r·sinφ 展开，
/// 每一项是 z^a·r^b·cos^pφ·sin^qφ（a+b ≤ 4，p+q = b）。φ 向中点格对三角次数 ≤ 15 精确，而
/// p+q 为**奇**的项其 ∮dφ = 0（p、q 至少一个为奇），剩下的项 b 为偶 ⟹ r^b = (1−z²)^{b/2}
/// 是 z 的多项式，总次数 ≤ 4 < 2·3−1 ⟹ 3 点 GL 精确。两条合起来 ⟹ 机器精度。
///
/// 与被测的多边形矩（边界积分）、与参考实现的两档 GL（48×96/96×192，服务被判的 l=2）是三条
/// 独立的路——本函数只服务测试，不参与任何判据。
template <class F>
double integrateSphere(F f)
{
    constexpr double gZ[3] = {-0.7745966692414834, 0.0, 0.7745966692414834};
    constexpr double gW[3] = {0.5555555555555556, 0.8888888888888888, 0.5555555555555556};
    constexpr int nPhi = 16;
    double s = 0.0;
    for (int i = 0; i < 3; ++i) {
        const double z = gZ[i];
        const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
        for (int j = 0; j < nPhi; ++j) {
            const double phi = 2.0 * kGridTestPi * (j + 0.5) / nPhi;
            const double d[3] = {r * std::cos(phi), z, r * std::sin(phi)};
            s += gW[i] * (2.0 * kGridTestPi / nPhi) * f(d);
        }
    }
    return s;
}

/// 球冠多边形（冠轴 = +z，半顶角 alpha，n 条边）。
std::vector<std::array<double, 3>> capPoly(double alpha, int n)
{
    std::vector<std::array<double, 3>> p;
    for (int k = 0; k < n; ++k) {
        const double phi = 2.0 * kGridTestPi * k / n;
        p.push_back(gridTestUnit({std::sin(alpha) * std::cos(phi), std::sin(alpha) * std::sin(phi),
            std::cos(alpha)}));
    }
    return p;
}

/// 逐 l 在 512×256 的中点经纬格上实测 max|Y_l|，与 `rtgiSh9MaxAbs` 给的上界对拍。
///
/// 拆出来是因为它自带三重嵌套循环（认知复杂度），与正交性/分量顺序两条判决无关。判据是
/// **双向**的：实测最大不得超过上界（上界写小了 ⟹ 缝隙带偏置项失效），也不得小于上界的 0.9 倍
/// （上界写松了 ⟹ 偏置项吞掉真错，同样危险）。
void checkSh9MaxAbsBound(Checker& c)
{
    constexpr int kZSteps = 512;
    constexpr int kPhiSteps = 256;
    bool boundOk = true;
    for (int l = 0; l < 9; ++l) {
        const double lim = rtgiSh9MaxAbs(l);
        double mx = 0.0;
        for (int i = 0; i < kZSteps; ++i) {
            const double z = -1.0 + 2.0 * (i + 0.5) / kZSteps;
            const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
            for (int j = 0; j < kPhiSteps; ++j) {
                const double phi = 2.0 * kGridTestPi * j / kPhiSteps;
                const double d[3] = {r * std::cos(phi), z, r * std::sin(phi)};
                mx = std::max(mx, std::abs(rtgiSh9Basis(l, d)));
            }
        }
        if (mx > lim + 1e-12 || mx < 0.9 * lim)
            boundOk = false;
    }
    c.chk("rtgi-grid: rtgiSh9MaxAbs 是紧上界（≥ 实测最大 且 < 1.11×）", boundOk);
}

// ── 浅臂（刀 5b）合成字节夹具（只造输入、不含判据；小端与 gridF32at/gridU32at 同口径）──

std::vector<uint8_t> packFloats(const std::vector<float>& fs)
{
    std::vector<uint8_t> out(fs.size() * 4);
    for (size_t i = 0; i < fs.size(); ++i)
        std::memcpy(out.data() + i * 4, &fs[i], 4);
    return out;
}

std::vector<uint8_t> packU32s(const std::vector<uint32_t>& vs)
{
    std::vector<uint8_t> out(vs.size() * 4);
    for (size_t i = 0; i < vs.size(); ++i)
        std::memcpy(out.data() + i * 4, &vs[i], 4);
    return out;
}

/// cells 字节里 (探针, 系数, 通道) 的 float 字节偏移（与 rtgi_grid_judge.cpp 的 weakCellByte
/// 同一布局：探针×9 系数×rgb 系数主序——测试**独立重算**偏移而不是复用被测方 helper，
/// 布局写反了两边各红各的）。
size_t cellByte(size_t probe, int coef, int ch)
{
    return ((probe * 9 + static_cast<size_t>(coef)) * 3 + static_cast<size_t>(ch)) * 4;
}

/// 浅臂互推夹具的公共尺寸：2 枚探针 × 4R=8 条射线（低档 R=2）。
constexpr uint64_t kWeakProbes = 2;
constexpr uint64_t kWeakRaysHigh = 8;

/// 尺寸全对的**正常**五件（内容全零；判据 1 只判尺寸，内容由各计数判据自己造）。
struct WeakFixture {
    std::vector<uint8_t> probes, rays, hits, cells;
};
WeakFixture weakFixture()
{
    return { std::vector<uint8_t>(kWeakProbes * kGridProbeBytes, 0),
        std::vector<uint8_t>(kWeakProbes * kWeakRaysHigh * kGridRayBytes, 0),
        std::vector<uint8_t>(kWeakProbes * kWeakRaysHigh * 4, 0),
        std::vector<uint8_t>(kWeakProbes * kGridCellBytes, 0) };
}

/// 判据 1 本体（互推）：正常组合 → 空串 + 五处尺寸各扰动一处、点名该处。
/// 从 testRtgiGridWeak 抽出 = 样式护栏点名的触发点（浅臂五条加进本 TU 后 121 代码行 > 120）；
/// 缝 = 「尺寸互推」与「字节计数」是两条判据、红了查不同的东西（先例 = 本文件
/// checkSh9MaxAbsBound 的「自带嵌套循环/独立主题就抽出去」）。
void checkWeakArtifactMismatch(Checker& c)
{
    const WeakFixture g = weakFixture();
    const auto mismatch = [&](const std::vector<uint8_t>& p, const std::vector<uint8_t>& r,
                               const std::vector<uint8_t>& h, const std::vector<uint8_t>& cl,
                               const std::vector<uint8_t>& ch, uint64_t lp, uint64_t lr) {
        return weakArtifactMismatch(p, r, h, cl, ch, lp, lr);
    };
    c.chk("rtgi-grid-weak: 正常组合互推为空串（阳性锚点：恒报 mismatch 的函数红在这）",
        mismatch(g.probes, g.rays, g.hits, g.cells, g.cells, kWeakProbes, kWeakRaysHigh).empty());
    c.chk("rtgi-grid-weak: probes 尺寸非 12 倍数 → 点名 probes",
        mismatch(std::vector<uint8_t>(25, 0), g.rays, g.hits, g.cells, g.cells, kWeakProbes,
            kWeakRaysHigh)
            .find("probes") != std::string::npos);
    c.chk("rtgi-grid-weak: 探针数 ≠ 日志回显 → 点名回显",
        mismatch(g.probes, g.rays, g.hits, g.cells, g.cells, kWeakProbes + 1, kWeakRaysHigh)
            .find("回显") != std::string::npos);
    c.chk("rtgi-grid-weak: rays 尺寸差一字节 → 点名 rays",
        mismatch(g.probes, std::vector<uint8_t>(g.rays.size() - 1, 0), g.hits, g.cells, g.cells,
            kWeakProbes, kWeakRaysHigh)
            .find("rays") != std::string::npos);
    c.chk("rtgi-grid-weak: hits 尺寸少一条 → 点名 hits",
        mismatch(g.probes, g.rays, std::vector<uint8_t>(g.hits.size() - 4, 0), g.cells, g.cells,
            kWeakProbes, kWeakRaysHigh)
            .find("hits") != std::string::npos);
    c.chk("rtgi-grid-weak: cells 低档只有一档的量 → 点名低档",
        mismatch(g.probes, g.rays, g.hits, std::vector<uint8_t>(kGridCellBytes, 0), g.cells,
            kWeakProbes, kWeakRaysHigh)
            .find("低档") != std::string::npos);
    c.chk("rtgi-grid-weak: cells 高档缺失 → 点名高档",
        mismatch(g.probes, g.rays, g.hits, g.cells, {}, kWeakProbes, kWeakRaysHigh)
            .find("高档") != std::string::npos);
    c.chk("rtgi-grid-weak: 回显 raysHigh = 0（分母坏）→ 非空",
        !mismatch(g.probes, g.rays, g.hits, g.cells, g.cells, kWeakProbes, 0).empty());
}

}  // namespace

void testRtgiGridBasis(Checker& c)
{
    // 正交归一：∫Y_lY_m dω = δ_lm。3 点 GL × 16 点中点梯形对 l ≤ 2 的多项式是**机器精度**
    // （见 integrateSphere 的推导），足够把"少乘一个 √2"或"归一化常数抄错"顶出来（O(0.1) 的差）。
    double worstOff = 0.0, worstDiag = 0.0;
    for (int l = 0; l < 9; ++l)
        for (int m = 0; m < 9; ++m) {
            const double v = integrateSphere(
                [&](const double d[3]) { return rtgiSh9Basis(l, d) * rtgiSh9Basis(m, d); });
            if (l == m)
                worstDiag = std::max(worstDiag, std::abs(v - 1.0));
            else
                worstOff = std::max(worstOff, std::abs(v));
        }
    c.chk("rtgi-grid: SH 基正交（非对角 < 1e-12）", worstOff < 1e-12, std::to_string(worstOff));
    c.chk("rtgi-grid: SH 基归一（对角 − 1 < 1e-12）", worstDiag < 1e-12, std::to_string(worstDiag));

    // 🔴 分量**顺序**承重：约定是 {1, y, z, x, …}（= scene.slang::irradianceSH 的 sh[1..3]），
    // 不是 x,y,z。三条轴各测一次：只有对应的那一项非零。
    const double xAxis[3] = {1, 0, 0}, yAxis[3] = {0, 1, 0}, zAxis[3] = {0, 0, 1};
    const bool orderOk = std::abs(rtgiSh9Basis(1, xAxis)) < 1e-15
        && std::abs(rtgiSh9Basis(2, xAxis)) < 1e-15 && rtgiSh9Basis(3, xAxis) > 0.4
        && std::abs(rtgiSh9Basis(2, yAxis)) < 1e-15 && std::abs(rtgiSh9Basis(3, yAxis)) < 1e-15
        && rtgiSh9Basis(1, yAxis) > 0.4
        && std::abs(rtgiSh9Basis(1, zAxis)) < 1e-15 && std::abs(rtgiSh9Basis(3, zAxis)) < 1e-15
        && rtgiSh9Basis(2, zAxis) > 0.4;
    c.chk("rtgi-grid: l=1..3 的分量顺序 = y,z,x（换序变异 ① 的等价物）", orderOk);

    // max|Y_l| 必须是**紧**上界（缝隙带偏置项用它；写大了偏置项就吞掉真错）。
    checkSh9MaxAbsBound(c);
}

// ── ② 球面多边形矩 ───────────────────────────────────────────────────────────
void testRtgiGridMoments(Checker& c)
{
    // 八分球（三条 90° 大圆弧，顶点 x̂,ŷ,ẑ）：Ω = 4π/8 = π/2；M1 = (π/4)(1,1,1)。
    // 这两个数是**手算的闭式**（球面角盈 = 3·90° − 180° = 90° = π/2；∫_{octant} x dω
    // = ∫sin²θdθ·∫cosφdφ = (π/4)·1），与被测公式（atan2 扇形 + ½Σθn̂）是两条独立的路。
    const std::vector<std::array<double, 3>> octant = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    double m0 = 0.0, m1[3] = {0, 0, 0};
    rtgiGridPolyMoments(octant, m0, m1);
    c.chk("rtgi-grid: 八分球立体角 == π/2", std::abs(m0 - kGridTestPi / 2) < 1e-12,
        std::to_string(m0));
    const double want = kGridTestPi / 4;
    c.chk("rtgi-grid: 八分球 ∫ωdω == (π/4)(1,1,1)",
        std::abs(m1[0] - want) < 1e-12 && std::abs(m1[1] - want) < 1e-12
            && std::abs(m1[2] - want) < 1e-12,
        std::to_string(m1[0]) + "," + std::to_string(m1[1]) + "," + std::to_string(m1[2]));

    // 球冠（多边形逼近）：Ω = 2π(1−cosα)、M1 = πsin²α·ŝ；且误差按 1/n² 收敛（比值 ≈ 4）。
    const double alpha = 0.6;
    const double capOmega = 2.0 * kGridTestPi * (1.0 - std::cos(alpha));
    const double capM1 = kGridTestPi * std::sin(alpha) * std::sin(alpha);
    double e64 = 0.0, e128 = 0.0, sign = 1.0;
    for (const int n : {64, 128}) {
        double a = 0.0, b[3] = {0, 0, 0};
        rtgiGridPolyMoments(capPoly(alpha, n), a, b);
        sign = a > 0.0 ? 1.0 : -1.0;
        const double err = std::abs(a - capOmega) / capOmega + std::abs(b[2] - capM1) / capM1
            + (std::abs(b[0]) + std::abs(b[1])) / capM1;
        if (n == 64)
            e64 = err;
        else
            e128 = err;
    }
    c.chk("rtgi-grid: 球冠多边形定向为 CCW（Ω > 0）", sign > 0.0);
    // 阈值 = 内接 n 边形逼近圆周的**理论**面积误差 (π/n)²/3 ≈ 2.5e-3（n=64）再留一倍余量；
    // 真正的牙在下面那条 1/n² 收敛比（公式错 ⟹ 比值不收敛到 4）。
    c.chk("rtgi-grid: 球冠 Ω/M1 对闭式（相对误差 < 5e-3 = 理论离散误差×2）", e64 < 5e-3,
        std::to_string(e64));
    c.chk("rtgi-grid: 球冠逼近误差按 1/n² 收敛（比值 ≥ 3.5）", e64 / e128 >= 3.5,
        std::to_string(e64 / e128));

    // 裁剪：同心两冠（小被大包含）⟹ 交 = 小的；分离两冠 ⟹ 判相交 = 假。
    const auto small = capPoly(alpha, 24);
    const auto big = capPoly(alpha * 2.0, 24);
    double i0 = 0.0, i1[3] = {0, 0, 0}, s0 = 0.0, s1[3] = {0, 0, 0};
    rtgiGridPolyMoments(rtgiGridClipSpherePoly(small, big), i0, i1);
    rtgiGridPolyMoments(small, s0, s1);
    c.chk("rtgi-grid: 包含关系裁剪 = 被包含者", std::abs(i0 - s0) < 1e-9,
        std::to_string(i0) + " vs " + std::to_string(s0));
    c.chk("rtgi-grid: 包含关系判相交 = 真", rtgiGridPolysOverlap(small, big));
    const auto nearX = [&] {
        std::vector<std::array<double, 3>> p;
        const double a2 = 0.2;
        for (int k = 0; k < 24; ++k) {
            const double phi = 2.0 * kGridTestPi * k / 24;
            p.push_back(gridTestUnit(
                {std::cos(a2), std::sin(a2) * std::cos(phi), std::sin(a2) * std::sin(phi)}));
        }
        return p;
    }();
    c.chk("rtgi-grid: 分离的两冠判相交 = 假", !rtgiGridPolysOverlap(small, nearX));
    // 半平面方向：裁剪"补集"应当把小冠整个剪空（方向写反 ⟹ 交 = 小冠本身，上面两条同时红）。
    const auto clip = capPoly(alpha, 24);
    const auto disjoint = [&] {
        std::vector<std::array<double, 3>> p;
        const double a2 = 0.3;
        for (int k = 0; k < 24; ++k) {
            const double phi = 2.0 * kGridTestPi * k / 24;
            p.push_back(gridTestUnit({-std::sin(a2) * std::cos(phi), std::sin(a2) * std::sin(phi),
                -std::cos(a2)}));  // 冠轴 = −z
        }
        return p;
    }();
    double d0 = 1.0;
    double d1[3] = {0, 0, 0};
    rtgiGridPolyMoments(rtgiGridClipSpherePoly(clip, disjoint), d0, d1);
    c.chk("rtgi-grid: 不相交两冠的交 = 空（半平面方向）", std::abs(d0) < 1e-12, std::to_string(d0));
}

// ── ③ 精确闭式系数 ───────────────────────────────────────────────────────────
/// GT 天空项独立可见性参考的闭式锚（刀 6-C）：盒的 blocked/visible 点值 + 球缝隙带只进上界。
/// 从 `testRtgiGridExact` 抽出 = 给该函数降认知复杂度（抽出后 19→阈值内）。
void checkGtSkyReference(Checker& c)
{
    const std::vector<RtgiInstance> inst = {gridTestBox(0, 0.0, 0.0, -5.0, 0.5, 0.7)};
    const auto geom = gridTestGeoms(inst);
    const double probe[3] = {0.0, 0.0, 0.0};
    const std::vector<RtgiGtSkySample> samples = {
        {{0.0, 0.0, -1.0}, {1.0, 1.0, 1.0}},  // 正对盒：应被挡
        {{0.0, 0.0, 1.0}, {2.0, 2.0, 2.0}},   // +z：可见
        {{1.0, 0.0, 0.0}, {0.5, 0.5, 0.5}},   // +x：可见
    };
    const auto ref = rtgiGridGtSkyReference(probe, samples, geom, 200.0);
    c.chk("rtgi-grid GT sky: 盒挡住的方向不计入（miss 2 / gap 0）",
        ref.missSamples == 2 && ref.gapSamples == 0,
        std::to_string(ref.missSamples) + "/" + std::to_string(ref.gapSamples));
    const double dz[3] = {0.0, 0.0, 1.0};
    const double dx[3] = {1.0, 0.0, 0.0};
    double worst = 0.0;
    for (int l = 0; l < 9; ++l)
        for (int ch = 0; ch < 3; ++ch) {
            const double want = 2.0 * rtgiSh9Basis(l, dz) + 0.5 * rtgiSh9Basis(l, dx);
            worst = std::max(worst, std::abs(ref.c[l][ch] - want));
        }
    c.chk("rtgi-grid GT sky: 逐系数 = 两条可见样本的 contrib·Y 之和", worst < 1e-12,
        std::to_string(worst));

    // 球的缝隙带：射线贴着理想球但落进"内接网格可能打不中"的那条环 ⟹ 只进上界、不进点值。
    std::vector<RtgiInstance> instS = {gridTestSphere(0, 0.0, 1.0, 0.8)};
    instS[0].pz = -10.0;
    const auto geomS = gridTestGeoms(instS);
    const double gap = rtgiSphereMaxGap(1.0, 48u, 48u);
    const double b = 1.0 - 0.5 * gap;             // 环内（R−G, R）
    const double sinT = b / 10.0;
    const double cosT = std::sqrt(std::max(0.0, 1.0 - sinT * sinT));
    const double dirGap[3] = {sinT, 0.0, -cosT};
    const std::vector<RtgiGtSkySample> gapSample = {{{dirGap[0], dirGap[1], dirGap[2]},
        {1.0, 1.0, 1.0}}};
    const auto refGap = rtgiGridGtSkyReference(probe, gapSample, geomS, 200.0);
    c.chk("rtgi-grid GT sky: 球缝隙带只进上界（gap 1 / miss 0 / 点值 0）",
        refGap.gapSamples == 1 && refGap.missSamples == 0 && refGap.c[0][0] == 0.0,
        std::to_string(refGap.gapSamples) + "/" + std::to_string(refGap.missSamples));
    c.chk("rtgi-grid GT sky: 缝隙带的上界 > 0（不是静默当 miss）",
        refGap.gapBound[0][0] > 0.0, std::to_string(refGap.gapBound[0][0]));
}

/// L1 辐照度域的卷积锚（刀 6-E）：常数辐亮度 L 的 SH 只有 c0 = 4πL·Y0，
/// 余弦卷积后 E(n) = πL 且**与 n 无关**（这是"卷积因子 π/2π3/π4 有没有抄错"的直接捕手）。
void checkL1Irradiance(Checker& c)
{
    const double c0 = 4.0 * kGridTestPi * 0.282095;
    float cell[27] = {};
    cell[0] = cell[1] = cell[2] = static_cast<float>(c0);  // L = 1 的三通道
    const double normals[5][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {-0.6, 0.8, 0.0},
        {0.577350269, 0.577350269, -0.577350269}};
    double worst = 0.0;
    for (const auto& n : normals) {
        double e[3];
        rtgiIrradianceAt(cell, n, e);
        for (int ch = 0; ch < 3; ++ch)
            worst = std::max(worst, std::abs(e[ch] - kGridTestPi));
    }
    // 容差 1e-5：cell 是 float32（c0 先收窄再卷积），锚点要抓的是 π vs 2π/3 vs π/4 的量级错。
    c.chk("rtgi-grid L1: 常数辐亮度场的 E(n) = πL（与 n 无关）", worst < 1e-5,
        std::to_string(worst));
}

/// 三带增益拟合的闭式锚（刀 6-F）：已知增益必须被最小二乘拿回；空间不一致必须留下残差。
void checkBandFit(Checker& c)
{
    std::vector<std::array<double, 3>> band;
    std::vector<double> target;
    for (int k = 0; k < 3; ++k) {
        std::array<double, 3> b {};
        b[static_cast<size_t>(k)] = 1.0;
        band.push_back(b);
        target.push_back(k == 0 ? 2.0 : (k == 1 ? 4.0 : 0.5));
    }
    auto fit = rtgiFitBandGain(band, target);
    c.chk("rtgi-grid IBL: 三带增益最小二乘拿回已知 2/4/0.5 且残差 0",
        std::abs(fit.gain[0] - 2.0) < 1e-9 && std::abs(fit.gain[1] - 4.0) < 1e-9
            && std::abs(fit.gain[2] - 0.5) < 1e-9 && fit.bestRms < 1e-12,
        std::to_string(fit.gain[0]) + "," + std::to_string(fit.gain[1]) + ","
            + std::to_string(fit.gain[2]));
    // 同一带、目标不一致（空间变化）⟹ 最优全局增益是折中，残差 > 0（这正是"全局旋钮救不了"）。
    band = {{{1.0, 0.0, 0.0}}, {{1.0, 0.0, 0.0}}};
    target = {2.0, 0.5};
    fit = rtgiFitBandGain(band, target);
    c.chk("rtgi-grid IBL: 空间不一致 ⟹ 最优全局增益后残差仍 > 0", fit.bestRms > 0.1,
        std::to_string(fit.bestRms));
}

void testRtgiGridExact(Checker& c)
{
    const double origin[3] = {0.0, 0.0, 0.0};
    const double yUp[3] = {0.0, 1.0, 0.0};

    // (a) **原点对称**的两枚盒 ⟹ 奇数 l 恒 0（ω → −ω 把 Y_l 乘 (−1)^l，两半互相抵消）。
    //     这条只依赖对称性、不依赖矩公式的具体形式 ⟹ 抓"公式符号错/基符号错"。
    {
        const std::vector<RtgiInstance> inst
            = {gridTestBox(0, 3.0, 0.5, 0.0, 0.5, 0.7), gridTestBox(1, -3.0, -0.5, 0.0, 0.5, 0.7)};
        const auto e = rtgiGridExactProbe(origin, inst, 200.0);
        double worstOdd = 0.0;
        if (!e.ambiguous)
            for (int ch = 0; ch < 3; ++ch)
                for (int l = 1; l <= 3; ++l)
                    worstOdd = std::max(worstOdd, std::abs(e.c[l][ch]));
        c.chk("rtgi-grid: 原点对称场景的奇数 l 恒 0", !e.ambiguous && worstOdd < 1e-12,
            std::to_string(worstOdd));
        c.chk("rtgi-grid: 原点对称场景的 l=0 > 0（非空）", e.c[0][0] > 1e-6, std::to_string(e.c[0][0]));
    }

    // (b) 球在**正上方** ⟹ M1 只有 y 分量；且 Ω 与 M1 对独立闭式球冠公式（内接网格 ⟹ 略小）。
    {
        const std::vector<RtgiInstance> inst = {gridTestSphere(0, 4.0, 1.0, 0.8)};
        const auto e = rtgiGridExactProbe(origin, inst, 200.0);
        const double rho = 0.8;
        const double k0 = rtgiSh9Basis(0, origin);  // Y_0 是常数
        const double k1 = rtgiSh9Basis(1, yUp);     // Y_1 = k1·y
        const double omega = e.c[0][0] / (rho * k0);
        const double wantOmega = 2.0 * kGridTestPi * (1.0 - std::sqrt(1.0 - 0.0625));  // sinα=1/4
        const double relOmega = std::abs(omega - wantOmega) / wantOmega;
        c.chk("rtgi-grid: 球冠立体角对独立闭式（相对误差 < 1%）", relOmega < 0.01,
            std::to_string(relOmega));
        const double m1y = e.c[1][0] / (rho * k1);
        const double m1x = e.c[3][0] / (rho * k1);
        const double m1z = e.c[2][0] / (rho * k1);
        const double wantM1 = kGridTestPi * 0.0625;  // π sin²α
        c.chk("rtgi-grid: 球冠 M1 对独立闭式 πsin²α（相对误差 < 1%）",
            std::abs(m1y - wantM1) / wantM1 < 0.01, std::to_string(m1y / wantM1));
        c.chk("rtgi-grid: 球冠 M1 的横向分量 ≈ 0（对称性）",
            std::abs(m1x) < 1e-9 && std::abs(m1z) < 1e-9,
            std::to_string(m1x) + "," + std::to_string(m1z));
    }

    // (c) 前后两枚盒（剪影重叠、序可判）⟹ 精确值与**参考求积**（另一套独立实现）一致。
    {
        // 与 qa/configs/proc_scene 同构：一枚大地面（顶面 y=−3.5，探针在其上方 3.5m）+ 一枚
        // 坐在它上面的小盒（剪影被地面包含、序可判 ⟹ 走"裁剪 + 容斥"那条路）。信号量级与实机
        // 同档（c0 ≈ 1），自检②的相对判据才有意义（弱信号场景上它测的是"场景太小"）。
        auto ground = gridTestBox(0, 0.0, -15.5, 0.0, 12.0, 0.6);
        ground.role = "ground";
        const std::vector<RtgiInstance> inst
            = {ground, gridTestBox(1, 0.0, -3.0, 0.0, 0.5, 0.9)};
        const auto e = rtgiGridExactProbe(origin, inst, 200.0);
        const auto geom = gridTestGeoms(inst);
        RtgiReferenceProbe ref;
        rtgiGridReferenceProbe(origin, geom, 200.0, ref);
        c.chk("rtgi-grid: 地面+坐其上的盒的深度序可判（不 ambiguous）", !e.ambiguous);
        double worst = 0.0;
        for (int l = 0; l < 4; ++l)
            for (int ch = 0; ch < 3; ++ch)
                worst = std::max(worst,
                    std::abs(ref.c[l][ch] - e.c[l][ch]) / std::max(1e-9, std::abs(e.c[l][ch])));
        c.chk("rtgi-grid: 精确闭式 vs 参考求积（l≤1 相对差 < 2%）", worst < 0.02,
            std::to_string(worst));
        const double selfTol = 3.0 * ref.err[0][0] + 1e-4 * std::abs(ref.c[0][0]) + 1e-5;
        c.chk("rtgi-grid: 参考实现自检①（l=0 对账精确值）在合成场景成立",
            std::abs(ref.c[0][0] - e.c[0][0]) <= selfTol,
            std::to_string(std::abs(ref.c[0][0] - e.c[0][0])) + "/" + std::to_string(selfTol));
        // 收敛性要求（自检②）在合成场景上也必须成立——它是变异 ④ 的红点。
        // 🔴 这里取 **0.02**，比判决实际用的 0.05（rtgi_grid_judge.cpp::judgeReferenceSelf 的
        // `lim`）**紧 2.5 倍**：合成场景光滑，参考收敛得比实机的不连续被积函数好，所以这条
        // 哨兵可以站得更严（实机 96×192 实测 ~1.5–2% 场幅，正是判决取 0.05 的理由）。
        // 判决的口径改了不会自动同步到这里——但两边任一被改坏，本条与实机那条各红各的。
        double conv = 0.0;
        for (int l = 0; l < 9; ++l)
            for (int ch = 0; ch < 3; ++ch)
                conv = std::max(conv, ref.err[l][ch]);
        c.chk("rtgi-grid: 参考实现自检②在合成场景成立（本锚取 0.02·scale+1e-4，判决用 0.05）",
            conv <= 0.02 * ref.scale + 1e-4,
            "err=" + std::to_string(conv) + " scale=" + std::to_string(ref.scale));
    }

    checkGtSkyReference(c);
    checkL1Irradiance(c);
    checkBandFit(c);

    // (d) 前提守卫：探针在几何内 = 抛（剪影公式前提被破坏，不许静默出坏数）。
    {
        const std::vector<RtgiInstance> inst = {gridTestBox(0, 0.0, 0.0, 0.0, 1.0, 0.5)};
        c.chk("rtgi-grid: 探针在几何内必抛",
            throwsStd([&] { rtgiGridExactProbe(origin, inst, 200.0); }));
        const double outside[3] = {0.0, 2.5, 0.0};
        c.chk("rtgi-grid: 间隙 = 到盒面的距离（2.5 − 1.0）",
            std::abs(rtgiGridProbeClearance(outside, inst[0]) - 1.5) < 1e-12,
            std::to_string(rtgiGridProbeClearance(outside, inst[0])));
    }
}

// ── 浅臂四条判据（刀 5b，§1.12.2）：合成字节逐条可红，不启引擎 ──────────────────
//
// 阳性锚点口径（每条红都问一遍「函数从未生效会绿吗」）：互推 = 「正常组合必须返回空串」
// （恒报 mismatch 的函数红在这条）+ 五处尺寸各扰动一处必须**非空且点名该处**（恒返回空的
// 函数红在扰动条）；计数 = 合成 hits 的三条计数取**互不相同**的值（total 4 / maxPerProbe 2 /
// probesWithHits 2 里改任何一条聚合口径都会撞）；方向性 = 只填 l=0 时比值**恰 0**（「高阶
// 被丢」的案发形态）+ c0=c1=1 时**恰 1**（闭式，不抄被测码的算式）；通道 = 全灰 → 0 与
// 单点 r≠g → 1 成对（恒 0 与恒 1 各红一条）。

void testRtgiGridWeak(Checker& c)
{
    // 判据 1（互推）在 checkWeakArtifactMismatch（抽出理由见其注释）。
    checkWeakArtifactMismatch(c);
    const WeakFixture fx = weakFixture();
    const std::vector<uint8_t>& goodCells = fx.cells;

    // 判据 2：全零 → 恰 0；单点 −2.5 → 恰 2.5（绝对值 + 严格性；NaN 不参与取 max）。
    c.chk("rtgi-grid-weak: max|系数| 全零 → 恰 0", weakMaxAbsCoef(goodCells) == 0.0);
    {
        auto cells = goodCells;
        const std::vector<float> one = {-2.5f};
        const auto packed = packFloats(one);
        std::memcpy(cells.data() + cellByte(1, 4, 2), packed.data(), 4);
        c.chk("rtgi-grid-weak: max|系数| 单点 −2.5 → 恰 2.5", weakMaxAbsCoef(cells) == 2.5,
            std::to_string(weakMaxAbsCoef(cells)));
    }

    // 判据 3：合成 hits（p0 两条、p1 两条且单条计数不同源）——三计数取**互不相同**的值。
    {
        const auto hits = packU32s({0, 1, 0, 3, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 5});
        const auto s = weakHitStats(hits, 2, 8);
        c.chk("rtgi-grid-weak: hits 三计数（total 4 / maxPerProbe 2 / 有命中探针 2）",
            s.total == 4 && s.maxPerProbe == 2 && s.probesWithHits == 2,
            std::to_string(s.total) + "/" + std::to_string(s.maxPerProbe) + "/"
                + std::to_string(s.probesWithHits));
        const auto zeroHits = packU32s(std::vector<uint32_t>(16, 0));
        const auto z = weakHitStats(zeroHits, 2, 8);
        c.chk("rtgi-grid-weak: 全 miss 的 hits → 三计数全 0（反向用例）",
            z.total == 0 && z.maxPerProbe == 0 && z.probesWithHits == 0);
    }

    // 判据 4：只填 l=0 → 比值**恰 0**（「高阶被丢」形态的阳性锚点）；c0=c1=1 → **恰 1**（闭式）。
    {
        auto cells = goodCells;
        const auto one = packFloats({1.0f});
        std::memcpy(cells.data() + cellByte(0, 0, 0), one.data(), 4);
        const auto onlyDc = weakDirectionRatio(cells);
        c.chk("rtgi-grid-weak: 只填 l=0 → ratio 恰 0（高阶被丢必红）",
            onlyDc.ratio == 0.0 && onlyDc.dcEnergy == 1.0, std::to_string(onlyDc.ratio));
        std::memcpy(cells.data() + cellByte(1, 2, 1), one.data(), 4);  // p1 的 l=2（属 l=1 组）g 通道
        const auto withL1 = weakDirectionRatio(cells);
        c.chk("rtgi-grid-weak: c0=c1=1 → 比值恰 1（闭式，平方和跨探针跨通道）",
            withL1.ratio == 1.0 && withL1.dcEnergy == 1.0, std::to_string(withL1.ratio));
        const auto none = weakDirectionRatio(goodCells);
        c.chk("rtgi-grid-weak: 全零 cells → dc 0 且比值按 0（无定义 = 红，不许跳过）",
            none.dcEnergy == 0.0 && none.ratio == 0.0);
    }

    // 原判据 5「通道区分度」的锚点已随判据一起撤下（glb 场景结构性无 factor 色 ⟹ 永不为真）；
    // 撤下的理由与"撤后无人覆盖颜色失效形态"的账 → tools/imgqa/data/judgments.lua + 债-169。

    // 读盘安全谓词 + 两条判决包装（红绿界本身承重：包装层是 stdout 上真正被读的那条判据）。
    {
        Baseline b;
        b.probesBytes = fx.probes;
        b.raysBytes = fx.rays;
        b.hitsBytes = fx.hits;
        b.cellsLow = goodCells;
        b.cellsHigh = goodCells;
        b.summary.probes = kWeakProbes;
        b.summary.raysLow = 2;
        b.summary.raysHigh = kWeakRaysHigh;
        c.chk("rtgi-grid-weak: 尺寸相符 → 字节可读（weakBytesUsable 真）", weakBytesUsable(b));
        auto bad = b;
        bad.hitsBytes.resize(b.hitsBytes.size() - 4);
        c.chk("rtgi-grid-weak: hits 截短 → 字节不可读（判据 2–4 走「未评」而非越界读）",
            !weakBytesUsable(bad));
        c.chk("rtgi-grid-weak: 全零 cells → 判据 2 包装红（债-167 案发态在 stdout 上必须可见）",
            !judgeWeakNonzero(b).ok);
        auto live = b;
        const auto one = packFloats({1.0f});
        // 两档都要非零（判据 2 是**两档各判**，上面全零那条红正是这么来的）。
        std::memcpy(live.cellsLow.data() + cellByte(0, 0, 0), one.data(), 4);
        std::memcpy(live.cellsHigh.data() + cellByte(0, 0, 0), one.data(), 4);
        c.chk("rtgi-grid-weak: 两档各一枚非零 → 判据 2 包装绿（正向配对）",
            judgeWeakNonzero(live).ok);
        b.summary.hitsHigh = 0;
        b.hitsBytes = packU32s({0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
        c.chk("rtgi-grid-weak: 文件有命中而回显 0 → 判据 3 包装红（两份声明不符 = 落盘坏）",
            !judgeWeakHits(b, 2).ok);
    }

    // `rtgi-motion`（运动态 RTGI 量具，`rtgi_motion_metric.cpp`）的纯度量层自检挂在本测试体内
    // （不占 cmdSelftest 的路由位——它已正好 120 代码行，先例 = `checkGiAbAll`）：rtgi 族路由到
    // 此为止，新仪器的断言跟着排在族尾，打印顺序 = 路由顺序这条不变。缝说明 → 其 TU 头注。
    checkRtgiMotionAll(c);
}

}  // namespace Knodax::imgqa
