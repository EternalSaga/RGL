// upscale_luma_pyramid.comp.slang —— 自家上采样 pass 2/8：luma 金字塔（占位骨架）。
//
// 阶段 3 小步 C：只钉契约（binding 槽位/线程组/push），真实数学（SPD luma 金字塔 +
// 自动曝光 frameInfo）留下一小步。可微落点：SPD 数学中可微部分写成 `[Differentiable]`，
// 参数从 UpscaleLumaPyramidPush 来。
//
// ## 绑定面（= upscale_tables 的 luma_pyramid：srv 2 + uav 4）
//   0 = g_currentLuma（currentLuma SRV，luma_1/luma_2 相位槽）
//   1 = g_farthestDepth（intermediateFp16x1 别名）
//   2 = g_spdAtomicCount（RW，r32_uint，1×1）
//   3 = g_frameInfo（RW，rgba32_sfloat，1×1）
//   4 = g_spdMip5（RW，spdMips mip5 视图，rg16_sfloat）
//   5 = g_farthestDepthMip1（RW，r16_sfloat，半分辨率）
//
// ## 线程组
//   [numthreads(256, 1, 1)]（= vendor luma_pyramid_pass / upscale_tables 256×1×1；
//   dispatch 组数另按 64 像素 tile 网格算，见 upscaleSpdSetup）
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

[[vk::push_constant]] UpscaleLumaPyramidPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_currentLuma;
[[vk::binding(1, 0)]] Texture2D<float> g_farthestDepth;
[[vk::binding(2, 0)]] RWTexture2D<uint> g_spdAtomicCount;
[[vk::binding(3, 0)]] RWTexture2D<float4> g_frameInfo;
[[vk::binding(4, 0)]] RWTexture2D<float2> g_spdMip5;
[[vk::binding(5, 0)]] RWTexture2D<float> g_farthestDepthMip1;

[shader("compute")]
[numthreads(256, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= uint(push.spdRenderSize.x) || tid.y >= uint(push.spdRenderSize.y))
        return;
    // 占位：真实数学下一小步写入（本步不写存储，绑定/常量契约已定稿）。
}
