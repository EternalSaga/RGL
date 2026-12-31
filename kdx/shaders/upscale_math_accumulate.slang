// upscale_math_accumulate.slang —— 自家上采样时域累积/锐化时域项（pass 7）的**纯数学
// 可微叶子模块**（零 binding、零 push，importable）。
//
// ## 为什么单独拆成 .slang（判据 = 职责边界 + 可 import）
//
//  · 职责边界：时域累积的 Lanczos2 重采样权重/去振铃盒/锁状态/权重混合是 accumulate_sharpen
//    独有连续代数，不属共享 `upscale_common.slang`。
//  · 可 import：dev-only 反向入口 `bwd_diff` 需要与 pass 同一份公式（入口 `*.comp.slang`
//    不可 import；纯数学住无点 `.slang` 模块是单一来源）。
//  · 绑定层（纹理/sampler/push 读取）仍留在 `upscale_accumulate_sharpen.comp.slang`；
//    为了让纯函数吃显式参数，`computeMaxKernelWeight` / `computeBaseAccumulationWeight` /
//    `updateLockStatus` 把原先的 push/纹理读提到调用点（前向表达式与操作数序不变）。
//
// ## 可微标注与 non-diff 口径（阶段 3 小步 I；3B-2b-2a 续下沉 pass 7 纯算术段）
//
//  · `lanczos2Resample` / `computeMaxKernelWeight` / `computeKernelBiasWeight` /
//    `computeKernelBias` / `computeBaseAccumulationWeight` / `updateLockStatus` /
//    `upscalePrepareColor` / `accumulateUpsampledSample` /
//    `computeUpsampledBoxSampleWeight` / `normalizeInitialUpsampleSample` /
//    `finalizeUpsampledColorAndWeight` / `finalizeUpsampledColorAndWeightAfterBox` /
//    `applyReprojectedHistoryColor` /
//    `computeHrUv` / `computeLrUvJittered` / `computeReprojectedHrUv` /
//    `computeAccumulationQuantizeGate` / `unexposeHistoryColor` / `rectifyReactiveFactor` /
//    `rectifyHistory` / `accumulateColorAndWeight` 标 `[Differentiable]`；前向表达式逐位保留。
//  · 3B-2b-2a 下沉边界：纹理读取、整数坐标/floor/clamp 邻域、分支谓词、硬件
//    `SampleLevel`、位技巧与写入存储量化仍留在 `upscale_accumulate_sharpen.comp.slang`
//    绑定层（`historySample` 采样壳不搬）；这里只收纯标量/向量/颜色连续算术，使下一刀
//    pass 7 adjoint 手写时前向公式只有一份来源。
//  · 非可微点（保留前向 ⟹ 分段常数/stop-gradient，逐处注释）：
//    - `upscaleIsUvInside`（锁/出屏门）：非可微谓词，调用点 `no_diff(...)`。
//    - `round(...) > 1.0`（accumulate 量化门）：`no_diff(round(...))` stop-grad。
//    - 新样本/帧号/门布尔转 float：分段常数（导数 0）。
//    - `clamp`/`min`/`max`/`pow`/`length`/`normalize` 折点与 `length > 1.0` 分支：
//      保留前向控制流，按所走分支求导；`normalize` 在 0 点未定义（分支只在其 >1 时走）。
//    - `RectificationBox` 的 min/max 边界与 sqrt(abs) 折点见 common 头注。
//  · 固定反向代理总表（docs/FSR纳入自身_规范.md §3.4）：折点 = 内置次梯度/所走分支；
//    `no_diff(upscaleIsUvInside)` / `no_diff(round(...))` = stop-grad；`historySample`
//    的 `floor` = stop-grad；写入内部资源（rgba16/r16/r8）的存储量化 = STE（前向量化、
//    反向恒等）。
//
// This file is part of the Knodax upscaler contract. Math derives from FidelityFX SDK
// v1.1.4 (commit c6efa6b) FSR3-upscaler (`ffx_fsr3upscaler_accumulate.h` /
// `ffx_fsr3upscaler_upsample.h` / `ffx_fsr3upscaler_reproject.h` /
// `ffx_fsr3upscaler_sample.h`), ported to fp32 analytic Slang.
//
// Copyright (C) 2024 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of
// this software and associated documentation files (the "Software"), to deal in
// the Software without restriction, including without limitation the rights to
// use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
// the Software, and to permit persons to whom the Software is furnished to do so,
// subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

