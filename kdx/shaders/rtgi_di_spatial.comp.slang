// rtgi_di_spatial.comp.slang —— ReSTIR DI **Stage 4c-2**：同帧空间重采样（spatial reuse）
// （规格 §4.3）。
//
// ## 本刀做什么 / 不做什么
//
// **做**：读 temporal 输出的 DI reservoir（`rtgi_di_tmp_res0/1`），按规格 §5.1 的 DI 默认档做
// **1 个邻居**的空间复用（半径 32 个**全分辨率**像素、法向 0.5、线性视深相对差 0.1、
// 完整材质相似），写 `rtgi_di_spatial_res0/1`（final shading 的输入）：
//
//   ① `stream.MergeUpstream(self, 0.5, self.targetPdf)`（本像素自己；累加器从空起）
//   ② 邻居：反射夹回取下标 → 表面匹配 + 材质相似 → 邻居 reservoir 有效 → 在当前接收面现算
//      `tNb` → `stream.MergeUpstream(r, random, tNb)`
//   ③ 归一化（Basic 档的两轮 `pi`/`piSum`，细节见下面「Basic 的细节」）
//
// 与 temporal 的 Combine/Finalize 是**同一套**（唯一实现 = `rtgi_di_reservoir.slang`），
// 差别只在"候选从哪来"：temporal 是上一帧的同像素，spatial 是本帧的邻居像素。
//
// ## 🔴 论文口径：邻居只按**有效性**筛选
//
// 每个邻居的入选条件只有三条：表面匹配（法向/显深）、材质相似、reservoir 有效
// （`diReservoirIsValid`，即 `M>0 && targetPdf>0 && weightSum>0 && lightIndex<maxLights`）。
// 邻居数恒 = `neighborCount`（默认 1）。
//
// ⚠ 「有效」在本 pass 是**着色资格**，不是"有没有候选数"：initial 的遮挡那一档（规格 §4.1 的
// 保 `M` 清样本）会原样穿过 temporal 到这里，中心与邻居两侧都必须拒掉它（拿 `lightIndex = 0`
// 去取灯、拿 `targetPdf = 0` 起算 `piSum` 都错）。唯一例外 = Basic 第二轮的 `piSum += ps · M`：
// 那里的 `M` 就是候选数，无效邻居本来就进分母（规格 §7「DI 邻居 reservoir 无效」那一行），
// 所以那一档**自 2026-11-14 起**会带上被遮挡邻居的 16（以前恒 0，因为旧 initial 连 `M` 一起清）。
//
// 参考实现在观察到画质问题之后补过两条**启发式**，本规格正文与公开论文都没有，已删除
// （2026-11-13，判决与理由 = 规格 §9 第 26 行）：
//   · **disocclusion boost**：中心 `M < targetHistoryLength` 时把邻居数提升到
//     `max(numDisocclusionBoostSamples, numSamples)`。它的默认 `targetHistoryLength = 0` ⟹
//     分支恒假 ⟹ 在本仓从来就是死代码（"接了机制、档位是 0" 不等于它有效）。
//   · **discountNaiveSamples**：邻居 `M <= 2`（阈值 `NAIVE_SAMPLING_M_THRESHOLD`）时跳过它。
// 要接回来必须先有本仓自己的画质读数证明它治的是真问题，并配一条能红的判据（只加参数不算接回）。
//
// 参考实现的 `spatialDistance += 未夹回的 offset`（供 final 的可见性复用判屏幕距离）已随
// 可见性复用一起删除（2026-11-13，规格 §9 第 31 行）：reservoir 不再携带屏幕距离。
//
// ## 两种 mode（规格 §4.3：`biasCorrectionMode` 的 Basic / Pairwise）
//
//   · **Basic（0，默认）**：4c-3a 落地的两轮 `pi/piSum` 归一化（下面第一段）。规格 §4.3 的
//     默认档 = Basic ⟹ 本仓默认档也是它。
//   · **Pairwise（1，非默认，配置 `rtgi.di_pairwise`）**：4c-3b 新增（规格 §4.3 的非默认档，
//     §9 第 24 行）：`O(N)` 的 MIS —— 每个邻居与中心样本做一对，最后用累加器里的**过权记账**
//     把中心样本补流一次，再按 `max(1, validSpatialSamples)` 收尾。
//   · **Raytraced（2，非默认，配置 `rtgi.di_raytraced`）**：C2b —— 走 Basic 的两轮归一化，
//     但每个邻居先从**它自己那块面** `ns.pos` 向它样本的灯追一根保守可见性射线，查**当前
//     TLAS**（邻居是本帧表面，不是上一帧几何；不为了"对称"错用 previous TLAS）。命中即
//     从 RIS 与第二轮 piSum 中一起剔除该邻居（清 `cachedResult` 位）。
// 三种 mode **不会同时跑**；`biasCorrectionMode` 由 push 给。
//
// **Basic 的细节**（4c-3a 落地，未改）：规格 §4.3「默认档 = Basic（两轮归一化）」的两轮结构：
//   第一轮：RIS 合并，同时 `cachedResult |= 1u << i` 记录**通过表面/材质判据**的邻居，
//           `MergeUpstream` 选中时记 `selectedIdx`；
//   第二轮：只走 `cachedResult` 置位的邻居，在**邻居面**上用**当前材质/视线**重建被选样本、
//           算 `ps`；`pi = (selectedIdx == i) ? ps : pi`、`piSum += ps · neighbor.M`；
//           最后 `stream.CloseBiasCorrected(pi, piSum)`。
// **不做**：permutation sampling（那是 temporal 的）、默认档不做多邻居（`neighborCount = 1`
// 就是规格 §5.1 的默认值，不是退化）。Basic/Pairwise 档 **0 射线**（可见性由 final 对最终
// 被选中的那条无条件追一根）；ray-traced 档（mode 2）是唯一在本 pass 追射线的非默认档。
//
// ## 🔴 与 GI spatial（`restir_spatial.comp.slang`）的两处刻意不同
//
//  ① **没有 Jacobian**：GI 的 reservoir 存的是"次级面方向密度"采出来的样本，换接收面要乘
//     立体角测度比 J；DI 的 reservoir 存的是**灯的索引 + sampleUV**（delta 灯），换接收面
//     只换"在哪个面上算 target"，没有测度比这一步（规格 §4.3 的 DI 侧只有 target，§3.3 的
//     GI 侧才有 Jacobian）。
//  ② **半径单位 = 全分辨率像素**：DI 全程全分辨率；GI 是半分辨率（邻居最远 31 个半分辨率
//     像素）。表本体（8192 项单位圆盘，Halton(2,3) → 同心映射、无量化，规格 §2.7）与
//     "反射夹回"（规格 §3.3 的 `ReflectClamp`）与 GI 同一条，差的只有基准尺寸。
//
// 反过来：GI spatial 明令无 boost、无 discount（规格 §3.3 末段），DI 现在也没有 ——
// 两条链的邻居筛选口径因此一致（都只剩有效性那一道）。
//
// 🔴 reservoir 附件是 **UINT 图**（`kRtgiDiReservoirFormat = rgba32_uint`）：位型经帧末 blit
// 提交要逐位保持，这是格式契约不是实测假设。`asfloat/asuint` 只在 `rtgi_di_reservoir.slang`。
//
// ## 表面匹配口径（与 temporal 同一条）
//
// 法向 `dot >= 0.5`、线性视深相对差 `<= 0.1`（规格 §5.1 的 DI 默认档），判据函数 = `restir_gi.slang`
// 的 `restirGiSameReceiverSurface`（唯一实现）；材质相似 = `restirGiSameMaterial`
// （`MaterialCompatibility`：surfaceModel/behaviorFlags 一致 + roughness 相对差 0.5 +
// 反射率亮度差 0.25 + 漫反射亮度差 0.25）。邻居的材质**只**喂相似判据，一次都不进 target
// —— target 永远在当前接收面 + 当前材质上算（与 temporal 同一条裁决）。
//
// ## 确定性
//
// 随机数 = `u01(hashU(pixelIndex·31 + frameIndex·43 + 4099))`，乘数与 initial（23/37/1013）、
// temporal（29/41/7919）都不同（同一条流复用同一随机数会让选择判据相关）。
//
// ## 绑定面（避让 `scene` 的 22 起 / `lights` 的 24）
//
//   0/1 = 本帧 temporal reservoir `rtgi_di_tmp_res0/1`（sampled）
//   2   = depth（全分辨率）        3 = gbuffer_normal
//   4   = gbuffer_albedo           5 = gbuffer_metalrough
//   6   = DI 灯 buffer（`StructuredBuffer<GpuLight>`, 运行期容量）
//   7/8 = RW `rtgi_di_spatial_res0/1`
//   9   = `StructuredBuffer<RestirNeighborOffset>`（8192 项单位圆盘；与 GI spatial 同一份表）
//   10  = 当前 TLAS（C2b mode 2 的邻居面可见性；复用 `rtgi.bake.tlas` 的 AS 描述符槽）
//   22  = sceneHeader（`import scene` 带出）
//   24  = lightArray（`import lights` 带出；本 pass **不读**）

