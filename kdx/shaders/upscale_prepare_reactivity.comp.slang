// upscale_prepare_reactivity.comp.slang —— 自家上采样 pass 5/8：反应性/遮挡/新锁准备。
//
// 阶段 3 小步 G：把 vendor `PrepareReactivity`（ffx_fsr3upscaler_prepare_reactivity.h 及其
// 回调，非 LUT / fp32 解析路径）逐函数移植过来；共享常量/纯函数在 `upscale_common.slang`。
// 反应性专属纯数学在可 import 的 `upscale_math_reactivity.slang`（已标 `[Differentiable]`）；
// `computeDisocclusions` / `computeMotionDivergence` 亦标 `[Differentiable]`，非可微点
// 口径见各函数注释与 common 头注。
//
// ## 绑定面（= upscale_tables 的 fp32 非 LUT 表 prepare_reactivity：srv 9 + uav 3 + sampler 1）
//   0 = g_reconstructedPrevNearestDepth（r32_uint SRV；uintBitsToFloat 读回）
//   1 = g_dilatedMotionVectors（rg16_sfloat SRV）
//   2 = g_dilatedDepth（r32_sfloat SRV）
//   3 = g_inputReactiveMask（外部输入；缺省 1×1 default 反应性掩膜）
//   4 = g_inputTransparencyAndCompositionMask（外部输入；缺省 1×1 default）
//   5 = g_accumulationSrv（accumulation 相位 srv，r8_unorm）
//   6 = g_shadingChange（r8_unorm SRV）
//   7 = g_currentLuma（currentLuma SRV，r16_sfloat）
//   8 = g_inputExposure（外部曝光输入；1×1，0 回落 1.0）
//   9 = g_dilatedReactiveMasks（RW，rgba8_unorm）
//  10 = g_newLocks（RW，r8_unorm）
//  11 = g_accumulationUav（accumulation 相位 uav，r8_unorm）
//  12 = g_linearClampSampler（vendor static s_LinearClamp）
//  13 = g_trainableParams（`StructuredBuffer<UpscaleTrainableParams>`；阶段 3B-1 参数缓冲）
//
// ## 线程组
//   [numthreads(8, 8, 1)]（= 表 prepare_reactivity 8×8×1）
//
// ## 对应 vendor 源点（third_party/fsr/vendor/include/FidelityFX/gpu/fsr3upscaler/）
//   · `ffx_fsr3upscaler_prepare_reactivity.h`：`ComputeDisocclusions`（bilinear 邻域深度差
//     + `Ksep` 分离阈值）、`ComputeMotionDivergence`（重投影核深度比/速度置信度）、
//     `DilateReactiveMasks`（3×3 max）、`DilateTransparencyAndCompositionMasks`（ClampUv +
//     线性采样）、`ComputeThinFeatureConfidence`（9 邻域 luma 相似模式 + 4 拒绝掩膜）、
//     `UpdateAccumulation`（`ffxLerp` 累积/遮挡更新 + `round(x*100)>1` 量化门）、
//     `ComputeShadingChange`（半分辨率重投影采样）、`PrepareReactivity`
//   · `ffx_fsr3upscaler_callbacks_glsl.h`：`LoadReactiveMask`（texelFetch×reactivenessScale）、
//     `LoadReconstructedPrevDepth`（uintBitsToFloat）、`LoadDilatedMotionVector`/
//     `LoadDilatedDepth`/`LoadCurrentLuma`/`Exposure`、`SampleAccumulation`/
//     `SampleShadingChange`/`SampleTransparencyAndCompositionMask`、`StoreDilatedReactiveMasks`/
//     `StoreNewLocks`/`StoreAccumulation`
//   · `ffx_fsr3upscaler_common.h`：`GetBilinearSamplingData`/`ClampUv`/`ComputeHrPosFromLrPos`/
//     `GetViewSpaceDepth`/`ReconstructedDepthMvPxThreshold`/`MinDividedByMax`
//
// 注：vendor `PrepareReactivity` 里的 `f4KVelocity`/`fDilatedUv`/`fDepthInMeters` 与
// `ComputeMotionDivergence` 里的 `fMaxLen` 计算后未参与任何输出表达式（编译器 DCE），本移植
// 保留语义但不重算死局部量。
// ## 固定反向代理（docs/FSR纳入自身_规范.md §3.4）
//   硬谓词/阈值门（IsUvInside/IsOnScreen/细特征位掩码与门/粗细门）= stop-grad；
//   min/max/saturate/lerp/clamp 折点 = 内置次梯度/所走分支；floor/int 坐标与纹理读
//   = stop-grad/常数；`no_diff(round)` 量化门 stop-grad；写入 r8/rgba8 存储量化 = STE。
//
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// Binding slots/thread-group/push contract derive from FidelityFX SDK v1.1.4
// (commit c6efa6b) FSR3-upscaler pass layouts.
//
// Copyright (C) 2024 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

