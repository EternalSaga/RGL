// upscale_common.slang —— 自家上采样（阶段 3 `upscale.fsr_own`）的**共享数学与算法常量**
// （零 binding 叶子模块；8 个 pass 共用）。
//
// This file is part of the Knodax upscaler contract. The math and constants below are
// derived from FidelityFX SDK v1.1.4 (commit c6efa6b) FSR3-upscaler GPU reference
// (ffx_fsr3upscaler_common.h / ffx_fsr3upscaler_prepare_inputs.h /
// ffx_fsr3upscaler_luma_pyramid.h / ffx_fsr3upscaler_shading_change_pyramid.h /
// ffx_fsr3upscaler_sample.h / ffx_fsr3upscaler_upsample.h / ffx_fsr3upscaler_reproject.h /
// ffx_fsr1.h / spd/ffx_spd.h and the ffx_core_* helpers they call), ported to fp32
// analytic Slang for the own implementation.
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
//
// ## 为什么单独一份叶子模块（判据 = 输入输出类型，不是文件余量）
//
// 这里只放**不声明绑定、不吃 push 结构**的纯数学与算法常量：输入是标量/向量，输出是
// 标量/向量/布尔。逐 pass 的 kernel 只负责数组合成与资源读写（读什么、写到哪），
// 数学只在这里拼写一次。这样下一批 pass（重投影/反应性/亮度不稳定/累积）复用同一份
// 公式，不会出现「两个 pass 各写一份 RGBToLuma」的双源。
//
// ## 数值口径（fp32 解析，当前 permutation）
//
//  · 当前排列 = HDR 开、低分辨率速度场、无 jitter cancellation、标准（非 inverted/非
//    infinite）深度、非 LUT、fp32（2026-12-30 用户裁决：阶段 3 自家实现用 fp32 + 解析
//    闭式，面向训练可微友好；逐 pass 对拍基准 = `build/fsr_oracle_fp32`）。
//  · 常量全部在此具名（不散进各 pass 的表达式）：值逐位对齐 vendor 的 `FSR3UPSCALER_*`
//    与 common.h 常量；其中 `kUpscalerFp16Max` 是 vendor 的 fp16 上限钳位（不是 fp16
//    存储）×，仍按 vendor 原式保留。
//  · 表达式的**运算顺序**与 vendor 源逐式对齐（父运算/操作数序不改）：A1 逐位对拍的
//    判据就是同表达式同顺序（`imgqa fsr-oracle` 的 A1 档）。
//
// ## 可微标注与 non-diff 口径（阶段 3 小步 I）
//
//  · 连续纯函数已标 `[Differentiable]`，前向表达式逐位保持不变（不换光滑代理）：
//    `upscaleRgbToLuma`、`upscaleRgbToPerceivedLuma`、
//    `upscaleReconstructedDepthMvPxThreshold`、`upscaleGetViewSpaceDepth` /
//    `upscaleGetViewSpaceDepthInMeters`、`upscaleGet4KVelocity`、`upscaleMinDividedByMax`
//    （2/3 参）、`upscaleAutoExposureFromLavg`、`upscaleLogLumaClamped`、
//    `upscaleSmoothAutoExposureLogLuma`、`upscaleSpdReduce4`、`upscaleClampUv`、
//    `upscaleBilinearWeights` / `upscaleBilinearWeightsFromFrac`、
//    `upscaleRgbToYCoCg` / `upscaleYCoCgToRgb`、`upscaleTonemap` /
//    `upscaleInverseTonemap`、`upscaleLanczos2NoClamp` / `upscaleLanczos2`、
//    `upscaleLanczos2ApproxSqNoClamp` / `upscaleLanczos2ApproxSq`、
//    `upscaleGetUpsampleLanczosWeight`、`upscaleRectificationBoxAddInitialSample` /
//    `upscaleRectificationBoxAddSample` / `upscaleRectificationBoxComputeVarianceBoxData`
//    （`UpscaleRectificationBox : IDifferentiable`）。
//  · 非可微点处理口径（前向原式保留 ⟹ stop-gradient / 分段常数 / 离散谓词；逐处注释）：
//    - `upscaleIsOnScreen` / `upscaleIsUvInside` / `upscaleClampLoad` /
//      `upscaleShadingChangeRenderSize` / `upscaleShadingChangeMaxRenderSize` /
//      `upscaleComputeHrPosFromLrPos` / `upscaleSpdRemapForWaveReduction` /
//      `upscaleRemapForQuad`：整数坐标与布尔谓词，调用点不进入可导链（或包 `no_diff`）。
//    - `upscaleGetBilinearSamplingData`：`floor` 基点/整数 offsets 非可微；权重由
//      `[Differentiable] upscaleBilinearWeightsFromFrac` 提供（同一公式单源）。
//    - `upscaleSpdReduceQuad` / `upscaleSpdWorkgroupBarrier`：wave intrinsic / 同步，
//      无梯度（SPD 归约的均值运算由 `upscaleSpdReduce4` 承载）。
//    - `upscaleApproximateReciprocalMedium`：位技巧近似倒数，非连续；保留前向。可微链上
//      的 rcas 两处改用 `upscale_math_rcas.slang::upscaleApproxReciprocalDeriv`（前向逐位
//      同值；反向 = 实际近似倒数函数的中心差分导数载体）；其它非可微调用点包 `no_diff(...)`。
//    - `upscaleGet4KVelocity` 的 `length` 0 点、各 `max/min/clamp/saturate` 折点、
//      `upscaleMinDividedByMax` 零分母分支、`upscaleLanczos2*` 的 `|x|=eps/2` 折点、
//      自动曝光平滑的 `prevLogLuma < 1e4` 分支：保留前向控制流/原式，Slang 按所走
//      分支求导（折点处次梯度按内置 `max/min` 定义，不另换光滑代理）。
//  · 反向固定代理总表（8 pass 逐点：位置/前向保持/代理/参数必经）→
//    `docs/FSR纳入自身_规范.md` §3.4。本文件的折点一律内置次梯度/所走分支，
//    位技巧近似一律 `no_diff` stop-grad，纹理/存储量化一律 STE（前向量化、反向恒等）。