import upscale_common;

/// vendor `AccumulationPassCommonParams`（本 pass 需要的标量子集；由 InitPassData 填）。
/// 非可微成员（`int2` / `bool`）不参与 `IDifferentiable` 自动合成的 Differential。
struct AccumulatePassParams : IDifferentiable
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
struct AccumulatePassData : IDifferentiable
{
    UpscaleRectificationBox clippingBox;
    float3 fUpsampledColor;
    float fUpsampledWeight;
    float3 fHistoryColor;
    float fHistoryWeight;
    float fLock;
    float fLockContributionThisFrame;
};

/// vendor `Lanczos2(fColor0..3, t)`（sample.h）：四抽头 Lanczos2 一维重采样。
/// 可微落点：`sin`/加权除连续（权重 `< EPSILON` 折点保留前向）。
[Differentiable]
float4 lanczos2Resample(float4 c0, float4 c1, float4 c2, float4 c3, float t)
{
    const float w0 = upscaleLanczos2(-1.0 - t);
    const float w1 = upscaleLanczos2(-0.0 - t);
    const float w2 = upscaleLanczos2(1.0 - t);
    const float w3 = upscaleLanczos2(2.0 - t);
    return (w0 * c0 + w1 * c1 + w2 * c2 + w3 * c3) / (w0 + w1 + w2 + w3);
}

#ifdef KDX_UPSCALE_FP16
// ── fp16 部署排列的 half 重采样（阶段 3 小步 L；仅 `-DKDX_UPSCALE_FP16` 编译）──────
//
// 对账结论（vendor `_16bit` 运行期实际 half 点）：8 pass 里真正跑 half 的只有
// accumulate_sharpen 的 `ReprojectHistoryColor` → `HistorySample16`（reproject.h:66-69
// 在 `FFX_HALF && REPROJECT_SAMPLERS_USE_DATA_HALF` 下调用，其余 pass 的访问器忽略
// is16bit 或按 `#if FFX_HALF` 无 half 运算）。所以 half 化点逐条对齐 vendor `sample.h`
// 的 half 重载 `Lanczos2(FFX_MIN16_F)` / `Lanczos2(FFX_MIN16_F4…, FFX_MIN16_F)`：
//   · light 权重的闭式仍在 fp32 里算（vendor 的 `Lanczos2NoClamp(FfxFloat32)` 接收
//     half 实参时先提升回 fp32），结果再窄化回 half；
//   · 四抽头乘加与权重和/除必须在 half 里逐次舍入（不是「初值转 half 再回 fp32 算」）。
// fp32 训练路径（未定义宏时）编译期完全不变：上面所有 `[Differentiable]` 函数与表达式
// 一个 token 都不动。
float16_t upscaleToHalf(float value)
{
    return float16_t(value);
}

float16_t4 upscaleToHalf4(float4 value)
{
    return float16_t4(upscaleToHalf(value.x), upscaleToHalf(value.y),
        upscaleToHalf(value.z), upscaleToHalf(value.w));
}

/// vendor `Lanczos2(FFX_MIN16_F x)`：先 half `min(abs(x), 2)`，闭式在 fp32 算后窄化 half。
float16_t upscaleLanczos2Half(float16_t x)
{
    x = min(abs(x), upscaleToHalf(2.0));
    return upscaleToHalf(upscaleLanczos2NoClamp(float(x)));
}

/// vendor `Lanczos2(FFX_MIN16_F4 c0..c3, FFX_MIN16_F t)`：四抽头 half 加权和（左结合
/// 乘加顺序不变）除 half 权重和。
float16_t4 upscaleLanczos2ResampleHalf(float16_t4 c0, float16_t4 c1, float16_t4 c2,
    float16_t4 c3, float16_t t)
{
    const float16_t w0 = upscaleLanczos2Half(upscaleToHalf(-1.0) - t);
    const float16_t w1 = upscaleLanczos2Half(upscaleToHalf(-0.0) - t);
    const float16_t w2 = upscaleLanczos2Half(upscaleToHalf(1.0) - t);
    const float16_t w3 = upscaleLanczos2Half(upscaleToHalf(2.0) - t);
    return (w0 * c0 + w1 * c1 + w2 * c2 + w3 * c3) / (w0 + w1 + w2 + w3);
}
#endif

