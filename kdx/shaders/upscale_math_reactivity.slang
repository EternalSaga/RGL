// upscale_math_reactivity.slang —— 自家上采样反应性准备（pass 5）的**纯数学可微叶子
// 模块**（零 binding、零 push，importable）。
//
// ## 为什么单独拆成 .slang（判据 = 职责边界 + 可 import）
//
//  · 职责边界：累积量更新（lerp/量化门/饱和）、遮挡项与运动分歧权重是 prepare_reactivity
//    独有的连续代数，不属共享 `upscale_common.slang`。
//  · 可 import：dev-only 反向入口 `bwd_diff` 需要与 pass 同一份公式（入口 `*.comp.slang`
//    不可 import；纯数学住无点 `.slang` 模块）。
//
// ## 可微标注与 non-diff 口径（阶段 3 小步 I；3B-2b-2c 加共享重放段）
//
//  · `upscaleDisocclusionSaturate` / `upscaleMotionDivergenceFactor` /
//    `upscaleUpdateAccumulationPure` / `upscaleReactiveShadingChange` 标 `[Differentiable]`，
//    前向表达式逐位不变。
//  · 3B-2b-2c：pass5 遮罩参数依赖段（`upscaleReactiveShadingChange`）与 disocclusion 纯算术
//    两段（`upscaleDisocclusionNeighborhood` / `upscaleDisocclusionAccumulate`）抽到本文件
//    供前向与训练重放共用（不抄第二份公式）；disocclusion 对可训练参数无关，后两段为
//    非可微壳层纯算术（前向逐位不变）。
//  · 非可微点（保留前向 ⟹ 分段常数/stop-gradient，逐处注释）：
//    - `upscaleUpdateAccumulationPure` 的量化门 `round(accumulation*100) > 1`：`round`
//      非可微内置，包 `no_diff(...)` 显式 stop-gradient；门乘 0/1 为分段常数，
//      门内 lerp/min/saturate 连续。
//    - `upscaleMotionDivergenceFactor` 的 `upscaleMinDividedByMax` 零分母分支与
//      `saturate` 折点保留前向。
//    - `upscaleDisocclusionSaturate` 的 `saturate` 折点与除零定义域保留前向。
//  · 固定反向代理总表（docs/FSR纳入自身_规范.md §3.4）：`no_diff(round)` 量化门
//    stop-grad（门函数导数 0，开门时值导数保留）；min/max/saturate 折点 = 内置次梯度。
//
// This file is part of the Knodax upscaler contract. Math derives from FidelityFX SDK
// v1.1.4 (commit c6efa6b) FSR3-upscaler (`ffx_fsr3upscaler_prepare_reactivity.h`),
// ported to fp32 analytic Slang for the own implementation.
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

/// vendor `ComputeDisocclusions` 的单项 `saturate(requiredDepthSeparation / depthDifference)`。
/// 可微落点：饱和除法连续（`saturate` 折点/除零定义域保留前向）。
[Differentiable]
float upscaleDisocclusionSaturate(float requiredDepthSeparation, float depthDifference)
{
    return saturate(requiredDepthSeparation / depthDifference);
}

/// vendor `ComputeMotionDivergence` 的置信度比（速度/深度/饱和乘链，表达式序不变）。
/// 可微落点：`MinDividedByMax`/`saturate`/乘链连续（除零与折点保留前向）。
[Differentiable]
float upscaleMotionDivergenceFactor(float nucleusDepthInMeters,
    float currentDepthInMeters, float reprojectedVelocity, float velocity4K)
{
    const float distanceFactor
        = upscaleMinDividedByMax(nucleusDepthInMeters, currentDepthInMeters);
    const float velocityFactor = saturate(velocity4K / kMotionDivergenceVelocitySaturation);
    return (1.0 - saturate(reprojectedVelocity / velocity4K)) * distanceFactor * velocityFactor;
}

/// vendor `UpdateAccumulation` 的 lerp 两段 + 量化门 + 存回饱和（返回
/// `float2(accumulation, accumulatedFramesToStore)`）。
/// 可微落点：两段 `lerp`/`min`/`saturate` 连续；量化门 `round(...) > 1` 用
/// `no_diff(round(...))` 显式 stop-gradient（门本身分段常数）。
[Differentiable]
float2 upscaleUpdateAccumulationPure(float accumulation, float shadingChange,
    float disocclusion, float accumulationAddedPerFrame,
    float minDisocclusionAccumulation)
{
    accumulation = lerp(accumulation, 0.0, shadingChange);
    accumulation = lerp(accumulation, min(minDisocclusionAccumulation, accumulation), disocclusion);
    accumulation *= (no_diff(round(accumulation * kAccumulationQuantizeScale)) > 1.0) ? 1.0 : 0.0;
    const float accumulatedFramesToStore = saturate(accumulation + accumulationAddedPerFrame);
    return float2(accumulation, accumulatedFramesToStore);
}

