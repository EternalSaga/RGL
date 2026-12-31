// training_dparams_reduce.comp.slang —— 阶段 3B-2b-1 dev-only 训练图反向段：dParams 固定
// 顺序二段归约（与 training_loss_reduce 同款确定性口径）。
//
// ## 确定性
//
// 单线程（workgroup 1×1×1、dispatch 1×1×1，由节点体 bodyOwned 发）按固定遍历顺序
// `for by=0..ceil(H/16)-1 { for bx=0..ceil(W/16)-1 }` 读 `training_dparams_partial` 的
// 固定槽位（每块 3 像素），依次累加 9 个字段。**没有 float 原子**、无无序并行归约 ⟹ 同输入
// 两跑逐位相同。无 clear：每个块槽位每帧被 `training_rcas_adjoint` 全量覆写，本 pass 全量
// 覆写 `training_dparams` 与 `training_dparams_readout`。
//
// ## 输出
//
//   training_dparams[0] = UpscaleTrainableParamGrads（GPU 消费值梯度；5 旋钮 + rcasConfigGrad[4]）
//   training_dparams_readout = 3×1 镜像（rgba32_sfloat；字段布局与主机 helper 单源）
//
// 绑定面：
//   0 = g_dparamsPartial（Texture2D<float4>，training_dparams_partial，sampleRead）
//   1 = g_dparams（RWStructuredBuffer<UpscaleTrainableParamGrads>，training_dparams，storageWrite）
//   2 = g_dparamsReadout（RWTexture2D<float4>，training_dparams_readout，storageImageWrite）

import upscale_params;

struct TrainingDparamsReducePush
{
    uint width;
    uint height;
};

[[vk::push_constant]] TrainingDparamsReducePush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_dparamsPartial;
[[vk::binding(1, 0)]] RWStructuredBuffer<UpscaleTrainableParamGrads> g_dparams;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_dparamsReadout;

[shader("compute")]
[numthreads(1, 1, 1)]
void main()
{
    const uint blocksX = (push.width + 15u) / 16u;
    const uint blocksY = (push.height + 15u) / 16u;
    float3 gAcc = float3(0.0, 0.0, 0.0);
    float added = 0.0;
    float minDis = 0.0;
    float cfgGrad[4] = { 0.0, 0.0, 0.0, 0.0 };
    for (uint by = 0u; by < blocksY; ++by)
    {
        for (uint bx = 0u; bx < blocksX; ++bx)
        {
            const float4 p0 = g_dparamsPartial.Load(int3(int2(bx * 3u + 0u, by), 0));
            const float4 p1 = g_dparamsPartial.Load(int3(int2(bx * 3u + 1u, by), 0));
            const float4 p2 = g_dparamsPartial.Load(int3(int2(bx * 3u + 2u, by), 0));
            gAcc += p0.xyz;
            added += p0.w;
            minDis += p1.x;
            cfgGrad[0] += p1.y;
            cfgGrad[1] += p1.z;
            cfgGrad[2] += p1.w;
            cfgGrad[3] += p2.x;
        }
    }
    UpscaleTrainableParamGrads grads;
    grads.velocityFactor = gAcc.x;
    grads.reactivenessScale = gAcc.y;
    grads.shadingChangeScale = gAcc.z;
    grads.accumulationAddedPerFrame = added;
    grads.minDisocclusionAccumulation = minDis;
    grads.rcasConfigGrad[0] = cfgGrad[0];
    grads.rcasConfigGrad[1] = cfgGrad[1];
    grads.rcasConfigGrad[2] = cfgGrad[2];
    grads.rcasConfigGrad[3] = cfgGrad[3];
    g_dparams[0] = grads;
    g_dparamsReadout[uint2(0u, 0u)] = float4(
        grads.velocityFactor, grads.reactivenessScale, grads.shadingChangeScale,
        grads.accumulationAddedPerFrame);
    g_dparamsReadout[uint2(1u, 0u)] = float4(
        grads.minDisocclusionAccumulation, grads.rcasConfigGrad[0],
        grads.rcasConfigGrad[1], grads.rcasConfigGrad[2]);
    g_dparamsReadout[uint2(2u, 0u)] = float4(grads.rcasConfigGrad[3], 0.0, 0.0, 0.0);
}
