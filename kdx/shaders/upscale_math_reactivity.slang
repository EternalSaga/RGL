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
// ## 可微标注与 non-diff 口径（阶段 3 小步 I）
//
//  · 三个函数标 `[Differentiable]`，前向表达式逐位不变。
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
