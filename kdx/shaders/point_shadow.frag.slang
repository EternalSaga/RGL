// point_shadow.frag.slang —— **前向点光硬阴影**（configs/shadow.lua 顶层
// `point_shadows = "rt"`，代码默认 `"off"`，出厂 `"rt"`）：每个像素对**每个点光**沿
// 「表面点 → 灯位」方向追一条（或半径 > 0 时一束 8 条）可见性射线，把每盏灯的可见度
// 打包进按灯数伸缩的 `PointShadowWord` storage buffer（binding 63；每像素 words 个 uint，
// 每 uint 打包 4 盏灯 8-bit）；`light.frag` / `transparent.frag` 的 `shadeLights` 点光分支
// （`gl.params.y > 0.5`）按灯下标读回，不再受 RGBA8 四通道 / 旧槽 1..3 上限约束。
//
// ## 与接触阴影的分工（互不覆盖，可同时开）
//
// `contact_shadow_rt` 沿**太阳方向**追短射线，产物乘**定向光**的阴影因子；本文件追的是
// **点光方向**，产物只乘**点光**的直接光。两者施加点不同项（former = shadowFactor，
// latter = pointVisibility），不是"第三条 AO"、也不是同一张图的两份副本。
// `ao`/`rtao` 又只乘 IBL 漫反射 / GI 间接漫反射 —— 四者按光照项分工，互不双施。
//
// ## 存储布局与边界（P2-I I1 起）
//
// 可见度输出 = `PointShadowWord` storage buffer（binding 63）：每像素 `words` 个 uint，
// 每 uint 装 4 盏灯（8-bit/灯，0 = 遮挡、255 = 亮；尾字节 / 越界灯 = 0xFF 不压暗）。
// `words = ceil(lightCount / 4)` 来自 scene header（0 = 点光阴影关/无灯，本 pass 不写）；
// 灯下标 = 前向灯数组下标（含方向光在内的完整数组序）。非点光 / 强度 0 / 退化距离 /
// 天空一律 1.0（失效方向 = **不压暗**，与 contact shadow 一致）。旧 RGBA8 颜色附件仍由
// 渲染图保留（兼容图形态 / 调试观察前 4 通道），已无 shader 采样消费者。
// **软点光阴影（P2-H1）**：灯半径 > 0（`GpuLight.params.z` = 场景档 `lights[].radius`）时，
// 在灯球张开的锥内取 `kSoftPointRays` 条射线平均（半影）；半径 = 0 = 理想点光 = 单条射线，
// 与旧路径逐位相同。不透明命中 = 0；透射命中（P2b）按 transmission × 体积透射率衰减后继续。
// **透明段（P2b 起）接收点光可见度**：transparent.frag 的 transmission 分支读 binding 63
// 交给 `shadeLights` 的点光分支（非透射 BLEND 仍传 `usePointVisibility=false` = 旧行为逐位不变）。
//
// ## I2 Phase 2：策略变体（编译期 `POINT_SHADOW_POLICY`）
//
// `point_shadows = "rt_ssp"/"evssm"/"hybrid"` 时装配层选 `-DPOINT_SHADOW_POLICY` 编出的变体
// （原版 SPV 仍是旧 `"rt"` 档的唯一产物 ⟹ 逐位不变；两臂 SPV 的差异只在变体里）。变体内每灯经
// `pointShadowBackendForLight(lightIndex, viewDepth)` 选后端：`off` = 1.0；
// `rtSsp` = `pointShadowSspForLight` 条锥内低差异射线均值（`radius <= 0` 单射线 = 硬影语义）；
// `evssm` = 点光 EVSSM 软可见度（I2 Phase 3c：`point_shadow_evssm.slang` 的共享采样器；
// 灯不在图集时仅 `hybrid` 显式混合模式回退单条 RT 可见度射线，纯 `evssm` 模式直接 1.0，
// 不隐式触发 RT 射线——判据 D7）。采样几何住 `point_shadow_rt.slang`
// （纯函数，与 `rtgi_di_final` 共用），策略决策住 `point_shadow_policy.slang`。
//
// ## 门关 = 逐位不变（本文件存在的红线）
//
// 门关（`point_shadows = "off"`）时图里**没有这条 pass**，scene header 的 `pointShadowWords`
// 写 0；`light.frag` binding 63 在门关时指向 16B 占位 buffer，但 `shadeLights` 见 words=0
// 根本不读它，直接返回点光因子 1.0（IEEE 精确旁路）⟹ QA 靶目录（不写本键）的截图锚逐位不变。
//
// ## 要 TLAS（装配期硬失败，不在这里）
//
// TLAS 只有一条来路：`RtgiBake::traceSlots()->tlas`（与 rtgi_trace / RTAO / contact_shadow_rt
// 同一枚，烘焙持有、不另建；RT 设备能力是硬前置）。TLAS 不在场 = 装配期拒启动并点名
// `shadow.point_shadows = "rt"`（判点 = main:shadow_slots::pointShadowTlasSlotOrThrow）。
//
// ## 确定性（判据前提）
//
// 对每个灯：一条（点光）或固定 N 条（有半径）射线，方向 = 像素自身的 G-buffer 量 + 固定灯位，
// 样本图案是确定的（黄金角圆盘、无帧号、无随机、无时域、无去噪）⟹ 同输入逐位同图、逐帧同图
// （硬判据，不是统计判据；软档的半影是 N 个二值样本的平均，不引入跨帧噪声）。
//
// ## 绑定面（避让 scene.slang 的 22 起整号段）
//
//   6 = `gbuffer_position`（RGBA32F，**渲染相对空间**，`Load` 直取不占 sampler）
//   7 = `gbuffer_normal`（RG16_SNORM oct 法线，`Load` 直取）
//   8 = TLAS（RtgiBake 烘焙持有的那枚，与 RTAO / contact_shadow_rt 同一枚，不另建）
//  15 = 点光矩图全 mip 采样（I2 Phase 3c，仅策略变体声明；point_shadow_evssm.slang）
//  16 = 线性 clamp sampler（同上；SamplerLibrary::ensureMaterialClamp）
//  22 = `scene.slang` 的 `sceneHeader`（本文件不读灯头，import scene 带出）
//  24 = `lights.slang` 的 `StructuredBuffer<GpuLight>`（`readLightCount` / `readGpuLight`，本 pass 的灯位）
//  31 = `scene.slang` 的 `sceneSsr`（本文件不读，import scene 带出）
//  35 = `scene.slang` 的 `rtgiParams`（只取 `rtgiGridShift.xyz` = 渲染原点 → RT 原点的平移）
//  54 = `scene_tables.slang` 的材质扩展表（P2b：按候选实例下标查 transmission/volume）
//  63 = 点光可见度输出 `RWStructuredBuffer<PointShadowWord>`（P2-I I1；按灯数伸缩）
//
// 🔴 6/7/8 与 contact_shadow_rt 同号：两者都是各自 pass 的私有绑定，descriptor heap 按
// 条目映射，不冲突；号若 C++ 侧与 shader 侧不一致，mapping 按 SPV 真声明裁掉 ⟹ 启动期
// `VUID-VkShaderCreateInfoEXT-flags-11292` 当场炸（响亮），不是静默读错堆槽。

