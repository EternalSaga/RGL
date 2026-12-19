// rtgi_di_final.comp.slang —— ReSTIR DI **Stage 4c-2**：spatial reservoir → final shading
// + **每帧一根可见性射线**（并把 reservoir 写回 shade 两张图）。
//
// ## 本刀做什么 / 不做什么
//
// **做**（规格 §4.4 的默认档：着色 + 每帧追一根可见性）：
//   ① 读 spatial 输出的 DI reservoir（`rtgi_di_spatial_res0/1`）+ DI 灯 buffer + G-buffer；
//   ② 对最终被选中的样本**无条件追恰好一根**可见性射线（点光到灯位置、方向光沿 toLight）；
//      **没有复用窗口** —— 论文口径：reservoir 不携带可见性，也不携带"可见性几帧前生成"的年龄；
//   ③ `O = BRDF·cos · sample.radiance · visible · weightSum`；
//   ④ 把 reservoir 写到 `rtgi_di_shade_res0/1`（帧末 commit 的源 → 下一帧 temporal 的 hist；
//      内容与输入相同 —— 本 pass 不再改写 reservoir）。
//
// **不做**（4c-3b 之后仍 blocked）：ray-traced bias correction（需要 previous TLAS）。
//
// 🔴 参考实现的**可见性复用**已删除（2026-11-13，判决 = scope cut，规格 §9 第 31 行）：
// 旧版在 reservoir 里存三通道（8-bit 量化）可见性 + 屏幕距离 + 可见性年龄，先按
// `age ∈ (0,4] && |spatialDistance| < 16` 尝试复用、命中不追射线，否则追一根并写回。
// 那套机制不在公开论文里，本仓按净室口径回到"每帧一根、无复用"。
//
// 🔴 reservoir 附件（输入 spatial + 写回 shade）是 **UINT 图**
// （`kRtgiDiReservoirFormat = rgba32_uint`）：位型经帧末 blit 提交要逐位保持，这是格式契约
// 不是实测假设。`asfloat/asuint` 只在 `rtgi_di_reservoir.slang`。
//
// ## 0 可见性的样本
//
// 追到遮挡时样本**保留**（`visibility = 0` 只把 `O` 乘成 0），它仍参与候选数 M 与下一步的
// 时域/空间搬运。"样本存在但当前不可见"与"没有可用样本"是两件事；后者又分两档：
//
//   · `M = 0` = 一条候选都没数过（天空 / 全部候选 target 为 0）；
//   · `M > 0` 而样本四格全 0 = initial 选中了但被遮挡（规格 §4.1 的"保候选数、清样本"）。
//
// 🔴 本 pass 两条都按 `diReservoirIsValid` 拒（写 `storeZero`，含写回 shade 两张）：`M` 是
// temporal 的窗长输入，不是"可以拿来着色的样本"。这里**不许**换成 `diReservoirHasCandidates`
// 之类的宽松判据 —— 那样 `g_diLights[r.lightIndex]` 会去取一条根本不存在的样本。
//
// ## 绑定面（避让 `scene` 的 22 起 / `lights` 的 24）
//
//   0 = `rtgi_di_spatial_res0`（asuint(weightSum), asuint(targetPdf), lightIndex, uvPacked）
//   1 = `rtgi_di_spatial_res1`（M, age, 0, 0）
//   2 = depth          3 = gbuffer_normal
//   4 = gbuffer_albedo 5 = gbuffer_metalrough
//   6 = DI 灯 buffer（`StructuredBuffer<GpuLight>`, 运行期容量）
//   7 = RW `rtgi_di_out`
//   8 = TLAS（final visibility 那一根射线；0..7 已占用，不挤别的号）
//   9/10 = RW `rtgi_di_shade_res0/1`（写回 reservoir；帧末 commit → hist）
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
import rtgi_di_reservoir; // DiReservoir / decode / encode / isValid
import restir_gi;         // RestirGiMaterial / restirGiMakeMaterial / restirGiBrdfTimesNoL

struct RtgiDiFinalPush
{
    uint fullW;
    uint fullH;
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

    // ── final visibility：**每帧无条件追一根**（论文口径；没有复用窗口）──
    // 点光：到灯位置、TMax 扣掉近端；方向光：沿 toLight、TMax = 远处点的距离。
    float rayTMax = kDiDistantLightDistance;
    if (type == kDiLightTypePoint)
        rayTMax = max(length(sample.position - P) - kDiRayTMin, 0.0);
    float visibility = 1.0;
    if (rayTMax > 0.0)
    {
        RayDesc rd;
        // 起点搬进 TLAS 空间（见 scene.slang::sceneToRtSpace 头注释）；方向平移不变。
        rd.Origin = sceneToRtSpace(P);
        rd.Direction = L;
        rd.TMin = kDiRayTMin;
        rd.TMax = rayTMax;
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_tlas, RAY_FLAG_NONE, 0xFFu, rd);
        q.Proceed();
        visibility = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : 1.0;
    }

    // weightSum 是 finalized inverse PDF ⟹ 直接乘，不除 targetPdf·M（那一刀在 initial）。
    const float3 O = max(brdf * sample.radiance * visibility * r.weightSum,
        float3(0.0, 0.0, 0.0));
    g_out[p] = float4(O, 1.0);
    // reservoir 原样写给下一帧（帧末 commit → `rtgi_di_hist_res0/1`）：本 pass 不再改写它。
    const DiReservoirBits bits = diReservoirEncode(r);
    g_shadeRes0[p] = bits.sample;
    g_shadeRes1[p] = bits.evidence;
}
