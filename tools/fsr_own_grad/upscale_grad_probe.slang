// upscale_grad_probe.slang —— 阶段 3 小步 I 的 dev-only **CPU 梯度对拍探针**
// （`-target cpp` 编成共享库，由 `tools/upscale_grad_check.py` 用 ctypes 调；不进交付构建）。
// 每个 case 用 `bwd_diff` 求解析梯度，Python 侧用独立 f64 参考 + 中心差分对拍。
// 仅调用 `kdx/shaders/upscale_common.slang` / `upscale_math_*.slang` 的 [Differentiable]
// 纯函数；不克隆公式（探针只做参数拆装与输出标量化）。
//
// 为什么每个 case 一个 `upscale_probe_<id>` 导出函数（不是一个 switch 函数）：Slang
// 2026.16 实测 bug —— 同一顶层函数里既直接 `bwd_diff(inner)` 又经 `bwd_diff(outer)` 间接
// 链到 `inner` 时，间接链对 `inner` 的导数会被丢成 0（生成码里 inner 调用变回 primal）。
// 拆成独立导出函数（每次只一条 bwd_diff 调用链）规避；函数体仍共享同一份模块数学。

import upscale_common;
import upscale_math_shading_change;
import upscale_math_instability;
import upscale_math_reactivity;
import upscale_math_accumulate;
import upscale_math_rcas;

static const float3 kProbeSeed3 = float3(0.37, -0.61, 0.83);
static const float4 kProbeSeed4 = float4(0.37, -0.61, 0.83, -0.29);
static const float2 kProbeSeed2 = float2(0.37, -0.61);

void zeroParams(out AccumulatePassParams p)
{
    p.iPxHrPos = int2(0, 0);
    p.fHrUv = float2(0.0, 0.0);
    p.fLrUvJittered = float2(0.0, 0.0);
    p.fLrUv_HwSampler = float2(0.0, 0.0);
    p.fMotionVector = float2(0.0, 0.0);
    p.fReprojectedHrUv = float2(0.0, 0.0);
    p.f4KVelocity = 0.0;
    p.fDisocclusion = 0.0;
    p.fReactiveMask = 0.0;
    p.fShadingChange = 0.0;
    p.fAccumulation = 0.0;
    p.fLumaInstabilityFactor = 0.0;
    p.fFarthestDepthInMeters = 0.0;
    p.bIsExistingSample = false;
    p.bIsNewSample = false;
}

void zeroData(out AccumulatePassData d)
{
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
}

[Differentiable]
float probeRectificationBox(float3 c0, float3 c1, float w0, float w1)
{
    UpscaleRectificationBox box;
    box.aabbMin = float3(0.0, 0.0, 0.0);
    box.aabbMax = float3(0.0, 0.0, 0.0);
    box.boxCenter = float3(0.0, 0.0, 0.0);
    box.boxVec = float3(0.0, 0.0, 0.0);
    box.fBoxCenterWeight = 0.0;
    box = upscaleRectificationBoxAddInitialSample(box, c0, w0);
    box = upscaleRectificationBoxAddSample(false, box, c1, w1);
    box = upscaleRectificationBoxComputeVarianceBoxData(box);
    return dot(kProbeSeed3, box.boxVec);
}

[Differentiable]
float probeBaseAccumulationWeight(float accumulation, float velocity, float velocityFactor)
{
    AccumulatePassParams p;
    p.iPxHrPos = int2(0, 0);
    p.fHrUv = float2(0.0, 0.0);
    p.fLrUvJittered = float2(0.0, 0.0);
    p.fLrUv_HwSampler = float2(0.0, 0.0);
    p.fMotionVector = float2(0.0, 0.0);
    p.fReprojectedHrUv = float2(0.0, 0.0);
    p.f4KVelocity = velocity;
    p.fDisocclusion = 0.0;
    p.fReactiveMask = 0.0;
    p.fShadingChange = 0.0;
    p.fAccumulation = accumulation;
    p.fLumaInstabilityFactor = 0.0;
    p.fFarthestDepthInMeters = 0.0;
    p.bIsExistingSample = false;
    p.bIsNewSample = false;
    AccumulatePassData d;
    zeroData(d);
    computeBaseAccumulationWeight(p, velocityFactor, d);
    return d.fHistoryWeight;
}

[Differentiable]
float probeAccumulateColorAndWeight(float3 upsampledColor, float upsampledWeight,
    float3 historyColor, float historyWeight)
{
    AccumulatePassParams p;
    p.iPxHrPos = int2(0, 0);
    p.fHrUv = float2(0.0, 0.0);
    p.fLrUvJittered = float2(0.0, 0.0);
    p.fLrUv_HwSampler = float2(0.0, 0.0);
    p.fMotionVector = float2(0.0, 0.0);
    p.fReprojectedHrUv = float2(0.0, 0.0);
    p.f4KVelocity = 0.0;
    p.fDisocclusion = 0.0;
    p.fReactiveMask = 0.0;
    p.fShadingChange = 0.0;
    p.fAccumulation = 0.0;
    p.fLumaInstabilityFactor = 0.0;
    p.fFarthestDepthInMeters = 0.0;
    p.bIsExistingSample = false;
    p.bIsNewSample = false;
    AccumulatePassData d;
    zeroData(d);
    d.fUpsampledColor = upsampledColor;
    d.fUpsampledWeight = upsampledWeight;
    d.fHistoryColor = historyColor;
    d.fHistoryWeight = historyWeight;
    accumulateColorAndWeight(p, d);
    return dot(kProbeSeed3, d.fHistoryColor);
}

[Differentiable]
float probeLanczos2Resample(float c0, float c1, float c2, float c3, float t)
{
    const float4 r = lanczos2Resample(float4(c0, 0.0, 0.0, 0.0),
        float4(c1, 0.0, 0.0, 0.0), float4(c2, 0.0, 0.0, 0.0),
        float4(c3, 0.0, 0.0, 0.0), t);
    return r.x;
}

[Differentiable]
float probeLumaInstabilityFactor(float4 lumaHistory, float currentFrameLuma,
    float exposureValue)
{
    UpscaleLumaInstabilityData data;
    data.lumaHistory = lumaHistory;
    data.lumaInstabilityFactor = 0.0;
    data = computeLumaInstabilityFactor(data, currentFrameLuma, exposureValue);
    return data.lumaInstabilityFactor;
}

