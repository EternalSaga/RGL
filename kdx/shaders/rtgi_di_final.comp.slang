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
//      内容与输入相同 —— 本 pass 不再改写 reservoir）；
//   ⑤ **直出 radiance 时域累积**：与上一帧 `rtgi_di_out_hist` 做同表面重投影**真均值**
//      （历史长度存 `.a`，α = 1/newLen，上限 kDiAccumMaxLen=256），首帧 / 历史换代 /
//      灯集合内容变 / 表面不匹配回退当前帧，写 `rtgi_di_out`；帧末 `rtgi_di_commit_out`
//      把已累积输出提交回 hist。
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
// ## 直出时域累积（reprojected 真均值 + 历史长度爬坡）
//
// 单帧 DI 直出是**一个样本的可见性估计**（0 或 1 根射线），直接进 light 照会随帧沸点；
// TAA 的邻域 AABB 硬裁剪又会把这种大方差历史夹回当前帧（时域累积被短路），所以在这里先把
// 辐射度本身收住：
//   · R 是单样本无偏估计 ⟹ 把 `currentO = 0`（遮挡 / 空 reservoir）也当当前样本进均值，
//     平均的是可见概率（不是"跳过无效帧"）；
//   · **真均值爬坡**：历史输出 `.a` 存已累积长度（不是旧的恒定 1 有效位），每帧
//     `newLen = min(hw·hist.a + 1, kDiAccumMaxLen)`、`alpha = 1/newLen`。旧版固定 α=0.05
//     两宗病：首帧噪点要 45+ 帧才衰减（第 2 帧仍占 95%），稳态 α=0.05 又永久残留 ~16% std
//     噪点无法收敛。真均值在第 N 帧就是 N 帧的算术平均，爬坡后收敛到 0 方差；
//   · **重投影走 G-buffer 世界点**：`readTaaPrevViewProj() * readTaaMotion() * P` 投回上一帧
//     抖动网格；历史取样用 4 点双线性（按有效纹素归一化，rgb 与长度 `.a` 一并加权平均），
//     不从相邻纹素硬跳——jitter 使同一世界点每帧落在 `p ± (c_{t−1} − c_t)`（≤1px），
//     nearest 会把空间噪声注入时域平均；
//   · 表面匹配：上一帧 `rtgi_di_surf_hist0/1` 的 `surf0.w` 有效性 + 世界法向点积 ≥ 0.9 +
//     视深相对差 ≤ 2%；不匹配（去遮挡/画外/天空）⟹ 当期重置；
//   · `push.historyWeight` 是灯位位移置信权重（1 = 静止）：它缩放上一帧长度
//     `effPrevLen = hist.a·hw`，灯移动时连续缩短历史而不用整段作废；灯**身份** hash 变 /
//     RT 换代 / 首帧 ⟹ `historyValid=0`；
//   · 天空 / 无效像素：`.a = 0`（供下一帧双线性历史取样跳过该纹素）。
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
// ## I2 Phase 2/3c：点光策略变体（编译期 `POINT_SHADOW_POLICY`）
//
// `point_shadows = "rt_ssp"/"evssm"/"hybrid"` 时装配层选 `-DPOINT_SHADOW_POLICY` 变体（原版
// SPV = 旧 `"rt"` 档逐位不变）。变体内点光可见度经 `pointShadowBackendForLight` 选后端、
// `pointShadowSspForLight` 给 SSP：`rtSsp` 在灯锥内平均 ssp 条射线（radius<=0 单射线），
// `evssm` 走共享 EVSSM 采样器（`point_shadow_evssm.slang`，灯不在图集时回退单射线），
// `off` = 1.0。reservoir/target/PDF/时域累积一字不动，可见度仍只乘进 currentO。
// 几何 → point_shadow_rt.slang（与 point_shadow.frag 共用）；策略变体用
// `pointShadowRtFrameRotation(pixel, push.frameIndex)` 让多 SSP 样本图案随帧确定性旋转
// （固定图案逐帧追同一批射线 ⟹ 软半影噪点永远无法时域收敛）。
// 可见性射线本体 → `rtgi_di_visibility.slang::diTraceVisibilityRay`（与 initial 同源）。
//
// `point_shadow_evssm` **无条件 import**（不在 #ifdef 里）：compute binding 表由一次
// 不带 -DPOINT_SHADOW_POLICY 的反射编译生成，条件 import 会让 `pointEvssmMoments` /
// `pointEvssmSampler` 根本不在表里（节点体按名字烘 mapping 时启动即抛）。旧档不调用它的
// 任何函数 ⟹ binding 在 codegen 被 DCE，原版 SPV 哈希不变（门禁钉住）。
import point_shadow_evssm;  // I2 Phase 3c：点光 EVSSM 采样（binding 15/16，与 point_shadow.frag 共用）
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
//   11 = 上一帧直出累积 `rtgi_di_out_hist`（sampleRead；帧末 commit_out 的源是 7）
//   12/13 = 上一帧表面历史 `rtgi_di_surf_hist0/1`（sampleRead；重投影表面匹配）
//   22 = sceneHeader（`import scene` 带出）· 30 = sceneTaa（prevViewProj / motion）
//
// `sampleU/V` 本仓恒 0（点光/方向光是 delta），final 不使用；面光后续才读它。
//
// ## 天空 / 无效像素
//
// 天空（depth ≥ kFarDepth）：`rtgi_di_out` 与 **shade 两张**都写 0（alpha=0 同时让下一帧的
// 双线性历史取样把它当无效纹素跳过）；下游 temporal 无条件读 shade 的 commit 结果，未初始化
// texel 会解出"M 随机大数"的假历史。
// 表面上的无效样本（空 reservoir / 被灯类型拒）：shade 两张写 0，但 `g_out` 的**当前帧样本**
// 仍是 0 并照常进入 EMA（历史可沿用）⟹ 写 `(accumRgb, 1)`，不是 `storeZero` 早退。

