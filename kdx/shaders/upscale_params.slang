// upscale_params.slang —— 自家上采样（阶段 3 `upscale.fsr_own`）的 push constant 契约
// （零 binding / 零 import 叶子模块；8 个 pass 共用）。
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
//  · 字段名与 kdx/base/upscale_training/upscale_types.cppm::UpscaleConstants / UpscaleSpdConstants /
//    UpscaleRcasConstants 逐字同源（`spd*` 前缀区分次级常量块），节点体填值时按下标/字段
//    从 `UpscaleFrame` 单源取，不许在 shader 里写数值字面量。
//
// ## 可微落点（后续切片，不在本步提前改数学）
//
// 后续切片把每个 pass 的连续数学写成 `[Differentiable]` 函数并保留前向表达式；可训练参数
// 从 `UpscaleTunables`（数据模块 → 常量/参数缓冲）来，而不是编译期字面量。本文件现在是
// 参数契约的唯一声明点，后续只加数学函数，不改这里的绑定/常量骨架。
//
// ## 阶段 3B-1：可训练参数缓冲契约（`UpscaleTrainableParams`，scalar layout，36B）
//
// 首期 6 项可训练参数的 **GPU 实际消费值** 住结构化参数缓冲（`StructuredBuffer<
// UpscaleTrainableParams>`，binding 名 `g_trainableParams`，图资源 `upscale_param_buffer`）：
// 5 旋钮 + `rcasConfig`（sharpness 经主机 `upscaleRcasConfig`/exp2 单源后的 4 个 uint32）。
// `enableSharpening` 是宿主硬门（dispatch 组数 0/1），**不进缓冲**；其余 71 项常量继续
// push/编译期常量，不一次搬完。
// `sharpness` 本身不搬进 shader：`exp2` 保持主机单源（避免 shader 与主机末位漂移）；反向
// 走链式法则 `dL/dsharp = Σ_i (dL/drcasConfig_i) * (drcasConfig_i/dsharp)`，主机侧算。
// 写者互斥口径：本刀仅交付/配置写者（`fsr.tunables` 活值同值写 + 热重载帧边界更新，非法档
// 解析期被拒→旧值保留）；训练优化器写者下一刀，训练中热重载不静默覆盖参数（显式重置才写）。
// 本 struct 是 C++（`upscale_trainable_params_types_generated`）与 shader 的唯一布局源，
// 字段偏移由 `just reflect` 生成物逐字段 static_assert 钉住，不手抄 offset。
struct UpscaleTrainableParams
{
    float velocityFactor;
    float reactivenessScale;
    float shadingChangeScale;
    float accumulationAddedPerFrame;
    float minDisocclusionAccumulation;
    uint rcasConfig[4];
};

/// 阶段 3B-2b-1：首期 6 项参数的**梯度**契约（scalar layout，36B；与
/// `UpscaleTrainableParams` 逐字段对齐：5 旋钮 + `rcasConfigGrad[4]`）。
///
/// 口径（GPU 消费值梯度 vs 语义参数梯度）：
///  · 本结构存 **GPU 实际消费值** 的梯度：`rcasConfigGrad[i]` 是 `dL/d(asfloat(rcasConfig[i]))`
///    （`rcasConfig[0]` 为 sharpness 经主机 `exp2` 单源后的 float 位；`[1..3]` 当前不消费恒 0）。
///  · `sharpness` 的语义梯度不住这里：`dL/dsharpness = dL/d(rcasConfig[0]) * (2*ln2*s)`，
///    链式因子由主机按真实消费值 `s` 算（不把 exp2 导数搬进 shader，避免末位漂移）。
///  · 写者 = 图内 `training_dparams_reduce`（固定顺序归约 `training_dparams_partial`）；
///    镜像 `training_dparams_readout`（3×1）供 `/readback` 读取。
struct UpscaleTrainableParamGrads
{
    float velocityFactor;
    float reactivenessScale;
    float shadingChangeScale;
    float accumulationAddedPerFrame;
    float minDisocclusionAccumulation;
    float rcasConfigGrad[4];
};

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

/// prepare_reactivity：遮挡/反应性/新锁累积量（60B；`upscaleSize` 供新锁高分辨率坐标换算）。
/// 4 枚可训练参数已迁 `StructuredBuffer<UpscaleTrainableParams>`（阶段 3B-1），不再进 push。
struct UpscalePrepareReactivityPush
{
    int2 renderSize;
    int2 previousFrameRenderSize;
    int2 upscaleSize;
    int2 maxRenderSize;
    float4 deviceToViewDepth;
    float2 jitterOffset;
    float viewSpaceToMetersFactor;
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

/// accumulate_sharpen：重投影/时域累积/锐化时域项（96B ≤ 128B）。
/// `velocityFactor` / `shadingChangeScale` 已迁参数缓冲（阶段 3B-1），其余 push 字段保留。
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
    float jitterPhaseCount;
};

// rcas 没有 push constant：唯一参数 `rcasConfig` 已迁参数缓冲（阶段 3B-1）。
