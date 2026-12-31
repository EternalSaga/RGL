// upscale_luma_pyramid.comp.slang —— 自家上采样 pass 2/8：luma 金字塔 + 自动曝光 frameInfo。
//
// 阶段 3 小步 F：把 vendor `ComputeAutoExposure`（luma_pyramid.h + spd/ffx_spd.h，
// FFX_HALF=0 / 非 LUT / fp32 解析路径）逐函数移植过来；共享纯数学与常量在
// `upscale_common.slang`（ClampLoad / 自动曝光闭式与平滑 / SPD 归约/quad/barrier）。
// 连续纯函数已标 `[Differentiable]`（log luma 夹取、自动曝光平滑/闭式、SPD 均值）；
// 非可微点（全局原子计数/barrier/quad 归约/整数坐标）口径见函数注释与 common 头注。
//
// ## 绑定面（= upscale_tables 的 fp32 非 LUT 表 luma_pyramid：srv 2 + uav 4）
//   0 = g_currentLuma（currentLuma SRV，luma_1/luma_2 相位槽）
//   1 = g_farthestDepth（intermediateFp16x1 别名）
//   2 = g_spdAtomicCount（RW，r32_uint，1×1；globallycoherent）
//   3 = g_frameInfo（RW，rgba32_sfloat，1×1）
//   4 = g_spdMip5（RW，spdMips mip5 视图，rg16_sfloat；globallycoherent）
//   5 = g_farthestDepthMip1（RW，r16_sfloat，半分辨率）
//
// ## 线程组与调度
//   [numthreads(256, 1, 1)]（= vendor luma_pyramid_pass）；入口吃 SV_GroupID /
//   SV_GroupIndex（不是 DispatchThreadID）：每个 256 线程组覆盖 64×64 源 tile，
//   组数 = push.spdWorkGroupOffset 偏置后的 SPD tile 网格（dispatch 组数由
//   upscaleSpdSetup 给，表内已钉）。`spdMips > 6` 时最后一个完成 atomic 计数的组
//   继续算 mip6..11 并在 1×1 级写 frameInfo（vendor `SpdExitWorkgroup` 语义）。
//
// ## 对应 vendor 源点（third_party/fsr/vendor/include/FidelityFX/gpu/）
//   · fsr3upscaler/ffx_fsr3upscaler_luma_pyramid.h：`SpdLoadSourceImage`（log luma /
//     当前 luma / 最远深度米制）、`SpdLoad`（mip5 回读）、`SpdReduce4`、
//     `SpdStore`（farthestDepthMip1 + mip5 + 1×1 frameInfo 自动曝光平滑）
//   · spd/ffx_spd.h：`SpdDownsample*`（非 LDS wave 路径，操作数序逐式一致）
//   · fsr3upscaler/ffx_fsr3upscaler_callbacks_glsl.h：`LoadCurrentLuma` /
//     `LoadFarthestDepth` / `StoreFarthestDepthMip1` / `LoadFrameInfo` /
//     `StoreFrameInfo` / `RWLoadPyramid` / `StorePyramid` / `SPD_*AtomicCounter`
//
// ## 原子/一致性
//   vendor 把 `rw_spd_mip5` / `rw_spd_global_atomic` 标 `coherent`；Slang 用
//   `globallycoherent` 得同一 SPIR-V `OpDecorate Coherent`。跨组可见性语义与 vendor
//   一致（`imageAtomicAdd` Device scope + coherent）。
// ## 固定反向代理（docs/FSR纳入自身_规范.md §3.4）
//   SPD 线程/索引/quad/barrier/原子计数与分支 = stop-grad；log/max/logLuma 折点与
//   自动曝光分支 = 次梯度/所走分支；纹理读视为常数；写入 rg16/r16 存储量化 = STE。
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

[[vk::push_constant]] UpscaleLumaPyramidPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_currentLuma;
[[vk::binding(1, 0)]] Texture2D<float> g_farthestDepth;
[[vk::binding(2, 0)]] globallycoherent RWTexture2D<uint> g_spdAtomicCount;
[[vk::binding(3, 0)]] RWTexture2D<float4> g_frameInfo;
[[vk::binding(4, 0)]] globallycoherent RWTexture2D<float2> g_spdMip5;
[[vk::binding(5, 0)]] RWTexture2D<float> g_farthestDepthMip1;

/// vendor luma_pyramid.h 的 float4 通道索引（LOG_LUMA / LUMA / DEPTH_IN_METERS）。
static const int kLumaLogLuma = 0;
static const int kLumaLuma = 1;
static const int kLumaDepthInMeters = 2;

/// vendor `FFX_GROUPSHARED spdCounter`（最后一个完成组的认定）。
groupshared uint g_spdCounter;
/// vendor `FFX_GROUPSHARED spdIntermediateR/G/B/A[16][16]`（合成 float4 同值）。
groupshared float4 g_spdIntermediate[16][16];

