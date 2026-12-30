// upscale_prepare_inputs.comp.slang —— 自家上采样 pass 1/8：输入准备。
//
// 阶段 3 小步 E：把 vendor `PrepareInputs` 当前排列（HDR / 低分辨率速度场 / 无 jitter
// cancellation / 标准深度 / 非 LUT / fp32）的数学解析移植过来（共享纯函数在
// `upscale_common.slang`）。本 pass 的连续数学已拆成可加 `[Differentiable]` 的纯函数
// （落点见函数注释与 `upscale_common.slang` 头注）；本小步只做前向精确，**暂不写**
// `[Differentiable]` / 反向入口（下一小步统一做）。
//
// ## 绑定面（= upscale_tables 的 fp32 非 LUT 表 prepare_inputs：srv 3 + uav 5）
//   0 = g_inputMotionVectors（速度场，rg16_sfloat SRV）
//   1 = g_inputDepth（主深度，r32_sfloat SRV）
//   2 = g_inputColor（tonemap 当前色输入 / 链头，rgba16_sfloat SRV）
//   3 = g_dilatedMotionVectors（RW，rg16_sfloat）
//   4 = g_dilatedDepth（RW，r32_sfloat）
//   5 = g_reconstructedPrevNearestDepth（RW，r32_uint；原子 min 对位模式）
//   6 = g_farthestDepth（RW，intermediateFp16x1 别名，r16_sfloat）
//   7 = g_currentLumaUav（RW，luma_1/luma_2 相位槽，r16_sfloat）
//
// ## 线程组
//   [numthreads(8, 8, 1)]（= upscale_tables prepare_inputs threadGroup 8×8×1）
//
// ## 对应 vendor 源点（third_party/fsr/vendor/include/FidelityFX/gpu/fsr3upscaler/）
//   · `FindDepthExtents`（ffx_fsr3upscaler_prepare_inputs.h）：9 邻域深度取最近/最远
//   · `DilateMotionVector`（同上；LOW_RESOLUTION_MOTION_VECTORS=1 分支，最近深度坐标取
//     motion vector，LoadInputMotionVector = texelFetch * MotionVectorScale）
//   · `ReconstructPrevDepth`（同上）：深度米制钳位 → 4K 速度阈值弃小 MV → bilinear 采样
//     权重 > 阈值处原子 min 回写 r32_uint 位模式（`imageAtomicMin`）
//   · `GetCurrentFrameLuma`（同上）：`max(0, color).rgb` 经 `RGBToLuma`
//   · `StoreDilatedMotionVector/StoreDilatedDepth/StoreFarthestDepth/StoreCurrentLuma`
//     （ffx_fsr3upscaler_callbacks_glsl.h）
//
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// Math and pass layout derive from FidelityFX SDK v1.1.4 (commit c6efa6b) FSR3-upscaler.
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

[[vk::push_constant]] UpscalePrepareInputsPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_inputMotionVectors;
[[vk::binding(1, 0)]] Texture2D<float> g_inputDepth;
[[vk::binding(2, 0)]] Texture2D<float4> g_inputColor;
[[vk::binding(3, 0)]] RWTexture2D<float2> g_dilatedMotionVectors;
[[vk::binding(4, 0)]] RWTexture2D<float> g_dilatedDepth;
[[vk::binding(5, 0)]] RWTexture2D<uint> g_reconstructedPrevNearestDepth;
[[vk::binding(6, 0)]] RWTexture2D<float> g_farthestDepth;
[[vk::binding(7, 0)]] RWTexture2D<float> g_currentLumaUav;

/// 9 邻域深度极值（vendor `struct DepthExtents`）。
struct UpscaleDepthExtents
{
    float nearest;
    int2 nearestCoord;
    float farthest;
};

/// vendor `LoadInputDepth`（回调：`texelFetch(...).r`）。
float loadInputDepth(int2 pxPos)
{
    return g_inputDepth.Load(int3(pxPos, 0));
}

/// vendor `LoadInputColor`（回调：`texelFetch(...).rgb`）。
float3 loadInputColor(int2 pxPos)
{
    return g_inputColor.Load(int3(pxPos, 0)).rgb;
}

/// vendor `LoadInputMotionVector`（回调：texelFetch.xy * MotionVectorScale；当前排列
/// 无 jitter cancellation 分支）。
float2 loadInputMotionVector(int2 pxPos)
{
    const float2 srcMotionVector = g_inputMotionVectors.Load(int3(pxPos, 0)).xy;
    return srcMotionVector * push.motionVectorScale;
}

