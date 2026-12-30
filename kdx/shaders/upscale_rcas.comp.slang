// upscale_rcas.comp.slang —— 自家上采样 pass 8/8：RCAS 锐化（占位骨架）。
//
// 阶段 3 小步 C：只钉契约（binding 槽位/线程组/push），真实数学留下一小步。
// 可微落点：RCAS 连续运算写成 `[Differentiable]`（折点/量化逐项标注处理口径）。
// `internalUpscaledColor` 两相位槽由节点体按 parity 绑同一 srv（rcasInput 别名）。
//
// ## 绑定面（= upscale_tables 的 rcas：srv 2 + uav 1）
//   0 = g_inputExposure（外部曝光输入）
//   1 = g_rcasInput（internalUpscaledColor uav 相位别名，rgba16_sfloat SRV）
//   2 = g_upscaledOutput（RW，upscale_out，rgba16_sfloat）
//
// ## 线程组
//   [numthreads(64, 1, 1)]（= vendor rcas_pass / 表 64×1×1；dispatch 组数按 16
//   像素网格算，见 upscaleBuildFrame）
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

[[vk::push_constant]] UpscaleRcasPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(1, 0)]] Texture2D<float4> g_rcasInput;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_upscaledOutput;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (push.rcasConfig.x == 0xFFFFFFFFu && tid.x == 0xFFFFFFFFu)
        return;
    // 占位：真实数学下一小步写入（本步不写存储，绑定/常量契约已定稿）。
}
