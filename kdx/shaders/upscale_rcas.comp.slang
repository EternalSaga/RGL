// upscale_rcas.comp.slang —— 自家上采样 pass 8/8：RCAS 锐化。
//
// 阶段 3 小步 H：把 vendor `RCAS`（ffx_fsr3upscaler_rcas.h + fsr1/ffx_fsr1.h 的
// `FsrRcasCon` / `FsrRcasF` 非打包 fp32 版本、FSR_RCAS_DENOISE=1）移植过来；共享常量/
// 纯函数在 `upscale_common.slang`；RCAS 连续代数在可 import 的 `upscale_math_rcas.slang`
// （已标 `[Differentiable]`；非可微点口径见该文件头注）。
//
// ## 当前排列
//   fp32（RCAS 恒 fp32）、`FSR_RCAS_DENOISE=1`（`lobe *= nz`）、无 passthrough alpha。
//   输入 = internalUpscaledColor uav 侧（rcasInput 别名，rgba16_sfloat SRV）；
//   输出 = upscale_out（shared.upscaling_output）。
//   `rcasConfig` = `upscale_params::upscaleRcasConfig(sharpness)` 单源（sharpness 0.2）。
//
// ## 绑定面（= upscale_tables 的 rcas：srv 2 + uav 1 + 参数缓冲 1）
//   0 = g_inputExposure（外部曝光输入；1×1，0 回落 1.0）
//   1 = g_rcasInput（internalUpscaledColor uav 相位别名，rgba16_sfloat SRV）
//   2 = g_upscaledOutput（RW，upscale_out，rgba16_sfloat）
//   3 = g_trainableParams（`StructuredBuffer<UpscaleTrainableParams>`；阶段 3B-1 参数缓冲；
//       无 push constant —— 唯一参数 rcasConfig 已迁缓冲）
//
// ## 线程组
//   [numthreads(64, 1, 1)]（= vendor rcas_pass / 表 64×1×1；dispatch 组数按 16 像素网格算，
//   见 upscaleBuildFrame）。每线程经 `ffxRemapForQuad` 铺到 16×16 tile 上写 4 个像素
//   （先 (x,y)→(+8,0)→(+8,+8)→(0,+8)）。
//
// ## 对应 vendor 源点（third_party/fsr/vendor/include/FidelityFX/gpu/）
//   · fsr3upscaler/ffx_fsr3upscaler_rcas.h：`RCAS`（LocalThreadId/WorkGroupId 重映射 +
//     4 次 `CurrFilter`）、`CurrFilter`（FsrRcasF → 除曝光 → StoreUpscaledOutput）、
//     `FsrRcasLoadF`（load rcas_input × Exposure）
//   · fsr1/ffx_fsr1.h：`FsrRcasCon`（已由 upscale_params 单源）、`FsrRcasF`（fp32 版本：
//     3×3 邻域亮度/噪声检测/峰值限幅/去噪/锐化合成）
//   · ffx_core_gpu_common.h：`ffxApproximateReciprocalMedium`（`upscale_common.slang`）
// ## 固定反向代理（docs/FSR纳入自身_规范.md §3.4）
//   `asfloat(g_trainableParams[0].rcasConfig[0])` 是 float 位的精确重解释（sharpness 经
//   主机 exp2 连续进入；`sharpness -> rcasConfig` 的链式法则留在主机侧，不把 exp2 搬进
//   shader 以免末位漂移）；近似倒数/nz 与 min/max 折点见 `upscale_math_rcas.slang`；
//   输出 rgba16 存储量化 = STE。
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
import upscale_common;
import upscale_math_rcas;

[[vk::binding(0, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(1, 0)]] Texture2D<float4> g_rcasInput;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_upscaledOutput;
[[vk::binding(3, 0)]] StructuredBuffer<UpscaleTrainableParams> g_trainableParams;

/// vendor `Exposure`：1×1 曝光纹理读 .x，0 回落 1.0。
float exposure()
{
    float value = g_inputExposure.Load(int3(0, 0, 0));
    if (value == 0.0)
        value = 1.0;
    return value;
}

/// vendor `FsrRcasLoadF`：texelFetch rcas_input，rgb 乘曝光。
float3 loadRcasInput(int2 p)
{
    float4 color = g_rcasInput.Load(int3(p, 0));
    color.rgb *= exposure();
    return color.rgb;
}

/// vendor `FsrRcasF` 的 fp32 3×3 RCAS 滤波器（FSR_RCAS_DENOISE=1）：绑定层只做
/// 3×3 邻域读取与 `asfloat(rcasConfig[0])` 位模式提取；连续数学在可微纯函数
/// `upscaleRcasFilterColors`（`upscale_math_rcas.slang`）。
float3 rcasFilter(int2 ip)
{
    // 3×3 邻域（b 上、d 左、e 中、f 右、h 下）。
    const int2 sp = ip;
    const float3 b = loadRcasInput(sp + int2(0, -1));
    const float3 d = loadRcasInput(sp + int2(-1, 0));
    const float3 e = loadRcasInput(sp);
    const float3 f = loadRcasInput(sp + int2(1, 0));
    const float3 h = loadRcasInput(sp + int2(0, 1));
    return upscaleRcasFilterColors(b, d, e, f, h, asfloat(g_trainableParams[0].rcasConfig[0]));
}

/// vendor `CurrFilter`：RCAS 滤波 → 除曝光 → 写 upscaled output（alpha = 1）。
void currFilter(int2 pos)
{
    float3 color = rcasFilter(pos);
    color /= exposure();
    g_upscaledOutput[pos] = float4(color, 1.0);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 localId : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    // vendor `RCAS`：64×1×1 线程组按 quad 铺到 16×16 网格，再写 4 个像素。
    uint2 gxy = upscaleRemapForQuad(localId.x)
        + uint2(groupId.x << 4u, groupId.y << 4u);
    currFilter(int2(gxy));
    gxy.x += 8u;
    currFilter(int2(gxy));
    gxy.y += 8u;
    currFilter(int2(gxy));
    gxy.x -= 8u;
    currFilter(int2(gxy));
}
