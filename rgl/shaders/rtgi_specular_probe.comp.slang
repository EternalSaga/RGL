// rtgi_specular_probe.comp.slang —— C2c-2：启动期一次性镜面探针 atlas mip0 原始辐亮度烘焙。
//
// 【这一刀交付什么】
// 对每个探针（`SceneSpecularProbe` 表，与漫反射探针同格点几何）× 6 cube 面 ×
// `faceSize×faceSize` texel × `raysPerTexel` 条射线，写 `g_specularAtlas`（mip0，RGBA16F
// cube-compatible 2DArray，层 = probe×6+face）的最终辐亮度 L。单次命中 + 命中面漫反射出射：
//   · 命中面走共享 `rtgi_hit_path.slang::rtgiTraceBakeHit`（MASK 重打 / UV + baseColor/ORM
//     采样 / 静态材质表 / wet 调制，与漫反射烘焙同一份）→ `rtgiShadeBakeHit`；
//   · 命中面优先读已安装的漫反射体场 F_k（9 枚 3D 纹理 binding 36..44 + sampler 45，
//     `fieldReady=1` 时把 E_field 当环境辐照度交给 `rtgiHitRadiance`（补命中点直接光）；
//     未就绪回落 `rtgiHitRadiance`（未遮挡天空 SH（天空表已含 envIntensity）+ 直接光 + ambient）；
//   · miss = 天空表辐亮度（天空表建表时已乘一次 envIntensity；本 shader 不再乘，
//     `skyCellOf` 与烘焙/实时共用同一查表实现，定位哨兵非 0 计数并让宿主硬失败）；
//   · 非有限 texel 用天空表兜底并置 `kSceneSpecularProbeFlagFellBackToSkybox`、原子计数
//     （`fallbackIndex`）——正常室外 miss 不置该位。
//
// 🔴 能量/单位：镜面场存**最终辐射亮度 L**（与漫反射场 units=0 同域）；`envIntensity` 已在
// 天空表建表时乘一次（miss 天空与回落分支读同一张表；体场 F_k 也已含烘焙强度），
// 置 `kSceneRadianceFieldFlagEnvIntensityAtBake`，消费者查场后**不再乘**。
// 太阳/天空双计属单独能量 A/B，第一版沿用漫反射共享命中着色并如实记 flags。
//
// 【能力边界（第一版）】
// 单次命中 + 命中面漫反射出射；无二次镜面 / 透射 / 透明混合 / 自发光 / 动态几何 / 动态灯；
// 均匀格点探针落在几何内部由 TMin/后续房间级方案处理（接受近似并记风险）。
//
// 【binding 表】
//   共享命中路径（import 带入）：0 g_tlas / 2 g_colors / 4 g_hitCounter / 11 g_instances /
//   13 g_masks / 14 g_textures / 15 g_maskStats / 17 g_wet；
//   本文件：7 g_skyBase / 8 g_skyCells / 10 g_skyUnocc / 18 g_specularAtlas / 19 g_probeFlags /
//   20 g_probes / 22 sceneHeader+24 lightArray（经 rtgi_hit_lighting 引用）/
//   36..44 g_fieldGrid0..8 / 45 g_fieldSampler。
//
// 【counter 槽约定（g_hitCounter = 4 个 RtgiProbeGridCounter）】
//   [0] 命中面材质有效次数（hits） / [1] 天空定位哨兵（skyMissIndex，宿主非 0 即拒）/
//   [2] MASK alpha-test 拒绝（maskRejectIndex） / [3] 非有限 texel 天空兜底（fallbackIndex）。

import rtgi_hit_path;         // 共享命中路径 + 8 个 binding（MASK/UV/tint/wet/出射分支）
import rtgi_probe_grid;       // RtgiProbeGridCounter / RtgiSkyBaseFace / RtgiSkyCell /
                              // RtgiProbeGridPlaneTexel / skyCellOf / kSkyLocateMiss
import scene_radiance_field;  // SceneSpecularProbe / flags / 面方向纯函数
import scene;                 // sh9Irradiance（唯一求值式）
import ggx_prefilter;         // hammersley（raysPerTexel > 1 的确定性亚 texel 分层）

[[vk::binding(7)]] StructuredBuffer<RtgiSkyBaseFace> g_skyBase;
[[vk::binding(8)]] StructuredBuffer<RtgiSkyCell> g_skyCells;
[[vk::binding(10)]] StructuredBuffer<RtgiProbeGridPlaneTexel> g_skyUnocc;
[[vk::binding(18)]] RWTexture2DArray<float4> g_specularAtlas;
[[vk::binding(19)]] RWStructuredBuffer<SceneSpecularProbeFlag> g_probeFlags;
[[vk::binding(20)]] StructuredBuffer<SceneSpecularProbe> g_probes;
[[vk::binding(36)]] Texture3D<float4> g_fieldGrid0;
[[vk::binding(37)]] Texture3D<float4> g_fieldGrid1;
[[vk::binding(38)]] Texture3D<float4> g_fieldGrid2;
[[vk::binding(39)]] Texture3D<float4> g_fieldGrid3;
[[vk::binding(40)]] Texture3D<float4> g_fieldGrid4;
[[vk::binding(41)]] Texture3D<float4> g_fieldGrid5;
[[vk::binding(42)]] Texture3D<float4> g_fieldGrid6;
[[vk::binding(43)]] Texture3D<float4> g_fieldGrid7;
[[vk::binding(44)]] Texture3D<float4> g_fieldGrid8;
[[vk::binding(45)]] SamplerState g_fieldSampler;

