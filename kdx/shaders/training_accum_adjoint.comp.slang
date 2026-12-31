// training_accum_adjoint.comp.slang —— 阶段 3B-2b-2b/3B-2b-2c dev-only 训练图反向段：pass 7
// `upscale_accumulate_sharpen` 的图内 adjoint（K=1；求 `velocityFactor` 直接梯度 +
// 每个 HR 像素对**采样后低分辨率输入** `maskSample`(4 通道) / `lumaSample` 的局部导数，
// 写全分辨率局部梯度图供 `training_accum_lr_adjoint` 做确定性和转置；不建 history 邻接边）。
//
// ## 数学口径（与前向 pass 7 同一份表达式，纯数学复用 upscale_math_accumulate.slang）
//
// 前向（输出分辨率像素 p，`upscale_accumulate_sharpen.comp.slang::accumulateKernel`）：
//   initPassData（UV/速度/重投影/亮度不稳定/最远深度/反应性掩膜 + 量化门）
//   → [bIsExistingSample && !bIsNewSample] 重投影历史采样 4×4 Lanczos2 + 去曝光/YCoCg
//   → updateLockStatus（新锁强度来自上帧 pass 5 的 newLocks；本帧读出后清零）
//   → computeBaseAccumulationWeight(velocityFactor)  ← 唯一显式依赖 velocityFactor
//   → computeUpsampledColorAndWeight（3×3 链头色采样 + kernelBias + Lanczos 权重 +
//     去振铃盒 + finalize）
//   → rectifyHistory → accumulateColorAndWeight → unexposeHistoryColor
//   → 写 internalUpscaledColor（rgba16_sfloat 存储量化 = STE）与 newLocks=0。
//
// 反向（dL/dpass7out = `training_rcas_dinput` 的 RGB 种子 S_p）：
//   dL/d(velocityFactor) = Σ_p S_p · ∂O_p/∂(velocityFactor)
//   dL/d(sampled mask.rgba)_p = S_p · ∂O_p/∂(maskSample_p)   （每 HR 像素，写 dmask_local）
//   dL/d(sampled luma)_p     = S_p · ∂O_p/∂(lumaSample_p)    （每 HR 像素，写 dluma_local）
// pass 7 逐 HR 像素独立（无空间耦合），且 K=1 detach 把历史色/上帧锁/上帧状态当常数：
//   · 历史 `historySample` 取自 `internal_upscaled` 上帧相位（与当前相位相反），读常数；
//   · 不建 history adjoint 边；低分辨率输入邻接由本 pass 写局部图、下一 pass
//     `training_accum_lr_adjoint` 做确定性 gather 转置（本刀不做 pass6 adjoint，dluma 留 2d）。
// 本 shader 逐 HR 像素重放前向链（shell 手写、纯数学调 `upscale_math_accumulate.slang` 的
// `[Differentiable]` 函数），把 `velocityFactor` + 采样后的 `maskSample`(float4) +
// `lumaSample`(float) 作为 `bwd_diff` 的可微输入、seed = S_p（薄包装 `trainingAccumReplay`
// 规避 pin 2026.16 imported 顶层 bwd_diff bug；本处只对本地函数做 bwd_diff）。
//
// ## 与前向的逐点对齐（固定梯度表 docs/FSR纳入自身_规范.md §3.4 pass 7 行）
//
//  · 绑定层（纹理读/整数坐标/floor/谓词/`historySample` 壳/写出存储 STE）逐表达式照
//    `upscale_accumulate_sharpen.comp.slang` 手写；连续数学（kernelBias / Lanczos 权重 /
//    盒 / finalize / rectifyHistory / accumulateColorAndWeight / unexpose）只调
//    `upscale_math_accumulate.slang`，不重抄公式；
//  · 前向 `no_diff(floor)` 在本文件非可微 shell 里退化为普通 `floor`（反向整体不穿过它）；
//  · `computeAccumulationQuantizeGate` / `updateLockStatus` 的 `no_diff(...)` 由共享数学
//    函数保持；
//  · 新锁强度：前向在 `updateLockStatus` 里读 `newLocks`（pass 5 写）后把它清零。该值只进
//    `data.fLock`（输出 alpha 与下帧状态）；`fLockContributionThisFrame` 在加新锁**之前**
//    算出，且 RGB 输出不消费 `fLock` ⟹ RGB 种子下它的梯度/取值都不影响本 adjoint，故此处
//    传 0（与 pass 7 清零后的图资源一致；见 `updateLockStatus` 内顺序）。若未来 loss 消费
//    alpha 或做多帧 TBPTT，再把 newLocks 快照补成图输入。
//  · 历史/上帧状态按 K=1 detach：`historySample` 不接梯度（形状测试 + raw FD 守门）；
//  · 盒方差（其 `sqrt(abs(...))` 在方差 0 导数无界）留在非可微壳层（与 mask/luma 无关）；
//    `rectifyHistory` **移进可微链**（它依赖 luma/reactive/disocclusion/shadingChange/
//    accumulation），其 `pow(reactiveMask,0.5)` 由 `rectifyReactiveFactor` 的安全导数代理覆盖
//    （前向值不变；0 折点 stop-grad 0，x>0 取自然导数，无 NaN）；
//  · `isInitialSample`（mask.a 量化后 ==0 的离散谓词）为壳层常数 stop-grad；`fAccumulation`
//    用共享 `computeAccumulationQuantizeGate(saturate(mask.a))` 保持量化门 stop-grad；
//  · 种子来自 rcas adjoint（其除法定义域奇点处已 `finiteOrZero` 归零，seed 有限）；
//    本 pass 的局部导数出口也过 `finiteOrZero`（只对非有限生效）。
//
// ## 输出（图资源）
//
//  · `g_accumPartial`（`training_accum_partial`）：每 16×16 块一个固定槽位
//    `(gid.x, gid.y)` = 本块 `dL/d(velocityFactor)` 部分和（float4.x；其余写 0）。
//    组内固定树形归约（256→128→…→1），**无浮点原子**；thread 0 写槽位。同时作本 pass 的
//    dispatch sizeFrom 锚（图属附件 = 输出分辨率；每块槽位全量覆写、无 clear）。新增局部图
//    输出不改此槽位的数值（velocity 判据逐位保持）。
//  · `g_dmaskLocal`（`training_accum_dmask_local`，rgba32_sfloat，输出分辨率）：
//    每 HR 像素 `dL/d(sampled mask.rgba)` 4 通道。
//  · `g_dlumaLocal`（`training_accum_dluma_local`，r32_sfloat，输出分辨率）：
//    每 HR 像素 `dL/d(sampled luma)`。
//  · 结果由 `training_dparams_reduce` 固定顺序归约 rcas / accum / reactivity 三块 partial。
//
// ## 绑定面
//
//   0 = g_inputExposure（Texture2D<float>，upscale_default_exposure sampled，0 回落 1.0）
//   1 = g_dilatedReactiveMasks（Texture2D<float4>，rgba8_unorm）
//   2 = g_dilatedMotionVectors（Texture2D<float2>，rg16_sfloat）
//   3 = g_historyInternal（Texture2D<float4>，internal_upscaled 上帧相位）
//   4 = g_farthestDepthMip1（Texture2D<float>，r16_sfloat）
//   5 = g_lumaInstability（Texture2D<float>，intermediate_fp16x1）
//   6 = g_inputColor（Texture2D<float4>，链头色输入，从图事实解析，不硬编码名）
//   7 = g_dseed（Texture2D<float4>，training_rcas_dinput，仅读 RGB 种子）
//   8 = g_accumPartial（RWTexture2D<float4>，training_accum_partial，storageImageWrite）
//   9 = g_linearClampSampler（SamplerState，与 pass7 同款线性 clamp）
//  10 = g_trainableParams（StructuredBuffer<UpscaleTrainableParams>，upscale_param_buffer）
//  11 = g_dmaskLocal（RWTexture2D<float4>，training_accum_dmask_local，storageImageWrite）
//  12 = g_dlumaLocal（RWTexture2D<float>，training_accum_dluma_local，storageImageWrite）
// 线程组 16×16×1；dispatch = imageExtent（training_accum_partial 输出分辨率）。
//
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// Shell expressions derive from FidelityFX SDK v1.1.4 (commit c6efa6b) FSR3-upscaler
// (`ffx_fsr3upscaler_accumulate.h` / `upsample.h` / `reproject.h` / `sample.h`), ported to
// fp32 analytic Slang.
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
import upscale_math_accumulate;

