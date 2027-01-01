// training_loss_reduce.comp.slang —— 阶段 3B-2a/阶段 4 切片 2 dev-only 训练 loss 段：固定顺序
// 二段归约（loss 标量 → buffer + 1×1 读回镜像）。
//
// ## 确定性
//
// 单线程（workgroup 1×1×1、dispatch 1×1×1、由节点体 bodyOwned 发）按**固定遍历顺序**
// `for by = 0..ceil(H/16)-1 { for bx = 0..ceil(W/16)-1 }` 读 `training_loss_partial` 的
// 固定槽位 (bx,by)，依次累加求和。**没有 float 原子**、没有无序并行归约 ⟹ 同一份输入
// 两次运行逐位相同（容器/编译固定时）。无 clear 动作：每个被写的块槽位每帧都被
// `training_loss` / `training_loss_temporal` 全量覆写，标量槽位每帧被本 pass 覆写。
//
// ## 输出（两形态共用本 pass）
//
// `training_loss_partial` 槽位 = float4(spatialSumSq, temporalL1Sum, validCount, 0)：
//   · loss="l2"：`training_loss.comp.slang` 只写 x（y/z=0）⟹ `temporalActive=0` 分支输出
//     与阶段 3B-2a 逐位相同（loss = spatial、sumSq = spatial 和、normalizer = 3WH、w = 0）；
//   · loss="l2_temporal"：时域均值 `temporalMean = temporalL1Sum / (3 * N_valid)`（N_valid =
//     validCount 总和；`temporalActive=0`（首帧）或 N_valid==0 时 temporalMean = 0），
//     `loss = spatial + λ_T * temporalMean`；w = N_valid（供 `training_temporal_dloss` 与
//     夹具读；l2 路径恒 0，保持 readout 语义不变）。
//
//   training_loss_scalar[0]  = TrainingScalar{loss, spatialSumSq, 3WH, validPixels}
//   training_loss_readout(0) = float4(loss, spatialSumSq, 3WH, validPixels)
//
// 绑定面：
//   0 = g_lossPartial（Texture2D<float4>，training_loss_partial，sampleRead）
//   1 = g_lossScalar（RWStructuredBuffer<TrainingScalar>，training_loss_scalar，storageWrite）
//   2 = g_lossReadout（RWTexture2D<float4>，training_loss_readout，storageImageWrite）

import training_contract;

struct TrainingLossReducePush
{
    uint width;
    uint height;
    uint temporalActive;   // 1 = λ_T·时域项进 loss / N_valid 进 w；0 = 纯空间（l2 或首帧）
    float temporalWeight;  // λ_T（temporalActive=0 时不参与计算）
};

[[vk::push_constant]] TrainingLossReducePush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_lossPartial;
[[vk::binding(1, 0)]] RWStructuredBuffer<TrainingScalar> g_lossScalar;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_lossReadout;

[shader("compute")]
[numthreads(1, 1, 1)]
void main()
{
    const uint blocksX = (push.width + 15u) / 16u;
    const uint blocksY = (push.height + 15u) / 16u;
    float totalSumSq = 0.0;
    float totalTemporal = 0.0;
    float totalValid = 0.0;
    for (uint by = 0u; by < blocksY; ++by)
    {
        for (uint bx = 0u; bx < blocksX; ++bx)
        {
            const float4 partial = g_lossPartial.Load(int3(int2(bx, by), 0));
            totalSumSq += partial.x;
            totalTemporal += partial.y;
            totalValid += partial.z;
        }
    }
    const float normalizer = 3.0 * float(push.width) * float(push.height);
    const float spatial = totalSumSq / normalizer;
    float loss = spatial;
    float validPixels = 0.0;
    if (push.temporalActive != 0u && isfinite(totalValid) && totalValid > 0.0
        && isfinite(totalTemporal) && isfinite(push.temporalWeight))
    {
        const float temporalMean = totalTemporal / (3.0 * totalValid);
        const float candidate = spatial + push.temporalWeight * temporalMean;
        if (isfinite(candidate))
        {
            loss = candidate;
            validPixels = totalValid;
        }
    }
    const TrainingScalar scalar = { loss, totalSumSq, normalizer, validPixels };
    g_lossScalar[0] = scalar;
    g_lossReadout[uint2(0u, 0u)] = float4(loss, totalSumSq, normalizer, validPixels);
}
