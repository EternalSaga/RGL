// gtao_trace.comp.slang —— GTAO（docs/ssgi_gtao_plan.md 阶段 2，`ao` 单生产者槽的屏幕空间
// 实现）：半分辨率 compute pass，写 `gtao_raw`（R8，半分辨率），由 `gtao_upsample` 联合双边
// 上采样后写同一张全分辨率 `ao` 附件。
//
// ## 算法（Jimenez et al. 2016 GTAO）
//
// 每个半分辨率像素映射到全分辨率中心像素，重建 P（`worldFromDepth`）与法线 N
// （`octDecode`，G-buffer oct 法线单一来源），视角向量 V = normalize(eye − P)。
// 取 3 个切片方向 × 每翼 4 步：先用共享 Hi-Z 金字塔 `.x = minDepth` 的空格早退，
// 再从**全分辨率深度**精确重建样本位置（Hi-Z 粗层的 minDepth 可能来自邻像素，拿它直接
// 重建 S 会让平坦斜面自遮挡），把采样点投影进切面求地平线余弦，按 `gtaoFalloff` 做距离
// 淡出，最后按投影法线角把地平线夹进 `[n−π/2, n+π/2]` 并调闭式积分
// `gtaoIntegrateArc(h1, h2, n)` 求平均、乘 `length(projN)`。
//
// 数学定义与 `kdx/base/render_math/gtao_math.cppm` **同一式**（CPU 参考是单测锚，两侧必须同步改）。
//
// ## 确定性（V7 判据前提）
//
// 采样方向只吃像素坐标的确定性 Interleaved Gradient Noise（纯函数，不吃墙钟、不用随机
// 设备、不吃帧号）⟹ 同配置两次独立进程同图。`ao.strength = 0` 逐位旁路（V4）：早退写 1.0。
//
// ## 绑定面
//
//   0 = g_depth（全分辨率主深度，Load）
//   1 = g_hiZ（共享 Hi-Z mip 金字塔，Load 指定 mip，`.x = minDepth`）
//   2 = g_normal（G-buffer oct 法线，Load）
//   3 = g_aoOut（半分辨率 gtao_raw，只写）
//  22 = sceneHeader（import scene 带出：worldFromDepth / readSceneEyePos / readAoStrength）
//  31 = sceneSsr（import scene 带出：readSsrParams().x = SceneBounds.radius 尺度锚点、
//       readSsrViewProj 反解 tanHalfFovY）

import scene;

struct GtaoTracePush
{
    uint2 outExtent;   // 半分辨率输出尺寸（越界守卫）
    uint2 fullExtent;  // 全分辨率渲染网格尺寸（半↔全坐标映射）
};

[[vk::push_constant]] GtaoTracePush push;

[[vk::binding(0, 0)]] Texture2D<float> g_depth;
[[vk::binding(1, 0)]] Texture2D<float2> g_hiZ;
[[vk::binding(2, 0)]] Texture2D<float2> g_normal;
[[vk::binding(3, 0)]] RWTexture2D<float> g_aoOut;

// ---- 调参常量（口径见文件头；世界半径 = 系数 × SceneBounds.radius）----
// 与 rtao.frag.slang 的 kAoTRangeRadii（0.0015）同族但更大：GTAO 是屏幕空间地平线积分，
// 室内 bistro 的 sceneRadius≈17.7m，0.02×R≈0.35m 才覆盖桌腿/椅腿的接触带（旧 0.0025
// 只有 4cm，几乎只剩轮廓描边）；远距离再由 kGtaoMaxRadiusPx=48 像素封顶，避免外景大场景
// 把 AO 拉成米级色斑。
static const float kGtaoRadiusRadii = 0.02;
// 屏幕空间像素半径夹取（半↔全坐标换算后仍保住最小邻域、封顶大半径过采样）。
static const float kGtaoMinRadiusPx = 3.0;
static const float kGtaoMaxRadiusPx = 48.0;
// 切片数 × 每翼步数（每像素 3×2×4 = 24 次深度采样，半分辨率 = 全像素成本 1/4）。
static const uint kGtaoSliceCount = 3u;
static const uint kGtaoStepsPerWing = 4u;
// Hi-Z 金字塔最大 mip 索引（kdx/base/render_math/hi_z_math.cppm kHiZMipLevels = 8 级 → 0..7；
// 步距上限 48px 对应 mip 4，钳 5 留余量）。
static const uint kGtaoMaxMip = 5u;
// 天空判据阈值（与 rtao.frag / ao.frag / hi_z 同口径）。
static const float kGtaoFarDepth = 0.9999;

