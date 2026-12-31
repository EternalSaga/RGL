// training_reactivity_adjoint.comp.slang —— 阶段 3B-2b-2c dev-only 训练图反向段：
// pass 5 `upscale_prepare_reactivity` 的 4 旋钮参数梯度（图内 compute，K=1 detach）。
//
// ## 数学口径（重放 pass 5 的参数依赖段，前向公式单源）
//
// 前向 pass 5 对每个 LR 像素 q 产出 4 通道 mask：
//   · mask.r = finalReactiveness（运动分歧/透明度）——**参数无关**；
//   · mask.g = disocclusion——**参数无关**；
//   · mask.b = shadingChange = max(dilateRaw*reactivenessScale,
//              saturate(rawShadingChange*shadingChangeScale))（共享
//              `upscaleReactiveShadingChange`；`reactivenessScale>=0` 时与逐采样乘 scale
//              的 3×3 max 逐位等价）；
//   · mask.a = accumulation = upscaleUpdateAccumulationPure(prevAccumSample,
//              shadingChange, disocclusion, accumulationAddedPerFrame,
//              minDisocclusionAccumulation).x（复用共享 `[Differentiable]` 函数）。
//
// 反向 seed = `training_accum_dmask[q] + training_instability_dmask[q]`（**固定顺序相加**：
// pass7 低分辨率转置 + pass6 图内 adjoint 两条 mask 邻接贡献；= dL/d 存储 mask 各通道，
// 存储 rgba8 量化按 STE 视同恒等）。本 pass 把 4 个旋钮作 `bwd_diff` 可微输入、seed =
// dmask[q]，薄包装 `trainingReactivityReplay` 返回 mask 输出向量
// `(0, disocclusion, shadingChange, accumulation)`（r/g 为参数无关常数，seed 落其上
// 贡献 0；r 明确写 0 并注明，避免读错相位/假梯度）⟹ 一次 bwd 得 4 个局部参数梯度。
//
// ## 结构性零梯度（如实，不硬造非零）
//
//  · `reactivenessScale`：`g_inputReactiveMask` 是 `upscale_default_reactivity_mask`
//    （1×1 r8_unorm 清 0）⟹ rawReactive=0 ⟹ ∂mask/∂reactivenessScale ≡ 0（本刀保持前向
//    默认输入，不造非零）。
//  · `accumulationAddedPerFrame`：只进 `upscaleUpdateAccumulationPure(...).y`（写回
//    accumulationUav 的下帧状态），mask.a 是 `.x`（不含 +added）⟹ K=1 history detach 下
//    当帧梯度恒 0（TBPTT 才经跨帧 history 有贡献）。
//  · `minDisocclusionAccumulation`：只经 `lerp(A1, min(minDisocc, A1), disocclusion)`，
//    仅 disocclusion>0 的像素有非零梯度。
//  · `shadingChangeScale`：本刀主非零目标（需 rawShadingChange>0 且 shadingChange 未饱和）。
//
// ## 常数重放精度（不抄第二份公式）
//
//  · disocclusion 用**前向未量化值**（不读量化后的 mask.g）：壳层读 4 邻域原始深度，
//    纯算术调共享 `upscaleDisocclusionNeighborhood` / `upscaleDisocclusionAccumulate`
//    （与 pass5 同一对函数、同一表达式/顺序）；
//  · rawShadingChange = `g_shadingChange.SampleLevel(linearClamp, shadingChangeUv, 0).x`
//    （不乘 scale），UV 用共享 `upscaleClampUv` + `upscaleShadingChangeRenderSize` /
//    `upscaleShadingChangeMaxRenderSize`，与 pass5 同式；
//  · dilateRaw = 3×3 max of `g_inputReactiveMask.Load`（与 pass5 `dilateReactiveMasksRaw`
//    同式，scale 乘法交给共享函数）；
//  · prevAccumSample = 前向同相位 `accumulation` srv（pass5 输入相位：偶帧 `_1`、奇帧 `_2`）
//    在 `upscaleClampUv(reprojectedUv, previousFrameRenderSize, maxRenderSize)` 线性采样 +
//    `saturate`；`IsUvInside(reprojectedUv)` 门 stop-grad；
//  · `updates`/`fAccumulationQuantizeGate` 的 `no_diff(round)` 门由共享数学保持 stop-grad。
//
// ## 输出（图资源）
//
//  · `g_reactivityPartial`（`training_reactivity_partial`，render 分辨率 rgba32_sfloat）：
//    每 16×16 块固定槽位 `(gid.x, gid.y)` 写 `float4(reactivenessScale, shadingChangeScale,
//    accumulationAddedPerFrame, minDisocclusionAccumulation)` 的块部分和（组内 groupshared
//    固定树形归约，无浮点原子；同时作 dispatch sizeFrom 锚；每块全量覆写、无 clear）。
//  · 由 `training_dparams_reduce` 固定顺序归约（rcas → accum → reactivity）。
//
// ## 绑定面
//
//   0 = g_accumDmask（Texture2D<float4>，training_accum_dmask，sampleRead）
//   1 = g_inputReactiveMask（Texture2D<float>，upscale_default_reactivity_mask）
//   2 = g_reconstructedPrevNearestDepth（Texture2D<uint>，r32_uint）
//   3 = g_dilatedMotionVectors（Texture2D<float2>，rg16_sfloat）
//   4 = g_dilatedDepth（Texture2D<float>，r32_sfloat）
//   5 = g_shadingChange（Texture2D<float>，r8_unorm 半分辨率）
//   6 = g_accumulationSrv（Texture2D<float>，accumulation srv 相位，r8_unorm）
//   7 = g_reactivityPartial（RWTexture2D<float4>，training_reactivity_partial）
//   8 = g_linearClampSampler（SamplerState，与 pass5 同款线性 clamp）
//   9 = g_trainableParams（StructuredBuffer<UpscaleTrainableParams>，upscale_param_buffer）
//  10 = g_instabilityDmask（Texture2D<float4>，training_instability_dmask，sampleRead；
//       pass6 adjoint 的 mask 邻接贡献，与 g_accumDmask 固定顺序相加作 seed）
// 线程组 16×16×1；dispatch = imageExtent（training_reactivity_partial 的 render 网格）。

