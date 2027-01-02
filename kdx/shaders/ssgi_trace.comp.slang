// ssgi_trace.comp.slang —— SSGI（docs/ssgi_gtao_plan.md §7 步骤 3，批 3A）：半分辨率屏幕
// 空间 GI trace，写 `ssgi_raw`（rgba16_sfloat 半分辨率）：`.rgb = 入射漫反射辐照度 / π`，
// `.a = 屏幕命中率 ∈ [0, 1]`。
//
// ## 接口边界（给未来 `di.raster` 留口）
// 命中着色**只读** `g_sceneHdr`（light pass 写出的 opaque HDR 色图）：绝不绑 `rtgi_di_out`、
// 不假设 DI 走 ReSTIR —— 直接光走哪条 `di` 槽由 `scene_hdr` 自然带下来。
//
// ## 算法
// 半分辨率像素映射到全分辨率中心像素；天空早退写 0。重建世界点 P、法线 N；每像素发射
// K=4 条确定性余弦加权半球射线（只吃像素坐标 + 射线序号的整数 hash，不吃墙钟/帧号 ⟹
// V7 确定性）。屏幕空间 Hi-Z 分层步进：共享 `g_hiZ` 的 `.x = minDepth` 只用于跳过
// 「射线点还在该格所有表面之前」的空格，候选点下到全分辨率深度做 `ssgiThicknessHit`
// 精确判定（粗层 minDepth 可能来自邻像素，直接拿它判厚度会漏掉大量真实命中），再按命中面
// 法线点积拒收背面；拒绝出屏 / 天空 / 过近自交。命中取 `g_sceneHdr` 的 `.rgb`（萤火虫软
// 限幅 32.0）；miss（出屏 / 超距 / 未命中）回落**统一场景辐亮度场**（`rtgiVolumeFieldIrradiance`
// + 独立自发光场）：当灯具点光已作为直接光走 DI（`reservedGi0.y > 0.5`）且体场已并入
// 自发光时，先扣掉独立自发光场 `E_emissive`，避免同一份自发光直射在 DI 与 GI 双计；体场
// 未就绪才显式回退天空 `irradianceSH(N)`。两者都经 `rtgi_units::toRadiance` 统一成 `E / π` 口径。
//
// 数学定义与 `kdx/base/render_math/ssgi_math.cppm` 同一式（CPU 参考是单测锚，两侧必须同步改）。
//
// ## 绑定面
//
//   0 = g_sceneHdr（全分辨率 opaque HDR 色图，Load）
//   1 = g_depth（全分辨率主深度，Load）
//   2 = g_hiZ（共享 Hi-Z 金字塔，Load 指定 mip，`.x = minDepth`）
//   3 = g_normal（G-buffer oct 法线，Load）
//   4 = g_ssgiOut（半分辨率 ssgi_raw，只写）
//  22 = sceneHeader / 27 = sceneIrradiance / 31 = sceneSsr（import scene 带出：
//       worldFromDepth / octDecode / sceneViewDepth / uvFromClip / readSsrParams /
//       readSsrViewProj / readSceneEyePos / irradianceSH / readRtgiParams）
//  35 = rtgiParams
//  36..44 = rtgiGrid0..8 / 45 = rtgiGridSampler / 64..72 = rtgiEmissiveGrid0..8
//       （import rtgi_volume_field 带出）

import scene;
import rtgi_units;          // toRadiance(E)：E / π 的唯一出处
import rtgi_volume_field;   // 统一场景辐亮度场（漫反射 SH9 + 自发光 SH9，binding 36..45 / 64..72）

struct SsgiTracePush
{
    uint2 outExtent;   // 半分辨率输出尺寸（越界守卫）
    uint2 fullExtent;  // 全分辨率渲染网格尺寸（半↔全坐标映射与 Hi-Z mip 尺寸）
    uint  frameIndex;  // 渲染帧号（只吃确定性相位，不吃墙钟 ⟹ V7）
    uint  pad;         // 保留（24B 布局占位）
};

[[vk::push_constant]] SsgiTracePush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_sceneHdr;
[[vk::binding(1, 0)]] Texture2D<float> g_depth;
[[vk::binding(2, 0)]] Texture2D<float2> g_hiZ;
[[vk::binding(3, 0)]] Texture2D<float2> g_normal;
[[vk::binding(4, 0)]] RWTexture2D<float4> g_ssgiOut;

// 形态常量（与 kdx/base/render_math/ssgi_math.cppm 同式；尺度锚 = SceneBounds.radius）。
static const uint kSsgiRayCount = 4u;
static const uint kSsgiMaxSteps = 20u;
static const uint kSsgiMaxMip = 5u;
static const float kSsgiFarDepth = 0.9999;
static const float kSsgiMaxDistRadii = 0.08;
static const float kSsgiMinMaxDist = 0.5;
static const float kSsgiLiftRadii = 0.0005;
static const float kSsgiThicknessRadii = 0.005;
// 线性视深厚度下限（米；与 kdx/base/render_math/ssgi_math.cppm::ssgiThickness 同式）：室内
// sceneRadius≈17.7m 时 0.005×R≈8.9cm，桌面/椅腿这类 3–5cm 薄件在 1.42m 射线上很容易
// 跨过却又在厚度带外；0.30m 带配合背面拒收兜住中近距家具（外景 0.585m 本来就更大）。
static const float kSsgiMinThickness = 0.30;
static const float kSsgiFireflyClamp = 32.0;