import scene;                 // worldFromDepth / octDecode / readSceneEyePos / sceneViewDepth
import lights;                // GpuLight
import rtgi_di_light;         // DiLight / DiLightSample / diSample* / diLightTargetPdf
import rtgi_di_reservoir;     // DiReservoir / unpack / pack / combine / finalize
import rtgi_hemi;             // hashU / u01（确定性随机数）
import restir_gi;             // RestirGiMaterial / restirGiMakeMaterial / restirGiSameReceiverSurface
                          //   / restirGiSameMaterial / restirGiLuminance
import restir_gi_offsets;     // RestirNeighborOffset（binding 9 的元素契约）
import material_transport;  // A3c：SurfaceMaterial / MaterialCompatibility 传输契约
import material_surface;      // A3c：G-buffer 事实 + ObjectMaterialExt → 统一派生 SurfaceMaterial

struct RtgiDiSpatialPush
{
    uint  fullW;           // 渲染网格宽（越界守卫 / 邻居下标反射夹回）
    uint  fullH;
    uint  frameIndex;      // 帧号（随机数哈希的时间输入，与 initial/temporal 的乘数分开）
    uint  neighborCount;   // 邻居数（规格 §5.1 的 DI 默认 1）
    float neighborRadius;  // 邻居半径，**全分辨率像素**（规格 §5.1 的 DI 默认 32）
    // bias correction mode（规格 §4.3 的两档 + C2b 的非默认档）：
    // 0 = Basic（规格默认档，4c-3a），1 = Pairwise（非默认，配置 `rtgi.di_pairwise`），
    // 2 = Raytraced（非默认，配置 `rtgi.di_raytraced`；Basic 代数 + 当前 TLAS 的邻居遮挡剔除）。
    uint  biasCorrectionMode;
};

