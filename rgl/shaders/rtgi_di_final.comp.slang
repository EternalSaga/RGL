// rtgi_di_final.comp.slang —— ReSTIR DI **Stage 4c-2**：spatial reservoir → final shading
// + **final visibility reuse**（并把更新后的 reservoir 写回 shade 两张图）。
//
// ## 本刀做什么 / 不做什么
//
// **做**（规格 §4.4 的默认档：着色 + 可见性复用）：
//   ① 读 spatial 输出的 DI reservoir（`rtgi_di_spatial_res0/1`）+ DI 灯 buffer + G-buffer；
//   ② 可见性**先试复用**：`diReservoirReuseVisibility(r, maxAge=4, maxDistance=16)` ——
//      条件 `age ∈ (0, 4]` 且 `length(spatialDistance) < 16`。命中 ⟹ **不追射线**，直接用
//      reservoir 里的 8-bit 可见性；未命中 ⟹ 追**恰好一根**，结果 `diReservoirStoreVisibility`
//      写回（`age`/`spatialDistance` 归零 = "本帧生成"）；
//   ③ `O = BRDF·cos · sample.radiance · visible · weightSum`；
//   ④ 把**更新后**的 reservoir 写到 `rtgi_di_shade_res0/1`（帧末 commit 的源 → 下一帧 temporal
//      的 hist；可见性因此跨帧携带，最多复用 `maxAge` 帧）。
//
// **不做**（4c-3b 之后仍 blocked）：ray-traced bias correction（需要 previous TLAS）。
// `enableVisibilityShortcut` 本刀**接上语义但默认 false**（规格默认档）：仅在"未命中复用、
// 现追一根"的分支里把 0 可见性样本 kill；默认档与 4c-3a 逐位相同。
//
// 🔴 reservoir 附件（输入 spatial + 写回 shade）是 **UINT 图**
// （`kRtgiDiReservoirFormat = rgba32_uint`）：位型经帧末 blit 提交要逐位保持，这是格式契约
// 不是实测假设。`asfloat/asuint` 只在 `rtgi_di_reservoir.slang`。
//
// ## 可见性复用的语义（读这段再改阈值）
//
//   · `age` = 该可见性**多少帧前**生成；`StoreVisibility` 归 0，temporal 每次跨帧 +1，
//     spatial 搬邻居时 `spatialDistance += offset` 但 `age` 不变。
//   · 复用命中 ⟹ `age`/`spatialDistance` **不改**（下一帧 temporal 再 +1，直到 `age > 4`）；
//     所以同一条可见性最多被复用 4 帧（含生成帧不算）。
//   · 0 可见性的样本**保留**（`discardIfInvisible = false`）：它与"样本不存在"是两件事，
//     前者参与候选数 M 与选择，后者不该被空间/时域继续搬运。
//   · `spatialDistance` 是**屏幕距离**（修正 motion 后）：搬得越远，可见性越可能来自另一个
//     遮挡关系，超过 16 像素就不敢用。
//
// ## 绑定面（避让 `scene` 的 22 起 / `lights` 的 24）
//
//   0 = `rtgi_di_spatial_res0`（asuint(weightSum), asuint(targetPdf), lightIndex, uvPacked）
//   1 = `rtgi_di_spatial_res1`（可见性 3×8-bit, M, 两路 int16 距离, age）
//   2 = depth          3 = gbuffer_normal
//   4 = gbuffer_albedo 5 = gbuffer_metalrough
//   6 = DI 灯 buffer（`StructuredBuffer<GpuLight>`, 16 槽）
//   7 = RW `rtgi_di_out`
//   8 = TLAS（final visibility 那一根射线；0..7 已占用，不挤别的号）
//   9/10 = RW `rtgi_di_shade_res0/1`（**写回更新后的 reservoir**；帧末 commit → hist）
//   22 = sceneHeader（`import scene` 带出）
//
// `sampleU/V` 本仓恒 0（点光/方向光是 delta），final 不使用；面光后续才读它。
//
// ## 天空 / 无效像素
//
// `rtgi_di_out` 与 **shade 两张**都写 0（下游 temporal 无条件读 shade 的 commit 结果，未初始化
// texel 会解出"M 随机大数"的假历史）。

import scene;             // worldFromDepth / octDecode / readSceneEyePos
import lights;            // GpuLight
import rtgi_di_light;     // DiLight / DiLightSample / diSample*（Stage 1）
import rtgi_di_reservoir; // DiReservoir / unpack / pack / isValid / reuse/store visibility
import restir_gi;         // RestirGiMaterial / restirGiMakeMaterial / restirGiBrdfTimesNoL

struct RtgiDiFinalPush
{
    uint fullW;
    uint fullH;
    // `enableVisibilityShortcut`（规格 §4.4 的 `discardIfInvisible`，**默认 false** = 本仓
    // 默认档）：1 = 现追到 0 可见性时把样本 kill
    // （`diReservoirStoreVisibility(..., discardIfInvisible=true)`）；0 = 保留样本（默认）。
    // 🔴 这是**非默认档**：0 时与 4c-3a 逐位相同。
    uint enableVisibilityShortcut;
};

