// ssgi_temporal.comp.slang —— SSGI 时域重投影 + variance box clamp（docs/ssgi_gtao_plan.md
// 阶段 4，批 4B）：半分辨率 compute，读本帧 `ssgi_raw` 与上一帧历史，写本帧 `ssgi_temp`
// （`.rgb = accum`, `.a = histLen`）与 `ssgi_guide`（`.xyz = N`, `.w = viewDepth`）。
//
// ## 算法（严格镜像 kdx/base/render_math/ssgi_math.cppm + temporal_reprojection.slang）
//  · 半分辨率像素 `px` → 全分辨率中心像素 `fullPx = min(px·2 + 1, fullExtent − 1)`；
//    天空（depth >= 0.9999）早退写 0（temp + guide 都写）。
//  · 世界点 P / 法线 N 走 `worldFromDepth` / `octDecode` 单一来源；`curViewDepth` 取
//    `sceneViewDepth(P)`（与 `prevViewDepth(prevClip) = prevClip.w` 同测度，不混用欧氏距离）。
//  · 重投影：`prevClipFromWorld(prevViewProj, P)` + `reprojectionUv`；velocity 有效
//    （`.z > 0.5`）时走 `prevUvFromMotion(curUv, vel.xy / fullExtent)`（velocity.xy = prev−cur
//    像素，y 向下）。有效条件 = `historyValid && depthRefUsable(prevClip) && prevUvInFrame(prevUv)`。
//  · 半分辨率 2×2 双线性 tap：每 tap 乘 `bilinearWeight * ssgiTemporalTapWeight`（法线
//    `normalDot >= 0.85`、`viewDepthRel <= 0.10`）；`wSum > 1e-4` 才信历史。
//  · 历史颜色先按本帧 `ssgi_raw` 3×3 邻域 variance box clamp（`m1 ± 2.5σ`，下界钳 0），
//    再走 `alpha = max(1/newLen, 1/16)` 的指数累积（与 ssgiTemporalAccumulate 同式）。
//
// ## 确定性（V7）
// 输入只有 push 与纹理内容：不读时钟、不用随机设备、不引入 sampler。同输入跨进程可复现。
//
// ## 绑定面
//   0 = g_ssgiRaw（当前半分辨率 ssgi_raw）
//   1 = g_depth（全分辨率主深度）
//   2 = g_normal（全分辨率 oct 法线）
//   3 = g_velocity（全分辨率 velocity：.xy = prev−cur 像素、.z = 有效位）
//   4 = g_ssgiHist（上帧历史：.rgb = accum、.a = histLen）
//   5 = g_ssgiGuideHist（上帧引导历史：.xyz = prevN、.w = prevViewDepth）
//   6 = g_ssgiTempOut（本帧 ssgi_temp，只写）
//   7 = g_ssgiGuideOut（本帧 ssgi_guide，只写）
//  22 = sceneHeader（import scene：worldFromDepth / sceneViewDepth）
//  30 = sceneTaa（import scene：readTaaPrevViewProj）
//  其余 import scene 声明面未映射（按名 mapping 只覆盖真用到的段）。

import scene;
import temporal_reprojection;  // 重投影纯数学（零 binding）

struct SsgiTemporalPush
{
    uint2 halfExtent;    // 半分辨率输出尺寸（越界守卫与邻域钳边）
    uint2 fullExtent;    // 全分辨率渲染网格尺寸（uv 归一化 / 速度换算 / G-buffer 采样）
    uint  historyValid;  // 1 = 历史可用（首帧/换代/跳切置 0，由节点体算）
    uint  pad;           // 保留（24B 布局占位）
};

[[vk::push_constant]] SsgiTemporalPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_ssgiRaw;
[[vk::binding(1, 0)]] Texture2D<float> g_depth;
[[vk::binding(2, 0)]] Texture2D<float2> g_normal;
[[vk::binding(3, 0)]] Texture2D<float4> g_velocity;
[[vk::binding(4, 0)]] Texture2D<float4> g_ssgiHist;
[[vk::binding(5, 0)]] Texture2D<float4> g_ssgiGuideHist;
[[vk::binding(6, 0)]] RWTexture2D<float4> g_ssgiTempOut;
[[vk::binding(7, 0)]] RWTexture2D<float4> g_ssgiGuideOut;

// 形态常量（与 kdx/base/render_math/ssgi_math.cppm 同式；改一侧必须同步另一侧）。
static const float kSsgiTemporalFarDepth = 0.9999;
static const float kSsgiTemporalMaxHistory = 16.0;
static const float kSsgiTemporalNormalMinDot = 0.85;
static const float kSsgiTemporalDepthRelMax = 0.10;
static const float kSsgiTemporalClampSigma = 2.5;
static const float kSsgiTemporalMinWeightSum = 1e-4;

/// 时域几何权重（与 ssgi_math::ssgiTemporalTapWeight 同一式）。
float ssgiTemporalTapWeight(float3 curNormal, float expectedPrevDepth,
    float3 histNormal, float histDepth)
{
    if (expectedPrevDepth <= 0.0 || histDepth <= 0.0)
        return 0.0;
    const float ndot = normalDot(curNormal, histNormal);
    if (ndot < kSsgiTemporalNormalMinDot)
        return 0.0;
    const float relDepth = viewDepthRel(histDepth, expectedPrevDepth);
    if (relDepth > kSsgiTemporalDepthRelMax)
        return 0.0;
    const float normalTerm = (ndot - kSsgiTemporalNormalMinDot)
        / (1.0 - kSsgiTemporalNormalMinDot);
    const float depthTerm = 1.0 - relDepth / kSsgiTemporalDepthRelMax;
    return normalTerm * depthTerm;
}