[[vk::binding(0, 0)]] Texture2D<uint4> g_src0;
[[vk::binding(1, 0)]] Texture2D<uint4> g_src1;
[[vk::binding(2, 0)]] Texture2D<float> g_depth;
[[vk::binding(3, 0)]] Texture2D<float2> g_normal;
[[vk::binding(4, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(5, 0)]] Texture2D<float4> g_metalrough;
[[vk::binding(6, 0)]] StructuredBuffer<GpuLight> g_diLights;
[[vk::binding(7, 0)]] RWTexture2D<uint4> g_outRes0;
[[vk::binding(8, 0)]] RWTexture2D<uint4> g_outRes1;
[[vk::binding(9, 0)]] StructuredBuffer<RestirNeighborOffset> g_neighborOffsets;
// C2b mode 2：邻居是本帧表面 ⟹ 查**当前** TLAS（不是 C2a 的 previous ring）。
[[vk::binding(10, 0)]] RaytracingAccelerationStructure g_tlas;
// A3c：当前/邻居像素 objectIndex 来源（gbuffer_position.w），材质扩展表经 binding 54。
[[vk::binding(11, 0)]] Texture2D<float4> g_position;

[[vk::push_constant]] RtgiDiSpatialPush push;

// 天空判据：逐字同 initial/temporal/final 的 kFarDepth（同链必须同一个数）。
static const float kFarDepth = 0.9999;
// 规格 §5.1 的 DI spatial 默认档（`normalThreshold` 0.5 / `depthThreshold` 0.1）。
static const float kNormalThreshold = 0.5;
static const float kDepthThreshold = 0.1;
// 表项数 − 1（规格 §2.7 的掩码 8191；8192 项是 2 的幂 ⟹ 取模写成与掩码）。
static const uint kNeighborOffsetMask = 8191u;
// C2b mode 2 的保守可见性射线近端，逐字同 initial/final 的 kDiRayTMin。
static const float kDiRayTMin = 0.001;

/// C2b：**编译期**邻居遮挡判据接口（两臂各一份实现体）。走泛型特化而不是 push 分支 / `-D`：
/// 实测把 mode 2 的射线代码留在默认 SPV 的编译单元里（即使分支永不执行）就会让 Basic 档
/// 逐位漂 1 个 1-LSB 像素（Slang 的函数边界/SSA 重排改了 fp 形态）。本接口的 Basic 实现体
/// 是空的常量返回，交给 `kdx_shader_specialize` 出两份 SPV，默认那份因此不含任何射线代码。
interface IDiSpatialNeighborGuard
{
    /// true = 该邻居在本帧被挡，跳过它的贡献（RIS 与第二轮 piSum 一并剔除）。
    static bool blocks(float3 nbPos, DiLight light, uint lightType);
};

/// 默认档（Basic / Pairwise）：恒 false，**零射线**，逐字等效于没有这段调用。
struct DiNeighborGuardBasic : IDiSpatialNeighborGuard
{
    static bool blocks(float3 nbPos, DiLight light, uint lightType) { return false; }
};

/// C2b mode 2：从**邻居那块面** nbPos 向邻居样本那盏灯追一根保守可见性射线，查**当前** TLAS。
/// 🔴 用当前 TLAS 而不是 previous：邻居表面 ns.pos 是本帧几何，previous ring 是上一帧的。
/// 方向与 TMax 逐字同 initial/final：点光 = normalize(sample.position − nbPos), TMax = dist −
/// 1e-3；方向光 = −dir（假点在 1e7 外）, TMax = 1e7。
struct DiNeighborGuardRaytraced : IDiSpatialNeighborGuard
{
    static bool blocks(float3 nbPos, DiLight light, uint lightType) {
        const DiLightSample sample = (lightType == kDiLightTypeDirectional)
            ? diSampleDirectionalLight(light, nbPos)
            : diSamplePointLight(light, nbPos);
        const float3 toSample = sample.position - nbPos;
        const float3 dir = normalize(toSample);
        const float tMax = (lightType == kDiLightTypePoint)
            ? max(length(toSample) - kDiRayTMin, 0.0)
            : kDiDistantLightDistance;
        if (tMax <= 0.0)
            return false;  // 退化（灯与接收面重合）：不挡，同 initial 的 rayTMax > 0 口径
        RayDesc rd;
        // 起点搬进 TLAS 空间（见 scene.slang::sceneToRtSpace 头注释）；方向平移不变。
        rd.Origin = sceneToRtSpace(nbPos);
        rd.Direction = dir;
        rd.TMin = kDiRayTMin;
        rd.TMax = tMax;
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_tlas, RAY_FLAG_NONE, 0xFFu, rd);
        q.Proceed();
        return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    }
};