/// vendor `LoadPreparedColor` 的连续部分：输入色 max(0) → 曝光 → YCoCg。
/// 可微落点：`max(0)` 折点保留前向；乘曝光与线性 YCoCg 连续。
[Differentiable]
float3 upscalePrepareColor(float3 inputColor, float exposureValue)
{
    const float3 rgb = max(float3(0.0, 0.0, 0.0), inputColor) * exposureValue;
    return upscaleRgbToYCoCg(rgb);
}

/// vendor `ComputeMaxKernelWeight`：`min(1.99, 1 + (1/downscale.x - 1))`。
/// 可微落点：关于 `downscaleFactorX` 的有理式（`min` 折点保留前向；push 读取在调用点）。
[Differentiable]
float computeMaxKernelWeight(float downscaleFactorX)
{
    const float kernelSizeBias = 1.0 + (1.0 / downscaleFactorX - 1.0);
    return min(kMaxKernelWeight, kernelSizeBias);
}

/// vendor `ComputeUpsampledColorAndWeight` 的 kernel bias 权重段：
/// `min(1 - disocclusion*0.5, min(1 - shadingChange, saturate(fHistoryWeight*5)))`。
/// 可微落点：`min`/`saturate` 折点保留前向；首期 `velocity_factor` 经
/// `computeBaseAccumulationWeight → fHistoryWeight → 本权重 → kernelBias → Lanczos 权重`。
[Differentiable]
float computeKernelBiasWeight(const AccumulatePassParams params, const AccumulatePassData data)
{
    return min(1.0 - params.fDisocclusion * 0.5,
        min(1.0 - params.fShadingChange, saturate(data.fHistoryWeight * 5.0)));
}

/// vendor `ComputeUpsampledColorAndWeight` 的 kernel bias：最大/最小偏置 + 权重 lerp。
/// 可微落点：`min`/`max`/`lerp` 折点保留前向；`downscaleFactorX` 由绑定层 push 读传入。
[Differentiable]
float computeKernelBias(float downscaleFactorX, const AccumulatePassParams params,
    const AccumulatePassData data)
{
    const float kernelBiasMax = computeMaxKernelWeight(downscaleFactorX);
    const float kernelBiasMin = max(1.0, ((1.0 + kernelBiasMax) * 0.3));
    const float kernelBiasWeight = computeKernelBiasWeight(params, data);
    return lerp(kernelBiasMin, kernelBiasMax, kernelBiasWeight);
}

/// vendor `ComputeUpsampledColorAndWeight` 的 3×3 上采样样本累加纯段：
/// 近似 Lanczos 权重乘 `onScreenFactor` → 累加加权色/权重。
/// 非可微点：`isInitialSample` 分支保留前向（首样本不累加）；`onScreenFactor` 谓词由调用点给。
[Differentiable]
void accumulateUpsampledSample(float3 sampleColor, float2 srcSampleOffset, float kernelBias,
    float onScreenFactor, bool isInitialSample, inout AccumulatePassData data)
{
    if (!isInitialSample)
    {
        const float sampleWeight = onScreenFactor
            * upscaleGetUpsampleLanczosWeight(srcSampleOffset, kernelBias);
        data.fUpsampledColor += sampleColor * sampleWeight;
        data.fUpsampledWeight += sampleWeight;
    }
}

/// vendor `ComputeUpsampledColorAndWeight` 的去振铃盒样本权重：`exp(bias*dot(o,o))*onScreen`。
/// 可微落点：`dot`/`exp`/乘连续；`onScreenFactor` 谓词由调用点给。
[Differentiable]
float computeUpsampledBoxSampleWeight(float2 srcSampleOffset, float onScreenFactor)
{
    const float srcSampleOffsetSq = dot(srcSampleOffset, srcSampleOffset);
    return exp(kRectificationCurveBias * srcSampleOffsetSq) * onScreenFactor;
}

/// vendor `ComputeUpsampledColorAndWeight` 首样本统一 tonemap 往返（YCoCg→tonemap→YCoCg）。
/// 可微落点：tonemap/inverse tonemap 的 `max` 折点见 common 头注。
[Differentiable]
float3 normalizeInitialUpsampleSample(float3 sampleColor)
{
    return upscaleRgbToYCoCg(upscaleTonemap(upscaleYCoCgToRgb(sampleColor)));
}