/// 标量/向量公共常量（vendor ffx_fsr3upscaler_common.h 的 FSR3UPSCALER_FP16_*）。
static const float kUpscalerFp16Min = 6.10e-05;
static const float kUpscalerFp16Max = 65504.0;
static const float kUpscalerEpsilon = kUpscalerFp16Min;
/// vendor `FSR3UPSCALER_FP32_MIN`（明暗变化金字塔的最小可判阈值）。
static const float kUpscalerFp32Min = 1.175494351e-38;
/// vendor `FSR3UPSCALER_FP32_MAX`（薄特征置信度 lumaMin / 不相似亮度初值哨兵）。
static const float kUpscalerFp32Max = 3.402823466e+38;
/// `fReconstructedDepthBilinearWeightThreshold = EPSILON * 10`（vendor common.h）。
static const float kReconstructedDepthBilinearWeightThreshold = kUpscalerEpsilon * 10.0;
/// vendor `resetAutoExposureAverageSmoothing`（luma 金字塔自动曝光平滑复位门限）。
static const float kResetAutoExposureAverageSmoothing = 1e4;
/// vendor `ComputeAutoExposureFromLavg` 常量（S/K/q/78）。
static const float kAutoExposureIsoSpeed = 100.0;
static const float kAutoExposureConstantK = 12.5;
static const float kAutoExposureQ = 0.65;
static const float kAutoExposureLmaxNumerator = 78.0;
/// vendor `frameInfo` 通道序（FRAME_INFO_EXPOSURE / LOG_LUMA / SCENE_AVERAGE_LUMA）。
static const int kFrameInfoExposure = 0;
static const int kFrameInfoLogLuma = 1;
static const int kFrameInfoSceneAverageLuma = 2;
/// vendor 明暗变化金字塔常量（common.h 的 SHADING_CHANGE_* / fShadingChangeSamplePow）。
static const int kShadingChangeSetSize = 5;
static const float kShadingChangeSamplePow = 1.0 / 1.0;
static const int kShadingChangeMipStart = 0;
/// vendor shading_change.h `s_MipLevelsToUse`（明暗变化聚合采样 mip 0..2）。
static const int kShadingChangeMipLevelsToUse = 3;
/// vendor common.h 反应性掩膜四通道序（REACTIVE / DISOCCLUSION / SHADING_CHANGE / ACCUMULAION）。
static const int kReactiveChannel = 0;
static const int kDisocclusionChannel = 1;
static const int kScShadingChangeChannel = 2;
static const int kAccumulationChannel = 3;
/// vendor prepare_reactivity.h `Ksep` 与薄特征/累积量判据常量。
static const float kDisocclusionDepthSeparationKsep = 1.37e-05;
static const float kThinFeatureLumaSimilarityThreshold = 0.9;
static const float kThinFeatureLockMinStrength = 1.0 / 100.0;
static const float kAccumulationQuantizeScale = 100.0;
static const float kMotionDivergenceVelocitySaturation = 10.0;
static const float kLumaInstabilityVelocitySaturation = 20.0;
static const float kLumaInstabilityAccumulationThreshold = 0.9;
/// vendor `Get4KVelocity` 的 4K 分辨率尺度。
static const float2 kMotionVectorTo4KScale = float2(3840.0, 2160.0);
/// vendor `RGBToLuma` 的 Rec.709 线性亮度权重（顺序 r,g,b）。
static const float3 kRgbToLumaWeights = float3(0.2126, 0.7152, 0.0722);
/// vendor `ReconstructedDepthMvPxThreshold` 的端点与米制深度标尺。
static const float kReconstructedDepthMvMinPx = 0.25;
static const float kReconstructedDepthMvMaxPx = 0.75;
static const float kReconstructedDepthMvDepthScaleMeters = 100.0;

