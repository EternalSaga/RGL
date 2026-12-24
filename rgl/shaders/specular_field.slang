// specular_field.slang —— C3d：统一场景辐亮度场镜面探针层的**唯一运行期查询入口**。
//
// 绑定面（C2c-3/4 装槽，baking 后描述符覆写同槽）：
//   75 = atlas0（TextureCubeArray，RGBA16F，mip0 raw + 1..L−1 GGX 预滤波）
//   76 = sampler（CLAMP_TO_EDGE LINEAR / mipmap LINEAR，maxLod=20）
//   77 = header（SceneRadianceFieldHeader，64B）
//   78 = probe 表（SceneSpecularProbe[probeCount]，32B/条；atlasLayer/flags）
//   79 = 运行时回退计数（RWStructuredBuffer<SceneRadianceFieldFallbackStat>，16B）
//   80 = atlas1（第二枚 cube array；`probeIndex >= header.specularAtlasProbes` 的探针）
//
// 空间与口径：
//   · 查询点 P = 渲染相对空间世界位置（G-buffer / 水面 S 同一空间）；`RtgiParamsBlock`
//     （binding 35）的 origin/extent 也由 CPU 每帧写在同一渲染相对空间（`fillRtgiParams`
//     已减渲染原点）。探针表记录是 RT 原点空间的静态元数据；位置插值只用格子坐标与
//     `RtgiParamsBlock`，不直接消费 `SceneSpecularProbe.pos*`，因此随相机原点移动不漂。
//   · 返回矩形 = 最终辐射亮度 L（units=0，烘焙时已乘 envIntensity 并置 EnvIntensityAtBake），
//     消费者只乘自己的 BRDF 权重，**不再乘 env.intensity**；门关/未就绪/覆盖外由调用方
//     走旧 skybox 路径（那里按旧口径乘 env.intensity）。
//   · 每个 cube array slice = 一枚探针（`SceneSpecularProbe::atlasLayer / 6` 全局探针号；
//     atlas1 的块内 slice = 全局探针号 − `header.specularAtlasProbes`）。
//   · 覆盖外/未就绪都在本函数内原子计数（sampled / coverageMiss / notReady），退出收口
//     由 `reportSceneRadianceFieldFallback` 打印；不静默当天空。
//
// 三个纯数学补全（scene_radiance_field.slang）之外本文件不重写 uvw/tap/probeIndex/cube 坐标：
// 查询直接调用它们，避免第二份三线性实现。

import scene;                 // RtgiParamsBlock / readRtgiParams
import scene_radiance_field;  // Header / Probe / FallbackStat / 纯函数

[[vk::binding(75, 0)]] TextureCubeArray<float4> sceneSpecularAtlas;
[[vk::binding(76, 0)]] SamplerState sceneSpecularSampler;
[[vk::binding(77, 0)]] StructuredBuffer<SceneRadianceFieldHeader> sceneFieldHeader;
[[vk::binding(78, 0)]] StructuredBuffer<SceneSpecularProbe> sceneFieldProbes;
[[vk::binding(79, 0)]] RWStructuredBuffer<SceneRadianceFieldFallbackStat> sceneFieldFallback;
[[vk::binding(80, 0)]] TextureCubeArray<float4> sceneSpecularAtlas1;

/// 镜面场是否就绪：header 魔数/版本/Specular 位/维度自洽，且当前网格分辨率与 header
/// 探针数一致（不一致 = 场与网格不是同一份，按未就绪回落而不是贴边采错格）。
bool sceneSpecularFieldReady()
{
    const SceneRadianceFieldHeader h = sceneFieldHeader[0];
    if (h.magic != kSceneRadianceFieldMagic || h.version != kSceneRadianceFieldVersion)
        return false;
    if ((h.flags & kSceneRadianceFieldFlagSpecular) == 0u)
        return false;
    if (h.specularProbeCount == 0u || h.specularFaceSize < 2u || h.specularMipCount < 2u)
        return false;
    if (h.specularAtlasProbes == 0u || h.specularAtlasProbes > h.specularProbeCount)
        return false;
    if (h.units != kSceneRadianceFieldUnitsRadianceProjection)
        return false;
    const RtgiParamsBlock g = readRtgiParams();
    const uint3 res = uint3(uint(g.grid.y), uint(g.grid.z), uint(g.grid.w));
    if (res.x == 0u || res.y == 0u || res.z == 0u)
        return false;
    return res.x * res.y * res.z == h.specularProbeCount;
}

