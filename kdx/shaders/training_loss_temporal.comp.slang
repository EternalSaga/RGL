// training_loss_temporal.comp.slang —— 阶段 4 切片 2 dev-only 训练 loss 段（loss="l2_temporal"）：
// 空间 L2 块和 + 时域 L1 warp 块和 + 逐像素时域 diff 镜像。
//
// ## 口径（单一来源写在本注释；图侧/夹具/文档都指向这里）
//
// 空间项（与 `training_loss.comp.slang` 逐式相同，线性 HDR RGB、alpha 忽略）：
//
//   L_spatial = (1 / (3 * W * H)) * Σ_{像素 p, c∈{R,G,B}} (out_t(p,c) − gt_t(p,c))²
//
// 时域项（论文 eq.3，K=1 prev-out detach）：
//
//   Δp(p) = out_t(p) − warp(prev_out)(p)
//   Δg(p) = gt_t(p) − warp(prev_gt)(p)
//   L_temporal = (1 / (3 * N_valid)) * Σ_{p 有效, c∈{R,G,B}} |Δp(p,c) − Δg(p,c)|
//
//   有效像素 = velocity `.z >= 0.5` 且 warp 采样点在输出帧内（口径同
//   `tools/imgqa/seq_metrics.cpp::processTemporalPixel`；速度采样/warp 数学单源 =
//   `training_math_temporal.slang`）。`N_valid == 0` 或首帧（`temporalActive == 0`）时
//   时域项 = 0（本 pass 写块和 x=spatial、y=0、z=0，且**不读**未初始化的 history）。
//
// 梯度（住 `training_temporal_dloss.comp.slang`；本 pass 只产逐像素 `Δp−Δg` 与有效位）：
//
//   dL/dout_t(p,c) = 2(out_t−gt_t)/(3WH)
//                    + λ_T * valid(p) * sign(Δp(p,c) − Δg(p,c)) / (3 * N_valid)
//
//   `warp(prev_out)` 与 `warp(prev_gt)` 都是**常数**（K=1 detach，不反投到上一帧）。
//
// ## 确定性块部分和（与 l2 同一段固定顺序归约的第一段）
//
// 线程组 16×16（dispatch = imageExtent = 输出分辨率）：每线程处理一个像素，把
// float3(spatialSumSq, temporalL1Sum, validCount) 经 groupshared 固定树形归约（256→128→…→1，
// 无 float 原子），thread 0 写 `training_loss_partial` 的 (groupId.x, groupId.y) 固定槽位；
// 同时每像素把 (Δp−Δg).rgb 与有效位（.a = 1/0）写 `training_temporal_diff`，供
// `training_temporal_dloss` 取 sign（同一份 diff 值 → 时域项与其梯度符号严格一致）。
//
// 绑定面：
//   0 = g_upscaleOut（Texture2D<float4>，upscale_out，输出分辨率，sampleRead）
//   1 = g_gtImg（Texture2D<float4>，training_gt，输出分辨率，sampleRead）
//   2 = g_prevOut（Texture2D<float4>，training_prev_out，history，输出分辨率，sampleRead）
//   3 = g_prevGt（Texture2D<float4>，training_prev_gt，输出分辨率，sampleRead）
//   4 = g_velocity（Texture2D<float4>，training_velocity，render 网格，sampleRead）
//   5 = g_lossPartial（RWTexture2D<float4>，training_loss_partial，storageImageWrite）
//   6 = g_temporalDiff（RWTexture2D<float4>，training_temporal_diff，storageImageWrite）

import training_math_temporal;

struct TrainingLossTemporalPush
{
    uint width;
    uint height;
    uint velocityWidth;
    uint velocityHeight;
    uint temporalActive;   // 1 = 时域项激活（非首帧）；0 = 跳过时域（首帧 / 无有效历史）
};

[[vk::push_constant]] TrainingLossTemporalPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_upscaleOut;
[[vk::binding(1, 0)]] Texture2D<float4> g_gtImg;
[[vk::binding(2, 0)]] Texture2D<float4> g_prevOut;
[[vk::binding(3, 0)]] Texture2D<float4> g_prevGt;
[[vk::binding(4, 0)]] Texture2D<float4> g_velocity;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_lossPartial;
[[vk::binding(6, 0)]] RWTexture2D<float4> g_temporalDiff;

groupshared float3 s_partial[256];

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint3 dtid : SV_DispatchThreadID)
{
    const uint groupIndex = tid.y * 16u + tid.x;
    float3 local = float3(0.0, 0.0, 0.0);

    if (dtid.x < push.width && dtid.y < push.height)
    {
        const int2 pix = int2(dtid.xy);
        const int2 outSize = int2(push.width, push.height);
        const float3 outRgb = g_upscaleOut.Load(int3(pix, 0)).rgb;
        const float3 gtRgb = g_gtImg.Load(int3(pix, 0)).rgb;
        const float3 spatialDiff = outRgb - gtRgb;
        local.x = dot(spatialDiff, spatialDiff);

        float3 temporalDiff = float3(0.0, 0.0, 0.0);
        float valid = 0.0;
        // 首帧（temporalActive=0）整段跳过：不读未初始化的 prev-out history。
        if (push.temporalActive != 0u)
        {
            const int2 velSize = int2(push.velocityWidth, push.velocityHeight);
            const TemporalVelocitySample vel
                = temporalSampleVelocity(g_velocity, pix, outSize, velSize);
            const float sx = float(pix.x) + vel.offsetOutPx.x;
            const float sy = float(pix.y) + vel.offsetOutPx.y;
            const bool outOfFrame = sx < 0.0 || sx > float(push.width - 1u)
                || sy < 0.0 || sy > float(push.height - 1u);
            if (vel.valid && !outOfFrame)
            {
                const TemporalTap tap = temporalBilinearTap(sx, sy, outSize);
                const float3 prevOutRgb = temporalSampleBilinear(g_prevOut, tap).rgb;
                const float3 prevGtRgb = temporalSampleBilinear(g_prevGt, tap).rgb;
                const float3 dp = outRgb - prevOutRgb;
                const float3 dg = gtRgb - prevGtRgb;
                const float3 diff = dp - dg;
                const bool finite = isfinite(diff.x) && isfinite(diff.y) && isfinite(diff.z)
                    && isfinite(dp.x) && isfinite(dp.y) && isfinite(dp.z)
                    && isfinite(dg.x) && isfinite(dg.y) && isfinite(dg.z);
                if (finite)
                {
                    temporalDiff = diff;
                    local.y = abs(diff.x) + abs(diff.y) + abs(diff.z);
                    valid = 1.0;
                    local.z = 1.0;
                }
            }
        }
        g_temporalDiff[pix] = float4(temporalDiff, valid);
    }

    s_partial[groupIndex] = local;
    GroupMemoryBarrierWithGroupSync();

    // 固定顺序组内归约（无原子；步长与加法次序对每个 group 完全相同）。
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
            s_partial[groupIndex] += s_partial[groupIndex + stride];
        GroupMemoryBarrierWithGroupSync();
    }

    if (groupIndex == 0u)
        g_lossPartial[uint2(gid.x, gid.y)] = float4(s_partial[0], 0.0);
}