/// 镜面原始射线 push（124B ≤ 128B 保证上限；与 compute_push_types_generated 同源）。
struct RtgiSpecularProbePush
{
    uint  probeCount;       // @0   本批探针数（分批 dispatch 的批内上界）
    uint  faceSize;         // @4   mip0 面边长（2 的幂）
    uint  raysPerTexel;     // @8   每 texel 射线数（≥1）
    uint  instanceCount;    // @12  颜色/几何/MASK 表长度
    uint  maskRejectIndex;  // @16  MASK 拒绝计数落在 g_hitCounter 的下标（2）
    uint  skyMissIndex;     // @20  天空定位哨兵计数下标（1）
    uint  fallbackIndex;    // @24  非有限 texel 兜底计数下标（3）
    uint  rayFlags;         // @28  VkRayFlagsKHR（恒 NONE）
    float tMax;             // @32  射线远界
    uint  fieldReady;       // @36  1 = 已安装漫反射体场 F_k 可读；0 = 回落旧式命中着色
    uint  skyBaseCount;     // @40  天空表基面数（20）
    uint  skyCellsPerBase;  // @44  每基面细面数（64）
    float3 sunDirection;    // @48  主光照射方向（回落分支）
    float3 sunColor;        // @60  主光颜色×强度（回落分支）
    float3 ambient;         // @72  头区 ambient（回落分支）
    float3 fieldOrigin;     // @84  漫反射体场 AABB 下角（RT 原点空间）
    float3 fieldExtent;     // @96  漫反射体场尺寸（米）
    uint3  fieldRes;        // @108 体场每维格点数
    uint  probeBase;        // @120 本批起始探针（本 atlas 内局部下标；g_probes/g_probeFlags 同基线）
};
[[vk::push_constant]] RtgiSpecularProbePush push;

// 与 `rtgi_probe_grid.comp.slang::kGridTMin` 同一 0.1 m 自交地板（公开常量在那边是文件
// 私有，两处必须同值；改地板同时改两处——判据 = `tests/test_rtgi_bake.cppm` 的尺度用例）。
static const float kSpecularProbeTMin = 0.1;

/// 命中点漫反射体场 F_k 的辐照度 E（硬件三线性，布局/坐标口径复用 C1 纯数学）。
float3 specularFieldIrradianceAt(float3 P, float3 N)
{
    const float3 uvw = sceneRadianceFieldUvw(P, push.fieldOrigin, push.fieldExtent);
    const float3 c0 = g_fieldGrid0.SampleLevel(g_fieldSampler, uvw, 0.0).rgb;
    const float3 c1 = g_fieldGrid1.SampleLevel(g_fieldSampler, uvw, 0.0).rgb;
    const float3 c2 = g_fieldGrid2.SampleLevel(g_fieldSampler, uvw, 0.0).rgb;
    const float3 c3 = g_fieldGrid3.SampleLevel(g_fieldSampler, uvw, 0.0).rgb;
    const float3 c4 = g_fieldGrid4.SampleLevel(g_fieldSampler, uvw, 0.0).rgb;
    const float3 c5 = g_fieldGrid5.SampleLevel(g_fieldSampler, uvw, 0.0).rgb;
    const float3 c6 = g_fieldGrid6.SampleLevel(g_fieldSampler, uvw, 0.0).rgb;
    const float3 c7 = g_fieldGrid7.SampleLevel(g_fieldSampler, uvw, 0.0).rgb;
    const float3 c8 = g_fieldGrid8.SampleLevel(g_fieldSampler, uvw, 0.0).rgb;
    return sh9Irradiance(c0, c1, c2, c3, c4, c5, c6, c7, c8, N);
}

/// 方向 → 天空表辐亮度（天空表建表时已乘一次 envIntensity，这里直接用）；定位哨兵记账并返回 0。
float3 specularSkyRadiance(float3 dir)
{
    const uint cell = skyCellOf(dir, push.skyBaseCount, push.skyCellsPerBase,
        g_skyBase, g_skyCells);
    if (cell == kSkyLocateMiss)
    {
        InterlockedAdd(g_hitCounter[push.skyMissIndex].hits, 1u);
        return float3(0.0, 0.0, 0.0);
    }
    const RtgiSkyCell sc = g_skyCells[cell];
    return float3(sc.meanR, sc.meanG, sc.meanB);
}

