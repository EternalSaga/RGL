// upscale_grad_entry.comp.slang —— 阶段 3 小步 I 的 dev-only **反向入口编译门**（不进
// 交付构建）：把 8 个自家上采样 pass 的连续数学代表函数用 `bwd_diff` 串起来编到 SPIR-V，
// 证明 `[Differentiable]` 注解不是口头承诺。只被 `tools/upscale_grad_check.py` 用本仓
// SLANG_FLAGS（build/kdx/generated_shaders/shader_recipes.tsv 的 #COMMON 行）编译。
//
// 覆盖清单（8 pass 各至少一个代表函数；共享纯数学在 kdx/shaders/upscale_common.slang，
// pass 专属纯数学在 kdx/shaders/upscale_math_*.slang）：
//   1 prepare_inputs          : upscaleGetViewSpaceDepthInMeters / upscaleReconstructedDepthMvPxThreshold /
//                               upscaleGet4KVelocity / upscaleRgbToLuma
//   2 luma_pyramid            : upscaleLogLumaClamped / upscaleSmoothAutoExposureLogLuma /
//                               upscaleAutoExposureFromLavg / upscaleSpdReduce4
//   3 shading_change_pyramid  : computeMinimumDifference（含 sortSet/compareSwapSample）
//   4 shading_change          : upscaleShadingChangeSample / upscaleShadingChangeValue
//   5 prepare_reactivity      : upscaleUpdateAccumulationPure /
//                               upscaleDisocclusionSaturate / upscaleMotionDivergenceFactor /
//                               upscaleClampUv / upscaleBilinearWeights
//   6 luma_instability        : computeLumaInstabilityFactor /
//                               upscaleLumaInstabilityWeightedFactor
//   7 accumulate_sharpen      : lanczos2Resample / computeMaxKernelWeight /
//                               computeBaseAccumulationWeight / updateLockStatus / rectifyHistory /
//                               accumulateColorAndWeight / upscalePrepareColor /
//                               upscaleRectificationBox{AddInitialSample,AddSample,ComputeVarianceBoxData}
//   8 rcas                    : upscaleRcasLuma2 / upscaleRcasNoiseResidual /
//                               upscaleRcasNoiseFactor / upscaleRcasRingLobe /
//                               upscaleRcasResolve / upscaleRcasFilterColors

import upscale_common;
import upscale_math_shading_change;
import upscale_math_instability;
import upscale_math_reactivity;
import upscale_math_accumulate;
import upscale_math_rcas;

[[vk::binding(0, 0)]] RWStructuredBuffer<float> g_gradSink;

// 探针本地薄包装：规避 Slang 2026.16「同一顶层函数内既直接 bwd_diff(callee) 又经
// bwd_diff(outer) 间接链到 callee 时间接链导数丢成 0」bug（与梯度探针同一条实测）。
[Differentiable]
float gdGetViewSpaceDepthInMeters(float4 a, float b, float c)
{ return upscaleGetViewSpaceDepthInMeters(a, b, c); }
[Differentiable]
float gdReconstructedDepthMvPxThreshold(float x)
{ return upscaleReconstructedDepthMvPxThreshold(x); }
[Differentiable]
float gdGet4KVelocity(float2 mv) { return upscaleGet4KVelocity(mv); }
[Differentiable]
float gdRgbToLuma(float3 rgb) { return upscaleRgbToLuma(rgb); }
[Differentiable]
float gdLogLumaClamped(float luma) { return upscaleLogLumaClamped(luma); }
[Differentiable]
float gdSmoothAutoExposureLogLuma(float a, float b, float c)
{ return upscaleSmoothAutoExposureLogLuma(a, b, c); }
[Differentiable]
float gdAutoExposureFromLavg(float x) { return upscaleAutoExposureFromLavg(x); }
[Differentiable]
float4 gdSpdReduce4(float4 a, float4 b, float4 c, float4 d)
{ return upscaleSpdReduce4(a, b, c, d); }
[Differentiable]
float gdComputeMinimumDifference(UpscaleSampleSet a, UpscaleSampleSet b)
{ return computeMinimumDifference(a, b); }
[Differentiable]
float gdShadingChangeSample(float2 s) { return upscaleShadingChangeSample(s); }
[Differentiable]
float gdShadingChangeValue(UpscaleShadingChangeLumaInfo info, float scale)
{ return upscaleShadingChangeValue(info, scale); }
[Differentiable]
float2 gdUpdateAccumulationPure(float a, float b, float c, float d, float e)
{ return upscaleUpdateAccumulationPure(a, b, c, d, e); }
[Differentiable]
float gdDisocclusionSaturate(float a, float b) { return upscaleDisocclusionSaturate(a, b); }
[Differentiable]
float gdMotionDivergenceFactor(float a, float b, float c, float d)
{ return upscaleMotionDivergenceFactor(a, b, c, d); }
[Differentiable]
float2 gdClampUv(float2 uv, int2 ts, int2 rs) { return upscaleClampUv(uv, ts, rs); }
[Differentiable]
float4 gdBilinearWeights(float2 uv, int2 s) { return upscaleBilinearWeights(uv, s); }
[Differentiable]
UpscaleLumaInstabilityData gdComputeLumaInstabilityFactor(UpscaleLumaInstabilityData d,
    float cur, float expo) { return computeLumaInstabilityFactor(d, cur, expo); }
