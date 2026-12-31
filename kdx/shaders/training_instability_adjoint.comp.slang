// training_instability_adjoint.comp.slang —— 阶段 3B-2b-2d dev-only 训练图反向段：
// pass 6 `upscale_luma_instability` 的**图内 adjoint**（K=1；消费 pass7 LR 转置产出的
// `training_accum_dluma` 种子，产 mask 邻接贡献 `training_instability_dmask` 并入 pass5 seed）。
//
// ## 数学口径（与前向 pass 6 同一份公式，纯数学复用 upscale_math_instability.slang）
//
// 前向 pass 6 对每个 render 纹素 p（`upscale_luma_instability.comp.slang::lumaInstabilityKernel`）：
//   uv = (p+0.5)/renderSize；uvCurrJit = uv + jitterOffset/renderSize；
//   uvPrevJit = uv + previousFrameJitterOffset/previousFrameRenderSize；
//   reprojectedUv = uvPrevJit + dilatedMotionVector；
//   [IsUvInside 门] → uvReactiveHw = ClampUv(uvCurrJit, renderSize, maxRenderSize) →
//   采样 mask 4 通道并 saturate → [accumulation > 0.9 门] → 曝光/当前 luma/历史 luma →
//   computeLumaInstabilityFactor（离散因子 0/1）→
//   out = upscaleLumaInstabilityWeightedFactor(factor, mv, disocc, reactive, shading)
//   = factor * velocityWeight * (1-disocc)(1-reactive)(1-shading)；门外写零。
//   `factor`（0/1 离散）、`velocityWeight`、`accumulation` 门都是 **stop-grad 常数**
//   （mask.a 只进 `>0.9` 门 ⟹ ∂out/∂accum = 0）；仅 ∂out/∂(sampled mask 的 reactive/
//   disocc/shading 三通道) 非零。出屏/门闭/factor=0 ⟹ out≡0 ⟹ 局部梯度≡0。
//
// 反向 seed = `training_accum_dluma[p]`（= dL/d(pass7 消费的 intermediate_fp16x1 纹素 p)，
// pass7 LR 转置的产物；r32_sfloat render 网格）。对每个源像素 p：
//   localGrad[p] = seed[p] * ∂out/∂(sampled mask[p])
// 其中 ∂out/∂(sampled mask) 由 `[Differentiable] trainingInstabilityWeightedReplay`
// （薄包装，规避 pin 2026.16 imported 顶层 bwd_diff bug）经 `bwd_diff` 求：
// 可微输入 = 采样后 mask 4 通道（raw，saturate 在薄包装内，与 pass7 同一口径），
// `factor`/`motionVector` 由非可微壳层重放（stop-grad 常数）。
//
// ## mask 采样的确定性 gather 转置（render→render，无 float 原子）
//
// 前向 mask 采样 UV 与 pass7 同形但源网格不同：pass 6 直接 `ClampUv((p+0.5)/renderSize +
// jitterOffset/renderSize, renderSize, maxRenderSize)`（源网格与纹理均为 renderSize）。
// 硬件 linearClamp 双线性 footprint 的转置：
//   dL/d mask_render[q] = Σ_p w(p→q) * localGrad[p]，w(p→q) = Σ_{corner→q} weight。
// 每 render 纹素 q 独立、固定顺序（p 按 y→x 升序）枚举可能命中 q 的源像素 p：
//   `t(p)=clamp((p+0.5)+jitterOffset, 0.5, render-0.5)*(render/maxRender)-0.5`；
//   q 命中 ⟺ t∈[q-1,q+1]（通用 `axisWindow` 以 upscale=render 调用，左右各 1 margin；
//   权重 `bilinearWeightToTexel` 与 pass7 转置共享 `training_math_transpose.slang`）。
// 窗口只会多不会少；多余 p 的 w=0 不累加。无 float 原子、两跑逐位确定。
//
// ## 输出（图资源）
//
//   · `g_dmask`（`training_instability_dmask`，render 网格 rgba32_sfloat）：dL/d mask_render
//     （4 通道；accumulation 通道恒 0，见上）→ 由 `training_reactivity_adjoint` 与
//     `training_accum_dmask` **固定顺序相加**作 pass5 重放的 seed。
//   · 无 clear：每个有效 render 纹素全量覆写（门闭/factor=0 也写 0）。
//   · 本 pass 不消费任何 `UpscaleTrainableParams`（不产 dparams partial）。
//
// ## 绑定面
//
//   0 = g_inputExposure（Texture2D<float>，upscale_default_exposure，0 回落 1.0）
//   1 = g_dilatedReactiveMasks（Texture2D<float4>，rgba8_unorm，实际尺寸 = renderSize）
//   2 = g_dilatedMotionVectors（Texture2D<float2>，rg16_sfloat，texelFetch）
//   3 = g_lumaHistorySrv（Texture2D<float4>，luma_history 相位 srv，rgba16_sfloat）
//   4 = g_currentLuma（Texture2D<float>，luma 相位 srv，r16_sfloat）
//   5 = g_dseed（Texture2D<float>，training_accum_dluma，r32_sfloat，sampleRead）
//   6 = g_dmask（RWTexture2D<float4>，training_instability_dmask，storageImageWrite）
//   7 = g_linearClampSampler（SamplerState，与 pass 6 同款线性 clamp）
// 线程组 8×8×1；dispatch = imageExtent（training_instability_dmask 的 render 网格）。
//
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// Shell/math derive from FidelityFX SDK v1.1.4 (commit c6efa6b) FSR3-upscaler
// (`ffx_fsr3upscaler_luma_instability.h`), ported to fp32 analytic Slang.

