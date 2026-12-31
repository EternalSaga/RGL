// training_loss_reduce.comp.slang —— 阶段 3B-2a dev-only 训练 loss 段 pass 3/3：固定顺序二段归约。
//
// ## 确定性
//
// 单线程（workgroup 1×1×1、dispatch 1×1×1、由节点体 bodyOwned 发）按**固定遍历顺序**
// `for by = 0..ceil(H/16)-1 { for bx = 0..ceil(W/16)-1 }` 读 `training_loss_partial` 的
// 固定槽位 (bx,by)，依次累加求和。**没有 float 原子**、没有无序并行归约 ⟹ 同一份输入
// 两次运行逐位相同（容器/编译固定时）。无 clear 动作：每个被写的块槽位每帧都被
// `training_loss` 全量覆写，标量槽位每帧被本 pass 覆写。
//
// ## 输出
//
//   loss = totalSumSq / (3 * W * H)   （占位线性 HDR RGB L2，口径与 training_loss 同源）
//   training_loss_scalar[0]  = float4(loss, totalSumSq, 3*W*H, 0)
//   training_loss_readout(0) = float4(loss, totalSumSq, 3*W*H, 0)  （1×1 图镜像，/readback 观测用）
//
// 绑定面：
//   0 = g_lossPartial（Texture2D<float4>，training_loss_partial，sampleRead）
//   1 = g_lossScalar（RWStructuredBuffer<float4>，training_loss_scalar，storageWrite）
//   2 = g_lossReadout（RWTexture2D<float4>，training_loss_readout，storageImageWrite）
//
// 后续挂载钩子：clear/reset 表（若未来 loss 段需要保留部分和历史分量，由图的 clear 表或
// 本 pass 显式清零槽位；当前全覆写所以无需）、天空掩膜/时域项进入 training_loss 的权重。

import training_contract;

struct TrainingLossReducePush
{
    uint width;
    uint height;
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
    for (uint by = 0u; by < blocksY; ++by)
    {
        for (uint bx = 0u; bx < blocksX; ++bx)
            totalSumSq += g_lossPartial.Load(int3(int2(bx, by), 0)).x;
    }
    const float normalizer = 3.0 * float(push.width) * float(push.height);
    const float loss = totalSumSq / normalizer;
    const TrainingScalar scalar = { loss, totalSumSq, normalizer, 0.0 };
    g_lossScalar[0] = scalar;
    g_lossReadout[uint2(0u, 0u)] = float4(loss, totalSumSq, normalizer, 0.0);
}
