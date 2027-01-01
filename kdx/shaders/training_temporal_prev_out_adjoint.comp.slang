// training_temporal_prev_out_adjoint.comp.slang —— 阶段 4 切片 3a dev-only 图内 compute：
// 时间维 warp 采样算子的**精确转置**（scatter 半边）：把每个有效当前像素 q 的时域梯度
// 按前向 2×2 双线性 tap 反投到 prev 像素 p 的定点累加单元。
//
// ## 数学（单一来源 = `training_math_temporal.slang` 头注释）
//
// 前向（`training_loss_temporal.comp.slang`）：
//   Δp(q) = out_t(q) − warp(prev_out)(q),  Δg(q) = gt_t(q) − warp(prev_gt)(q)
//   L_t   = λ_T · Σ_valid,c |Δp(q,c)−Δg(q,c)| / (3·N_valid)
// 对 prev_out 的 adjoint 是同一前向采样算子的转置（负号来自 Δp = out − warp(prev)）：
//   dL/dprev_out[p] = − Σ_q w_{q→p} · sign(Δp(q)−Δg(q)) · λ_T / (3·N_valid)
// 本 pass 只累加**归一化**部分 `sign(diff_q)·w_{q→p}`（λ/(3N) 与负号在 finalize 里乘），
// 所以定点尺度与 λ 无关且 n=N_valid 由 `training_loss_readout.w` 单源给出。这是 K>1 TBPTT
// 的 prev-out 历史 seed 输出，**不是** d current out（K=1 的 dL/dout 仍由
// `training_temporal_dloss` 写，行为逐位不变）。
//
// ## 有效性 / tap / clamp（与 `training_math_temporal.slang` 前向逐式一致）
//
//   · 只对 `training_temporal_diff.a > 0.5` 且 diff 三通道有限、velocity 最近邻有效
//     （`.z >= 0.5`，采样数学复用 `temporalSampleVelocity`）、warp 点在输出帧内
//     （`sx/sy` 闭区间端点视为帧内、且有限）的 q 产生贡献；其余 q 不写任何原子。
//   · tap = `temporalBilinearTap(sx, sy, outSize)`（`x0=floor(sx)`、`x1=min(x0+1,W-1)`，
//     y 同理）；四个角点逐 tap 各加一次（clamp-to-edge 合并 = 同 p 多次落 tap 的权重按
//     角点叠加；端点处重复角点的另一权重为 0，仍按同式计入——不丢不重复乘）。
//   · 守卫与 `training_temporal_dloss` 同条：`temporalActive==0`、`temporalWeight` 非有限
//     或 0、`N_valid` 非有限或 ≤0 → 整段不产生贡献。
//
// ## 确定性（无浮点原子；两跑逐位）
//
// `InterlockedAdd` 的是整数（`TrainingAccumCell` 的商/余数两枚 int32；`hi*B+lo` 为定点
// 整数和）。整数加法交换/结合 ⟹ 线程调度顺序无关；量程/精度/溢出推导见
// `training_math_temporal.slang` 头注释（商和 ≤2^30、余数和 <2^30，远离 int32 极限）。
//
// ## 绑定面
//
//   0 = g_temporalDiff（Texture2D<float4>，training_temporal_diff，sampleRead；.rgb=Δp−Δg、.a=valid）
//   1 = g_velocity（Texture2D<float4>，training_velocity，render 网格，sampleRead）
//   2 = g_lossReadout（Texture2D<float4>，training_loss_readout 1×1，sampleRead；.w = N_valid）
//   3 = g_accum（RWStructuredBuffer<TrainingAccumCell>，training_prev_out_dgrad_accum，
//       storageWrite；原子加）
// 线程组 16×16×1；dispatch = 输出分辨率网格（bodyOwned，组数由节点体按 runtime 输出分辨率算）。

import training_math_temporal;
import training_contract;

struct TrainingTemporalPrevOutAdjointPush
{
    uint width;
    uint height;
    uint velocityWidth;
    uint velocityHeight;
    uint temporalActive;
    float temporalWeight;
};

[[vk::push_constant]] TrainingTemporalPrevOutAdjointPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_temporalDiff;
[[vk::binding(1, 0)]] Texture2D<float4> g_velocity;
[[vk::binding(2, 0)]] Texture2D<float4> g_lossReadout;
[[vk::binding(3, 0)]] RWStructuredBuffer<TrainingAccumCell> g_accum;

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (push.temporalActive == 0u || !isfinite(push.temporalWeight)
        || push.temporalWeight == 0.0)
        return;
    if (dtid.x >= push.width || dtid.y >= push.height)
        return;
    if (push.velocityWidth == 0u || push.velocityHeight == 0u)
        return;
    const float nRaw = g_lossReadout.Load(int3(0, 0, 0)).w;
    if (!isfinite(nRaw) || nRaw <= 0.0)
        return;
    const uint nValid = temporalAccumValidCount(nRaw, push.width, push.height);
    if (nValid == 0u)
        return;
    const uint splitBase = temporalAccumSplitBase(nValid);
    const float scale = temporalAccumScale(nValid, splitBase);

    const int2 pix = int2(dtid.xy);
    const float4 diff = g_temporalDiff.Load(int3(pix, 0));
    if (diff.a <= 0.5)
        return;
    if (!isfinite(diff.x) || !isfinite(diff.y) || !isfinite(diff.z))
        return;

    const int2 outSize = int2(push.width, push.height);
    const int2 velSize = int2(push.velocityWidth, push.velocityHeight);
    const TemporalVelocitySample vel = temporalSampleVelocity(g_velocity, pix, outSize, velSize);
    if (!vel.valid)
        return;
    if (!isfinite(vel.offsetOutPx.x) || !isfinite(vel.offsetOutPx.y))
        return;
    const float sx = float(pix.x) + vel.offsetOutPx.x;
    const float sy = float(pix.y) + vel.offsetOutPx.y;
    if (!isfinite(sx) || !isfinite(sy))
        return;
    const bool outOfFrame = sx < 0.0 || sx > float(push.width - 1u)
        || sy < 0.0 || sy > float(push.height - 1u);
    if (outOfFrame)
        return;

    const float3 signs = float3(sign(diff.x), sign(diff.y), sign(diff.z));
    if (signs.x == 0.0 && signs.y == 0.0 && signs.z == 0.0)
        return;
    const TemporalTap tap = temporalBilinearTap(sx, sy, outSize);
    const int2 corners[4] = { tap.p00, tap.p10, tap.p01, tap.p11 };
    const float weights[4] = { tap.w.x, tap.w.y, tap.w.z, tap.w.w };

    [MaxIters(4)]
    for (int k = 0; k < 4; ++k)
    {
        const float w = weights[k];
        if (w == 0.0)
            continue;
        const int2 p = corners[k];
        const uint cellIndex = uint(p.y) * push.width + uint(p.x);
        int hiR, loR, hiG, loG, hiB, loB;
        temporalAccumSplit(signs.x * w, scale, splitBase, hiR, loR);
        temporalAccumSplit(signs.y * w, scale, splitBase, hiG, loG);
        temporalAccumSplit(signs.z * w, scale, splitBase, hiB, loB);
        InterlockedAdd(g_accum[cellIndex].hiR, hiR);
        InterlockedAdd(g_accum[cellIndex].loR, loR);
        InterlockedAdd(g_accum[cellIndex].hiG, hiG);
        InterlockedAdd(g_accum[cellIndex].loG, loG);
        InterlockedAdd(g_accum[cellIndex].hiB, hiB);
        InterlockedAdd(g_accum[cellIndex].loB, loB);
    }
}