[Differentiable]
float gdLumaInstabilityWeightedFactor(float f, float2 mv, float d, float r, float s)
{ return upscaleLumaInstabilityWeightedFactor(f, mv, d, r, s); }

// 阶段 3B-2b-2d：pass6 adjoint 的 mask 通道链（raw 采样 mask → saturate → 加权因子）。
[Differentiable]
float gdInstabilityAdjointChain(float factor, float2 motionVector, float4 maskSample)
{
    const float reactiveMask = saturate(maskSample[0]);
    const float disocclusion = saturate(maskSample[1]);
    const float shadingChange = saturate(maskSample[2]);
    return upscaleLumaInstabilityWeightedFactor(factor, motionVector, disocclusion,
        reactiveMask, shadingChange);
}
[Differentiable]
float4 gdLanczos2Resample(float4 c0, float4 c1, float4 c2, float4 c3, float t)
{ return lanczos2Resample(c0, c1, c2, c3, t); }
[Differentiable]
float gdComputeMaxKernelWeight(float x) { return computeMaxKernelWeight(x); }
[Differentiable]
float3 gdPrepareColor(float3 c, float e) { return upscalePrepareColor(c, e); }
[Differentiable]
UpscaleRectificationBox gdRectBoxAddInitialSample(UpscaleRectificationBox b, float3 c,
    float w) { return upscaleRectificationBoxAddInitialSample(b, c, w); }
[Differentiable]
UpscaleRectificationBox gdRectBoxAddSample(bool init, UpscaleRectificationBox b, float3 c,
    float w) { return upscaleRectificationBoxAddSample(init, b, c, w); }
[Differentiable]
UpscaleRectificationBox gdRectBoxComputeVarianceBoxData(UpscaleRectificationBox b)
{ return upscaleRectificationBoxComputeVarianceBoxData(b); }
[Differentiable]
void gdComputeBaseAccumulationWeight(const AccumulatePassParams p, float vf,
    inout AccumulatePassData d) { computeBaseAccumulationWeight(p, vf, d); }
[Differentiable]
void gdUpdateLockStatus(const AccumulatePassParams p, inout AccumulatePassData d,
    float nl, float jc) { updateLockStatus(p, d, nl, jc); }