/// vendor `LoadCurrentLuma`（texelFetch .r）。
float loadCurrentLuma(int2 pxPos)
{
    return g_currentLuma.Load(int3(pxPos, 0));
}

/// vendor `LoadFarthestDepth`（texelFetch .x）。
float loadFarthestDepth(int2 pxPos)
{
    return g_farthestDepth.Load(int3(pxPos, 0));
}

/// vendor `SpdLoadSourceImage`：夹到渲染尺寸后打包 (log luma, luma, 最远深度米, 0)。
/// 可微落点：`log` + `max` 是连续函数（`log` 定义域在 luma>0，前向原式不改）。
float4 spdLoadSourceImage(int2 pxPos)
{
    const int2 samplePos = upscaleClampLoad(pxPos, int2(0, 0), push.renderSize);
    const float luma = loadCurrentLuma(samplePos);
    const float logLuma = upscaleLogLumaClamped(luma);
    const float farthestDepthInMeters = loadFarthestDepth(samplePos);
    float4 outValue = float4(0.0, 0.0, 0.0, 0.0);
    outValue[kLumaLogLuma] = logLuma;
    outValue[kLumaLuma] = luma;
    outValue[kLumaDepthInMeters] = farthestDepthInMeters;
    return outValue;
}

/// vendor `SpdLoad`：`RWLoadPyramid(tex, 5)`（只读 mip5，越界读按 imageLoad 语义）。
float4 spdLoad(int2 tex)
{
    return float4(g_spdMip5[tex].xy, 0.0, 0.0);
}

/// vendor `SpdStore`：index=5 写 mip5；index=0 写 farthestDepthMip1；最后一个 mip 的
/// (0,0) 写 frameInfo（自动曝光平滑）。写操作是离散点，保留前向；自动曝光公式可微。
void spdStore(int2 pix, float4 outValue, uint index)
{
    if (index == 5u)
        g_spdMip5[pix] = outValue.xy;
    else if (index == 0u)
        g_farthestDepthMip1[pix] = outValue[kLumaDepthInMeters];

    if (index == push.spdMips - 1u)
    {
        if (all(pix == int2(0, 0)))
        {
            float4 frameInfo = g_frameInfo[int2(0, 0)];
            const float sceneAvgLuma = outValue[kLumaLuma];
            const float prevLogLuma = frameInfo[kFrameInfoLogLuma];
            const float logLuma = upscaleSmoothAutoExposureLogLuma(
                outValue[kLumaLogLuma], prevLogLuma, push.deltaTime);
            frameInfo[kFrameInfoExposure] = upscaleAutoExposureFromLavg(logLuma);
            frameInfo[kFrameInfoLogLuma] = logLuma;
            frameInfo[kFrameInfoSceneAverageLuma] = sceneAvgLuma;
            g_frameInfo[int2(0, 0)] = frameInfo;
        }
    }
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

/// vendor `SpdReduceLoadSourceImage`（非 SPD_LINEAR_SAMPLER：2×2 四点 `(0,0),(0,1),
/// (1,0),(1,1)` 归约，与 vendor 采样序一致）。
float4 spdReduceLoadSourceImage(uint2 base)
{
    const float4 v0 = spdLoadSourceImage(int2(base + uint2(0u, 0u)));
    const float4 v1 = spdLoadSourceImage(int2(base + uint2(0u, 1u)));
    const float4 v2 = spdLoadSourceImage(int2(base + uint2(1u, 0u)));
    const float4 v3 = spdLoadSourceImage(int2(base + uint2(1u, 1u)));
    return upscaleSpdReduce4(v0, v1, v2, v3);
}

/// vendor `SpdReduceLoad4`（mip5 回读版：同样的四采样序）。
float4 spdReduceLoad4(uint2 base)
{
    const float4 v0 = spdLoad(int2(base + uint2(0u, 0u)));
    const float4 v1 = spdLoad(int2(base + uint2(0u, 1u)));
    const float4 v2 = spdLoad(int2(base + uint2(1u, 0u)));
    const float4 v3 = spdLoad(int2(base + uint2(1u, 1u)));
    return upscaleSpdReduce4(v0, v1, v2, v3);
}

/// vendor `SpdDownsampleMips_0_1`（Intrinsics 路径：quad wave 归约 + 16×16 中间量）。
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

/// vendor `SpdDownsampleMip_2`（非 LDS 分支：quad 归约后存中间量）。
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

/// vendor `SpdDownsampleNextFour`（barrier 与 mips 早退判据逐句对齐）。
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

/// vendor `SpdDownsampleMips_6_7`（mip5 回读，16 线程组覆盖 64×64 的 mip5 区）。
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

/// vendor `SpdExitWorkgroup`：组内 0 号线程自增全局计数，屏障后读共享值；只有拿到
/// `numWorkGroups - 1`（最后一个完成组）才返回 false 继续算其余 mip。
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

/// vendor `SpdDownsample`：64×64 tile → mip0/1，再 2..5；最后一个组清计数并算 6..11。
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