import upscale_params;
import upscale_common;
import upscale_math_instability;
import training_math_transpose;

/// pass 6 前向 push 的子集（6 字段；字段名/类型与前向同名同语义，节点体从
/// `UpscaleFrameParityState::constants` 单源填；不抄第二份常量）。
struct TrainingInstabilityAdjointPush
{
    uint width;
    uint height;
    int2 renderSize;
    int2 previousFrameRenderSize;
    int2 maxRenderSize;
    float2 jitterOffset;
    float2 previousFrameJitterOffset;
    float deltaPreExposure;
};

[[vk::push_constant]] TrainingInstabilityAdjointPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(1, 0)]] Texture2D<float4> g_dilatedReactiveMasks;
[[vk::binding(2, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(3, 0)]] Texture2D<float4> g_lumaHistorySrv;
[[vk::binding(4, 0)]] Texture2D<float> g_currentLuma;
[[vk::binding(5, 0)]] Texture2D<float> g_dseed;
[[vk::binding(6, 0)]] RWTexture2D<float4> g_dmask;
[[vk::binding(7, 0)]] SamplerState g_linearClampSampler;

/// 非有限局部导数归零（只对 non-finite 生效；正常像素不变）。
float finiteOrZero(float v)
{
    return (isnan(v) || isinf(v)) ? 0.0 : v;
}

float4 finiteOrZero(float4 v)
{
    return float4(finiteOrZero(v.x), finiteOrZero(v.y), finiteOrZero(v.z),
        finiteOrZero(v.w));
}

// ── 与前向 pass 6 同式的绑定层 shell ─────────────────────────────────────────────

/// vendor `Exposure`：1×1 曝光纹理读 .x，0 回落 1.0。
float exposure()
{
    float value = g_inputExposure.Load(int3(0, 0, 0));
    if (value == 0.0)
        value = 1.0;
    return value;
}

/// vendor `LoadDilatedMotionVector`（texelFetch .xy）。
float2 loadDilatedMotionVector(int2 pxPos)
{
    return g_dilatedMotionVectors.Load(int3(pxPos, 0)).xy;
}

/// vendor `SampleDilatedReactiveMasks`：`textureLod(linearClamp, uv, 0)`。
float4 sampleDilatedReactiveMasks(float2 uv)
{
    return g_dilatedReactiveMasks.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `SampleCurrentLuma`：`textureLod(linearClamp, uv, 0).r`。
float sampleCurrentLuma(float2 uv)
{
    return g_currentLuma.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `SampleLumaHistory`：`textureLod(linearClamp, uv, 0)`。
float4 sampleLumaHistory(float2 uv)
{
    return g_lumaHistorySrv.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// 源像素 p 的 mask 采样 UV（= 前向 pass 6 `uvReactiveHw` 单源公式）。
float2 maskUvForSourcePixel(int2 p)
{
    const float2 uv = (float2(p) + float2(0.5, 0.5)) / float2(push.renderSize);
    const float2 uvCurrJit = uv + push.jitterOffset / float2(push.renderSize);
    return upscaleClampUv(uvCurrJit, push.renderSize, push.maxRenderSize);
}

// ── 前向 pass 6 的 stop-grad 常数重放（factor 0/1；与 pass 6 逐表达式一致）─────────

/// 重放前向 pass 6 的离散 luma 不稳定因子（0/1）：出屏/门闭/历史最老槽为 0 时 0。
/// 全部输入取前向同一批纹理与同一 sampler（同 UV 采样），逐位等于前向计算。
float replayInstabilityFactor(int2 p)
{
    const float2 uv = (float2(p) + float2(0.5, 0.5)) / float2(push.renderSize);
    const float2 uvCurrJit = uv + push.jitterOffset / float2(push.renderSize);
    const float2 uvPrevJit
        = uv + push.previousFrameJitterOffset / float2(push.previousFrameRenderSize);
    const float2 mv = loadDilatedMotionVector(p);
    const float2 reprojectedUv = uvPrevJit + mv;
    if (!upscaleIsUvInside(reprojectedUv))
        return 0.0;
    const float2 uvHw = upscaleClampUv(uvCurrJit, push.renderSize, push.maxRenderSize);
    const float accumulation = saturate(sampleDilatedReactiveMasks(uvHw)[kAccumulationChannel]);
    if (!(accumulation > kLumaInstabilityAccumulationThreshold))
        return 0.0;
    const float exposureValue = exposure();
    const float currentFrameLuma = sampleCurrentLuma(uvHw) * exposureValue;
    const float2 reprojectedUvHw
        = upscaleClampUv(reprojectedUv, push.previousFrameRenderSize, push.maxRenderSize);
    UpscaleLumaInstabilityData data;
    data.lumaInstabilityFactor = 0.0;
    data.lumaHistory
        = sampleLumaHistory(reprojectedUvHw) * push.deltaPreExposure * exposureValue;
    data = computeLumaInstabilityFactor(data, currentFrameLuma, exposureValue);
    return data.lumaInstabilityFactor;
}

/// 前向加权因子的可微薄包装（pin 2026.16 约束：bwd_diff 目标住本入口单元）。
/// 可微输入 = 采样后 mask 4 通道（raw；saturate 在内部，与 pass 7 重放同口径）；
/// `factor`/`motionVector` 由非可微壳层重放（stop-grad 常数）。输出 = 前向写
/// intermediate_fp16x1 的加权因子（存储 r16 量化按 STE 视同恒等）。
[Differentiable]
float trainingInstabilityWeightedReplay(int2 p, float4 maskSample)
{
    const float factor = replayInstabilityFactor(p);
    const float2 motionVector = loadDilatedMotionVector(p);
    const float reactiveMask = saturate(maskSample[kReactiveChannel]);
    const float disocclusion = saturate(maskSample[kDisocclusionChannel]);
    const float shadingChange = saturate(maskSample[kScShadingChangeChannel]);
    return upscaleLumaInstabilityWeightedFactor(factor, motionVector, disocclusion,
        reactiveMask, shadingChange);
}

/// 源像素 p 的局部梯度（seed[p] * ∂out_p/∂sampled mask_p）乘转置权重 w（w==0 直接跳过）。
float4 instabilityContribution(int2 p, float w)
{
    if (w == 0.0)
        return float4(0.0, 0.0, 0.0, 0.0);
    const float factor = replayInstabilityFactor(p);
    if (factor == 0.0)
        return float4(0.0, 0.0, 0.0, 0.0);
    const float seed = g_dseed.Load(int3(p, 0));
    if (seed == 0.0)
        return float4(0.0, 0.0, 0.0, 0.0);
    const float4 maskSample = sampleDilatedReactiveMasks(maskUvForSourcePixel(p));
    DifferentialPair<float4> dMask = diffPair(maskSample, float4(0.0, 0.0, 0.0, 0.0));
    bwd_diff(trainingInstabilityWeightedReplay)(p, dMask, seed);
    return w * finiteOrZero(dMask.d);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= push.width || dtid.y >= push.height)
        return;
    const int2 q = int2(dtid.xy);
    const float rX = float(push.renderSize.x);
    const float rY = float(push.renderSize.y);
    const float mX = float(push.maxRenderSize.x);
    const float mY = float(push.maxRenderSize.y);
    int loX, hiX, loY, hiY;
    // 源网格 = 纹理 = renderSize（render→render）：axisWindow 的 upscale 参数取 render。
    axisWindow(float(q.x), push.jitterOffset.x, rX, rX, mX, loX, hiX);
    axisWindow(float(q.y), push.jitterOffset.y, rY, rY, mY, loY, hiY);
    float4 acc = float4(0.0, 0.0, 0.0, 0.0);
    for (int py = loY; py <= hiY; ++py)
    {
        for (int px = loX; px <= hiX; ++px)
        {
            const int2 p = int2(px, py);
            const float w = bilinearWeightToTexel(maskUvForSourcePixel(p), push.renderSize, q);
            if (w != 0.0)
                acc += instabilityContribution(p, w);
        }
    }
    g_dmask[q] = finiteOrZero(acc);
}