[Differentiable]
float probeLumaInstabilityHistoryX(float4 lumaHistory, float currentFrameLuma,
    float exposureValue)
{
    UpscaleLumaInstabilityData data;
    data.lumaHistory = lumaHistory;
    data.lumaInstabilityFactor = 0.0;
    data = computeLumaInstabilityFactor(data, currentFrameLuma, exposureValue);
    return data.lumaHistory.x;
}

// ── 探针本地 [Differentiable] 薄包装：让每个 case 的 bwd_diff 目标都是探针本地函数 ──
// 理由见文件头 Slang 2026.16 bug 注：共享模块函数只做嵌套被调用方，不做顶层 bwd_diff 目标。
[Differentiable]
float probeRgbToLuma(float3 v) { return upscaleRgbToLuma(v); }
[Differentiable]
float probePerceivedLuma(float3 v) { return upscaleRgbToPerceivedLuma(v); }
[Differentiable]
float probeViewSpaceDepthMeters(float4 dv, float d, float f)
{ return upscaleGetViewSpaceDepthInMeters(dv, d, f); }
[Differentiable]
float probeDepthThreshold(float x) { return upscaleReconstructedDepthMvPxThreshold(x); }
[Differentiable]
float probeGet4KVelocity(float2 mv) { return upscaleGet4KVelocity(mv); }
[Differentiable]
float probeMinDivMax(float a, float b, float c) { return upscaleMinDividedByMax(a, b, c); }
[Differentiable]
float probeAutoExposure(float x) { return upscaleAutoExposureFromLavg(x); }
[Differentiable]
float probeLogLuma(float x) { return upscaleLogLumaClamped(x); }
[Differentiable]
float probeSmoothAutoExposure(float a, float b, float c)
{ return upscaleSmoothAutoExposureLogLuma(a, b, c); }
[Differentiable]
float3 probeRgbToYCoCg(float3 v) { return upscaleRgbToYCoCg(v); }
[Differentiable]
float3 probeYCoCgToRgb(float3 v) { return upscaleYCoCgToRgb(v); }
[Differentiable]
float3 probeTonemap(float3 v) { return upscaleTonemap(v); }
[Differentiable]
float3 probeInverseTonemap(float3 v) { return upscaleInverseTonemap(v); }
[Differentiable]
float probeLanczos2NoClamp(float x) { return upscaleLanczos2NoClamp(x); }
[Differentiable]
float probeLanczos2(float x) { return upscaleLanczos2(x); }
[Differentiable]
float probeLanczos2ApproxSq(float x) { return upscaleLanczos2ApproxSq(x); }
[Differentiable]
float probeUpsampleLanczosWeight(float2 o, float k)
{ return upscaleGetUpsampleLanczosWeight(o, k); }
[Differentiable]
float2 probeClampUv(float2 uv, int2 ts, int2 rs) { return upscaleClampUv(uv, ts, rs); }
[Differentiable]
float4 probeBilinearWeights(float2 uv, int2 s) { return upscaleBilinearWeights(uv, s); }
[Differentiable]
float2 probeUpdateAccumulation(float a, float b, float c, float d, float e)
{ return upscaleUpdateAccumulationPure(a, b, c, d, e); }
[Differentiable]
float probeShadingChangeSample(float2 s) { return upscaleShadingChangeSample(s); }
[Differentiable]
float probeShadingChangeValue(UpscaleShadingChangeLumaInfo info, float scale)
{ return upscaleShadingChangeValue(info, scale); }
[Differentiable]
float probeMinDifference(UpscaleSampleSet a, UpscaleSampleSet b)
{ return computeMinimumDifference(a, b); }
[Differentiable]
float probeLumaWeighted(float f, float2 mv, float d, float r, float sh)
{ return upscaleLumaInstabilityWeightedFactor(f, mv, d, r, sh); }
[Differentiable]
float probeRcasLuma2(float3 c) { return upscaleRcasLuma2(c); }
[Differentiable]
float probeRcasNoiseResidual(float b, float d, float e, float f, float h)
{ return upscaleRcasNoiseResidual(b, d, e, f, h); }
[Differentiable]
float probeRcasNoiseFactor(float b, float d, float e, float f, float h)
{ return upscaleRcasNoiseFactor(b, d, e, f, h); }
[Differentiable]
float probeRcasRingLobe(float3 b, float3 d, float3 f, float3 h, float cfg, float nz)
{ return upscaleRcasRingLobe(b, d, f, h, cfg, nz); }
[Differentiable]
float3 probeRcasResolve(float3 b, float3 d, float3 e, float3 f, float3 h, float lobe)
{ return upscaleRcasResolve(b, d, e, f, h, lobe); }
[Differentiable]
float3 probeRcasFilterColors(float3 b, float3 d, float3 e, float3 f, float3 h, float cfg)
{ return upscaleRcasFilterColors(b, d, e, f, h, cfg); }

export __extern_cpp void upscale_probe_0(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 rgb = float3(x0, x1, x2);
        primal = probeRgbToLuma(rgb);
        DifferentialPair<float3> d = diffPair(rgb, float3(0.0, 0.0, 0.0));
        bwd_diff(probeRgbToLuma)(d, 1.0);
        g0 = d.d.x; g1 = d.d.y; g2 = d.d.z;
}

export __extern_cpp void upscale_probe_1(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 rgb = float3(x0, x1, x2);
        primal = probePerceivedLuma(rgb);
        DifferentialPair<float3> d = diffPair(rgb, float3(0.0, 0.0, 0.0));
        bwd_diff(probePerceivedLuma)(d, 1.0);
        g0 = d.d.x; g1 = d.d.y; g2 = d.d.z;
}

