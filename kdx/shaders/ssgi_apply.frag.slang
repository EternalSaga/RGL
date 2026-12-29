// ssgi_apply.frag.slang —— SSGI（docs/ssgi_gtao_plan.md §7 步骤 3，批 3A）：全分辨率
// 联合双边上采样 + 预乘加色合入 `scene_hdr`。
//
// ## 形态
// 半分辨率 `ssgi_filtered`（= 时域+空间滤波后的 `ssgi_raw`，`.rgb = 入射漫反射辐照度 / π`）经 3×3 联合双边滤波升采样（空间高斯 ×
// 相对视深 × 法线 `pow(..., 8)`），乘本像素 `MaterialLobes.diffuseBase`（金属/镜面自动为 0，
// 满足 V11；**绝不碰 `specBase`**）与 `aoOnGi = lerp(1, ao, ao.strength)`，以 alpha = 0 的
// 预乘形态返回 —— 硬件 blend（state = ssgi_apply：colorBlend + premultipliedBlend）把 rgb
// 加色到 `scene_hdr.rgb`，且 `dst.a' = dst.a × (1 − src.a) + src.a = dst.a` 不改 alpha。
//
// ## 早退
// 天空（`depth >= 0.9999` 或 `dot(P,P) < 1e-10`）或 `MaterialClass::Unlit` 返回
// `float4(0, 0, 0, 0)`（加色零贡献；与 light.frag 的 unlit 分支同口径：unlit 不参与 GI）。
//
// ## 绑定面
//
//   4 = depthTex（全分辨率主深度，pointSampler）
//   5 = pointSampler（点采样，深度不可过滤）
//   6 = albedoTex（G-buffer albedo）
//   7 = normalTex（G-buffer oct 法线）
//   8 = positionTex（G-buffer 世界位置，.w = objectIndex）
//   9 = metalRoughTex（G-buffer .r=metal .g=rough）
//  10 = emissiveTex（G-buffer emissive，.a = MaterialClass tag）
//  11 = aoTex（R8 ao 附件）
//  12 = ssgiRawTex（半分辨率 ssgi_filtered：时域+空间滤波后的 SSGI，Load 3×3）
//  22..74 scene 段（import scene）+ 54 材质扩展表（import scene_tables）

import scene;
import scene_tables;     // readObjectMaterialExt（binding 54）
import pbr;              // canonicalFromExt / deriveObjectLobes 唯一派生入口
import material_class;   // MaterialClass 具名谓词
import material_lobes;   // MaterialLobes 类型（pbr 的派生返回类型）

[[vk::binding(4, 0)]] Texture2D<float> depthTex;
[[vk::binding(5, 0)]] SamplerState pointSampler;
[[vk::binding(6, 0)]] Texture2D<float4> albedoTex;
[[vk::binding(7, 0)]] Texture2D<float2> normalTex;
[[vk::binding(8, 0)]] Texture2D<float4> positionTex;
[[vk::binding(9, 0)]] Texture2D<float4> metalRoughTex;
[[vk::binding(10, 0)]] Texture2D<float4> emissiveTex;
[[vk::binding(11, 0)]] Texture2D<float> aoTex;
[[vk::binding(12, 0)]] Texture2D<float4> ssgiRawTex;

static const float kSsgiApplyFarDepth = 0.9999;
static const float kSsgiApplySpatialSigma = 1.0;
static const float kSsgiApplyDepthSigma = 20.0;
static const float kSsgiApplyNormalPower = 8.0;

struct SsgiApplyInput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