/// vendor `RGBToLuma`：线性 RGB → 线性亮度（Rec.709 权重，表达式与操作数序不变）。
/// 可微落点：无分支线性式，直接 `[Differentiable]`。
[Differentiable]
float upscaleRgbToLuma(float3 linearRgb)
{
    return dot(linearRgb, kRgbToLumaWeights);
}

/// vendor `RGBToPerceivedLuma`：线性 RGB → 感知亮度（CIE Lab 式 L* / 100）。
/// 可微落点：分段点在 `216/24389`；两段都是平滑初等函数（线性 / pow）。
[Differentiable]
float upscaleRgbToPerceivedLuma(float3 linearRgb)
{
    const float luminance = upscaleRgbToLuma(linearRgb);
    float perceived = 0.0;
    if (luminance <= 216.0 / 24389.0)
        perceived = luminance * (24389.0 / 27.0);
    else
        perceived = pow(luminance, 1.0 / 3.0) * 116.0 - 16.0;
    return perceived * 0.01;
}

/// vendor `ReconstructedDepthMvPxThreshold`：按最近深度（米）在 [0.25,0.75] 像素间插值。
/// 可微落点：`lerp(0.25,0.75,saturate(x/100))` 直接 `[Differentiable]`。
[Differentiable]
float upscaleReconstructedDepthMvPxThreshold(float nearestDepthInMeters)
{
    return lerp(kReconstructedDepthMvMinPx, kReconstructedDepthMvMaxPx,
        saturate(nearestDepthInMeters / kReconstructedDepthMvDepthScaleMeters));
}

/// vendor `Get4KVelocity`：运动向量换算到 4K 像素速率（长度）。
/// 可微落点：`length` 在 0 点不可导（前向保留；梯度侧按 0 点处理规则另行标注）。
[Differentiable]
float upscaleGet4KVelocity(float2 motionVector)
{
    return length(motionVector * kMotionVectorTo4KScale);
}