/// 一条射线的最终辐射亮度 L（命中面出射或 miss 天空，单位含 envIntensity）。
float3 specularTraceRadiance(RayDesc rd, RtgiBakeWet wet, float3 skySH[9])
{
    const RtgiBakeHit bh = rtgiTraceBakeHit(rd, push.rayFlags, push.instanceCount,
        wet.params, wet.anchorXZ, push.maskRejectIndex);
    if (bh.hit)
    {
        if (!bh.materialValid)
            return float3(0.0, 0.0, 0.0);
        RtgiBakeHitShadeInput shadeIn;
        shadeIn.diffuseBase = bh.diffuseBase;
        shadeIn.hitN = bh.N;
        shadeIn.hitP = bh.P;
        shadeIn.sunDirection = push.sunDirection;
        shadeIn.sunColor = push.sunColor;
        shadeIn.ambient = push.ambient;
        shadeIn.fieldIteration = 0u;
        shadeIn.rayFlags = push.rayFlags;
        shadeIn.instanceCount = push.instanceCount;
        shadeIn.shadowTMax = push.tMax;
        if (push.fieldReady != 0u)
        {
            shadeIn.fieldReady = true;
            shadeIn.fieldIrradiance = specularFieldIrradianceAt(bh.P, bh.N);
            shadeIn.envIrradiance = float3(0.0, 0.0, 0.0);
        }
        else
        {
            shadeIn.fieldReady = false;
            shadeIn.fieldIrradiance = float3(0.0, 0.0, 0.0);
            shadeIn.envIrradiance = sh9Irradiance(skySH[0], skySH[1], skySH[2], skySH[3],
                skySH[4], skySH[5], skySH[6], skySH[7], skySH[8], bh.N);
        }
        InterlockedAdd(g_hitCounter[0].hits, 1u);
        return rtgiShadeBakeHit(shadeIn);
    }
    return specularSkyRadiance(rd.Direction);
}

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_DispatchThreadID)
{
    const uint fs = max(push.faceSize, 1u);
    const uint batchLayers = push.probeCount * kSceneSpecularCubeFaceCount;
    if (gid.x >= fs || gid.y >= fs || gid.z >= batchLayers)
        return;
    // push.probeCount / gid.z 都是本批局部；g_probes/g_probeFlags 的描述符按 atlas 探针区间
    // 偏移 ⟹ 加 push.probeBase 得到 atlas 局部探针下标；g_specularAtlas 每枚 atlas 从层 0 起
    // ⟹ 写回层号 = push.probeBase*6 + gid.z。
    const uint layer = gid.z;
    const uint probe = push.probeBase + layer / kSceneSpecularCubeFaceCount;
    const uint face = layer % kSceneSpecularCubeFaceCount;
    const uint atlasLayer = push.probeBase * kSceneSpecularCubeFaceCount + layer;
    const SceneSpecularProbe rec = g_probes[probe];

    const RtgiBakeWet wet = rtgiBakeWetRead();
    float3 skySH[9];
    for (int l = 0; l < 9; ++l)
    {
        const RtgiProbeGridPlaneTexel u = g_skyUnocc[l];
        skySH[l] = float3(u.r, u.g, u.b);
    }

    const uint rays = max(push.raysPerTexel, 1u);
    float3 sumL = float3(0.0, 0.0, 0.0);
    for (uint r = 0u; r < rays; ++r)
    {
        float2 off = float2(0.5, 0.5);
        if (rays > 1u)
            off = hammersley(r, rays);
        const float s = 2.0 * (float(gid.x) + off.x) / float(fs) - 1.0;
        const float t = 2.0 * (float(gid.y) + off.y) / float(fs) - 1.0;
        const float3 dir = normalize(sceneRadianceFieldCubeDirST(face, s, t));
        RayDesc rd;
        rd.Origin = float3(rec.posX, rec.posY, rec.posZ);
        rd.Direction = dir;
        rd.TMin = kSpecularProbeTMin;
        rd.TMax = push.tMax;
        sumL += specularTraceRadiance(rd, wet, skySH);
    }
    float3 L = sumL / float(rays);
    if (!isfinite(L.r) || !isfinite(L.g) || !isfinite(L.b))
    {
        // 数据无法烘焙：显式天空兜底 + 置 FellBackToSkybox + 计数（不静默写 0/黑）。
        const float3 centerDir = normalize(sceneRadianceFieldCubeFaceDir(face, gid.x, gid.y, fs));
        float3 fb = specularSkyRadiance(centerDir);
        if (!isfinite(fb.r) || !isfinite(fb.g) || !isfinite(fb.b))
            fb = float3(0.0, 0.0, 0.0);
        L = fb;
        InterlockedOr(g_probeFlags[probe].flags, kSceneSpecularProbeFlagFellBackToSkybox);
        InterlockedAdd(g_hitCounter[push.fallbackIndex].hits, 1u);
    }
    g_specularAtlas[uint3(gid.x, gid.y, atlasLayer)] = float4(L, 1.0);
}
