// upscale_math_rcas.slang —— 自家上采样 RCAS 锐化（pass 8）的**纯数学可微叶子模块**
// （零 binding、零 push，importable）。
//
// ## 为什么单独拆成 .slang（判据 = 职责边界 + 可 import）
//
//  · 职责边界：3×3 RCAS 亮度/噪声检测/环 min-max 限幅/锐化合成是 rcas 独有连续代数，
//    不属共享 `upscale_common.slang`。
//  · 可 import：dev-only 反向入口 `bwd_diff` 需要与 pass 同一份公式（入口 `*.comp.slang`
//    不可 import；纯数学住无点 `.slang` 模块）。
//  · 绑定层（纹理读取、曝光、`asfloat(rcasConfig.x)` 位模式）留在 `upscale_rcas.comp.slang`；
//    本模块只吃显式 float/float3 参数（含 `rcasConfig`），前向表达式与操作数序逐句对齐。
//
// ## 可微标注与 non-diff 口径（阶段 3 小步 I）
//
//  · `upscaleRcasLuma2` / `upscaleRcasNoiseResidual` / `upscaleRcasNoiseFactor` /
//    `upscaleRcasRingLobe` / `upscaleRcasResolve` / `upscaleRcasFilterColors` 标
//    `[Differentiable]`；前向表达式逐位保留。
//  · 非可微点（保留前向 ⟹ stop-gradient / 分段常数，逐处注释）：
//    - `upscaleApproximateReciprocalMedium`（位技巧近似倒数）：非连续，两处调用
//      （噪声归一 `lumaMax-lumaMin`、合成分母 `4*lobe+1`）一律 `no_diff(...)`
//      stop-gradient（不作光滑代理；若后续要光滑化属显式后续项）。
//    - `saturate`/`min`/`max`/`abs`/`clamp` 折点：保留前向，按内置次梯度/所走分支求导。
//    - 峰值限幅 `1/(4*mx4)`、`1/(4*mn4-4)` 用常规除法（可微，分母 0 定义域保留前向）。
//  · 固定反向代理总表（docs/FSR纳入自身_规范.md §3.4）：两处近似倒数 `no_diff`
//    stop-grad；min/max/saturate/abs 折点 = 内置次梯度/所走分支；输出存储量化 = STE。
//
// This file is part of the Knodax upscaler contract. Math derives from FidelityFX SDK
// v1.1.4 (commit c6efa6b) FSR3-upscaler (`ffx_fsr3upscaler_rcas.h` +
// `fsr1/ffx_fsr1.h` `FsrRcasF` fp32, `FSR_RCAS_DENOISE=1`), ported to fp32 analytic Slang.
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

/// vendor `FsrRcasF` 的 "Luma times 2"（表达式操作数序不变）。
/// 可微落点：线性式，直接 `[Differentiable]`。
[Differentiable]
float upscaleRcasLuma2(float3 color)
{
    return color.b * 0.5 + (color.r * 0.5 + color.g);
}

/// vendor `FsrRcasF` 噪声检测分子 `0.25*bL + 0.25*dL + 0.25*fL + 0.25*hL - eL`。
/// 可微落点：线性式，直接 `[Differentiable]`。
[Differentiable]
float upscaleRcasNoiseResidual(float bL, float dL, float eL, float fL, float hL)
{
    return 0.25 * bL + 0.25 * dL + 0.25 * fL + 0.25 * hL - eL;
}

/// vendor `FsrRcasF` 噪声检测（残差 → lumaMin/Max → 近似倒数归一 → `-0.5*nz+1`）。
/// 可微落点：`abs`/saturate/线性式连续；非可微点：`upscaleApproximateReciprocalMedium`
/// 包 `no_diff`（stop-gradient，保留前向位技巧近似）。
[Differentiable]
float upscaleRcasNoiseFactor(float bL, float dL, float eL, float fL, float hL)
{
    float nz = upscaleRcasNoiseResidual(bL, dL, eL, fL, hL);
    const float lumaMax = max(max(bL, max(dL, eL)), max(fL, hL));
    const float lumaMin = min(min(bL, min(dL, eL)), min(fL, hL));
    nz = saturate(abs(nz)
        * no_diff(upscaleApproximateReciprocalMedium(lumaMax - lumaMin)));
    nz = -0.5 * nz + 1.0;
    return nz;
}

