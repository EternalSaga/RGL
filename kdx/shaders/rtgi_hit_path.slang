// rtgi_hit_path.slang —— RTGI 烘焙**共享命中路径**（MASK 重打 + 命中着色准备 + 出射分支）。
//
// 【它是什么 / 吸收源】
// 本模块从 `rtgi_probe_grid.comp.slang` 主循环里**逐字搬出**命中路径（C2c-1 后半：
// docs/渲染共享底座_plan.md §5.4「命中着色单源」）：
//   ① `g_tlas` / `g_colors` / `g_hitCounter` / `g_instances` / `g_masks` / `g_textures` /
//      `g_maskStats` / `g_wet` 八个 binding 声明（**绑定号与变量名逐字不变**，仍由按名映射的
//      compute 访问表/绑定表消费）；
//   ② MASK alpha-test 拒绝后从 t+ε 重打的循环（上界/ε = `rtgi_probe_grid.slang` 的
//      `kRtgiMaskMaxAttempts` / `kRtgiMaskRayEpsilon`）与 `g_maskStats` / `g_hitCounter`
//      的原子记账口径；
//   ③ 命中处 UV（`rtgiHitUv`）、重心重建残差、baseColor 纹理采样（albedo 颜色 + MASK alpha，
//      `rtgiMaskTexel` + `Texture2D::Load`）、ORM 采样、静态材质表读取（`g_colors[idx]`）、
//      `rtgiHitNormal`、`applyWetSurface` 湿面调制；
//   ④ `rtgiHitRadiance`（基准单弹射）与场 `lambertOutgoing`（修正轮 / C2c-2 命中面读已安装
//      F_k）的**出射分支**（`rtgiShadeBakeHit`）。
// 漫反射烘焙（`rtgi_probe_grid.comp.slang`）与 C2c-2 镜面烘焙只调本模块这一份；两边各抄一份
// MASK/材质/wet 算式会只在边界上分叉，不报错也不崩——正是本项目反复登记的「看起来对」形态。
//
// 【为什么 `RaytracingAccelerationStructure` 必须留在模块全局（不能当形参）】
// Ray query 的 TLAS 是不透明句柄，SPIR-V 的描述符/不透明类型不能作为函数形参传递（只做
// 局部句柄的 `RayQuery` 也不可跨函数传），所以它只能作为模块级 binding 声明、由使用它的
// 函数直接引用。先例 = `lights.slang` 的 binding 24（`lightArray` 声明在模块全局、读端只经
// `readGpuLight`；改它的模块不引入新绑定面/新依赖边）。本文件同样把八个绑定收在自己名下，
// 入口与 C2c-2 只 import 本模块，绑定名/号与搬出前逐字相同 ⟹ 计算访问表与按名映射零变化。
//
// 【能力边界（第一版，写进注释也写进判据）】
// 只做**单次命中 + 命中面漫反射出射**（Lambert）：
//   · 无二次镜面反射 / 无透明混合 / 无自发光 / 无动态几何 / 无动态灯数组；透射面
//     （窗玻璃）按共享 `materialIsTransmissive` 穿透到后方表面；
//   · 命中面直接光沿用 `rtgi_hit_lighting.slang`（灯数组 + 头区单灯回落，逐灯先过
//     遮挡射线 `IRtgiLightVisibility`；太阳/点光在命中点被墙挡 = 不加）。场就绪时命中面
//     入射光 = 场辐照度 + 命中点处的直接光：基准/镜面探针（`fieldIteration=0`）与未就绪
//     回落都走 `rtgiHitRadiance`；漫反射修正轮（`fieldIteration ≥ 1`）只做残余反弹，走
//     `lambertOutgoing`（直接光已在 F0 算过，不重复加；基准段命中面也不再加未遮挡天空
//     env，避免封闭室内漏天光）；
//   · 天空可见性射线（`rtgiRayBlocked`）与表面命中共用同一套 MASK 重打口径；
//   · 不做闭式/能量修正（C2c 基线沿用漫反射共享命中着色并如实记 flags）。
//
// 【零漂移纪律】
// 本文件是纯搬移：算术式、运算顺序、原子统计口径、绑定名号与搬出前逐字相同（不"顺手优化"、
// 不改 FMA 重排、不改顺序）。判据 = 同机同场景 HEAD 原入口 vs 本共享路径的烘焙 dump 逐字节
// 一致 + 源树契约测试（tests/test_rtgi_bake.cppm / test_material_lobes.cppm / test_restir_gi.cppm）
// + `just rtgi-gate-on` 链路判据全中（逐位截图锚只 WARN 且在本机换回 HEAD 原 shader 同样不命中，
// 不是本刀引入）。

