// upscale_luma_instability.comp.slang —— 自家上采样 pass 6/8：亮度不稳定判据。
//
// 阶段 3 小步 G：把 vendor `LumaInstability` / `ComputeLumaInstabilityFactor`
// （ffx_fsr3upscaler_luma_instability.h 及其回调，非 LUT / fp32 解析路径）逐函数移植过来；
// 共享常量/纯函数在 `upscale_common.slang`。连续数学已拆成可加 `[Differentiable]` 的纯函数
// （落点见函数注释与 common 头注）；本小步只做前向精确，**暂不写** `[Differentiable]` /
// 反向入口（下一小步统一做）。
//
// ## 绑定面（= upscale_tables 的 fp32 非 LUT 表 luma_instability：srv 5 + uav 2 + sampler 1）
//   0 = g_inputExposure（外部曝光输入；1×1，0 回落 1.0）
//   1 = g_dilatedReactiveMasks（rgba8_unorm SRV；4 通道反应性掩膜）
//   2 = g_dilatedMotionVectors（rg16_sfloat SRV）
//   3 = g_lumaHistorySrv（lumaHistory 相位 srv，rgba16_sfloat）
//   4 = g_currentLuma（currentLuma SRV，r16_sfloat）
//   5 = g_lumaHistoryUav（lumaHistory 相位 uav，rgba16_sfloat）
//   6 = g_lumaInstability（RW，intermediateFp16x1 别名，r16_sfloat）
//   7 = g_linearClampSampler（vendor static s_LinearClamp）
//
// ## 线程组
//   [numthreads(8, 8, 1)]（= 表 luma_instability 8×8×1）
//
// ## 对应 vendor 源点（third_party/fsr/vendor/include/FidelityFX/gpu/fsr3upscaler/）
//   · `ffx_fsr3upscaler_luma_instability.h`：`ComputeLumaInstabilityFactor`（历史 4 帧
//     相似度/同号判据 + 演化移位 + 除以曝光 + 最老帧非零门）、`LumaInstability`
//     （重投影出屏判定、`accumulation > 0.9` 门、4 通道掩膜缩放、速度权重）
//   · `ffx_fsr3upscaler_callbacks_glsl.h`：`LoadDilatedMotionVector`/`Exposure`/
//     `SampleDilatedReactiveMasks`/`SampleCurrentLuma`/`SampleLumaHistory`/
//     `StoreLumaHistory`/`StoreLumaInstability`
//   · `ffx_fsr3upscaler_common.h`：`ClampUv`/`IsUvInside`/`MinDividedByMax`（2 参 + 3 参）/
//     `Get4KVelocity`
//
// 注：vendor `LumaInstability` 还经绑定 `FSR3UPSCALER_BIND_SRV_FARTHEST_DEPTH_MIP1` 采了
// `fFarthestDepthInMeters` 并传进 `ComputeLumaInstabilityFactor(data, luma, farthest)`，但该
// 参数在函数体内未被任何表达式使用（编译器 DCE；vendor fp32 参考 manifest 的
// `luma_instability` srv 亦只有本头 5 枚、无最远深度传/帧信息）⟹ 本移植不引入该死绑定。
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