/// 余弦加权半球（与 ssgi_math::ssgiCosineHemisphere 同一式）。
float3 ssgiCosineHemisphere(float u1, float u2)
{
    const float c = saturate(u1);
    const float r = sqrt(c);
    const float phi = 2.0 * brdfPi() * u2;
    const float z = sqrt(max(0.0, 1.0 - c));
    return float3(r * cos(phi), r * sin(phi), z);
}

/// 厚度命中判据（与 ssgi_math::ssgiThicknessHit 同一式）。
bool ssgiThicknessHit(float rayViewZ, float sceneViewZ, float thickness)
{
    return rayViewZ >= sceneViewZ && rayViewZ <= sceneViewZ + thickness;
}

/// 最大射线距离（与 ssgi_math::ssgiMaxRayDistance 同一式）。
float ssgiMaxRayDistance(float sceneRadius)
{
    if (sceneRadius <= 0.0)
        return 0.0;
    return max(sceneRadius * kSsgiMaxDistRadii, kSsgiMinMaxDist);
}

/// 时域抖动相位：与 kdx/base/render_math/ssgi_math.cppm::ssgiTemporalAzimuthOffset 逐式一致。
/// 只吃帧号（不吃随机设备/墙钟）⟹ 跨进程/逐帧可复现（V7）。
float ssgiTemporalAzimuthOffset(uint frameIndex)
{
    const uint phase = frameIndex % 16u;
    const float t = float(phase) * 0.61803398875;
    return (t - floor(t)) * 2.0 * brdfPi();
}