import rtgi_probe_grid;  // RtgiProbeGrid{Color,Counter,Instance,Mask,MaskStat,Wet} + rtgiMaskAccept/Texel/常量
import rtgi_hit;         // rtgiHitNormal / rtgiHitUv（命中几何与 UV 的唯一实现）
import rtgi_hit_lighting;  // rtgiHitRadiance（基准单弹射命中面出射辐亮度）
import rtgi_units;       // lambertOutgoing（场分支的 π 唯一出处）
import wet_surface;      // applyWetSurface / WetSurfaceParams / WetSurfaceInput（湿面调制）
import rtgi_hit_material;  // rtgiHitSurfaceMaterial（baseColor/ORM → 统一 MaterialLobes 单点派生）
import material_transport;  // SurfaceMaterial（命中面派生切片）

// ── 搬入的 binding 声明（号/名与旧 `rtgi_probe_grid.comp.slang` 逐字一致）──────────────
[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(2)]] StructuredBuffer<RtgiProbeGridColor> g_colors;
[[vk::binding(4)]] RWStructuredBuffer<RtgiProbeGridCounter> g_hitCounter;  // 命中计数（整数原子和
                                                           //   与次序无关 ⟹ 确定性不破；汇总行的
                                                           //   hits 读数）
[[vk::binding(11)]] StructuredBuffer<RtgiProbeGridInstance> g_instances;  // M1：实例几何表
                                                           //   （顶点池 BDA/步长/ObjectDraw 下标）；
                                                           //   命中处读 UV 的唯一来源
[[vk::binding(13)]] StructuredBuffer<RtgiProbeGridMask> g_masks;  // M1b：逐实例 MASK 判定输入
                                                           //   （textureId/cutoff/isMask）
[[vk::binding(14)]] Texture2D<float4> g_textures[];  // M1b：纹理段**连续**数组（绑定 = 段首槽；
                                                           //   元素 i 就在槽 begin+i）——`Load`
                                                           //   不需要 sampler，避免再给 compute
                                                           //   工厂加 sampler-heap 映射面
[[vk::binding(15)]] RWStructuredBuffer<RtgiProbeGridMaskStat> g_maskStats;  // M1b 对拍：逐实例
                                                           //   判定/拒绝记账（与 g_masks 同序）
// A3c 收尾：命中面湿面调制参数快照（单元素；启动期上传一次，体/表面烘焙共用）。
// 为什么不进 push：`RtgiProbeGridPush` 已 128B（Vulkan 最小 128B 上限，probeBase 占满
// 最后一格）；不读 scene=启动期还没写。
[[vk::binding(17)]] StructuredBuffer<RtgiProbeGridWet> g_wet;

/// 烘焙命中面湿面参数快照（把 `RtgiProbeGridWet` 的扁平字段翻译成 `WetSurfaceParams`，
/// 并把 (rtOrigin − wetSceneAnchor).xz 作为图案锚定偏移一并带回）。
struct RtgiBakeWet
{
    WetSurfaceParams params;  // 湿面调制标量参数（唯一来源 = `wet_surface.slang`）
    float2 anchorXZ;          // = float2(rtToWetAnchorX, rtToWetAnchorZ)
};

/// 读 `g_wet[0]` 并构造共享湿面参数快照（与旧入口主循环头部逐字同一映射）。
RtgiBakeWet rtgiBakeWetRead()
{
    const RtgiProbeGridWet wetRec = g_wet[0];
    RtgiBakeWet r;
    r.params.strength = wetRec.strength;
    r.params.dark = wetRec.dark;
    r.params.roughLo = wetRec.roughLo;
    r.params.roughHi = wetRec.roughHi;
    r.params.rippleAmp = wetRec.rippleAmp;
    r.params.puddleFreqRadii = wetRec.puddleFreqRadii;
    r.params.ssrGateLo = wetRec.ssrGateLo;
    r.params.ssrGateHi = wetRec.ssrGateHi;
    r.params.sceneRadius = wetRec.sceneRadius;
    r.anchorXZ = float2(wetRec.rtToWetAnchorX, wetRec.rtToWetAnchorZ);
    return r;
}