import upscale_params;
import upscale_common;
import upscale_math_reactivity;

[[vk::push_constant]] UpscalePrepareReactivityPush push;

[[vk::binding(0, 0)]] Texture2D<uint> g_reconstructedPrevNearestDepth;
[[vk::binding(1, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(2, 0)]] Texture2D<float> g_dilatedDepth;
[[vk::binding(3, 0)]] Texture2D<float> g_inputReactiveMask;
[[vk::binding(4, 0)]] Texture2D<float> g_inputTransparencyAndCompositionMask;
[[vk::binding(5, 0)]] Texture2D<float> g_accumulationSrv;
[[vk::binding(6, 0)]] Texture2D<float> g_shadingChange;
[[vk::binding(7, 0)]] Texture2D<float> g_currentLuma;
[[vk::binding(8, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(9, 0)]] RWTexture2D<float4> g_dilatedReactiveMasks;
[[vk::binding(10, 0)]] RWTexture2D<float> g_newLocks;
[[vk::binding(11, 0)]] RWTexture2D<float> g_accumulationUav;
[[vk::binding(12, 0)]] SamplerState g_linearClampSampler;
[[vk::binding(13, 0)]] StructuredBuffer<UpscaleTrainableParams> g_trainableParams;

/// vendor `LoadReconstructedPrevDepth`：uint 位模式 → float。
float loadReconstructedPrevDepth(int2 pxPos)
{
    return asfloat(g_reconstructedPrevNearestDepth.Load(int3(pxPos, 0)));
}

/// vendor `LoadDilatedMotionVector`（texelFetch .xy）。
float2 loadDilatedMotionVector(int2 pxPos)
{
    return g_dilatedMotionVectors.Load(int3(pxPos, 0)).xy;
}

/// vendor `LoadDilatedDepth`（texelFetch .r）。
float loadDilatedDepth(int2 pxPos)
{
    return g_dilatedDepth.Load(int3(pxPos, 0));
}

/// vendor `LoadReactiveMask`：texelFetch .r × reactivenessScale。
float loadReactiveMask(int2 pxPos)
{
    return g_inputReactiveMask.Load(int3(pxPos, 0)) * g_trainableParams[0].reactivenessScale;
}

/// vendor `LoadCurrentLuma`（texelFetch .r）。
float loadCurrentLuma(int2 pxPos)
{
    return g_currentLuma.Load(int3(pxPos, 0));
}

/// vendor `Exposure`：1×1 曝光纹理读 .x，0 回落 1.0。
float exposure()
{
    float value = g_inputExposure.Load(int3(0, 0, 0));
    if (value == 0.0)
        value = 1.0;
    return value;
}

/// vendor `SampleAccumulation`：`textureLod(linearClamp, uv, 0).x`。
float sampleAccumulation(float2 uv)
{
    return g_accumulationSrv.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `SampleShadingChange`：`textureLod(...).x × shadingChangeScale`。
float sampleShadingChange(float2 uv)
{
    return g_shadingChange.SampleLevel(g_linearClampSampler, uv, 0.0)
        * g_trainableParams[0].shadingChangeScale;
}

/// vendor `SampleTransparencyAndCompositionMask`：`textureLod(...).x`。
float sampleTransparencyAndCompositionMask(float2 uv)
{
    return g_inputTransparencyAndCompositionMask.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `ComputeDisocclusions`：按（4K 速度阈值筛过的）重投影双线性邻域比较当前/上帧
/// 最近深度，累计遮挡并归一。
/// 可微落点：`saturate(Ksep·halfW·depth/depthDiff)` 与线性权重式连续（阈值/IsOnScreen/
/// `depthDifference > kUpscalerFp32Min` 折点保留前向）。
/// 非可微点：`upscaleGet4KVelocity` 阈值门、`floor` 基点（`no_diff`）、`IsOnScreen`/
/// `ClampLoad` 整数坐标、`loadReconstructedPrevDepth` 纹理读（视为常数）——保留前向。
[Differentiable]
float computeDisocclusions(float2 uv, float2 motionVector, float currentDepthViewSpace)
{
    const float nearestDepthInMeters
        = min(currentDepthViewSpace * push.viewSpaceToMetersFactor, kUpscalerFp16Max);
    const float reconstructedDepthMvThreshold
        = upscaleReconstructedDepthMvPxThreshold(nearestDepthInMeters);
    motionVector
        *= (upscaleGet4KVelocity(motionVector) > reconstructedDepthMvThreshold) ? 1.0 : 0.0;

    const float2 reprojectedUv = uv + motionVector;
    const float2 pxSample
        = (reprojectedUv * float2(push.renderSize)) - float2(0.5, 0.5);
    const int2 basePos = int2(no_diff(floor(pxSample)));
    const float4 weights = upscaleBilinearWeights(reprojectedUv, push.renderSize);
    const int2 offsets[4] = {int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1)};

    float disocclusion = 0.0;
    float weightSum = 0.0;
    bool potential = true;
    [MaxIters(4)]
    for (int i = 0; i < 4 && potential; ++i)
    {
        const int2 offset = offsets[i];
        const int2 samplePos = upscaleClampLoad(basePos, offset, push.renderSize);
        if (upscaleIsOnScreen(samplePos, push.renderSize))
        {
            const float weight = weights[i];
            if (weight > kReconstructedDepthBilinearWeightThreshold)
            {
                const float prevNearestDepthViewSpace = upscaleGetViewSpaceDepth(
                    push.deviceToViewDepth, loadReconstructedPrevDepth(samplePos));
                const float depthDifference = currentDepthViewSpace - prevNearestDepthViewSpace;
                potential = potential && (depthDifference > kUpscalerFp32Min);
                if (potential)
                {
                    const float halfViewportWidth = length(float2(push.renderSize) * 0.5);
                    const float depthThreshold
                        = max(currentDepthViewSpace, prevNearestDepthViewSpace);
                    const float requiredDepthSeparation
                        = kDisocclusionDepthSeparationKsep * halfViewportWidth * depthThreshold;
                    disocclusion += upscaleDisocclusionSaturate(
                        requiredDepthSeparation, depthDifference) * weight;
                    weightSum += weight;
                }
            }
        }
    }
    disocclusion = (potential && weightSum > 0.0)
        ? saturate(1.0 - disocclusion / weightSum) : 0.0;
    return disocclusion;
}

/// vendor `ComputeMotionDivergence`：重投影点处的 dilation 深度/速度场与当前点做置信度比。
/// 可微落点：`MinDividedByMax`/`saturate`/乘法链连续（除零与折点保留前向）。
/// 非可微点：重投影坐标 `int2(...)` 整数化（导数 0）与纹理读视为常数，保留前向。
[Differentiable]
float computeMotionDivergence(float2 uv, float2 motionVector, float currentDepthSample)
{
    const int2 pxReprojectedPos = int2((uv + motionVector) * float2(push.renderSize));
    const float reprojectedDepth = loadDilatedDepth(pxReprojectedPos);
    const float2 reprojectedMotionVector = loadDilatedMotionVector(pxReprojectedPos);

    const float reprojectedVelocity = upscaleGet4KVelocity(reprojectedMotionVector);
    const float velocity4K = upscaleGet4KVelocity(motionVector);

    const float nucleusDepthInMeters = upscaleGetViewSpaceDepthInMeters(
        push.deviceToViewDepth, reprojectedDepth, push.viewSpaceToMetersFactor);
    const float currentDepthInMeters = upscaleGetViewSpaceDepthInMeters(
        push.deviceToViewDepth, currentDepthSample, push.viewSpaceToMetersFactor);

    return upscaleMotionDivergenceFactor(
        nucleusDepthInMeters, currentDepthInMeters, reprojectedVelocity, velocity4K);
}

/// vendor `DilateReactiveMasks`：3×3 邻域反应性掩膜取 max（顺序 = 行优先 y,x）。
float dilateReactiveMasks(int2 pxPos)
{
    float dilatedReactiveMasks = 0.0;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            const int2 sampleCoord = upscaleClampLoad(pxPos, int2(x, y), push.renderSize);
            dilatedReactiveMasks = max(dilatedReactiveMasks, loadReactiveMask(sampleCoord));
        }
    }
    return dilatedReactiveMasks;
}

/// vendor `DilateTransparencyAndCompositionMasks`：ClampUv(RenderSize, mask 资源尺寸) 后
/// 线性采样透明度/合成掩膜。
float dilateTransparencyAndCompositionMasks(float2 uv)
{
    uint maskWidth = 0u;
    uint maskHeight = 0u;
    g_inputTransparencyAndCompositionMask.GetDimensions(maskWidth, maskHeight);
    const float2 uvMask = upscaleClampUv(
        uv, push.renderSize, int2(int(maskWidth), int(maskHeight)));
    return sampleTransparencyAndCompositionMask(uvMask);
}

/// vendor `ComputeThinFeatureConfidence`：9 邻域 luma 相似模式 + 4 个拒绝掩膜判细脊，
/// 返回 `1 - lumaMin/lumaMax`。
/// 可微落点：`(samples[i]-nucleus)/(lumaMax-lumaMin)` 的 luma 差/比式连续（位掩码/阈值/
/// ridge 判定是离散点，保留前向）。
float computeThinFeatureConfidence(int2 pxPos)
{
    const int sampleCount = 9;
    const int2 sampleOffsets[sampleCount] = {
        int2(+0, +0), int2(-1, -1), int2(0, -1), int2(1, -1), int2(-1, 0),
        int2(1, 0), int2(-1, 1), int2(0, 1), int2(1, 1),
    };

    float samples[sampleCount];
    float lumaMin = kUpscalerFp32Max;
    float lumaMax = kUpscalerFp32Min;
    for (int i = 0; i < sampleCount; ++i)
    {
        const int2 samplePos = upscaleClampLoad(pxPos, sampleOffsets[i], push.renderSize);
        samples[i] = loadCurrentLuma(samplePos) * exposure();
        lumaMin = min(lumaMin, samples[i]);
        lumaMax = max(lumaMax, samples[i]);
    }

    float dissimilarLumaMin = kUpscalerFp32Max;
    float dissimilarLumaMax = 0.0;
    // vendor SETBIT(i) = 1U << i；nucleus = bit0。4 个拒绝掩膜 = 角点 2×2 + nucleus：
    // 上左(1,2,4,0)=0x17、上右(2,3,5,0)=0x2D、下左(4,6,7,0)=0xD1、下右(5,7,8,0)=0x1A1。
    const uint rejectionMasks[4] = {0x17u, 0x2Du, 0xD1u, 0x1A1u};

    uint patternMask = 1u;
    for (int i = 1; i < sampleCount; ++i)
    {
        const float difference
            = abs(samples[i] - samples[0]) / (lumaMax - lumaMin);
        if (difference < kThinFeatureLumaSimilarityThreshold)
            patternMask |= (1u << uint(i));
        else
        {
            dissimilarLumaMin = min(dissimilarLumaMin, samples[i]);
            dissimilarLumaMax = max(dissimilarLumaMax, samples[i]);
        }
    }

    const bool isRidge
        = samples[0] > dissimilarLumaMax || samples[0] < dissimilarLumaMin;
    if (!isRidge)
        return 0.0;
    for (int i = 0; i < 4; ++i)
        if ((patternMask & rejectionMasks[i]) == rejectionMasks[i])
            return 0.0;
    return 1.0 - lumaMin / lumaMax;
}

/// vendor `UpdateAccumulation`：重投影采样上帧累积 → shadingChange/遮挡两段 lerp →
/// 量化门（round(x·100)>1）→ 存回并返回当前累积量。
/// 可微落点：两段 `lerp` 与 `saturate` 连续；`round(...) > 1` 量化门是离散点（保留前向）。
float updateAccumulation(int2 pxPos, float2 uv, float2 motionVector, float disocclusion,
    float shadingChange)
{
    const float2 reprojectedUv = uv + motionVector;
    float accumulation = 0.0;
    if (upscaleIsUvInside(reprojectedUv))
    {
        const float2 reprojectedUvHw = upscaleClampUv(
            reprojectedUv, push.previousFrameRenderSize, push.maxRenderSize);
        accumulation = saturate(sampleAccumulation(reprojectedUvHw));
    }
    const float2 updated = upscaleUpdateAccumulationPure(accumulation, shadingChange,
        disocclusion, g_trainableParams[0].accumulationAddedPerFrame,
        g_trainableParams[0].minDisocclusionAccumulation);
    g_accumulationUav[pxPos] = updated.y;
    return updated.x;
}

/// vendor `ComputeShadingChange`：去抖动后 ClampUv 到半分辨率明暗变化图并线性采样缩放。
float computeShadingChange(float2 uv)
{
    const float2 shadingChangeUv = upscaleClampUv(
        uv - push.jitterOffset / float2(push.renderSize),
        upscaleShadingChangeRenderSize(push.renderSize),
        upscaleShadingChangeMaxRenderSize(push.maxRenderSize));
    return saturate(sampleShadingChange(shadingChangeUv));
}

/// vendor `PrepareReactivity`：4 通道输出（REACTIVE/DISOCCLUSION/SHADING_CHANGE/ACCUMULAION）
/// + 细特征锁强度写入上屏网格。
void prepareReactivityKernel(int2 pxPos)
{
    const float2 uv = (float2(pxPos) + float2(0.5, 0.5)) / float2(push.renderSize);
    const float2 motionVector = loadDilatedMotionVector(pxPos);
    const float dilatedDepth = loadDilatedDepth(pxPos);

    const float disocclusion = computeDisocclusions(
        uv, motionVector, upscaleGetViewSpaceDepth(push.deviceToViewDepth, dilatedDepth));
    const float shadingChange = max(dilateReactiveMasks(pxPos), computeShadingChange(uv));
    const float motionDivergence = computeMotionDivergence(uv, motionVector, dilatedDepth);
    const float dilatedTransparency = dilateTransparencyAndCompositionMasks(uv);
    const float finalReactiveness = max(motionDivergence, dilatedTransparency);

    const float accumulation
        = updateAccumulation(pxPos, uv, motionVector, disocclusion, shadingChange);

    float4 output;
    output[kReactiveChannel] = finalReactiveness;
    output[kDisocclusionChannel] = disocclusion;
    output[kScShadingChangeChannel] = shadingChange;
    output[kAccumulationChannel] = accumulation;
    g_dilatedReactiveMasks[pxPos] = output;

    const float lockStrength = computeThinFeatureConfidence(pxPos);
    if (lockStrength > kThinFeatureLockMinStrength)
    {
        const int2 hrPos = upscaleComputeHrPosFromLrPos(
            pxPos, push.renderSize, push.upscaleSize, push.jitterOffset);
        g_newLocks[hrPos] = lockStrength;
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const int2 pxPos = int2(tid.xy);
    if (pxPos.x >= push.renderSize.x || pxPos.y >= push.renderSize.y)
        return;
    prepareReactivityKernel(pxPos);
}