/// vendor `IsOnScreen`：无符号分量比较（与 vendor `lessThan(uint2,uint2)` 同序）。
/// 非平滑点：离散谓词，保留前向。
bool upscaleIsOnScreen(int2 pos, int2 size)
{
    return all(asuint(pos) < asuint(size));
}

/// vendor `GetViewSpaceDepth`：设备深度 → 视空间线性深度（standard 深度排列）。
/// 可微落点：`b / (d - a)` 是平滑有理式（d != a 定义域内）。
[Differentiable]
float upscaleGetViewSpaceDepth(float4 deviceToViewDepth, float deviceDepth)
{
    return deviceToViewDepth.y / (deviceDepth - deviceToViewDepth.x);
}

/// vendor `GetViewSpaceDepthInMeters`：视空间深度 × 米/单位换算。
/// 可微落点：线性缩放。
[Differentiable]
float upscaleGetViewSpaceDepthInMeters(float4 deviceToViewDepth, float deviceDepth,
    float viewSpaceToMetersFactor)
{
    return upscaleGetViewSpaceDepth(deviceToViewDepth, deviceDepth) * viewSpaceToMetersFactor;
}

/// vendor `MinDividedByMax(v0, v1, fOnZeroReturnValue)`：max 非零时返回 min/max，否则
/// 返回调用方给的 `onZero`（prepare_reactivity/luma_instability 的 3 参重载）。
/// 可微落点：除 `max != 0` 折点外是光滑有理式（折点保留前向）。
[Differentiable]
float upscaleMinDividedByMax(float v0, float v1, float onZero)
{
    const float m = max(v0, v1);
    return m != 0.0 ? min(v0, v1) / m : onZero;
}

/// vendor 2 参 `MinDividedByMax(v0, v1)`：零分母回落 0。
[Differentiable]
float upscaleMinDividedByMax(float v0, float v1)
{
    return upscaleMinDividedByMax(v0, v1, 0.0);
}

/// vendor `ComputeAutoExposureFromLavg`：对数平均亮度 → 自动曝光系数（表达式序不变）。
/// 可微落点：exp / log2 / pow(2, x) 都是平滑初等函数（前向原式不改）。
[Differentiable]
float upscaleAutoExposureFromLavg(float lavg)
{
    const float avgLuma = exp(lavg);
    const float exposureIso100 = log2((avgLuma * kAutoExposureIsoSpeed) / kAutoExposureConstantK);
    const float maxLuminance = (kAutoExposureLmaxNumerator
        / (kAutoExposureQ * kAutoExposureIsoSpeed)) * pow(2.0, exposureIso100);
    return 1.0 / maxLuminance;
}

/// vendor luma_pyramid.h `SpdLoadSourceImage` 的 log luma 夹取（`max(EPSILON, log(luma))`）。
/// 可微落点：`log` 在 luma>0 平滑，`max` 折点保留前向。
[Differentiable]
float upscaleLogLumaClamped(float luma)
{
    return max(kUpscalerEpsilon, log(luma));
}

/// vendor luma_pyramid.h `SpdStore` 的自动曝光对数亮度时间平滑：
/// 上一帧 log luma 未超复位门限时走指数平滑并夹到 0，否则直通当前值。
/// 可微落点：`prevLogLuma < kResetAutoExposureAverageSmoothing` 分支保留前向控制流，
/// 分支内为平滑线性/exp/`max` 链（折点按所走分支求导）。
[Differentiable]
float upscaleSmoothAutoExposureLogLuma(float currentLogLuma, float prevLogLuma,
    float deltaTime)
{
    float logLuma = currentLogLuma;
    if (prevLogLuma < kResetAutoExposureAverageSmoothing)
    {
        logLuma = prevLogLuma + (logLuma - prevLogLuma) * (1.0 - exp(-deltaTime));
        logLuma = max(0.0, logLuma);
    }
    return logLuma;
}

/// vendor `ClampLoad`：采样坐标 + 偏移后钳到 `[0, size-1]`（整数离散，非可微）。
int2 upscaleClampLoad(int2 samplePos, int2 offset, int2 textureSize)
{
    int2 result = samplePos + offset;
    result.x = max(0, min(result.x, textureSize.x - 1));
    result.y = max(0, min(result.y, textureSize.y - 1));
    return result;
}