/// vendor `ComputeUpsampledColorAndWeight` 尾部纯段（不含盒方差）：权重保护门 → 归一化/
/// 每帧平均权重/clamp → 首样本分支（tonemap 往返 + 权重/历史权重固定）。
/// 可微落点：`clamp`/除法/乘连续；`fUpsampledWeight > kUpscalerEpsilon` 门与
/// `isInitialSample` 分支保留前向（stop-grad）。
/// 单独拆出 = 阶段 3B-2b-2b pass7 adjoint 只需对 `velocityFactor` 相关尾段求导，盒方差
/// （`sqrt(abs(boxVec - center²))` 在方差 0 处导数无界）是常数输入且由壳层先算好。
[Differentiable]
void finalizeUpsampledColorAndWeightAfterBox(bool isInitialSample, inout AccumulatePassData data)
{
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

/// vendor `ComputeUpsampledColorAndWeight` 尾部纯段：盒方差 → 权重保护门 → 归一化/
/// 每帧平均权重/clamp → 首样本分支（tonemap 往返 + 权重/历史权重固定）。
/// 可微落点：`clamp`/除法/乘连续；`fUpsampledWeight > kUpscalerEpsilon` 门与
/// `isInitialSample` 分支保留前向（stop-grad）。
[Differentiable]
void finalizeUpsampledColorAndWeight(bool isInitialSample, inout AccumulatePassData data)
{
    data.clippingBox = upscaleRectificationBoxComputeVarianceBoxData(data.clippingBox);
    finalizeUpsampledColorAndWeightAfterBox(isInitialSample, data);
}

/// vendor `ReprojectHistoryColor` 的曝光/YCoCg 纯段（采样壳在绑定层，`historySample`）：
/// 历史色 × deltaPreExposure × exposure → YCoCg；带出上帧锁值。
/// 可微落点：两次乘与线性 YCoCg 连续；push/曝光读由调用点给。
[Differentiable]
void applyReprojectedHistoryColor(float4 reprojectedHistory, float deltaPreExposure,
    float exposureValue, inout AccumulatePassData data)
{
    data.fHistoryColor = reprojectedHistory.rgb;
    data.fHistoryColor *= deltaPreExposure;
    data.fHistoryColor *= exposureValue;
    data.fHistoryColor = upscaleRgbToYCoCg(data.fHistoryColor);
    data.fLock = reprojectedHistory.w;
}

/// vendor `InitPassData` 的纯 UV 算术：`hrUv = (px+0.5)/upscaleSize`（整数 px 转 float 在调用点）。
/// 可微落点：除/加连续；`upscaleSize` 为常量参数。
[Differentiable]
float2 computeHrUv(float2 pixelPos, float2 upscaleSize)
{
    return (pixelPos + float2(0.5, 0.5)) / upscaleSize;
}

/// vendor `InitPassData` 的纯 UV 算术：`lrUvJittered = hrUv + jitterOffset/renderSize`。
/// 可微落点：除/加连续；jitter/renderSize 为常量参数。
[Differentiable]
float2 computeLrUvJittered(float2 hrUv, float2 jitterOffset, float2 renderSize)
{
    return hrUv + jitterOffset / renderSize;
}

/// vendor `InitPassData` 的纯 UV 算术：`reprojectedHrUv = hrUv + motionVector`。
/// 可微落点：加法连续；`bIsExistingSample` 谓词留在调用点（stop-grad）。
[Differentiable]
float2 computeReprojectedHrUv(float2 hrUv, float2 motionVector)
{
    return hrUv + motionVector;
}

/// vendor `InitPassData` 的积累量化门：`saturate` 后乘 `round(acc*kScale)>1`。
/// 固定梯度：`no_diff(round(...))` 门槛 = stop-grad（门导数 0、开门时值导数保留）；
/// 表 → 规范 §3.4。
[Differentiable]
float computeAccumulationQuantizeGate(float accumulation)
{
    return accumulation
        * float(no_diff(round(accumulation * kAccumulationQuantizeScale)) > 1.0);
}

/// vendor `Accumulate` 末尾的除曝光/非负夹取纯段（写回资源在绑定层）。
/// 可微落点：除法平滑（exposure>0）、`max(0)` 折点保留前向。
[Differentiable]
float3 unexposeHistoryColor(float3 historyColor, float exposureValue)
{
    historyColor /= exposureValue;
    return max(historyColor, float3(0.0, 0.0, 0.0));
}

/// vendor `ComputeBaseAccumulationWeight`：按 4K 速度把基础累积权重压向 0.15。
/// 可微落点：`lerp`/`saturate`/`min` 连续（折点保留前向；`velocityFactor` 由调用点传）。
[Differentiable]
void computeBaseAccumulationWeight(const AccumulatePassParams params, float velocityFactor,
    inout AccumulatePassData data)
{
    float baseAccumulation = params.fAccumulation;
    baseAccumulation = min(baseAccumulation, lerp(baseAccumulation, kLowVelocityAccumulation,
        saturate(max(0.0, (params.f4KVelocity * velocityFactor) / 0.5))));
    data.fHistoryWeight = baseAccumulation;
}

/// vendor `UpdateLockStatus`：新样本清零锁 → 寿命衰减 → 本帧锁贡献 → 新锁增强 →
/// 下一帧额外衰减 → 预期出屏杀锁。
/// 可微落点：连续减/饱和/lerp 链（`bIsNewSample`/`IsUvInside` 门与 `max/min` 折点保留前向）。
/// 非可微点：`loadRwNewLocks` 纹理读与 `push.jitterPhaseCount` 提到调用点；
/// `upscaleIsUvInside` 谓词包 `no_diff`（stop-gradient）。
[Differentiable]
void updateLockStatus(const AccumulatePassParams params, inout AccumulatePassData data,
    float newLockIntensity, float jitterPhaseCount)
{
    data.fLock *= float(params.bIsNewSample == false);

    const float lifetimeDecreaseFactor = max(saturate(params.fShadingChange),
        max(params.fReactiveMask, params.fDisocclusion));
    data.fLock = max(0.0, data.fLock - lifetimeDecreaseFactor * kLockMax);

    data.fLockContributionThisFrame = saturate(
        saturate(data.fLock - kLockThreshold) * (kLockMax - kLockThreshold));

    const float attenuatedNewLock = newLockIntensity
        * (1.0 - max(params.fShadingChange * 0.0, params.fReactiveMask));
    data.fLock = max(0.0, min(data.fLock + attenuatedNewLock, kLockMax));

    const float lifetimeDecrease
        = (0.1 / jitterPhaseCount) * (1.0 - lifetimeDecreaseFactor);
    data.fLock = max(0.0, data.fLock - lifetimeDecrease);

    const float2 estimatedUvNextFrame = params.fHrUv - params.fMotionVector;
    data.fLock *= float(no_diff(upscaleIsUvInside(estimatedUvNextFrame)) == true);
}

/// vendor `RectifyHistory` 的响应因子 `pow(reactiveMask, 1/2)` 的可微载体（阶段 3B-2b-2c）。
/// 前向值逐位 = `pow(reactiveMask, 1/2)`（`reactiveMask ∈ [0,1]` 由 saturate 给出）；
/// 反向固定代理（固定梯度表 §3.4 定义域/折点）：`x=0` 折点处 `pow` 导数无界，按
/// stop-grad 0 计；`x>0` 取自然导数 `0.5/sqrt(x)`（下限 1e-30 只防 0/极小处溢出，不参与
/// 前向值）。straight-through 注入：`(x - no_diff(x)) * deriv` 前向恒为 0、反向贡献 deriv。
[Differentiable]
float rectifyReactiveFactor(float reactiveMask)
{
    // no_diff 只允许包调用/下标：x 经 asuint/asfloat 位往返再包 no_diff（值逐位仍 = mask）。
    const float x = asfloat(no_diff(asuint(reactiveMask)));
    const float value = no_diff(pow(x, 1.0 / 2.0));
    float deriv = 0.0;
    if (x > 0.0)
        deriv = 0.5 / sqrt(max(x, 1.0e-30));
    return value + (reactiveMask - x) * deriv;
}

/// vendor `RectifyHistory`：按速度/最远深度/累积/反应性/明暗变化把历史色拉回去振铃盒。
/// 可微落点：盒缩放/归一化/`lerp` 连续（`length > 1` 门与 `pow` 2 次根折点保留前向）；
/// `pow` 因子走 `rectifyReactiveFactor`（0 折点安全导数代理）。
[Differentiable]
void rectifyHistory(const AccumulatePassParams params, inout AccumulatePassData data)
{
    const float velocityFactor4K = saturate(params.f4KVelocity / 20.0);
    const float distanceFactor = saturate(0.75 - params.fFarthestDepthInMeters / 20.0);
    const float accumulationFactor = 1.0 - params.fAccumulation;
    const float reactiveFactor = rectifyReactiveFactor(params.fReactiveMask);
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
[Differentiable]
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