import scene;             // worldFromDepth / octDecode / readSceneEyePos
import lights;            // GpuLight
import point_light_model; // pointLightSkipInstance / pointLightAttenuation（零绑定）
import rtgi_di_light;     // DiLight / DiLightSample / diSample*（Stage 1）
import rtgi_di_visibility; // diTraceVisibilityRay（DI 可见性射线唯一实现）
import rtgi_di_reservoir; // DiReservoir / decode / encode / isValid
import restir_gi;         // RestirGiMaterial / restirGiMakeMaterial / restirGiBrdfTimesNoL
import temporal_reprojection;  // 重投影纯数学（prevClip / prevUv，零 binding）
import material_transport;  // A3c：SurfaceMaterial / MaterialCompatibility 传输契约
import material_surface;  // A3c：G-buffer 事实 + ObjectMaterialExt → 统一派生 SurfaceMaterial
// I2 Phase 2：策略变体（POINT_SHADOW_POLICY）才 import。旧单射线路径的原版 SPV 不经过这里
// ⟹ token 流与编译产物逐位不变；决策与采样几何各只有一份（前向 point_shadow.frag 共用）。
#ifdef POINT_SHADOW_POLICY
import point_shadow_policy;  // 后端/SSP 决策（pointShadowBackendForLight / pointShadowSspForLight）
import point_shadow_rt;      // 锥内低差异采样几何（纯数学，无 binding）
#endif

struct RtgiDiFinalPush
{
    uint fullW;
    uint fullH;
    uint historyValid;   // 首帧 / 历史换代 / 灯集合内容变化 = 0
    float historyWeight; // 灯位位移置信权重（1 = 静止；0 = 历史作废）
    uint frameIndex;     // 帧号：策略变体的多 SSP 旋转相位（pointShadowRtFrameRotation）
};
// (push 布局末格追加 frameIndex —— 前四格偏移逐位不变，生成物 static_assert 随 reflect 更新)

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
[[vk::binding(11, 0)]] Texture2D<float4> g_histOut;
[[vk::binding(12, 0)]] Texture2D<float4> g_histSurf0;
[[vk::binding(13, 0)]] Texture2D<float4> g_histSurf1;
// A3c：历史表面材质两张切片 + 当前 objectIndex 来源。
[[vk::binding(17, 0)]] Texture2D<float4> g_histSurf2;
[[vk::binding(18, 0)]] Texture2D<float4> g_histSurf3;
[[vk::binding(19, 0)]] Texture2D<float4> g_position;

[[vk::push_constant]] RtgiDiFinalPush push;

