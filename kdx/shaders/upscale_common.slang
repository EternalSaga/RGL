// upscale_common.slang —— 自家上采样（阶段 3 `upscale.fsr_own`）的**共享数学与算法常量**
// （零 binding 叶子模块；8 个 pass 共用）。
//
// This file is part of the Knodax upscaler contract. The math and constants below are
// derived from FidelityFX SDK v1.1.4 (commit c6efa6b) FSR3-upscaler GPU reference
// (ffx_fsr3upscaler_common.h / ffx_fsr3upscaler_prepare_inputs.h and the ffx_core_*
// helpers they call), ported to fp32 analytic Slang for the own implementation.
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
//
// ## 为什么单独一份叶子模块（判据 = 输入输出类型，不是文件余量）
//
// 这里只放**不声明绑定、不吃 push 结构**的纯数学与算法常量：输入是标量/向量，输出是
// 标量/向量/布尔。逐 pass 的 kernel 只负责数组合成与资源读写（读什么、写到哪），
// 数学只在这里拼写一次。这样下一批 pass（重投影/反应性/亮度不稳定/累积）复用同一份
// 公式，不会出现「两个 pass 各写一份 RGBToLuma」的双源。
//
// ## 数值口径（fp32 解析，当前 permutation）
//
//  · 当前排列 = HDR 开、低分辨率速度场、无 jitter cancellation、标准（非 inverted/非
//    infinite）深度、非 LUT、fp32（2026-12-30 用户裁决：阶段 3 自家实现用 fp32 + 解析
//    闭式，面向训练可微友好；逐 pass 对拍基准 = `build/fsr_oracle_fp32`）。
//  · 常量全部在此具名（不散进各 pass 的表达式）：值逐位对齐 vendor 的 `FSR3UPSCALER_*`
//    与 common.h 常量；其中 `kUpscalerFp16Max` 是 vendor 的 fp16 上限钳位（不是 fp16
//    存储）×，仍按 vendor 原式保留。
//  · 表达式的**运算顺序**与 vendor 源逐式对齐（父运算/操作数序不改）：A1 逐位对拍的
//    判据就是同表达式同顺序（`imgqa fsr-oracle` 的 A1 档）。
//
// ## 可微落点（下一小步统一加 `[Differentiable]` / 反向入口，本步不提前写）
//
//  · 以下连续函数都是纯函数（无副作用、无绑定），可直接标 `[Differentiable]`：
//    `upscaleRgbToLuma`、`upscaleRgbToPerceivedLuma`、
//    `upscaleReconstructedDepthMvPxThreshold`、`upscaleGetViewSpaceDepth` /
//    `upscaleGetViewSpaceDepthInMeters`。
//  · 非平滑/离散点（本文件内的落点，只做前向，不加梯度）：`upscaleIsOnScreen`
//    （符条件谓词）、`upscaleGet4KVelocity` 之后的阈值比较（原实现是 `>` 折点，
//    可微化时按阶段 3「可微/反向通路」口径决定保留前向或光滑代理并显式降档）。

/// 标量/向量公共常量（vendor ffx_fsr3upscaler_common.h 的 FSR3UPSCALER_FP16_*）。
static const float kUpscalerFp16Min = 6.10e-05;
static const float kUpscalerFp16Max = 65504.0;
static const float kUpscalerEpsilon = kUpscalerFp16Min;
/// `fReconstructedDepthBilinearWeightThreshold = EPSILON * 10`（vendor common.h）。
static const float kReconstructedDepthBilinearWeightThreshold = kUpscalerEpsilon * 10.0;
/// vendor `Get4KVelocity` 的 4K 分辨率尺度。
static const float2 kMotionVectorTo4KScale = float2(3840.0, 2160.0);
/// vendor `RGBToLuma` 的 Rec.709 线性亮度权重（顺序 r,g,b）。
static const float3 kRgbToLumaWeights = float3(0.2126, 0.7152, 0.0722);
/// vendor `ReconstructedDepthMvPxThreshold` 的端点与米制深度标尺。
static const float kReconstructedDepthMvMinPx = 0.25;
static const float kReconstructedDepthMvMaxPx = 0.75;
static const float kReconstructedDepthMvDepthScaleMeters = 100.0;

/// vendor `RGBToLuma`：线性 RGB → 线性亮度（Rec.709 权重，表达式与操作数序不变）。
/// 可微落点：无分支线性式，直接 `[Differentiable]`。
float upscaleRgbToLuma(float3 linearRgb)
{
    return dot(linearRgb, kRgbToLumaWeights);
}

/// vendor `RGBToPerceivedLuma`：线性 RGB → 感知亮度（CIE Lab 式 L* / 100）。
/// 可微落点：分段点在 `216/24389`；两段都是平滑初等函数（线性 / pow）。
float upscaleRgbToPerceivedLuma(float3 linearRgb)
{
    const float luminance = upscaleRgbToLuma(linearRgb);
    float perceived = 0.0;
    if (luminance <= 216.0 / 24389.0)
        perceived = luminance * (24389.0 / 27.0);
    else
        perceived = pow(luminance, 1.0 / 3.0) * 116.0 - 16.0;
    return perceived * 0.01;
}

/// vendor `ReconstructedDepthMvPxThreshold`：按最近深度（米）在 [0.25,0.75] 像素间插值。
/// 可微落点：`lerp(0.25,0.75,saturate(x/100))` 直接 `[Differentiable]`。
float upscaleReconstructedDepthMvPxThreshold(float nearestDepthInMeters)
{
    return lerp(kReconstructedDepthMvMinPx, kReconstructedDepthMvMaxPx,
        saturate(nearestDepthInMeters / kReconstructedDepthMvDepthScaleMeters));
}

/// vendor `Get4KVelocity`：运动向量换算到 4K 像素速率（长度）。
/// 可微落点：`length` 在 0 点不可导（前向保留；梯度侧按 0 点处理规则另行标注）。
float upscaleGet4KVelocity(float2 motionVector)
{
    return length(motionVector * kMotionVectorTo4KScale);
}

/// vendor `IsOnScreen`：无符号分量比较（与 vendor `lessThan(uint2,uint2)` 同序）。
/// 非平滑点：离散谓词，保留前向。
bool upscaleIsOnScreen(int2 pos, int2 size)
{
    return all(asuint(pos) < asuint(size));
}

/// vendor `GetViewSpaceDepth`：设备深度 → 视空间线性深度（standard 深度排列）。
/// 可微落点：`b / (d - a)` 是平滑有理式（d != a 定义域内）。
float upscaleGetViewSpaceDepth(float4 deviceToViewDepth, float deviceDepth)
{
    return deviceToViewDepth.y / (deviceDepth - deviceToViewDepth.x);
}

/// vendor `GetViewSpaceDepthInMeters`：视空间深度 × 米/单位换算。
/// 可微落点：线性缩放。
float upscaleGetViewSpaceDepthInMeters(float4 deviceToViewDepth, float deviceDepth,
    float viewSpaceToMetersFactor)
{
    return upscaleGetViewSpaceDepth(deviceToViewDepth, deviceDepth) * viewSpaceToMetersFactor;
}