/// vendor `IsUvInside`：闭区间 [0,1]² 判定（离散谓词，保留前向）。
bool upscaleIsUvInside(float2 uv)
{
    return (uv.x >= 0.0 && uv.x <= 1.0) && (uv.y >= 0.0 && uv.y <= 1.0);
}

/// vendor `ClampUv(fUv, iTextureSize, iResourceSize)`：按采样纹理尺寸半像素钳制后归一到
/// 实际资源尺寸（离散/半像素折点，保留前向；`max/min` 折点按次梯度）。
[Differentiable]
float2 upscaleClampUv(float2 uv, int2 textureSize, int2 resourceSize)
{
    const float2 sampleLocation = uv * float2(textureSize);
    const float2 clampedLocation = max(float2(0.5, 0.5),
        min(sampleLocation, float2(textureSize) - float2(0.5, 0.5)));
    return clampedLocation / float2(resourceSize);
}

/// vendor `ShadingChangeRenderSize`：`int2(RenderSize() * 0.5f)`（向零截断）。
int2 upscaleShadingChangeRenderSize(int2 renderSize)
{
    return int2(float2(renderSize) * 0.5);
}

/// vendor `ShadingChangeMaxRenderSize`：`int2(MaxRenderSize() * 0.5f)`。
int2 upscaleShadingChangeMaxRenderSize(int2 maxRenderSize)
{
    return int2(float2(maxRenderSize) * 0.5);
}

/// vendor `BilinearSamplingData`（common.h）：四个邻域偏移 + 权重 + floor 基点。
/// 非可微点：`offsets`/`basePos` 为整数坐标（floor），不参与梯度；权重由下方纯函数给。
struct UpscaleBilinearSamplingData
{
    int2 offsets[4];
    float weights[4];
    int2 basePos;
};

/// vendor `GetBilinearSamplingData` 的权重多项式（输入为 `frac(uv*size - 0.5)`）。
/// 可微落点：权重对 `pxFrac` 是双线性多项式；`frac` 在整数点折点保留前向。
[Differentiable]
float4 upscaleBilinearWeightsFromFrac(float2 pxFrac)
{
    return float4(
        (1.0 - pxFrac.x) * (1.0 - pxFrac.y),
        pxFrac.x * (1.0 - pxFrac.y),
        (1.0 - pxFrac.x) * pxFrac.y,
        pxFrac.x * pxFrac.y);
}

/// vendor `GetBilinearSamplingData` 的权重对 `uv` 的复合（`pxSample = uv*size - 0.5`）。
/// 可微落点：`frac` 连续分段线性；供可微入口/梯度对拍直接吃 `uv`。
[Differentiable]
float4 upscaleBilinearWeights(float2 uv, int2 size)
{
    const float2 pxSample = (uv * float2(size)) - float2(0.5, 0.5);
    const float2 pxFrac = frac(pxSample);
    return upscaleBilinearWeightsFromFrac(pxFrac);
}

/// vendor `GetBilinearSamplingData(fUv, iSize)`：双线性采样的 4 邻域偏移/权重（表达式序不变）。
/// 非可微点：`floor`/整数 offsets 保留前向（`no_diff` 在 `[Differentiable]` 函数内标注）；
/// 权重公式单源 = `upscaleBilinearWeightsFromFrac`。
UpscaleBilinearSamplingData upscaleGetBilinearSamplingData(float2 uv, int2 size)
{
    UpscaleBilinearSamplingData data;
    const float2 pxSample = (uv * float2(size)) - float2(0.5, 0.5);
    data.basePos = int2(floor(pxSample));
    const float2 pxFrac = frac(pxSample);

    data.offsets[0] = int2(0, 0);
    data.offsets[1] = int2(1, 0);
    data.offsets[2] = int2(0, 1);
    data.offsets[3] = int2(1, 1);

    const float4 weights = upscaleBilinearWeightsFromFrac(pxFrac);
    data.weights[0] = weights.x;
    data.weights[1] = weights.y;
    data.weights[2] = weights.z;
    data.weights[3] = weights.w;
    return data;
}

