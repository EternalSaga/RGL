// upscale_accumulate_sharpen.comp.slang —— 自家上采样 pass 7/8：时域累积 + 锐化时域项。
//
// 阶段 3 小步 H：把 vendor `Accumulate`（ffx_fsr3upscaler_accumulate.h + upsample.h +
// reproject.h + sample.h 的当前排列，非 LUT / fp32 解析路径）逐函数移植过来；
// 共享常量/纯函数在 `upscale_common.slang`。连续数学已拆成可加 `[Differentiable]` 的
// 纯函数（落点见函数注释与 common 头注）；本小步只做前向精确，**暂不写**
// `[Differentiable]` / 反向入口（下一小步统一做）。
//
// ## 当前排列（= vendor fp32 非 LUT 参考表 `build/fsr_oracle_fp32`）
//   HDR=1、LOW_RES_MV=1、JITTERED_MV=0、DEPTH_INVERTED=0、SHARPEN=1、
//   UPSAMPLE_USE_LANCZOS_TYPE=2（`Lanczos2ApproxSq` 多项式闭式）、
//   REPROJECT_USE_LANCZOS_TYPE=0（`Lanczos2` sin 闭式 + 4×4 双三次 + deringing）。
//   SHARPEN=1 ⟹ 本 pass 不直接写 upscaled_output（留给 rcas pass），只写
//   internalUpscaledColor（phase uav）与清零 newLocks。
//
// ## 绑定面（= upscale_tables 的 fp32 非 LUT 排列 accumulate_sharpen：srv 7 + uav 2 + sampler 1）
//   0 = g_inputExposure（外部曝光输入；1×1，0 回落 1.0）
//   1 = g_dilatedReactiveMasks（rgba8_unorm SRV）
//   2 = g_dilatedMotionVectors（rg16_sfloat SRV）
//   3 = g_internalUpscaledSrv（internalUpscaledColor 相位 srv，rgba16_sfloat）
//   4 = g_farthestDepthMip1（r16_sfloat SRV）
//   5 = g_lumaInstability（intermediateFp16x1 别名 SRV）
//   6 = g_inputColor（tonemap 当前色输入 / 链头）
//   7 = g_internalUpscaledUav（internalUpscaledColor 相位 uav，rgba16_sfloat）
//   8 = g_newLocks（RW，r8_unorm）
//   9 = g_linearClampSampler（vendor static s_LinearClamp）
//
// ## 线程组
//   [numthreads(8, 8, 1)]（= 表 accumulate_sharpen 8×8×1；dispatch 按上屏分辨率/8）
//
// ## 对应 vendor 源点（third_party/fsr/vendor/include/FidelityFX/gpu/fsr3upscaler/）
//   · `ffx_fsr3upscaler_accumulate.h`：`InitPassData`、`ComputeBaseAccumulationWeight`、
//     `ComputeUpsampledColorAndWeight`、`RectifyHistory`、`UpdateLockStatus`、
//     `Accumulate`（HDR tonemap/YCoCg 混合）、`ReprojectHistoryColor`
//   · `ffx_fsr3upscaler_upsample.h`：`Deringing`、`GetUpsampleLanczosWeight`、
//     `ComputeMaxKernelWeight`、`LoadPreparedColor`、`ComputeUpsampledColorAndWeight`
//   · `ffx_fsr3upscaler_reproject.h`：`ComputeReprojectedUVs`、`ReprojectHistoryColor`
//   · `ffx_fsr3upscaler_sample.h`：`Lanczos2` 参考闭式（4×4 双三次 + deringing）
//   · `ffx_fsr3upscaler_callbacks_glsl.h`：`LoadInputColor`、`Exposure`、`LoadDilatedMotionVector`、
//     `SampleDilatedReactiveMasks`、`SampleFarthestDepthMip1`、`SampleLumaInstability`、
//     `LoadHistory`/`SampleHistory`、`LoadRwNewLocks`/`StoreNewLocks`、
//     `StoreInternalColorAndWeight`
//
// 注：vendor `InitPassData` 里 `GetFarthestDepthMip1ResourceDimensions()` 用的是资源实际
// 尺寸（= maxRenderSize/2，见 `upscale_tables` 的 maxRenderHalf）；本实现用
// `push.maxRenderSize / 2` 等价表达，不额外绑定尺寸查询。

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

