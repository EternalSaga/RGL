// static_point_shadow.slang —— 静态点光八面体阴影图集的契约与采样（docs/raster_di_plan.md 阶段 2 批 2A）。
//
// ## 契约
// - `StaticPointShadowEntry`（16B scalar layout）经 `static_point_shadow_schema.lua` 反射成
//   C++ 同名 struct；`layer < 0` = 无静态阴影图（动态灯 / 定向光 / 未启用），采样恒返回 1.0。
// - 绑定 82/83/84 全仓原先空闲：82 = 图集 `Texture2DArray<float>`（`R16_UNORM`），
//   83 = sampler，84 = `StructuredBuffer<StaticPointShadowEntry>`（按前向灯下标排布）。
// - 八面体映射（Cigolle 2014 标准单位八面体）与 `kdx/base/render_math/static_point_shadow_math.cppm`
//   **同一式**（CPU 参考是单测锚，两侧必须同步改）。
//
// 绑定号避让 scene.slang 的 22 起整号段与 lights(24/81) / specular_field(75..80)；
// 消费方（pbr.slang）只经 `sampleStaticPointShadow` 读取，动态点光由调用方用
// `isGpuLightDynamic` 严格跳过，绝不读静态缓存。

struct StaticPointShadowEntry
{
    int layer;         // >= 0 为在 staticPointShadowAtlas 中的数组层；< 0 表示无静态阴影图（动态灯/定向光/未启用）
    float normalBias;  // 世界空间法线防自遮挡抬升（米）
    float invRange;    // 1.0 / range
    float atlasRes;    // 单层分辨率（如 256.0）
};

// 打包深度字（stride 4B）：烘焙 pass 的 `RWStructuredBuffer<StaticPointShadowPackedWord>` 元素。
// 低 16 位 = 偶像素 `px & ~1`、高 16 位 = 奇像素，每字装横向相邻两个 uint16 归一化深度
// （一一对应逐像素线程定位 ⟹ 免原子打包；R4 stride 对账要求元素类型进反射契约）。
struct StaticPointShadowPackedWord
{
    uint packed;
};

[[vk::binding(82, 0)]] Texture2DArray<float> staticPointShadowAtlas;
[[vk::binding(83, 0)]] SamplerState staticPointShadowSampler;
[[vk::binding(84, 0)]] StructuredBuffer<StaticPointShadowEntry> staticPointShadowMeta;

/// 单位八面体方向 → 图集 uv（与 CPU `staticPointOctEncode` 逐式一致；零向量回落 +Z）。
export float2 staticPointOctEncode(float3 dir)
{
    const float len = length(dir);
    dir = (len > 1e-8) ? (dir / len) : float3(0.0, 0.0, 1.0);
    float3 p = dir / (abs(dir.x) + abs(dir.y) + abs(dir.z));
    if (p.z < 0.0)
        p.xy = (1.0 - abs(p.yx)) * select(p.xy >= 0.0, 1.0, -1.0);
    return p.xy * 0.5 + 0.5;
}

/// 图集 uv → 单位八面体方向（与 CPU `staticPointOctDecode` 逐式一致）。
export float3 staticPointOctDecode(float2 uv)
{
    const float2 f = uv * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    const float t = max(-n.z, 0.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}

/// 采样单盏静态点光的八面体阴影图集（3×3 PCF 柔化；无图/越界返回 1.0 不压暗）。
/// @param lightIndex 前向灯数组下标（= `staticPointShadowMeta` 下标）
/// @param lightPos   灯位置（世界/渲染相对，与 `P` 同空间）
/// @param P          接收点位置
/// @param N          接收点世界法向（单位）
/// @return 可见度 ∈ [0, 1]（1.0 = 可见/旁路，0.0 = 完全遮挡）
export float sampleStaticPointShadow(uint lightIndex, float3 lightPos, float3 P, float3 N)
{
    uint metaCount = 0u;
    uint metaStride = 0u;
    staticPointShadowMeta.GetDimensions(metaCount, metaStride);
    if (lightIndex >= metaCount)
        return 1.0;
    const StaticPointShadowEntry e = staticPointShadowMeta[lightIndex];
    if (e.layer < 0 || e.atlasRes <= 1.0)
        return 1.0;

    const float3 pBias = P + N * e.normalBias;
    const float3 toP = pBias - lightPos;
    const float dist = length(toP);
    const float normDist = dist * e.invRange;
    if (normDist >= 1.0)
        return 0.0;

    const float3 dir = toP / max(dist, 1e-4);
    const float2 uv = staticPointOctEncode(dir);
    const float texel = 1.0 / e.atlasRes;
    const float depthBias = max(0.004, 1.5 / e.atlasRes);

    float vis = 0.0;
    for (int dy = -1; dy <= 1; ++dy)
    {
        for (int dx = -1; dx <= 1; ++dx)
        {
            const float2 tapUv = saturate(uv + float2(dx, dy) * texel);
            const float stored = staticPointShadowAtlas.SampleLevel(
                staticPointShadowSampler, float3(tapUv, float(e.layer)), 0.0);
            vis += (stored + depthBias >= normDist) ? 1.0 : 0.0;
        }
    }
    return vis / 9.0;
}
