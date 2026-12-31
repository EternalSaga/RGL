// training_dparams_reduce.comp.slang —— 阶段 3B-2b-1/3B-2b-2b/3B-2b-2c dev-only 训练图
// 反向段：dParams 固定顺序三段归约（与 training_loss_reduce 同款确定性口径）。
//
// ## 确定性（固定顺序写死、无原子）
//
// 单线程（workgroup 1×1×1、dispatch 1×1×1，由节点体 bodyOwned 发）：
//   1. 按固定遍历顺序 `for by=0..ceil(H/16)-1 { for bx=0..ceil(W/16)-1 }` 读
//      `training_dparams_partial`（`training_rcas_adjoint` 写）的固定槽位（每块 3 像素），
//      累加 rcas velocity 块与 rcasConfigGrad[0..3]；
//   2. 同一固定遍历顺序读 `training_accum_partial`（`training_accum_adjoint` 写）的每块
//      1 槽位（.x = pass7 velocityFactor 块部分和）；
//   3. 按 render 块网格固定遍历顺序读 `training_reactivity_partial`
//      （`training_reactivity_adjoint` 写）的每块 1 槽位（float4 = 4 旋钮块部分和）；
//   4. 合字段：`velocityFactor = rcas 部分和 + accum 部分和`（先后顺序写死）；
//      `reactivenessScale / shadingChangeScale / accumulationAddedPerFrame /
//      minDisocclusionAccumulation` 来自 reactivity 部分和；`rcasConfigGrad[0..3]`
//      来自 rcas 部分和。
// **没有 float 原子**、无无序并行归约 ⟹ 同输入两跑逐位相同。无 clear：三枚 partial 的块槽位
// 每帧被各自生产者全量覆写，本 pass 全量覆写 `training_dparams` 与
// `training_dparams_readout`。
//
// ## 输出
//
//   training_dparams[0] = UpscaleTrainableParamGrads（GPU 消费值梯度；5 旋钮 + rcasConfigGrad[4]）
//     · velocityFactor 来自 rcas partial + accum partial（保持既有顺序/值）
//     · 4 旋钮梯度来自 reactivity partial（含结构性 0 字段如实保留）
//     · rcasConfigGrad[0..3] 来自 rcas adjoint；[1..3] 当前恒 0
//   training_dparams_readout = 3×1 镜像（rgba32_sfloat；字段布局与主机 helper 单源）
//
// 绑定面：
//   0 = g_dparamsPartial（Texture2D<float4>，training_dparams_partial，sampleRead）
//   1 = g_dparams（RWStructuredBuffer<UpscaleTrainableParamGrads>，training_dparams，storageWrite）
//   2 = g_dparamsReadout（RWTexture2D<float4>，training_dparams_readout，storageImageWrite）
//   3 = g_accumPartial（Texture2D<float4>，training_accum_partial，sampleRead）
//   4 = g_reactivityPartial（Texture2D<float4>，training_reactivity_partial，sampleRead）

import upscale_params;

struct TrainingDparamsReducePush
{
    uint width;
    uint height;
    uint renderWidth;
    uint renderHeight;
};

[[vk::push_constant]] TrainingDparamsReducePush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_dparamsPartial;
[[vk::binding(1, 0)]] RWStructuredBuffer<UpscaleTrainableParamGrads> g_dparams;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_dparamsReadout;
[[vk::binding(3, 0)]] Texture2D<float4> g_accumPartial;
[[vk::binding(4, 0)]] Texture2D<float4> g_reactivityPartial;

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
    // 1) training_rcas_adjoint 的块部分和（固定顺序；gAcc.x 保持既有 velocity 累加序）。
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
    // 2) training_accum_adjoint 的 velocityFactor 块部分和（同一固定遍历顺序）。
    float accumVelocity = 0.0;
    for (uint by = 0u; by < blocksY; ++by)
    {
        for (uint bx = 0u; bx < blocksX; ++bx)
            accumVelocity += g_accumPartial.Load(int3(int2(bx, by), 0)).x;
    }
    // 3) training_reactivity_adjoint 的 4 旋钮块部分和（render 块网格、固定顺序）。
    const uint renderBlocksX = (push.renderWidth + 15u) / 16u;
    const uint renderBlocksY = (push.renderHeight + 15u) / 16u;
    float4 reactivityGrad = float4(0.0, 0.0, 0.0, 0.0);
    for (uint by = 0u; by < renderBlocksY; ++by)
    {
        for (uint bx = 0u; bx < renderBlocksX; ++bx)
            reactivityGrad += g_reactivityPartial.Load(int3(int2(bx, by), 0));
    }
    UpscaleTrainableParamGrads grads;
    // 4) 固定顺序合字段。
    grads.velocityFactor = gAcc.x + accumVelocity;
    grads.reactivenessScale = reactivityGrad.x;
    grads.shadingChangeScale = reactivityGrad.y;
    grads.accumulationAddedPerFrame = reactivityGrad.z;
    grads.minDisocclusionAccumulation = reactivityGrad.w;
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