/// 一个接收面的最小描述（世界位置 + 法向 + 材质 + 线性视深）；`valid = false` = 天空/越界。
struct DiSpatialSurface
{
    float3 pos;
    float3 nrm;
    RestirGiMaterial material;
    float viewDepth;
    bool valid;
};

DiSpatialSurface emptySurface()
{
    DiSpatialSurface s;
    s.pos = float3(0.0, 0.0, 0.0);
    s.nrm = float3(0.0, 0.0, 0.0);
    s.material = restirGiEmptyMaterial();
    s.viewDepth = 0.0;
    s.valid = false;
    return s;
}

/// 全分辨率像素 → 当前帧表面（本 pass 只读当前帧：邻居是同帧的另一个像素）。
DiSpatialSurface surfaceAt(int2 p)
{
    if (p.x < 0 || p.y < 0 || uint(p.x) >= push.fullW || uint(p.y) >= push.fullH)
        return emptySurface();
    const float d = g_depth.Load(int3(p, 0));
    if (d >= kFarDepth)
        return emptySurface();
    const float2 uv = (float2(p) + 0.5) / float2(float(push.fullW), float(push.fullH));
    DiSpatialSurface s;
    s.pos = worldFromDepth(uv, d);
    s.nrm = octDecode(g_normal.Load(int3(p, 0)));
    const float4 metalrough = g_metalrough.Load(int3(p, 0));
    const uint objectIndex = uint(g_position.Load(int3(p, 0)).w + 0.5);
    s.material = restirGiMakeMaterial(surfaceMaterialFromExt(g_albedo.Load(int3(p, 0)).rgb,
        metalrough, readSurfaceMaterialExt(objectIndex)));
    s.viewDepth = sceneViewDepth(s.pos);
    s.valid = true;
    return s;
}

/// 第二轮的轻量表面：只要位置/法向/视深（材质/视深匹配已在第一轮判过，target 用的是
/// 当前接收面材质），免去重算 `surfaceMaterialFromExt` 与四张 G-buffer 的材质读。
DiSpatialSurface surfaceGeometryAt(int2 p)
{
    if (p.x < 0 || p.y < 0 || uint(p.x) >= push.fullW || uint(p.y) >= push.fullH)
        return emptySurface();
    const float d = g_depth.Load(int3(p, 0));
    if (d >= kFarDepth)
        return emptySurface();
    const float2 uv = (float2(p) + 0.5) / float2(float(push.fullW), float(push.fullH));
    DiSpatialSurface s = emptySurface();
    s.pos = worldFromDepth(uv, d);
    s.nrm = octDecode(g_normal.Load(int3(p, 0)));
    s.viewDepth = sceneViewDepth(s.pos);
    s.valid = true;
    return s;
}