[[vk::binding(0, 0)]] Texture2D<uint4> g_res0;
[[vk::binding(1, 0)]] Texture2D<uint4> g_res1;
[[vk::binding(2, 0)]] Texture2D<float> g_depth;
[[vk::binding(3, 0)]] Texture2D<float2> g_normal;
[[vk::binding(4, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(5, 0)]] Texture2D<float4> g_metalrough;
[[vk::binding(6, 0)]] StructuredBuffer<GpuLight> g_diLights;
[[vk::binding(7, 0)]] RWTexture2D<float4> g_out;
[[vk::binding(8, 0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(9, 0)]] RWTexture2D<uint4> g_shadeRes0;
[[vk::binding(10, 0)]] RWTexture2D<uint4> g_shadeRes1;

[[vk::push_constant]] RtgiDiFinalPush push;

static const float kFarDepth = 0.9999;
// final visibility 射线的近端（与 initial 的 `kDiRayTMin` 同量级；自交由 TMin 挡）。
static const float kDiRayTMin = 0.001;
// 规格 §5.1 的默认档：`finalVisibilityMaxAge = 4` / `finalVisibilityMaxDistance = 16`。
// 两枚都是**规格值**，不许为了"让复用多触发"调大。
static const uint kFinalVisibilityMaxAge = 4u;
static const float kFinalVisibilityMaxDistance = 16.0;

/// 一个像素的最终写出口：`rtgi_di_out` = 0 且 shade 两张 = 0（天空/无效/灯类型不对）。
void storeZero(int2 p)
{
    g_out[p] = float4(0.0, 0.0, 0.0, 0.0);
    g_shadeRes0[p] = uint4(0u, 0u, 0u, 0u);
    g_shadeRes1[p] = uint4(0u, 0u, 0u, 0u);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.fullW || tid.y >= push.fullH)
        return;

    const int2 p = int2(tid.xy);
    const float d = g_depth.Load(int3(p, 0));
    if (d >= kFarDepth)
    {
        storeZero(p);
        return;
    }

    uint maxLights = 0u;
    uint stride = 0u;
    g_diLights.GetDimensions(maxLights, stride);
    DiReservoir r = diReservoirDecode(g_res0.Load(int3(p, 0)), g_res1.Load(int3(p, 0)));
    if (!diReservoirIsValid(r, maxLights))
    {
        storeZero(p);
        return;
    }

    const GpuLight g = g_diLights[r.lightIndex];
    const uint type = uint(round(g.params.y));
    if (type != kDiLightTypeDirectional && type != kDiLightTypePoint)
    {
        storeZero(p);
        return;
    }

    const float2 uv = (float2(p) + 0.5) / float2(float(push.fullW), float(push.fullH));
    const float3 P = worldFromDepth(uv, d);
    const float3 N = octDecode(g_normal.Load(int3(p, 0)));
    const float3 V = normalize(readSceneEyePos() - P);
    const RestirGiMaterial material = restirGiMakeMaterial(
        g_albedo.Load(int3(p, 0)).rgb,
        g_metalrough.Load(int3(p, 0)).r,
        g_metalrough.Load(int3(p, 0)).g);

    DiLight light;
    light.position = g.position.xyz;
    light.direction = g.direction.xyz;
    light.radiance = g.color.rgb;
    light.range = g.params.x;
    light.type = type;
    const DiLightSample sample = (type == kDiLightTypeDirectional)
        ? diSampleDirectionalLight(light, P)
        : diSamplePointLight(light, P);
    const float3 L = normalize(sample.position - P);
    const float3 brdf = restirGiBrdfTimesNoL(N, V, L, material);

    // ── final visibility：先试复用，不行再追一根（本 pass 最多一条射线）──
    float3 visibility;
    if (!diReservoirReuseVisibility(r, kFinalVisibilityMaxAge, kFinalVisibilityMaxDistance,
            visibility))
    {
        // 点光：到灯位置、TMax 扣掉近端；方向光：沿 toLight、TMax = 远处点的距离。
        float rayTMax = kDiDistantLightDistance;
        if (type == kDiLightTypePoint)
            rayTMax = max(length(sample.position - P) - kDiRayTMin, 0.0);
        float vis = 1.0;
        if (rayTMax > 0.0)
        {
            RayDesc rd;
            rd.Origin = P;
            rd.Direction = L;
            rd.TMin = kDiRayTMin;
            rd.TMax = rayTMax;
            RayQuery<RAY_FLAG_NONE> q;
            q.TraceRayInline(g_tlas, RAY_FLAG_NONE, 0xFFu, rd);
            q.Proceed();
            vis = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : 1.0;
        }
        visibility = float3(vis, vis, vis);
        // 写回：`age`/`spatialDistance` 归零（本帧生成）。
        // 默认（`enableVisibilityShortcut = 0`）⟹ `discardIfInvisible = false`：0 可见性的样本
        // 仍参与候选与选择（与 4c-3a 逐位相同）。开 shortcut 时 0 可见性样本被 kill
        // （lightIndex/weightSum 清 0，**保留 M** —— 规格 §4.4 的 `discardIfInvisible` 语义）。
        diReservoirStoreVisibility(r, visibility, push.enableVisibilityShortcut != 0u);
    }

    // weightSum 是 finalized inverse PDF ⟹ 直接乘，不除 targetPdf·M（那一刀在 initial）。
    const float3 O = max(brdf * sample.radiance * visibility.x * r.weightSum,
        float3(0.0, 0.0, 0.0));
    g_out[p] = float4(O, 1.0);
    // 更新后的 reservoir 写给下一帧（帧末 commit → `rtgi_di_hist_res0/1`）。
    const DiReservoirBits bits = diReservoirEncode(r);
    g_shadeRes0[p] = bits.sample;
    g_shadeRes1[p] = bits.evidence;
}
