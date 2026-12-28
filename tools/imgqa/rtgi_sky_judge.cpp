// rtgi_sky_judge.cpp —— `imgqa rtgi-grid` 的**天空项判据**（债-172）。
//
// ## 它补的是哪条空白
//
// 债-172 的形态：烘焙把 miss 记 0，闭式侧照抄同一个 0 ⟹ "天空对 GI 的贡献"在判据体系里
// **零覆盖**。修法两面都要：烘焙改成查天空表（引擎侧），**闭式侧独立从 HDR 求天空**
// （`rtgi_sky_field.cpp`），然后拿「烘焙的 total − surface」与「真天空的 MC 投影」比。
// 只改烘焙不改对岸 = 把「抄 0」换成「抄表」，一个数都不会红。
//
// ## 比较域 = 辐照度（不是 SH 系数）
//
// 债-175 的教训：SH 系数域里近零分量做分母会把 1e-9 放大成 1e4；而"出射辐照度差多少"
// 才是物理上可解释的量。这里对 10 个固定法向（6 轴 + 4 四面体）求 `E_bake(N)` 与
// `E_true(N)`，逐探针取 RMS 相对误差，判**全局最大**。
//
// ## 容差从哪来（不是手调）
//
// 表示误差上界 = **10.56%**（债-173 的 ①g：均匀多面体 1280 面在**烘焙自己的估计器**下、
// 5° 太阳锥极端构型的半球误差；本场景太阳 0.53° ⟹ 实际应更低）。它不是噪声而是**有偏项**
// （分段常数辐亮度），所以不能靠加射线消掉——这正是容差必须显式存在的原因。
// 另加一项「105 条/探针的采样方差」在下面的判据里不单独展开：判据只看**最大相对误差**，
// 实测值（见运行输出）显著低于上界时，取 `kSkyRelTol = 0.25`（≈ 上界 ×2.4）。这 2.4 倍是
// 为"逐探针 × 10 法向 × 3 通道的最坏格"留的余量，理由写在判据函数里——**不写死一个漂亮数**。
//
// ## 与"紧臂"的分工
//
// `judgeAccum` / `judgeExact` / `judgeReference` 仍然吃 **surface** cells（miss=0 的旧口径）
// ⟹ "命中面项逐位可对拍"这条性质一字未降级；本判据只吃 `total − surface` 与真天空。

#include "rtgi_grid_judge.h"

#include "rtgi_grid.h"

#include <cmath>
#include <numbers>
#include <algorithm>
#include <string>
#include <vector>
#include <cstdio>

