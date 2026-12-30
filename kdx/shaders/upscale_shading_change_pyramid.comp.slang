// upscale_shading_change_pyramid.comp.slang —— 自家上采样 pass 3/8：明暗变化金字塔。
//
// 阶段 3 小步 F：把 vendor `ComputeShadingChangePyramid`（shading_change_pyramid.h +
// spd/ffx_spd.h，FFX_HALF=0 / 非 LUT / fp32 解析路径）逐函数移植过来；共享纯数学与
// 常量在 `upscale_common.slang`。连续数学已拆成可加 `[Differentiable]` 的纯函数
// （落点见函数注释与 common 头注）；本小步只做前向精确，**暂不写** `[Differentiable]` /
// 反向入口（下一小步统一做）。
//
// ## 绑定面（= upscale_tables 的 fp32 非 LUT 表 shading_change_pyramid：srv 4 + uav 7）
//   0 = g_currentLuma（currentLuma SRV，相位槽）
//   1 = g_previousLuma（previousLuma SRV，相位槽另一枚）
//   2 = g_dilatedMotionVectors（dilatedMotionVectors SRV）
//   3 = g_inputExposure（外部曝光输入；1×1，<=0/0 走 fallback 1.0）
//   4 = g_spdAtomicCount（RW，r32_uint；globallycoherent）
//   5..10 = g_spdMip0..5（RW，spdMips 各 mip 存储视图，rg16_sfloat；g_spdMip5 coherent）
//
// ## 线程组与调度
//   [numthreads(256, 1, 1)]（= vendor shading_change_pyramid_pass）；入口吃 SV_GroupID /
//   SV_GroupIndex，组数/偏移/末组 mip6..11 与 luma_pyramid 同一套 SPD 规则。
//
// ## 对应 vendor 源点（third_party/fsr/vendor/include/FidelityFX/gpu/）
//   · fsr3upscaler/ffx_fsr3upscaler_shading_change_pyramid.h：`Sort2`/`SortSet`、
//     `ComputeMinimumDifference`、`GetCurrentLumaBilinearSamples`、`GetPreviousLumaBilinearSamples`
//     （含 PreviousLumaBilinearSamplesData）、`ComputeDiff`、`SpdLoadSourceImage`/
//     `SpdLoad`/`SpdReduce4`/`SpdStore`（`iShadingChangeMipStart=0` → mip0..5 全写）
//   · spd/ffx_spd.h：`SpdDownsample*`（与 luma_pyramid 同一驱动，回调在此实例化）
//   · fsr3upscaler/ffx_fsr3upscaler_callbacks_glsl.h：`LoadCurrentLuma`/`LoadPreviousLuma`/
//     `LoadDilatedMotionVector`/`Exposure`/`RWLoadPyramid`/`StorePyramid`/`SPD_*AtomicCounter`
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

