// upscale_math_instability.slang —— 自家上采样亮度不稳定判据（pass 6）的**纯数学可微
// 叶子模块**（零 binding、零 push，importable）。
//
// ## 为什么单独拆成 .slang（判据 = 职责边界 + 可 import）
//
//  · 职责边界：4 帧 luma 历史相似度/同号判据/历史移位是 luma_instability 独有数学，
//    不属共享 `upscale_common.slang`。
//  · 可 import：dev-only 反向入口需要 `bwd_diff` 同一个函数（入口 `*.comp.slang` 不可
//    import；纯数学住无点 `.slang` 模块是唯一单源载体）。
//
// ## 可微标注与 non-diff 口径（阶段 3 小步 I）
//
//  · `computeLumaInstabilityFactor` 标 `[Differentiable]`，前向逐位不变；结构体
//    `UpscaleLumaInstabilityData : IDifferentiable`。
//  · 非可微点（保留前向 ⟹ 分段常数/stop-gradient，逐处注释）：
//    - `sign(diffs0)` / `sign(diffs1)` 只用于同号谓词：`no_diff` 显式 stop-gradient
//      （sign 在 0 点折，导数近似 0）；`similarity0 < 1.0`、`maxSimilarity > similarity0`、
//      `lumaHistory.w != 0.0` 门是离散判据，输出 `lumaInstabilityFactor` 实际为分段常数
//      （0/1）；连续相似度仍以连续有理式计算（`upscaleMinDividedByMax` 已可微）。
//    - 历史移位是有限置换（线性算子，梯度沿置换回溯）；`/= exposureValue` 平滑。
//  · 固定反向代理总表（docs/FSR纳入自身_规范.md §3.4）：`no_diff(sign)` stop-grad；
//    分段常数判据（similarity/最老帧门）按所走分支/stop-grad；存储量化 = STE。
//
// This file is part of the Knodax upscaler contract. Math derives from FidelityFX SDK
// v1.1.4 (commit c6efa6b) FSR3-upscaler (`ffx_fsr3upscaler_luma_instability.h`),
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

/// vendor `struct LumaInstabilityFactorData`（历史 4 槽 + 不稳定因子）。
struct UpscaleLumaInstabilityData : IDifferentiable
{
    float4 lumaHistory;
    float lumaInstabilityFactor;
};

/// vendor `ComputeLumaInstabilityFactor`：当前 luma 与 4 帧历史比相似度，同号且最相似
/// 高于上帧时判为不稳定；随后历史移位、整体除以曝光、并用最老帧非零门控。
/// 可微落点：相似度/差式是连续有理式；同号 `sign` 用 `no_diff` 显式 stop-gradient；
/// `sign`/`sign==`/`>` 判据与最老帧非零门是离散点（保留前向）。
[Differentiable]
UpscaleLumaInstabilityData computeLumaInstabilityFactor(UpscaleLumaInstabilityData data,
    float currentFrameLuma, float exposureValue)
{
    float lumaInstability = 0.0;
    const float diffs0 = currentFrameLuma - data.lumaHistory.x;
    const float similarity0
        = upscaleMinDividedByMax(currentFrameLuma, data.lumaHistory.x, 1.0);

    float maxSimilarity = similarity0;
    if (similarity0 < 1.0)
    {
        [MaxIters(3)]
        for (int i = 1; i <= 3; ++i)
        {
            const float history = data.lumaHistory[i];
            const float diffs1 = currentFrameLuma - history;
            const float similarity1 = upscaleMinDividedByMax(currentFrameLuma, history);
            if (no_diff(sign(diffs0)) == no_diff(sign(diffs1)))
                maxSimilarity = max(maxSimilarity, similarity1);
        }
        lumaInstability = (maxSimilarity > similarity0) ? 1.0 : 0.0;
    }

    // 历史移位（N_MINUS_4=w=3 … N_MINUS_1=x=0；逐句顺序同 vendor）
    data.lumaHistory.w = data.lumaHistory.z;
    data.lumaHistory.z = data.lumaHistory.y;
    data.lumaHistory.y = data.lumaHistory.x;
    data.lumaHistory.x = currentFrameLuma;
    data.lumaHistory /= exposureValue;

    data.lumaInstabilityFactor
        = lumaInstability * ((data.lumaHistory.w != 0.0) ? 1.0 : 0.0);
    return data;
}

/// vendor `LumaInstability` 的速度/遮挡/反应性/明暗变化权重连乘（表达式结合序同 vendor：
/// 先算 weight 连乘，再与 factor 相乘）。
/// 可微落点：`saturate`/乘链连续（`saturate` 折点保留前向）。
[Differentiable]
float upscaleLumaInstabilityWeightedFactor(float factor, float2 motionVector,
    float disocclusion, float reactiveMask, float shadingChange)
{
    const float velocityWeight = 1.0 - saturate(
        upscaleGet4KVelocity(motionVector) / kLumaInstabilityVelocitySaturation);
    const float weight = velocityWeight * (1.0 - disocclusion)
        * (1.0 - reactiveMask) * (1.0 - shadingChange);
    return factor * weight;
}
