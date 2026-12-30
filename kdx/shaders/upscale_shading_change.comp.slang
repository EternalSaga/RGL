// upscale_shading_change.comp.slang —— 自家上采样 pass 4/8：明暗变化聚合。
//
// 阶段 3 小步 G：把 vendor `ShadingChange`（ffx_fsr3upscaler_shading_change.h + 其调用的
// `ClampUv`/`ComputeShadingChangeLuma`/`SampleSPDMipLevel` 回调，非 LUT / fp32 解析路径）
// 逐函数移植过来；共享常量/纯函数在 `upscale_common.slang`。连续数学已拆成可加
// `[Differentiable]` 的纯函数（落点见函数注释与 common 头注）；本小步只做前向精确，
// **暂不写** `[Differentiable]` / 反向入口（下一小步统一做）。
//
// ## 绑定面（= upscale_tables 的 fp32 非 LUT 表 shading_change：srv 1 + uav 1 + sampler 1）
//   0 = g_spdMips（spdMips 全 mip 采样视图，Texture2D<float2> + SampleLevel）
//   1 = g_shadingChange（RW，r8_unorm，半分辨率）
//   2 = g_linearClampSampler（vendor static s_LinearClamp：LINEAR/LINEAR/LINEAR + CLAMP_TO_EDGE）
//
// ## 线程组
//   [numthreads(8, 8, 1)]（= 表 shading_change 8×8×1）
//
// ## 对应 vendor 源点（third_party/fsr/vendor/include/FidelityFX/gpu/fsr3upscaler/）
//   · `ffx_fsr3upscaler_shading_change.h`：`ShadingChange`、`ComputeShadingChangeLuma`
//     （`ClampUv(fUv, ShadingChangeRenderSize(), GetSPDMipDimensions(0))` + mip 0..2
//     `|s.x * s.y|` 最大比例差 × `1 + iShadingChangeMipStart / s_MipLevelsToUse`）
//   · `ffx_fsr3upscaler_callbacks_glsl.h`：`SampleSPDMipLevel`（textureLod linear clamp）、
//     `GetSPDMipDimensions`（textureSize mip0）、`StoreShadingChange`
//   · `ffx_fsr3upscaler_common.h`：`ShadingChangeRenderSize`（`int2(RenderSize()*0.5f)`）、
//     `ClampUv`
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

[[vk::push_constant]] UpscaleShadingChangePush push;

[[vk::binding(0, 0)]] Texture2D<float2> g_spdMips;
[[vk::binding(1, 0)]] RWTexture2D<float> g_shadingChange;
[[vk::binding(2, 0)]] SamplerState g_linearClampSampler;

/// vendor `struct ShadingChangeLumaInfo`（3 个 mip 的 |sample.x * sample.y|）。
struct UpscaleShadingChangeLumaInfo
{
    float samples[kShadingChangeMipLevelsToUse];
};

/// vendor `SampleSPDMipLevel`：`textureLod(linearClamp, fUv, float(mipLevel)).rg`。
/// 可微落点：硬件双线性对 `fUv` 分段线性；显式 LOD 选整级 mip（离散点保留前向）。
float2 upscaleSampleSpdMipLevel(float2 uv, uint mipLevel)
{
    return g_spdMips.SampleLevel(g_linearClampSampler, uv, float(mipLevel)).xy;
}

/// vendor `GetSPDMipDimensions(0)`：`textureSize(r_spd_mips, 0).xy`。
int2 upscaleGetSpdMip0Dimensions()
{
    uint width = 0u;
    uint height = 0u;
    uint levels = 0u;
    g_spdMips.GetDimensions(0u, width, height, levels);
    return int2(int(width), int(height));
}

/// vendor `ComputeShadingChangeLuma`：抖动后的 SPD 坐标夹到 mip0 尺寸，逐 mip 采样取
/// `|s.x * s.y|`。可微落点：`abs` 折点在 0；采样链连续（`upscaleClampUv` 折点在边界）。
UpscaleShadingChangeLumaInfo computeShadingChangeLuma(float2 uvJittered)
{
    UpscaleShadingChangeLumaInfo info;
    const int2 spdMip0Size = upscaleGetSpdMip0Dimensions();
    const float2 mipUv
        = upscaleClampUv(uvJittered, upscaleShadingChangeRenderSize(push.renderSize), spdMip0Size);
    for (int mipLevel = kShadingChangeMipStart; mipLevel < kShadingChangeMipLevelsToUse;
         ++mipLevel)
    {
        const float2 sample = upscaleSampleSpdMipLevel(mipUv, uint(mipLevel));
        info.samples[mipLevel] = abs(sample.x * sample.y);
    }
    return info;
}

/// vendor `ShadingChange`：按半分辨率网格聚合 mip0..2 的最大明暗变化并饱和存回。
/// 可微落点：`max`/`saturate`/乘法链（`if (sample > 0)` 与 `saturate` 折点保留前向）。
void shadingChangeKernel(int2 pxPos)
{
    const int2 shadingChangeSize = upscaleShadingChangeRenderSize(push.renderSize);
    if (!upscaleIsOnScreen(pxPos, shadingChangeSize))
        return;

    const float2 uv = (float2(pxPos) + float2(0.5, 0.5)) / float2(shadingChangeSize);
    const float2 uvJittered = uv + push.jitterOffset / float2(push.renderSize);
    const UpscaleShadingChangeLumaInfo info = computeShadingChangeLuma(uvJittered);

    const float scale = 1.0 + float(kShadingChangeMipStart / kShadingChangeMipLevelsToUse);
    float shadingChange = 0.0;
    for (int mipLevel = kShadingChangeMipStart; mipLevel < kShadingChangeMipLevelsToUse;
         ++mipLevel)
    {
        if (info.samples[mipLevel] > 0.0)
            shadingChange = max(shadingChange, info.samples[mipLevel]) * scale;
    }

    g_shadingChange[pxPos] = saturate(shadingChange);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    shadingChangeKernel(int2(tid.xy));
}