[[vk::push_constant]] UpscaleShadingChangePyramidPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_currentLuma;
[[vk::binding(1, 0)]] Texture2D<float> g_previousLuma;
[[vk::binding(2, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(3, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(4, 0)]] globallycoherent RWTexture2D<uint> g_spdAtomicCount;
[[vk::binding(5, 0)]] RWTexture2D<float2> g_spdMip0;
[[vk::binding(6, 0)]] RWTexture2D<float2> g_spdMip1;
[[vk::binding(7, 0)]] RWTexture2D<float2> g_spdMip2;
[[vk::binding(8, 0)]] RWTexture2D<float2> g_spdMip3;
[[vk::binding(9, 0)]] RWTexture2D<float2> g_spdMip4;
[[vk::binding(10, 0)]] globallycoherent RWTexture2D<float2> g_spdMip5;

/// vendor shading_change_pyramid.h 的 float4 通道索引（DIFFERENCE / SIGN_SUM / MIP0_INDICATOR）。
static const int kShadingDifference = 0;
static const int kShadingSignSum = 1;
static const int kShadingMip0Indicator = 2;
/// vendor `iSampleOffsets[5]`（SHADING_CHANGE_SET_SIZE=5 的十字邻域采样序）。
static const int2 kShadingChangeSampleOffsets[5] = {
    int2(+0, +0), int2(-1, +0), int2(+1, +0), int2(+0, -1), int2(+0, +1)};

/// vendor `struct SampleSet`。
struct UpscaleSampleSet
{
    float samples[5];
};

/// vendor `struct PreviousLumaBilinearSamplesData`。
struct UpscalePreviousLumaSamples
{
    UpscaleSampleSet set;
    bool isExisting;
};

/// vendor `FFX_GROUPSHARED spdCounter`。
groupshared uint g_spdCounter;
/// vendor `FFX_GROUPSHARED spdIntermediateR/G/B/A[16][16]`（合成 float4 同值）。
groupshared float4 g_spdIntermediate[16][16];

/// vendor `LoadCurrentLuma`（texelFetch .r）。
float loadCurrentLuma(int2 pxPos)
{
    return g_currentLuma.Load(int3(pxPos, 0));
}

/// vendor `LoadPreviousLuma`（texelFetch .r）。
float loadPreviousLuma(int2 pxPos)
{
    return g_previousLuma.Load(int3(pxPos, 0));
}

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

/// vendor `CompareSwap(i, j)` 宏：保留下标不变量（先 min 后 max，原值互不覆盖）。
void compareSwapSample(inout float a, inout float b)
{
    const float tmp = min(a, b);
    b = max(a, b);
    a = tmp;
}

/// vendor `SortSet`（5 元素排序网络，比较交换序列逐条对齐；离散/折点，保留前向）。
void sortSet(inout UpscaleSampleSet set)
{
    compareSwapSample(set.samples[0], set.samples[3]);
    compareSwapSample(set.samples[1], set.samples[4]);
    compareSwapSample(set.samples[0], set.samples[2]);
    compareSwapSample(set.samples[1], set.samples[3]);
    compareSwapSample(set.samples[0], set.samples[1]);
    compareSwapSample(set.samples[2], set.samples[4]);
    compareSwapSample(set.samples[1], set.samples[2]);
    compareSwapSample(set.samples[3], set.samples[4]);
    compareSwapSample(set.samples[2], set.samples[3]);
}

/// vendor `ComputeMinimumDifference`：排序后双指针求最接近比例差（含 sign/abs 折点与
/// 逐句 `a`/`b` 更新序，保留前向；`upscaleMinDividedByMax` 为共享纯函数）。
float computeMinimumDifference(UpscaleSampleSet set0, UpscaleSampleSet set1)
{
    float minDiff = kUpscalerFp16Max - 1.0;
    int a = 0;
    int b = 0;
    sortSet(set0);
    sortSet(set1);
    const float maxSample = min(set0.samples[4], set1.samples[4]);
    if (maxSample > kUpscalerFp32Min)
    {
        for (int i = 0; i < kShadingChangeSetSize && (minDiff < kUpscalerFp16Max); ++i)
        {
            float diff = set0.samples[a] - set1.samples[b];
            if (abs(diff) > kUpscalerFp16Min)
            {
                diff = sign(diff) * (1.0 - upscaleMinDividedByMax(set0.samples[a], set1.samples[b]));
                minDiff = (abs(diff) < abs(minDiff)) ? diff : minDiff;
                a += int(set0.samples[a] < set1.samples[b]);
                b += int(set0.samples[a] >= set1.samples[b]);
            }
            else
            {
                minDiff = kUpscalerFp16Max;
            }
        }
    }
    return minDiff * float(minDiff < (kUpscalerFp16Max - 1.0));
}

/// vendor `GetCurrentLumaBilinearSamples`：抖动后 5 邻域取当前 luma × 曝光，
/// `pow(..., fShadingChangeSamplePow)` + epsilon 下限。
/// 可微落点：`pow` / `max` 乘法链（除 `pow` 1.0 的常数指数外均连续）。
UpscaleSampleSet getCurrentLumaBilinearSamples(float2 uv)
{
    const float2 renderSize = float2(push.renderSize);
    const float2 uvJittered = uv + push.jitterOffset / renderSize;
    const int2 basePos = int2(floor(uvJittered * renderSize));
    UpscaleSampleSet set;
    for (int i = 0; i < kShadingChangeSetSize; ++i)
    {
        const int2 samplePos = upscaleClampLoad(basePos, kShadingChangeSampleOffsets[i],
            push.renderSize);
        float sample = loadCurrentLuma(samplePos) * exposure();
        sample = pow(sample, kShadingChangeSamplePow);
        set.samples[i] = max(sample, kUpscalerEpsilon);
    }
    return set;
}

/// vendor `GetPreviousLumaBilinearSamples`：上帧抖动 + 重投影后取 5 邻域上一帧 luma，
/// 乘 `deltaPreExposure * exposure`；重投影出屏时 `isExisting=false`。
UpscalePreviousLumaSamples getPreviousLumaBilinearSamples(float2 uv, float2 motionVector)
{
    UpscalePreviousLumaSamples data;
    data.isExisting = false;
    const float2 previousRenderSize = float2(push.previousFrameRenderSize);
    const float2 uvJittered = uv + push.previousFrameJitterOffset / previousRenderSize;
    const float2 reprojectedUv = uvJittered + motionVector;
    data.isExisting = upscaleIsUvInside(reprojectedUv);
    if (data.isExisting)
    {
        const int2 basePos = int2(floor(reprojectedUv * previousRenderSize));
        for (int i = 0; i < kShadingChangeSetSize; ++i)
        {
            const int2 samplePos = upscaleClampLoad(basePos, kShadingChangeSampleOffsets[i],
                push.previousFrameRenderSize);
            float sample = loadPreviousLuma(samplePos) * push.deltaPreExposure * exposure();
            sample = pow(sample, kShadingChangeSamplePow);
            data.set.samples[i] = max(sample, kUpscalerEpsilon);
        }
    }
    return data;
}

/// vendor `ComputeDiff`：当前/上一帧 luma 集合的最小比例差；无上帧样本时 0。
float computeDiff(float2 uv, float2 motionVector)
{
    float minDiff = 0.0;
    const UpscaleSampleSet currentSamples = getCurrentLumaBilinearSamples(uv);
    const UpscalePreviousLumaSamples previousData = getPreviousLumaBilinearSamples(uv, motionVector);
    if (previousData.isExisting)
        minDiff = computeMinimumDifference(currentSamples, previousData.set);
    return minDiff;
}

/// vendor `SpdLoadSourceImage`：夹到渲染尺寸后算 (diff, sign(diff), 1, 0)。
float4 spdLoadSourceImage(int2 pxPos)
{
    const int2 samplePos = upscaleClampLoad(pxPos, int2(0, 0), push.renderSize);
    const float2 dilatedMotionVector = loadDilatedMotionVector(samplePos);
    const float2 uv = (float2(samplePos) + float2(0.5, 0.5)) / float2(push.renderSize);
    const float scaledAndSignedLumaDiff = computeDiff(uv, dilatedMotionVector);
    float4 outValue = float4(0.0, 0.0, 0.0, 0.0);
    outValue[kShadingDifference] = scaledAndSignedLumaDiff;
    outValue[kShadingSignSum] = (scaledAndSignedLumaDiff != 0.0)
        ? sign(scaledAndSignedLumaDiff) : 0.0;
    outValue[kShadingMip0Indicator] = 1.0;
    return outValue;
}

/// vendor `SpdLoad`：`RWLoadPyramid(tex, 5)`（只读 mip5）。
float4 spdLoad(int2 tex)
{
    return float4(g_spdMip5[tex].xy, 0.0, 0.0);
}

/// vendor `StorePyramid`：index 0..5 各写对应 mip 的 .xy（index>5 不落存储）。
void storePyramid(int2 pix, float2 outValue, uint index)
{
    if (index == 0u)
        g_spdMip0[pix] = outValue;
    else if (index == 1u)
        g_spdMip1[pix] = outValue;
    else if (index == 2u)
        g_spdMip2[pix] = outValue;
    else if (index == 3u)
        g_spdMip3[pix] = outValue;
    else if (index == 4u)
        g_spdMip4[pix] = outValue;
    else if (index == 5u)
        g_spdMip5[pix] = outValue;
}

/// vendor `SpdStore`：`index >= iShadingChangeMipStart` 时写金字塔。
void spdStore(int2 pix, float4 outValue, uint index)
{
    if (index >= uint(kShadingChangeMipStart))
        storePyramid(pix, outValue.xy, index);
}

/// vendor `SpdLoadIntermediate` / `SpdStoreIntermediate`（groupshared 16×16）。
float4 spdLoadIntermediate(uint x, uint y)
{
    return g_spdIntermediate[x][y];
}

void spdStoreIntermediate(uint x, uint y, float4 value)
{
    g_spdIntermediate[x][y] = value;
}

/// vendor `SpdReduceLoadSourceImage`（非 SPD_LINEAR_SAMPLER：2×2 四点采样序一致）。
float4 spdReduceLoadSourceImage(uint2 base)
{
    const float4 v0 = spdLoadSourceImage(int2(base + uint2(0u, 0u)));
    const float4 v1 = spdLoadSourceImage(int2(base + uint2(0u, 1u)));
    const float4 v2 = spdLoadSourceImage(int2(base + uint2(1u, 0u)));
    const float4 v3 = spdLoadSourceImage(int2(base + uint2(1u, 1u)));
    return upscaleSpdReduce4(v0, v1, v2, v3);
}

/// vendor `SpdReduceLoad4`（mip5 回读版）。
float4 spdReduceLoad4(uint2 base)
{
    const float4 v0 = spdLoad(int2(base + uint2(0u, 0u)));
    const float4 v1 = spdLoad(int2(base + uint2(0u, 1u)));
    const float4 v2 = spdLoad(int2(base + uint2(1u, 0u)));
    const float4 v3 = spdLoad(int2(base + uint2(1u, 1u)));
    return upscaleSpdReduce4(v0, v1, v2, v3);
}

/// vendor `SpdDownsampleMips_0_1`（Intrinsics 路径）。
void spdDownsampleMips01(uint x, uint y, uint2 workGroupId, uint localIndex, uint mips)
{
    float4 v[4];
    v[0] = spdReduceLoadSourceImage(uint2(int2(workGroupId * 64u) + int2(x * 2u, y * 2u)));
    spdStore(int2(workGroupId * 32u) + int2(x, y), v[0], 0u);
    v[1] = spdReduceLoadSourceImage(
        uint2(int2(workGroupId * 64u) + int2(x * 2u + 32u, y * 2u)));
    spdStore(int2(workGroupId * 32u) + int2(x + 16u, y), v[1], 0u);
    v[2] = spdReduceLoadSourceImage(
        uint2(int2(workGroupId * 64u) + int2(x * 2u, y * 2u + 32u)));
    spdStore(int2(workGroupId * 32u) + int2(x, y + 16u), v[2], 0u);
    v[3] = spdReduceLoadSourceImage(
        uint2(int2(workGroupId * 64u) + int2(x * 2u + 32u, y * 2u + 32u)));
    spdStore(int2(workGroupId * 32u) + int2(x + 16u, y + 16u), v[3], 0u);
    if (mips <= 1u)
        return;
    v[0] = upscaleSpdReduceQuad(v[0]);
    v[1] = upscaleSpdReduceQuad(v[1]);
    v[2] = upscaleSpdReduceQuad(v[2]);
    v[3] = upscaleSpdReduceQuad(v[3]);
    if ((localIndex % 4u) == 0u)
    {
        spdStore(int2(workGroupId * 16u) + int2(x / 2u, y / 2u), v[0], 1u);
        spdStoreIntermediate(x / 2u, y / 2u, v[0]);
        spdStore(int2(workGroupId * 16u) + int2(x / 2u + 8u, y / 2u), v[1], 1u);
        spdStoreIntermediate(x / 2u + 8u, y / 2u, v[1]);
        spdStore(int2(workGroupId * 16u) + int2(x / 2u, y / 2u + 8u), v[2], 1u);
        spdStoreIntermediate(x / 2u, y / 2u + 8u, v[2]);
        spdStore(int2(workGroupId * 16u) + int2(x / 2u + 8u, y / 2u + 8u), v[3], 1u);
        spdStoreIntermediate(x / 2u + 8u, y / 2u + 8u, v[3]);
    }
}

/// vendor `SpdDownsampleMip_2`。
void spdDownsampleMip2(uint x, uint y, uint2 workGroupId, uint localIndex, uint mip)
{
    float4 v = spdLoadIntermediate(x, y);
    v = upscaleSpdReduceQuad(v);
    if ((localIndex % 4u) == 0u)
    {
        spdStore(int2(workGroupId * 8u) + int2(x / 2u, y / 2u), v, mip);
        spdStoreIntermediate(x + (y / 2u) % 2u, y, v);
    }
}

/// vendor `SpdDownsampleMip_3`。
void spdDownsampleMip3(uint x, uint y, uint2 workGroupId, uint localIndex, uint mip)
{
    if (localIndex < 64u)
    {
        float4 v = spdLoadIntermediate(x * 2u + y % 2u, y * 2u);
        v = upscaleSpdReduceQuad(v);
        if ((localIndex % 4u) == 0u)
        {
            spdStore(int2(workGroupId * 4u) + int2(x / 2u, y / 2u), v, mip);
            spdStoreIntermediate(x * 2u + y / 2u, y * 2u, v);
        }
    }
}

/// vendor `SpdDownsampleMip_4`。
void spdDownsampleMip4(uint x, uint y, uint2 workGroupId, uint localIndex, uint mip)
{
    if (localIndex < 16u)
    {
        float4 v = spdLoadIntermediate(x * 4u + y, y * 4u);
        v = upscaleSpdReduceQuad(v);
        if ((localIndex % 4u) == 0u)
        {
            spdStore(int2(workGroupId * 2u) + int2(x / 2u, y / 2u), v, mip);
            spdStoreIntermediate(x / 2u + y, 0u, v);
        }
    }
}

/// vendor `SpdDownsampleMip_5`。
void spdDownsampleMip5(uint2 workGroupId, uint localIndex, uint mip)
{
    if (localIndex < 4u)
    {
        float4 v = spdLoadIntermediate(localIndex, 0u);
        v = upscaleSpdReduceQuad(v);
        if ((localIndex % 4u) == 0u)
            spdStore(int2(workGroupId), v, mip);
    }
}

/// vendor `SpdDownsampleNextFour`。
void spdDownsampleNextFour(uint x, uint y, uint2 workGroupId, uint localIndex, uint baseMip, uint mips)
{
    if (mips <= baseMip)
        return;
    upscaleSpdWorkgroupBarrier();
    spdDownsampleMip2(x, y, workGroupId, localIndex, baseMip);
    if (mips <= baseMip + 1u)
        return;
    upscaleSpdWorkgroupBarrier();
    spdDownsampleMip3(x, y, workGroupId, localIndex, baseMip + 1u);
    if (mips <= baseMip + 2u)
        return;
    upscaleSpdWorkgroupBarrier();
    spdDownsampleMip4(x, y, workGroupId, localIndex, baseMip + 2u);
    if (mips <= baseMip + 3u)
        return;
    upscaleSpdWorkgroupBarrier();
    spdDownsampleMip5(workGroupId, localIndex, baseMip + 3u);
}

/// vendor `SpdDownsampleMips_6_7`。
void spdDownsampleMips67(uint x, uint y, uint mips)
{
    float4 v0 = spdReduceLoad4(uint2(int2(x * 4u + 0u, y * 4u + 0u)));
    spdStore(int2(x * 2u + 0u, y * 2u + 0u), v0, 6u);
    float4 v1 = spdReduceLoad4(uint2(int2(x * 4u + 2u, y * 4u + 0u)));
    spdStore(int2(x * 2u + 1u, y * 2u + 0u), v1, 6u);
    float4 v2 = spdReduceLoad4(uint2(int2(x * 4u + 0u, y * 4u + 2u)));
    spdStore(int2(x * 2u + 0u, y * 2u + 1u), v2, 6u);
    float4 v3 = spdReduceLoad4(uint2(int2(x * 4u + 2u, y * 4u + 2u)));
    spdStore(int2(x * 2u + 1u, y * 2u + 1u), v3, 6u);
    if (mips <= 7u)
        return;
    const float4 v = upscaleSpdReduce4(v0, v1, v2, v3);
    spdStore(int2(x, y), v, 7u);
    spdStoreIntermediate(x, y, v);
}

/// vendor `SpdExitWorkgroup`（最后完成组认定）。
bool spdExitWorkgroup(uint numWorkGroups, uint localIndex)
{
    if (localIndex == 0u)
    {
        uint oldValue;
        InterlockedAdd(g_spdAtomicCount[uint2(0u, 0u)], 1u, oldValue);
        g_spdCounter = oldValue;
    }
    upscaleSpdWorkgroupBarrier();
    return g_spdCounter != (numWorkGroups - 1u);
}

/// vendor `SpdDownsample`。
void spdDownsample(uint2 workGroupId, uint localIndex, uint mips, uint numWorkGroups)
{
    const uint2 subXy = upscaleSpdRemapForWaveReduction(localIndex % 64u);
    const uint x = subXy.x + 8u * ((localIndex >> 6u) % 2u);
    const uint y = subXy.y + 8u * (localIndex >> 7u);
    spdDownsampleMips01(x, y, workGroupId, localIndex, mips);
    spdDownsampleNextFour(x, y, workGroupId, localIndex, 2u, mips);
    if (mips <= 6u)
        return;
    if (spdExitWorkgroup(numWorkGroups, localIndex))
        return;
    g_spdAtomicCount[uint2(0u, 0u)] = 0u;
    spdDownsampleMips67(x, y, mips);
    spdDownsampleNextFour(x, y, uint2(0u, 0u), localIndex, 8u, mips);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void main(uint3 workGroupId : SV_GroupID, uint localIndex : SV_GroupIndex)
{
    spdDownsample(workGroupId.xy + push.spdWorkGroupOffset, localIndex, push.spdMips,
        push.spdNumWorkGroups);
}
