// rtgi_specular_prefilter.comp.slang —— C2c-3：镜面探针 atlas 逐级 GGX 预滤波（mip1..L−1）。
//
// 与 `env_prefilter.comp.slang` 共用**同一份零 binding GGX 数学**
// （`ggx_prefilter.slang::ggxPrefilterSample`：Hammersley/importanceSampleGGX/逐样本
// filtered importance sampling LOD、saTexel 里的 4π、a2 与视图内钳位全部单源）。差别只有：
//   · 源是 `TextureCubeArray<float4>`（atlas 层 = probe×6+face；采样坐标 = float4(dir, layer)）；
//   · roughness = level/(mipLevels−1) 与 mip LOD 映射仍与 env 同口径；
//   · sampler 是专用 CLAMP_TO_EDGE LINEAR/mipmap-LINEAR（cube 视图要求 CLAMP；maxLod 覆盖全链）；
//   · 源视图起点 = srcBaseMip > level（或末两级特殊视图），**视图结构上看不到正在写的 mip**
//     ⟹ 同一 dispatch 内读不到自身（沿用 env 的 srcBaseMip 防自引用）。
//
// binding 0 = 源 `TextureCubeArray<float4>`（resource heap，sampled、General 布局，baseMip=
//              srcBaseMip、levelCount=srcCount、layerCount=6×probeCount）
// binding 1 = 目标 mip storage 视图（RWTexture2DArray，General）
// binding 2 = sampler（sampler heap）
// push = { level, mipLevels, faceSize, srcFaceSize, srcBaseMip, sampleCount }（24B）。

import ggx_prefilter;        // 逐样本 GGX 预滤波共享数学
import scene_radiance_field; // sceneRadianceFieldCubeFaceDir（cube 面方向唯一表）

[[vk::binding(0)]] TextureCubeArray<float4> g_prefilterSrc;
[[vk::binding(1)]] RWTexture2DArray<float4> g_prefilterDst;
[[vk::binding(2)]] SamplerState g_prefilterSampler;

struct RtgiSpecularPrefilterPush
{
    uint level;           // @0   目标 mip 级（1..mipLevels−1）
    uint mipLevels;       // @4   总级数（roughness = level/(mipLevels−1)）
    uint faceSize;        // @8   目标级面边长（= max(1, srcFaceSize >> level)）
    uint srcFaceSize;     // @12  源 mip0 面边长（逐样本 LOD 的 saTexel 归一化）
    uint srcBaseMip;      // @16  源视图起始 mip（= srcView.base，与视图描述符同一 lambda）
    uint sampleCount;     // @20  每 texel 预滤波样本数（= rtgi.specular.prefilter_samples）
};
[[vk::push_constant]] RtgiSpecularPrefilterPush push;

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_DispatchThreadID)
{
    const uint fs = max(push.faceSize, 1u);
    if (gid.x >= fs || gid.y >= fs)
        return;
    const uint layer = gid.z;                 // 输出 array layer = probeLocal*6 + face
    const uint probeLocal = layer / kSceneSpecularCubeFaceCount;
    const uint face = layer % kSceneSpecularCubeFaceCount;
    const float3 N = normalize(sceneRadianceFieldCubeFaceDir(face, gid.x, gid.y, fs));
    const float3 V = N;  // 预滤波：texel 方向同时当法线与反射视向（与 env 同设定）
    const float roughness = float(push.level) / float(max(1u, push.mipLevels - 1u));
    const uint samples = max(push.sampleCount, 1u);
    float3 sum = float3(0.0, 0.0, 0.0);
    float weight = 0.0;
    for (uint i = 0u; i < samples; ++i)
    {
        GgxPrefilterSample s = ggxPrefilterSample(i, samples, N, V, roughness,
            float(push.srcFaceSize), push.mipLevels, push.srcBaseMip);
        if (s.NoL > 0.0)
        {
            sum += g_prefilterSrc.SampleLevel(g_prefilterSampler,
                float4(s.L, float(probeLocal)), s.lod).rgb * s.NoL;
            weight += s.NoL;
        }
    }
    const float3 color = weight > 0.0 ? sum / weight : float3(0.0, 0.0, 0.0);
    g_prefilterDst[uint3(gid.x, gid.y, layer)] = float4(color, 1.0);
}
