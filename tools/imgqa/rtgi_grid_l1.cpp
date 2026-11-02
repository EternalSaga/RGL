// rtgi_grid_l1.cpp —— `rtgi-grid` 的 **L1 辐照度域读数**（刀 6-E/F；report-only）。
//
// 缝按**判据的用途**切：`rtgi_grid_judge.cpp` 回答"这次烘焙/GT 的数值对不对"（PASS/FAIL）；
// 本 TU 回答"GT 与实时 GI / 实时 IBL 在**出射漫反射辐照度**上差多少"（只报不判——实时侧当前
// miss 记 0，阈值要等天空修复后才定得住，见 docs/rtgi_gt_参考路径追踪.md §3 L1 与 §6f）。
//
// ## 口径（缺一不可）
//  · `实时GI(bake) vs GT_total` = 真读数（实时侧当前缺天空 ⟹ 这条会大）。
//  · `烘焙面项 vs GT_面项` = **阳性对照**：同一模型/同一批方向，应当 ≈0。
//    🔴 必须用 **surface 档**（`cellsHigh`，只含命中面），不能用 total：债-172 之后 total
//    含天空，拿它比 GT 面项会把天空整项读成"实时侧全错"（实测 305084%）。
//  · `天空份额` = 大误差里天空占多少（归因）。
//  · `GT 天空求积误差` = 无遮挡臂 vs 解析（L1 阈值下界）。
//  · `IBL 空间残差` = 全局天空 SH（渲染器 `irradianceSH` 吃的同一份 `projectRadianceSH9`）
//    拟合**最优三带增益**（`sh_band_gain` 的全部自由度）后的残差——这是"全局旋钮救不了"的
//    定量回答，也是 `gt_sky_fraction.png` 的数字版。
//
// ## 为什么在辐照度域、10 个固定法向（docs §3 L1）
// 系数域会夸大高阶误差、改变排名（§5i：同一候选 46.87% → 13.31%）。辐照度域是物理量；
// 10 个法向 = 6 轴 + 4 四面体斜向，覆盖各向异性。卷积公式与 `scene.slang::irradianceSH`
// 逐式相同（工具侧 double 独立实现，从 π 推导）。

#include "rtgi_grid.h"
#include "rtgi_grid_judge.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <numeric>