static const float kFarDepth = 0.9999;
// final visibility 射线的近端（与 initial 的 `kDiRayTMin` 同量级；自交由 TMin 挡）。
static const float kDiRayTMin = 0.001;
// 直出 radiance 时域累积的历史长度上限（真均值：α = 1/newLen，写到 256 帧即窗口 256）。
static const float kDiAccumMaxLen = 256.0;
// 重投影表面匹配：法线同向 + 视深相对差 ≤ 2%（比 DI temporal 的 0.5/0.1 紧，防边缘拖影）。
static const float kDiAccumNormalDot = 0.9;
static const float kDiAccumDepthRel = 0.01;  // 0.01*(prevDepth+curDepth) ≈ 2% 相对差
// 时域自适应 SSP：历史已稳定（长度 ≥ 阈值）后点光可见度降到 1 条新射线/帧——每帧样本
// 仍是无偏的（ssp 只改方差，不改期望），1..阈值帧/运动表面仍按策略 near_ssp 多采样保收敛。
// 阈值 8 = 累计至少 8 帧真均值后进入低噪声稳态（与 kDiAccumMaxLen=256 同一条真均值链）。
static const float kDiAdaptiveWarmLen = 8.0;
static const uint kDiAdaptiveSteadySsp = 1u;
static const uint kDiAdaptiveMaxSspCap = 64u;

void zeroShade(int2 p)
{
    g_shadeRes0[p] = uint4(0u, 0u, 0u, 0u);
    g_shadeRes1[p] = uint4(0u, 0u, 0u, 0u);
}

/// 一个像素的最终写出口：`rtgi_di_out` = 0 且 shade 两张 = 0（天空/无效/灯类型不对）。
void storeZero(int2 p)
{
    g_out[p] = float4(0.0, 0.0, 0.0, 0.0);
    zeroShade(p);
}

/// 上一帧直出累积的双线性取样（u/v = 上一帧抖动网格 uv）。按有效纹素（alpha>0.5）归一化，
/// 同时加权平均 rgb 与**历史长度** `.a`（返回值 = `float4(meanRgb, meanLen)`），
/// 无有效抽头返回 `float4(0,0,0,0)`。
/// 为什么不是单纹素 nearest：jitter 使同一世界点每帧落在 `p ± (c_{t−1} − c_t)`（≤1px），
/// nearest 会在相邻纹素间硬跳，而 DI 累积场相邻像素本来各自带噪 ⟹ 时域平均被重采样噪声抵消。
float4 sampleDiHistBilinear(float2 prevUv)
{
    const float2 extent = float2(float(push.fullW), float(push.fullH));
    const float2 pxf = prevUv * extent - float2(0.5, 0.5);
    const int2 base = int2(floor(pxf));
    const float2 f = pxf - float2(base);
    const int2 hi = int2(int(push.fullW) - 1, int(push.fullH) - 1);
    float3 acc = float3(0.0, 0.0, 0.0);
    float accLen = 0.0;
    float wsum = 0.0;
    for (int dy = 0; dy < 2; ++dy)
    {
        for (int dx = 0; dx < 2; ++dx)
        {
            const float w = (dx == 0 ? 1.0 - f.x : f.x) * (dy == 0 ? 1.0 - f.y : f.y);
            if (w <= 0.0)
                continue;
            const int2 q = clamp(base + int2(dx, dy), int2(0, 0), hi);
            const float4 h = g_histOut.Load(int3(q, 0));
            if (h.a > 0.5)
            {
                acc += w * h.rgb;
                accLen += w * h.a;
                wsum += w;
            }
        }
    }
    if (wsum <= 0.0)
        return float4(0.0, 0.0, 0.0, 0.0);
    return float4(acc / wsum, accLen / wsum);
}