[shader("fragment")]
float4 main(SsgiApplyInput input) : SV_Target
{
    const uint2 fullSize = readSceneRenderSize();
    const int2 fullMax = int2(fullSize) - 1;
    const int2 fullPx = clamp(int2(input.position.xy), int2(0, 0), fullMax);
    const float depth = depthTex.SampleLevel(pointSampler, input.uv, 0.0);
    if (depth >= kSsgiApplyFarDepth)
        return float4(0.0, 0.0, 0.0, 0.0);
    const float4 posSample = positionTex.Load(int3(fullPx, 0));
    const float3 P = posSample.xyz;
    if (dot(P, P) < 1e-10)
        return float4(0.0, 0.0, 0.0, 0.0);
    const float4 emis = emissiveTex.Load(int3(fullPx, 0));
    const MaterialClass mc = MaterialClass(uint(emis.a + 0.5));
    if (mc.isUnlit())
        return float4(0.0, 0.0, 0.0, 0.0);

    const float3 albedo = albedoTex.Load(int3(fullPx, 0)).rgb;
    const float3 N = octDecode(normalTex.Load(int3(fullPx, 0)).xy);
    const float4 mr = metalRoughTex.Load(int3(fullPx, 0));
    float metallic = clamp(mr.r, 0.0, 1.0);
    const float roughness = clamp(mr.g, 0.04, 1.0);
    if (mc.forcesDielectric())
        metallic = 0.0;
    const ObjectMaterialExt ext = readObjectMaterialExt(uint(posSample.w + 0.5));
    const MaterialLobes lobes = deriveObjectLobes(
        canonicalFromExt(albedo, metallic, roughness, emis.rgb, ext), ext);

    // 3×3 联合双边上采样（权重 = 空间高斯 × 相对线性视深 × 法线 ^8）。
    const float viewZ = sceneViewDepth(worldFromDepth(input.uv, depth));
    uint rawW = 0u;
    uint rawH = 0u;
    uint rawLevels = 0u;
    ssgiRawTex.GetDimensions(0u, rawW, rawH, rawLevels);
    rawW = max(rawW, 1u);
    rawH = max(rawH, 1u);
    const int2 rawMax = int2(rawW, rawH) - 1;
    const float2 fullUv = (float2(fullPx) + 0.5) / float2(fullSize);
    const int2 rawCenter = clamp(int2(floor(fullUv * float2(rawW, rawH))), int2(0, 0), rawMax);
    const float3 centerRaw = ssgiRawTex.Load(int3(rawCenter, 0)).rgb;

    float3 sum = float3(0.0, 0.0, 0.0);
    float total = 0.0;
    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            const int2 off = int2(dx, dy);
            const int2 c = clamp(rawCenter + off, int2(0, 0), rawMax);
            const float2 offF = float2(off);
            const float wSpatial = exp(-dot(offF, offF)
                / (2.0 * kSsgiApplySpatialSigma * kSsgiApplySpatialSigma));
            const float2 rawUv = (float2(c) + 0.5) / float2(rawW, rawH);
            const int2 fullCoord = clamp(int2(floor(rawUv * float2(fullSize))), int2(0, 0),
                fullMax);
            const float neighborDepth = depthTex.SampleLevel(pointSampler, rawUv, 0.0);
            if (neighborDepth >= kSsgiApplyFarDepth)
                continue;
            const float neighborViewZ = sceneViewDepth(worldFromDepth(rawUv, neighborDepth));
            const float relDepth = abs(neighborViewZ - viewZ) / max(viewZ, 1e-4);
            const float wDepth = exp(-relDepth * kSsgiApplyDepthSigma);
            const float3 neighborN = octDecode(normalTex.Load(int3(fullCoord, 0)).xy);
            const float wNormal = pow(max(dot(N, neighborN), 0.0), kSsgiApplyNormalPower);
            const float w = wSpatial * wDepth * wNormal;
            sum += ssgiRawTex.Load(int3(c, 0)).rgb * w;
            total += w;
        }
    }
    const float3 irradianceOverPi = total <= 1e-4 ? centerRaw : sum / total;
    const float aoOnGi = lerp(1.0, aoTex.Load(int3(fullPx, 0)).r, readAoStrength());
    return float4(irradianceOverPi * lobes.diffuseBase * aoOnGi, 0.0);
}