/// vendor `FsrRcasF` 的环 min/max + 峰值限幅 + 最终 lobe 限幅（含 `rcasConfig` 乘子与
/// 去噪乘子 `nz`；语句顺序与 vendor 逐句一致）。
/// 可微落点：min/max/除法/`max(-limit, min(max,0))` 连续（折点保留前向）。
[Differentiable]
float upscaleRcasRingLobe(float3 b, float3 d, float3 f, float3 h, float rcasConfig,
    float nz)
{
    const float bR = b.r, bG = b.g, bB = b.b;
    const float dR = d.r, dG = d.g, dB = d.b;
    const float fR = f.r, fG = f.g, fB = f.b;
    const float hR = h.r, hG = h.g, hB = h.b;

    // Min and max of ring.
    const float mn4R = min(min(bR, min(dR, fR)), hR);
    const float mn4G = min(min(bG, min(dG, fG)), hG);
    const float mn4B = min(min(bB, min(dB, fB)), hB);
    const float mx4R = max(max(bR, max(dR, fR)), hR);
    const float mx4G = max(max(bG, max(dG, fG)), hG);
    const float mx4B = max(max(bB, max(dB, fB)), hB);

    // Immediate constants for peak range.
    const float peakCX = 1.0;
    const float peakCY = -1.0 * 4.0;

    // Limiters (high precision reciprocals).
    const float hitMinR = mn4R * (1.0 / (4.0 * mx4R));
    const float hitMinG = mn4G * (1.0 / (4.0 * mx4G));
    const float hitMinB = mn4B * (1.0 / (4.0 * mx4B));
    const float hitMaxR = (peakCX - mx4R) * (1.0 / (4.0 * mn4R + peakCY));
    const float hitMaxG = (peakCX - mx4G) * (1.0 / (4.0 * mn4G + peakCY));
    const float hitMaxB = (peakCX - mx4B) * (1.0 / (4.0 * mn4B + peakCY));

    const float lobeR = max(-hitMinR, hitMaxR);
    const float lobeG = max(-hitMinG, hitMaxG);
    const float lobeB = max(-hitMinB, hitMaxB);

    float lobe = max(-kRcasLimit, min(max(lobeR, max(lobeG, lobeB)), 0.0)) * rcasConfig;
    // Apply noise removal (FSR_RCAS_DENOISE = 1).
    lobe *= nz;
    return lobe;
}

/// vendor `FsrRcasF` 最终合成（`(lobe*b + lobe*d + lobe*h + lobe*f + e) * rcpL`）。
/// 可微落点：分子乘加连续；非可微点：分母 `upscaleApproximateReciprocalMedium(4*lobe+1)`
/// 包 `no_diff`（stop-gradient，保留前向位技巧近似）。
[Differentiable]
float3 upscaleRcasResolve(float3 b, float3 d, float3 e, float3 f, float3 h, float lobe)
{
    const float rcpL = no_diff(upscaleApproximateReciprocalMedium(4.0 * lobe + 1.0));
    return float3(
        (lobe * b.r + lobe * d.r + lobe * h.r + lobe * f.r + e.r) * rcpL,
        (lobe * b.g + lobe * d.g + lobe * h.g + lobe * f.g + e.g) * rcpL,
        (lobe * b.b + lobe * d.b + lobe * h.b + lobe * f.b + e.b) * rcpL);
}

/// vendor `FsrRcasF` 完整 3×3 滤波（`b` 上、`d` 左、`e` 中、`f` 右、`h` 下；
/// `FSR_RCAS_DENOISE=1`；`rcasConfig = asfloat(push.rcasConfig.x)` 由调用点给）。
/// 可微落点：组合链各段均为上述可微纯函数；前向表达式逐句等价。
[Differentiable]
float3 upscaleRcasFilterColors(float3 b, float3 d, float3 e, float3 f, float3 h,
    float rcasConfig)
{
    const float bL = upscaleRcasLuma2(b);
    const float dL = upscaleRcasLuma2(d);
    const float eL = upscaleRcasLuma2(e);
    const float fL = upscaleRcasLuma2(f);
    const float hL = upscaleRcasLuma2(h);

    const float nz = upscaleRcasNoiseFactor(bL, dL, eL, fL, hL);
    const float lobe = upscaleRcasRingLobe(b, d, f, h, rcasConfig, nz);
    return upscaleRcasResolve(b, d, e, f, h, lobe);
}
