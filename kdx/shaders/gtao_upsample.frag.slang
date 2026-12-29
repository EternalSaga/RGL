// gtao_upsample.frag.slang —— GTAO 全分辨率**联合双边滤波升采样**（docs/ssgi_gtao_plan.md
// 阶段 2）：读半分辨率 `gtao_raw` + 全分辨率 depth / G-buffer oct 法线，写同一张 R8 `ao`
// 附件（复用 base `ao` pass 的输出与施加点）。
//
// ## 为什么是联合双边而不是双线性
//
// 半分辨率 texel 覆盖 2×2 全像素，双线性不过问深度/法向 ⟹ 几何边缘把前景/背景 AO 混在
// 一起（轮廓渗色）。权重 = 空间高斯 × 相对深度权重 × 法线点积权重 `pow(max(dot(N, N_s),0), 8)`；
// 权重和过小（全被拒）回退中心值，不除零。
//
// ## 逐位旁路 V4
//
// `readAoStrength() <= 0` 或天空像素（`depth >= 0.9999`）直接返回 1.0（与 rtao / ao_apply
// 同一条旁路语义：AO 附件全 1.0、成片与不开 AO 逐位相同）。
//
// ## 绑定面
//
//   4 = depthTex（全分辨率主深度，point sampler）
//   5 = pointSampler（深度不可过滤）
//   6 = normalTex（G-buffer oct 法线，Load）
//   7 = gtaoRawTex（半分辨率 gtao_raw，Load 3×3）
//  22 = sceneHeader（import scene 带出：worldFromDepth / octDecode / readAoStrength /
//       readSceneRenderSize）

import scene;

[[vk::binding(4, 0)]] Texture2D<float> depthTex;
[[vk::binding(5, 0)]] SamplerState pointSampler;
[[vk::binding(6, 0)]] Texture2D<float2> normalTex;
[[vk::binding(7, 0)]] Texture2D<float> gtaoRawTex;

static const float kGtaoUpsampleFarDepth = 0.9999;
// 空间高斯 σ = 1 半 texel（3×3 核的常规口径）。
static const float kGtaoSpatialSigma = 1.0;
// 相对深度权重强度（线性视深口径）：相对视深差 1/kDepthSigma 处衰减到 e^-1
// （kGtaoDepthSigma = 20.0 ⟹ 差 5% 视深衰减到 e^-1；非线性 NDC 深度在中远处全挤在
// 0.98..0.999，会让深度权重失效，所以中心/邻居都先 worldFromDepth → sceneViewDepth）。
static const float kGtaoDepthSigma = 20.0;
// 法线权重指数（^8 = 常规 joint bilateral 口径，强拒跨面邻居）。
static const float kGtaoNormalPower = 8.0;

struct GtaoUpsampleInput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;   // light.mesh 透传的 framebuffer 对齐 uv（1:1）
};

[shader("fragment")]
float main(GtaoUpsampleInput input) : SV_Target
{
    // 逐位旁路 V4：强度 = 0 时输出 1.0（与 rtao.frag.slang 同一条早退）。
    if (readAoStrength() <= 0.0)
        return 1.0;
    const float depth = depthTex.Sample(pointSampler, input.uv).r;
    if (depth >= kGtaoUpsampleFarDepth)
        return 1.0;
    const float viewZ = sceneViewDepth(worldFromDepth(input.uv, depth));

    const uint2 fullSize = readSceneRenderSize();
    const int2 fullMax = int2(fullSize) - 1;
    const int2 fullPx = clamp(int2(input.position.xy), int2(0, 0), fullMax);
    const float3 N = octDecode(normalTex.Load(int3(fullPx, 0)).xy);

    uint rawW = 0u;
    uint rawH = 0u;
    uint rawLevels = 0u;
    gtaoRawTex.GetDimensions(0u, rawW, rawH, rawLevels);
    rawW = max(rawW, 1u);
    rawH = max(rawH, 1u);
    const int2 rawMax = int2(rawW, rawH) - 1;

    // 全分辨率像素 → 它所在/最近的半分辨率 texel（半缩放时 floor((p+0.5)/2)）。
    const float2 fullUv = (float2(fullPx) + 0.5) / float2(fullSize);
    const int2 rawCenter = clamp(int2(floor(fullUv * float2(rawW, rawH))), int2(0, 0), rawMax);
    const float centerRaw = gtaoRawTex.Load(int3(rawCenter, 0));

    float sum = 0.0;
    float total = 0.0;
    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            const int2 off = int2(dx, dy);
            const int2 c = clamp(rawCenter + off, int2(0, 0), rawMax);
            const float2 offF = float2(off);
            const float wSpatial = exp(-dot(offF, offF)
                / (2.0 * kGtaoSpatialSigma * kGtaoSpatialSigma));
            const float2 rawUv = (float2(c) + 0.5) / float2(rawW, rawH);
            const int2 fullCoord = clamp(int2(floor(rawUv * float2(fullSize))), int2(0, 0),
                fullMax);
            const float neighborDepth = depthTex.Sample(pointSampler, rawUv).r;
            if (neighborDepth >= kGtaoUpsampleFarDepth)
                continue;
            // 相对线性视深差（除以中心视深；近/远平面都同口径）。
            const float neighborViewZ = sceneViewDepth(worldFromDepth(rawUv, neighborDepth));
            const float relDepth = abs(neighborViewZ - viewZ) / max(viewZ, 1e-4);
            const float wDepth = exp(-relDepth * kGtaoDepthSigma);
            const float3 neighborN = octDecode(normalTex.Load(int3(fullCoord, 0)).xy);
            const float wNormal = pow(max(dot(N, neighborN), 0.0), kGtaoNormalPower);
            const float w = wSpatial * wDepth * wNormal;
            sum += gtaoRawTex.Load(int3(c, 0)) * w;
            total += w;
        }
    }
    // 权重和过小（光照/法线全拒）回退中心值，不除零。
    const float ao = total <= 1e-4 ? centerRaw : sum / total;
    return saturate(ao);
}