/// 一次烘焙射线的命中结果（`materialValid = false` 的命中 = 越界实例：不贡献光照、不增 hits，
/// 但仍走天空遮挡分支与调试记录——与旧入口逐字同口径）。
struct RtgiBakeHit
{
    bool hit;           // 是否有最终存活命中（MASK 接受或无需 MASK）
    bool materialValid; // 命中实例是否在 `instanceCount` 内（静态材质表有效）
    uint instanceIndex; // 命中实例下标（hit=false 时为 0）
    float2 uv;          // 命中三角插值 UV（miss/越界 = 0）
    float baryResidual; // |P − 重心重建 P|（米；miss/越界 = 0）
    float3 P;           // 命中点（RT 原点空间；miss = 0）
    float3 N;           // 命中点几何法向（经 wet 调制；miss/越界 = 0）
    float3 diffuseBase; // 命中面漫反射基色（静态材质表经 baseColor/ORM 派生 + wet 调制；miss/越界 = 0）
};

/// 沿一条射线做 MASK 重打 + 命中着色准备（逐字搬自 `rtgi_probe_grid.comp.slang` 主循环）。
///
/// @param rd                      烘焙射线（入口已设 TMin = kGridTMin / TMax = push.tMax）
/// @param rayFlags                VkRayFlagsKHR 位图（入口 = push.rayFlags，恒 NONE）
/// @param instanceCount           静态表长度（= 颜色/几何/掩膜表长度；越界索引 = materialValid=false）
/// @param wetP                    湿面参数（`rtgiBakeWetRead().params`）
/// @param wetAnchorXZ             湿面图案锚定偏移（`rtgiBakeWetRead().anchorXZ`）
/// @param maskRejectCounterIndex  MASK 拒绝计数落在 `g_hitCounter` 的下标（= push.maskRejectIndex）
/// @return 命中结果；循环耗尽/未命中/TMin 越界 = 全零的 miss 结果
RtgiBakeHit rtgiTraceBakeHit(RayDesc rd, uint rayFlags, uint instanceCount,
    WetSurfaceParams wetP, float2 wetAnchorXZ, uint maskRejectCounterIndex)
{
    RtgiBakeHit r;
    r.hit = false;
    r.materialValid = false;
    r.instanceIndex = 0u;
    r.uv = float2(0.0, 0.0);
    r.baryResidual = 0.0;
    r.P = float3(0.0, 0.0, 0.0);
    r.N = float3(0.0, 0.0, 0.0);
    r.diffuseBase = float3(0.0, 0.0, 0.0);

    // 🔴 逐位零漂移的实测事实（C2c-1，strixhalo-gentoo / Radeon 8060S / RADV）：
    // 旧入口在 MASK 重打循环之前另有一条结果无人消费的 `TraceRayInline(rd)`。语义上可删，
    // 但实测删掉后烘焙 dump 里 2 条 MASK 边界射线改命中实例（hit idx 1325759 / 1326423：
    // 实例 324 → 791；cells 虽同值，hits/uv dump 不再逐位同）——是驱动/编译器对同函数内
    // RayQuery 序列的敏感行为。为满足"旧烘焙零漂移、不顺手优化"，原样保留这条前置 query
    // （结果变量不消费；C2c-2 复用同一路径时行为一致）。
    {
        RayQuery<RAY_FLAG_NONE> qWarm;
        qWarm.TraceRayInline(g_tlas, rayFlags, 0xFFu, rd);
        qWarm.Proceed();
    }

    // M1b：alpha-test 拒绝后从 t+ε **重打**。ray query 的不透明三角形命中不能原地
    // ignore（Proceed 直接进 Committed），所以用重打循环；上界与 ε 走共享常量
    // （`kRtgiMaskMaxAttempts` / `kRtgiMaskRayEpsilon`，rtgi_probe_grid.slang 是唯一来源），
    // 超过按 miss 处理（`zerot` 不写，hits 读数自然反映；不许把"没找到存活表面"当命中）。
    float tStart = rd.TMin;
    for (uint attempt = 0u; attempt < kRtgiMaskMaxAttempts + kRtgiTransmissionMaxHits; ++attempt)
    {
        if (tStart >= rd.TMax)
            break;
        RayDesc rdTry = rd;
        rdTry.TMin = tStart;
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_tlas, rayFlags, 0xFFu, rdTry);
        q.Proceed();
        if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            break;
        const uint idx = q.CommittedInstanceIndex();
        // 透射面（窗玻璃）：GI 次级射线穿过，不按不透明命中/吸收；继续追玻璃后方。
        if (idx < instanceCount)
        {
            const RtgiProbeGridColor tc = g_colors[idx];
            if (materialIsTransmissive(tc.behaviorFlags, tc.transmission))
            {
                tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
                continue;
            }
        }
        // 命中点（RT 原点空间，与灯位置同一空间：装配层把灯数组也相对 RT 原点上传）。
        const float3 P = rd.Origin + rd.Direction * q.CommittedRayT();
        float2 uv = float2(0.0, 0.0);
        float resid = 0.0;
        float4 baseTexel = float4(1.0, 1.0, 1.0, 1.0);
        float4 ormTexel = float4(1.0, 1.0, 1.0, 1.0);
        if (idx < instanceCount)
        {
            // M1a：命中处的几何访问（顶点池 BDA）。硬件重心坐标 `(b1, b2)` 与 GT pipeline
            // 的 `attrs.barycentrics` 同一 Vulkan 约定 ⟹ 两侧不必各写一套重心公式。
            // 残差 = |P − (b0·P0+b1·P1+b2·P2)|：读错基址/步长/三角形索引时它会立刻变大。
            const RtgiProbeGridInstance gi = g_instances[idx];
            const uint64_t vaddr
                = (uint64_t(gi.vertexAddressHi) << 32) | uint64_t(gi.vertexAddressLo);
            const uint stride = gi.vertexStride;
            const uint64_t vb = vaddr + uint64_t(q.CommittedPrimitiveIndex() * 3u)
                * uint64_t(stride);
            const float2 bc = q.CommittedTriangleBarycentrics();
            uv = rtgiHitUv(g_instances, instanceCount, idx,
                q.CommittedPrimitiveIndex(), bc);
            // 🔴 顶点是**局部空间**（BLAS 几何吃模型顶点，世界变换在 TLAS 实例上）——
            // 交点必须经 WorldToObject 转回局部再比，否则残差 = 实例变换尺度。
            const float3 p0 = *(float3*)(uint64_t(vb));
            const float3 p1 = *(float3*)(uint64_t(vb + uint64_t(stride)));
            const float3 p2 = *(float3*)(uint64_t(vb + 2u * uint64_t(stride)));
            const float3 Pl = mul(q.CommittedWorldToObject3x4(), float4(P, 1.0));
            const float3 Pb = (1.0 - bc.x - bc.y) * p0 + bc.x * p1 + bc.y * p2;
            resid = length(Pb - Pl);
            // A3c-4：命中面 baseColor 纹理（albedo 颜色 + MASK alpha）+ ORM 纹理采样（UV 采样；
            // 无纹理 = 白，回落 factor）。SH9 体场当前只做 Lambert，ORM 决定命中面的
            // metallic/roughness 路由（bistro 131/132 factor=1 但真实 metallic 在 ORM.B=0）。
            const RtgiProbeGridMask m0 = g_masks[idx];
            if (m0.textureId != 0xFFFFFFFFu)
            {
                // baseColorTexture 一次采样同时供 MASK alpha-test 与命中面 albedo
                //（`rtgi_hit_material.slang` 乘 baseColorFactor），非 MASK 也要采。
                // 索引必须 NonUniform（逐 lane 纹理下标；同 MASK 分支理由）。
                const uint texId = NonUniformResourceIndex(m0.textureId);
                uint tw = 1u, th = 1u;
                g_textures[texId].GetDimensions(tw, th);
                const int2 pix = rtgiMaskTexel(uv, tw, th);
                baseTexel = g_textures[texId].Load(int3(pix, 0));
            }
            if (m0.ormTextureId != 0xFFFFFFFFu)
            {
                const uint ormId = NonUniformResourceIndex(m0.ormTextureId);
                uint ow = 1u, oh = 1u;
                g_textures[ormId].GetDimensions(ow, oh);
                const int2 opix = rtgiMaskTexel(uv, ow, oh);
                ormTexel = g_textures[ormId].Load(int3(opix, 0));
            }
        }
        // M1b：二值 alpha-test（与光栅 `ObjectDraw::alphaDiscard` 同一语义，判定本体 =
        // `rtgiMaskAccept` 唯一来源）。`Load` 不需要 sampler：光栅用 wrap sampler，
        // 这里走共享的 `rtgiMaskTexel` 手动 frac + clamp。
        bool accept = true;
        if (idx < instanceCount)
        {
            const RtgiProbeGridMask m = g_masks[idx];
            accept = rtgiMaskAccept(m, baseTexel.a);
            if (m.isMask != 0u && m.textureId != 0xFFFFFFFFu)
            {
                // 对拍记账：分母 = 真的做过判定的次数（不是"命中过这个实例"——那是另一
                // 个数，会把比例稀释）。两条累加都在同一个分支里，避免"记了分子忘分母"。
                InterlockedAdd(g_maskStats[idx].evaluated, 1u);
                if (!accept)
                    InterlockedAdd(g_maskStats[idx].rejected, 1u);
            }
        }
        if (!accept)
        {
            InterlockedAdd(g_hitCounter[maskRejectCounterIndex].hits, 1u);
            tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
            continue;
        }
        r.hit = true;
        r.instanceIndex = idx;
        r.uv = uv;
        r.baryResidual = resid;
        r.P = P;
        if (idx < instanceCount)
        {
            r.materialValid = true;
            const RtgiProbeGridColor c = g_colors[idx];
            float3 triPos[3] = q.CommittedGetIntersectionTriangleVertexPositions();
            float3 hitN = rtgiHitNormal(triPos[0], triPos[1], triPos[2], rd.Direction,
                q.CommittedObjectToWorld3x4());
            const SurfaceMaterial hitMat = rtgiHitSurfaceMaterial(c, baseTexel.rgb, ormTexel);
            float3 diffuseBase = hitMat.diffuseBase;
            // A3c 收尾：先 wet_surface 调制 diffuseBase 与 hitN，再算 envE / 直光 / 体场采样。
            // P 住 RT 原点空间 ⟹ 图案自变量 = P + (rtOrigin − wetSceneAnchor)（与 deferred
            // 的 world − anchor 严格等价；double 域做差在 CPU 侧完成）。strength<=0 或干面
            // k<=0 时 applyWetSurface 逐位返回输入 = 精确 no-op。
            WetSurfaceInput hitWetIn;
            hitWetIn.albedo = diffuseBase;
            hitWetIn.roughness = hitMat.roughness;
            hitWetIn.normal = hitN;
            hitWetIn.worldMinusAnchorXZ = P.xz + wetAnchorXZ;
            const WetSurfaceResult hitWet = applyWetSurface(wetP, hitWetIn);
            diffuseBase = hitWet.albedo;
            hitN = hitWet.normal;
            r.diffuseBase = diffuseBase;
            r.N = hitN;
        }
        else
        {
            // 越界实例：保持旧行为（命中事实写 HitRec，但不贡献光照、不增 hits、仍走天空遮挡）。
            r.materialValid = false;
            r.N = float3(0.0, 0.0, 0.0);
            r.diffuseBase = float3(0.0, 0.0, 0.0);
        }
        return r;
    }
    return r;
}