import scene;   // octDecode（G-buffer 法线解码单一来源）+ readRtgiParams（binding 35，
                // 只取 rtgiGridShift.xyz 做「渲染相对 → RT 原点」平移）
import lights;  // GpuLight / readLightCount / readGpuLight（binding 24，本 pass 的灯位）
import scene_tables;  // P2b：readObjectMaterialExt（binding 54）按实例查透射率/体积参数
import transmission;  // P2b：volumeTransmittance（与 transparent.frag 同一份 Beer–Lambert）
// I2 Phase 2：策略变体（POINT_SHADOW_POLICY）才 import。旧 off/rt 档的原版 SPV 不经过这里
// ⟹ token 流与编译产物逐位不变；策略决策与采样几何各只有一份（前向与 DI 共用）。
#ifdef POINT_SHADOW_POLICY
import point_shadow_policy;  // 后端/SSP 决策（pointShadowBackendForLight / pointShadowSspForLight）
import point_shadow_rt;      // 锥内低差异采样几何（纯数学，无 binding）
import point_shadow_evssm;   // I2 Phase 3c：点光 EVSSM 采样（binding 15/16；与 DI final 共用）
#endif

[[vk::binding(6, 0)]] Texture2D<float4> positionTex;
[[vk::binding(7, 0)]] Texture2D<float2> normalTex;
[[vk::binding(8, 0)]] RaytracingAccelerationStructure g_tlas;