#ifdef POINT_SHADOW_POLICY
/// 策略变体的点光可见度（I2 Phase 2/3c）：后端/SSP 由 point_shadow_policy 决定。
/// off = 1.0；rtSsp = 锥内 ssp 条射线均值（radius <= 0 单射线）；evssm = 点光 EVSSM 软可见度
/// （灯不在图集时回退单射线）。只产可见度标量，不碰 reservoir/target/PDF。
/// @param pixel 像素坐标：RT 圆盘旋转种子与 EVSSM 5 抽头旋转的唯一来源（确定性）
float diPointVisibilityPolicy(const GpuLight g, float3 P, float3 N, float3 L, uint lightIndex,
    float viewDepth, uint2 pixel, float tMax, uint sspCap)
{
    const uint backend = pointShadowBackendForLight(lightIndex, viewDepth);
    if (backend == kPointShadowBackendOff)
        return 1.0;  // 该灯该层不跑点光阴影（失效方向 = 不压暗）
    const float3 origin = sceneToRtSpace(P);
    const uint skipInstance = pointLightSkipInstance(g.params);
    if (backend == kPointShadowBackendEvssm)
    {
        // I2 Phase 3c：入了 EVSSM 图集的灯走软可见度；未入图集回退单条 RT 射线（不丢灯）。
        if (pointShadowEvssmLightAvailable(lightIndex))
            return samplePointEvssm(lightIndex, P, N, pixel);
        return diTraceVisibilityRay(g_tlas, origin, L, kDiRayTMin, tMax, skipInstance);
    }
    const float radius = g.params.z;
    const uint ssp = min(pointShadowSspForLight(lightIndex), max(sspCap, 1u));
    if (radius <= 0.0)
        return diTraceVisibilityRay(g_tlas, origin, L, kDiRayTMin, tMax,
            skipInstance);  // 理想点光 = 单射线硬影
    const float dist = length(g.position.xyz - P);
    const float tanTheta = pointShadowRtConeTanTheta(radius, dist);
    const float rotation = pointShadowRtFrameRotation(pixel, push.frameIndex);
    float sum = 0.0;
    for (uint s = 0u; s < ssp; ++s)
        sum += diTraceVisibilityRay(g_tlas, origin,
            pointShadowRtConeDirection(L, tanTheta, s, ssp, rotation), kDiRayTMin, tMax,
            skipInstance);
    return sum / float(ssp);
}
#endif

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

    const float2 uv = (float2(p) + 0.5) / float2(float(push.fullW), float(push.fullH));
    const float3 P = worldFromDepth(uv, d);
    const float3 N = octDecode(g_normal.Load(int3(p, 0)));

    // ── 直出 radiance 时域累积（G-buffer 同表面重投影 EMA）前置 ─────────────────────────
    // 先算上一帧历史是否表面匹配，再决定这一帧点光可见度的 SSP 预算（自适应收敛，见常量处）。
    // 有效样本与 invalid 零样本都作为当前帧样本进入 EMA，outColor/outLen 在着色后合成。
    bool histMatched = false;
    float3 histRgb = float3(0.0, 0.0, 0.0);
    float newLen = 1.0;
    if (push.historyValid != 0u)
    {
        const ObjectMatrix prevViewProj = readTaaPrevViewProj();
        const ObjectMatrix motion = readTaaMotion();
        const float4 prevClip = prevClipFromWorld(
            reprojectionMatrix(prevViewProj.c0, prevViewProj.c1, prevViewProj.c2, prevViewProj.c3),
            reprojectionMatrix(motion.c0, motion.c1, motion.c2, motion.c3), P);
        if (depthRefUsable(prevClip))
        {
            const float2 prevUv = reprojectionUv(prevClip);
            if (prevUvInFrame(prevUv))
            {
                const float2 extent = float2(float(push.fullW), float(push.fullH));
                // 纹素中心坐标 = floor(uv·extent)（round(uv·extent) 会系统偏半个像素，
                // 让 surface 匹配在纹素交界处随 jitter 相位跳错像素）。
                const int2 hpx = clamp(int2(floor(prevUv * extent)), int2(0, 0),
                    int2(int(push.fullW) - 1, int(push.fullH) - 1));
                const RestirGiSurface hs = restirGiUnpackSurface(
                    g_histSurf0.Load(int3(hpx, 0)), g_histSurf1.Load(int3(hpx, 0)),
                    g_histSurf2.Load(int3(hpx, 0)), g_histSurf3.Load(int3(hpx, 0)));
                if (hs.valid)
                {
                    const float4 hist = sampleDiHistBilinear(prevUv);
                    const float depthDiff = abs(prevViewDepth(prevClip) - hs.viewDepth);
                    const float depthBand = kDiAccumDepthRel * (prevViewDepth(prevClip) + hs.viewDepth);
                    if (hist.a > 0.5 && normalDot(N, hs.nrm) >= kDiAccumNormalDot
                        && depthDiff <= depthBand)
                    {
                        const float hw = saturate(push.historyWeight);
                        const float effPrevLen = hist.a * hw;
                        newLen = min(effPrevLen + 1.0, kDiAccumMaxLen);
                        histMatched = true;
                        histRgb = hist.rgb;
                    }
                }
            }
        }
    }
    uint maxLights = 0u;
    uint stride = 0u;
    g_diLights.GetDimensions(maxLights, stride);
    DiReservoir r = diReservoirDecode(g_res0.Load(int3(p, 0)), g_res1.Load(int3(p, 0)));
    float3 currentO = float3(0.0, 0.0, 0.0);
    if (diReservoirIsValid(r, maxLights))
    {
        const GpuLight g = g_diLights[r.lightIndex];
        const uint type = uint(round(g.params.y));
        if (type == kDiLightTypeDirectional || type == kDiLightTypePoint)
        {
            const float3 V = normalize(readSceneEyePos() - P);
            const uint objectIndex = uint(g_position.Load(int3(p, 0)).w + 0.5);
            const RestirGiMaterial material = restirGiMakeMaterial(surfaceMaterialFromExt(
                g_albedo.Load(int3(p, 0)).rgb,
                g_metalrough.Load(int3(p, 0)),
                readSurfaceMaterialExt(objectIndex)));

            const DiLight light = diLightFromGpuFields(g.position, g.direction, g.color,
                g.params);
            const DiLightSample sample = (type == kDiLightTypeDirectional)
                ? diSampleDirectionalLight(light, P)
                : diSamplePointLight(light, P);
            const float3 L = normalize(sample.position - P);
            const float3 brdf = restirGiBrdfTimesNoL(N, V, L, material);

            // final visibility：每帧无条件追恰好一根（论文口径；无复用窗口）。
            float rayTMax = kDiDistantLightDistance;
            if (type == kDiLightTypePoint)
                rayTMax = max(length(sample.position - P) - kDiRayTMin, 0.0);
#ifdef POINT_SHADOW_POLICY
            float visibility = 1.0;
            if (rayTMax > 0.0)
            {
                // 策略变体：点光按策略后端/SSP 采样；方向光仍是同一根单射线。
                // 自适应 SSP 预算就地算（历史稳定后降到 1 条/帧）：不另起 `#ifdef` 块——
                // 代码级条件指令受 R8 棘轮管，差异只准住在这里已有的策略分支里。
                const uint adaptiveSspCap = (histMatched && newLen >= kDiAdaptiveWarmLen)
                    ? kDiAdaptiveSteadySsp : kDiAdaptiveMaxSspCap;
                visibility = (type == kDiLightTypePoint)
                    ? diPointVisibilityPolicy(g, P, N, L, r.lightIndex, sceneViewDepth(P),
                        tid.xy, rayTMax, adaptiveSspCap)
                    : diTraceVisibilityRay(g_tlas, sceneToRtSpace(P), L, kDiRayTMin, rayTMax,
                        0xFFFFFFFFu);
            }
#else
            float visibility = 1.0;
            if (rayTMax > 0.0)
            {
                // 与 initial / 策略变体同源：自发光灯具点光跳过自身 ownerSlot。
                visibility = diTraceVisibilityRay(g_tlas, sceneToRtSpace(P), L, kDiRayTMin,
                    rayTMax, pointLightSkipInstance(g.params));
            }
#endif
            currentO = max(brdf * sample.radiance * visibility * r.weightSum,
                float3(0.0, 0.0, 0.0));
            // reservoir 原样写给下一帧（帧末 commit → `rtgi_di_hist_res0/1`）。
            const DiReservoirBits bits = diReservoirEncode(r);
            g_shadeRes0[p] = bits.sample;
            g_shadeRes1[p] = bits.evidence;
        }
        else
            zeroShade(p);
    }
    else
        zeroShade(p);

    // ── 时域累积合成（历史匹配已在上面判定；不匹配 = 当期重置当前样本）──────────────────
    float3 outColor = currentO;
    float outLen = 1.0;
    if (histMatched)
    {
        const float alpha = 1.0 / newLen;
        outColor = lerp(histRgb, currentO, alpha);
        outLen = newLen;
    }
    g_out[p] = float4(max(outColor, float3(0.0, 0.0, 0.0)), outLen);
}