import upscale_params;
import upscale_common;
import upscale_math_reactivity;

struct TrainingReactivityAdjointPush
{
    uint width;
    uint height;
    int2 renderSize;
    int2 previousFrameRenderSize;
    int2 maxRenderSize;
    float4 deviceToViewDepth;
    float2 jitterOffset;
    float viewSpaceToMetersFactor;
};

[[vk::push_constant]] TrainingReactivityAdjointPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_accumDmask;
[[vk::binding(1, 0)]] Texture2D<float> g_inputReactiveMask;
[[vk::binding(2, 0)]] Texture2D<uint> g_reconstructedPrevNearestDepth;
[[vk::binding(3, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(4, 0)]] Texture2D<float> g_dilatedDepth;
[[vk::binding(5, 0)]] Texture2D<float> g_shadingChange;
[[vk::binding(6, 0)]] Texture2D<float> g_accumulationSrv;
[[vk::binding(7, 0)]] RWTexture2D<float4> g_reactivityPartial;
[[vk::binding(8, 0)]] SamplerState g_linearClampSampler;
[[vk::binding(9, 0)]] StructuredBuffer<UpscaleTrainableParams> g_trainableParams;
[[vk::binding(10, 0)]] Texture2D<float4> g_instabilityDmask;

float finiteOrZero(float v)
{
    return (isnan(v) || isinf(v)) ? 0.0 : v;
}

/// 前向 `loadReconstructedPrevDepth` 同式：uint 位模式 → float。
float loadReconstructedPrevDepth(int2 pxPos)
{
    return asfloat(g_reconstructedPrevNearestDepth.Load(int3(pxPos, 0)));
}

/// 重放 pass 5 的参数无关常数输入（非可微壳层；与 pass 5 共享同一数学/表达式）。
struct TrainingReactivityReplayInputs
{
    float dilateRawReactive;
    float rawShadingChange;
    float prevAccumSample;
    float disocclusion;
};

TrainingReactivityReplayInputs buildReactivityReplayInputs(int2 pxPos)
{
    TrainingReactivityReplayInputs r;
    const float2 uv = (float2(pxPos) + float2(0.5, 0.5)) / float2(push.renderSize);
    const float2 motionVector = g_dilatedMotionVectors.Load(int3(pxPos, 0)).xy;
    const float dilatedDepth = g_dilatedDepth.Load(int3(pxPos, 0));
    const float currentDepthViewSpace
        = upscaleGetViewSpaceDepth(push.deviceToViewDepth, dilatedDepth);

    // ① 未量化 disocclusion（同 pass 5 computeDisocclusions 的共享两段）。
    const UpscaleDisocclusionNeighborhood nb = upscaleDisocclusionNeighborhood(
        uv, motionVector, currentDepthViewSpace, push.renderSize, push.viewSpaceToMetersFactor);
    float prevDepthRaw[4];
    [MaxIters(4)]
    for (int i = 0; i < 4; ++i)
        prevDepthRaw[i] = loadReconstructedPrevDepth(nb.samplePos[i]);
    r.disocclusion = upscaleDisocclusionAccumulate(nb,
        float4(prevDepthRaw[0], prevDepthRaw[1], prevDepthRaw[2], prevDepthRaw[3]),
        currentDepthViewSpace, push.deviceToViewDepth, push.renderSize);

    // ② 3×3 raw 反应性掩膜 max（= pass 5 dilateReactiveMasksRaw）。
    float dilateRaw = 0.0;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            const int2 sampleCoord = upscaleClampLoad(pxPos, int2(x, y), push.renderSize);
            dilateRaw = max(dilateRaw, g_inputReactiveMask.Load(int3(sampleCoord, 0)));
        }
    }
    r.dilateRawReactive = dilateRaw;

    // ③ 未缩放 shadingChange raw 采样（= pass 5 sampleShadingChangeRawAtUv 的 UV/采样）。
    const float2 shadingChangeUv = upscaleClampUv(
        uv - push.jitterOffset / float2(push.renderSize),
        upscaleShadingChangeRenderSize(push.renderSize),
        upscaleShadingChangeMaxRenderSize(push.maxRenderSize));
    r.rawShadingChange = g_shadingChange.SampleLevel(g_linearClampSampler, shadingChangeUv, 0.0);

    // ④ 前向同相位上帧 accumulation 采样（IsUvInside 门 stop-grad；saturate 同前向）。
    const float2 reprojectedUv = uv + motionVector;
    float prevAccum = 0.0;
    if (upscaleIsUvInside(reprojectedUv))
    {
        const float2 reprojectedUvHw = upscaleClampUv(
            reprojectedUv, push.previousFrameRenderSize, push.maxRenderSize);
        prevAccum = saturate(g_accumulationSrv.SampleLevel(g_linearClampSampler, reprojectedUvHw, 0.0));
    }
    r.prevAccumSample = prevAccum;
    return r;
}