/// variance box clamp（与 ssgi_math::ssgiClampHistory 同一式；下界再过 max(..., 0)）。
float3 ssgiClampHistory(float3 histColor, float3 mean, float3 stddev)
{
    const float3 lo = max(mean - stddev * kSsgiTemporalClampSigma, float3(0.0, 0.0, 0.0));
    const float3 hi = mean + stddev * kSsgiTemporalClampSigma;
    return min(max(histColor, lo), hi);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.halfExtent.x || tid.y >= push.halfExtent.y)
        return;
    const uint2 px = tid.xy;
    // 半分辨率像素映射到全分辨率中心像素（block 中心）。
    const uint2 fullPx = min(px * 2u + 1u, push.fullExtent - 1u);
    const int2 fullPxi = int2(fullPx);
    const float2 curUv = (float2(fullPx) + 0.5) / float2(push.fullExtent);
    const float depth = g_depth.Load(int3(fullPxi, 0));
    if (depth >= kSsgiTemporalFarDepth)
    {
        g_ssgiTempOut[px] = float4(0.0, 0.0, 0.0, 0.0);
        g_ssgiGuideOut[px] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const float3 P = worldFromDepth(curUv, depth);
    const float3 N = octDecode(g_normal.Load(int3(fullPxi, 0)).xy);
    // 线性视深（= clip.w，与 prevViewDepth(prevClip) 同测度；不是欧氏距离）。
    const float curViewDepth = sceneViewDepth(P);
    g_ssgiGuideOut[px] = float4(N, curViewDepth);

    const ObjectMatrix prevViewProj = readTaaPrevViewProj();
    const float4 prevClip = prevClipFromWorld(
        reprojectionMatrix(prevViewProj.c0, prevViewProj.c1, prevViewProj.c2, prevViewProj.c3), P);
    const float expectedPrevDepth = prevViewDepth(prevClip);

    // 运动矢量：velocity.frag 的 .xy 已是 prev−cur 像素（基空间、y 向下），.z 是有效位。
    const float4 vel = g_velocity.Load(int3(fullPxi, 0));
    float2 prevUv = reprojectionUv(prevClip);
    if (vel.z > 0.5)
        prevUv = prevUvFromMotion(curUv, vel.xy / float2(push.fullExtent));

    const float4 curRaw = g_ssgiRaw.Load(int3(int2(px), 0));
    const bool historyUsable = push.historyValid != 0u && depthRefUsable(prevClip)
        && prevUvInFrame(prevUv);

    float3 accum = curRaw.rgb;
    float newLen = 1.0;
    if (historyUsable)
    {
        // 半分辨率网格上的 2×2 双线性 tap（样本点坐标：histPos = prevUv·halfExtent − 0.5）。
        const float2 histPos = prevUv * float2(push.halfExtent) - 0.5;
        const int2 base = int2(floor(histPos));
        const float2 f = histPos - float2(base);
        const int2 histMax = int2(push.halfExtent) - 1;
        float3 histSum = float3(0.0, 0.0, 0.0);
        float lenSum = 0.0;
        float wSum = 0.0;
        for (int dy = 0; dy <= 1; ++dy)
        {
            for (int dx = 0; dx <= 1; ++dx)
            {
                const int2 c = base + int2(dx, dy);
                if (c.x < 0 || c.y < 0 || c.x > histMax.x || c.y > histMax.y)
                    continue;
                const float wx = (dx == 0) ? (1.0 - f.x) : f.x;
                const float wy = (dy == 0) ? (1.0 - f.y) : f.y;
                const float bilinearWeight = wx * wy;
                if (bilinearWeight <= 0.0)
                    continue;
                const float4 hist = g_ssgiHist.Load(int3(c, 0));
                const float4 guideHist = g_ssgiGuideHist.Load(int3(c, 0));
                const float tapW = bilinearWeight
                    * ssgiTemporalTapWeight(N, expectedPrevDepth, guideHist.xyz, guideHist.w);
                if (tapW <= 0.0)
                    continue;
                histSum += hist.rgb * tapW;
                lenSum += max(hist.a, 0.0) * tapW;
                wSum += tapW;
            }
        }
        if (wSum > kSsgiTemporalMinWeightSum)
        {
            // 本帧 ssgi_raw 的 3×3 邻域均值 / 标准差（含自身）作 variance box clamp。
            float3 sum = float3(0.0, 0.0, 0.0);
            float3 sumSq = float3(0.0, 0.0, 0.0);
            const int2 pxMax = int2(push.halfExtent) - 1;
            for (int ny = -1; ny <= 1; ++ny)
            {
                for (int nx = -1; nx <= 1; ++nx)
                {
                    const int2 c = clamp(int2(px) + int2(nx, ny), int2(0, 0), pxMax);
                    const float3 v = g_ssgiRaw.Load(int3(c, 0)).rgb;
                    sum += v;
                    sumSq += v * v;
                }
            }
            const float inv9 = 1.0 / 9.0;
            const float3 m1 = sum * inv9;
            const float3 sigma = sqrt(max(sumSq * inv9 - m1 * m1, float3(0.0, 0.0, 0.0)));
            const float3 histColor = histSum / wSum;
            const float3 clampedHist = ssgiClampHistory(histColor, m1, sigma);
            const float prevLenAvg = lenSum / wSum;
            newLen = min(prevLenAvg + 1.0, kSsgiTemporalMaxHistory);
            const float alpha = max(1.0 / newLen, 1.0 / kSsgiTemporalMaxHistory);
            accum = lerp(clampedHist, curRaw.rgb, alpha);
        }
    }
    g_ssgiTempOut[px] = float4(accum, newLen);
}