/// vendor `ComputeHrPosFromLrPos`：低分辨率像素中心去抖动后映射到上屏网格（floor）。
/// 非平滑点：整数坐标映射，保留前向。
int2 upscaleComputeHrPosFromLrPos(int2 lrPos, int2 renderSize, int2 upscaleSize,
    float2 jitterOffset)
{
    const float2 srcJitteredPos = float2(lrPos) + 0.5 - jitterOffset;
    const float2 lrPosInHr = (srcJitteredPos / float2(renderSize)) * float2(upscaleSize);
    return int2(floor(lrPosInHr));
}

/// vendor `ffxRemapForWaveReduction`：1D lane（0..63）→ 2×2 quad 对齐的 8×8 坐标。
/// 逐位等价于 vendor 的 `bitfieldInsertMask(bitfieldExtract(a, ...), ...)`（整数，非可微）。
uint2 upscaleSpdRemapForWaveReduction(uint a)
{
    const uint x = (a & 1u) | (((a >> 3u) & 1u) << 1u) | (((a >> 4u) & 1u) << 2u);
    const uint y = ((a >> 1u) & 1u) | (((a >> 2u) & 1u) << 1u) | (((a >> 5u) & 1u) << 2u);
    return uint2(x, y);
}

/// vendor SPD `SpdReduce4`：四采样均值（先加后乘，操作数序不变）。
/// 可微落点：线性组合直接 `[Differentiable]`。
[Differentiable]
float4 upscaleSpdReduce4(float4 v0, float4 v1, float4 v2, float4 v3)
{
    return (v0 + v1 + v2 + v3) * 0.25;
}

/// vendor SPD `SpdReduceQuad`：quad 内 2×2 归约（v0=自身、v1=水平换、v2=垂直换、
/// v3=对角换；与 GLSL subgroupQuadSwapHorizontal/Vertical/Diagonal 同序）。
float4 upscaleSpdReduceQuad(float4 v)
{
    const float4 v0 = v;
    const float4 v1 = QuadReadAcrossX(v);
    const float4 v2 = QuadReadAcrossY(v);
    const float4 v3 = QuadReadAcrossDiagonal(v);
    return upscaleSpdReduce4(v0, v1, v2, v3);
}

/// vendor SPD `ffxSpdWorkgroupShuffleBarrier`：workgroup 内共享内存屏障。
void upscaleSpdWorkgroupBarrier()
{
    GroupMemoryBarrierWithGroupSync();
}

// ── common.h / sample.h / upsample.h / fsr1.h 共享数学（accumulate_sharpen + rcas 用）──

/// vendor `FSR3UPSCALER_TONEMAP_EPSILON`（与 EPSILON 同值；语义上是 tonemap 逆式下限）。
static const float kUpscalerTonemapEpsilon = 6.10e-05;
/// vendor `fUpsampleLanczosWeightScale` / `fAverageLanczosWeightPerFrame`（平均 Lanczos 权重）。
static const float kUpsampleLanczosWeightScale = 1.0 / 16.0;
static const float kAverageLanczosWeightPerFrame = 0.74 * kUpsampleLanczosWeightScale;
/// vendor `ComputeMaxKernelWeight` 的上限（1.99f）。
static const float kMaxKernelWeight = 1.99;
/// vendor `ComputeBaseAccumulationWeight` 的低速回退累积值（0.15f）。
static const float kLowVelocityAccumulation = 0.15;
/// vendor `fLockThreshold` / `fLockMax`（新锁阈值与上限）。
static const float kLockThreshold = 1.0;
static const float kLockMax = 2.0;
/// vendor `RectifyHistory` / `RectificationBox` 的曲线偏置与盒向量下限。
static const float kRectificationCurveBias = -2.3;
static const float kRectificationBoxVecMin = 1.193e-7;
/// vendor `Lanczos2` 的 π（sample.h `Lanczos2NoClamp`）。
static const float kLanczos2Pi = 3.141592653589793;
/// vendor `FSR_RCAS_LIMIT`（ffx_fsr1.h：0.25 - 1/16，锐化上限）。
static const float kRcasLimit = 0.25 - (1.0 / 16.0);

