// training_accum_lr_adjoint.comp.slang —— 阶段 3B-2b-2c dev-only 训练图反向段：
// pass 7 低分辨率输入邻接的**确定性 gather 转置**（HR 局部梯度 → LR 纹素梯度）。
//
// ## 数学口径（前向硬件双线性采样的精确转置）
//
// 前向 pass 7 对每个 HR 像素 p 采样两张 LR 纹理（纹理实际尺寸 = renderSize）：
//   · mask：uv_m(p) = upscaleClampUv(computeLrUvJittered(computeHrUv(p), jitterOffset,
//           renderSize), renderSize, maxRenderSize)
//   · luma：uv_l(p) = upscaleClampUv(computeHrUv(p), renderSize, maxRenderSize)
// 硬件 linearClamp 的 2×2 双线性权重在纹素空间坐标 `pxSample = uv * renderSize - 0.5`
// 处取 `base = floor(pxSample)`、`frac`、权重 `upscaleBilinearWeightsFromFrac(frac)`；
// 越界 corner 按 clamp-to-edge 钳到 `[0, renderSize-1]`（`upscaleClampLoad` 同式）。
//
// `training_accum_adjoint` 产出的局部梯度是 `dmask_local[p] = dL/d(sampled mask_p)`、
// `dluma_local[p] = dL/d(sampled luma_p)`。因双线性采样对纹素值是线性的，转置为
//   dL/d mask_lr[q] = Σ_p w_mask(p→q) * dmask_local[p]
//   dL/d luma_lr[q] = Σ_p w_luma(p→q) * dluma_local[p]
// 其中 w(p→q) = Σ_{corner∈footprint(p), clamp(corner)==q} weight_corner。
//
// ## 窗口边界（不漏像素的推导 + 自检）
//
// 令 r = renderSize、M = maxRenderSize、U = upscaleSize、s = r/U（按分量）、shift 为
// jitterOffset（mask）或 0（luma）。前向采样坐标是 p 的单调仿射函数：
//   t(p) = clamp((p+0.5)*s + shift, 0.5, r-0.5) * (r/M) - 0.5
// 纹素 q 落入 footprint（含 clamp-to-edge 边界）⟺ t(p) ∈ [q-1, q+1]（保守充分区间）。
// 解 clampedLocation = (t+0.5)*M/r：
//   clampedLo=(q-0.5)*M/r、clampedHi=(q+1.5)*M/r。
//   · 若 clampedLo ≤ 0.5：任何 p 都满足下界（clamp 下界 ≥ 0.5 ≥ clampedLo）；
//   · 若 clampedLo > r-0.5：无 p 可达（空窗）；
//   · 否则要求 (p+0.5)*s + shift ≥ clampedLo ⇒ p ≥ (clampedLo-shift)/s - 0.5。
// 上界对偶（clampedHi ≥ r-0.5 = 无上界；clampedHi < 0.5 = 空窗；否则 p ≤ 上界）。
// 取左右各 1 HR 像素保守 margin 再钳到 `[0, U-1]`；同时取 mask/luma 两窗的并集，按
// y 后 x 升序枚举。窗口只会多不会少；多余 p 的 w(p→q)=0（不累加）。
//
// 权重精度：硬件 `SampleLevel` 的权重/坐标舍入可能与 fp32 frac 有末位差；本 pass 用共享
// `upscaleBilinearWeightsFromFrac`（与 pass 5/7 可微路径同式）算权重；若 raw FD 出现系统
// 残差，按「采样权精度 vs 漏像素/坐标错」量化排查（如实记录、不在这里放宽容差掩盖）。
//
// ## 确定性（无浮点原子、固定遍历顺序）
//
// 每个 LR 纹素 q 独立：线程只写 g_dmask[q]/g_dluma[q]；p 按 y 升序、x 升序固定枚举，
// 只累加「权重非零且 clamp 后 corner == q」的贡献 ⟹ 无原子、两跑逐位确定。
//
// ## 输出（图资源）
//
//  · `g_dmask`（`training_accum_dmask`，render 分辨率 rgba32_sfloat）：供下一 pass
//    `training_reactivity_adjoint` 作 pass5 mask 输出向量 seed（本刀唯一 dmask 来源）。
//  · `g_dluma`（`training_accum_dluma`，render 分辨率 r32_sfloat）：本刀无消费者
//    （pass6 adjoint 在 2d 接入），保留输出。
//  · 无 clear：每个有效 LR 纹素全量覆写。
//
// ## 绑定面
//
//   0 = g_dmaskLocal（Texture2D<float4>，training_accum_dmask_local，sampleRead）
//   1 = g_dlumaLocal（Texture2D<float>，training_accum_dluma_local，sampleRead）
//   2 = g_dmask（RWTexture2D<float4>，training_accum_dmask，storageImageWrite）
//   3 = g_dluma（RWTexture2D<float>，training_accum_dluma，storageImageWrite）
// 线程组 8×8×1；dispatch = imageExtent（training_accum_dmask 的 render 网格）。

import upscale_common;
import upscale_math_accumulate;

struct TrainingAccumLrAdjointPush
{
    uint width;
    uint height;
    int2 renderSize;
    int2 upscaleSize;
    int2 maxRenderSize;
    float2 jitterOffset;
};