/// 沿射线做**仅遮挡判定**（MASK alpha-test 重打；与表面命中同一口径，不写命中/UV/统计记账）。
/// 供烘焙天空逐格可见性使用：被挡 = true，miss 或重打耗尽 = false。
/// 重打上界/ε 与 `rtgiTraceBakeHit` 同源（`kRtgiMaskMaxAttempts` / `kRtgiMaskRayEpsilon`）。
bool rtgiRayBlocked(RayDesc rd, uint rayFlags, uint instanceCount)
{
    float tStart = rd.TMin;
    for (uint attempt = 0u; attempt < kRtgiMaskMaxAttempts + kRtgiTransmissionMaxHits; ++attempt)
    {
        if (tStart >= rd.TMax)
            return false;
        RayDesc rdTry = rd;
        rdTry.TMin = tStart;
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_tlas, rayFlags, 0xFFu, rdTry);
        q.Proceed();
        if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            return false;
        const uint idx = q.CommittedInstanceIndex();
        if (idx < instanceCount)
        {
            const RtgiProbeGridColor tc = g_colors[idx];
            if (materialIsTransmissive(tc.behaviorFlags, tc.transmission))
            {
                tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
                continue;
            }
            const RtgiProbeGridMask mask = g_masks[idx];
            if (mask.isMask != 0u && mask.textureId != 0xFFFFFFFFu)
            {
                const float2 uv = rtgiHitUv(g_instances, instanceCount, idx,
                    q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics());
                const uint texId = NonUniformResourceIndex(mask.textureId);
                uint tw = 1u, th = 1u;
                g_textures[texId].GetDimensions(tw, th);
                const int2 pix = rtgiMaskTexel(uv, tw, th);
                const float4 baseTexel = g_textures[texId].Load(int3(pix, 0));
                if (!rtgiMaskAccept(mask, baseTexel.a))
                {
                    tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
                    continue;
                }
            }
        }
        return true;
    }
    return false;
}