[[vk::push_constant]] UpscaleAccumulateSharpenPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(1, 0)]] Texture2D<float4> g_dilatedReactiveMasks;
[[vk::binding(2, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(3, 0)]] Texture2D<float4> g_internalUpscaledSrv;
[[vk::binding(4, 0)]] Texture2D<float> g_farthestDepthMip1;
[[vk::binding(5, 0)]] Texture2D<float> g_lumaInstability;
[[vk::binding(6, 0)]] Texture2D<float4> g_inputColor;
[[vk::binding(7, 0)]] RWTexture2D<float4> g_internalUpscaledUav;
[[vk::binding(8, 0)]] RWTexture2D<float> g_newLocks;
[[vk::binding(9, 0)]] SamplerState g_linearClampSampler;

/// vendor `AccumulationPassCommonParams`（本 pass 需要的标量子集；由 InitPassData 填）。
struct AccumulatePassParams
{
    int2 iPxHrPos;
    float2 fHrUv;
    float2 fLrUvJittered;
    float2 fLrUv_HwSampler;
    float2 fMotionVector;
    float2 fReprojectedHrUv;
    float f4KVelocity;
    float fDisocclusion;
    float fReactiveMask;
    float fShadingChange;
    float fAccumulation;
    float fLumaInstabilityFactor;
    float fFarthestDepthInMeters;
    bool bIsExistingSample;
    bool bIsNewSample;
};

/// vendor `AccumulationPassData`（去振铃盒 + 上下采样色/权重 + 历史色 + 锁）。
struct AccumulatePassData
{
    UpscaleRectificationBox clippingBox;
    float3 fUpsampledColor;
    float fUpsampledWeight;
    float3 fHistoryColor;
    float fHistoryWeight;
    float fLock;
    float fLockContributionThisFrame;
};

// ── vendor callbacks（binding 层，非纯函数）────────────────────────────────────────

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

/// vendor `LoadRwNewLocks`：读 r8_unorm 新锁图（当前像素）。
float loadRwNewLocks(int2 pxPos)
{
    return g_newLocks[pxPos];
}

/// vendor `SampleDilatedReactiveMasks`：`textureLod(linearClamp, uv, 0)`。
float4 sampleDilatedReactiveMasks(float2 uv)
{
    return g_dilatedReactiveMasks.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `SampleFarthestDepthMip1`：`textureLod(linearClamp, uv, 0).x`。
float sampleFarthestDepthMip1(float2 uv)
{
    return g_farthestDepthMip1.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `SampleLumaInstability`：`textureLod(linearClamp, uv, 0).x`。
float sampleLumaInstability(float2 uv)
{
    return g_lumaInstability.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `LoadInputColor`（texelFetch .rgb）。
float3 loadInputColor(int2 pxPos)
{
    return g_inputColor.Load(int3(pxPos, 0)).rgb;
}

/// vendor `LoadHistory`（texelFetch 4 通道，a = 上帧锁值）。
float4 loadHistory(int2 pxPos)
{
    return g_internalUpscaledSrv.Load(int3(pxPos, 0));
}

/// vendor `GetMotionVector`（LOW_RESOLUTION_MOTION_VECTORS=1：
/// `LoadDilatedMotionVector(int2(fHrUv * RenderSize()))`；截断方向 = int2(float2)）。
float2 getMotionVector(int2 pxHrPos, float2 fHrUv)
{
    const int2 mvPos = int2(fHrUv * float2(push.renderSize));
    return loadDilatedMotionVector(mvPos);
}

// ── 纯数学函数（可加 `[Differentiable]` 的落点逐条注释在函数头）────────────────────

/// vendor `LoadPreparedColor`：输入色 max(0) → 曝光 → YCoCg。
/// 可微落点：`max(0)`、乘曝光、线性 YCoCg 连续（`max` 折点保留前向）。
float3 loadPreparedColor(int2 samplePos)
{
    const float3 rgb = max(float3(0.0, 0.0, 0.0), loadInputColor(samplePos)) * exposure();
    return upscaleRgbToYCoCg(rgb);
}

/// vendor `ClampCoord`（sample.h）：4×4 历史采样邻域夹到 `[1, size-2]`（整数，非可微）。
int2 clampCoord(int2 pxSample, int2 pxOffset, int2 textureSize)
{
    int2 result = pxSample + pxOffset;
    result.x = max(1, min(result.x, textureSize.x - 2));
    result.y = max(1, min(result.y, textureSize.y - 2));
    return result;
}

/// vendor `Lanczos2(fColor0..3, t)`（sample.h）：四抽头 Lanczos2 一维重采样。
/// 可微落点：`sin`/加权除连续（权重 `< EPSILON` 折点保留前向）。
float4 lanczos2Resample(float4 c0, float4 c1, float4 c2, float4 c3, float t)
{
    const float w0 = upscaleLanczos2(-1.0 - t);
    const float w1 = upscaleLanczos2(-0.0 - t);
    const float w2 = upscaleLanczos2(1.0 - t);
    const float w3 = upscaleLanczos2(2.0 - t);
    return (w0 * c0 + w1 * c1 + w2 * c2 + w3 * c3) / (w0 + w1 + w2 + w3);
}

/// vendor `DeclareCustomTextureSample(HistorySample, Lanczos2, FetchHistorySamples)`：
/// 重投影历史色的 4×4 双三次 Lanczos2 采样 + 4 内点 deringing（REPROJECT Lanczos2 参考）。
/// 可微落点：双三次加权/deringing clamp 连续（坐标 floor/夹取与 clamp 折点保留前向）。
float4 historySample(float2 uv, int2 textureSize)
{
    float2 pxSample = (uv * float2(textureSize)) - float2(0.5, 0.5);
    const float2 pxFrac = frac(pxSample);
    pxSample.x = max(0.0, min(float(textureSize.x - 1), pxSample.x));
    pxSample.y = max(0.0, min(float(textureSize.y - 1), pxSample.y));
    const int2 px = int2(floor(pxSample));

    const float4 c00 = loadHistory(clampCoord(px, int2(-1, -1), textureSize));
    const float4 c10 = loadHistory(clampCoord(px, int2(0, -1), textureSize));
    const float4 c20 = loadHistory(clampCoord(px, int2(1, -1), textureSize));
    const float4 c30 = loadHistory(clampCoord(px, int2(2, -1), textureSize));
    const float4 c01 = loadHistory(clampCoord(px, int2(-1, 0), textureSize));
    const float4 c11 = loadHistory(clampCoord(px, int2(0, 0), textureSize));
    const float4 c21 = loadHistory(clampCoord(px, int2(1, 0), textureSize));
    const float4 c31 = loadHistory(clampCoord(px, int2(2, 0), textureSize));
    const float4 c02 = loadHistory(clampCoord(px, int2(-1, 1), textureSize));
    const float4 c12 = loadHistory(clampCoord(px, int2(0, 1), textureSize));
    const float4 c22 = loadHistory(clampCoord(px, int2(1, 1), textureSize));
    const float4 c32 = loadHistory(clampCoord(px, int2(2, 1), textureSize));
    const float4 c03 = loadHistory(clampCoord(px, int2(-1, 2), textureSize));
    const float4 c13 = loadHistory(clampCoord(px, int2(0, 2), textureSize));
    const float4 c23 = loadHistory(clampCoord(px, int2(1, 2), textureSize));
    const float4 c33 = loadHistory(clampCoord(px, int2(2, 2), textureSize));

    const float4 colorX0 = lanczos2Resample(c00, c10, c20, c30, pxFrac.x);
    const float4 colorX1 = lanczos2Resample(c01, c11, c21, c31, pxFrac.x);
    const float4 colorX2 = lanczos2Resample(c02, c12, c22, c32, pxFrac.x);
    const float4 colorX3 = lanczos2Resample(c03, c13, c23, c33, pxFrac.x);
    float4 colorXY = lanczos2Resample(colorX0, colorX1, colorX2, colorX3, pxFrac.y);

    // Deringing：4 个内点（c11/c21/c12/c22）逐分量 min/max 夹取（顺序同 vendor）。
    const float4 d0 = c11;
    float4 deringMin = d0;
    float4 deringMax = d0;
    deringMin = min(deringMin, c21);
    deringMax = max(deringMax, c21);
    deringMin = min(deringMin, c12);
    deringMax = max(deringMax, c12);
    deringMin = min(deringMin, c22);
    deringMax = max(deringMax, c22);
    colorXY = clamp(colorXY, deringMin, deringMax);
    return colorXY;
}

/// vendor `ComputeMaxKernelWeight`：`min(1.99, 1 + (1/downscale.x - 1))`。
/// 可微落点：关于 `downscaleFactor` 的有理式（`min` 折点保留前向）。
float computeMaxKernelWeight()
{
    const float kernelSizeBias = 1.0 + (1.0 / push.downscaleFactor.x - 1.0);
    return min(kMaxKernelWeight, kernelSizeBias);
}

/// vendor `ComputeBaseAccumulationWeight`：按 4K 速度把基础累积权重压向 0.15。
/// 可微落点：`lerp`/`saturate`/`min` 连续（折点保留前向）。
void computeBaseAccumulationWeight(const AccumulatePassParams params,
    inout AccumulatePassData data)
{
    float baseAccumulation = params.fAccumulation;
    baseAccumulation = min(baseAccumulation, lerp(baseAccumulation, kLowVelocityAccumulation,
        saturate(max(0.0, (params.f4KVelocity * push.velocityFactor) / 0.5))));
    data.fHistoryWeight = baseAccumulation;
}

/// vendor `UpdateLockStatus`：新样本清零锁 → 寿命衰减 → 本帧锁贡献 → 读新锁增强 →
/// 下一帧额外衰减 → 预期出屏杀锁。
/// 可微落点：连续减/饱和/lerp 链（`bIsNewSample`/`IsUvInside` 门与 `max/min` 折点保留前向）。
void updateLockStatus(const AccumulatePassParams params, inout AccumulatePassData data)
{
    data.fLock *= float(params.bIsNewSample == false);

    const float lifetimeDecreaseFactor = max(saturate(params.fShadingChange),
        max(params.fReactiveMask, params.fDisocclusion));
    data.fLock = max(0.0, data.fLock - lifetimeDecreaseFactor * kLockMax);

    data.fLockContributionThisFrame = saturate(
        saturate(data.fLock - kLockThreshold) * (kLockMax - kLockThreshold));

    const float newLockIntensity = loadRwNewLocks(params.iPxHrPos)
        * (1.0 - max(params.fShadingChange * 0.0, params.fReactiveMask));
    data.fLock = max(0.0, min(data.fLock + newLockIntensity, kLockMax));

    const float lifetimeDecrease
        = (0.1 / push.jitterPhaseCount) * (1.0 - lifetimeDecreaseFactor);
    data.fLock = max(0.0, data.fLock - lifetimeDecrease);

    const float2 estimatedUvNextFrame = params.fHrUv - params.fMotionVector;
    data.fLock *= float(upscaleIsUvInside(estimatedUvNextFrame) == true);
}

/// vendor `ComputeUpsampledColorAndWeight`：3×3 输入采样（HDR 首样本 tonemap）→
/// 近似 Lanczos 加权上采样 + 指数权重去振铃盒 → 归一化/deringing → 首样本盒中心分支。
/// 可微落点：权重多项式/盒/deringing 连续（整数采样坐标、首样本分支与 `>` 折点保留前向）。
void computeUpsampledColorAndWeight(const AccumulatePassParams params,
    inout AccumulatePassData data)
{
    const float2 dstOutputPos = float2(params.iPxHrPos) + float2(0.5, 0.5);
    const float2 srcOutputPos = dstOutputPos * push.downscaleFactor;
    const int2 srcInputPos = int2(floor(srcOutputPos));
    const float2 srcUnjitteredPos
        = (float2(srcInputPos) + float2(0.5, 0.5)) - push.jitterOffset;
    const float2 baseSampleOffset = srcUnjitteredPos - srcOutputPos;

    int2 offsetTL;
    offsetTL.x = (srcUnjitteredPos.x > srcOutputPos.x) ? -2 : -1;
    offsetTL.y = (srcUnjitteredPos.y > srcOutputPos.y) ? -2 : -1;

    const bool flipRow = srcUnjitteredPos.y > srcOutputPos.y;
    const bool flipCol = srcUnjitteredPos.x > srcOutputPos.x;
    const float2 offsetTLf = float2(offsetTL);
    const bool isInitialSample = (params.fAccumulation == 0.0);

    float3 samples[9];
    int sampleIndex = 0;
    for (int row = 0; row < 3; ++row)
    {
        for (int col = 0; col < 3; ++col)
        {
            const int2 sampleColRow
                = int2(flipCol ? (3 - col) : col, flipRow ? (3 - row) : row);
            const int2 srcSamplePos = srcInputPos + offsetTL + sampleColRow;
            const int2 sampleCoord
                = upscaleClampLoad(srcSamplePos, int2(0, 0), push.renderSize);
            samples[sampleIndex] = loadPreparedColor(sampleCoord);
            ++sampleIndex;
        }
    }
    if (isInitialSample)
    {
        for (int i = 0; i < 9; ++i)
            samples[i] = upscaleRgbToYCoCg(upscaleTonemap(upscaleYCoCgToRgb(samples[i])));
    }

    const float kernelBiasMax = computeMaxKernelWeight();
    const float kernelBiasMin = max(1.0, ((1.0 + kernelBiasMax) * 0.3));
    const float kernelBiasWeight = min(1.0 - params.fDisocclusion * 0.5,
        min(1.0 - params.fShadingChange, saturate(data.fHistoryWeight * 5.0)));
    const float kernelBias = lerp(kernelBiasMin, kernelBiasMax, kernelBiasWeight);

    sampleIndex = 0;
    for (int row = 0; row < 3; ++row)
    {
        for (int col = 0; col < 3; ++col)
        {
            const int2 sampleColRow
                = int2(flipCol ? (3 - col) : col, flipRow ? (3 - row) : row);
            const float2 offset = offsetTLf + float2(sampleColRow);
            const float2 srcSampleOffset = baseSampleOffset + offset;

            const int2 srcSamplePos = srcInputPos + offsetTL + sampleColRow;
            const float onScreenFactor
                = float(upscaleIsOnScreen(srcSamplePos, push.renderSize));

            if (!isInitialSample)
            {
                const float sampleWeight = onScreenFactor
                    * upscaleGetUpsampleLanczosWeight(srcSampleOffset, kernelBias);
                data.fUpsampledColor += samples[sampleIndex] * sampleWeight;
                data.fUpsampledWeight += sampleWeight;
            }

            {
                const float srcSampleOffsetSq = dot(srcSampleOffset, srcSampleOffset);
                const float boxSampleWeight
                    = exp(kRectificationCurveBias * srcSampleOffsetSq) * onScreenFactor;
                const bool initialSample = (row == 0) && (col == 0);
                data.clippingBox = upscaleRectificationBoxAddSample(initialSample,
                    data.clippingBox, samples[sampleIndex], boxSampleWeight);
            }
            ++sampleIndex;
        }
    }

    data.clippingBox = upscaleRectificationBoxComputeVarianceBoxData(data.clippingBox);

    data.fUpsampledWeight *= float(data.fUpsampledWeight > kUpscalerEpsilon);

    if (data.fUpsampledWeight > kUpscalerEpsilon)
    {
        data.fUpsampledColor = data.fUpsampledColor / data.fUpsampledWeight;
        data.fUpsampledWeight *= kAverageLanczosWeightPerFrame;
        data.fUpsampledColor = clamp(data.fUpsampledColor, data.clippingBox.aabbMin,
            data.clippingBox.aabbMax);
    }

    if (isInitialSample)
    {
        data.fUpsampledColor = upscaleRgbToYCoCg(
            upscaleInverseTonemap(upscaleYCoCgToRgb(data.clippingBox.boxCenter)));
        data.fUpsampledWeight = 1.0;
        data.fHistoryWeight = 0.0;
    }
}

/// vendor `RectifyHistory`：按速度/最远深度/累积/反应性/明暗变化把历史色拉回去振铃盒。
/// 可微落点：盒缩放/归一化/`lerp` 连续（`length > 1` 门与 `pow` 2 次根折点保留前向）。
void rectifyHistory(const AccumulatePassParams params, inout AccumulatePassData data)
{
    const float velocityFactor4K = saturate(params.f4KVelocity / 20.0);
    const float distanceFactor = saturate(0.75 - params.fFarthestDepthInMeters / 20.0);
    const float accumulationFactor = 1.0 - params.fAccumulation;
    const float reactiveFactor = pow(params.fReactiveMask, 1.0 / 2.0);
    const float shadingChangeFactor = params.fShadingChange;
    const float boxScaleT = max(velocityFactor4K, max(distanceFactor,
        max(accumulationFactor, max(reactiveFactor, shadingChangeFactor))));

    const float boxScale = lerp(3.0, 1.0, boxScaleT);
    const float3 scaledBoxVec
        = data.clippingBox.boxVec * float3(1.7, 1.0, 1.0) * boxScale;
    const float3 clampedScaledBoxVec = max(scaledBoxVec,
        float3(kRectificationBoxVecMin, kRectificationBoxVecMin, kRectificationBoxVecMin));
    const float3 transformedHistoryColor
        = (data.fHistoryColor - data.clippingBox.boxCenter) / clampedScaledBoxVec;

    if (length(transformedHistoryColor) > 1.0)
    {
        const float3 clampedHistoryColor = normalize(transformedHistoryColor);
        const float3 finalClampedHistoryColor
            = (clampedHistoryColor * scaledBoxVec) + data.clippingBox.boxCenter;
        const float historyContribution
            = max(params.fLumaInstabilityFactor, data.fLockContributionThisFrame)
            * params.fAccumulation * (1.0 - params.fDisocclusion);
        data.fHistoryColor = lerp(finalClampedHistoryColor, data.fHistoryColor,
            saturate(historyContribution));
    }
}

/// vendor `Accumulate(params, data)`（HDR 路径）：权重保护 → YCoCg tonemap → alpha 混合 →
/// 回 RGB 做 inverse tonemap。
/// 可微落点：lerp/有理式/tonemap 连续（`>` 保护与 `max` 折点保留前向）。
void accumulateColorAndWeight(const AccumulatePassParams params, inout AccumulatePassData data)
{
    data.fHistoryWeight *= float(data.fHistoryWeight > kUpscalerFp16Min);
    data.fHistoryWeight = max(kUpscalerEpsilon, data.fHistoryWeight + data.fUpsampledWeight);

    data.fUpsampledColor
        = upscaleRgbToYCoCg(upscaleTonemap(upscaleYCoCgToRgb(data.fUpsampledColor)));
    data.fHistoryColor
        = upscaleRgbToYCoCg(upscaleTonemap(upscaleYCoCgToRgb(data.fHistoryColor)));

    const float alpha = saturate(data.fUpsampledWeight / data.fHistoryWeight);
    data.fHistoryColor = lerp(data.fHistoryColor, data.fUpsampledColor, alpha);
    data.fHistoryColor = upscaleYCoCgToRgb(data.fHistoryColor);
    data.fHistoryColor = upscaleInverseTonemap(data.fHistoryColor);
}

/// vendor `ReprojectHistoryColor`：重投影历史采样（Lanczos2 参考闭式）→ 去曝光/曝光 →
/// YCoCg，并带出上帧锁值。
/// 可微落点：采样权重/乘曝光/YCoCg 连续（坐标夹取与 deringing clamp 折点保留前向）。
void reprojectHistoryColor(AccumulatePassParams params, inout AccumulatePassData data)
{
    const float4 reprojectedHistory
        = historySample(params.fReprojectedHrUv, push.previousFrameUpscaleSize);
    data.fHistoryColor = reprojectedHistory.rgb;
    data.fHistoryColor *= push.deltaPreExposure;
    data.fHistoryColor *= exposure();
    data.fHistoryColor = upscaleRgbToYCoCg(data.fHistoryColor);
    data.fLock = reprojectedHistory.w;
}

/// vendor `InitPassData`：UV/抖动/速度/重投影/历史不稳定度/最远深度/反应性掩膜初始化。
/// 可微落点：UV 与权重缩放连续；圆整量化门、`IsUvInside` 与 `==0` 判据是离散点（保留前向）。
void initPassData(int2 pxHrPos, out AccumulatePassParams params, out AccumulatePassData data)
{
    params.iPxHrPos = pxHrPos;
    const float2 hrUv = (float2(pxHrPos) + float2(0.5, 0.5)) / float2(push.upscaleSize);
    params.fHrUv = hrUv;
    params.fLrUvJittered = hrUv + push.jitterOffset / float2(push.renderSize);
    params.fLrUv_HwSampler
        = upscaleClampUv(params.fLrUvJittered, push.renderSize, push.maxRenderSize);

    params.fMotionVector = getMotionVector(pxHrPos, hrUv);
    params.f4KVelocity = upscaleGet4KVelocity(params.fMotionVector);

    params.fReprojectedHrUv = params.fHrUv + params.fMotionVector;
    params.bIsExistingSample = upscaleIsUvInside(params.fReprojectedHrUv);

    const float2 lumaInstabilityUvHw
        = upscaleClampUv(hrUv, push.renderSize, push.maxRenderSize);
    params.fLumaInstabilityFactor = sampleLumaInstability(lumaInstabilityUvHw);

    const float2 farthestDepthUv = upscaleClampUv(params.fLrUvJittered,
        push.renderSize / 2, push.maxRenderSize / 2);
    params.fFarthestDepthInMeters = sampleFarthestDepthMip1(farthestDepthUv);
    params.bIsNewSample = (params.bIsExistingSample == false || 0.0 == push.frameIndex);

    const float4 dilatedReactiveMasks = sampleDilatedReactiveMasks(params.fLrUv_HwSampler);
    params.fReactiveMask = saturate(dilatedReactiveMasks[kReactiveChannel]);
    params.fDisocclusion = saturate(dilatedReactiveMasks[kDisocclusionChannel]);
    params.fShadingChange = saturate(dilatedReactiveMasks[kScShadingChangeChannel]);
    params.fAccumulation = saturate(dilatedReactiveMasks[kAccumulationChannel]);
    params.fAccumulation *= float(round(params.fAccumulation * 100.0) > 1.0);

    data.clippingBox = UpscaleRectificationBox(
        float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0),
        float3(0.0, 0.0, 0.0), 0.0);
    data.fUpsampledColor = float3(0.0, 0.0, 0.0);
    data.fHistoryColor = float3(0.0, 0.0, 0.0);
    data.fHistoryWeight = 1.0;
    data.fUpsampledWeight = 0.0;
    data.fLock = 0.0;
    data.fLockContributionThisFrame = 0.0;
}

/// vendor `Accumulate(FfxInt32x2 iPxHrPos)`：一像素完整时域累积流程。
void accumulateKernel(int2 pxHrPos)
{
    AccumulatePassParams params;
    AccumulatePassData data;
    initPassData(pxHrPos, params, data);

    if (params.bIsExistingSample && !params.bIsNewSample)
        reprojectHistoryColor(params, data);

    updateLockStatus(params, data);
    computeBaseAccumulationWeight(params, data);
    computeUpsampledColorAndWeight(params, data);
    rectifyHistory(params, data);
    accumulateColorAndWeight(params, data);

    data.fHistoryColor /= exposure();
    data.fHistoryColor = max(data.fHistoryColor, float3(0.0, 0.0, 0.0));

    g_internalUpscaledUav[pxHrPos] = float4(data.fHistoryColor, data.fLock);
    g_newLocks[pxHrPos] = 0.0;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const int2 pxPos = int2(tid.xy);
    if (pxPos.x >= push.upscaleSize.x || pxPos.y >= push.upscaleSize.y)
        return;
    accumulateKernel(pxPos);
}
