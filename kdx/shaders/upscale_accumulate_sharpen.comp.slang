// upscale_accumulate_sharpen.comp.slang —— 自家上采样 pass 7/8：时域累积 + 锐化时域项。
//
// 阶段 3 小步 H：把 vendor `Accumulate`（ffx_fsr3upscaler_accumulate.h + upsample.h +
// reproject.h + sample.h 的当前排列，非 LUT / fp32 解析路径）逐函数移植过来；
// 共享常量/纯函数在 `upscale_common.slang`；时域累积纯数学在可 import 的
// `upscale_math_accumulate.slang`（已标 `[Differentiable]`）。绑定层保留在本文件，
// 连续数学前向逐位不变。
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
//  10 = g_trainableParams（`StructuredBuffer<UpscaleTrainableParams>`；阶段 3B-1 参数缓冲）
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

// ## 固定反向代理（docs/FSR纳入自身_规范.md §3.4）
//   首样本/出屏/新样本/亮度门 = stop-grad；floor/整数坐标与历史夹具读 = 常数；
//   min/max/clamp/saturate/length/normalize 折点 = 次梯度/所走分支；初始化量化门
//   `round(acc*kAccumulationQuantizeScale)>1` = stop-grad；写入 internalUpscaledColor
//   与 newLocks 的存储量化 = STE。

import upscale_params;
import upscale_common;
import upscale_math_accumulate;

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
[[vk::binding(10, 0)]] StructuredBuffer<UpscaleTrainableParams> g_trainableParams;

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

// ── 绑定层函数（纹理/push 读取；连续数学在 upscale_math_accumulate.slang）──────────────

/// vendor `LoadPreparedColor`：输入色 max(0) → 曝光 → YCoCg。
/// 可微落点：`max(0)`、乘曝光、线性 YCoCg 连续（`max` 折点保留前向）。
float3 loadPreparedColor(int2 samplePos)
{
    return upscalePrepareColor(loadInputColor(samplePos), exposure());
}

/// vendor `ClampCoord`（sample.h）：4×4 历史采样邻域夹到 `[1, size-2]`（整数，非可微）。
int2 clampCoord(int2 pxSample, int2 pxOffset, int2 textureSize)
{
    int2 result = pxSample + pxOffset;
    result.x = max(1, min(result.x, textureSize.x - 2));
    result.y = max(1, min(result.y, textureSize.y - 2));
    return result;
}