[Differentiable]
void gdRectifyHistory(const AccumulatePassParams p, inout AccumulatePassData d)
{ rectifyHistory(p, d); }
[Differentiable]
void gdAccumulateColorAndWeight(const AccumulatePassParams p, inout AccumulatePassData d)
{ accumulateColorAndWeight(p, d); }
// 3B-2b-2a：pass 7 纯算术下沉后的薄包装（入口只做本地包装，共享数学仍在
// upscale_math_accumulate.slang；规避 pin 2026.16 imported 顶层 bwd_diff bug）。
[Differentiable]
float gdComputeKernelBiasWeight(const AccumulatePassParams p, const AccumulatePassData d)
{ return computeKernelBiasWeight(p, d); }
[Differentiable]
float gdComputeKernelBias(float downscaleFactorX, const AccumulatePassParams p,
    const AccumulatePassData d)
{ return computeKernelBias(downscaleFactorX, p, d); }
[Differentiable]
void gdAccumulateUpsampledSample(float3 c, float2 o, float kb, float onScreen, bool init,
    inout AccumulatePassData d)
{ accumulateUpsampledSample(c, o, kb, onScreen, init, d); }
[Differentiable]
float gdComputeUpsampledBoxSampleWeight(float2 o, float onScreen)
{ return computeUpsampledBoxSampleWeight(o, onScreen); }
[Differentiable]
float3 gdNormalizeInitialUpsampleSample(float3 c)
{ return normalizeInitialUpsampleSample(c); }
[Differentiable]
void gdFinalizeUpsampledColorAndWeight(bool init, inout AccumulatePassData d)
{ finalizeUpsampledColorAndWeight(init, d); }
[Differentiable]
void gdApplyReprojectedHistoryColor(float4 h, float delta, float expo,
    inout AccumulatePassData d)
{ applyReprojectedHistoryColor(h, delta, expo, d); }
[Differentiable]
float2 gdComputeHrUv(float2 p, float2 s) { return computeHrUv(p, s); }
[Differentiable]
float2 gdComputeLrUvJittered(float2 hr, float2 j, float2 rs)
{ return computeLrUvJittered(hr, j, rs); }
[Differentiable]
float2 gdComputeReprojectedHrUv(float2 hr, float2 mv)
{ return computeReprojectedHrUv(hr, mv); }
[Differentiable]
float gdComputeAccumulationQuantizeGate(float a)
{ return computeAccumulationQuantizeGate(a); }
[Differentiable]
float3 gdUnexposeHistoryColor(float3 c, float e) { return unexposeHistoryColor(c, e); }

// 3B-2b-2a 下沉链薄包装：velocityFactor → fHistoryWeight → kernelBias → Lanczos 权重 →
// upsample 累加/finalize → accumulateColorAndWeight → 输出。
[Differentiable]
float gdKernelBiasChain(float velocityFactor, float accumulation, float velocity4K,
    float disocclusion, float shadingChange, float downscaleFactorX)
{
    AccumulatePassParams p;
    p.iPxHrPos = int2(0, 0);
    p.fHrUv = float2(0.5, 0.5);
    p.fLrUvJittered = float2(0.5, 0.5);
    p.fLrUv_HwSampler = float2(0.5, 0.5);
    p.fMotionVector = float2(0.0, 0.0);
    p.fReprojectedHrUv = float2(0.5, 0.5);
    p.f4KVelocity = velocity4K;
    p.fDisocclusion = disocclusion;
    p.fReactiveMask = 0.0;
    p.fShadingChange = shadingChange;
    p.fAccumulation = accumulation;
    p.fLumaInstabilityFactor = 0.0;
    p.fFarthestDepthInMeters = 0.0;
    p.bIsExistingSample = true;
    p.bIsNewSample = false;
    AccumulatePassData d;
    d.clippingBox.boxCenter = float3(0.0, 0.0, 0.0);
    d.clippingBox.boxVec = float3(0.0, 0.0, 0.0);
    d.clippingBox.aabbMin = float3(0.0, 0.0, 0.0);
    d.clippingBox.aabbMax = float3(0.0, 0.0, 0.0);
    d.clippingBox.fBoxCenterWeight = 0.0;
    d.fUpsampledColor = float3(0.0, 0.0, 0.0);
    d.fUpsampledWeight = 0.0;
    d.fHistoryColor = float3(0.0, 0.0, 0.0);
    d.fHistoryWeight = 0.0;
    d.fLock = 0.0;
    d.fLockContributionThisFrame = 0.0;

    computeBaseAccumulationWeight(p, velocityFactor, d);
    const float kernelBias = computeKernelBias(downscaleFactorX, p, d);
    const float3 sampleColor = float3(0.8, 0.6, 0.4);
    accumulateUpsampledSample(sampleColor, float2(0.1, -0.2), kernelBias, 1.0, false, d);
    d.clippingBox = upscaleRectificationBoxAddInitialSample(d.clippingBox, sampleColor, 1.0);
    d.clippingBox = upscaleRectificationBoxAddSample(false, d.clippingBox,
        sampleColor + float3(0.01, 0.02, -0.01), 0.5);
    finalizeUpsampledColorAndWeight(false, d);
    d.fHistoryColor = upscaleRgbToYCoCg(float3(1.5, 0.6, 0.25));
    accumulateColorAndWeight(p, d);
    return dot(float3(0.37, -0.61, 0.83), d.fHistoryColor);
}
[Differentiable]
float gdRcasLuma2(float3 c) { return upscaleRcasLuma2(c); }
[Differentiable]
float gdRcasNoiseResidual(float b, float d, float e, float f, float h)
{ return upscaleRcasNoiseResidual(b, d, e, f, h); }
[Differentiable]
float gdRcasNoiseFactor(float b, float d, float e, float f, float h)
{ return upscaleRcasNoiseFactor(b, d, e, f, h); }
[Differentiable]
float gdRcasRingLobe(float3 b, float3 d, float3 f, float3 h, float cfg, float nz)
{ return upscaleRcasRingLobe(b, d, f, h, cfg, nz); }
[Differentiable]
float3 gdRcasResolve(float3 b, float3 d, float3 e, float3 f, float3 h, float lobe)
{ return upscaleRcasResolve(b, d, e, f, h, lobe); }
[Differentiable]
float3 gdRcasFilterColors(float3 b, float3 d, float3 e, float3 f, float3 h, float cfg)
{ return upscaleRcasFilterColors(b, d, e, f, h, cfg); }