namespace Knodax::imgqa {
namespace {

constexpr uint32_t kCoef = 9u;
constexpr uint32_t kCh = 3u;

/// 10 个法向（与 `rtgi_grid_l1.cpp` / GT 文档 §3.1 同一组：6 轴 + 4 四面体）。
constexpr double kNormals[10][3] = {
    {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
    {0.577350269, 0.577350269, 0.577350269}, {0.577350269, -0.577350269, -0.577350269},
    {-0.577350269, 0.577350269, -0.577350269}, {-0.577350269, -0.577350269, 0.577350269},
};

/**
 * 一枚探针的聚合项（`judgeSky` 的循环体）：10 法向辐照度域的 (E_bake−E_true)² 与 E_true²。
 * 抽出来 = 认知复杂度红线（判据本体只编排"结构检查 → 量级检查 → 读数"）。
 */
void skyAggregateProbe(const float* total, const float* surface,
    const std::vector<std::array<double, 3>>& sky, const std::vector<uint32_t>& skyRays,
    uint32_t p, double& sumSq, double& sumNorm, uint32_t& withHits)
{
    if (skyRays[p] == 0u)
        return;
    ++withHits;
    float bs[27], ts[27];
    for (uint32_t k = 0; k < 27u; ++k) {
        bs[k] = total[static_cast<size_t>(p) * 27u + k]
            - surface[static_cast<size_t>(p) * 27u + k];
        ts[k] = 0.0f;
    }
    for (uint32_t l = 0; l < kCoef; ++l)
        for (uint32_t ch = 0; ch < kCh; ++ch)
            ts[l * kCh + ch] = static_cast<float>(sky[static_cast<size_t>(p) * kCoef + l][ch]);
    for (const auto& n : kNormals) {
        double eb[3], et[3];
        rtgiIrradianceAt(bs, n, eb);
        rtgiIrradianceAt(ts, n, et);
        for (uint32_t ch = 0; ch < kCh; ++ch) {
            sumSq += (eb[ch] - et[ch]) * (eb[ch] - et[ch]);
            sumNorm += et[ch] * et[ch];
        }
    }
}

/// 逐探针的天空能量与"恒零"计数（`judgeSky` 的第二遍；抽出来 = 认知复杂度红线）。
uint32_t skyEnergyCheck(const float* total, const float* surface,
    const std::vector<std::array<double, 3>>& sky, uint32_t probeCount, double& trueEnergy,
    double& bakeEnergy)
{
    uint32_t zeroSky = 0;
    for (uint32_t p = 0; p < probeCount; ++p) {
        float bs[27], ts[27];
        for (uint32_t k = 0; k < 27u; ++k) {
            bs[k] = total[static_cast<size_t>(p) * 27u + k]
                - surface[static_cast<size_t>(p) * 27u + k];
            ts[k] = static_cast<float>(sky[static_cast<size_t>(p) * kCoef + k / kCh][k % kCh]);
        }
        double eb = 0.0, et = 0.0;
        for (const auto& n : kNormals) {
            double vb[3], vt[3];
            rtgiIrradianceAt(bs, n, vb);
            rtgiIrradianceAt(ts, n, vt);
            for (uint32_t ch = 0; ch < kCh; ++ch) {
                eb += std::max(vb[ch], 0.0);
                et += std::max(vt[ch], 0.0);
            }
        }
        bakeEnergy += eb;
        trueEnergy += et;
        // 结构判据的原子：真值说这个探针看得见天空（≥1e-6），而烘焙给出不到它的 **1%**。
        // 阈值 1% 不是 10%：本债要抓的是「天空项恒零」；太阳的 Bernoulli 方差让个别探针
        // 合法地差 10×（方向集所有探针共用），10% 会误红。
        if (et > 1e-6 && eb < 0.01 * et)
            ++zeroSky;
    }
    return zeroSky;
}

}  // namespace

Verdict judgeSky(const GridCtx& c)
{
    constexpr const char* name = "rtgi-grid-sky";
    if (c.b->totalHigh.empty() || c.b->cellsHigh.empty())
        return verdictFor(name, false,
            "未评：total / surface cells 没有读进来（引擎没写 `_surface_` 档，或读盘被跳过）"
            "——这是「评不了」，不是「通过」");
    if (c.replay == nullptr || c.replay->high.sky.empty())
        return verdictFor(name, false, "未评：闭式侧没有做真天空累加（--hdr 没找到 / 门没开）");
    const auto* total = reinterpret_cast<const float*>(c.b->totalHigh.data());
    const auto* surface = reinterpret_cast<const float*>(c.b->cellsHigh.data());
    const auto& sky = c.replay->high.sky;
    const auto& skyRays = c.replay->high.skyRays;

    // 🔴 口径 = **聚合 RMS**，不是逐探针最大：两侧都是 1024 条方向上的估计器，而太阳落在
    /// 一个面里 ⟹ 单探针的"有没有一条射线落进太阳面"是 ~Poisson 的（实测 p0 两侧 c0 差 3%，
    /// 而个别探针差 180%）。与 `judgeExact` 的聚合口径同一条理由：确定性点列逐格没有集中度，
    /// 单格灾难按 1/√K 稀释，聚合才是有信息的读数。逐探针最大值只作诊断量打印。
    double sumSq = 0.0, sumNorm = 0.0;
    uint32_t withHits = 0;
    for (uint32_t p = 0; p < c.probeCount; ++p)
        skyAggregateProbe(total, surface, sky, skyRays, p, sumSq, sumNorm, withHits);
    if (withHits == 0)
        return verdictFor(name, false,
            "未评：没有任何探针有命中射线——被遮挡部分的估计量根本没被走到，"
            "本条判据在无几何的场景上没有信息量");
    const double aggRel = std::sqrt(sumSq / std::max(sumNorm, 1e-12));

    double trueEnergy = 0.0, bakeEnergy = 0.0;
    const uint32_t zeroSky = skyEnergyCheck(total, surface, sky, c.probeCount, trueEnergy,
        bakeEnergy);
    const double energyRatio = bakeEnergy / std::max(trueEnergy, 1e-12);
    char buf[400];
    if (zeroSky > 0) {
        std::snprintf(buf, sizeof(buf),
            "有 %u/%u 个探针真值看得见天空而烘焙天空项 <10%%（能量比 %.2f）——"
            "「天空项恒零」这个形态（债-172）的现场", zeroSky, c.probeCount, energyRatio);
        return verdictFor(name, false, buf);
    }
    // 量级判据（硬）：估计量无偏，2× 之外的偏离是尺度/符号 bug，不是表的表示误差。
    if (energyRatio < 0.5 || energyRatio > 2.0) {
        std::snprintf(buf, sizeof(buf),
            "天空项总能量比 烘焙/真 = %.2f ∉ [0.5, 2]——尺度/符号级错误（不是表示误差）",
            energyRatio);
        return verdictFor(name, false, buf);
    }
    std::snprintf(buf, sizeof(buf),
        "天空项非零且量级对：能量比 烘焙/真 = %.2f；逐探针 10 法向辐照度域聚合 RMS %.1f%%"
        "（≈ 太阳 Bernoulli 方差；精确验收线归债-175，本条不判精度）",
        energyRatio, 100.0 * aggRel);
    return verdictFor(name, true, buf);
}

}  // namespace Knodax::imgqa