/// 第 i 个邻居的**偏移**（未夹回）：`int2(表项 * neighborRadius)`，向零截断
/// （规格 §2.7 的取邻居偏移：`offset = int2(table[idx] * samplingRadius)`）。
int2 neighborOffset(uint startIdx, uint i)
{
    const uint idx = (startIdx + i) & kNeighborOffsetMask;
    const RestirNeighborOffset off = g_neighborOffsets[idx];
    return int2(float2(off.offsetX, off.offsetY) * push.neighborRadius);
}

/// 越界坐标折回 `[0, extent)`：先绕 0 折（负半轴翻正），翻完还在上界之外就绕上界那条边再折
/// 一次。GI 链（`restir_spatial.comp.slang`）有一份**逐字同形**的副本，两条链各持一份是因为
/// extent 从各自的 push 取（本链 = 全分辨率边长，GI = 半分辨率边长）；同形这条由
/// `tests/test_restir_gi.cppm` 的源树对账钉住 —— 各写一份是结构，各写一套算术不是。
///
/// 🔴 为什么是"折"而不是 `clamp`：夹边会把整条出界带压到边界那一列上 ⟹ 一圈邻居读**同一条**
/// reservoir，同一条样本被反复计入 `M` 与归一化的分母，重复的次数还随半径增长。折回把这条带
/// 摊到画面里的不同纹素上，每个邻居只读自己那一条。
/// 代价照说：折回来的下标指的不是那个偏移本来要指的邻居，而是它的镜像位置 ⟹ 边框一圈的邻居
/// 几何上错位一次反射；折回只保证**下标**在图内，"那块面能不能用"从来由 `surfaceAt` 与
/// 表面/材质匹配判据决定。
/// ⚠ 单次反射只在 `半径 < 边长` 时充分；折完仍出界（极小窗口 + 手配大半径）时那种下标一律被
///   `surfaceAt` 的边界判据拒掉，不会越界读图。
int mirrorIntoExtent(int v, int extent)
{
    v = abs(v);
    return (v < extent) ? v : (2 * extent - 1 - v);
}

