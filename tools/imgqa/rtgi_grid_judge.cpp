// rtgi_grid_judge.cpp —— `rtgi-grid` 的**判据比较层**（RTGI 批 2 刀 5）。
//
// 缝与"为什么这是一条缝"见 `rtgi_grid_judge.h` 头注释。本文件只做一件事：把已经算好的四套数
// 比成 Verdict（容差怎么来、归因点到哪一格）。**不**起引擎、**不**读盘、**不**落台账。
//
// 🔴 各条的容差口径同时写在两处：本文件的实现 + `tools/imgqa/data/judgments.lua` 的契约表
//    （`imgqa check` 打印的那份凭据）。改一边不改另一边 = 凭据变假，本批已因此重查过一次。
#include "rtgi_grid_judge.h"

#include "rtgi_grid.h"

#include <algorithm>
#include <cmath>
#include <cstring>  // memcpy（UV 记录逐字段解码）
#include <numbers>

namespace Knodax::imgqa {
namespace {

/// 逐格**统计界**的系数（主 agent 裁决：聚合 RMS 会把单格灾难稀释掉，必须再有一张逐格网）。
///
/// 🔴 量纲（这里容易错，逐字写清）：`replay.high.sigma[idx]` 存的是**逐样本贡献**
/// `f_i = (4π/N)·Y_l(ω_i)·L_c(hit_i)` 的无偏样本 σ（见 rtgi_grid_replay.cpp::accumulateRay），
/// 而 cell = Σf_i。独立样本下 Var(cell) = N·Var(f) ⟹ **σ̂_cell = √N · sigma[idx]**。
/// 等价于主 agent 记号里的 `4π·s_w/√N`（`s_w` = 未缩放样本 σ）——**4π 已经在 f_i 里**，
/// 再乘一次就把界放大约 12.6 倍（第一版按 `k·s/√N` 直接实现就踩了这个，实测比值掉到
/// 0.0004 量级、形同不判）。
///
/// k = 6：单侧 6σ 在 3072 格上的独立样本期望越界 ≈ 3072·1e-9 ≈ 3e-6 格。取 6 而不是 5
/// 是因为这张网**只准抓灾难**（主 agent 原话），而低差异点列的 σ̂ 相对独立样本是**偏保守**
/// 的一侧（实测偏差 ≪ σ̂），所以这里宁可宽——真正的紧网是 accum 的零松弛 float32 界。
constexpr double kGridCellBoundK = 6.0;

/// 逐格统计界 = k·σ̂_cell + 缝隙带偏置 + 不可判区间宽度 + 明示余量。
/// 后三项与聚合层**同源**（不是新加的松弛）：它们是"精确侧与重放侧本来就该差这么多"的
/// 模型误差，与采样噪声相加而不是相乘。
inline double gridCellBound(double sigmaCell, double bias, double ambBound, double exact)
{
    return kGridCellBoundK * sigmaCell + bias + ambBound + 1e-4 * std::abs(exact) + 1e-5;
}

/// 缝隙带偏置项（重放/参考吃理想球、精确侧吃网格）：Σ_球 (G/r)·vis0·max|Y_l|。
/// 无球实例 = 0（两侧同几何，无偏置）。
void gapBandBias(const std::vector<RtgiInstanceGeom>& geom, const RtgiExactProbe& exact,
    double perCoef[9])
{
    for (int l = 0; l < 9; ++l)
        perCoef[l] = 0.0;
    for (const auto& g : geom) {
        if (!g.inst->shape.sphere)
            continue;
        const double rel = g.gap / (g.inst->shape.radius * g.inst->scale);
        const double vis = exact.vis0[g.inst->slot];
        for (int l = 0; l < 9; ++l)
            perCoef[l] += rel * vis * rtgiSh9MaxAbs(l);
    }
}

}  // namespace

// ── 正半判据（每条一个函数：红了直接知道是哪一层）────────────────────────────

/// 正半 1：逐射线追交对拍（GPU 命中必须落在解析候选集里；缝隙带豁免）。
Verdict judgeHits(const GridCtx& c)
{
    uint64_t bad = 0, tie = 0, uncertain = 0;
    std::string list;
    for (uint32_t p = 0; p < c.probeCount; ++p) {
        bad += c.replay->high.badHit[p];
        tie += c.replay->high.orderTie[p];
        uncertain += c.replay->high.uncertain[p];
        if (c.replay->high.badHit[p] > 0u && list.size() < 300)
            list += " p" + std::to_string(p) + "×" + std::to_string(c.replay->high.badHit[p]);
    }
    return verdictFor("rtgi-grid-hit", bad == 0, "GPU 命中 ∉ 解析候选集的射线 "
        + std::to_string(bad) + " 条（" + (list.empty() ? "无" : list) + "）；缝隙带豁免 "
        + std::to_string(uncertain) + " 条；并列信息位 " + std::to_string(tie) + " 条");
}

/// 正半 2：紧累加（GPU cell vs 同命中重放，两档各判）。抓加权/归约/归一化/存储。
/// `run` 出参给非平凡性判据取"参与格数 / 最大比值"两个读数（同一个算子，不另算一遍）。
Verdict judgeAccum(const GridCtx& c, CellRun& run)
{
    const float* low = reinterpret_cast<const float*>(c.b->cellsLow.data());
    const float* high = reinterpret_cast<const float*>(c.b->cellsHigh.data());
    for (uint32_t p = 0; p < c.probeCount; ++p) {
        const size_t f = static_cast<size_t>(p) * kGridCellFloats;
        const size_t g = static_cast<size_t>(p) * kGridCoefCount;
        const auto vA = rtgiGridCompareProbe(low + f, c.replay->low.fromGpu.data() + g,
            c.raysLow, c.maxRadiance);
        run.add(vA.deviation, vA.tol, p, vA.coeff);
        const auto vB = rtgiGridCompareProbe(high + f, c.replay->high.fromGpu.data() + g,
            c.raysHigh, c.maxRadiance);
        run.add(vB.deviation, vB.tol, p, vB.coeff);
    }
    return verdictFor("rtgi-grid-accum", run.perCellOk(),
        "紧累加（GPU cell vs 同命中重放）红 " + std::to_string(run.overCount) + "/"
            + std::to_string(run.cells) + " 格；最大 偏差/容差 "
            + std::to_string(run.maxRatio) + " @p" + std::to_string(run.maxProbe) + " c"
            + std::to_string(run.maxCoef)
            + (run.firstRed.empty() ? "" : " 首红:" + run.firstRed));
}

/// 正半：GT 天空项的独立可见性（刀 6-C）。两侧吃**同一张采样表**（方向 + contrib），所以
/// 求积噪声在差里相消；剩下的只有"解析追交判可见性 vs GPU TLAS"和 float 累加。
Verdict judgeGtSky(const GridCtx& c)
{
    const Baseline& b = *c.b;
    const double rays = static_cast<double>(b.gtSamples.size());
    double maxY = 0.0;
    for (int l = 0; l < 9; ++l)
        maxY = std::max(maxY, rtgiSh9MaxAbs(l));
    double sumAbs = 0.0;
    for (const auto& s : b.gtSamples)
        sumAbs += std::max({std::abs(s.contrib[0]), std::abs(s.contrib[1]),
            std::abs(s.contrib[2])});
    // float32 串行累加的误差模型（与 rtgiGridTightTol 同形，但天空项的估计量没有 4π 因子）：
    // (R−1)·u·Σ|x_i|，×4 覆盖逐条 Y 求值。x_i = contrib·Y ⟹ Σ|x_i| ≤ sumAbs·maxY。
    const double tight = rays * kGridU32 * sumAbs * maxY * 4.0;
    const float* cells = reinterpret_cast<const float*>(b.gtSkyCellsBytes.data());
    CellRun run;
    uint64_t gapTotal = 0;
    for (uint32_t p = 0; p < c.probeCount; ++p) {
        const size_t o = static_cast<size_t>(p) * 12u;
        const double pos[3] = {gridF32at(b.gtProbesBytes, o), gridF32at(b.gtProbesBytes, o + 4),
            gridF32at(b.gtProbesBytes, o + 8)};
        const RtgiGtSkyRef ref =
            rtgiGridGtSkyReference(pos, b.gtSamples, *c.geom, c.facts->tMax);
        gapTotal += ref.gapSamples;
        for (int l = 0; l < 9; ++l)
            for (int ch = 0; ch < 3; ++ch) {
                const double gpu = static_cast<double>(cells[static_cast<size_t>(p) * 27u
                    + static_cast<size_t>(l) * 3u + static_cast<size_t>(ch)]);
                const double dev = std::abs(gpu - ref.c[l][ch]);
                const double tol = tight + ref.gapBound[l][ch];
                run.add(dev, tol, p, l, " ch" + std::to_string(ch));
            }
    }
    const bool ok = run.perCellOk();
    return verdictFor("rtgi-grid-gt-sky-visibility", ok,
        "GT 天空项 vs 独立可见性（同一张采样表）红 " + std::to_string(run.overCount) + "/"
            + std::to_string(run.cells) + " 格；最大 偏差/容差 " + std::to_string(run.maxRatio)
            + " @p" + std::to_string(run.maxProbe) + " c" + std::to_string(run.maxCoef)
            + "（缝隙带样本 " + std::to_string(gapTotal) + "，紧容差 " + std::to_string(tight)
            + "）" + (run.firstRed.empty() ? "" : " 首红:" + run.firstRed));
}

/// 正半 3：l=0/l=1 精确闭式（统计容差）。出参 `sumSq*` = 单调性要用的两档偏差平方和。
/// `cellRun` = 同一批格上的**逐格统计界**网（聚合 RMS 抓系统性偏置、它抓单格灾难，成对）。
Verdict judgeExact(const GridCtx& c, uint64_t ambiguous,
    double sumSqLow[3], double sumSqHigh[3], CellRun& cellRun)
{
    CellRun run;
    for (int ch = 0; ch < 3; ++ch)
        sumSqLow[ch] = sumSqHigh[ch] = 0.0;
    const float* cellA = reinterpret_cast<const float*>(c.b->cellsLow.data());
    const float* cellB = reinterpret_cast<const float*>(c.b->cellsHigh.data());
    double bias[9];
    for (uint32_t p = 0; p < c.probeCount; ++p) {
        gapBandBias(*c.geom, (*c.exact)[p], bias);
        for (uint32_t l = 0; l < 4; ++l)
            for (int ch = 0; ch < 3; ++ch) {
                // 🔴 采样误差**不**按 5σ̂/√R 计（那是独立样本的口径）。烘焙吃的是 golden
                // 序列 = 确定性低差异点列，样本之间不独立 ⟹ σ̂/√R **系统性低估**真实误差
                // （实机首跑：按 5σ̂/√R 红 735/3072 格，偏差 0.008 而 5σ̂/√R 只有 0.003，而
                // 同一格的 GPU 与重放逐位相符 ⟹ 错的是容差模型，不是几何）。改按点列**自己
                // 的两层嵌套估计之差** Δ = |S_4R − S_R|：一致估计下细层残差 ≲ Δ，×3 覆盖非
                // 单调。它由 rtgi-grid-mono 独立钉住（Δ 随射线数下降）⟹ 不是"放宽到绿为止"，
                // 是换一条能推、且被另一条判据看着的口径。
                // bias = 缝隙带（重放吃理想球、精确吃网格）；ambBound = 深度序不可判的区间
                // 宽度（它让判据**变宽**而不是失效）；末两项 = 明示余量（double 矩计算的
                // 数值底），不是推导量。
                const size_t k = static_cast<size_t>(p) * 9 + l;
                const double sampler = std::abs(c.replay->high.replay[k][ch]
                    - c.replay->low.replay[k][ch]);
                const double tol = 3.0 * sampler + bias[l] + (*c.exact)[p].ambBound[l]
                    + 1e-4 * std::abs((*c.exact)[p].c[l][ch]) + 1e-5;
                const double dev = std::abs(
                    c.replay->high.replay[static_cast<size_t>(p) * 9 + l][ch]
                    - (*c.exact)[p].c[l][ch]);
                run.add(dev, tol, p, static_cast<int>(l),
                    " 重放" + std::to_string(c.replay->high.replay[static_cast<size_t>(p) * 9 + l][ch])
                        + " 精确" + std::to_string((*c.exact)[p].c[l][ch])
                        + " GPU" + std::to_string(cellB[static_cast<size_t>(p) * kGridCellFloats
                                          + l * 3 + ch]));
                // 逐格统计界（同一格、另一条口径；见 gridCellBound 的量纲注释）。
                cellRun.add(dev, gridCellBound(std::sqrt(static_cast<double>(c.raysHigh))
                        * c.replay->high.sigma[k * 3 + ch],
                        bias[l], (*c.exact)[p].ambBound[l], (*c.exact)[p].c[l][ch]),
                    p, static_cast<int>(l),
                    " 精确" + std::to_string((*c.exact)[p].c[l][ch]) + " 重放"
                        + std::to_string(c.replay->high.replay[k][ch]) + " σ̂"
                        + std::to_string(std::sqrt(static_cast<double>(c.raysHigh))
                            * c.replay->high.sigma[k * 3 + ch]));
                if (l == 0) {
                    // 🔴 必须带通道下标：写成 cellA[f] 等于拿 r 分量去比 exact 的 g/b 通道，
                    // 三通道里两条比的是**不同的数**（实机读数：RMS 0.196 且不随射线数下降，
                    // 看着像"MC 没收敛"，其实是索引漏了 ch）。
                    const size_t f = static_cast<size_t>(p) * kGridCellFloats + ch;
                    const double dLow
                        = std::abs(static_cast<double>(cellA[f]) - (*c.exact)[p].c[0][ch]);
                    const double dHigh
                        = std::abs(static_cast<double>(cellB[f]) - (*c.exact)[p].c[0][ch]);
                    sumSqLow[ch] += dLow * dLow;
                    sumSqHigh[ch] += dHigh * dHigh;
                }
            }
    }
    return verdictFor("rtgi-grid-exact-l01", run.rmsOk(),
        "l=0/l=1 精确对拍（聚合 RMS 口径）：RMS 偏差 " + std::to_string(run.rmsDev())
            + " ≤ 上限 " + std::to_string(run.rmsLimit())
            + "（= RMS(3·|S_4R−S_R| + 缝隙带偏置 + 不可判区间宽度 + 余量)；×3 的来源 = mono"
              "判据的 ≥1.5 降幅 ⟹ 收敛阶 p ≥ 0.29 ⟹ 细层残差/嵌套差 ≤ 2.6）；"
            + std::to_string(run.overCount) + "/" + std::to_string(run.cells)
            + " 格单独越界（确定性点列逐格没有集中度，见实现注释）；每阶最大 偏差/容差 = "
            + run.perCoefText() + "；最坏单格 偏差/容差 "
            + std::to_string(run.maxRatio) + " @p" + std::to_string(run.maxProbe) + " c"
            + std::to_string(run.maxCoef)
            + (run.firstRed.empty() ? "" : " 越界样本:" + run.firstRed)
            + "；区间非退化的探针 " + std::to_string(ambiguous)
            + "（深度序判不出的那块按面积计入容差，不整格跳过）");
}

/// 正半 4：误差单调性（决定 D）——同一探针（golden 前缀）、射线数 ×4，与 l=0 精确值的 RMS
/// 偏差严格下降且降幅 ≥ 1.5×（不写死 2.0：GPU float 噪声会吃掉理论 2.0 的零头）。
Verdict judgeMono(const double sumSqLow[3], const double sumSqHigh[3], size_t exactCells,
    double& ratioOut)
{
    const double n = static_cast<double>(exactCells);
    const double rmsLow = std::sqrt((sumSqLow[0] + sumSqLow[1] + sumSqLow[2]) / n);
    const double rmsHigh = std::sqrt((sumSqHigh[0] + sumSqHigh[1] + sumSqHigh[2]) / n);
    const bool ok = rtgiGridMonoVerdict(rmsLow, rmsHigh, ratioOut);
    return verdictFor("rtgi-grid-mono", ok,
        "l=0 偏差 RMS：低档 " + std::to_string(rmsLow) + " → 高档 " + std::to_string(rmsHigh)
            + "（×4 射线），降幅 " + std::to_string(ratioOut)
            + "×（判据：严格下降且 ≥1.5×；MC 噪声按 1/√N，写死 2.0 会把 float 噪声读成失败）");
}

/// 参考实现的两条自检（① l=0 与精确值对账 ② 收敛性要求）合成一条判据的读数。
void judgeReferenceSelf(const GridCtx& c, uint32_t p, const RtgiReferenceProbe& ref,
    CellRun& selfRun, double& convOut)
{
    // ②收敛性：采样数被改坏时 ① 的容差（3·|hi−lo|）跟着变大而漏红，这条从另一边关门。
    // 它约束的**不是**"参考要多准"，而是"①还剩下多大的盲区"：① 只能发现 ≳ 3·err 的错，
    // 所以要求 err ≤ 5% 场幅 ⟹ ① 的盲区 ≤ 15% 场幅（仍能发现"少乘一个 √2"这类 O(1) 错）。
    // ⚠ 第一版取 2%·scale 是**错的**：scale 是 9 个系数里的最大值（= l=0），而 err 取的是
    // 逐系数的两档差（l=8 的绝对误差与 l=0 同量级），实测 96×192 就是 ~1.5–2% 场幅 ⟹
    // 2% 那条线红 11/64 探针而参考并没有坏（红的是判据，不是被测方）。5% = 实测值 × 2.5。
    const double lim = 0.05 * ref.scale + 1e-4;
    double worstErr = 0.0;
    for (int l = 0; l < 9; ++l)
        for (int ch = 0; ch < 3; ++ch)
            worstErr = std::max(worstErr, ref.err[l][ch]);
    selfRun.add(worstErr, lim, p, -1);
    convOut = std::max(convOut, lim > 0.0 ? worstErr / lim : 0.0);  // 读数 = 最坏比值（≪1 才收敛）
    // ①参考实现的 l=0 必须等于**精确** l=0（仅非 ambiguous 探针）——它错了当场红。
    if (!(*c.exact)[p].ambiguous)
        for (int ch = 0; ch < 3; ++ch) {
            const double tol = 3.0 * ref.err[0][ch] + 1e-4 * std::abs(ref.c[0][ch]) + 1e-5;
            const double dev = std::abs(ref.c[0][ch] - (*c.exact)[p].c[0][ch]);
            selfRun.add(dev, tol, p, 0);
        }
}

/// 正半 5：l=2 对参考实现 + 参考实现自己的常驻自检。参考求积贵（每探针两档 GL），按 stride
/// 抽探针（≥64 枚，覆盖网格三个轴向；抽样的正当性 = 每探针判据独立，读数行如实写抽样比）。
Verdict judgeReference(const GridCtx& c, const std::vector<uint8_t>& probesBytes,
    uint32_t& refProbesOut, double& convOut, Verdict& selfOut, CellRun& cellRun)
{
    CellRun run, selfRun;
    convOut = 0.0;
    refProbesOut = 0;
    const uint32_t stride = std::max(1u, c.probeCount / 64u);
    const float* cellB = reinterpret_cast<const float*>(c.b->cellsHigh.data());
    for (uint32_t p = 0; p < c.probeCount; p += stride) {
        const double pos[3] = {gridF32at(probesBytes, p * kGridProbeBytes),
            gridF32at(probesBytes, p * kGridProbeBytes + 4),
            gridF32at(probesBytes, p * kGridProbeBytes + 8)};
        RtgiReferenceProbe ref;
        rtgiGridReferenceProbe(pos, *c.geom, c.facts->tMax, ref);
        ++refProbesOut;
        // 缝隙带项：参考求积逐样本走 `rtgiExpectHit`（理想球），GPU 打的是内接网格 ⟹ 与
        // exact 层**同一个**偏置，漏掉它就是"参考比 GPU 更准"的假红（实机首跑 l=4 红 38×）。
        double bias[9];
        gapBandBias(*c.geom, (*c.exact)[p], bias);
        for (uint32_t l = 4; l < 9; ++l)
            for (int ch = 0; ch < 3; ++ch) {
                // 采样误差同 exact 层：点列两层嵌套估计之差 ×3（口径理由见 judgeExact 处）。
                const double sampler = std::abs(
                    c.replay->high.replay[static_cast<size_t>(p) * 9 + l][ch]
                    - c.replay->low.replay[static_cast<size_t>(p) * 9 + l][ch]);
                const double tol = 3.0 * sampler + 3.0 * ref.err[l][ch] + bias[l]
                    + 1e-4 * std::abs(ref.c[l][ch]) + 1e-5;
                const double dev = std::abs(static_cast<double>(
                                          cellB[static_cast<size_t>(p) * kGridCellFloats + l * 3
                                                + ch])
                        - ref.c[l][ch]);
                run.add(dev, tol, p, static_cast<int>(l),
                    " 参考" + std::to_string(ref.c[l][ch]) + " |hi−lo|" + std::to_string(ref.err[l][ch])
                        + " GPU" + std::to_string(cellB[static_cast<size_t>(p) * kGridCellFloats
                                          + l * 3 + ch]));
                // 逐格统计界（与 exact 层同一条口径；l≥4 没有不可判区间项——参考求积自己逐条
                // 追交，不走"剪影 + 容斥"那套，深度序判不出来的问题对它不存在）。
                cellRun.add(dev, gridCellBound(std::sqrt(static_cast<double>(c.raysHigh))
                        * c.replay->high.sigma[static_cast<size_t>(p) * 27 + l * 3 + ch],
                        bias[l], 0.0, ref.c[l][ch]),
                    p, static_cast<int>(l),
                    " 参考" + std::to_string(ref.c[l][ch]) + " GPU"
                        + std::to_string(cellB[static_cast<size_t>(p) * kGridCellFloats + l * 3
                                              + ch])
                        + " σ̂"
                        + std::to_string(std::sqrt(static_cast<double>(c.raysHigh))
                            * c.replay->high.sigma[static_cast<size_t>(p) * 27 + l * 3 + ch]));
            }
        judgeReferenceSelf(c, p, ref, selfRun, convOut);
    }
    selfOut = verdictFor("rtgi-grid-ref-self", selfRun.perCellOk(),
        "参考实现自检红 " + std::to_string(selfRun.overCount) + "/"
            + std::to_string(selfRun.cells)
            + "（① l=0 对账精确闭式 ② err ≤ 5%·场幅+1e-4，最坏 err/上限比值 "
            + std::to_string(convOut)
            + "）——② 约束的是①的盲区（3·err ≤ 15% 场幅），不是「参考要多准」；参考错了会"
              "当场红，不会与 GPU 侧一起错"
            + (selfRun.firstRed.empty() ? "" : " 首红:" + selfRun.firstRed));
    return verdictFor("rtgi-grid-ref-l2", run.rmsOk(),
        "l=2 对参考实现（聚合 RMS 口径，与 exact 同一条理由）：RMS 偏差 "
            + std::to_string(run.rmsDev()) + " ≤ 上限 " + std::to_string(run.rmsLimit())
            + "（参考 " + std::to_string(refProbesOut) + " 探针，stride="
            + std::to_string(stride) + "）；" + std::to_string(run.overCount) + "/"
            + std::to_string(run.cells) + " 格单独越界；每阶最大 偏差/容差 = " + run.perCoefText()
            + "；最坏单格 偏差/容差 "
            + std::to_string(run.maxRatio)
            + (run.firstRed.empty() ? "" : " 越界样本:" + run.firstRed));
}

/// 逐格统计界的判决（主 agent 裁决新增，与聚合 RMS **成对**）：
/// 聚合 RMS 判"全部格子一起偏"（系统性偏置），本条判"某一格整个错掉"（单格灾难）。
/// 🔴 本条的界比聚合层的逐格容差**松约两个数量级**（实测见报告），它抓不到 10% 量级的单格
/// 偏差——那不是它的职责（紧网是 accum 的零松弛 float32 界 + 注入四条）。分工写在这里，
/// 免得后来者拿它的"绿"当"每格都准"。
Verdict verdictForCellBound(const CellRun& cellRun)
{
    return verdictFor("rtgi-grid-cellbound", cellRun.perCellOk(),
        "逐格统计界（k=6·σ̂，σ̂ = √N·逐样本贡献 σ；与聚合 RMS 成对，本条抓单格灾难）红 "
            + std::to_string(cellRun.overCount) + "/" + std::to_string(cellRun.cells)
            + " 格；每阶最大 偏差/界 = " + cellRun.perCoefText() + "；最坏单格比值 "
            + std::to_string(cellRun.maxRatio) + " @p" + std::to_string(cellRun.maxProbe) + " c"
            + std::to_string(cellRun.maxCoef)
            + (cellRun.firstRed.empty() ? "" : " 红格清单:" + cellRun.firstRed));
}

/// 非平凡性（反"空集上的绿"，本批点名的假绿形态）：有命中**也**有落空、方向性分量非零、
/// 参与判据的格数非零。
Verdict judgeUv(const GridCtx& c)
{
    const uint64_t expected = static_cast<uint64_t>(c.probeCount) * c.raysHigh;
    if (c.b->uvHigh.empty())
        return verdictFor("rtgi-grid-uv", false,
            "UV 产物缺失（rtgi_grid_uv_r" + std::to_string(c.raysHigh) + ".bin）");
    if (c.b->uvHigh.size() % 16u != 0u)
        return verdictFor("rtgi-grid-uv", false,
            "UV 产物字节数 " + std::to_string(c.b->uvHigh.size()) + " 不是 16 的倍数");
    const size_t n = c.b->uvHigh.size() / 16u;
    if (n != expected)
        return verdictFor("rtgi-grid-uv", false,
            "UV 记录数 " + std::to_string(n) + " ≠ 探针×4R " + std::to_string(expected));
    float maxResidual = 0.0f;
    uint64_t hits = 0, badMiss = 0, nonFinite = 0;
    for (size_t i = 0; i < n; ++i) {
        float u = 0.0f, v = 0.0f, r = 0.0f;
        int32_t inst = 0;
        std::memcpy(&u, c.b->uvHigh.data() + i * 16u, 4);
        std::memcpy(&v, c.b->uvHigh.data() + i * 16u + 4, 4);
        std::memcpy(&r, c.b->uvHigh.data() + i * 16u + 8, 4);
        std::memcpy(&inst, c.b->uvHigh.data() + i * 16u + 12, 4);
        if (inst == 0) {
            if (u != 0.0f || v != 0.0f || r != 0.0f)
                ++badMiss;
            continue;
        }
        ++hits;
        if (!std::isfinite(u) || !std::isfinite(v) || !std::isfinite(r))
            ++nonFinite;
        maxResidual = std::max(maxResidual, r);
    }
    const bool ok = hits > 0u && badMiss == 0u && nonFinite == 0u && maxResidual <= 1e-3f;
    return verdictFor("rtgi-grid-uv", ok,
        "命中 " + std::to_string(hits) + "/" + std::to_string(n)
            + "（miss 记录非零 " + std::to_string(badMiss) + "）；重心重建残差 max="
            + std::to_string(maxResidual) + " m ≤ 1e-3（读错顶点基址/步长会跳到米级）；非有限 "
            + std::to_string(nonFinite));
}

Verdict judgeNontrivial(const GridCtx& c, const CellRun& accum, uint64_t hitTotal,
    uint64_t ambiguous)
{
    const uint64_t totalRays = static_cast<uint64_t>(c.probeCount) * c.raysHigh;
    const float* cells = reinterpret_cast<const float*>(c.b->cellsHigh.data());
    bool direction = false;
    for (uint32_t p = 0; p < c.probeCount && !direction; ++p)
        for (uint32_t l = 1; l <= 3 && !direction; ++l)
            for (int ch = 0; ch < 3; ++ch)
                if (std::abs(cells[p * kGridCellFloats + l * 3 + ch]) > 1e-3)
                    direction = true;
    const bool misses = hitTotal > 0 && hitTotal < totalRays;
    return verdictFor("rtgi-grid-nontrivial",
        c.probeCount > 0 && misses && direction && accum.cells > 0,
        "探针 " + std::to_string(c.probeCount) + "（ambiguous " + std::to_string(ambiguous)
            + "）hits " + std::to_string(hitTotal) + "/" + std::to_string(totalRays)
            + "（miss>0 = §1.11.4 第一条「射线会打空」的首个真实读数）；方向性(l=1 非零)="
            + std::string(direction ? "是" : "否") + "；紧累加参与判据 "
            + std::to_string(accum.cells) + " 格、最大 偏差/容差 "
            + std::to_string(accum.maxRatio) + "（比值 ≪ 1 才是对拍有信息，不是容差放水）");
}

/// 反半：四条注入 + 注入器常驻自检（字节改了没）+ 归因（红必须恰在预期探针/系数/通道）。
std::vector<Verdict> runInjections(const GridCtx& c)
{
    struct InjSpec {
        RtgiGridInjectKind kind;
        const char* name;
        const char* what;
    } const kInjs[] = {
        {RtgiGridInjectKind::CoeffBump, "rtgi-grid-inject-coeff", "单系数挪出容差"},
        {RtgiGridInjectKind::DcSignFlip, "rtgi-grid-inject-dc", "DC 翻号"},
        {RtgiGridInjectKind::ProbeZero, "rtgi-grid-inject-zero", "整探针置零"},
        {RtgiGridInjectKind::ProbeSwap, "rtgi-grid-inject-swap", "两探针互换"},
    };
    const auto redProbes = [&](const std::vector<uint8_t>& bytes) {
        std::vector<uint32_t> red;
        const auto* cells = reinterpret_cast<const float*>(bytes.data());
        for (uint32_t p = 0; p < c.probeCount; ++p) {
            const auto v = rtgiGridCompareProbe(
                cells + static_cast<size_t>(p) * kGridCellFloats,
                c.replay->high.fromGpu.data() + static_cast<size_t>(p) * kGridCoefCount,
                c.raysHigh, c.maxRadiance);
            if (!v.ok)
                red.push_back(p);
        }
        return red;
    };
    std::vector<Verdict> out;
    for (const auto& i : kInjs) {
        const RtgiGridInjection inj
            = rtgiGridInject(i.kind, c.b->cellsHigh, c.probeCount, c.raysHigh, c.maxRadiance);
        const bool changed = rtgiGridInjectionChanged(inj, c.b->cellsHigh);
        const std::vector<uint32_t> red = redProbes(inj.bytes);
        bool right = changed && red == inj.probes;
        std::string attr;
        if (inj.coeff >= 0 && red.size() == 1) {
            // 归因：CoeffBump/DcSignFlip 必须红在**预期的那个系数的那个通道**（否则"红在
            // 哪一格"只回答了一半——判据的点名能力本身没被钉住）。
            const auto* cells = reinterpret_cast<const float*>(inj.bytes.data());
            const auto v = rtgiGridCompareProbe(
                cells + static_cast<size_t>(inj.probes[0]) * kGridCellFloats,
                c.replay->high.fromGpu.data()
                    + static_cast<size_t>(inj.probes[0]) * kGridCoefCount,
                c.raysHigh, c.maxRadiance);
            right = right && v.coeff == inj.coeff && v.channel == inj.channel;
            attr = " 预期 c" + std::to_string(inj.coeff) + "." + std::to_string(inj.channel)
                + " 实际 c" + std::to_string(v.coeff) + "." + std::to_string(v.channel);
        }
        out.push_back(verdictFor(i.name, right, std::string(i.what) + "：字节改动="
            + (changed ? "是" : "否（🔴 注入器停用）") + " 预期红探针数="
            + std::to_string(inj.probes.size()) + " 实际=" + std::to_string(red.size()) + attr));
    }
    return out;
}
}  // namespace Knodax::imgqa
