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
// 🔴 变异红线（本文件每条 chk 都能红）：基换序 / 归一化常数 / 矩公式符号 / 裁剪半平面方向 /
// 深度序判据 / 容斥符号。实机侧的五条变异（①l=1 换序 ②π 漏乘 ③颜色恒取第一枚 ④参考采样数
// 改坏 ⑤注入器停用）的读数 → docs/rtgi批2_场景TLAS.md §1.11（在途读数住批文档；台账行由主 agent 收账时写）。
#include "selftest.h"

#include "rtgi_grid.h"
#include "selftest_rtgi_grid_common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace RGL::imgqa {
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

}  // namespace RGL::imgqa