export __extern_cpp void upscale_probe_2(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float4 dv = float4(x1, x2, 0.0, 0.0);
        primal = probeViewSpaceDepthMeters(dv, x0, x3);
        DifferentialPair<float4> dDv = diffPair(dv, float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float> dDepth = diffPair(x0, 0.0);
        DifferentialPair<float> dFactor = diffPair(x3, 0.0);
        bwd_diff(probeViewSpaceDepthMeters)(dDv, dDepth, dFactor, 1.0);
        g0 = dDepth.d; g1 = dDv.d.x; g2 = dDv.d.y; g3 = dFactor.d;
}

export __extern_cpp void upscale_probe_3(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeDepthThreshold(x0);
        DifferentialPair<float> d = diffPair(x0, 0.0);
        bwd_diff(probeDepthThreshold)(d, 1.0);
        g0 = d.d;
}

export __extern_cpp void upscale_probe_4(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float2 mv = float2(x0, x1);
        primal = probeGet4KVelocity(mv);
        DifferentialPair<float2> d = diffPair(mv, float2(0.0, 0.0));
        bwd_diff(probeGet4KVelocity)(d, 1.0);
        g0 = d.d.x; g1 = d.d.y;
}

export __extern_cpp void upscale_probe_5(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeMinDivMax(x0, x1, x2);
        DifferentialPair<float> d0 = diffPair(x0, 0.0);
        DifferentialPair<float> d1 = diffPair(x1, 0.0);
        DifferentialPair<float> d2 = diffPair(x2, 0.0);
        bwd_diff(probeMinDivMax)(d0, d1, d2, 1.0);
        g0 = d0.d; g1 = d1.d; g2 = d2.d;
}

export __extern_cpp void upscale_probe_6(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeAutoExposure(x0);
        DifferentialPair<float> d = diffPair(x0, 0.0);
        bwd_diff(probeAutoExposure)(d, 1.0);
        g0 = d.d;
}

export __extern_cpp void upscale_probe_7(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeLogLuma(x0);
        DifferentialPair<float> d = diffPair(x0, 0.0);
        bwd_diff(probeLogLuma)(d, 1.0);
        g0 = d.d;
}

export __extern_cpp void upscale_probe_8(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeSmoothAutoExposure(x0, x1, x2);
        DifferentialPair<float> d0 = diffPair(x0, 0.0);
        DifferentialPair<float> d1 = diffPair(x1, 0.0);
        DifferentialPair<float> d2 = diffPair(x2, 0.0);
        bwd_diff(probeSmoothAutoExposure)(d0, d1, d2, 1.0);
        g0 = d0.d; g1 = d1.d; g2 = d2.d;
}

export __extern_cpp void upscale_probe_9(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 rgb = float3(x0, x1, x2);
        primal = dot(kProbeSeed3, probeRgbToYCoCg(rgb));
        DifferentialPair<float3> d = diffPair(rgb, float3(0.0, 0.0, 0.0));
        bwd_diff(probeRgbToYCoCg)(d, kProbeSeed3);
        g0 = d.d.x; g1 = d.d.y; g2 = d.d.z;
}

export __extern_cpp void upscale_probe_10(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 yc = float3(x0, x1, x2);
        primal = dot(kProbeSeed3, probeYCoCgToRgb(yc));
        DifferentialPair<float3> d = diffPair(yc, float3(0.0, 0.0, 0.0));
        bwd_diff(probeYCoCgToRgb)(d, kProbeSeed3);
        g0 = d.d.x; g1 = d.d.y; g2 = d.d.z;
}

export __extern_cpp void upscale_probe_11(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 rgb = float3(x0, x1, x2);
        primal = dot(kProbeSeed3, probeTonemap(rgb));
        DifferentialPair<float3> d = diffPair(rgb, float3(0.0, 0.0, 0.0));
        bwd_diff(probeTonemap)(d, kProbeSeed3);
        g0 = d.d.x; g1 = d.d.y; g2 = d.d.z;
}

export __extern_cpp void upscale_probe_12(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 rgb = float3(x0, x1, x2);
        primal = dot(kProbeSeed3, probeInverseTonemap(rgb));
        DifferentialPair<float3> d = diffPair(rgb, float3(0.0, 0.0, 0.0));
        bwd_diff(probeInverseTonemap)(d, kProbeSeed3);
        g0 = d.d.x; g1 = d.d.y; g2 = d.d.z;
}

export __extern_cpp void upscale_probe_13(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeLanczos2NoClamp(x0);
        DifferentialPair<float> d = diffPair(x0, 0.0);
        bwd_diff(probeLanczos2NoClamp)(d, 1.0);
        g0 = d.d;
}

export __extern_cpp void upscale_probe_14(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeLanczos2(x0);
        DifferentialPair<float> d = diffPair(x0, 0.0);
        bwd_diff(probeLanczos2)(d, 1.0);
        g0 = d.d;
}

export __extern_cpp void upscale_probe_15(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeLanczos2ApproxSq(x0);
        DifferentialPair<float> d = diffPair(x0, 0.0);
        bwd_diff(probeLanczos2ApproxSq)(d, 1.0);
        g0 = d.d;
}

export __extern_cpp void upscale_probe_16(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float2 offset = float2(x0, x1);
        primal = probeUpsampleLanczosWeight(offset, x2);
        DifferentialPair<float2> dOff = diffPair(offset, float2(0.0, 0.0));
        DifferentialPair<float> dKw = diffPair(x2, 0.0);
        bwd_diff(probeUpsampleLanczosWeight)(dOff, dKw, 1.0);
        g0 = dOff.d.x; g1 = dOff.d.y; g2 = dKw.d;
}

export __extern_cpp void upscale_probe_17(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float2 uv = float2(x0, x1);
        primal = dot(kProbeSeed2, probeClampUv(uv, int2(1920, 1080), int2(3840, 2160)));
        DifferentialPair<float2> d = diffPair(uv, float2(0.0, 0.0));
        bwd_diff(probeClampUv)(d, int2(1920, 1080), int2(3840, 2160), kProbeSeed2);
        g0 = d.d.x; g1 = d.d.y;
}

export __extern_cpp void upscale_probe_18(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float2 uv = float2(x0, x1);
        primal = dot(kProbeSeed4, probeBilinearWeights(uv, int2(1920, 1080)));
        DifferentialPair<float2> d = diffPair(uv, float2(0.0, 0.0));
        bwd_diff(probeBilinearWeights)(d, int2(1920, 1080), kProbeSeed4);
        g0 = d.d.x; g1 = d.d.y;
}

export __extern_cpp void upscale_probe_19(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 c0 = float3(x0, x1, x2);
        const float3 c1 = float3(x3, x4, x5);
        primal = probeRectificationBox(c0, c1, x6, x7);
        DifferentialPair<float3> dC0 = diffPair(c0, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dC1 = diffPair(c1, float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dW0 = diffPair(x6, 0.0);
        DifferentialPair<float> dW1 = diffPair(x7, 0.0);
        bwd_diff(probeRectificationBox)(dC0, dC1, dW0, dW1, 1.0);
        g0 = dC0.d.x; g1 = dC0.d.y; g2 = dC0.d.z;
        g3 = dC1.d.x; g4 = dC1.d.y; g5 = dC1.d.z;
        g6 = dW0.d; g7 = dW1.d;
}

export __extern_cpp void upscale_probe_20(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeBaseAccumulationWeight(x0, x1, x2);
        DifferentialPair<float> d0 = diffPair(x0, 0.0);
        DifferentialPair<float> d1 = diffPair(x1, 0.0);
        DifferentialPair<float> d2 = diffPair(x2, 0.0);
        bwd_diff(probeBaseAccumulationWeight)(d0, d1, d2, 1.0);
        g0 = d0.d; g1 = d1.d; g2 = d2.d;
}

export __extern_cpp void upscale_probe_21(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 up = float3(x0, x1, x2);
        const float upW = x3;
        const float3 hist = float4(x4, x5, x6, 0.0).xyz;
        const float histW = x7;
        primal = probeAccumulateColorAndWeight(up, upW, hist, histW);
        DifferentialPair<float3> dUp = diffPair(up, float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dUpW = diffPair(upW, 0.0);
        DifferentialPair<float3> dHist = diffPair(hist, float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dHistW = diffPair(histW, 0.0);
        bwd_diff(probeAccumulateColorAndWeight)(dUp, dUpW, dHist, dHistW, 1.0);
        g0 = dUp.d.x; g1 = dUp.d.y; g2 = dUp.d.z;
        g3 = dUpW.d;
        g4 = dHist.d.x; g5 = dHist.d.y; g6 = dHist.d.z;
        g7 = dHistW.d;
}

export __extern_cpp void upscale_probe_22(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeLanczos2Resample(x0, x1, x2, x3, x4);
        DifferentialPair<float> d0 = diffPair(x0, 0.0);
        DifferentialPair<float> d1 = diffPair(x1, 0.0);
        DifferentialPair<float> d2 = diffPair(x2, 0.0);
        DifferentialPair<float> d3 = diffPair(x3, 0.0);
        DifferentialPair<float> d4 = diffPair(x4, 0.0);
        bwd_diff(probeLanczos2Resample)(d0, d1, d2, d3, d4, 1.0);
        g0 = d0.d; g1 = d1.d; g2 = d2.d; g3 = d3.d; g4 = d4.d;
}

export __extern_cpp void upscale_probe_23(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float2 r = probeUpdateAccumulation(x0, x1, x2, x3, x4);
        primal = r.x;
        DifferentialPair<float> d0 = diffPair(x0, 0.0);
        DifferentialPair<float> d1 = diffPair(x1, 0.0);
        DifferentialPair<float> d2 = diffPair(x2, 0.0);
        DifferentialPair<float> d3 = diffPair(x3, 0.0);
        DifferentialPair<float> d4 = diffPair(x4, 0.0);
        bwd_diff(probeUpdateAccumulation)(d0, d1, d2, d3, d4, float2(1.0, 0.0));
        g0 = d0.d; g1 = d1.d; g2 = d2.d; g3 = d3.d; g4 = d4.d;
}

export __extern_cpp void upscale_probe_24(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float2 sample = float2(x0, x1);
        primal = probeShadingChangeSample(sample);
        DifferentialPair<float2> d = diffPair(sample, float2(0.0, 0.0));
        bwd_diff(probeShadingChangeSample)(d, 1.0);
        g0 = d.d.x; g1 = d.d.y;
}

export __extern_cpp void upscale_probe_25(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        UpscaleShadingChangeLumaInfo info;
        info.samples[0] = x0; info.samples[1] = x1; info.samples[2] = x2;
        primal = probeShadingChangeValue(info, x3);
        DifferentialPair<UpscaleShadingChangeLumaInfo> dInfo = diffPair(info);
        DifferentialPair<float> dScale = diffPair(x3, 0.0);
        bwd_diff(probeShadingChangeValue)(dInfo, dScale, 1.0);
        g0 = dInfo.d.samples[0]; g1 = dInfo.d.samples[1]; g2 = dInfo.d.samples[2];
        g3 = dScale.d;
}

export __extern_cpp void upscale_probe_26(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        UpscaleSampleSet s0;
        s0.samples[0] = x0; s0.samples[1] = x1; s0.samples[2] = x2;
        s0.samples[3] = x3; s0.samples[4] = x4;
        UpscaleSampleSet s1;
        s1.samples[0] = x5; s1.samples[1] = x6; s1.samples[2] = x7;
        s1.samples[3] = x8; s1.samples[4] = x9;
        primal = probeMinDifference(s0, s1);
        DifferentialPair<UpscaleSampleSet> ds0 = diffPair(s0);
        DifferentialPair<UpscaleSampleSet> ds1 = diffPair(s1);
        bwd_diff(probeMinDifference)(ds0, ds1, 1.0);
        g0 = ds0.d.samples[0]; g1 = ds0.d.samples[1]; g2 = ds0.d.samples[2];
        g3 = ds0.d.samples[3]; g4 = ds0.d.samples[4];
        g5 = ds1.d.samples[0]; g6 = ds1.d.samples[1]; g7 = ds1.d.samples[2];
        g8 = ds1.d.samples[3]; g9 = ds1.d.samples[4];
}

export __extern_cpp void upscale_probe_27(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float4 hist = float4(x2, x3, x4, x5);
        primal = probeLumaInstabilityFactor(hist, x0, x1);
        DifferentialPair<float4> dHist = diffPair(hist, float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float> dCur = diffPair(x0, 0.0);
        DifferentialPair<float> dExp = diffPair(x1, 0.0);
        bwd_diff(probeLumaInstabilityFactor)(dHist, dCur, dExp, 1.0);
        g0 = dCur.d; g1 = dExp.d;
        g2 = dHist.d.x; g3 = dHist.d.y; g4 = dHist.d.z; g5 = dHist.d.w;
}

export __extern_cpp void upscale_probe_28(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float4 hist = float4(x2, x3, x4, x5);
        primal = probeLumaInstabilityHistoryX(hist, x0, x1);
        DifferentialPair<float4> dHist = diffPair(hist, float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float> dCur = diffPair(x0, 0.0);
        DifferentialPair<float> dExp = diffPair(x1, 0.0);
        bwd_diff(probeLumaInstabilityHistoryX)(dHist, dCur, dExp, 1.0);
        g0 = dCur.d; g1 = dExp.d;
        g2 = dHist.d.x; g3 = dHist.d.y; g4 = dHist.d.z; g5 = dHist.d.w;
}

export __extern_cpp void upscale_probe_29(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float2 mv = float2(x1, x2);
        primal = probeLumaWeighted(x0, mv, x3, x4, x5);
        DifferentialPair<float> dFactor = diffPair(x0, 0.0);
        DifferentialPair<float2> dMv = diffPair(mv, float2(0.0, 0.0));
        DifferentialPair<float> dDisoc = diffPair(x3, 0.0);
        DifferentialPair<float> dReactive = diffPair(x4, 0.0);
        DifferentialPair<float> dShading = diffPair(x5, 0.0);
        bwd_diff(probeLumaWeighted)(
            dFactor, dMv, dDisoc, dReactive, dShading, 1.0);
        g0 = dFactor.d; g1 = dMv.d.x; g2 = dMv.d.y;
        g3 = dDisoc.d; g4 = dReactive.d; g5 = dShading.d;
}

export __extern_cpp void upscale_probe_30(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 color = float3(x0, x1, x2);
        primal = probeRcasLuma2(color);
        DifferentialPair<float3> d = diffPair(color, float3(0.0, 0.0, 0.0));
        bwd_diff(probeRcasLuma2)(d, 1.0);
        g0 = d.d.x; g1 = d.d.y; g2 = d.d.z;
}

export __extern_cpp void upscale_probe_31(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeRcasNoiseResidual(x0, x1, x2, x3, x4);
        DifferentialPair<float> d0 = diffPair(x0, 0.0);
        DifferentialPair<float> d1 = diffPair(x1, 0.0);
        DifferentialPair<float> d2 = diffPair(x2, 0.0);
        DifferentialPair<float> d3 = diffPair(x3, 0.0);
        DifferentialPair<float> d4 = diffPair(x4, 0.0);
        bwd_diff(probeRcasNoiseResidual)(d0, d1, d2, d3, d4, 1.0);
        g0 = d0.d; g1 = d1.d; g2 = d2.d; g3 = d3.d; g4 = d4.d;
}

export __extern_cpp void upscale_probe_32(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        primal = probeRcasNoiseFactor(x0, x1, x2, x3, x4);
        DifferentialPair<float> d0 = diffPair(x0, 0.0);
        DifferentialPair<float> d1 = diffPair(x1, 0.0);
        DifferentialPair<float> d2 = diffPair(x2, 0.0);
        DifferentialPair<float> d3 = diffPair(x3, 0.0);
        DifferentialPair<float> d4 = diffPair(x4, 0.0);
        bwd_diff(probeRcasNoiseFactor)(d0, d1, d2, d3, d4, 1.0);
        g0 = d0.d; g1 = d1.d; g2 = d2.d; g3 = d3.d; g4 = d4.d;
}

export __extern_cpp void upscale_probe_33(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 b = float3(x0, x1, x2);
        const float3 d = float3(x3, x4, x5);
        const float3 f = float3(x6, x7, x8);
        const float3 h = float3(x9, x10, x11);
        primal = probeRcasRingLobe(b, d, f, h, x12, x13);
        DifferentialPair<float3> dB = diffPair(b, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dD = diffPair(d, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dF = diffPair(f, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dH = diffPair(h, float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dCfg = diffPair(x12, 0.0);
        DifferentialPair<float> dNz = diffPair(x13, 0.0);
        bwd_diff(probeRcasRingLobe)(dB, dD, dF, dH, dCfg, dNz, 1.0);
        g0 = dB.d.x; g1 = dB.d.y; g2 = dB.d.z;
        g3 = dD.d.x; g4 = dD.d.y; g5 = dD.d.z;
        g6 = dF.d.x; g7 = dF.d.y; g8 = dF.d.z;
        g9 = dH.d.x; g10 = dH.d.y; g11 = dH.d.z;
        g12 = dCfg.d; g13 = dNz.d;
}

export __extern_cpp void upscale_probe_34(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 b = float3(x0, x1, x2);
        const float3 d = float3(x3, x4, x5);
        const float3 e = float3(x6, x7, x8);
        const float3 f = float3(x9, x10, x11);
        const float3 h = float3(x12, x13, x14);
        primal = dot(kProbeSeed3, probeRcasResolve(b, d, e, f, h, x15));
        DifferentialPair<float3> dB = diffPair(b, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dD = diffPair(d, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dE = diffPair(e, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dF = diffPair(f, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dH = diffPair(h, float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dLobe = diffPair(x15, 0.0);
        bwd_diff(probeRcasResolve)(dB, dD, dE, dF, dH, dLobe, kProbeSeed3);
        g0 = dB.d.x; g1 = dB.d.y; g2 = dB.d.z;
        g3 = dD.d.x; g4 = dD.d.y; g5 = dD.d.z;
        g6 = dE.d.x; g7 = dE.d.y; g8 = dE.d.z;
        g9 = dF.d.x; g10 = dF.d.y; g11 = dF.d.z;
        g12 = dH.d.x; g13 = dH.d.y; g14 = dH.d.z;
        g15 = dLobe.d;
}

export __extern_cpp void upscale_probe_35(float x0, float x1, float x2, float x3, float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11, float x12, float x13, float x14, float x15, out float primal, out float g0, out float g1, out float g2, out float g3, out float g4, out float g5, out float g6, out float g7, out float g8, out float g9, out float g10, out float g11, out float g12, out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

        const float3 b = float3(x0, x1, x2);
        const float3 d = float3(x3, x4, x5);
        const float3 e = float3(x6, x7, x8);
        const float3 f = float3(x9, x10, x11);
        const float3 h = float3(x12, x13, x14);
        primal = dot(kProbeSeed3, probeRcasFilterColors(b, d, e, f, h, x15));
        DifferentialPair<float3> dB = diffPair(b, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dD = diffPair(d, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dE = diffPair(e, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dF = diffPair(f, float3(0.0, 0.0, 0.0));
        DifferentialPair<float3> dH = diffPair(h, float3(0.0, 0.0, 0.0));
        DifferentialPair<float> dCfg = diffPair(x15, 0.0);
        bwd_diff(probeRcasFilterColors)(dB, dD, dE, dF, dH, dCfg, kProbeSeed3);
        g0 = dB.d.x; g1 = dB.d.y; g2 = dB.d.z;
        g3 = dD.d.x; g4 = dD.d.y; g5 = dD.d.z;
        g6 = dE.d.x; g7 = dE.d.y; g8 = dE.d.z;
        g9 = dF.d.x; g10 = dF.d.y; g11 = dF.d.z;
        g12 = dH.d.x; g13 = dH.d.y; g14 = dH.d.z;
        g15 = dCfg.d;
}

/// 反向锚：故意把梯度 seed 放大 1.5×（解析梯度错），正锚检具必须判 FAIL。
export __extern_cpp void upscale_probe_bad_grad(float x0, float x1, float x2,
    out float primal, out float g0, out float g1, out float g2)
{
    const float3 rgb = float3(x0, x1, x2);
    primal = probeRgbToLuma(rgb);
    DifferentialPair<float3> d = diffPair(rgb, float3(0.0, 0.0, 0.0));
    bwd_diff(probeRgbToLuma)(d, 1.5);
    g0 = d.d.x; g1 = d.d.y; g2 = d.d.z;
}

// ── 阶段 2：8 pass 全链 / 代表性输入上的参数级梯度体检 ─────────────────────────────
//
// 目的：把"孤立纯函数"检查扩到参数级：5 旋钮 + sharpness 穿过 8 pass 数学链（prepare_inputs
// → luma_pyramid → shading_change_pyramid → shading_change → prepare_reactivity →
// luma_instability → accumulate_sharpen → rcas），用 bwd_diff 求解析梯度，Python 侧用独立
// f64 参考 + 中心差分对拍。这是 dev-only 探针：数据流是"代表性双像素 / 两帧累积"最小链，
// 绑定层纹理读/写入存储量化不在链内（它们是 stop-grad，见固定梯度表）。
//
// 代表性像素 A/B 的意义：prepare_reactivity 的 `max(dilateReactiveMasks, computeShadingChange)`
// 在单像素只能选一边 ⟹ A 让 reactive 赢（reactiveness_scale 有梯度）、B 让 shading change 赢
// （shading_change_scale 有梯度），输出求和使 5 旋钮 + sharpness 的梯度都非零。

[Differentiable]
float probeChainPixel(float velocityFactor, float reactivenessScale,
    float shadingChangeScale, float accumulationAddedPerFrame,
    float minDisocclusionAccumulation, float sharpness, float centerReactive,
    float shadingRaw, float3 inputColor, float exposureValue, float velocity4K,
    float2 motionVector, float disocclusion, float finalReactive,
    float farthestDepthInMeters, float lumaFactor)
{
    // 5 prepare_reactivity：dilateReactiveMasks（中心/邻域同乘 reactivenessScale）+
    // computeShadingChange 的 saturate × shadingChangeScale + 两者 max（客户端消费前 saturate）。
    const float dilatedReactive
        = max(centerReactive * reactivenessScale, (centerReactive * 0.25) * reactivenessScale);
    const float computedShading = saturate(shadingRaw * shadingChangeScale);
    const float shadingChange = saturate(max(dilatedReactive, computedShading));

    // 6 luma_instability 的权重连乘（factor 取 pass 输出）。
    const float lumaWeight = upscaleLumaInstabilityWeightedFactor(
        lumaFactor, motionVector, disocclusion, finalReactive, shadingChange);

    // 5 UpdateAccumulation：帧 t 写 updated.y（下一帧读回），帧 t+1 得 accumulation 通道。
    const float2 updT = upscaleUpdateAccumulationPure(0.8, shadingChange, disocclusion,
        accumulationAddedPerFrame, minDisocclusionAccumulation);
    const float2 upd2 = upscaleUpdateAccumulationPure(updT.y, shadingChange, disocclusion,
        accumulationAddedPerFrame, minDisocclusionAccumulation);
    const float accumRaw = upd2.x;

    // initPassData 的量化门（no_diff(round)>1；代表性点门恒开，stop-grad 语义与生产一致）。
    const float accumGated = accumRaw
        * ((no_diff(round(accumRaw * 100.0)) > 1.0) ? 1.0 : 0.0);

    AccumulatePassParams params;
    params.iPxHrPos = int2(0, 0);
    params.fHrUv = float2(0.5, 0.5);
    params.fLrUvJittered = float2(0.5, 0.5);
    params.fLrUv_HwSampler = float2(0.5, 0.5);
    params.fMotionVector = motionVector;
    params.fReprojectedHrUv = params.fHrUv + motionVector;
    params.f4KVelocity = velocity4K;
    params.fDisocclusion = saturate(disocclusion);
    params.fReactiveMask = saturate(finalReactive);
    params.fShadingChange = shadingChange;
    params.fAccumulation = saturate(accumGated);
    params.fLumaInstabilityFactor = lumaWeight;
    params.fFarthestDepthInMeters = farthestDepthInMeters;
    params.bIsExistingSample = true;
    params.bIsNewSample = false;

    AccumulatePassData data;
    data.fHistoryColor = float3(0.0, 0.0, 0.0);
    data.fUpsampledColor = float3(0.0, 0.0, 0.0);
    data.fUpsampledWeight = 0.0;
    data.fHistoryWeight = 0.0;
    data.fLock = 0.5;
    data.fLockContributionThisFrame = 0.0;

    // 7 accumulate_sharpen 的连续数学代表：prepare_color / lanczos2 重采样 /
    // upsample Lanczos 权重 / 去振铃盒 / 锁状态 / 基础权重 / rectify / 混合。
    const float3 prep = upscalePrepareColor(inputColor, exposureValue);
    const float3 p1 = prep * 0.90 + float3(0.004, 0.002, -0.001);
    const float3 p2 = prep * 1.10 + float3(-0.003, 0.001, 0.002);
    const float3 p3 = prep * 0.95 + float3(0.002, -0.002, 0.001);
    const float4 lres = lanczos2Resample(float4(prep, 0.0), float4(p1, 0.0),
        float4(p2, 0.0), float4(p3, 0.0), 0.37);
    data.fUpsampledColor = lres.xyz;
    const float kernelBias = computeMaxKernelWeight(0.5);
    const float lanczosWeight
        = upscaleGetUpsampleLanczosWeight(float2(0.1, -0.2), kernelBias);
    data.fUpsampledWeight = lanczosWeight * 0.1;

    UpscaleRectificationBox box;
    box.aabbMin = float3(0.0, 0.0, 0.0);
    box.aabbMax = float3(0.0, 0.0, 0.0);
    box.boxCenter = float3(0.0, 0.0, 0.0);
    box.boxVec = float3(0.0, 0.0, 0.0);
    box.fBoxCenterWeight = 0.0;
    box = upscaleRectificationBoxAddInitialSample(box, prep, 1.0);
    box = upscaleRectificationBoxAddSample(false, box, prep + float3(0.01, 0.02, -0.01),
        0.5);
    data.clippingBox = upscaleRectificationBoxComputeVarianceBoxData(box);

    const float3 histRgb = float3(1.5, 0.6, 0.25) * exposureValue;
    data.fHistoryColor = upscaleRgbToYCoCg(histRgb);

    updateLockStatus(params, data, 0.2, 32.0);
    computeBaseAccumulationWeight(params, velocityFactor, data);
    rectifyHistory(params, data);
    accumulateColorAndWeight(params, data);

    data.fHistoryColor /= exposureValue;
    data.fHistoryColor = max(float3(0.0, 0.0, 0.0), data.fHistoryColor);
    const float3 rcasColor = data.fHistoryColor * exposureValue;

    // 8 rcas：sharpness → rcasConfig = exp2(-(-2*sharp+2))（同 CPU upscaleRcasConfig 的
    // rcasConfig[0] 浮点值）→ 3×3 filter。
    const float3 e = rcasColor;
    const float3 b = e + float3(0.03, 0.01, -0.01);
    const float3 d = e + float3(-0.02, 0.02, 0.01);
    const float3 f = e + float3(0.01, -0.02, 0.03);
    const float3 h = e + float3(-0.01, -0.01, 0.01);
    const float rcasConfig = exp2(-((-2.0 * sharpness) + 2.0));
    const float3 filtered = upscaleRcasFilterColors(b, d, e, f, h, rcasConfig);
    return dot(kProbeSeed3, filtered);
}

[Differentiable]
float probeFullChain(float velocityFactor, float reactivenessScale,
    float shadingChangeScale, float accumulationAddedPerFrame,
    float minDisocclusionAccumulation, float sharpness)
{
    // 1 prepare_inputs
    const float3 inputColor = float3(0.8, 0.6, 0.4);
    const float currentLuma = upscaleRgbToLuma(max(float3(0.0, 0.0, 0.0), inputColor));
    const float4 dv = float4(0.05, 900.0, 0.0, 0.0);
    const float viewDepthMeters = upscaleGetViewSpaceDepthInMeters(dv, 0.35, 1.0);
    const float mvThreshold
        = upscaleReconstructedDepthMvPxThreshold(min(viewDepthMeters, 65504.0));
    const float2 motion = float2(0.00008, 0.00005);
    const float velocity4K = upscaleGet4KVelocity(motion);

    // 2 luma_pyramid（自动曝光档：平滑/闭式曝光参与后续曝光尺度；最远深度走 SPD 均值）
    const float logLuma = upscaleLogLumaClamped(currentLuma);
    const float smoothedLogLuma
        = upscaleSmoothAutoExposureLogLuma(logLuma, 1e5, 0.0166);
    const float exposureValue = upscaleAutoExposureFromLavg(smoothedLogLuma);
    const float4 fd = upscaleSpdReduce4(float4(0.0, 0.0, 2250.0, 0.0),
        float4(0.0, 0.0, 2255.0, 0.0), float4(0.0, 0.0, 2245.0, 0.0),
        float4(0.0, 0.0, 2251.0, 0.0));
    const float farthestDepthInMeters = fd.z;

    // 3 shading_change_pyramid / 4 shading_change：当前/上帧恒定集合 → 最小比例差 0.35
    UpscaleSampleSet curSet;
    UpscaleSampleSet prevSet;
    const float curVal = exposureValue;
    const float prevVal = 0.65 * exposureValue;
    curSet.samples[0] = curVal; curSet.samples[1] = curVal; curSet.samples[2] = curVal;
    curSet.samples[3] = curVal; curSet.samples[4] = curVal;
    prevSet.samples[0] = prevVal; prevSet.samples[1] = prevVal; prevSet.samples[2] = prevVal;
    prevSet.samples[3] = prevVal; prevSet.samples[4] = prevVal;
    const float rawDiff = computeMinimumDifference(curSet, prevSet);
    const float shadingSample
        = upscaleShadingChangeSample(float2(rawDiff, sign(rawDiff)));
    UpscaleShadingChangeLumaInfo shadingInfo;
    shadingInfo.samples[0] = shadingSample;
    shadingInfo.samples[1] = shadingSample * 0.6;
    shadingInfo.samples[2] = shadingSample * 0.3;
    const float shadingRaw = upscaleShadingChangeValue(shadingInfo, 1.0);

    // 5 prepare_reactivity 的数据面（遮挡/运动分歧/透明度）
    const float disocclusion = saturate(
        1.0 - upscaleDisocclusionSaturate(viewDepthMeters * 0.0003, 1.0) / 1.0);
    const float motionDivergence
        = upscaleMotionDivergenceFactor(1.5, 2.0, 0.05, velocity4K);
    const float finalReactive = max(motionDivergence, 0.001);

    // 6 luma_instability：历史比例 0.90/0.96（同号且更相似）→ factor = 1（分段常数）
    const float lumaScale = currentLuma * exposureValue;
    UpscaleLumaInstabilityData lid;
    lid.lumaHistory = float4(0.9, 0.96, 0.54, 0.36) * lumaScale;
    lid.lumaInstabilityFactor = 0.0;
    lid = computeLumaInstabilityFactor(lid, lumaScale, exposureValue);
    const float lumaFactor = lid.lumaInstabilityFactor;

    const float pixelA = probeChainPixel(velocityFactor, reactivenessScale,
        shadingChangeScale, accumulationAddedPerFrame, minDisocclusionAccumulation,
        sharpness, 0.4, shadingRaw, inputColor, exposureValue, velocity4K, motion,
        disocclusion, finalReactive, farthestDepthInMeters, lumaFactor);
    const float pixelB = probeChainPixel(velocityFactor, reactivenessScale,
        shadingChangeScale, accumulationAddedPerFrame, minDisocclusionAccumulation,
        sharpness, 0.1, shadingRaw, inputColor, exposureValue, velocity4K, motion,
        disocclusion, finalReactive, farthestDepthInMeters, lumaFactor);
    return pixelA + pixelB;
}

// ── 3B-2b-2a：pass 7 下沉纯数学链（velocityFactor → fHistoryWeight → kernelBias →
// Lanczos 权重 → upsample 累加/finalize → accumulateColorAndWeight → 输出）────────────
//
// 代表性输入（无纹理）：单像素，box 用两个样本夹住上采样色使 clamp 内点；
// 参数取使 saturate/min/max 走连续内点分支（velocityFactor/accumulation/velocity4K/
// downscaleFactorX 有梯度；disocclusion/shadingChange 走 history 支路为 0 属预期）。
[Differentiable]
float probeKernelBiasChain(float velocityFactor, float accumulation, float velocity4K,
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
    zeroData(d);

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
    return dot(kProbeSeed3, d.fHistoryColor);
}

export __extern_cpp void upscale_probe_chain(
    float p0, float p1, float p2, float p3, float p4, float p5,
    out float primal, out float g0, out float g1, out float g2, out float g3,
    out float g4, out float g5)
{
    const float params[6] = {p0, p1, p2, p3, p4, p5};
    primal = probeFullChain(params[0], params[1], params[2], params[3], params[4],
        params[5]);
    DifferentialPair<float> d0 = diffPair(p0, 0.0);
    DifferentialPair<float> d1 = diffPair(p1, 0.0);
    DifferentialPair<float> d2 = diffPair(p2, 0.0);
    DifferentialPair<float> d3 = diffPair(p3, 0.0);
    DifferentialPair<float> d4 = diffPair(p4, 0.0);
    DifferentialPair<float> d5 = diffPair(p5, 0.0);
    bwd_diff(probeFullChain)(d0, d1, d2, d3, d4, d5, 1.0);
    g0 = d0.d; g1 = d1.d; g2 = d2.d; g3 = d3.d; g4 = d4.d; g5 = d5.d;
}

/// 反向锚：故意"去掉一刀梯度"（模拟 velocity_factor 这一刀的 adjoint 丢失：前向值不变、
/// g0 置 0），正锚检具必须判 FAIL。
export __extern_cpp void upscale_probe_chain_dropped(
    float p0, float p1, float p2, float p3, float p4, float p5,
    out float primal, out float g0, out float g1, out float g2, out float g3,
    out float g4, out float g5)
{
    primal = probeFullChain(p0, p1, p2, p3, p4, p5);
    DifferentialPair<float> d0 = diffPair(p0, 0.0);
    DifferentialPair<float> d1 = diffPair(p1, 0.0);
    DifferentialPair<float> d2 = diffPair(p2, 0.0);
    DifferentialPair<float> d3 = diffPair(p3, 0.0);
    DifferentialPair<float> d4 = diffPair(p4, 0.0);
    DifferentialPair<float> d5 = diffPair(p5, 0.0);
    bwd_diff(probeFullChain)(d0, d1, d2, d3, d4, d5, 1.0);
    g0 = 0.0;
    g1 = d1.d; g2 = d2.d; g3 = d3.d; g4 = d4.d; g5 = d5.d;
}

/// 3B-2b-2a：pass 7 下沉链的 CPU 探针导出（case 36；6 梯度 = vf/accum/vel4k/discos/
/// shading/downscale）。
export __extern_cpp void upscale_probe_36(float x0, float x1, float x2, float x3,
    float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11,
    float x12, float x13, float x14, float x15, out float primal, out float g0,
    out float g1, out float g2, out float g3, out float g4, out float g5, out float g6,
    out float g7, out float g8, out float g9, out float g10, out float g11, out float g12,
    out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

    primal = probeKernelBiasChain(x0, x1, x2, x3, x4, x5);
    DifferentialPair<float> d0 = diffPair(x0, 0.0);
    DifferentialPair<float> d1 = diffPair(x1, 0.0);
    DifferentialPair<float> d2 = diffPair(x2, 0.0);
    DifferentialPair<float> d3 = diffPair(x3, 0.0);
    DifferentialPair<float> d4 = diffPair(x4, 0.0);
    DifferentialPair<float> d5 = diffPair(x5, 0.0);
    bwd_diff(probeKernelBiasChain)(d0, d1, d2, d3, d4, d5, 1.0);
    g0 = d0.d; g1 = d1.d; g2 = d2.d; g3 = d3.d; g4 = d4.d; g5 = d5.d;
}

/// 3B-2b-2d：pass6 adjoint 的 mask 通道链（raw 采样 mask 4 通道 → saturate →
/// upscaleLumaInstabilityWeightedFactor）。可微输入 = factor / mv.xy / mask.rgba；
/// 与 GPU `trainingInstabilityWeightedReplay` 同式（mask.a 不参与，梯度恒 0）。
[Differentiable]
float probeInstabilityAdjointChain(float factor, float2 motionVector, float4 maskSample)
{
    const float reactiveMask = saturate(maskSample[0]);
    const float disocclusion = saturate(maskSample[1]);
    const float shadingChange = saturate(maskSample[2]);
    return upscaleLumaInstabilityWeightedFactor(factor, motionVector, disocclusion,
        reactiveMask, shadingChange);
}

/// 3B-2b-2d：pass6 加权因子/邻接链的 CPU 探针导出（case 37；7 梯度 = factor/mv.x/mv.y/
/// mask.r/mask.g/mask.b/mask.a；mask.a 梯度恒 0 作通道锚）。
export __extern_cpp void upscale_probe_37(float x0, float x1, float x2, float x3,
    float x4, float x5, float x6, float x7, float x8, float x9, float x10, float x11,
    float x12, float x13, float x14, float x15, out float primal, out float g0,
    out float g1, out float g2, out float g3, out float g4, out float g5, out float g6,
    out float g7, out float g8, out float g9, out float g10, out float g11, out float g12,
    out float g13, out float g14, out float g15)
{
    primal = 0.0;
    g0 = 0.0; g1 = 0.0; g2 = 0.0; g3 = 0.0;
    g4 = 0.0; g5 = 0.0; g6 = 0.0; g7 = 0.0;
    g8 = 0.0; g9 = 0.0; g10 = 0.0; g11 = 0.0;
    g12 = 0.0; g13 = 0.0; g14 = 0.0; g15 = 0.0;

    primal = probeInstabilityAdjointChain(x0, float2(x1, x2),
        float4(x3, x4, x5, x6));
    DifferentialPair<float> d0 = diffPair(x0, 0.0);
    DifferentialPair<float2> dMv = diffPair(float2(x1, x2), float2(0.0, 0.0));
    DifferentialPair<float4> dMask
        = diffPair(float4(x3, x4, x5, x6), float4(0.0, 0.0, 0.0, 0.0));
    bwd_diff(probeInstabilityAdjointChain)(d0, dMv, dMask, 1.0);
    g0 = d0.d;
    g1 = dMv.d.x; g2 = dMv.d.y;
    g3 = dMask.d.x; g4 = dMask.d.y; g5 = dMask.d.z; g6 = dMask.d.w;
}
