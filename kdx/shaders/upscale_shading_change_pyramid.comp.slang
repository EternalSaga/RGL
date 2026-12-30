// upscale_shading_change_pyramid.comp.slang —— 自家上采样 pass 3/8：明暗变化金字塔
// （占位骨架）。
//
// 阶段 3 小步 C：只钉契约（binding 槽位/线程组/push），真实数学留下一小步。
// 可微落点：ComputeDiff / 金字塔输入的可微部分写成 `[Differentiable]`。
//
// ## 绑定面（= upscale_tables 的 shading_change_pyramid：srv 4 + uav 7）
//   0 = g_currentLuma（currentLuma SRV，相位槽）
//   1 = g_previousLuma（previousLuma SRV，相位槽另一枚）
//   2 = g_dilatedMotionVectors（dilatedMotionVectors SRV）
//   3 = g_inputExposure（外部曝光输入；节点体默认 1×1 / scene exposure）
//   4 = g_spdAtomicCount（RW，r32_uint）
//   5..10 = g_spdMip0..5（RW，spdMips 各 mip 存储视图，rg16_sfloat）
//
// ## 线程组
//   [numthreads(256, 1, 1)]（= vendor shading_change_pyramid_pass / 表 256×1×1）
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

[[vk::push_constant]] UpscaleShadingChangePyramidPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_currentLuma;
[[vk::binding(1, 0)]] Texture2D<float> g_previousLuma;
[[vk::binding(2, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(3, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(4, 0)]] RWTexture2D<uint> g_spdAtomicCount;
[[vk::binding(5, 0)]] RWTexture2D<float2> g_spdMip0;
[[vk::binding(6, 0)]] RWTexture2D<float2> g_spdMip1;
[[vk::binding(7, 0)]] RWTexture2D<float2> g_spdMip2;
[[vk::binding(8, 0)]] RWTexture2D<float2> g_spdMip3;
[[vk::binding(9, 0)]] RWTexture2D<float2> g_spdMip4;
[[vk::binding(10, 0)]] RWTexture2D<float2> g_spdMip5;

[shader("compute")]
[numthreads(256, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= uint(push.spdRenderSize.x) || tid.y >= uint(push.spdRenderSize.y))
        return;
    // 占位：真实数学下一小步写入（本步不写存储，绑定/常量契约已定稿）。
}