/// 单枚探针的 cube array 采样：按 header.specularAtlasProbes 选择 atlas0/atlas1，
/// 用探针表记录的 atlasLayer 得到全局探针号（避免消费者各自手推 split 边界）。
float3 sampleSceneSpecularProbe(uint probeIndex, float3 R, float lod,
    const SceneRadianceFieldHeader h)
{
    if (probeIndex >= h.specularProbeCount)
        return float3(0.0, 0.0, 0.0);
    const SceneSpecularProbe pr = sceneFieldProbes[probeIndex];
    if ((pr.flags & kSceneSpecularProbeFlagValid) == 0u)
        return float3(0.0, 0.0, 0.0);
    const uint globalProbe = pr.atlasLayer / kSceneSpecularCubeFaceCount;
    if (globalProbe < h.specularAtlasProbes)
    {
        return sceneSpecularAtlas.SampleLevel(sceneSpecularSampler,
            float4(R, float(globalProbe)), lod).rgb;
    }
    const uint localProbe = globalProbe - h.specularAtlasProbes;
    return sceneSpecularAtlas1.SampleLevel(sceneSpecularSampler,
        float4(R, float(localProbe)), lod).rgb;
}

/// 三线性混合查询（调用方先确认 ready + covered）：8 角格点各查一枚探针的 cube array，
/// mip LOD = roughness × (mipCount − 1)；角点探针按格子下标走 sceneRadianceFieldProbeIndex。
float3 sceneSpecularFieldRadianceTap(float3 P, float3 R, float roughness,
    const SceneRadianceFieldHeader h)
{
    const RtgiParamsBlock g = readRtgiParams();
    const uint3 res = uint3(uint(g.grid.y), uint(g.grid.z), uint(g.grid.w));
    const float3 uvw = sceneRadianceFieldUvw(P, g.origin.xyz, g.extent.xyz,
        float3(float(res.x), float(res.y), float(res.z)));
    const SceneRadianceFieldTap tap = sceneRadianceFieldTap(uvw, res);
    const float lod = sceneSpecularRoughnessToLod(roughness, h.specularMipCount);
    const float3 Rn = normalize(R);
    float3 sum = float3(0.0, 0.0, 0.0);
    sum += tap.w000 * sampleSceneSpecularProbe(
        sceneRadianceFieldProbeIndex(tap.base, res), Rn, lod, h);
    sum += tap.w100 * sampleSceneSpecularProbe(
        sceneRadianceFieldProbeIndex(tap.base + int3(1, 0, 0), res), Rn, lod, h);
    sum += tap.w010 * sampleSceneSpecularProbe(
        sceneRadianceFieldProbeIndex(tap.base + int3(0, 1, 0), res), Rn, lod, h);
    sum += tap.w110 * sampleSceneSpecularProbe(
        sceneRadianceFieldProbeIndex(tap.base + int3(1, 1, 0), res), Rn, lod, h);
    sum += tap.w001 * sampleSceneSpecularProbe(
        sceneRadianceFieldProbeIndex(tap.base + int3(0, 0, 1), res), Rn, lod, h);
    sum += tap.w101 * sampleSceneSpecularProbe(
        sceneRadianceFieldProbeIndex(tap.base + int3(1, 0, 1), res), Rn, lod, h);
    sum += tap.w011 * sampleSceneSpecularProbe(
        sceneRadianceFieldProbeIndex(tap.base + int3(0, 1, 1), res), Rn, lod, h);
    sum += tap.w111 * sampleSceneSpecularProbe(
        sceneRadianceFieldProbeIndex(tap.base + int3(1, 1, 1), res), Rn, lod, h);
    return sum;
}

/// 唯一运行期镜面查询入口：返回 true = 场就绪且 P 在 AABB 内（radiance = 预滤波 L，
/// 已含烘焙 envIntensity，消费者不再乘）；false = 调用方必须回落旧 env 路径。
/// 三种结果都在 binding 79 原子累加，退出收口出声。
bool sceneSpecularFieldRadiance(float3 P, float3 R, float roughness, out float3 radiance)
{
    radiance = float3(0.0, 0.0, 0.0);
    if (!sceneSpecularFieldReady())
    {
        InterlockedAdd(sceneFieldFallback[0].notReady, 1u);
        return false;
    }
    const SceneRadianceFieldHeader h = sceneFieldHeader[0];
    const RtgiParamsBlock g = readRtgiParams();
    if (!sceneRadianceFieldCovers(P, g.origin.xyz, g.extent.xyz))
    {
        InterlockedAdd(sceneFieldFallback[0].coverageMiss, 1u);
        return false;
    }
    InterlockedAdd(sceneFieldFallback[0].sampled, 1u);
    radiance = sceneSpecularFieldRadianceTap(P, R, roughness, h);
    return true;
}