[[vk::push_constant]] TrainingAccumLrAdjointPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_dmaskLocal;
[[vk::binding(1, 0)]] Texture2D<float> g_dlumaLocal;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_dmask;
[[vk::binding(3, 0)]] RWTexture2D<float> g_dluma;

/// 单轴 p 的保守窗口（推导见文件头）。
void axisWindow(float q, float shift, float render, float upscale, float maxRender,
    out int lo, out int hi)
{
    const float clampedLo = (q - 0.5) * (maxRender / render);
    const float clampedHi = (q + 1.5) * (maxRender / render);
    if (clampedLo > render - 0.5 || clampedHi < 0.5)
    {
        lo = 1;
        hi = 0;
        return;
    }
    const float scale = render / upscale;
    const float maxP = upscale - 1.0;
    float pLo = -1.0;
    float pHi = maxP + 1.0;
    if (clampedLo > 0.5)
        pLo = (clampedLo - shift) / scale - 0.5;
    if (clampedHi < render - 0.5)
        pHi = (clampedHi - shift) / scale - 0.5;
    pLo = clamp(pLo, -2.0, maxP + 2.0);
    pHi = clamp(pHi, -2.0, maxP + 2.0);
    const int maxPi = int(upscale) - 1;
    lo = max(0, min(int(floor(pLo)) - 1, maxPi));
    hi = max(0, min(int(ceil(pHi)) + 1, maxPi));
    if (lo > hi)
    {
        lo = 1;
        hi = 0;
    }
}

/// 单张 LR 纹素 q 从前向 2×2 双线性 footprint 收到的总权重（clamp-to-edge 合并）。
float bilinearWeightToTexel(float2 uv, int2 texSize, int2 q)
{
    const float2 pxSample = (uv * float2(texSize)) - float2(0.5, 0.5);
    const float2 pxFrac = frac(pxSample);
    const int2 base = int2(floor(pxSample));
    const float4 weight = upscaleBilinearWeightsFromFrac(pxFrac);
    const int2 offsets[4] = {int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1)};
    const float ws[4] = {weight.x, weight.y, weight.z, weight.w};
    float sum = 0.0;
    [MaxIters(4)]
    for (int i = 0; i < 4; ++i)
    {
        if (ws[i] != 0.0)
        {
            const int2 corner = upscaleClampLoad(base, offsets[i], texSize);
            if (corner.x == q.x && corner.y == q.y)
                sum += ws[i];
        }
    }
    return sum;
}

/// mask 采样 UV（同 pass 7 `fLrUv_HwSampler` 单源公式）。
float2 maskUvForHrPixel(int2 p)
{
    const float2 hrUv = computeHrUv(float2(p), float2(push.upscaleSize));
    const float2 lrUvJittered
        = computeLrUvJittered(hrUv, push.jitterOffset, float2(push.renderSize));
    return upscaleClampUv(lrUvJittered, push.renderSize, push.maxRenderSize);
}

/// luma 采样 UV（同 pass 7 `lumaInstabilityUvHw` 单源公式）。
float2 lumaUvForHrPixel(int2 p)
{
    const float2 hrUv = computeHrUv(float2(p), float2(push.upscaleSize));
    return upscaleClampUv(hrUv, push.renderSize, push.maxRenderSize);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= push.width || dtid.y >= push.height)
        return;
    const int2 q = int2(dtid.xy);
    const float2 qF = float2(q);
    const float rX = float(push.renderSize.x);
    const float rY = float(push.renderSize.y);
    const float uX = float(push.upscaleSize.x);
    const float uY = float(push.upscaleSize.y);
    const float mX = float(push.maxRenderSize.x);
    const float mY = float(push.maxRenderSize.y);
    int mLoX, mHiX, mLoY, mHiY;
    int lLoX, lHiX, lLoY, lHiY;
    axisWindow(qF.x, push.jitterOffset.x, rX, uX, mX, mLoX, mHiX);
    axisWindow(qF.y, push.jitterOffset.y, rY, uY, mY, mLoY, mHiY);
    axisWindow(qF.x, 0.0, rX, uX, mX, lLoX, lHiX);
    axisWindow(qF.y, 0.0, rY, uY, mY, lLoY, lHiY);
    const int2 pLo = int2(min(mLoX, lLoX), min(mLoY, lLoY));
    const int2 pHi = int2(max(mHiX, lHiX), max(mHiY, lHiY));

    float4 dmaskAcc = float4(0.0, 0.0, 0.0, 0.0);
    float dlumaAcc = 0.0;
    for (int py = pLo.y; py <= pHi.y; ++py)
    {
        for (int px = pLo.x; px <= pHi.x; ++px)
        {
            const int2 p = int2(px, py);
            const float wMask
                = bilinearWeightToTexel(maskUvForHrPixel(p), push.renderSize, q);
            const float wLuma
                = bilinearWeightToTexel(lumaUvForHrPixel(p), push.renderSize, q);
            if (wMask != 0.0)
                dmaskAcc += wMask * g_dmaskLocal.Load(int3(p, 0));
            if (wLuma != 0.0)
                dlumaAcc += wLuma * g_dlumaLocal.Load(int3(p, 0));
        }
    }
    g_dmask[q] = dmaskAcc;
    g_dluma[q] = dlumaAcc;
}