[shader("compute")]
[numthreads(1, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    float sink = 0.0;

    // 1 prepare_inputs
    {
        DifferentialPair<float4> dDepth = diffPair(
            float4(0.05, 900.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float> dDev = diffPair(0.35, 0.0);
        DifferentialPair<float> dFac = diffPair(100.0, 0.0);
        bwd_diff(gdGetViewSpaceDepthInMeters)(dDepth, dDev, dFac, 1.0);
        sink += dDev.d + dDepth.d.y + dFac.d;

        DifferentialPair<float> dNdm = diffPair(42.0, 0.0);
        bwd_diff(gdReconstructedDepthMvPxThreshold)(dNdm, 1.0);
        sink += dNdm.d;

        DifferentialPair<float2> dMv = diffPair(float2(0.01, -0.02), float2(0.0, 0.0));
        bwd_diff(gdGet4KVelocity)(dMv, 1.0);
        sink += dMv.d.x + dMv.d.y;

        DifferentialPair<float3> dRgb = diffPair(float3(0.2, 0.4, 0.7), float3(0.0, 0.0, 0.0));
        bwd_diff(gdRgbToLuma)(dRgb, 1.0);
        sink += dRgb.d.x + dRgb.d.y + dRgb.d.z;
    }

    // 2 luma_pyramid
    {
        DifferentialPair<float> dLuma = diffPair(0.35, 0.0);
        bwd_diff(gdLogLumaClamped)(dLuma, 1.0);
        sink += dLuma.d;

        DifferentialPair<float> dCurLog = diffPair(-1.2, 0.0);
        DifferentialPair<float> dPrevLog = diffPair(-1.1, 0.0);
        DifferentialPair<float> dDt = diffPair(0.016, 0.0);
        bwd_diff(gdSmoothAutoExposureLogLuma)(dCurLog, dPrevLog, dDt, 1.0);
        sink += dCurLog.d + dPrevLog.d + dDt.d;

        DifferentialPair<float> dLavg = diffPair(-1.0, 0.0);
        bwd_diff(gdAutoExposureFromLavg)(dLavg, 1.0);
        sink += dLavg.d;

        DifferentialPair<float4> dV0 = diffPair(float4(0.2, 0.3, 0.4, 0.5), float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float4> dV1 = diffPair(float4(0.4, 0.5, 0.6, 0.7), float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float4> dV2 = diffPair(float4(0.1, 0.2, 0.3, 0.4), float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float4> dV3 = diffPair(float4(0.6, 0.7, 0.8, 0.9), float4(0.0, 0.0, 0.0, 0.0));
        bwd_diff(gdSpdReduce4)(dV0, dV1, dV2, dV3, float4(1.0, 1.0, 1.0, 1.0));
        sink += dV0.d.x + dV1.d.y + dV2.d.z + dV3.d.w;
    }

    // 3 shading_change_pyramid
    {
        UpscaleSampleSet s0;
        s0.samples[0] = 0.10; s0.samples[1] = 0.22; s0.samples[2] = 0.41;
        s0.samples[3] = 0.63; s0.samples[4] = 0.88;
        UpscaleSampleSet s1;
        s1.samples[0] = 0.12; s1.samples[1] = 0.25; s1.samples[2] = 0.44;
        s1.samples[3] = 0.59; s1.samples[4] = 0.91;
        DifferentialPair<UpscaleSampleSet> ds0 = diffPair(s0);
        DifferentialPair<UpscaleSampleSet> ds1 = diffPair(s1);
        bwd_diff(gdComputeMinimumDifference)(ds0, ds1, 1.0);
        sink += ds0.d.samples[0] + ds0.d.samples[4] + ds1.d.samples[2];
    }

    // 4 shading_change
    {
        DifferentialPair<float2> dSample = diffPair(float2(0.3, -0.7), float2(0.0, 0.0));
        bwd_diff(gdShadingChangeSample)(dSample, 1.0);
        sink += dSample.d.x + dSample.d.y;

        UpscaleShadingChangeLumaInfo info;
        info.samples[0] = 0.12; info.samples[1] = 0.34; info.samples[2] = 0.21;
        DifferentialPair<UpscaleShadingChangeLumaInfo> dInfo = diffPair(info);
        DifferentialPair<float> dScale = diffPair(1.0, 0.0);
        bwd_diff(gdShadingChangeValue)(dInfo, dScale, 1.0);
        sink += dScale.d + dInfo.d.samples[0] + dInfo.d.samples[1] + dInfo.d.samples[2];
    }

    // 5 prepare_reactivity
    {
        DifferentialPair<float> dAcc = diffPair(0.5, 0.0);
        DifferentialPair<float> dSc = diffPair(0.2, 0.0);
        DifferentialPair<float> dDisocc = diffPair(0.3, 0.0);
        DifferentialPair<float> dAdded = diffPair(0.05, 0.0);
        DifferentialPair<float> dMinDisocc = diffPair(0.1, 0.0);
        bwd_diff(gdUpdateAccumulationPure)(dAcc, dSc, dDisocc, dAdded, dMinDisocc,
            float2(1.0, 1.0));
        sink += dAcc.d + dSc.d + dDisocc.d + dAdded.d + dMinDisocc.d;

        DifferentialPair<float> dSep = diffPair(0.001, 0.0);
        DifferentialPair<float> dDiff = diffPair(0.02, 0.0);
        bwd_diff(gdDisocclusionSaturate)(dSep, dDiff, 1.0);
        sink += dSep.d + dDiff.d;

        DifferentialPair<float> dNucleus = diffPair(5.0, 0.0);
        DifferentialPair<float> dCurrent = diffPair(7.0, 0.0);
        DifferentialPair<float> dReprojVel = diffPair(1.5, 0.0);
        DifferentialPair<float> dVel = diffPair(2.0, 0.0);
        bwd_diff(gdMotionDivergenceFactor)(dNucleus, dCurrent, dReprojVel, dVel, 1.0);
        sink += dNucleus.d + dCurrent.d + dReprojVel.d + dVel.d;

        DifferentialPair<float2> dUv = diffPair(float2(0.33, 0.47), float2(0.0, 0.0));
        bwd_diff(gdClampUv)(dUv, int2(1920, 1080), int2(3840, 2160), 1.0);
        sink += dUv.d.x + dUv.d.y;

        DifferentialPair<float2> dUvW = diffPair(float2(0.33, 0.47), float2(0.0, 0.0));
        bwd_diff(gdBilinearWeights)(dUvW, int2(1920, 1080), float4(1.0, 1.0, 1.0, 1.0));
        sink += dUvW.d.x + dUvW.d.y;
    }

    // 6 luma_instability
    {
        UpscaleLumaInstabilityData d;
        d.lumaHistory = float4(0.50, 0.48, 0.52, 0.47);
        d.lumaInstabilityFactor = 0.0;
        DifferentialPair<UpscaleLumaInstabilityData> dd = diffPair(d);
        DifferentialPair<float> dCurrent = diffPair(0.55, 0.0);
        DifferentialPair<float> dExposure = diffPair(1.0, 0.0);
        UpscaleLumaInstabilityData seed;
        seed.lumaHistory = float4(1.0, 1.0, 1.0, 1.0);
        seed.lumaInstabilityFactor = 1.0;
        bwd_diff(gdComputeLumaInstabilityFactor)(dd, dCurrent, dExposure, seed);
        sink += dd.d.lumaHistory.x + dd.d.lumaInstabilityFactor + dCurrent.d + dExposure.d;

        DifferentialPair<float> dFactor = diffPair(0.7, 0.0);
        DifferentialPair<float2> dMv = diffPair(float2(0.004, 0.002), float2(0.0, 0.0));
        DifferentialPair<float> dDisoc = diffPair(0.1, 0.0);
        DifferentialPair<float> dReactive = diffPair(0.2, 0.0);
        DifferentialPair<float> dShading = diffPair(0.3, 0.0);
        bwd_diff(gdLumaInstabilityWeightedFactor)(dFactor, dMv, dDisoc, dReactive, dShading, 1.0);
        sink += dFactor.d + dMv.d.x + dMv.d.y + dDisoc.d + dReactive.d + dShading.d;

        DifferentialPair<float> dFactor2 = diffPair(0.7, 0.0);
        DifferentialPair<float2> dMv2 = diffPair(float2(0.004, 0.002), float2(0.0, 0.0));
        DifferentialPair<float4> dMask = diffPair(float4(0.2, 0.1, 0.3, 0.5),
            float4(0.0, 0.0, 0.0, 0.0));
        bwd_diff(gdInstabilityAdjointChain)(dFactor2, dMv2, dMask, 1.0);
        sink += dFactor2.d + dMv2.d.x + dMv2.d.y + dMask.d.x + dMask.d.y + dMask.d.z
            + dMask.d.w;
    }

    // 7 accumulate_sharpen
    {
        DifferentialPair<float4> dec0 = diffPair(float4(0.2, 0.1, 0.3, 1.0), float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float4> dec1 = diffPair(float4(0.3, 0.4, 0.2, 1.0), float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float4> dec2 = diffPair(float4(0.1, 0.3, 0.5, 1.0), float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float4> dec3 = diffPair(float4(0.4, 0.2, 0.1, 1.0), float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float> dT = diffPair(0.37, 0.0);
        bwd_diff(gdLanczos2Resample)(dec0, dec1, dec2, dec3, dT, float4(1.0, 1.0, 1.0, 1.0));
        sink += dT.d + dec0.d.x + dec3.d.w;

        DifferentialPair<float> dDownscale = diffPair(0.5, 0.0);
        bwd_diff(gdComputeMaxKernelWeight)(dDownscale, 1.0);
        sink += dDownscale.d;

        DifferentialPair<float3> dHist = diffPair(float3(0.4, 0.5, 0.6), float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dExpo = diffPair(1.0, 0.0);
        bwd_diff(gdPrepareColor)(dHist, dExpo, float3(1.0, 1.0, 1.0));
        sink += dHist.d.x + dHist.d.y + dHist.d.z + dExpo.d;

        UpscaleRectificationBox box;
        box.aabbMin = float3(0.0, 0.0, 0.0);
        box.aabbMax = float3(0.0, 0.0, 0.0);
        box.boxCenter = float3(0.0, 0.0, 0.0);
        box.boxVec = float3(0.0, 0.0, 0.0);
        box.fBoxCenterWeight = 0.0;
        DifferentialPair<UpscaleRectificationBox> dBox = diffPair(box);
        DifferentialPair<float3> dC0 = diffPair(float3(0.2, 0.4, 0.6), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dC1 = diffPair(float3(0.5, 0.3, 0.7), float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dW0 = diffPair(1.0, 0.0);
        DifferentialPair<float> dW1 = diffPair(0.6, 0.0);
        bwd_diff(gdRectBoxAddInitialSample)(dBox, dC0, dW0, box);
        bwd_diff(gdRectBoxAddSample)(false, dBox, dC1, dW1, box);
        bwd_diff(gdRectBoxComputeVarianceBoxData)(dBox, box);
        sink += dBox.d.boxVec.x + dBox.d.boxCenter.y + dC0.d.x + dC1.d.z + dW0.d + dW1.d;

        AccumulatePassParams p;
        p.iPxHrPos = int2(0, 0);
        p.fHrUv = float2(0.5, 0.5);
        p.fLrUvJittered = float2(0.5, 0.5);
        p.fLrUv_HwSampler = float2(0.5, 0.5);
        p.fMotionVector = float2(0.01, 0.0);
        p.fReprojectedHrUv = float2(0.51, 0.5);
        p.f4KVelocity = 12.0;
        p.fDisocclusion = 0.1;
        p.fReactiveMask = 0.2;
        p.fShadingChange = 0.15;
        p.fAccumulation = 0.6;
        p.fLumaInstabilityFactor = 0.2;
        p.fFarthestDepthInMeters = 10.0;
        p.bIsExistingSample = true;
        p.bIsNewSample = false;
        AccumulatePassData data;
        data.clippingBox = box;
        data.fUpsampledColor = float3(0.3, 0.4, 0.5);
        data.fUpsampledWeight = 0.2;
        data.fHistoryColor = float3(0.5, 0.4, 0.3);
        data.fHistoryWeight = 0.7;
        data.fLock = 1.1;
        data.fLockContributionThisFrame = 0.3;

        DifferentialPair<AccumulatePassParams> dp = diffPair(p);
        DifferentialPair<AccumulatePassData> dData = diffPair(data);
        DifferentialPair<float> dVelFactor = diffPair(1.0, 0.0);
        bwd_diff(gdComputeBaseAccumulationWeight)(dp, dVelFactor, dData);
        sink += dData.d.fHistoryWeight + dp.d.fAccumulation + dVelFactor.d;

        DifferentialPair<AccumulatePassParams> dpLock = diffPair(p);
        DifferentialPair<AccumulatePassData> dDataLock = diffPair(data);
        DifferentialPair<float> dNewLock = diffPair(0.4, 0.0);
        DifferentialPair<float> dJitterCount = diffPair(8.0, 0.0);
        bwd_diff(gdUpdateLockStatus)(dpLock, dDataLock, dNewLock, dJitterCount);
        sink += dDataLock.d.fLock + dNewLock.d + dJitterCount.d;

        AccumulatePassData.Differential seedData;
        seedData.clippingBox.boxCenter = float3(0.0, 0.0, 0.0);
        seedData.clippingBox.boxVec = float3(0.0, 0.0, 0.0);
        seedData.clippingBox.aabbMin = float3(0.0, 0.0, 0.0);
        seedData.clippingBox.aabbMax = float3(0.0, 0.0, 0.0);
        seedData.clippingBox.fBoxCenterWeight = 0.0;
        seedData.fUpsampledColor = float3(0.0, 0.0, 0.0);
        seedData.fUpsampledWeight = 0.0;
        seedData.fHistoryColor = float3(1.0, 1.0, 1.0);
        seedData.fHistoryWeight = 0.0;
        seedData.fLock = 0.0;
        seedData.fLockContributionThisFrame = 0.0;

        DifferentialPair<AccumulatePassParams> dpRect = diffPair(p);
        DifferentialPair<AccumulatePassData> dDataRect = diffPair(data, seedData);
        bwd_diff(gdRectifyHistory)(dpRect, dDataRect);
        sink += dDataRect.d.fHistoryColor.x + dpRect.d.fAccumulation;

        DifferentialPair<AccumulatePassParams> dpAcc = diffPair(p);
        DifferentialPair<AccumulatePassData> dDataAcc = diffPair(data, seedData);
        bwd_diff(gdAccumulateColorAndWeight)(dpAcc, dDataAcc);
        sink += dDataAcc.d.fHistoryColor.x + dDataAcc.d.fUpsampledColor.y;
    }

    // 7 accumulate_sharpen（3B-2b-2a 下沉链）：velocityFactor → fHistoryWeight →
    // kernelBias/lanczos → upsample 累加/finalize → accumulateColorAndWeight → 输出。
    {
        DifferentialPair<float> dVf = diffPair(0.3, 0.0);
        DifferentialPair<float> dAcc = diffPair(0.16, 0.0);
        DifferentialPair<float> dVel = diffPair(0.4, 0.0);
        DifferentialPair<float> dDis = diffPair(0.1, 0.0);
        DifferentialPair<float> dSc = diffPair(0.1, 0.0);
        DifferentialPair<float> dDs = diffPair(0.6, 0.0);
        bwd_diff(gdKernelBiasChain)(dVf, dAcc, dVel, dDis, dSc, dDs, 1.0);
        sink += dVf.d + dAcc.d + dVel.d + dDis.d + dSc.d + dDs.d;
    }

    // 8 rcas
    {
        DifferentialPair<float3> dc = diffPair(float3(0.3, 0.5, 0.7), float3(0.0, 0.0, 0.0));
        bwd_diff(gdRcasLuma2)(dc, 1.0);
        sink += dc.d.x + dc.d.y + dc.d.z;

        DifferentialPair<float> dbL = diffPair(0.4, 0.0);
        DifferentialPair<float> ddL = diffPair(0.5, 0.0);
        DifferentialPair<float> deL = diffPair(0.3, 0.0);
        DifferentialPair<float> dfL = diffPair(0.6, 0.0);
        DifferentialPair<float> dhL = diffPair(0.2, 0.0);
        bwd_diff(gdRcasNoiseResidual)(dbL, ddL, deL, dfL, dhL, 1.0);
        sink += dbL.d + ddL.d + deL.d + dfL.d + dhL.d;

        DifferentialPair<float> dbL2 = diffPair(0.4, 0.0);
        DifferentialPair<float> ddL2 = diffPair(0.5, 0.0);
        DifferentialPair<float> deL2 = diffPair(0.3, 0.0);
        DifferentialPair<float> dfL2 = diffPair(0.6, 0.0);
        DifferentialPair<float> dhL2 = diffPair(0.2, 0.0);
        bwd_diff(gdRcasNoiseFactor)(dbL2, ddL2, deL2, dfL2, dhL2, 1.0);
        sink += dbL2.d + ddL2.d + deL2.d + dfL2.d + dhL2.d;

        DifferentialPair<float3> bb = diffPair(float3(0.5, 0.2, 0.4), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dd = diffPair(float3(0.3, 0.6, 0.1), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> ff = diffPair(float3(0.4, 0.3, 0.5), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> hh = diffPair(float3(0.2, 0.5, 0.3), float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dCfg = diffPair(0.8, 0.0);
        DifferentialPair<float> dNz = diffPair(0.7, 0.0);
        bwd_diff(gdRcasRingLobe)(bb, dd, ff, hh, dCfg, dNz, 1.0);
        sink += bb.d.x + dd.d.y + ff.d.z + hh.d.x + dCfg.d + dNz.d;

        DifferentialPair<float3> rb = diffPair(float3(0.5, 0.2, 0.4), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> rd = diffPair(float3(0.3, 0.6, 0.1), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> re = diffPair(float3(0.4, 0.4, 0.4), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> rf = diffPair(float3(0.4, 0.3, 0.5), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> rh = diffPair(float3(0.2, 0.5, 0.3), float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dLobe = diffPair(-0.05, 0.0);
        bwd_diff(gdRcasResolve)(rb, rd, re, rf, rh, dLobe, float3(1.0, 1.0, 1.0));
        sink += rb.d.x + rd.d.y + re.d.z + rf.d.x + rh.d.y + dLobe.d;

        DifferentialPair<float3> fb = diffPair(float3(0.5, 0.2, 0.4), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> fd = diffPair(float3(0.3, 0.6, 0.1), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> fe = diffPair(float3(0.4, 0.4, 0.4), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> ff2 = diffPair(float3(0.4, 0.3, 0.5), float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> fh = diffPair(float3(0.2, 0.5, 0.3), float3(0.0, 0.0, 0.0));
        DifferentialPair<float> fCfg = diffPair(0.8, 0.0);
        bwd_diff(gdRcasFilterColors)(fb, fd, fe, ff2, fh, fCfg, float3(1.0, 1.0, 1.0));
        sink += fb.d.x + fd.d.y + fe.d.z + ff2.d.x + fh.d.y + fCfg.d;
    }

    g_gradSink[tid.x] = sink;
}
