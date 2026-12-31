// upscale_math_shading_change.slang —— 自家上采样明暗变化（pass 3 金字塔 + pass 4 聚合）的
// **纯数学可微叶子模块**（零 binding、零 push，importable）。
//
// ## 为什么单独拆成 .slang（判据 = 职责边界 + 可 import）
//
//  · 职责边界：明暗变化集合排序/最小比例差/半分辨率聚合是 pass 3/4 独有数学，不属共享
//    common（`upscale_common.slang`）；放这里让两个 pass 与 dev-only 反向入口共用同一份
//    公式（单一来源，不在反向入口抄一份）。
//  · 可 import：Slang `import` 把 `.` 当路径分隔符，入口单元 `*.comp.slang` 不可被 import
//    （`tools/check_shader_deps.py` R3 同源事实），所以纯数学必须住无点 `.slang` 模块。
//
// ## 可微标注与 non-diff 口径（阶段 3 小步 I）
//
//  · `compareSwapSample` / `sortSet` / `computeMinimumDifference` /
//    `upscaleShadingChangeSample` / `upscaleShadingChangeValue` 标 `[Differentiable]`；
//    前向表达式逐位保留。
//  · 非可微点（保留前向 ⟹ 分段常数/stop-gradient，逐处注释）：
//    - `sortSet` 的比较交换网络：`min/max` 折点按内置次梯度；网络分支由值决定（分段）。
//    - `computeMinimumDifference` 的 `sign(diff)`（显式 `no_diff`，导数 0）、双指针
//      整数推进、`abs(diff) > EPSILON` / `maxSample > FP32_MIN` / `minDiff < FP16_MAX-1`
//      门：离散/阈值，保留前向。
//    - `upscaleShadingChangeSample` 的 `abs` 0 点折点保留前向。
//    - `upscaleShadingChangeValue` 的 `if (sample > 0)` 门保留前向（选中的 mip 走 max 链）。
//  · 固定反向代理总表（docs/FSR纳入自身_规范.md §3.4）：`no_diff(sign)` stop-grad；
//    排序网络/双指针/阈值门 = 所走分支/stop-grad；min/max/abs 折点 = 内置次梯度。
//
// This file is part of the Knodax upscaler contract. Math derives from FidelityFX SDK
// v1.1.4 (commit c6efa6b) FSR3-upscaler (`ffx_fsr3upscaler_shading_change_pyramid.h` /
// `ffx_fsr3upscaler_shading_change.h` / `ffx_fsr3upscaler_common.h`), ported to fp32
// analytic Slang for the own implementation.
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

/// vendor `struct SampleSet`（5 元素集合，元素可微；排序结构整体实现 IDifferentiable）。
struct UpscaleSampleSet : IDifferentiable
{
    float samples[kShadingChangeSetSize];
};

/// vendor `CompareSwap(i, j)` 宏：保留下标不变量（先 min 后 max，原值互不覆盖）。
/// 可微落点：min/max 折点按内置次梯度，保留前向。
[Differentiable]
void compareSwapSample(inout float a, inout float b)
{
    const float tmp = min(a, b);
    b = max(a, b);
    a = tmp;
}

/// vendor `SortSet`（5 元素排序网络，比较交换序列逐条对齐；离散/折点，保留前向）。
/// 可微落点：比较交换网络是分段线性（min/max 组合）；网络走向由值决定但在非平局点
/// 局部线性，Slang 按所走路径求导。
[Differentiable]
void sortSet(inout UpscaleSampleSet set)
{
    compareSwapSample(set.samples[0], set.samples[3]);
    compareSwapSample(set.samples[1], set.samples[4]);
    compareSwapSample(set.samples[0], set.samples[2]);
    compareSwapSample(set.samples[1], set.samples[3]);
    compareSwapSample(set.samples[0], set.samples[1]);
    compareSwapSample(set.samples[2], set.samples[4]);
    compareSwapSample(set.samples[1], set.samples[2]);
    compareSwapSample(set.samples[3], set.samples[4]);
    compareSwapSample(set.samples[2], set.samples[3]);
}

/// vendor `ComputeMinimumDifference`：排序后双指针求最接近比例差（含 sign/abs 折点与
/// 逐句 `a`/`b` 更新序，前向保留；`upscaleMinDividedByMax` 为共享纯函数）。
/// 可微落点：比例差 `sign(diff) * (1 - min/max)` 连续；`sign` 用 `no_diff` 显式 stop-gradient
/// （导数为 0，仅在 0 点折）；双指针推进/阈值门为离散点（保留前向）。
[Differentiable]
float computeMinimumDifference(UpscaleSampleSet set0, UpscaleSampleSet set1)
{
    float minDiff = kUpscalerFp16Max - 1.0;
    int a = 0;
    int b = 0;
    sortSet(set0);
    sortSet(set1);
    const float maxSample = min(set0.samples[4], set1.samples[4]);
    if (maxSample > kUpscalerFp32Min)
    {
        [MaxIters(kShadingChangeSetSize)]
        for (int i = 0; i < kShadingChangeSetSize && (minDiff < kUpscalerFp16Max); ++i)
        {
            float diff = set0.samples[a] - set1.samples[b];
            if (abs(diff) > kUpscalerFp16Min)
            {
                diff = no_diff(sign(diff))
                    * (1.0 - upscaleMinDividedByMax(set0.samples[a], set1.samples[b]));
                minDiff = (abs(diff) < abs(minDiff)) ? diff : minDiff;
                a += int(set0.samples[a] < set1.samples[b]);
                b += int(set0.samples[a] >= set1.samples[b]);
            }
            else
            {
                minDiff = kUpscalerFp16Max;
            }
        }
    }
    return minDiff * float(minDiff < (kUpscalerFp16Max - 1.0));
}

/// vendor `SampleSPDMipLevel` 后处理 `|s.x * s.y|`（明暗变化 mip 样本）。
/// 可微落点：abs 折点在 0；前向保留。
[Differentiable]
float upscaleShadingChangeSample(float2 sample)
{
    return abs(sample.x * sample.y);
}

/// vendor `struct ShadingChangeLumaInfo`（3 个 mip 的 |sample.x * sample.y|）。
struct UpscaleShadingChangeLumaInfo : IDifferentiable
{
    float samples[kShadingChangeMipLevelsToUse];
};

/// vendor `ShadingChange` 的 mip 0..2 最大比例差聚合（`if sample > 0` + `max` × scale）。
/// 可微落点：选中的 mip 链是 max/乘连续（`if` 门与 max 折点保留前向）。
[Differentiable]
float upscaleShadingChangeValue(UpscaleShadingChangeLumaInfo info, float scale)
{
    float shadingChange = 0.0;
    [MaxIters(kShadingChangeMipLevelsToUse)]
    for (int mipLevel = kShadingChangeMipStart; mipLevel < kShadingChangeMipLevelsToUse;
         ++mipLevel)
    {
        if (info.samples[mipLevel] > 0.0)
            shadingChange = max(shadingChange, info.samples[mipLevel]) * scale;
    }
    return shadingChange;
}