/// vendor `FindDepthExtents`：9 邻域（中心 + 8 邻）深度取最近（以及被最近更新过的
/// 最远深度），记录最近深度坐标。
UpscaleDepthExtents findDepthExtents(int2 pxPos)
{
    const int2 sampleOffsets[9] = {
        int2(0, 0), int2(1, 0), int2(0, 1), int2(0, -1), int2(-1, 0),
        int2(-1, 1), int2(1, 1), int2(-1, -1), int2(1, -1),
    };
    float depth[9];
    for (int i = 0; i < 9; ++i)
        depth[i] = loadInputDepth(pxPos + sampleOffsets[i]);

    UpscaleDepthExtents extents;
    extents.nearestCoord = pxPos;
    extents.nearest = depth[0];
    extents.farthest = depth[0];
    const int2 renderSize = push.renderSize;
    for (int i = 1; i < 9; ++i)
    {
        const int2 pos = pxPos + sampleOffsets[i];
        if (upscaleIsOnScreen(pos, renderSize))
        {
            const float nearestDepth = depth[i];
            if (nearestDepth < extents.nearest)
            {
                extents.farthest = max(extents.farthest, nearestDepth);
                extents.nearestCoord = pos;
                extents.nearest = nearestDepth;
            }
        }
    }
    return extents;
}

/// vendor `ReconstructPrevDepth`：把当前最近深度按（阈值筛选后的）速度场双线性分布回
/// 上一帧占据像素，用 r32_uint 位模式的原子 min 取最近（standard 深度）。
/// 可微落点：`upscaleGetViewSpaceDepthInMeters` / `upscaleReconstructedDepthMvPxThreshold`
/// 是纯函数；阈值比较与原子写是离散点（保留前向）。
void reconstructPrevDepth(int2 pxPos, float depth, float2 motionVector, float2 renderSize)
{
    const float nearestDepthInMeters = min(
        upscaleGetViewSpaceDepthInMeters(push.deviceToViewDepth, depth,
            push.viewSpaceToMetersFactor),
        kUpscalerFp16Max);
    const float reconstructedDepthMvThreshold
        = upscaleReconstructedDepthMvPxThreshold(nearestDepthInMeters);

    // Discard small mvs（vendor: motionVector *= float(Get4KVelocity(mv) > threshold)）
    const float keepMotion = upscaleGet4KVelocity(motionVector) > reconstructedDepthMvThreshold
        ? 1.0 : 0.0;
    motionVector *= keepMotion;

    const float2 uv = (float2(pxPos) + float2(0.5, 0.5)) / renderSize;
    const float2 reprojectedUv = uv + motionVector;

    // vendor GetBilinearSamplingData(reprojectedUv, RenderSize())
    const float2 pxSample = (reprojectedUv * renderSize) - float2(0.5, 0.5);
    const int2 basePos = int2(floor(pxSample));
    const float2 pxFrac = frac(pxSample);
    const float weight0 = (1.0 - pxFrac.x) * (1.0 - pxFrac.y);
    const float weight1 = (pxFrac.x) * (1.0 - pxFrac.y);
    const float weight2 = (1.0 - pxFrac.x) * (pxFrac.y);
    const float weight3 = (pxFrac.x) * (pxFrac.y);

    const int2 sampleOffsets[4] = {int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1)};
    const float weights[4] = {weight0, weight1, weight2, weight3};
    const int2 renderSizeInt = push.renderSize;
    for (int i = 0; i < 4; ++i)
    {
        if (weights[i] > kReconstructedDepthBilinearWeightThreshold)
        {
            const int2 storePos = basePos + sampleOffsets[i];
            if (upscaleIsOnScreen(storePos, renderSizeInt))
                InterlockedMin(g_reconstructedPrevNearestDepth[storePos], asuint(depth));
        }
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const int2 pxPos = int2(tid.xy);
    if (pxPos.x >= push.renderSize.x || pxPos.y >= push.renderSize.y)
        return;

    const UpscaleDepthExtents depthExtents = findDepthExtents(pxPos);
    const float2 dilatedMotionVector = loadInputMotionVector(depthExtents.nearestCoord);

    reconstructPrevDepth(pxPos, depthExtents.nearest, dilatedMotionVector,
        float2(push.renderSize));

    g_dilatedMotionVectors[pxPos] = dilatedMotionVector;
    g_dilatedDepth[pxPos] = depthExtents.nearest;

    const float farthestDepthInMeters = min(
        upscaleGetViewSpaceDepthInMeters(push.deviceToViewDepth, depthExtents.farthest,
            push.viewSpaceToMetersFactor),
        kUpscalerFp16Max);
    g_farthestDepth[pxPos] = farthestDepthInMeters;

    // vendor GetCurrentFrameLuma：max(0, color).rgb → RGBToLuma
    const float3 rgb = max(float3(0.0, 0.0, 0.0), loadInputColor(pxPos));
    const float luma = upscaleRgbToLuma(rgb);
    g_currentLumaUav[pxPos] = luma;
}
