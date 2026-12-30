// upscale_prepare_reactivity.comp.slang —— 自家上采样 pass 5/8：反应性/遮挡/
// 新锁准备（占位骨架）。
//
// 阶段 3 小步 C：只钉契约（binding 槽位/线程组/push），真实数学留下一小步。
// 可微落点：遮挡/反应性权重连续式写成 `[Differentiable]`；`accumulation` 两相位槽
// 由节点体按 parity 绑到 g_accumulationSrv / g_accumulationUav（图侧声明
// storageImageReadWrite 的 union 覆盖）。
//
// ## 绑定面（= upscale_tables 的 prepare_reactivity：srv 9 + uav 3）
//   0 = g_reconstructedPrevNearestDepth（r32_uint SRV）
//   1 = g_dilatedMotionVectors（rg16_sfloat SRV）
//   2 = g_dilatedDepth（r32_sfloat SRV）
//   3 = g_inputReactiveMask（外部输入；缺省 1×1 default 反应性掩膜）
//   4 = g_inputTransparencyAndCompositionMask（外部输入；缺省 1×1 default）
//   5 = g_accumulationSrv（accumulation 相位 srv）
//   6 = g_shadingChange（r8_unorm SRV）
//   7 = g_currentLuma（currentLuma SRV）
//   8 = g_inputExposure（外部曝光输入）
//   9 = g_dilatedReactiveMasks（RW，rgba8_unorm）
//  10 = g_newLocks（RW，r8_unorm）
//  11 = g_accumulationUav（accumulation 相位 uav）
//
// ## 线程组
//   [numthreads(8, 8, 1)]（= 表 prepare_reactivity 8×8×1）
//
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

import upscale_params;

[[vk::push_constant]] UpscalePrepareReactivityPush push;

[[vk::binding(0, 0)]] Texture2D<uint> g_reconstructedPrevNearestDepth;
[[vk::binding(1, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(2, 0)]] Texture2D<float> g_dilatedDepth;
[[vk::binding(3, 0)]] Texture2D<float> g_inputReactiveMask;
[[vk::binding(4, 0)]] Texture2D<float> g_inputTransparencyAndCompositionMask;
[[vk::binding(5, 0)]] Texture2D<float> g_accumulationSrv;
[[vk::binding(6, 0)]] Texture2D<float> g_shadingChange;
[[vk::binding(7, 0)]] Texture2D<float> g_currentLuma;
[[vk::binding(8, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(9, 0)]] RWTexture2D<float4> g_dilatedReactiveMasks;
[[vk::binding(10, 0)]] RWTexture2D<float> g_newLocks;
[[vk::binding(11, 0)]] RWTexture2D<float> g_accumulationUav;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= uint(push.renderSize.x) || tid.y >= uint(push.renderSize.y))
        return;
    // 占位：真实数学下一小步写入（本步不写存储，绑定/常量契约已定稿）。
}