// P2-I I1：可见度输出 = 按灯数伸缩的 storage buffer（binding 63），每像素 words 个 uint，
// 每 uint 打包 4 盏灯（8-bit/灯，0 = 遮挡、255 = 亮//失效方向不压暗）；words 来自 scene header
// （0 = 未启用/无灯，本 pass 不写）。颜色附件仍保留（旧 4 通道语义仅供调试观察，不再有采样消费者）。
[[vk::binding(63, 0)]] RWStructuredBuffer<PointShadowWord> pointVisibilityOut;

// ---- 米制常数（项目世界单位 2026-11-17 归一到米）----
//
// 抬升 = 沿法向把射线原点推离表面 1 mm，防射线原点恰好落在三角形上时的自交。
// 🔴 **不抄 contact shadow 的 `kContactLiftRadii × SceneBounds.radius`**：那一枚是旧微缩世界
// （1 单位 ≈ 30 m）遗留的"按场景半径缩放"形态，米制下 1e-3 m 就是 1 mm，物理含义直接可读。
// 它远大于 G-buffer 位置在渲染相对空间的 float32 量化噪声（|P| ~ 1e-1，ulp ~ 6e-9），
// 又远小于室内家具的典型尺度，不会把真实近处遮挡一起抬过去。
static const float kPointLiftMeters = 1e-3;

// 自交地板 = 1e-4 m = 0.1 mm，只挡"原点与三角形共面"这一种退化命中。
// 比抬升小一个数量级：抬升之后仍留一道缝，不挡任何真实遮挡。
static const float kPointTMinMeters = 1e-4;

// 终点退让 = 1e-3 m = 1 mm：灯位到表面点距离减去这一段作 TMax，防射线在灯位处
// 打中灯自身几何（若灯是由实体几何表示的）。退让 1 mm 不改变遮挡语义。
static const float kPointTEndMarginMeters = 1e-3;

// P2b：VkRayFlagsFlagBitsKHR 的 FORCE_NO_OPAQUE = 0x2。
// 为什么必须强制非不透明：BLAS 几何在构建时标记为不透明（buildSceneBlas），不强制的话
// 不透明命中会被遍历器自动 commit、不会作为 non-opaque candidate 进入 `q.Proceed()` 循环
// ⟹ 本 pass 的候选循环一个命中都看不见，可见度恒 1 = 点光**完全没阴影**。
// 🔴 位图区分：0x2 = RAY_FLAG_FORCE_NO_OPAQUE（ray flag）；0x8 = 几何实例标志
// `VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR`（另一个枚举，不适用于 RayQuery 的
// TraceRayInline flags）。P2b 曾混用 0x8，实测导致点光阴影整体失效（前后图像差 ≈ 0）。
// Slang 自带的 `RAY_FLAG_FORCE_NON_OPAQUE` 常量同样是 DXR/HLSL 口径，这里仍按 Vulkan
// 位图写字面量，不混用两种编号。
static const uint kPointRayFlagsNonOpaque = 2u;