/// 烘焙直接光遮挡判据（hit_path 共享）：命中点已在 RT 原点空间；光线沿灯方向追到远界，
/// 被不透明几何/未穿透 MASK 挡住 = true。复用 `rtgiRayBlocked`（与天空可见性同一套 MASK
/// 重打与透射穿透口径），不另写第二份射线循环。
static const float kRtgiBakeShadowTMin = 0.1;  // 同 `rtgi_probe.comp.slang::kProbeTMin` 口径

struct RtgiBakeLightVisibility : IRtgiLightVisibility
{
    uint rayFlags;
    uint instanceCount;
    float tMax;

    bool occluded(float3 hitP, float3 dir, float tMaxOverride)
    {
        RayDesc rd;
        rd.Origin = hitP;
        rd.Direction = dir;
        rd.TMin = kRtgiBakeShadowTMin;
        rd.TMax = min(tMaxOverride, tMax);
        return rtgiRayBlocked(rd, rayFlags, instanceCount);
    }

    float directionalTMax() { return tMax; }
};

/// 命中面出射分支的输入（把入口的场景光照快照与场查表结果一次传齐；本模块不读 push）。
struct RtgiBakeHitShadeInput
{
    float3 diffuseBase;      // 命中面漫反射基色（已含 ORM 派生材质与 wet 调制）
    float3 hitN;             // 命中面几何法向（已翻向射线来向、经 wet 调制）
    float3 hitP;             // 命中点（RT 原点空间）
    float3 envIrradiance;    // 基准/回落分支的环境辐照度（已乘 envIntensity；场就绪时置 0）
    float3 fieldIrradiance;  // 场就绪时的 F_k 辐照度（基准段置 0）
    float3 sunDirection;     // 主光照射方向（回落用）
    float3 sunColor;         // 主光颜色 × 强度（回落用）
    float3 ambient;          // 场景头区 ambient（回落用）
    uint fieldIteration;     // 当前 Neumann 修正轮（0 = 基准单弹射；k ≥ 1 = 第 k 轮修正）
    bool fieldReady;         // true = 场已就绪；false = 回落未遮挡天空 SH 口径
    uint rayFlags;           // 入口 push.rayFlags（阴影射线同一组 VkRayFlags）
    uint instanceCount;      // 入口 push.instanceCount（颜色/MASK 表长度）
    float shadowTMax;        // 入口 push.tMax（定向光阴影远界）
};