/// 整数 hash（纯函数，只吃输入值）。
uint ssgiHashU32(uint x)
{
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

/// 确定性二维随机数（像素坐标 + 射线序号；不吃墙钟/帧号 ⟹ V7）。
float2 ssgiRaySeed(uint2 px, uint rayIndex)
{
    const uint h = ssgiHashU32(px.x * 1973u + px.y * 9277u + rayIndex * 26699u + 0x9e3779b9u);
    const uint h2 = ssgiHashU32(h ^ 0x85ebca6bu);
    return float2(float(h & 0xFFFFFFu) / 16777216.0,
        float(h2 & 0xFFFFFFu) / 16777216.0);
}

/// 法向 N 的正交切基（z 轴 = N）。
void ssgiOrthonormalBasis(float3 N, out float3 T, out float3 B)
{
    const float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    T = normalize(cross(up, N));
    B = cross(N, T);
}

/// miss 回落：统一场景辐亮度场（漫反射 SH9 + 自发光 SH9，防双计口径与 rtgi.slang 一致）；
/// 仅体场未就绪时显式回退天空 `irradianceSH(N)`。两者都回到 `E / π` 口径。
float3 ssgiFallbackRadiance(float3 P, float3 N)
{
    if (rtgiVolumeFieldReady())
    {
        float3 E = rtgiVolumeFieldIrradiance(P, N);
        if (rtgiEmissiveFieldReady())
        {
            const float3 Eem = rtgiEmissiveFieldIrradiance(P, N);
            if (rtgiVolumeIncludesEmissive())
            {
                // 灯具点光已作为直接光走 DI 时，体场里的自发光一次弹射项会与 DI 双计。
                if (readRtgiParams().reservedGi0.y > 0.5)
                    E = max(E - Eem, float3(0.0, 0.0, 0.0));
            }
            else if (readRtgiParams().reservedGi0.y < 0.5)
                E += Eem;
        }
        return toRadiance(E);
    }
    return toRadiance(irradianceSH(N));
}

/// 屏幕空间 Hi-Z 分层步进：命中 = true 并回填全分辨率命中像素；miss = false。
///
/// `minHitT` 拒绝过近自交（起点已沿法线抬升 `lift`，再拒前 `lift×2` 的命中）。
bool ssgiMarchHiZ(Texture2D<float> depthTex, Texture2D<float2> hiZTex,
    Texture2D<float2> normalTex, ObjectMatrix vp,
    float3 O, float3 dir, float maxDist, float thickness, float minHitT, uint2 fullExtent,
    out int2 hitPx)
{
    hitPx = int2(0, 0);
    const float4 C0 = mulM(vp, float4(O, 1.0));
    const float4 Cd = mulM(vp, float4(dir, 0.0));
    if (C0.w <= 1e-5)
        return false;
    const float2 fullSize = float2(fullExtent);
    const float stepWorld = maxDist / float(kSsgiMaxSteps);
    for (uint s = 0u; s < kSsgiMaxSteps; ++s)
    {
        const float t = float(s + 1u) * stepWorld;
        if (t > maxDist)
            break;
        const float4 C = C0 + Cd * t;
        if (C.w <= 1e-5)
            return false;
        const float2 uv = uvFromClip(C);
        if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
            return false;
        const int2 px = clamp(int2(uv * fullSize), int2(0, 0), int2(fullExtent) - 1);
        // 步距决定 Hi-Z mip（粗跳）；步距由相邻投影点的像素位移导出。
        const float2 uvNext = uvFromClip(C0 + Cd * (t + stepWorld));
        const float2 deltaPx = abs(uvNext - uv) * fullSize;
        const float stepPx = max(deltaPx.x, deltaPx.y);
        const uint mip = uint(clamp(floor(log2(max(stepPx, 1.0))), 0.0, float(kSsgiMaxMip)));
        const uint2 mipSize = max(fullExtent >> mip, uint2(1u, 1u));
        const int2 mipCoord = int2(clamp(uint2(px) >> mip, uint2(0u, 0u), mipSize - 1u));
        const float minDepth = hiZTex.Load(int3(mipCoord, int(mip))).x;
        if (minDepth >= kSsgiFarDepth)
            continue;
        // 粗层只用 minDepth 排除「射线点还在该格所有表面之前」的空格；不能拿粗层
        // minDepth 直接做厚度判定——格子里的最近表面可能属于邻像素，会把真实候选
        // 整批拒掉。候选一律下到全分辨率深度精确判定。
        if (C.w < minDepth || t <= minHitT)
            continue;
        const float fullDepth = depthTex.Load(int3(px, 0));
        if (fullDepth >= kSsgiFarDepth)
            continue;
        const float2 fullUv = (float2(px) + 0.5) / fullSize;
        const float hitViewZ = sceneViewDepth(worldFromDepth(fullUv, fullDepth));
        if (!ssgiThicknessHit(C.w, hitViewZ, thickness))
            continue;
        // 背面拒收（docs/ssgi_gtao_plan.md §4.2）：命中面法向必须朝向接收点/射线来向。
        const float3 hitN = octDecode(normalTex.Load(int3(px, 0)).xy);
        if (dot(hitN, dir) >= 0.0)
            continue;
        hitPx = px;
        return true;
    }
    return false;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 px : SV_DispatchThreadID)
{
    if (px.x >= push.outExtent.x || px.y >= push.outExtent.y)
        return;
    const float2 uvCenter = (float2(px.xy) + 0.5) / float2(push.outExtent);
    const int2 fullPx = clamp(int2(uvCenter * float2(push.fullExtent)), int2(0, 0),
        int2(push.fullExtent) - 1);
    const float depth = g_depth.Load(int3(fullPx, 0));
    if (depth >= kSsgiFarDepth)
    {
        g_ssgiOut[px.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    const float sceneRadius = readSsrParams().x;
    const float maxDist = ssgiMaxRayDistance(sceneRadius);
    if (maxDist <= 0.0)
    {
        g_ssgiOut[px.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    const float2 uv = (float2(fullPx) + 0.5) / float2(push.fullExtent);
    const float3 P = worldFromDepth(uv, depth);
    const float3 N = octDecode(g_normal.Load(int3(fullPx, 0)).xy);
    const float lift = max(sceneRadius * kSsgiLiftRadii, 1e-4);
    const float thickness = max(sceneRadius * kSsgiThicknessRadii, kSsgiMinThickness);
    const float minHitT = max(lift * 2.0, 1e-4);
    const ObjectMatrix vp = readSsrViewProj();
    const float3 O = P + N * lift;
    float3 T;
    float3 B;
    ssgiOrthonormalBasis(N, T, B);

    float3 accum = float3(0.0, 0.0, 0.0);
    uint hitCount = 0u;
    const float azimuthOffset = ssgiTemporalAzimuthOffset(push.frameIndex);
    for (uint k = 0u; k < kSsgiRayCount; ++k)
    {
        const float2 seed = ssgiRaySeed(uint2(fullPx), k);
        // 半球方位角加上确定性时间相位偏移（余弦半球 phi = 2π·u2）。
        const float u2 = frac(seed.y + azimuthOffset / (2.0 * brdfPi()));
        const float3 localDir = ssgiCosineHemisphere(seed.x, u2);
        const float3 dir = normalize(T * localDir.x + B * localDir.y + N * localDir.z);
        int2 hitPx;
        if (ssgiMarchHiZ(g_depth, g_hiZ, g_normal, vp, O, dir, maxDist, thickness, minHitT,
                push.fullExtent, hitPx))
        {
            const float3 rad = min(g_sceneHdr.Load(int3(hitPx, 0)).rgb,
                float3(kSsgiFireflyClamp, kSsgiFireflyClamp, kSsgiFireflyClamp));
            accum += rad;
            ++hitCount;
        }
        else
        {
            accum += ssgiFallbackRadiance(P, N);
        }
    }
    g_ssgiOut[px.xy] = float4(accum / float(kSsgiRayCount),
        float(hitCount) / float(kSsgiRayCount));
}