// 单条射线的候选命中上限：射线长度已被 TMax 截断，正常场景候选有限；这条只是死循环保险丝
// （超限 = 保留已累积的 trans 并停，不崩、不反转成全亮）。
static const uint kPointMaxCandidateHits = 64u;

// 每条射线最多记多少个“已穿过”的实例（同一实例只衰减一次的去重表）。
// 薄壳玻璃/灯罩有内外两层，不去重就是 T²（0.3 → 0.09）。超限时后续命中照旧衰减（保守于亮）。
static const uint kPointMaxPassedInstances = 8u;

// 累积透射率到此即视为完全遮挡（省后续候选；不是精确判据，0.01 已低于可感知）。
static const float kPointMinTransmittance = 0.01;

// 强自发光体（灯泡网格，如 two_story 的 M_LampBulb：emissive [1,0.72,0.4] × strength 6）
// 在点光阴影里按「不遮挡」跳过：点光源位于灯泡内部，否则每条表面→灯位射线都会先命中
// 自己的灯泡外壳（opaque，transmission=0）⟹ 点光被自己的灯泡整条杀掉（实测：灯不亮也
// 无硬影）。阈值 1.0 是线性亮度量级：普通 emissiveFactor ≤ 1 的弱自发光材质仍正常遮挡；
// 透射灯罩（transmission=0.3）仍走上面的透射衰减分支，不被这条跳过。
static const float kPointSelfEmissionLumaThreshold = 1.0;

// 天空判据阈值：G-buffer position 清 0 = 无几何。无量纲数值零判据，不动
// （同 contact_shadow_rt::kSkySqEps，理由逐字同那处：清的是精确 0，任何非零阈值都判得对）。
static const float kSkySqEps = 1e-12;

// 点光判据：GpuLight.params.y > 0.5 = 点光（0 = 定向光，见 lights.slang）。
static const float kPointLightTypeThreshold = 0.5;

#ifdef POINT_SHADOW_POLICY
// 策略变体：射线数与采样图案由 point_shadow_rt 的共享几何给（旧 8 条固定图案不再编译进本臂）。
#else
// 软点光阴影：灯半径 > 0（`GpuLight.params.z`，场景档 `lights[].radius`）时，在灯球张开的
// 锥内按均匀圆盘取这么多条可见度射线并平均。8 = 半影里 9 个电平（0..1 每 ⅛），成本 = 8×。
// 4 条只有 5 级、宽半影上肉眼可见阶梯（P2-H1 目检反馈），故 8；再往上成本线性涨而
// 电平数只 +1/档，性价比低。理想点光（radius = 0）恒 1 条 ⟹ 旧读数逐位不变（日景锚的构造性保证）。
static const uint kSoftPointRays = 8u;

// 黄金角（rad）：圆盘样本的方位角按它递进，N 点互不共线。
static const float kGoldenAngle = 2.39996323;
#endif