/// vendor `RGBToYCoCg`（common.h）：线性 RGB → YCoCg（表达式与操作数序不变）。
/// 可微落点：线性式，直接 `[Differentiable]`。
[Differentiable]
float3 upscaleRgbToYCoCg(float3 rgb)
{
    return float3(
        0.25 * rgb.r + 0.5 * rgb.g + 0.25 * rgb.b,
        0.5 * rgb.r - 0.5 * rgb.b,
        -0.25 * rgb.r + 0.5 * rgb.g - 0.25 * rgb.b);
}

/// vendor `YCoCgToRGB`（common.h）：YCoCg → 线性 RGB（表达式与操作数序不变）。
/// 可微落点：线性式，直接 `[Differentiable]`。
[Differentiable]
float3 upscaleYCoCgToRgb(float3 yCoCg)
{
    return float3(
        yCoCg.x + yCoCg.y - yCoCg.z,
        yCoCg.x + yCoCg.z,
        yCoCg.x - yCoCg.y - yCoCg.z);
}

/// vendor `Tonemap`（common.h）：HDR 颜色按 `max(max(0,r),max(g,b))+1` 归一。
/// 可微落点：有理式（`max` 折点保留前向）。
[Differentiable]
float3 upscaleTonemap(float3 rgb)
{
    return rgb / (max(max(0.0, rgb.r), max(rgb.g, rgb.b)) + 1.0);
}

/// vendor `InverseTonemap`（common.h）：tonemap 逆式（epsilon 下限）。
/// 可微落点：有理式（`max` 折点保留前向）。
[Differentiable]
float3 upscaleInverseTonemap(float3 rgb)
{
    return rgb / max(kUpscalerTonemapEpsilon, 1.0 - max(rgb.r, max(rgb.g, rgb.b)));
}

/// vendor `Lanczos2NoClamp`（sample.h；REPROJECT Lanczos2 参考闭式 = sin 版本）。
/// 可微落点：`sin`/除法连续（`abs < EPSILON` 折点与 `|x|` 0 点保留前向）。
[Differentiable]
float upscaleLanczos2NoClamp(float x)
{
    return abs(x) < kUpscalerEpsilon ? 1.0
        : (sin(kLanczos2Pi * x) / (kLanczos2Pi * x))
            * (sin(0.5 * kLanczos2Pi * x) / (0.5 * kLanczos2Pi * x));
}

/// vendor `Lanczos2`（sample.h）：先把 |x| 夹到 2 再走参考闭式。
[Differentiable]
float upscaleLanczos2(float x)
{
    x = min(abs(x), 2.0);
    return upscaleLanczos2NoClamp(x);
}

/// vendor `Lanczos2ApproxSqNoClamp`（sample.h；FSR1 多项式近似，输入 x2 = x² ≤ 4）。
/// 可微落点：关于 x2 的多项式，直接 `[Differentiable]`。
[Differentiable]
float upscaleLanczos2ApproxSqNoClamp(float x2)
{
    const float a = (2.0 / 5.0) * x2 - 1.0;
    const float b = (1.0 / 4.0) * x2 - 1.0;
    return ((25.0 / 16.0) * a * a - (25.0 / 16.0 - 1.0)) * (b * b);
}

/// vendor `Lanczos2ApproxSq`（sample.h；UPSAMPLE 近似路径用，x2 先夹到 4）。
[Differentiable]
float upscaleLanczos2ApproxSq(float x2)
{
    x2 = min(x2, 4.0);
    return upscaleLanczos2ApproxSqNoClamp(x2);
}