/// 命中面出射辐亮度（**唯一分支点**：漫反射烘焙与 C2c-2 镜面烘焙共用）。
///
/// 场已就绪且 `fieldIteration ≥ 1`（漫反射 Neumann 修正轮）：`fieldIrradiance` 是上一轮
/// 修正量 C_{k−1}，直接光已在 F0 里算过一次 ⟹ 只做 `lambertOutgoing` 残余反弹。
/// 其余情况（基准单弹射 / 镜面探针命中面 `fieldIteration=0` / 场未就绪回落）走
/// `rtgiHitRadiance`：场就绪时把求得的场辐照度当环境项，再加命中点实际直接光/ambient；
/// 未就绪时用调用方给的 envIrradiance（与 ReSTIR init 同一份共享函数）。
/// 能力边界第一版单次命中 + 命中面漫反射出射，无二次镜面/透射/透明/自发光/动态几何/动态灯。
float3 rtgiShadeBakeHit(const RtgiBakeHitShadeInput s)
{
    if (s.fieldReady && s.fieldIteration != 0u)
        return lambertOutgoing(s.fieldIrradiance, s.diffuseBase);
    const float3 envIrradiance = s.fieldReady ? s.fieldIrradiance : s.envIrradiance;
    RtgiBakeLightVisibility visibility;
    visibility.rayFlags = s.rayFlags;
    visibility.instanceCount = s.instanceCount;
    visibility.tMax = s.shadowTMax;
    return rtgiHitRadiance<RtgiBakeLightVisibility>(s.diffuseBase, s.hitN, s.hitP,
        s.sunDirection, s.sunColor, s.ambient, envIrradiance, visibility);
}