/// 前向 pass 7 push 的子集（字段名/类型与前向同名同序语义，节点体从
/// `UpscaleFrameParityState::constants` 单源填；不抄第二份常量）。
struct TrainingAccumAdjointPush
{
    uint width;
    uint height;
    int2 renderSize;
    int2 upscaleSize;
    int2 previousFrameUpscaleSize;
    int2 maxRenderSize;
    float2 jitterOffset;
    float2 downscaleFactor;
    float deltaPreExposure;
    float frameIndex;
    float jitterPhaseCount;
};

[[vk::push_constant]] TrainingAccumAdjointPush push;

[[vk::binding(0, 0)]] Texture2D<float> g_inputExposure;
[[vk::binding(1, 0)]] Texture2D<float4> g_dilatedReactiveMasks;
[[vk::binding(2, 0)]] Texture2D<float2> g_dilatedMotionVectors;
[[vk::binding(3, 0)]] Texture2D<float4> g_historyInternal;
[[vk::binding(4, 0)]] Texture2D<float> g_farthestDepthMip1;
[[vk::binding(5, 0)]] Texture2D<float> g_lumaInstability;
[[vk::binding(6, 0)]] Texture2D<float4> g_inputColor;
[[vk::binding(7, 0)]] Texture2D<float4> g_dseed;
[[vk::binding(8, 0)]] RWTexture2D<float4> g_accumPartial;
[[vk::binding(9, 0)]] SamplerState g_linearClampSampler;
[[vk::binding(10, 0)]] StructuredBuffer<UpscaleTrainableParams> g_trainableParams;
[[vk::binding(11, 0)]] RWTexture2D<float4> g_dmaskLocal;
[[vk::binding(12, 0)]] RWTexture2D<float> g_dlumaLocal;

