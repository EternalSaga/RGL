// training_temporal_prev_out_finalize.comp.slang —— 阶段 4 切片 3a dev-only 图内 compute：
// 时间维 warp 转置的定标输出（读定点累加单元 → 写 `training_prev_out_dgrad`）。
//
// ## 公式（单一来源 = `training_math_temporal.slang` 头注释）
//
// 累加单元存 `hi*B + lo` = 归一化贡献和 × S（S = 2^30·B/n，n = N_valid）。本 pass 还原为
//
//   dL_temporal/dprev_out[p] = − λ_T · (hiSum·B + loSum) / (3 · 2^30 · B)
//
// （λ/(3N)·1/S = λ/(3N) · n/(2^30·B) = λ/(3·2^30·B)；负号来自 Δp = out − warp(prev_out)）。
// 守卫与 `training_temporal_dloss` 同条：`temporalActive==0`、`temporalWeight` 非有限、
// `N_valid` 非有限或 ≤0 → 三通道 0（alpha 恒 0，本附件只作 K>1 TBPTT 历史 seed，K=1 无消费者）。
// 每像素全量覆写 ⟹ 无 clear；无原子、两跑逐位。
//
// ## 绑定面
//
//   0 = g_accum（RWStructuredBuffer<TrainingAccumCell>，training_prev_out_dgrad_accum，storageRead）
//   1 = g_lossReadout（Texture2D<float4>，training_loss_readout 1×1，sampleRead；.w = N_valid）
//   2 = g_dgrad（RWTexture2D<float4>，training_prev_out_dgrad，storageImageWrite；输出分辨率）
// 线程组 16×16×1；dispatch = imageExtent（training_prev_out_dgrad）。

import training_math_temporal;
import training_contract;

struct TrainingTemporalPrevOutFinalizePush
{
    uint width;
    uint height;
    uint temporalActive;
    float temporalWeight;
};

[[vk::push_constant]] TrainingTemporalPrevOutFinalizePush push;

[[vk::binding(0, 0)]] StructuredBuffer<TrainingAccumCell> g_accum;
[[vk::binding(1, 0)]] Texture2D<float4> g_lossReadout;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_dgrad;

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= push.width || dtid.y >= push.height)
        return;
    const int2 pix = int2(dtid.xy);
    float3 dgrad = float3(0.0, 0.0, 0.0);

    if (push.temporalActive != 0u && isfinite(push.temporalWeight)
        && push.temporalWeight != 0.0)
    {
        const float nRaw = g_lossReadout.Load(int3(0, 0, 0)).w;
        if (isfinite(nRaw) && nRaw > 0.0)
        {
            const uint nValid = temporalAccumValidCount(nRaw, push.width, push.height);
            if (nValid != 0u)
            {
                const uint splitBase = temporalAccumSplitBase(nValid);
                const uint cellIndex = dtid.y * push.width + dtid.x;
                const TrainingAccumCell cell = g_accum[cellIndex];
                const int64_t base = int64_t(splitBase);
                const int64_t combR = int64_t(cell.hiR) * base + int64_t(cell.loR);
                const int64_t combG = int64_t(cell.hiG) * base + int64_t(cell.loG);
                const int64_t combB = int64_t(cell.hiB) * base + int64_t(cell.loB);
                // dL/dprev = − λ_T · (Σ w sign) / (3·N)；Σ w sign = comb / S = comb·n/(2^30·B).
                const float denominator = 3.0 * 1073741824.0 * float(splitBase);
                const float factor = -push.temporalWeight / denominator;
                const float3 candidate
                    = float3(float(combR), float(combG), float(combB)) * factor;
                if (isfinite(candidate.x) && isfinite(candidate.y) && isfinite(candidate.z))
                    dgrad = candidate;
            }
        }
    }
    g_dgrad[pix] = float4(dgrad, 0.0);
}