/// 一条「表面点 → 灯」的可见度射线（P2b 候选循环 + 透射穿透；口径见文件头）。
/// @param origin 已抬升的射线起点（RT 原点空间）
/// @param dir    单位方向（指向灯）
/// @param tMax   远界（表面点到灯的距离减退让）
/// @return 可见度 [0,1]（透射命中按 transmission × 体积透射率衰减后的标量）
float tracePointVisibility(float3 origin, float3 dir, float tMax, uint skipInstance = 0xFFFFFFFFu)
{
    RayDesc rd;
    rd.Origin = origin;
    rd.Direction = dir;
    rd.TMin = kPointTMinMeters;
    rd.TMax = tMax;
    // P2b：逐候选查询 + 透射穿透（口径见文件头与 kPointRayFlagsNonOpaque）。
    RayQuery<kPointRayFlagsNonOpaque> q;
    q.TraceRayInline(g_tlas, kPointRayFlagsNonOpaque, 0xFFu, rd);
    float trans = 1.0;
    uint passed[kPointMaxPassedInstances];
    uint passedCount = 0;
    uint candidateHits = 0;
    // 不 commit 任何候选 = 忽略它并继续（Slang/DXR 语义：Proceed 推进到下一个候选）。
    while (q.Proceed())
    {
        if (++candidateHits > kPointMaxCandidateHits)
            break;  // 保险丝：保留已累积的 trans，不崩
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            continue;
        const uint instance = q.CandidateInstanceIndex();  // = objectSlot（决定 A）
        if (instance == skipInstance)
            continue;  // 自发光灯具自身（灯位从发光图元导出）：不遮挡自己的光
        const ObjectMaterialExt ext = readObjectMaterialExt(instance);
        const float t = saturate(ext.transmission);
        if (t <= 0.0)
        {
            const ObjectDraw od = readObjectDraw(instance);
            const float emisLuma = dot(od.emissive.rgb, float3(0.2126, 0.7152, 0.0722));
            if (emisLuma > kPointSelfEmissionLumaThreshold)
                continue;  // 强自发光体（灯泡）不遮挡自己的点光源
            trans = 0.0;  // 不透明命中 = 硬遮挡
            break;
        }
        bool seen = false;
        for (uint k = 0; k < passedCount; ++k)
            seen = seen || passed[k] == instance;
        if (!seen)
        {
            // 体积染色按亮度折成一枚标量：可见度是单通道（RGBA8 的通道 i），三通道各
            // 衰减一次会让同一层玻璃在 RGB 上分家，而输出只有一个数。
            const float3 volume = volumeTransmittance(ext);
            const float volumeLuma = dot(volume, float3(0.2126, 0.7152, 0.0722));
            trans *= t * volumeLuma;
            if (passedCount < kPointMaxPassedInstances)
                passed[passedCount++] = instance;
        }
        if (trans <= kPointMinTransmittance)
            break;
    }
    return trans;
}