namespace RGL::imgqa {

/// 10 个固定法向的类型（唯一取值出处 = `rtgiL1Normals()`）。
using Normals10 = std::array<std::array<double, 3>, 10>;

namespace {

/// 相对误差的分母地板（辐照度是物理量、恒非负；地板只挡"某通道恰好为 0"的除零）。
constexpr double kL1Floor = 1e-6;

/// SH 系数下标 → 带号（0 = l0、1 = l1、2 = l2）。
int bandOf(int l) { return l == 0 ? 0 : (l <= 3 ? 1 : 2); }

/// 带号 → 余弦卷积因子（l0 乘 π、l1 乘 2π/3、l2 乘 π/4；与 irradianceSH 同一条）。
double bandFactor(int b)
{
    return b == 0 ? std::numbers::pi_v<double>
        : (b == 1 ? 2.0 * std::numbers::pi_v<double> / 3.0 : std::numbers::pi_v<double> / 4.0);
}

/// 三带辐照度贡献（l0/l1/l2 分开累加；输出按 [带][通道]）。唯一实现 = 公开的
/// `rtgiIrradianceBands`（`gi-gt` 的 per-band 读数共用同一份带因子，不抄第二份）。
void irradianceBands(const float cell[27], const double n[3], double band[3][3])
{
    rtgiIrradianceBands(cell, n, band);
}

/// 三带增益最小二乘的累加器（A = Σb⊗b、B = Σb·t、rawSq = Σ(Σb − t)²、targetSq = Σt²）。
struct FitAcc {
    double A[3][3] = {};
    double B[3] = {};
    double rawSq = 0.0;
    double targetSq = 0.0;
    size_t n = 0;
};

void accumulateFit(FitAcc& acc, std::span<const std::array<double, 3>> band,
    std::span<const double> target)
{
    for (size_t i = 0; i < band.size(); ++i) {
        const auto& b = band[i];
        const double t = target[i];
        const double pred = b[0] + b[1] + b[2];
        acc.rawSq += (pred - t) * (pred - t);
        acc.targetSq += t * t;
        for (int r = 0; r < 3; ++r) {
            acc.B[r] += b[r] * t;
            for (int c = 0; c < 3; ++c)
                acc.A[r][c] += b[r] * b[c];
        }
    }
    acc.n = band.size();
}

double det3(const double m[3][3])
{
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
        - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
        + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

/// 解 3×3（Cramer）；退化返回 false。
bool solve3(const double A[3][3], const double B[3], double g[3])
{
    const double d = det3(A);
    if (std::abs(d) < 1e-12)
        return false;
    for (int col = 0; col < 3; ++col) {
        double M[3][3];
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                M[r][c] = (c == col) ? B[r] : A[r][c];
        g[col] = det3(M) / d;
    }
    return true;
}

double fitResidual(std::span<const std::array<double, 3>> band,
    std::span<const double> target, const double g[3])
{
    double sq = 0.0;
    for (size_t i = 0; i < band.size(); ++i) {
        const auto& b = band[i];
        const double pred = g[0] * b[0] + g[1] * b[1] + g[2] * b[2];
        sq += (pred - target[i]) * (pred - target[i]);
    }
    return sq;
}

/// GT 自己的天空求积误差（无遮挡 vs 解析）——L1 阈值下界。
void reportQuadrature(const Baseline& b, const Normals10& normals)
{
    const float* unocc = reinterpret_cast<const float*>(b.gtUnoccBytes.data());
    const float* analytic = reinterpret_cast<const float*>(b.gtAnalyticBytes.data());
    double sumQ = 0.0;
    double maxQ = 0.0;
    size_t q = 0;
    for (int j = 0; j < 10; ++j) {
        double eU[3], eA[3];
        rtgiIrradianceAt(unocc, normals[j].data(), eU);  // 全探针相同，取第 0 枚
        rtgiIrradianceAt(analytic, normals[j].data(), eA);
        for (int ch = 0; ch < 3; ++ch) {
            const double denom = std::max(std::abs(eA[ch]), kL1Floor);
            const double rel = std::abs(eU[ch] - eA[ch]) / denom;
            sumQ += rel * rel;
            maxQ = std::max(maxQ, rel);
            ++q;
        }
    }
    std::printf("  GT 天空求积误差（无遮挡 vs 解析，辐照度域）：RMS=%.4f%% max=%.4f%% "
                "（L1 阈值下界）\n", 100.0 * std::sqrt(sumQ / static_cast<double>(q)),
        100.0 * maxQ);
}

/// IBL 空间残差：全局天空 SH（渲染器的漫反射 IBL）vs GT 含遮挡天空，拟合最优三带增益后的残差。
void reportIbl(const Baseline& b, const Normals10& normals, uint32_t probeCount)
{
    const float* sky = reinterpret_cast<const float*>(b.gtSkyCellsBytes.data());
    const float* analytic = reinterpret_cast<const float*>(b.gtAnalyticBytes.data());
    std::vector<std::array<double, 3>> band;
    std::vector<double> target;
    band.reserve(static_cast<size_t>(probeCount) * 30u);
    target.reserve(static_cast<size_t>(probeCount) * 30u);
    for (uint32_t p = 0; p < probeCount; ++p) {
        for (int j = 0; j < 10; ++j) {
            double eS[3], B[3][3];
            rtgiIrradianceAt(sky + static_cast<size_t>(p) * 27u, normals[j].data(), eS);
            irradianceBands(analytic, normals[j].data(), B);
            for (int ch = 0; ch < 3; ++ch) {
                band.push_back({B[0][ch], B[1][ch], B[2][ch]});
                target.push_back(eS[ch]);
            }
        }
    }
    const RtgiBandFit fit = rtgiFitBandGain(band, target);
    std::printf("  IBL（全局 sky SH vs GT 含遮挡天空）：原始 RMS=%.4f%%；最优 "
                "sh_band_gain=(%.4f, %.4f, %.4f) 后 RMS=%.4f%%（**空间残差**，全局旋钮消不掉）\n",
        100.0 * fit.rawRms, fit.gain[0], fit.gain[1], fit.gain[2], 100.0 * fit.bestRms);
}

}  // namespace

std::array<std::array<double, 3>, 10> rtgiL1Normals()
{
    std::array<std::array<double, 3>, 10> n{};
    const double axes[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1},
        {0, 0, -1}};
    for (int i = 0; i < 6; ++i)
        for (int k = 0; k < 3; ++k)
            n[i][k] = axes[i][k];
    const double tet[4][3] = {{1, 1, 1}, {1, -1, -1}, {-1, 1, -1}, {-1, -1, 1}};
    const double s = 1.0 / std::sqrt(3.0);
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 3; ++k)
            n[6 + i][k] = tet[i][k] * s;
    return n;
}

void rtgiIrradianceBands(const float cell[27], const double n[3], double band[3][3])
{
    for (int b = 0; b < 3; ++b)
        for (int ch = 0; ch < 3; ++ch)
            band[b][ch] = 0.0;
    for (int l = 0; l < 9; ++l) {
        const int b = bandOf(l);
        const double k = bandFactor(b);
        const double y = rtgiSh9Basis(l, n);
        for (int ch = 0; ch < 3; ++ch)
            band[b][ch] += k * static_cast<double>(cell[static_cast<size_t>(l) * 3u
                + static_cast<size_t>(ch)]) * y;
    }
}

void rtgiIrradianceAt(const float cell[27], const double n[3], double out[3])
{
    out[0] = out[1] = out[2] = 0.0;
    for (int l = 0; l < 9; ++l) {
        const double k = bandFactor(bandOf(l));
        const double y = rtgiSh9Basis(l, n);
        for (int ch = 0; ch < 3; ++ch)
            out[ch] += k * static_cast<double>(cell[static_cast<size_t>(l) * 3u
                + static_cast<size_t>(ch)]) * y;
    }
}