static const float kGtaoPi = 3.14159265358979323846;
static const float kGtaoHalfPi = 1.57079632679489661923;
static const float kGtaoTwoPi = 6.28318530717958647692;

/// 切面可见度闭式积分（与 kdx/base/render_math/gtao_math.cppm::gtaoIntegrateArc 同一式）。
float gtaoIntegrateArc(float h1, float h2, float n)
{
    const float a = -cos(2.0 * h1 - n) + cos(n) + 2.0 * h1 * sin(n);
    const float b = -cos(2.0 * h2 - n) + cos(n) + 2.0 * h2 * sin(n);
    return 0.25 * (a + b);
}

/// 距离衰减（与 kdx/base/render_math/gtao_math.cppm::gtaoFalloff 同一式）。
float gtaoFalloff(float dist, float radius)
{
    if (dist <= 0.0)
        return 1.0;
    if (dist >= radius)
        return 0.0;
    const float t = dist / radius;
    return 1.0 - t * t;
}

/// 确定性 Interleaved Gradient Noise（只吃像素坐标；[0,1)）。
float gtaoInterleavedGradientNoise(float2 px)
{
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

/// 步距 → Hi-Z mip（`clamp(floor(log2(stepPx)) − 1, 0, 5)`）。
uint gtaoMipForStep(float stepPx)
{
    const float mip = clamp(floor(log2(max(stepPx, 1.0))) - 1.0, 0.0, float(kGtaoMaxMip));
    return uint(mip);
}

/// 一个切片方向的一翼：沿 +dir2D 或 −dir2D 采样求最大地平线余弦（视向量 V 的夹角余弦）。
///
/// 返回 `max cos(dot(d, V)/|d|)`，初值 −1（无样本 = 未遮挡的开放半球）。地平线角度
/// 在调用方按 `±acos(cosH)` 还原后再按法线投影角 `n` 夹到 `[n−π/2, n+π/2]`；
/// 不能在搜索阶段就把角度夹到 ±π/2：掠射面上的远处同平面样本角度可超过 90°，
/// 提前夹掉会截短可见半球，把平坦地面误判成变暗（GTAO「平面必须恒为 1」）。
float gtaoMarchWing(float3 P, float3 V, float3 sliceDir, float2 dir2D, float sign,
    float radius, float rPx, int2 fullPx)
{
    float horizonCos = -1.0;
    const float2 fullExt = float2(push.fullExtent);
    for (uint s = 0u; s < kGtaoStepsPerWing; ++s)
    {
        const float stepPx = rPx * float(s + 1u) / float(kGtaoStepsPerWing);
        const float2 q = float2(fullPx) + dir2D * (sign * stepPx);
        if (q.x < 0.0 || q.y < 0.0 || q.x >= fullExt.x || q.y >= fullExt.y)
            continue;
        const int2 samplePx = clamp(int2(floor(q)), int2(0, 0), int2(push.fullExtent) - 1);
        // Hi-Z 粗层只用来跳过天空格，不用来重建样本位置（理由见文件头）。
        const uint mip = gtaoMipForStep(stepPx);
        const uint2 mipSize = max(push.fullExtent >> mip, uint2(1u, 1u));
        const int2 mipCoord = int2(clamp(uint2(samplePx) >> mip, uint2(0u, 0u), mipSize - 1u));
        if (g_hiZ.Load(int3(mipCoord, int(mip))).x >= kGtaoFarDepth)
            continue;
        const float sampleDepth = g_depth.Load(int3(samplePx, 0));
        if (sampleDepth >= kGtaoFarDepth)
            continue;
        const float2 sampleUv = (float2(samplePx) + 0.5) / fullExt;
        const float3 S = worldFromDepth(sampleUv, sampleDepth);
        const float3 d = S - P;
        const float dist2 = dot(d, d);
        if (dist2 <= 1e-10)
            continue;
        const float dist = sqrt(dist2);
        const float fade = saturate(2.0 * (1.0 - gtaoFalloff(dist, radius)));
        const float sampleCos = dot(d, V) / dist;
        if (sampleCos > horizonCos)
            horizonCos = lerp(sampleCos, horizonCos, fade);
    }
    return horizonCos;
}

/// 单个切片方向的可见度（含 projN 长度与 [n−π/2, n+π/2] 钳制）。
///
/// 屏幕方向 `dir2D = (cos(phi), sin(phi))` 直接映射到相机右/上方向：
/// `+x`（屏幕向右）= `+camRight`，`+y`（屏幕向下）= `-camUp`（`worldFromDepth` 的
/// ndc.y = 1 − uv.y·2）。再用 V 正交化，保证切片方向恒垂直于视角向量。
float gtaoSliceVisibility(float3 P, float3 N, float3 V, float3 camRight, float3 camUp,
    float phi, float radius, float rPx, int2 fullPx)
{
    const float2 dir2D = float2(cos(phi), sin(phi));
    const float3 rawSlice = dir2D.x * camRight - dir2D.y * camUp;
    const float3 sliceDir = normalize(rawSlice - V * dot(rawSlice, V));
    const float nCoord = dot(N, V);
    const float nSide = dot(N, sliceDir);
    const float n = clamp(atan2(nSide, nCoord), -kGtaoHalfPi, kGtaoHalfPi);
    const float projNLen = sqrt(nCoord * nCoord + nSide * nSide);
    const float cosH1 = gtaoMarchWing(P, V, sliceDir, dir2D, -1.0, radius, rPx, fullPx);
    const float cosH2 = gtaoMarchWing(P, V, sliceDir, dir2D, 1.0, radius, rPx, fullPx);
    float h1 = -acos(clamp(cosH1, -1.0, 1.0));
    float h2 = acos(clamp(cosH2, -1.0, 1.0));
    h1 = n + clamp(h1 - n, -kGtaoHalfPi, kGtaoHalfPi);
    h2 = n + clamp(h2 - n, -kGtaoHalfPi, kGtaoHalfPi);
    return gtaoIntegrateArc(h1, h2, n) * projNLen;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 px : SV_DispatchThreadID)
{
    if (px.x >= push.outExtent.x || px.y >= push.outExtent.y)
        return;
    // 逐位旁路 V4：ao.strength = 0 时 AO 附件全 1.0（与加 AO 之前逐位相同）。
    if (readAoStrength() <= 0.0)
    {
        g_aoOut[px.xy] = 1.0;
        return;
    }
    // 半分辨率像素 → 全分辨率中心像素（精确、不靠 ×2 的近似）。
    const float2 uvCenter = (float2(px.xy) + 0.5) / float2(push.outExtent);
    const int2 fullPx = clamp(int2(uvCenter * float2(push.fullExtent)), int2(0, 0),
        int2(push.fullExtent) - 1);
    const float depth = g_depth.Load(int3(fullPx, 0));
    if (depth >= kGtaoFarDepth)
    {
        g_aoOut[px.xy] = 1.0;
        return;
    }
    const float2 uv = (float2(fullPx) + 0.5) / float2(push.fullExtent);
    const float3 P = worldFromDepth(uv, depth);
    const float3 N = octDecode(g_normal.Load(int3(fullPx, 0)).xy);
    const float3 V = normalize(readSceneEyePos() - P);

    const float sceneRadius = readSsrParams().x;
    if (sceneRadius <= 0.0)
    {
        // 空场景 / bounds 未聚合：安全方向 = 全通透（与 RTAO 同口径）。
        g_aoOut[px.xy] = 1.0;
        return;
    }
    const float radius = kGtaoRadiusRadii * sceneRadius;

    // 世界半径 → 全分辨率像素半径（tanHalfFovY 从 viewProj 行向量反解，参照 ssr_trace.slang）。
    const ObjectMatrix vp = readSsrViewProj();
    // 相机右/上方向 = viewProj 前两行（列主序 c0..c2；行向量归一化给出世界空间单位向量）。
    const float3 camRightRaw = float3(vp.c0.x, vp.c1.x, vp.c2.x);
    const float3 camUpRaw = float3(vp.c0.y, vp.c1.y, vp.c2.y);
    const float camUpLen = max(length(camUpRaw), 1e-6);
    const float3 camRight = normalize(camRightRaw);
    const float3 camUp = camUpRaw / camUpLen;
    const float tanHalfFovY = 1.0 / camUpLen;
    const float viewDepth = max(sceneViewDepth(P), 1e-4);
    const float worldPerPixel = 2.0 * viewDepth * tanHalfFovY / float(push.fullExtent.y);
    const float rPx = clamp(radius / max(worldPerPixel, 1e-6), kGtaoMinRadiusPx,
        kGtaoMaxRadiusPx);

    const float angleOffset = gtaoInterleavedGradientNoise(float2(px.xy) + 0.5) * kGtaoTwoPi;
    float visibility = 0.0;
    for (uint slice = 0u; slice < kGtaoSliceCount; ++slice)
    {
        const float phi = angleOffset + (float(slice) + 0.5) * kGtaoPi
            / float(kGtaoSliceCount);
        visibility += gtaoSliceVisibility(P, N, V, camRight, camUp, phi, radius, rPx,
            fullPx);
    }
    g_aoOut[px.xy] = saturate(visibility / float(kGtaoSliceCount));
}
