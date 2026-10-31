// rtgi_grid_l1.cpp —— `rtgi-grid` 的 **L1 辐照度域读数**（刀 6-E；report-only）。
//
// 缝按**判据的用途**切：`rtgi_grid_judge.cpp` 回答"这次烘焙/GT 的数值对不对"（PASS/FAIL）；
// 本 TU 回答"GT 与实时 GI 在**出射漫反射辐照度**上差多少"（只报不判——实时侧当前 miss 记 0，
// 阈值要等天空修复后才定得住，见 docs/rtgi_gt_参考路径追踪.md §3 L1 与 §6f）。
//
// ## 三个口径（缺一不可）
//  · `实时GI(bake) vs GT_total` = 真读数（实时侧当前缺天空 ⟹ 这条会大）。
//  · `实时GI vs GT_面项` = **阳性对照**：两者同一模型/同一批方向，应当 ≈0；它不为 0 说明
//    读数在测别的东西（网格/颜色表/通道错位），不是"实时侧有误差"。
//  · `天空份额 = |GT_total − GT_面| / GT_total` = 这条读数的归因（大误差里天空占多少）。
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

void rtgiIrradianceAt(const float cell[27], const double n[3], double out[3])
{
    out[0] = out[1] = out[2] = 0.0;
    for (int l = 0; l < 9; ++l) {
        // 余弦卷积是**逐带对角**的：l0 乘 π、l1 乘 2π/3、l2 乘 π/4（与 irradianceSH 同一条）。
        const double k = l == 0 ? std::numbers::pi_v<double>
            : (l <= 3 ? 2.0 * std::numbers::pi_v<double> / 3.0
                      : std::numbers::pi_v<double> / 4.0);
        const double y = rtgiSh9Basis(l, n);
        for (int ch = 0; ch < 3; ++ch)
            out[ch] += k * static_cast<double>(cell[static_cast<size_t>(l) * 3u
                + static_cast<size_t>(ch)]) * y;
    }
}

namespace {

/// 10 个固定法向（6 轴 + 4 四面体斜向；单位向量，构造时归一化）。
struct L1Normals {
    double n[10][3] = {};
    L1Normals()
    {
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
    }
};

/// 相对误差的分母地板（辐照度是物理量、恒非负；地板只挡"某通道恰好为 0"的除零）。
constexpr double kL1Floor = 1e-6;

}  // namespace

void reportGtL1(const GridCtx& c)
{
    const float* rt = reinterpret_cast<const float*>(c.b->cellsHigh.data());
    const float* gt = reinterpret_cast<const float*>(c.b->gtTotalBytes.data());
    const float* sf = reinterpret_cast<const float*>(c.b->gtBounceBytes.data());
    if (c.b->gtTotalBytes.empty() || c.b->gtBounceBytes.empty()) {
        std::printf("rtgi-grid L1：GT 总传输/命中面产物缺失（rtgi.reference 没开？）——本读数跳过\n");
        return;
    }
    const L1Normals normals;
    double rmsErr[10] = {};
    double maxErr = 0.0;
    double sumSurf = 0.0, sumSky = 0.0;
    size_t cells = 0;
    for (uint32_t p = 0; p < c.probeCount; ++p) {
        for (int j = 0; j < 10; ++j) {
            double eR[3], eG[3], eS[3];
            rtgiIrradianceAt(rt + static_cast<size_t>(p) * 27u, normals.n[j], eR);
            rtgiIrradianceAt(gt + static_cast<size_t>(p) * 27u, normals.n[j], eG);
            rtgiIrradianceAt(sf + static_cast<size_t>(p) * 27u, normals.n[j], eS);
            for (int ch = 0; ch < 3; ++ch) {
                const double denom = std::max(std::abs(eG[ch]), kL1Floor);
                const double rel = std::abs(eR[ch] - eG[ch]) / denom;
                rmsErr[j] += rel * rel;
                maxErr = std::max(maxErr, rel);
                // 阳性对照 / 天空份额（同一条分母口径：物理量恒非负，地板只挡零）
                const double dS = std::max(std::abs(eS[ch]), kL1Floor);
                sumSurf += std::pow(std::abs(eR[ch] - eS[ch]) / dS, 2);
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
    std::printf("  实时GI vs GT 命中面（阳性对照，应≈0）：RMS=%.4f%%\n",
        100.0 * std::sqrt(sumSurf / n));
    std::printf("  天空份额（|GT总−GT面|/GT总）：RMS=%.4f%%\n", 100.0 * std::sqrt(sumSky / n));
    // GT 自己的天空求积误差（无遮挡臂 vs 解析积分）——L1 阈值的**下界**。两侧同一套法向/卷积，
    // 差值只剩 1024 条方向的求积误差（无遮挡自证已证明 GPU/CPU 同表 1e-7）。
    {
        const float* unocc = reinterpret_cast<const float*>(c.b->gtUnoccBytes.data());
        const float* analytic = reinterpret_cast<const float*>(c.b->gtAnalyticBytes.data());
        double sumQ = 0.0;
        double maxQ = 0.0;
        size_t q = 0;
        for (int j = 0; j < 10; ++j) {
            double eU[3], eA[3];
            rtgiIrradianceAt(unocc, normals.n[j], eU);   // 全探针相同，取第 0 枚
            rtgiIrradianceAt(analytic, normals.n[j], eA);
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
    std::printf("  逐法向 RMS（±x ±y ±z / 四面体）：");
    for (int j = 0; j < 10; ++j)
        std::printf("%.2f%%%s", 100.0 * std::sqrt(rmsErr[j] / (n / 10.0)),
            j == 9 ? "\n" : " ");
    std::fflush(stdout);
}

}  // namespace RGL::imgqa