RtgiBandFit rtgiFitBandGain(std::span<const std::array<double, 3>> band,
    std::span<const double> target)
{
    RtgiBandFit out;
    if (band.empty() || band.size() != target.size())
        return out;
    FitAcc acc;
    accumulateFit(acc, band, target);
    // 🔴 归一化用**目标 RMS**（全局尺度），不是逐样本相对：天空辐照度在朝下法向上接近 0，
    // 逐样本相对会把 1e-3 量级的绝对差放大成上万个百分比（实测 8822%）。全局尺度才是
    // "这片天空的辐照度量级"；与 L1 的逐格口径分开，两者不混。
    const double norm = std::max(std::sqrt(acc.targetSq / static_cast<double>(acc.n)), kL1Floor);
    out.samples = acc.n;
    out.rawRms = std::sqrt(acc.rawSq / static_cast<double>(acc.n)) / norm;
    double g[3] = {1.0, 1.0, 1.0};
    if (solve3(acc.A, acc.B, g)) {
        out.gain[0] = g[0];
        out.gain[1] = g[1];
        out.gain[2] = g[2];
    }
    out.bestRms = std::sqrt(fitResidual(band, target, g) / static_cast<double>(acc.n)) / norm;
    return out;
}

void reportGtL1(const GridCtx& c)
{
    if (c.b->gtTotalBytes.empty() || c.b->gtBounceBytes.empty()) {
        std::printf("rtgi-grid L1：GT 总传输/命中面产物缺失（rtgi.reference 没开？）——本读数跳过\n");
        return;
    }
    // 债-172：L1 比的是**交付形态**（命中面 + 天空）vs GT 总传输；surface 档没有天空，
    // 拿它比会把天空份额读成"实时侧全错"。
    const float* rt = reinterpret_cast<const float*>(
        c.b->totalHigh.empty() ? c.b->cellsHigh.data() : c.b->totalHigh.data());
    const float* gt = reinterpret_cast<const float*>(c.b->gtTotalBytes.data());
    // 阳性对照的同口径一侧：烘焙 **surface**（只含命中面），不是 total。
    const float* rtSurf = reinterpret_cast<const float*>(c.b->cellsHigh.data());
    const float* sf = reinterpret_cast<const float*>(c.b->gtBounceBytes.data());
    const Normals10 normals = rtgiL1Normals();
    double rmsErr[10] = {};
    double maxErr = 0.0;
    double sumSurf = 0.0, sumSky = 0.0;
    size_t cells = 0;
    for (uint32_t p = 0; p < c.probeCount; ++p) {
        for (int j = 0; j < 10; ++j) {
            double eR[3], eG[3], eS[3], eF[3];
            rtgiIrradianceAt(rt + static_cast<size_t>(p) * 27u, normals[j].data(), eR);
            rtgiIrradianceAt(gt + static_cast<size_t>(p) * 27u, normals[j].data(), eG);
            rtgiIrradianceAt(sf + static_cast<size_t>(p) * 27u, normals[j].data(), eS);
            rtgiIrradianceAt(rtSurf + static_cast<size_t>(p) * 27u, normals[j].data(), eF);
            for (int ch = 0; ch < 3; ++ch) {
                const double denom = std::max(std::abs(eG[ch]), kL1Floor);
                const double rel = std::abs(eR[ch] - eG[ch]) / denom;
                rmsErr[j] += rel * rel;
                maxErr = std::max(maxErr, rel);
                const double dS = std::max(std::abs(eS[ch]), kL1Floor);
                sumSurf += std::pow(std::abs(eF[ch] - eS[ch]) / dS, 2);
                sumSky += std::pow(std::abs(eG[ch] - eS[ch]) / denom, 2);
                ++cells;
            }
        }
    }
    const double n = static_cast<double>(std::max<size_t>(cells, 1));
    std::printf("rtgi-grid L1（report-only，辐照度域，10 法向）：\n");
    std::printf("  实时GI(bake) vs GT 总传输：RMS=%.4f%% max=%.4f%%\n",
        100.0 * std::sqrt(std::accumulate(std::begin(rmsErr), std::end(rmsErr), 0.0) / n),
        100.0 * maxErr);
    std::printf("  烘焙面项 vs GT 命中面（阳性对照，应≈0）：RMS=%.4f%%\n",
        100.0 * std::sqrt(sumSurf / n));
    std::printf("  天空份额（|GT总−GT面|/GT总）：RMS=%.4f%%\n", 100.0 * std::sqrt(sumSky / n));
    reportQuadrature(*c.b, normals);
    reportIbl(*c.b, normals, c.probeCount);
    std::printf("  逐法向 RMS（±x ±y ±z / 四面体）：");
    for (int j = 0; j < 10; ++j) {
        const double per = n / 10.0;
        std::printf("%.2f%%%s", 100.0 * std::sqrt(rmsErr[j] / per), j == 9 ? "\n" : " ");
    }
    std::fflush(stdout);
}

}  // namespace RGL::imgqa