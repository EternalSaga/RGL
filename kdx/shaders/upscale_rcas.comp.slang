// upscale_rcas.comp.slang —— 自家上采样 pass 8/8：RCAS 锐化。
//
// 阶段 3 小步 H：把 vendor `RCAS`（ffx_fsr3upscaler_rcas.h + fsr1/ffx_fsr1.h 的
// `FsrRcasCon` / `FsrRcasF` 非打包 fp32 版本、FSR_RCAS_DENOISE=1）移植过来；共享常量/
// 纯函数在 `upscale_common.slang`。连续运算按可加 `[Differentiable]` 的纯函数拆分（落点见
// 函数注释）；本小步只做前向精确，**暂不写** `[Differentiable]` / 反向入口。
//
// ## 当前排列
//   fp32（RCAS 恒 fp32）、`FSR_RCAS_DENOISE=1`（`lobe *= nz`）、无 passthrough alpha。
//   输入 = internalUpscaledColor uav 侧（rcasInput 别名，rgba16_sfloat SRV）；
//   输出 = upscale_out（shared.upscaling_output）。
//   `rcasConfig` = `upscale_params::upscaleRcasConfig(sharpness)` 单源（sharpness 0.2）。
//
// ## 绑定面（= upscale_tables 的 rcas：srv 2 + uav 1）
//   0 = g_inputExposure（外部曝光输入；1×1，0 回落 1.0）
//   1 = g_rcasInput（internalUpscaledColor uav 相位别名，rgba16_sfloat SRV）
//   2 = g_upscaledOutput（RW，upscale_out，rgba16_sfloat）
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

[[vk::push_constant]] UpscaleRcasPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(1, 0)]] Texture2D<float4> g_rcasInput;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_upscaledOutput;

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

/// vendor `FSR_RCAS_LIMIT`：0.25 - 1/16。
/// vendor `FsrRcasF` 的 fp32 3×3 RCAS 滤波器（FSR_RCAS_DENOISE=1）。
/// 可微落点：luma 加权和 / `nz` / 峰值限幅 / 合成式是连续代数（`saturate`/`min`/`max`/`abs`
/// 折点与 `upscaleApproximateReciprocalMedium` 位技巧近似、`asfloat(con.x)` 常量位是离散/非光滑点，
/// 保留前向；可微化时按阶段 3「可微/反向通路」口径决定光滑代理与降档）。
float3 rcasFilter(int2 ip)
{
    // 3×3 邻域（b 上、d 左、e 中、f 右、h 下）。
    const int2 sp = ip;
    const float3 b = loadRcasInput(sp + int2(0, -1));
    const float3 d = loadRcasInput(sp + int2(-1, 0));
    const float3 e = loadRcasInput(sp);
    const float3 f = loadRcasInput(sp + int2(1, 0));
    const float3 h = loadRcasInput(sp + int2(0, 1));

    const float bR = b.r, bG = b.g, bB = b.b;
    const float dR = d.r, dG = d.g, dB = d.b;
    const float eR = e.r, eG = e.g, eB = e.b;
    const float fR = f.r, fG = f.g, fB = f.b;
    const float hR = h.r, hG = h.g, hB = h.b;

    // Luma times 2.
    const float bL = bB * 0.5 + (bR * 0.5 + bG);
    const float dL = dB * 0.5 + (dR * 0.5 + dG);
    const float eL = eB * 0.5 + (eR * 0.5 + eG);
    const float fL = fB * 0.5 + (fR * 0.5 + fG);
    const float hL = hB * 0.5 + (hR * 0.5 + hG);

    // Noise detection.
    float nz = 0.25 * bL + 0.25 * dL + 0.25 * fL + 0.25 * hL - eL;
    const float lumaMax = max(max(bL, max(dL, eL)), max(fL, hL));
    const float lumaMin = min(min(bL, min(dL, eL)), min(fL, hL));
    nz = saturate(abs(nz) * upscaleApproximateReciprocalMedium(lumaMax - lumaMin));
    nz = -0.5 * nz + 1.0;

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

    float lobe = max(-kRcasLimit, min(max(lobeR, max(lobeG, lobeB)), 0.0))
        * asfloat(push.rcasConfig.x);
    // Apply noise removal (FSR_RCAS_DENOISE = 1).
    lobe *= nz;

    // Resolve with the medium precision rcp approximation.
    const float rcpL = upscaleApproximateReciprocalMedium(4.0 * lobe + 1.0);
    return float3(
        (lobe * bR + lobe * dR + lobe * hR + lobe * fR + eR) * rcpL,
        (lobe * bG + lobe * dG + lobe * hG + lobe * fG + eG) * rcpL,
        (lobe * bB + lobe * dB + lobe * hB + lobe * fB + eB) * rcpL);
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