/// vendor `DeclareCustomTextureSample(HistorySample, Lanczos2, FetchHistorySamples)`：
/// 重投影历史色的 4×4 双三次 Lanczos2 采样 + 4 内点 deringing（REPROJECT Lanczos2 参考）。
/// 可微落点：双三次加权/deringing clamp 连续（坐标 floor/夹取与 clamp 折点保留前向）；
/// 非可微点：全局历史纹理读视为常数、`floor` 基点 `no_diff`。
[Differentiable]
float4 historySample(float2 uv, int2 textureSize)
{
    float2 pxSample = (uv * float2(textureSize)) - float2(0.5, 0.5);
    const float2 pxFrac = frac(pxSample);
    pxSample.x = max(0.0, min(float(textureSize.x - 1), pxSample.x));
    pxSample.y = max(0.0, min(float(textureSize.y - 1), pxSample.y));
    const int2 px = int2(no_diff(floor(pxSample)));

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

#ifdef KDX_UPSCALE_FP16
/// vendor `HistorySample16`（reproject.h + sample.h 的 Min16 路径 = `DeclareCustomTextureSampleMin16`
/// + `FetchHistorySamples16` + `Lanczos2(FetchedBicubicSamplesMin16, FFX_MIN16_F2)`）。
/// 与 fp32 `historySample` 的差异逐条来自 vendor Min16 宏，全部对齐：
///   · `fPxFrac` 在 fp32 算 frac 后**窄化到 half2** 才进 half 重采样；
///   · base 坐标上界夹到 `textureSize`（Min16 宏写 `iTextureSize.x`；fp32 宏是 `-1`）；
///   · 4×4 历史样本读回后窄化 half4；half 权重/连加/除 + deringing min/max/clamp 全在 half；
///   · 结果由 half4 提升回 float4（vendor `FfxFloat32x4(HistorySample16(...))`）。
/// 该函数只服务 fp16 部署排列（`[Differentiable]` 的 fp32 训练路径不受影响）。
float4 historySampleFp16(float2 uv, int2 textureSize)
{
    float2 pxSample = (uv * float2(textureSize)) - float2(0.5, 0.5);
    const float2 pxFrac32 = frac(pxSample);
    const float16_t2 pxFrac = float16_t2(upscaleToHalf(pxFrac32.x), upscaleToHalf(pxFrac32.y));
    pxSample.x = max(0.0, min(float(textureSize.x), pxSample.x));
    pxSample.y = max(0.0, min(float(textureSize.y), pxSample.y));
    const int2 px = int2(floor(pxSample));

    const float16_t4 c00 = upscaleToHalf4(loadHistory(clampCoord(px, int2(-1, -1), textureSize)));
    const float16_t4 c10 = upscaleToHalf4(loadHistory(clampCoord(px, int2(0, -1), textureSize)));
    const float16_t4 c20 = upscaleToHalf4(loadHistory(clampCoord(px, int2(1, -1), textureSize)));
    const float16_t4 c30 = upscaleToHalf4(loadHistory(clampCoord(px, int2(2, -1), textureSize)));
    const float16_t4 c01 = upscaleToHalf4(loadHistory(clampCoord(px, int2(-1, 0), textureSize)));
    const float16_t4 c11 = upscaleToHalf4(loadHistory(clampCoord(px, int2(0, 0), textureSize)));
    const float16_t4 c21 = upscaleToHalf4(loadHistory(clampCoord(px, int2(1, 0), textureSize)));
    const float16_t4 c31 = upscaleToHalf4(loadHistory(clampCoord(px, int2(2, 0), textureSize)));
    const float16_t4 c02 = upscaleToHalf4(loadHistory(clampCoord(px, int2(-1, 1), textureSize)));
    const float16_t4 c12 = upscaleToHalf4(loadHistory(clampCoord(px, int2(0, 1), textureSize)));
    const float16_t4 c22 = upscaleToHalf4(loadHistory(clampCoord(px, int2(1, 1), textureSize)));
    const float16_t4 c32 = upscaleToHalf4(loadHistory(clampCoord(px, int2(2, 1), textureSize)));
    const float16_t4 c03 = upscaleToHalf4(loadHistory(clampCoord(px, int2(-1, 2), textureSize)));
    const float16_t4 c13 = upscaleToHalf4(loadHistory(clampCoord(px, int2(0, 2), textureSize)));
    const float16_t4 c23 = upscaleToHalf4(loadHistory(clampCoord(px, int2(1, 2), textureSize)));
    const float16_t4 c33 = upscaleToHalf4(loadHistory(clampCoord(px, int2(2, 2), textureSize)));

    const float16_t4 colorX0 = upscaleLanczos2ResampleHalf(c00, c10, c20, c30, pxFrac.x);
    const float16_t4 colorX1 = upscaleLanczos2ResampleHalf(c01, c11, c21, c31, pxFrac.x);
    const float16_t4 colorX2 = upscaleLanczos2ResampleHalf(c02, c12, c22, c32, pxFrac.x);
    const float16_t4 colorX3 = upscaleLanczos2ResampleHalf(c03, c13, c23, c33, pxFrac.x);
    float16_t4 colorXY = upscaleLanczos2ResampleHalf(colorX0, colorX1, colorX2, colorX3, pxFrac.y);

    // Deringing：4 个内点（c11/c21/c12/c22）逐分量 min/max 夹取（顺序同 vendor，half 域）。
    const float16_t4 d0 = c11;
    float16_t4 deringMin = d0;
    float16_t4 deringMax = d0;
    deringMin = min(deringMin, c21);
    deringMax = max(deringMax, c21);
    deringMin = min(deringMin, c12);
    deringMax = max(deringMax, c12);
    deringMin = min(deringMin, c22);
    deringMax = max(deringMax, c22);
    colorXY = clamp(colorXY, deringMin, deringMax);
    return float4(float(colorXY.x), float(colorXY.y), float(colorXY.z), float(colorXY.w));
}
#endif

/// vendor `ComputeUpsampledColorAndWeight`：3×3 输入采样（HDR 首样本 tonemap）→
/// 近似 Lanczos 加权上采样 + 指数权重去振铃盒 → 归一化/deringing → 首样本盒中心分支。
/// 可微落点：权重多项式/盒/deringing 连续（整数采样坐标、首样本分支与 `>` 折点保留前向）；
/// 非可微点：纹理样本读视为常数、整数坐标 floor/clamp 与首样本分支保留前向。
[Differentiable]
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
    [MaxIters(3)]
    for (int row = 0; row < 3; ++row)
    {
        [MaxIters(3)]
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

    const float kernelBiasMax = computeMaxKernelWeight(push.downscaleFactor.x);
    const float kernelBiasMin = max(1.0, ((1.0 + kernelBiasMax) * 0.3));
    const float kernelBiasWeight = min(1.0 - params.fDisocclusion * 0.5,
        min(1.0 - params.fShadingChange, saturate(data.fHistoryWeight * 5.0)));
    const float kernelBias = lerp(kernelBiasMin, kernelBiasMax, kernelBiasWeight);

    sampleIndex = 0;
    [MaxIters(3)]
    for (int row = 0; row < 3; ++row)
    {
        [MaxIters(3)]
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

/// vendor `ReprojectHistoryColor`：重投影历史采样（Lanczos2 参考闭式）→ 去曝光/曝光 →
/// YCoCg，并带出上帧锁值。
/// 可微落点：采样权重/乘曝光/YCoCg 连续（坐标夹取与 deringing clamp 折点保留前向）；
/// 非可微点：历史纹理读视为常数，push 曝光/尺寸为常量参数。
#ifdef KDX_UPSCALE_FP16
void reprojectHistoryColor(AccumulatePassParams params, inout AccumulatePassData data)
#else
[Differentiable]
void reprojectHistoryColor(AccumulatePassParams params, inout AccumulatePassData data)
#endif
{
#ifdef KDX_UPSCALE_FP16
    // vendor `ReprojectHistoryColor` 的 `FFX_HALF` 分支（reproject.h:66-69）用
    // `HistorySample16(params.fReprojectedHrUv, UpscaleSize())`：尺寸参数是**当前**
    // `UpscaleSize()`（fp32 分支用的是 `PreviousFrameUpscaleSize()`）。定尺寸场景两者
    // 等值；保留与 vendor 半精度分支逐字一致的取参。
    const float4 reprojectedHistory
        = historySampleFp16(params.fReprojectedHrUv, push.upscaleSize);
#else
    const float4 reprojectedHistory
        = historySample(params.fReprojectedHrUv, push.previousFrameUpscaleSize);
#endif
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
    // 固定梯度：量化门 no_diff 语义（门导数 0、开门时值导数保留）；表 → 规范 §3.4。
    params.fAccumulation *= float(round(params.fAccumulation * kAccumulationQuantizeScale) > 1.0);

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

    updateLockStatus(params, data, loadRwNewLocks(params.iPxHrPos), push.jitterPhaseCount);
    computeBaseAccumulationWeight(params, g_trainableParams[0].velocityFactor, data);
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