/// 邻居下标 → 画面内（本 pass 全程全分辨率 ⟹ extent = `push.fullW/fullH`）。
int2 clampNeighborToView(int2 nb)
{
    return int2(mirrorIntoExtent(nb.x, int(push.fullW)),
        mirrorIntoExtent(nb.y, int(push.fullH)));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main<G : IDiSpatialNeighborGuard>(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.fullW || tid.y >= push.fullH)
        return;

    const int2 p = int2(tid.xy);
    // 天空/无效：写空 reservoir（下游 final 无条件读这两张图，未初始化 texel 会解出"有效"的垃圾）。
    // reservoir 附件是 UINT 图（位型经 blit 提交必须逐位保持）。
    const DiSpatialSurface cur = surfaceAt(p);
    if (!cur.valid)
    {
        g_outRes0[p] = uint4(0u, 0u, 0u, 0u);
        g_outRes1[p] = uint4(0u, 0u, 0u, 0u);
        return;
    }

    uint maxLights = 0u;
    uint stride = 0u;
    g_diLights.GetDimensions(maxLights, stride);
    const DiReservoir self = diReservoirDecode(g_src0.Load(int3(p, 0)),
        g_src1.Load(int3(p, 0)));
    // 🔴 中心这一条按「样本能不能用」判（**不是** temporal 那句「有没有候选数」）：initial 的
    // 遮挡那一档（`M = 16`、样本四格全 0，规格 §4.1）会原样穿过 temporal 落到这里，而本 pass
    // 要拿 `self.lightIndex` 去取灯、要拿 `self.targetPdf` 当 `piSum` 的初值 —— 用一条空样本
    // 做这两件事都是错的，所以写零退出。邻居那两侧（Basic 的 RIS 与 pairwise）同一条判据。
    // ⚠ 唯一放行的是 Basic 第二轮的 `piSum += ps · 邻居.M`：那里的 `M` 是本来的语义
    //   （这块面积数过几条候选），无效邻居本来就进分母（规格 §7 那一行）。
    if (!diReservoirIsValid(self, maxLights))
    {
        g_outRes0[p] = uint4(0u, 0u, 0u, 0u);
        g_outRes1[p] = uint4(0u, 0u, 0u, 0u);
        return;
    }

    const float3 V = normalize(readSceneEyePos() - cur.pos);
    const uint pixelIndex = tid.y * push.fullW + tid.x;

    // 邻居数 = push 给的 `neighborCount`（规格 §5.1 的 DI 默认 1），钳到 32：位掩码只有 32 位。
    // 论文口径：邻居数不随中心 reservoir 的状态变化（参考实现的 disocclusion boost 已删除）。
    const uint numSpatialSamples = min(push.neighborCount, 32u);
    // 邻域起点每帧每像素各自随机（整数哈希 ⟹ 逐位确定）；乘数与三条已有流分开。
    const uint startIdx = hashU(pixelIndex * 31u + push.frameIndex * 43u + 4099u)
        & kNeighborOffsetMask;

    // ── Pairwise MIS mode（非默认；`biasCorrectionMode == 1`）────────────────────────────
    // 规格 §4.3 的 pairwise 档：每个邻居与中心样本做一次 pairwise MIS（O(N)），全部流完之后
    // 补一次中心样本（补掉 pairwise 造成的过权），最后按 `max(1, validSpatialSamples)` 收尾。
    // 四个 target 必须**在对应面上现算**（§4.3 点名：拿 `reservoir.targetPdf` 顶替是它自己记录
    // 在案的 bug）；材质/视线取当前帧（与 Basic 第二轮同一条偏离，§9 第 19 行）。
    // 累加与收尾走 leaf 的 `DiReservoirStream`；过权记账也在那里（不进 reservoir）。
    if (push.biasCorrectionMode == 1u)
    {
        const GpuLight canonLight = g_diLights[self.lightIndex];
        const DiLight canonDiLight = diLightFromGpuFields(canonLight.position,
            canonLight.direction, canonLight.color, canonLight.params);
        // 中心样本在**当前面**上的 target（现算；不读 self.targetPdf）。这一格整轮不变，
        // 所以放在循环外，四格里只有它不需要每个邻居重算。
        const DiLightSample canonicalOnCenterSample = (canonDiLight.type == kDiLightTypeDirectional)
            ? diSampleDirectionalLight(canonDiLight, cur.pos)
            : diSamplePointLight(canonDiLight, cur.pos);
        const float canonicalOnCenter = max(0.0, diLightTargetPdf(canonicalOnCenterSample,
            cur.pos, cur.nrm, V, cur.material));

        DiReservoirStream stream = {};
        uint validSpatialSamples = 0u;
        for (uint i = 0u; i < numSpatialSamples; ++i)
        {
            const int2 offset = neighborOffset(startIdx, i);
            const int2 nb = clampNeighborToView(p + offset);
            const DiSpatialSurface ns = surfaceAt(nb);
            if (!ns.valid)
                continue;
            if (!restirGiSameMaterial(restirGiMaterialCompatibilityOf(cur.material),
                    restirGiMaterialCompatibilityOf(ns.material)))
                continue;
            if (!restirGiSameReceiverSurface(cur.nrm, ns.nrm, cur.viewDepth, ns.viewDepth,
                   kNormalThreshold, kDepthThreshold))
                continue;
            DiReservoir r = diReservoirDecode(g_src0.Load(int3(nb, 0)),
                g_src1.Load(int3(nb, 0)));
            const bool neighborValid = diReservoirIsValid(r, maxLights);
            // 规格 §4.3：`validSpatialSamples++` 在"邻居有效"判据之外 —— **无效 reservoir
            // 也计入**折算邻居数（只是不进 RIS）。
            ++validSpatialSamples;
            if (r.M <= 0.0 || !neighborValid)
                continue;
            const GpuLight nbLight = g_diLights[r.lightIndex];
            const uint nbType = uint(round(nbLight.params.y));
            if (restirGiLuminance(nbLight.color.rgb) <= 0.0
                || (nbType != kDiLightTypeDirectional && nbType != kDiLightTypePoint))
                continue;
            const DiLight nbDiLight = diLightFromGpuFields(nbLight.position, nbLight.direction,
                nbLight.color, nbLight.params);
            // 四格 target 现算（两样本 × 两面，见 `DiPairwiseTargets`）。邻居灯两格 + 中心灯在
            // 邻居面那一格必须在**各自那个面**上求值（规格 §4.3：拿 `reservoir.targetPdf` 顶替
            // 是它自己记录在案的 bug）。材质与视线取当前帧（与 Basic 第二轮同一条偏离，
            // §9 第 19 行）。
            const DiLightSample neighborOnCenterSample = (nbType == kDiLightTypeDirectional)
                ? diSampleDirectionalLight(nbDiLight, cur.pos)
                : diSamplePointLight(nbDiLight, cur.pos);
            const DiLightSample neighborOnNeighborSample = (nbType == kDiLightTypeDirectional)
                ? diSampleDirectionalLight(nbDiLight, ns.pos)
                : diSamplePointLight(nbDiLight, ns.pos);
            const DiLightSample canonicalOnNeighborSample =
                (canonDiLight.type == kDiLightTypeDirectional)
                ? diSampleDirectionalLight(canonDiLight, ns.pos)
                : diSamplePointLight(canonDiLight, ns.pos);
            DiPairwiseTargets targets;
            targets.neighborOnNeighbor = max(0.0, diLightTargetPdf(neighborOnNeighborSample,
                ns.pos, ns.nrm, V, cur.material));
            targets.neighborOnCenter = max(0.0, diLightTargetPdf(neighborOnCenterSample,
                cur.pos, cur.nrm, V, cur.material));
            targets.canonicalOnNeighbor = max(0.0, diLightTargetPdf(canonicalOnNeighborSample,
                ns.pos, ns.nrm, V, cur.material));
            targets.canonicalOnCenter = canonicalOnCenter;
            // 随机数流与 Basic 分开（Basic 用 47 / 6007；本流用 53 / 7001 / 7777）。
            const float neighborRandom =
                u01(hashU(pixelIndex * 31u + push.frameIndex * 53u + i + 7001u));
            stream.MergePairwiseNeighbor(r,
                diPairwiseMergePlan(r, self, targets, numSpatialSamples),
                targets.neighborOnCenter, neighborRandom);
        }
        // 补一次中心样本（把它被每一对 MIS 重复计入的那一份补回来），再按邻居数收尾。
        // `validSpatialSamples == 0` 那一档的退化值（中心权重归一）住在 `ReweightCenter` 里。
        stream.ReweightCenter(self, u01(hashU(pixelIndex * 31u + push.frameIndex * 53u + 7777u)),
            validSpatialSamples);
        stream.ClosePairwise(validSpatialSamples);
        const DiReservoirBits bits = diReservoirEncode(stream.held);
        g_outRes0[p] = bits.sample;
        g_outRes1[p] = bits.evidence;
        return;
    }

    // ── ① Basic：本像素自己（第一条吃 `kFirstCandidateRandom`：累加器从空起，这一格只要求
    //    "必选中"，规格 §4.3 的 `Combine(state, self, 0.5, self.targetPdf)`；把 finalized 权重
    //    乘回原始权重和，与 temporal 的写法同一套，理由见 temporal 文件头）。
    DiReservoirStream stream = {};
    stream.MergeUpstream(self, kFirstCandidateRandom, self.targetPdf);

    // Basic bias correction 的两轮共享位：第一轮记录"通过表面/材质判据"的邻居（规格 §4.3 的
    // `cached` 掩码），以及 RIS 选中的是哪个邻居（-1 = 中心）。
    uint cachedResult = 0u;
    int selectedIdx = -1;

    // ── ② 邻居 RIS：表面匹配 + 材质相似 + 有效性 + 当前面现算 target + 标准 Combine ──
    for (uint i = 0u; i < numSpatialSamples; ++i)
    {
        const int2 offset = neighborOffset(startIdx, i);
        const int2 nb = clampNeighborToView(p + offset);
        const DiSpatialSurface ns = surfaceAt(nb);
        if (!ns.valid)
            continue;
        // 材质相似（规格 §2.8 的三条阈值）：邻居材质只喂这条判据，不进 target。
        if (!restirGiSameMaterial(restirGiMaterialCompatibilityOf(cur.material),
                restirGiMaterialCompatibilityOf(ns.material)))
            continue;
        if (!restirGiSameReceiverSurface(cur.nrm, ns.nrm, cur.viewDepth, ns.viewDepth,
               kNormalThreshold, kDepthThreshold))
            continue;
        // 🔴 置位在 surface/material 判据之后、邻居有效性判据之前：规格 §4.3 的顺序。无效
        // reservoir 的邻居仍要进第二轮的 `piSum` 分母（它只是不进 RIS 候选）。
        cachedResult |= (1u << i);
        DiReservoir r = diReservoirDecode(g_src0.Load(int3(nb, 0)),
            g_src1.Load(int3(nb, 0)));
        if (!diReservoirIsValid(r, maxLights))
            continue;
        const GpuLight nbLight = g_diLights[r.lightIndex];
        const uint nbType = uint(round(nbLight.params.y));
        if (restirGiLuminance(nbLight.color.rgb) <= 0.0
            || (nbType != kDiLightTypeDirectional && nbType != kDiLightTypePoint))
            continue;
        // 邻居灯样本在**当前**接收面 + **当前**材质上现算 target（target 只准来自当前面）。
        const DiLight light = diLightFromGpuFields(nbLight.position, nbLight.direction,
            nbLight.color, nbLight.params);
        // C2b mode 2：邻居是本帧表面，向它样本的灯追一根，查**当前** TLAS。
        // 命中 ⟹ 该邻居在本帧被挡：既跳过 RIS 合并，也清掉它的 cachedResult 位，使第二轮
        // 的 `piSum += ps · neighbor.M` 不再计入它（"跳过该邻居的贡献"的完整含义）。
        // 🔴 判据是**编译期泛型实现体**（`G`），默认档那个 `blocks` 恒 false 且零射线；
        // push 的 mode 2 只在装配期选择用哪份 SPV，不在运行期分支里做算法分叉。
        if (G.blocks(ns.pos, light, nbType))
        {
            cachedResult &= ~(1u << i);
            continue;
        }
        const DiLightSample nbSample = (nbType == kDiLightTypeDirectional)
            ? diSampleDirectionalLight(light, cur.pos)
            : diSamplePointLight(light, cur.pos);
        const float targetNb = diLightTargetPdf(nbSample, cur.pos, cur.nrm, V, cur.material);
        // 乘数与 initial/temporal 都不同：同一条流复用同一随机数会让选择判据相关。
        const float random = u01(hashU(pixelIndex * 31u + push.frameIndex * 47u + i + 6007u));
        if (stream.MergeUpstream(r, random, targetNb))
            selectedIdx = int(i);
    }

    // ── ③ Basic bias correction（规格 §4.3 的默认档：两轮归一化）──
    // `pi` 的默认 = 被选样本在**当前**面上的 target（= `stream.held.targetPdf`）；
    // `piSum` 的初值 = `stream.held.targetPdf · self.M`（规格 §4.3 的 `self.M`，**不是**合并后的 M）。
    // 第二轮只走 `cachedResult` 置位的邻居，且必须用同一批邻居（第一轮跳过的这里也跳过）。
    if (diReservoirIsValid(stream.held, maxLights))
    {
        // 被选样本的灯（`sampleUV` 本仓恒 0，delta 灯）。
        const GpuLight selectedLight = g_diLights[stream.held.lightIndex];
        const uint selectedType = uint(round(selectedLight.params.y));
        const DiLight selectedDiLight = diLightFromGpuFields(selectedLight.position,
            selectedLight.direction, selectedLight.color, selectedLight.params);

        float pi = stream.held.targetPdf;
        float piSum = stream.held.targetPdf * self.M;
        for (uint i = 0u; i < numSpatialSamples; ++i)
        {
            if ((cachedResult & (1u << i)) == 0u)
                continue;  // 🔴 第一轮跳过的这里必须继续跳过（判据，不是优化）
            const int2 offset = neighborOffset(startIdx, i);
            const int2 nb = clampNeighborToView(p + offset);
            const DiSpatialSurface ns = surfaceGeometryAt(nb);
            // 被选样本在**邻居面**上重建（位置/法向 = 邻居面；材质与视线取**当前** ——
            // 与 GI spatial 的 `ps` 同一条已知偏离，理由见 `restir_spatial.comp.slang`：
            // 两处各写一份材质来源 = 两条 pass 的接受率不可比）。
            const DiLightSample selectedAtNeighbor = (selectedType == kDiLightTypeDirectional)
                ? diSampleDirectionalLight(selectedDiLight, ns.pos)
                : diSamplePointLight(selectedDiLight, ns.pos);
            const float ps = diLightTargetPdf(selectedAtNeighbor, ns.pos, ns.nrm, V,
                cur.material);
            if (selectedIdx == int(i))
                pi = ps;
            const DiReservoir neighborForM = diReservoirDecode(g_src0.Load(int3(nb, 0)),
                g_src1.Load(int3(nb, 0)));
            piSum += ps * neighborForM.M;
        }
        stream.CloseBiasCorrected(pi, piSum);
    }
    else
    {
        // 中心无效（理论上走不到：上面已判过 self 有效）——保底用朴素收尾（规格 §4.3 的 `else`
// 分支同形）。
        stream.Close();
    }
    const DiReservoirBits bits = diReservoirEncode(stream.held);
    g_outRes0[p] = bits.sample;
    g_outRes1[p] = bits.evidence;
}
