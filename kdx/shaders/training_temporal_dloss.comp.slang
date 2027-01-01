// training_temporal_dloss.comp.slang —— 阶段 4 切片 2 dev-only loss="l2_temporal" 的 dL/dout。
//
// ## 口径（单源 = `training_loss_temporal.comp.slang` 头注释）
//
// 只对**当前帧** out_t 求导（K=1 prev-out detach：warp(prev_out)/warp(prev_gt) 是常数）：
//
//   dL/dout_t(p,c) = 2 (out_t(p,c) − gt_t(p,c)) / (3 W H)
//                    + λ_T * valid(p) * sign(Δp(p,c) − Δg(p,c)) / (3 * N_valid)
//
//   · `training_temporal_diff(p).rgb = Δp−Δg`、`.a = valid`（由 `training_loss` 逐像素写出）；
//   · `N_valid = training_loss_readout.w`（由 `training_loss_reduce` 从块和 z 归约；0 = 无有效像素）；
//   · 非有限/零分母守卫：`temporalActive==0`、`N_valid<=0`、`N_valid` 非有限、valid=0 或
//     `temporalWeight` 非有限时，时域梯度项整段为 0（只留空间梯度）；`sign(0)=0` 与 |x| 的 0 点
//     次梯度一致。
//
// `loss="l2"` 路径不落本 pass（继续用 `training_loss.comp.slang` 直接写 dloss，逐位不变）。
//
// 绑定面：
//   0 = g_upscaleOut（Texture2D<float4>，upscale_out，sampleRead）
//   1 = g_gtImg（Texture2D<float4>，training_gt，sampleRead）
//   2 = g_temporalDiff（Texture2D<float4>，training_temporal_diff，sampleRead）
//   3 = g_lossReadout（Texture2D<float4>，training_loss_readout 1×1，sampleRead；.w = N_valid）
//   4 = g_dloss（RWTexture2D<float4>，training_dloss，storageImageWrite）

struct TrainingTemporalDlossPush
{
    uint width;
    uint height;
    uint temporalActive;
    float temporalWeight;
};

[[vk::push_constant]] TrainingTemporalDlossPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_upscaleOut;
[[vk::binding(1, 0)]] Texture2D<float4> g_gtImg;
[[vk::binding(2, 0)]] Texture2D<float4> g_temporalDiff;
[[vk::binding(3, 0)]] Texture2D<float4> g_lossReadout;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_dloss;

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= push.width || dtid.y >= push.height)
        return;
    const int2 pix = int2(dtid.xy);
    const float invNormalizer = 1.0 / (3.0 * float(push.width) * float(push.height));
    const float3 outRgb = g_upscaleOut.Load(int3(pix, 0)).rgb;
    const float3 gtRgb = g_gtImg.Load(int3(pix, 0)).rgb;
    const float3 spatialDiff = outRgb - gtRgb;
    float3 dloss = 2.0 * invNormalizer * spatialDiff;

    if (push.temporalActive != 0u && isfinite(push.temporalWeight))
    {
        const float nValid = g_lossReadout.Load(int3(0, 0, 0)).w;
        const float4 diff = g_temporalDiff.Load(int3(pix, 0));
        if (isfinite(nValid) && nValid > 0.0 && diff.a > 0.5)
        {
            const float scale = push.temporalWeight / (3.0 * nValid);
            const float3 temporalGrad = float3(sign(diff.x), sign(diff.y), sign(diff.z)) * scale;
            if (isfinite(temporalGrad.x) && isfinite(temporalGrad.y)
                && isfinite(temporalGrad.z))
                dloss += temporalGrad;
        }
    }
    g_dloss[pix] = float4(dloss, 0.0);
}