/// vendor `PrepareReactivity` 的遮罩参数依赖段单源（阶段 3B-2b-2c）：
/// `shadingChange = max(dilateRaw * reactivenessScale, saturate(rawShadingChange *
/// shadingChangeScale))`。
/// 等价性依据：`reactivenessScale >= 0`（配置合法域）时 `max_i(raw_i * s)` 与
/// `max_i(raw_i) * s` 在 IEEE 单调舍入下逐位相等；因此前向把 3×3 取 max 放壳层、这里只做
/// 乘 scale 与 max，训练重放调用同一函数（不抄第二份公式）。
/// 可微落点：乘法与 max/saturate 折点按所走分支/次梯度。
[Differentiable]
float upscaleReactiveShadingChange(float dilatedRawReactive, float rawShadingChange,
    float reactivenessScale, float shadingChangeScale)
{
    return max(dilatedRawReactive * reactivenessScale,
        saturate(rawShadingChange * shadingChangeScale));
}

/// vendor `ComputeDisocclusions` 的采样邻域（壳层所需：4 邻域整数字素坐标 + 权重 +
/// on-screen 谓词；阶段 3B-2b-2c 从 pass5 comp 抽出的共享纯算术，前向逐位不变）。
/// 与 `upscaleDisocclusionAccumulate` 合起来 = 原 `computeDisocclusions` 的全部运算；
/// 训练侧重放调用同一对函数（4 邻域深度读取放壳层，不抄第二份公式）。
/// 非可微：`floor` 基点/整数坐标/谓词（disocclusion 参数无关，仅作常数消费）。
struct UpscaleDisocclusionNeighborhood
{
    int2 samplePos[4];
    float4 weights;
    bool onScreen[4];
};

UpscaleDisocclusionNeighborhood upscaleDisocclusionNeighborhood(float2 uv,
    float2 motionVector, float currentDepthViewSpace, int2 renderSize,
    float viewSpaceToMetersFactor)
{
    const float nearestDepthInMeters
        = min(currentDepthViewSpace * viewSpaceToMetersFactor, kUpscalerFp16Max);
    const float reconstructedDepthMvThreshold
        = upscaleReconstructedDepthMvPxThreshold(nearestDepthInMeters);
    motionVector
        *= (upscaleGet4KVelocity(motionVector) > reconstructedDepthMvThreshold) ? 1.0 : 0.0;

    const float2 reprojectedUv = uv + motionVector;
    const float2 pxSample = (reprojectedUv * float2(renderSize)) - float2(0.5, 0.5);
    const int2 basePos = int2(floor(pxSample));
    const float4 weights = upscaleBilinearWeights(reprojectedUv, renderSize);
    const int2 offsets[4] = {int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1)};

    UpscaleDisocclusionNeighborhood nb;
    [MaxIters(4)]
    for (int i = 0; i < 4; ++i)
    {
        const int2 samplePos = upscaleClampLoad(basePos, offsets[i], renderSize);
        nb.samplePos[i] = samplePos;
        nb.onScreen[i] = upscaleIsOnScreen(samplePos, renderSize);
    }
    nb.weights = weights;
    return nb;
}

/// vendor `ComputeDisocclusions` 的纯算术续段（表达式/操作数序与 pass5 原实现逐位一致）。
/// `prevDepthRaw` = 壳层按 `nb.samplePos[0..3]` 读到的原始深度位值转 float（顺序 = 原 loop
/// 的 offsets 序）。disocclusion 对可训练参数无关（固定常数），不进入可微链。
float upscaleDisocclusionAccumulate(UpscaleDisocclusionNeighborhood nb,
    float4 prevDepthRaw, float currentDepthViewSpace, float4 deviceToViewDepth,
    int2 renderSize)
{
    float disocclusion = 0.0;
    float weightSum = 0.0;
    bool potential = true;
    const float halfViewportWidth = length(float2(renderSize) * 0.5);
    [MaxIters(4)]
    for (int i = 0; i < 4 && potential; ++i)
    {
        if (nb.onScreen[i])
        {
            const float weight = nb.weights[i];
            if (weight > kReconstructedDepthBilinearWeightThreshold)
            {
                const float prevNearestDepthViewSpace
                    = upscaleGetViewSpaceDepth(deviceToViewDepth, prevDepthRaw[i]);
                const float depthDifference = currentDepthViewSpace - prevNearestDepthViewSpace;
                potential = potential && (depthDifference > kUpscalerFp32Min);
                if (potential)
                {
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