/// 前向 pass 5 参数依赖段的 `[Differentiable]` 薄包装（pin 2026.16 约束：bwd_diff 目标
/// 住入口单元）。4 旋钮为可微输入；常数由非可微壳层给。返回 mask 输出向量
/// `(0, disocclusion, shadingChange, accumulation)`（r/g 参数无关常数）。
[Differentiable]
float4 trainingReactivityReplay(int2 pxPos, float reactivenessScale, float shadingChangeScale,
    float accumulationAddedPerFrame, float minDisocclusionAccumulation)
{
    TrainingReactivityReplayInputs r = buildReactivityReplayInputs(pxPos);
    const float shadingChange = upscaleReactiveShadingChange(r.dilateRawReactive,
        r.rawShadingChange, reactivenessScale, shadingChangeScale);
    const float2 updated = upscaleUpdateAccumulationPure(r.prevAccumSample, shadingChange,
        r.disocclusion, accumulationAddedPerFrame, minDisocclusionAccumulation);
    return float4(0.0, r.disocclusion, shadingChange, updated.x);
}

groupshared float4 s_reactivityGrad[256];

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint3 dtid : SV_DispatchThreadID)
{
    const uint groupIndex = tid.y * 16u + tid.x;
    float4 grad = float4(0.0, 0.0, 0.0, 0.0);
    if (dtid.x < push.width && dtid.y < push.height)
    {
        const int2 q = int2(dtid.xy);
        const UpscaleTrainableParams params = g_trainableParams[0];
        DifferentialPair<float> dReact = diffPair(params.reactivenessScale, 0.0);
        DifferentialPair<float> dShading = diffPair(params.shadingChangeScale, 0.0);
        DifferentialPair<float> dAdded = diffPair(params.accumulationAddedPerFrame, 0.0);
        DifferentialPair<float> dMinDisoc = diffPair(params.minDisocclusionAccumulation, 0.0);
        // seed = pass7 mask 邻接 + pass6 mask 邻接（固定顺序相加，不交换操作数）。
        const float4 seed = g_accumDmask.Load(int3(q, 0)) + g_instabilityDmask.Load(int3(q, 0));
        bwd_diff(trainingReactivityReplay)(q, dReact, dShading, dAdded, dMinDisoc, seed);
        grad = float4(finiteOrZero(dReact.d), finiteOrZero(dShading.d),
            finiteOrZero(dAdded.d), finiteOrZero(dMinDisoc.d));
    }
    s_reactivityGrad[groupIndex] = grad;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
            s_reactivityGrad[groupIndex] += s_reactivityGrad[groupIndex + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    if (groupIndex == 0u)
        g_reactivityPartial[uint2(gid.x, gid.y)] = s_reactivityGrad[0];
}