#ifdef POINT_SHADOW_POLICY
/// 策略变体的单灯可见度（I2 Phase 2/3c）：后端与 SSP 由 point_shadow_policy 决定。
/// off = 1.0（不压暗）；rtSsp = 锥内 ssp 条射线均值（radius <= 0 单射线 = 硬影语义）；
/// evssm = 点光 EVSSM 软可见度（灯不在图集时回退单条 RT 可见度射线）。
/// @param pixel 像素坐标：RT 圆盘旋转种子与 EVSSM 5 抽头旋转的唯一来源（确定性）
float pointLightVisibility(const GpuLight gl, float3 P, float3 N, float3 P_rt,
    uint lightIndex, float viewDepth, uint2 pixel)
{
    if (gl.params.y <= kPointLightTypeThreshold)
        return 1.0;  // 定向光：不归本 pass 管
    // 强度 0（color 全零）= 不发光 ⟹ 可见度无意义，按 1.0 早退省一条射线。
    if (dot(gl.color.rgb, gl.color.rgb) <= 0.0)
        return 1.0;
    const float3 toLight = gl.position.xyz - P;
    const float dist = length(toLight);
    if (dist <= kPointLiftMeters + kPointTMinMeters + kPointTEndMarginMeters)
        return 1.0;  // 退化距离：终点在抬升之后，TMax <= TMin，按 1.0
    const float3 L = toLight / max(dist, 1e-4);
    const float3 origin = P_rt + N * kPointLiftMeters;
    const float tMax = dist - kPointTEndMarginMeters;
    const uint skipInstance = gl.params.w > 0.5 ? uint(gl.params.w) - 1u : 0xFFFFFFFFu;
    const uint backend = pointShadowBackendForLight(lightIndex, viewDepth);
    if (backend == kPointShadowBackendOff)
        return 1.0;  // 该灯该层不跑点光阴影（失效方向 = 不压暗）
    if (backend == kPointShadowBackendEvssm)
    {
        // I2 Phase 3c / 光栅直接光阶段 3 批 3A（判据 D7）：入了 EVSSM 图集的灯走软可见度。
        // 未入图集（超动态预算 / di.raster 下静态灯已走静态八面体图集）：
        //  · hybrid 显式混合模式 → 回退单条 RT 可见度射线（不静默丢灯）；
        //  · 纯 evssm 光栅模式 → 直接 1.0，绝不隐式触发 RT 射线（超预算灯由接触阴影补齐）。
        if (pointShadowEvssmLightAvailable(lightIndex))
            return samplePointEvssm(lightIndex, P, N, pixel);
        if (pointShadowPolicyMode() == kPointShadowPolicyModeHybrid)
            return tracePointVisibility(origin, L, tMax, skipInstance);
        return 1.0;
    }
    const float radius = gl.params.z;
    const uint ssp = pointShadowSspForLight(lightIndex);
    if (radius <= 0.0)
        return tracePointVisibility(origin, L, tMax, skipInstance);  // 理想点光 = 单射线硬影
    const float tanTheta = pointShadowRtConeTanTheta(radius, dist);
    const float rotation = pointShadowRtRotation(pointShadowRtPixelSeed(pixel));
    float sum = 0.0;
    for (uint s = 0u; s < ssp; ++s)
        sum += tracePointVisibility(origin,
            pointShadowRtConeDirection(L, tanTheta, s, ssp, rotation), tMax, skipInstance);
    return sum / float(ssp);
}
#else
/// 单盏灯对像素表面点的可见度（P2-I I1：不再按 slot 1..3 截断，调用方按灯下标遍寻全部灯）。
/// 非点光 / 强度 0 / 退化距离 = 1.0（失效方向不压暗）；半径 > 0 走固定 N 射线软半影。
float pointLightVisibility(const GpuLight gl, float3 P, float3 N, float3 P_rt)
{
    if (gl.params.y <= kPointLightTypeThreshold)
        return 1.0;  // 定向光：不归本 pass 管
    // 强度 0（color 全零）= 不发光 ⟹ 可见度无意义，按 1.0 早退省一条射线。
    if (dot(gl.color.rgb, gl.color.rgb) <= 0.0)
        return 1.0;
    const float3 toLight = gl.position.xyz - P;
    const float dist = length(toLight);
    if (dist <= kPointLiftMeters + kPointTMinMeters + kPointTEndMarginMeters)
        return 1.0;  // 退化距离：终点在抬升之后，TMax <= TMin，按 1.0
    const float3 L = toLight / max(dist, 1e-4);
    const float3 origin = P_rt + N * kPointLiftMeters;
    const float tMax = dist - kPointTEndMarginMeters;
    // 灯半径（GpuLight.params.z）> 0 = 有面积的灯 ⟹ 在它张开的锥内多采样（软半影）；
    // 0 = 理想点光 ⟹ 单条射线，与旧路径逐位同。
    const uint skipInstance = gl.params.w > 0.5 ? uint(gl.params.w) - 1u : 0xFFFFFFFFu;
    const float radius = gl.params.z;
    if (radius <= 0.0)
        return tracePointVisibility(origin, L, tMax, skipInstance);
    // 灯球对表面点的角半径：sinθ = r / d（d ≤ r 钳到接近半球）。
    const float sinTheta = min(radius / max(dist, 1e-4), 0.999);
    const float tanTheta = sinTheta / sqrt(max(1.0 - sinTheta * sinTheta, 1e-6));
    // 与 L 正交的基（helper 不平行于 L）。
    const float3 helper = abs(L.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 t1 = normalize(cross(L, helper));
    const float3 t2 = cross(L, t1);
    float sum = 1.0f * 0.0f;
    for (uint s = 0u; s < kSoftPointRays; ++s)
    {
        // 均匀圆盘：径向 sqrt((s+½)/N) + 黄金角方位 ⟹ N 点铺满单位圆盘。
        const float u = sqrt((float(s) + 0.5) / float(kSoftPointRays));
        const float phi = float(s) * kGoldenAngle;
        const float3 d = normalize(L + (t1 * (u * cos(phi)) + t2 * (u * sin(phi))) * tanTheta);
        sum += tracePointVisibility(origin, d, tMax, skipInstance);
    }
    return sum / float(kSoftPointRays);
}
#endif

struct PointShadowInput
{
    float4 position : SV_Position;  // 像素中心（framebuffer 坐标，xy 可直接当像素号）
    float2 uv       : TEXCOORD0;   // light.mesh 透传的 framebuffer 对齐 uv（本 pass 不用）
};

[shader("fragment")]
float4 main(PointShadowInput input) : SV_Target0
{
    // channel 0 = 太阳恒 1.0（本 pass 只管点光，定向光仍走 CSM + contact shadow）。
    float4 visibility = float4(1.0, 1.0, 1.0, 1.0);
    const uint words = readScenePointShadowWords();
    if (words == 0u)
        return visibility;
    const uint2 renderSize = readSceneRenderSize();
    const uint2 pU = uint2(input.position.xy);
    if (pU.x >= renderSize.x || pU.y >= renderSize.y)
        return visibility;
    const uint pixelBase = (pU.y * renderSize.x + pU.x) * words;
    const int2 px = int2(pU);
    // 渲染相对空间（G-buffer 的原生空间）。天空像素 = 位置清 0，与 light.frag 同款判据。
    const float3 P = positionTex.Load(int3(px, 0)).xyz;
    if (dot(P, P) < kSkySqEps)
    {
        for (uint w = 0u; w < words; ++w)
        {
            PointShadowWord word;
            word.packed = 0xFFFFFFFFu;
            pointVisibilityOut[pixelBase + w] = word;
        }
        return visibility;
    }
    // 射线要在 **RT 原点空间**追（TLAS 的实例矩阵住那个空间，烘焙时冻结的那枚原点），
    // 而 P 住**渲染相对**空间 ⟹ 平移 rtgiGridShift.xyz（= 渲染原点 − RT 原点）。
    // 🔴 用 rtgiGridShift 而不是 surfaceParams.yzw：后者门关写 0 是它有单测钉的既有契约；
    // rtgiGridShift.xyz 无条件写（同 contact_shadow_rt 那条注释）。
    const float3 P_rt = P + readRtgiParams().rtgiGridShift.xyz;
    const float3 N = octDecode(normalTex.Load(int3(px, 0)).xy);
    const uint lightCount = readSceneLightCount();
#ifdef POINT_SHADOW_POLICY
    // 策略变体：视深 = 接收面到相机的线性深度（米，layer_metric 的口径）；像素坐标是
    // RT 圆盘旋转与 EVSSM 抽头旋转的种子（不吃帧号 ⟹ 同帧重跑逐位确定）。
    const float viewDepth = sceneViewDepth(P);
#endif
    // 每个像素写 words 个 uint；每 uint 打包 4 盏灯（8-bit/灯，0 = 遮挡、255 = 亮）。
    for (uint w = 0u; w < words; ++w)
    {
        uint packed = 0xFFFFFFFFu;
        for (uint c = 0u; c < 4u; ++c)
        {
            const uint i = w * 4u + c;
            if (i >= lightCount)
                break;  // 尾字节保持 0xFF（失效方向 = 不压暗）
#ifdef POINT_SHADOW_POLICY
            const float vis = pointLightVisibility(readGpuLight(i), P, N, P_rt, i, viewDepth,
                pU);
#else
            const float vis = pointLightVisibility(readGpuLight(i), P, N, P_rt);
#endif
            const uint byte = uint(saturate(vis) * 255.0 + 0.5);
            packed = (packed & ~(0xFFu << (c * 8u))) | (byte << (c * 8u));
            if (i < 4u)
                visibility[i] = vis;  // 颜色附件保留旧 4 通道观察面（无采样消费者）
        }
        PointShadowWord word;
        word.packed = packed;
        pointVisibilityOut[pixelBase + w] = word;
    }
    return visibility;
}