/// 非有限局部导数归零（只对 non-finite 生效；正常像素不变，防 NaN 进低分辨率邻接图）。
float finiteOrZero(float v)
{
    return (isnan(v) || isinf(v)) ? 0.0 : v;
}

float4 finiteOrZero(float4 v)
{
    return float4(finiteOrZero(v.x), finiteOrZero(v.y), finiteOrZero(v.z),
        finiteOrZero(v.w));
}

// ── 绑定层 shell（逐表达式照前向 pass 7 的同类函数；无 vf 依赖）────────────────────────

/// 与前向 `Exposure` 同式（1×1 曝光纹理 .x；0 回落 1.0）。
float exposure()
{
    float value = g_inputExposure.Load(int3(0, 0, 0));
    if (value == 0.0)
        value = 1.0;
    return value;
}

/// 与前向 `LoadDilatedMotionVector` 同式。
float2 loadDilatedMotionVector(int2 pxPos)
{
    return g_dilatedMotionVectors.Load(int3(pxPos, 0)).xy;
}

/// 与前向 `SampleDilatedReactiveMasks` 同式。
float4 sampleDilatedReactiveMasks(float2 uv)
{
    return g_dilatedReactiveMasks.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// 与前向 `SampleFarthestDepthMip1` 同式。
float sampleFarthestDepthMip1(float2 uv)
{
    return g_farthestDepthMip1.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// 与前向 `SampleLumaInstability` 同式。
float sampleLumaInstability(float2 uv)
{
    return g_lumaInstability.SampleLevel(g_linearClampSampler, uv, 0.0);
}

/// 与前向 `LoadInputColor` 同式（链头色 texelFetch .rgb）。
float3 loadInputColor(int2 pxPos)
{
    return g_inputColor.Load(int3(pxPos, 0)).rgb;
}

/// 与前向 `LoadHistory` 同式（上帧 internal_upscaled 相位，4 通道）。
float4 loadHistory(int2 pxPos)
{
    return g_historyInternal.Load(int3(pxPos, 0));
}

/// 与前向 `GetMotionVector` 同式（低分辨率速度场 texelFetch，整数字素坐标）。
float2 getMotionVector(int2 pxHrPos, float2 fHrUv)
{
    const int2 mvPos = int2(fHrUv * float2(push.renderSize));
    return loadDilatedMotionVector(mvPos);
}

/// 与前向 `LoadPreparedColor` 同式（max(0) → 曝光 → YCoCg；数学来自共享叶子）。
float3 loadPreparedColor(int2 samplePos)
{
    return upscalePrepareColor(loadInputColor(samplePos), exposure());
}

/// 与前向 `ClampCoord` 同式（4×4 历史采样邻域夹到 `[1, size-2]`）。
int2 clampCoord(int2 pxSample, int2 pxOffset, int2 textureSize)
{
    int2 result = pxSample + pxOffset;
    result.x = max(1, min(result.x, textureSize.x - 2));
    result.y = max(1, min(result.y, textureSize.y - 2));
    return result;
}

/// 与前向 `historySample` 同式（4×4 双三次 Lanczos2 + 4 内点 deringing）。
/// 非可微 shell：历史纹理读视为常数（K=1 detach），`floor` 只是整数坐标拆解。
float4 historySample(float2 uv, int2 textureSize)
{
    float2 pxSample = (uv * float2(textureSize)) - float2(0.5, 0.5);
    const float2 pxFrac = frac(pxSample);
    pxSample.x = max(0.0, min(float(textureSize.x - 1), pxSample.x));
    pxSample.y = max(0.0, min(float(textureSize.y - 1), pxSample.y));
    const int2 px = int2(floor(pxSample));

    const float4 c00 = loadHistory(clampCoord(px, int2(-1, -1), textureSize));
    const float4 c10 = loadHistory(clampCoord(px, int2(0, -1), textureSize));
    const float4 c20 = loadHistory(clampCoord(px, int2(1, -1), textureSize));
    const float4 c30 = loadHistory(clampCoord(px, int2(2, -1), textureSize));
    const float4 c01 = loadHistory(clampCoord(px, int2(-1, 0), textureSize));
    const float4 c11 = loadHistory(clampCoord(px, int2(0, 0), textureSize));
    const float4 c21 = loadHistory(clampCoord(px, int2(1, 0), textureSize));
    const float4 c31 = loadHistory(clampCoord(px, int2(2, 0), textureSize));
    const float4 c02 = loadHistory(clampCoord(px, int2(-1, 1), textureSize));
    const float4 c12 = loadHistory(clampCoord(px, int2(0, 1), textureSize));
    const float4 c22 = loadHistory(clampCoord(px, int2(1, 1), textureSize));
    const float4 c32 = loadHistory(clampCoord(px, int2(2, 1), textureSize));
    const float4 c03 = loadHistory(clampCoord(px, int2(-1, 2), textureSize));
    const float4 c13 = loadHistory(clampCoord(px, int2(0, 2), textureSize));
    const float4 c23 = loadHistory(clampCoord(px, int2(1, 2), textureSize));
    const float4 c33 = loadHistory(clampCoord(px, int2(2, 2), textureSize));

    const float4 colorX0 = lanczos2Resample(c00, c10, c20, c30, pxFrac.x);
    const float4 colorX1 = lanczos2Resample(c01, c11, c21, c31, pxFrac.x);
    const float4 colorX2 = lanczos2Resample(c02, c12, c22, c32, pxFrac.x);
    const float4 colorX3 = lanczos2Resample(c03, c13, c23, c33, pxFrac.x);
    float4 colorXY = lanczos2Resample(colorX0, colorX1, colorX2, colorX3, pxFrac.y);

    // Deringing：4 个内点（c11/c21/c12/c22）逐分量 min/max 夹取（顺序同前向）。
    const float4 d0 = c11;
    float4 deringMin = d0;
    float4 deringMax = d0;
    deringMin = min(deringMin, c21);
    deringMax = max(deringMax, c21);
    deringMin = min(deringMin, c12);
    deringMax = max(deringMax, c12);
    deringMin = min(deringMin, c22);
    deringMax = max(deringMax, c22);
    colorXY = clamp(colorXY, deringMin, deringMax);
    return colorXY;
}

/// 与前向 `ReprojectHistoryColor` 同式：历史采样 → 去曝光/曝光/YCoCg（纯段共享数学）。
void reprojectHistoryColor(AccumulatePassParams params, inout AccumulatePassData data)
{
    const float4 reprojectedHistory
        = historySample(params.fReprojectedHrUv, push.previousFrameUpscaleSize);
    applyReprojectedHistoryColor(reprojectedHistory, push.deltaPreExposure, exposure(), data);
}

/// 与前向 `InitPassData` 同式的 UV 计算（单源：mask 用抖动后 ClampUv，luma 用未抖动
/// ClampUv；壳层采样与可微 tail 的 params UV 都吃这一份，防两套坐标漂移）。
void computePass7Uvs(int2 pxHrPos, out float2 hrUv, out float2 lrUvJittered,
    out float2 maskUv, out float2 lumaUv)
{
    hrUv = computeHrUv(float2(pxHrPos), float2(push.upscaleSize));
    lrUvJittered = computeLrUvJittered(hrUv, push.jitterOffset, float2(push.renderSize));
    maskUv = upscaleClampUv(lrUvJittered, push.renderSize, push.maxRenderSize);
    lumaUv = upscaleClampUv(hrUv, push.renderSize, push.maxRenderSize);
}

/// 与前向 `InitPassData` 同式的**常数侧**（UV/速度/重投影/最远深度）；mask/luma 依赖字段
/// 由可微尾从采样值派生（本壳层置 0 常数，不在这里采样）。
void initPassData(int2 pxHrPos, out AccumulatePassParams params, out AccumulatePassData data)
{
    params.iPxHrPos = pxHrPos;
    float2 hrUv, lrUvJittered, maskUv, lumaUv;
    computePass7Uvs(pxHrPos, hrUv, lrUvJittered, maskUv, lumaUv);
    params.fHrUv = hrUv;
    params.fLrUvJittered = lrUvJittered;
    params.fLrUv_HwSampler = maskUv;

    params.fMotionVector = getMotionVector(pxHrPos, hrUv);
    params.f4KVelocity = upscaleGet4KVelocity(params.fMotionVector);

    params.fReprojectedHrUv = computeReprojectedHrUv(params.fHrUv, params.fMotionVector);
    params.bIsExistingSample = upscaleIsUvInside(params.fReprojectedHrUv);

    const float2 farthestDepthUv = upscaleClampUv(params.fLrUvJittered,
        push.renderSize / 2, push.maxRenderSize / 2);
    params.fFarthestDepthInMeters = sampleFarthestDepthMip1(farthestDepthUv);
    params.bIsNewSample = (params.bIsExistingSample == false || 0.0 == push.frameIndex);

    // mask.rgba / luma 由 `trainingAccumReplay` 从可微输入派生（前向值来自同 UV 的采样壳）。
    params.fReactiveMask = 0.0;
    params.fDisocclusion = 0.0;
    params.fShadingChange = 0.0;
    params.fAccumulation = 0.0;
    params.fLumaInstabilityFactor = 0.0;

    data.clippingBox = UpscaleRectificationBox(
        float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0),
        float3(0.0, 0.0, 0.0), 0.0);
    data.fUpsampledColor = float3(0.0, 0.0, 0.0);
    data.fHistoryColor = float3(0.0, 0.0, 0.0);
    data.fHistoryWeight = 1.0;
    data.fUpsampledWeight = 0.0;
    data.fLock = 0.0;
    data.fLockContributionThisFrame = 0.0;
}

/// 前向链的非可微常数侧（纹理/坐标/谓词/历史采样/去振铃盒），供本地 `[Differentiable]`
/// 薄包装取数；全部值与 `velocityFactor` 无关（K=1 detach）。
struct TrainingAccumReplayInputs
{
    AccumulatePassParams params;
    AccumulatePassData data;
    float3 sampleColors[9];
    float2 sampleOffsets[9];
    float sampleOnScreen[9];
    bool isInitialSample;
};

/// 重建前向 pass 7 至 `computeBaseAccumulationWeight` 之前的全部常数输入（含 3×3 上采样
/// 样本、盒与历史/锁贡献），逐表达式照 `computeUpsampledColorAndWeight` 的 shell。
TrainingAccumReplayInputs buildReplayInputs(int2 pxHrPos, bool isInitialSample)
{
    TrainingAccumReplayInputs r;
    initPassData(pxHrPos, r.params, r.data);

    if (r.params.bIsExistingSample && !r.params.bIsNewSample)
        reprojectHistoryColor(r.params, r.data);

    const float2 dstOutputPos = float2(r.params.iPxHrPos) + float2(0.5, 0.5);
    const float2 srcOutputPos = dstOutputPos * push.downscaleFactor;
    const int2 srcInputPos = int2(floor(srcOutputPos));
    const float2 srcUnjitteredPos
        = (float2(srcInputPos) + float2(0.5, 0.5)) - push.jitterOffset;
    const float2 baseSampleOffset = srcUnjitteredPos - srcOutputPos;

    int2 offsetTL;
    offsetTL.x = (srcUnjitteredPos.x > srcOutputPos.x) ? -2 : -1;
    offsetTL.y = (srcUnjitteredPos.y > srcOutputPos.y) ? -2 : -1;

    const bool flipRow = srcUnjitteredPos.y > srcOutputPos.y;
    const bool flipCol = srcUnjitteredPos.x > srcOutputPos.x;
    const float2 offsetTLf = float2(offsetTL);
    r.isInitialSample = isInitialSample;

    float3 samples[9];
    int sampleIndex = 0;
    [MaxIters(3)]
    for (int row = 0; row < 3; ++row)
    {
        [MaxIters(3)]
        for (int col = 0; col < 3; ++col)
        {
            const int2 sampleColRow
                = int2(flipCol ? (3 - col) : col, flipRow ? (3 - row) : row);
            const int2 srcSamplePos = srcInputPos + offsetTL + sampleColRow;
            const int2 sampleCoord
                = upscaleClampLoad(srcSamplePos, int2(0, 0), push.renderSize);
            samples[sampleIndex] = loadPreparedColor(sampleCoord);
            ++sampleIndex;
        }
    }
    if (isInitialSample)
    {
        for (int i = 0; i < 9; ++i)
            samples[i] = normalizeInitialUpsampleSample(samples[i]);
    }

    sampleIndex = 0;
    [MaxIters(3)]
    for (int row = 0; row < 3; ++row)
    {
        [MaxIters(3)]
        for (int col = 0; col < 3; ++col)
        {
            const int2 sampleColRow
                = int2(flipCol ? (3 - col) : col, flipRow ? (3 - row) : row);
            const float2 offset = offsetTLf + float2(sampleColRow);
            const float2 srcSampleOffset = baseSampleOffset + offset;

            const int2 srcSamplePos = srcInputPos + offsetTL + sampleColRow;
            const float onScreenFactor
                = float(upscaleIsOnScreen(srcSamplePos, push.renderSize));

            r.sampleColors[sampleIndex] = samples[sampleIndex];
            r.sampleOffsets[sampleIndex] = srcSampleOffset;
            r.sampleOnScreen[sampleIndex] = onScreenFactor;

            {
                const bool initialSample = (row == 0) && (col == 0);
                r.data.clippingBox = upscaleRectificationBoxAddSample(initialSample,
                    r.data.clippingBox, samples[sampleIndex],
                    computeUpsampledBoxSampleWeight(srcSampleOffset, onScreenFactor));
            }
            ++sampleIndex;
        }
    }
    // 常数侧收尾（与 mask/luma 无关）：盒方差（方差 0 处 sqrt 导数无界 → 留在非可微壳层）。
    // rectifyHistory 移进可微链（它依赖 mask/luma）；updateLockStatus 同样依赖 mask，移进可微链。
    r.data.clippingBox = upscaleRectificationBoxComputeVarianceBoxData(r.data.clippingBox);
    return r;
}

/// 前向链的 `[Differentiable]` 薄包装（pin 2026.16 约束：bwd_diff 目标住本入口单元，
/// 共享数学只经间接调用）。可微输入 = `velocityFactor` + 采样后的 `maskSample`(4 通道) +
/// `lumaSample`；`isInitialSampleFlag`（mask.a 量化后 ==0 的离散谓词）与其余常数由壳层给
/// （stop-grad）。输出 = pass 7 写回的 `unexposeHistoryColor(data.fHistoryColor)`（RGB；
/// 与存储 STE 同义）。
[Differentiable]
float3 trainingAccumReplay(int2 pxHrPos, int isInitialSampleFlag, float velocityFactor,
    float4 maskSample, float lumaSample)
{
    const bool isInitialSample = (isInitialSampleFlag != 0);
    TrainingAccumReplayInputs r = buildReplayInputs(pxHrPos, isInitialSample);
    // 逐字段构造可微局部变量（不从非可微 `r` 整体拷贝结构体：实测整体拷贝让
    // bwd_diff 的 Differential 未初始化 ⟹ 梯度 NaN；逐字段常量赋值 = 零导数初值）。
    AccumulatePassParams params;
    params.iPxHrPos = r.params.iPxHrPos;
    params.fHrUv = r.params.fHrUv;
    params.fLrUvJittered = r.params.fLrUvJittered;
    params.fLrUv_HwSampler = r.params.fLrUv_HwSampler;
    params.fMotionVector = r.params.fMotionVector;
    params.fReprojectedHrUv = r.params.fReprojectedHrUv;
    params.f4KVelocity = r.params.f4KVelocity;
    params.fDisocclusion = saturate(maskSample[kDisocclusionChannel]);
    params.fReactiveMask = saturate(maskSample[kReactiveChannel]);
    params.fShadingChange = saturate(maskSample[kScShadingChangeChannel]);
    params.fAccumulation
        = computeAccumulationQuantizeGate(saturate(maskSample[kAccumulationChannel]));
    params.fLumaInstabilityFactor = lumaSample;
    params.fFarthestDepthInMeters = r.params.fFarthestDepthInMeters;
    params.bIsExistingSample = r.params.bIsExistingSample;
    params.bIsNewSample = r.params.bIsNewSample;

    AccumulatePassData data;
    data.clippingBox.boxCenter = r.data.clippingBox.boxCenter;
    data.clippingBox.boxVec = r.data.clippingBox.boxVec;
    data.clippingBox.aabbMin = r.data.clippingBox.aabbMin;
    data.clippingBox.aabbMax = r.data.clippingBox.aabbMax;
    data.clippingBox.fBoxCenterWeight = r.data.clippingBox.fBoxCenterWeight;
    data.fUpsampledColor = r.data.fUpsampledColor;
    data.fUpsampledWeight = r.data.fUpsampledWeight;
    data.fHistoryColor = r.data.fHistoryColor;
    data.fHistoryWeight = r.data.fHistoryWeight;
    data.fLock = r.data.fLock;
    data.fLockContributionThisFrame = r.data.fLockContributionThisFrame;

    // 新锁强度不影响 RGB / fLockContributionThisFrame（见文件头固定梯度表说明）。
    updateLockStatus(params, data, 0.0, push.jitterPhaseCount);
    computeBaseAccumulationWeight(params, velocityFactor, data);
    const float kernelBias = computeKernelBias(push.downscaleFactor.x, params, data);

    [MaxIters(9)]
    for (int i = 0; i < 9; ++i)
    {
        accumulateUpsampledSample(r.sampleColors[i], r.sampleOffsets[i], kernelBias,
            r.sampleOnScreen[i], isInitialSample, data);
    }

    finalizeUpsampledColorAndWeightAfterBox(isInitialSample, data);
    rectifyHistory(params, data);
    accumulateColorAndWeight(params, data);
    return unexposeHistoryColor(data.fHistoryColor, exposure());
}

groupshared float s_accumGrad[256];

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint3 dtid : SV_DispatchThreadID)
{
    const uint groupIndex = tid.y * 16u + tid.x;
    float grad = 0.0;
    if (dtid.x < push.width && dtid.y < push.height)
    {
        const int2 q = int2(dtid.xy);
        const float velocityFactor = g_trainableParams[0].velocityFactor;
        // 壳层按前向同 UV/纹理采样 mask.rgba 与 luma（值送进可微输入；UV 单源 computePass7Uvs）。
        float2 hrUv, lrUvJittered, maskUv, lumaUv;
        computePass7Uvs(q, hrUv, lrUvJittered, maskUv, lumaUv);
        const float4 maskSample = sampleDilatedReactiveMasks(maskUv);
        const float lumaSample = sampleLumaInstability(lumaUv);
        // isInitialSample = 量化门后的 mask.a == 0（离散谓词，壳层常数 stop-grad）。
        const float gatedAccum = computeAccumulationQuantizeGate(saturate(maskSample.w));
        const bool isInitialSample = (gatedAccum == 0.0);
        // 种子只读 RGB（与 rcas adjoint 输出口径一致；alpha 无消费者）。
        const float3 seed = g_dseed.Load(int3(q, 0)).rgb;
        DifferentialPair<float> dVf = diffPair(velocityFactor, 0.0);
        DifferentialPair<float4> dMask
            = diffPair(maskSample, float4(0.0, 0.0, 0.0, 0.0));
        DifferentialPair<float> dLuma = diffPair(lumaSample, 0.0);
        bwd_diff(trainingAccumReplay)(q, isInitialSample ? 1 : 0, dVf, dMask, dLuma, seed);
        grad = finiteOrZero(dVf.d);
        g_dmaskLocal[q] = finiteOrZero(dMask.d);
        g_dlumaLocal[q] = finiteOrZero(dLuma.d);
    }
    // 16×16 块固定槽位部分和（groupshared 固定树形归约；无浮点原子）。
    s_accumGrad[groupIndex] = grad;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
            s_accumGrad[groupIndex] += s_accumGrad[groupIndex + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    if (groupIndex == 0u)
        g_accumPartial[uint2(gid.x, gid.y)] = float4(s_accumGrad[0], 0.0, 0.0, 0.0);
}
