// upscale_accumulate_sharpen.comp.slang —— 自家上采样 pass 7/8：时域累积 + 锐化
// 时域项（占位骨架）。
//
// 阶段 3 小步 C：只钉契约（binding 槽位/线程组/push），真实数学留下一小步。
// 可微落点：重投影/累积/RectifyHistory 连续式写成 `[Differentiable]`；
// `internalUpscaledColor` 两相位槽由节点体按 parity 绑 srv/uav。
//
// ## 绑定面（= upscale_tables 的 fp32 非 LUT 排列 accumulate_sharpen：srv 7 + uav 2；
//    不含 LANCZOS_LUT）
//   0 = g_inputExposure（外部曝光输入）
//   1 = g_dilatedReactiveMasks（rgba8_unorm SRV）
//   2 = g_dilatedMotionVectors（rg16_sfloat SRV）
//   3 = g_internalUpscaledSrv（internalUpscaledColor 相位 srv，rgba16_sfloat）
//   4 = g_farthestDepthMip1（r16_sfloat SRV）
//   5 = g_lumaInstability（intermediateFp16x1 别名 SRV）
//   6 = g_inputColor（tonemap 当前色输入 / 链头）
//   7 = g_internalUpscaledUav（internalUpscaledColor 相位 uav，rgba16_sfloat）
//   8 = g_newLocks（RW，r8_unorm）
//
// ## 线程组
//   [numthreads(8, 8, 1)]（= 表 accumulate_sharpen 8×8×1）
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

[[vk::push_constant]] UpscaleAccumulateSharpenPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(1, 0)]] Texture2D<float4> g_dilatedReactiveMasks;
[[vk::binding(2, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(3, 0)]] Texture2D<float4> g_internalUpscaledSrv;
[[vk::binding(4, 0)]] Texture2D<float> g_farthestDepthMip1;
[[vk::binding(5, 0)]] Texture2D<float> g_lumaInstability;
[[vk::binding(6, 0)]] Texture2D<float4> g_inputColor;
[[vk::binding(7, 0)]] RWTexture2D<float4> g_internalUpscaledUav;
[[vk::binding(8, 0)]] RWTexture2D<float> g_newLocks;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= uint(push.renderSize.x) || tid.y >= uint(push.renderSize.y))
        return;
    // 占位：真实数学下一小步写入（本步不写存储，绑定/常量契约已定稿）。
}
