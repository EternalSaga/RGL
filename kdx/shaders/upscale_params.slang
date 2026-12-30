// upscale_params.slang —— 自家上采样（阶段 3 `upscale.fsr_own`）的 push constant 契约
// （零 binding / 零 import 叶子模块；8 个占位 pass 共用）。
//
// This file is part of the Knodax upscaler contract. Field set/layout mirrors a per-pass
// subset of FidelityFX SDK v1.1.4 (commit c6efa6b) FSR3-upscaler host constants
// (Fsr3UpscalerConstants / Fsr3UpscalerSpdConstants / Fsr3UpscalerRcasConstants).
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
// ## 为什么每个 pass 一个结构而不是复制整块 148B 常量
//
//  · 项目统一 `-fvk-use-scalar-layout`（cmake/KdxSlang.cmake 的 SLANG_FLAGS），C++ 侧
//    生成物（kdx/generated/compute_push_types_generated.cppm）逐字段 offsetof 对账；
//  · Vulkan 最小 push constant 保证是 128B，而 vendor 的 Fsr3UpscalerConstants 是 148B
//    ⟹ 不能整块塞进一个 push 块；每个 pass 只拿它数学实际消费的字段子集（全部 ≤128B，
//    由 tests/test_upscale_own_graph.cppm 钉住）；
//  · 字段名与 kdx/base/upscale_types.cppm::UpscaleConstants / UpscaleSpdConstants /
//    UpscaleRcasConstants 逐字同源（`spd*` 前缀区分次级常量块），节点体填值时按下标/字段
//    从 `UpscaleFrame` 单源取，不许在 shader 里写数值字面量。
//
// ## 可微落点（后续切片，不在本步提前改数学）
//
// 后续切片把每个 pass 的连续数学写成 `[Differentiable]` 函数并保留前向表达式；可训练参数
// 从 `UpscaleTunables`（数据模块 → 常量/参数缓冲）来，而不是编译期字面量。本文件现在是
// 参数契约的唯一声明点，后续只加数学函数，不改这里的绑定/常量骨架。

/// prepare_inputs：深度/速度场膨胀 + 重建前期深度 + luma 准备（36B）。
struct UpscalePrepareInputsPush
{
    int2 renderSize;
    float4 deviceToViewDepth;
    float2 motionVectorScale;
    float viewSpaceToMetersFactor;
};

/// luma_pyramid：SPD 输入 luma 金字塔 + 自动曝光 frameInfo（36B）。
struct UpscaleLumaPyramidPush
{
    int2 renderSize;
    float deltaTime;
    uint spdMips;
    uint spdNumWorkGroups;
    uint2 spdWorkGroupOffset;
    uint2 spdRenderSize;
};

/// shading_change_pyramid：上/本帧 luma 差异金字塔（60B）。
struct UpscaleShadingChangePyramidPush
{
    int2 renderSize;
    int2 previousFrameRenderSize;
    float2 jitterOffset;
    float2 previousFrameJitterOffset;
    float deltaPreExposure;
    uint spdMips;
    uint spdNumWorkGroups;
    uint2 spdWorkGroupOffset;
    uint2 spdRenderSize;
};

/// shading_change：从 SPD mip0 聚合半分辨率明暗变化（16B）。
struct UpscaleShadingChangePush
{
    int2 renderSize;
    float2 jitterOffset;
};

/// prepare_reactivity：遮挡/反应性/新锁累积量（76B；`upscaleSize` 供新锁高分辨率坐标换算）。
struct UpscalePrepareReactivityPush
{
    int2 renderSize;
    int2 previousFrameRenderSize;
    int2 upscaleSize;
    int2 maxRenderSize;
    float4 deviceToViewDepth;
    float2 jitterOffset;
    float viewSpaceToMetersFactor;
    float reactivenessScale;
    float shadingChangeScale;
    float accumulationAddedPerFrame;
    float minDisocclusionAccumulation;
};

/// luma_instability：亮度不稳定判据（64B）。
struct UpscaleLumaInstabilityPush
{
    int2 renderSize;
    int2 previousFrameRenderSize;
    int2 maxRenderSize;
    float4 deviceToViewDepth;
    float2 jitterOffset;
    float2 previousFrameJitterOffset;
    float deltaPreExposure;
    float viewSpaceToMetersFactor;
};

/// accumulate_sharpen：重投影/时域累积/锐化时域项（104B ≤ 128B）。
struct UpscaleAccumulateSharpenPush
{
    int2 renderSize;
    int2 previousFrameRenderSize;
    int2 upscaleSize;
    int2 previousFrameUpscaleSize;
    int2 maxRenderSize;
    float4 deviceToViewDepth;
    float2 jitterOffset;
    float2 previousFrameJitterOffset;
    float2 downscaleFactor;
    float deltaPreExposure;
    float viewSpaceToMetersFactor;
    float frameIndex;
    float velocityFactor;
    float shadingChangeScale;
    float jitterPhaseCount;
};

/// rcas：锐度常量（`rcasConfig[0]=exp2(-(-2*sharp+2))` 的 float 位等；16B）。
struct UpscaleRcasPush
{
    uint4 rcasConfig;
};