/// vendor `GetUpsampleLanczosWeight`（upsample.h；LANCZOS_TYPE_APPROXIMATE=2）。
/// 可微落点：`dot` 与多项式连续（`min(...,4)` 折点保留前向）。
[Differentiable]
float upscaleGetUpsampleLanczosWeight(float2 srcSampleOffset, float kernelWeight)
{
    const float2 srcSampleOffsetBiased = srcSampleOffset * kernelWeight;
    return upscaleLanczos2ApproxSq(dot(srcSampleOffsetBiased, srcSampleOffsetBiased));
}

/// vendor `struct RectificationBox`（common.h）：去振铃盒的加权中心/方差/边界。
struct UpscaleRectificationBox : IDifferentiable
{
    float3 boxCenter;
    float3 boxVec;
    float3 aabbMin;
    float3 aabbMax;
    float fBoxCenterWeight;
};

/// vendor `RectificationBoxAddInitialSample`（首个样本直接建立盒，不做 min/max）。
[Differentiable]
UpscaleRectificationBox upscaleRectificationBoxAddInitialSample(UpscaleRectificationBox box,
    float3 colorSample, float sampleWeight)
{
    box.aabbMin = colorSample;
    box.aabbMax = colorSample;
    const float3 weightedSample = colorSample * sampleWeight;
    box.boxCenter = weightedSample;
    box.boxVec = colorSample * weightedSample;
    box.fBoxCenterWeight = sampleWeight;
    return box;
}

/// vendor `RectificationBoxAddSample`：首样本建立盒，其余累加 min/max/加权中心/方差量。
/// 可微落点：除 `initialSample` 分支外全是连续加乘/极值（折点保留前向）。
[Differentiable]
UpscaleRectificationBox upscaleRectificationBoxAddSample(bool initialSample,
    UpscaleRectificationBox box, float3 colorSample, float sampleWeight)
{
    if (initialSample)
        return upscaleRectificationBoxAddInitialSample(box, colorSample, sampleWeight);
    box.aabbMin = min(box.aabbMin, colorSample);
    box.aabbMax = max(box.aabbMax, colorSample);
    const float3 weightedSample = colorSample * sampleWeight;
    box.boxCenter += weightedSample;
    box.boxVec += colorSample * weightedSample;
    box.fBoxCenterWeight += sampleWeight;
    return box;
}

/// vendor `RectificationBoxComputeVarianceBoxData`：权重归一 → 中心与标准差向量。
/// 可微落点：除法与 `sqrt(abs(...))` 连续（`abs` 0 点与 `> FP32_MIN` 折点保留前向）。
[Differentiable]
UpscaleRectificationBox upscaleRectificationBoxComputeVarianceBoxData(
    UpscaleRectificationBox box)
{
    box.fBoxCenterWeight = abs(box.fBoxCenterWeight) > kUpscalerFp32Min
        ? box.fBoxCenterWeight : 1.0;
    box.boxCenter /= box.fBoxCenterWeight;
    box.boxVec /= box.fBoxCenterWeight;
    const float3 stdDev = sqrt(abs(box.boxVec - box.boxCenter * box.boxCenter));
    box.boxVec = stdDev;
    return box;
}

/// vendor `ffxRemapForQuad`：1D lane（0..63）→ 8×8 quad 对齐坐标（RCAS 线程铺排）。
/// 逐位等价 `uint2(bitfieldExtract(a,1,3), bitfieldInsertMask(bitfieldExtract(a,3,3), a, 1))`
/// （整数，非可微）。
uint2 upscaleRemapForQuad(uint a)
{
    return uint2((a >> 1u) & 7u, ((a >> 3u) & 6u) | (a & 1u));
}

/// vendor `ffxApproximateReciprocalMedium`（ffx_core_gpu_common.h 位技巧近似倒数）。
/// 非连续点（位重解释 + 一步 Newton），保留前向。
float upscaleApproximateReciprocalMedium(float value)
{
    const float b = asfloat(0x7ef19fffu - asuint(value));
    return b * (-b * value + 2.0);
}