[[vk::push_constant]] UpscaleLumaInstabilityPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(1, 0)]] Texture2D<float4> g_dilatedReactiveMasks;
[[vk::binding(2, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(3, 0)]] Texture2D<float4> g_lumaHistorySrv;
[[vk::binding(4, 0)]] Texture2D<float> g_currentLuma;
[[vk::binding(5, 0)]] RWTexture2D<float4> g_lumaHistoryUav;
[[vk::binding(6, 0)]] RWTexture2D<float> g_lumaInstability;
[[vk::binding(7, 0)]] SamplerState g_linearClampSampler;

/// vendor `struct LumaInstabilityFactorData`。
struct UpscaleLumaInstabilityData
{
    float4 lumaHistory;
    float lumaInstabilityFactor;
};

/// vendor `LoadDilatedMotionVector`（texelFetch .xy）。
float2 loadDilatedMotionVector(int2 pxPos)
{
    return g_dilatedMotionVectors.Load(int3(pxPos, 0)).xy;
}

/// vendor `Exposure`：1×1 曝光纹理读 .x，0 回落 1.0。
float exposure()
{
    float value = g_inputExposure.Load(int3(0, 0, 0));
    if (value == 0.0)
        value = 1.0;
    return value;
}

/// vendor `SampleDilatedReactiveMasks`：`textureLod(linearClamp, uv, 0)`。
float4 sampleDilatedReactiveMasks(float2 uv)
{
    return g_dilatedReactiveMasks.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `SampleCurrentLuma`：`textureLod(linearClamp, uv, 0).r`。
float sampleCurrentLuma(float2 uv)
{
    return g_currentLuma.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `SampleLumaHistory`：`textureLod(linearClamp, uv, 0)`（rgba16f 四槽历史）。
float4 sampleLumaHistory(float2 uv)
{
    return g_lumaHistorySrv.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// vendor `ComputeLumaInstabilityFactor`：当前 luma 与 4 帧历史比相似度，同号且最相似
/// 高于上帧时判为不稳定；随后历史移位、整体除以曝光、并用最老帧非零门控。
/// 可微落点：相似度/差式是连续有理式（`sign`/`sign==`/`>` 判据与移位/非零门是离散点，
/// 保留前向；`sign` 在 0 点折点同样保留前向）。
UpscaleLumaInstabilityData computeLumaInstabilityFactor(UpscaleLumaInstabilityData data,
    float currentFrameLuma, float exposureValue)
{
    float lumaInstability = 0.0;
    const float diffs0 = currentFrameLuma - data.lumaHistory.x;
    const float similarity0
        = upscaleMinDividedByMax(currentFrameLuma, data.lumaHistory.x, 1.0);

    float maxSimilarity = similarity0;
    if (similarity0 < 1.0)
    {
        for (int i = 1; i <= 3; ++i)
        {
            const float history = data.lumaHistory[i];
            const float diffs1 = currentFrameLuma - history;
            const float similarity1 = upscaleMinDividedByMax(currentFrameLuma, history);
            if (sign(diffs0) == sign(diffs1))
                maxSimilarity = max(maxSimilarity, similarity1);
        }
        lumaInstability = (maxSimilarity > similarity0) ? 1.0 : 0.0;
    }

    // 历史移位（N_MINUS_4=w=3 … N_MINUS_1=x=0；逐句顺序同 vendor）
    data.lumaHistory.w = data.lumaHistory.z;
    data.lumaHistory.z = data.lumaHistory.y;
    data.lumaHistory.y = data.lumaHistory.x;
    data.lumaHistory.x = currentFrameLuma;
    data.lumaHistory /= exposureValue;

    data.lumaInstabilityFactor
        = lumaInstability * ((data.lumaHistory.w != 0.0) ? 1.0 : 0.0);
    return data;
}

/// vendor `LumaInstability`：重投影出屏判定 → 反应性掩膜（4 通道饱和）→ `accumulation > 0.9`
/// 门内算不稳定因子 + 速度/遮挡/反应/明暗权重 → 存历史与不稳定度（门外也写零）。
void lumaInstabilityKernel(int2 pxPos)
{
    UpscaleLumaInstabilityData data;
    data.lumaInstabilityFactor = 0.0;
    data.lumaHistory = float4(0.0, 0.0, 0.0, 0.0);

    const float2 dilatedMotionVector = loadDilatedMotionVector(pxPos);
    const float2 uv = (float2(pxPos) + float2(0.5, 0.5)) / float2(push.renderSize);
    const float2 uvCurrFrameJittered
        = uv + push.jitterOffset / float2(push.renderSize);
    const float2 uvPrevFrameJittered
        = uv + push.previousFrameJitterOffset / float2(push.previousFrameRenderSize);
    const float2 reprojectedUv = uvPrevFrameJittered + dilatedMotionVector;

    if (upscaleIsUvInside(reprojectedUv))
    {
        const float2 uvReactiveHw
            = upscaleClampUv(uvCurrFrameJittered, push.renderSize, push.maxRenderSize);
        const float4 dilatedReactiveMasks = sampleDilatedReactiveMasks(uvReactiveHw);
        const float reactiveMask = saturate(dilatedReactiveMasks[kReactiveChannel]);
        const float disocclusion = saturate(dilatedReactiveMasks[kDisocclusionChannel]);
        const float shadingChange = saturate(dilatedReactiveMasks[kScShadingChangeChannel]);
        const float accumulation = saturate(dilatedReactiveMasks[kAccumulationChannel]);

        const bool accumulationFactor
            = accumulation > kLumaInstabilityAccumulationThreshold;
        if (accumulationFactor)
        {
            const float2 uvHw
                = upscaleClampUv(uvCurrFrameJittered, push.renderSize, push.maxRenderSize);
            const float exposureValue = exposure();
            const float currentFrameLuma = sampleCurrentLuma(uvHw) * exposureValue;
            const float2 reprojectedUvHw = upscaleClampUv(
                reprojectedUv, push.previousFrameRenderSize, push.maxRenderSize);
            data.lumaHistory
                = sampleLumaHistory(reprojectedUvHw) * push.deltaPreExposure * exposureValue;

            data = computeLumaInstabilityFactor(data, currentFrameLuma, exposureValue);

            const float velocityWeight = 1.0 - saturate(upscaleGet4KVelocity(dilatedMotionVector)
                / kLumaInstabilityVelocitySaturation);
            data.lumaInstabilityFactor *= velocityWeight * (1.0 - disocclusion)
                * (1.0 - reactiveMask) * (1.0 - shadingChange);
        }
    }

    g_lumaHistoryUav[pxPos] = data.lumaHistory;
    g_lumaInstability[pxPos] = data.lumaInstabilityFactor;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const int2 pxPos = int2(tid.xy);
    if (pxPos.x >= push.renderSize.x || pxPos.y >= push.renderSize.y)
        return;
    lumaInstabilityKernel(pxPos);
}
