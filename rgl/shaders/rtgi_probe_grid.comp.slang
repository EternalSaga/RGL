// rtgi_probe_grid.comp.slang —— RTGI 批 2 刀 5：世界空间 SH9 辐照度探针网格的启动期一次性烘焙。
//
// 一线程一探针：沿 CPU 侧生成并 dump 的射线（决定 B——闭式侧**重放同一批射线**，两条独立实现
// 不许在采样格子上各错一半再对拍抵消）逐条 ray query 追刀 3 的 TLAS，命中亮度 = 命中面的
// **出射辐亮度**（材质 albedo × 命中处实际入射光：环境 SH + 太阳 + 灯数组；`rtgiHitRadiance`
// 与 ReSTIR init 共用同一份实现），按 `sh9.slang` 的基（决定 A：与 scene.slang::irradianceSH
// 同一约定）累加 radiance 投影系数 `c_l ≈ (4π/R)·Σ L(ω_i)·Y_l(ω_i)`，写回一条 cell。
//
// 🔴 **确定性是判据的前提**（不是风格）：一线程一探针、线程内按射线序串行累加 ⟹ 同一输入
// 逐位同结果（`writeIfChanged` 的"内容没变不重写"才成立；原子/分块归约会破坏它）。
// 探针数 = 网格分辨率（几十~几百），每线程 R~4R 条串行 query：启动期一次性，量级毫秒，
// 不做并行归约（那是逐帧化的事，git:docs/rtgi批2_场景TLAS.md §1.11.1：本刀不碰纳图）。
//
// 两次烘焙共用本入口（误差单调性判据，决定 D）：push.raysPerProbe 取 R 与 4R 各跑一次，
// 4R 那次吃**同一批射线的前 4R 条**（射线缓冲按探针 × 4R 铺，rayStride = 4R；golden 序列的
// 前缀性质 → rtgi_bake.cppm::gridGoldenRay）——"同一探针、射线数 ×4"里"同一探针"的机器形态。
//
// VkRayFlagsKHR 权威位图与 TMin 地板：逐字同 rtgi_probe.comp.slang 的文件头（NONE=0；
// 1mm 防自交地板是本文件私有的数值地板，闭式侧从 t=0 起算的语义差 → rtgi_closed_form.cpp）。

import rtgi_probe;       // RtgiProbeRay（与刀 4 探针同一份射线元素契约——不另造）
import rtgi_probe_grid;  // RtgiProbeGridCell / RtgiProbeGridColor（落盘布局的声明处）
import rtgi_hit;         // rtgiHitNormal（命中几何法向，与 ReSTIR/表面探针同一份实现）
import rtgi_hit_lighting; // rtgiHitRadiance（命中面出射辐亮度 = GI 的能量来源，与 ReSTIR 同一份）
import lights;          // GpuLight 契约（binding 24 的载体；命中面着色读灯数组）
import scene;           // sh9Irradiance（辐照度卷积的唯一求值式，与 irradianceSH 同一份）
import sh9;              // sh9Basis（SH 基函数引擎侧唯一声明点）
import scene_radiance_field;  // W-C2b：场坐标/三线性抽头/格点下标的唯一数学（C1 契约，零 binding）
import wet_surface;      // A3c 收尾：命中面全局 WetTuning 调制（三消费者共享，零 binding）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
struct RtgiProbeGridPush
{
    uint  probeCount;    // 网格探针数（dispatch 上界 = 本值；一线程一探针）
    uint  raysPerProbe;  // 本次烘焙每探针吃几条射线（单调性判据：R 与 4R 两档）
    uint  rayStride;     // 射线缓冲的每探针步长（恒 = 4R 档的 R_max；< raysPerProbe = 非法输入）
    uint  instanceCount; // 颜色表长度（命中 instanceIndex ≥ 本值 = 排布坏了，按 miss 计并让
                         //   CPU 侧的 hits 对账出声——不在 shader 里静默借色）
    uint  counterIndex;  // 本档命中计数落在 g_hitCounter 的下标（0 = 低档 R、1 = 高档 4R；
                         //   两档共用一次 buffer 分配，各自读各自的槽位）
    float tMax;          // 射线远界（= camera.lua 的 far，与刀 4 探针同源）
    uint  rayFlags;      // VkRayFlagsKHR 位图（权威值见文件头；恒 0 = NONE，同刀 4 不赌绕序）
    // 债-172：天空回落表的形状**由 CPU 用 push 传**（基面数 / 每基面细面数）⟹ 着色器里
    // 没有第二份几何常数；改细分级数只改 env_sh 的 kSkyTableLevel（单测钉它）。
    uint  skyBaseCount;      // 20（基面扫描上界）
    uint  skyCellsPerBase;   // 4^level（64）
    uint  skyMissIndex;      // 天空定位哨兵计数落在 g_hitCounter 的下标（CPU 传 2）
    uint  maskRejectIndex;   // M1b：MASK alpha-test 拒绝计数落在 g_hitCounter 的下标（CPU 传 3）
    // 命中面着色的场景光照输入（债-195 根因①的修法在 `rtgi_hit_lighting.slang`）。
    // 🔴 为什么走 push 而不是 scene data（binding 22/24/27）：本 pass 是**启动期**离线烘焙，
    //    scene data 的逐帧内容此时还没被 renderListSystem 写过（首帧在渲染循环里），绑它只会
    //    读到全 0 = 静默把 GI 关掉。来源 = 调用点在启动期从 registry / SceneEnv 收集的那份
    //    （与逐帧写入同源：Light 实体 + 头区单灯 + env 强度），不是第二份配置。
    float3 sunDirection;     // 主光照射方向（= 头区 SceneLight.direction，已归一化）
    float3 sunColor;         // 主光颜色 × 强度（= 头区 SceneLight.color）
    float3 ambient;          // 头区 ambient（无环境常值项）
    float  envIntensity;     // 环境强度（= SceneEnv.intensity，天空 SH 未含它）
    // ── 多弹射 Neumann 修正段（W-C2b；`fieldIteration == 0` 时整段不读 ⟹ 基准段逐位不变）──
    uint  fieldIteration;    // 0 = 基准单弹射（现行路径）；k ≥ 1 = 第 k 轮修正（C_k = T·C_{k−1}）
    float3 fieldOrigin;      // 网格下角（RT 原点空间 = 与射线/命中点同一空间）
    float3 fieldExtent;      // 网格尺寸（米；与 fieldOrigin 同源 = RtgiGridParams）
    uint3 fieldRes;          // 每维格点数（与 probeCount 同一份参数；C1 的 tap/probeIndex 要吃它）
};

// 🔴 尺度裁决 = **米**（0.001 = 1 mm，本意如此；归一前实际是 10 cm）。判定全文与「为什么不改成 sceneRadius 比例」
//    → `rtgi_probe.comp.slang::kProbeTMin` 那条（本族 10 枚 tMin 的权威位）。
static const float kGridTMin = 0.1;  // 同 rtgi_probe.comp.slang 的 kProbeTMin（10cm 口径，出处在那边）

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RtgiProbeRay> g_rays;
[[vk::binding(2)]] StructuredBuffer<RtgiProbeGridColor> g_colors;
[[vk::binding(3)]] RWStructuredBuffer<RtgiProbeGridCell> g_grid;
[[vk::binding(4)]] RWStructuredBuffer<RtgiProbeGridCounter> g_hitCounter;  // 命中计数（整数原子和
                                                           //   与次序无关 ⟹ 确定性不破；汇总行的
                                                           //   hits 读数）
[[vk::binding(5)]] RWStructuredBuffer<RtgiProbeGridPlaneTexel> g_planes;   // 纹理平面暂存（**平面
                                                           //   主序**：平面 l 第 p 段 =
                                                           //   (c_l.rgb, 0)，供 buffer→image
                                                           //   连续拷贝，映射见 rtgi_probe_grid.slang）
[[vk::binding(6)]] RWStructuredBuffer<RtgiProbeGridHitRec> g_hitInst;     // 逐射线命中事实（0 = miss，
                                                           //   k+1 = instanceIndex k）：闭式侧的"追交
                                                           //   对不对"判据逐条对拍用（刀 4b-1 的
                                                           //   逐像素形态在网格里 = 逐射线）。
                                                           //   高档写满 4R、低档只写前 R——落盘
                                                           //   发生在两档之后 ⟹ 文件 = 高档全量，
                                                           //   低档判据读它的前缀（同一批射线）。

[[vk::binding(7)]] StructuredBuffer<RtgiSkyBaseFace> g_skyBase;   // 债-172：天空表基面（三边平面）
[[vk::binding(8)]] StructuredBuffer<RtgiSkyCell> g_skyCells;      // 债-172：天空表细面（三边平面 + 面均值）
[[vk::binding(9)]] RWStructuredBuffer<RtgiProbeGridCell> g_gridSurface;  // **只含命中面**的同形 cell
[[vk::binding(10)]] StructuredBuffer<RtgiProbeGridPlaneTexel> g_skyUnocc;  // 未遮挡天空的 SH9（9 条，
                                                           //   rgb = c_l；CPU 从**同一张 HDR 的精确
                                                           //   等距柱状投影**算好，逐探针共享）
                                                           //   （判据的"紧"臂：与闭式侧逐位可比；
                                                           //    total − 它 = 天空项）

[[vk::binding(11)]] StructuredBuffer<RtgiProbeGridInstance> g_instances;  // M1：实例几何表
                                                           //   （顶点池 BDA/步长/ObjectDraw 下标）；
                                                           //   命中处读 UV 的唯一来源
[[vk::binding(12)]] RWStructuredBuffer<RtgiProbeGridUV> g_uvDebug;  // M1a：逐射线 UV 通路记录
                                                           //   （落盘判据；u/v + 重心重建残差）
[[vk::binding(13)]] StructuredBuffer<RtgiProbeGridMask> g_masks;  // M1b：逐实例 MASK 判定输入
                                                           //   （textureId/cutoff/isMask）
[[vk::binding(14)]] Texture2D<float4> g_textures[];  // M1b：纹理段**连续**数组（绑定 = 段首槽；
                                                           //   元素 i 就在槽 begin+i）——`Load`
                                                           //   不需要 sampler，避免再给 compute
                                                           //   工厂加 sampler-heap 映射面
[[vk::binding(15)]] RWStructuredBuffer<RtgiProbeGridMaskStat> g_maskStats;  // M1b 对拍：逐实例
                                                           //   判定/拒绝记账（与 g_masks 同序）
// W-C2b：上一轮场的 cell（修正段唯一新增读源）。基准段（fieldIteration == 0）**从不读它**，
// 所以轮数 0 时它只是一枚合法但未被访问的描述符（宿主仍必须映射它：静态使用由 SPIR-V 决定，
// 与运行期分支无关）。宿主每轮把上一轮产物拷进来，本轮只读它、写 g_grid（不同 buffer ⟹ 无同
// dispatch 读写竞争，确定性 = 一线程一探针 + 线程内射线序串行）。
[[vk::binding(16)]] StructuredBuffer<RtgiProbeGridCell> g_fieldPrev;
// A3c 收尾：命中面湿面调制参数快照（单元素；启动期上传一次，体/表面烘焙共用）。
// 为什么不进 push：`RtgiProbeGridPush` 已 124B（Vulkan 最小 128B 上限）；不读 scene=启动期还没写。
[[vk::binding(17)]] StructuredBuffer<RtgiProbeGridWet> g_wet;

[[vk::push_constant]] RtgiProbeGridPush push;

/// 天空定位哨兵（无面命中）与查表本体自实时链 compute pass 档第三刀起住
/// `rtgi_probe_grid.slang`（**烘焙与实时 trace 共用同一份实现**——查表是几何判据，
/// 抄第二份只在面边界上分叉、不报错，正是本项目反复登记的"看起来对"形态；搬移是纯的，
/// 判据 = rtgi-gate-on 逐位锚）。本文件只留一个把 push/全局表接上的薄包装。
/// @return 细面下标；无面命中 = `kSkyLocateMiss`
uint skyCellOf(float3 d)
{
    return skyCellOf(d, push.skyBaseCount, push.skyCellsPerBase, g_skyBase, g_skyCells);
}

/// 把 27 个 float 的累加器写进一条 cell（cell 字段是显式标量，见 rtgi_probe_grid.slang——
/// 这里按 l·3+channel 的闭式下标写，一个字节偏移都不抄生成物之外的数）。
void writeCell(out RtgiProbeGridCell cell, float3 acc[9], float scale)
{
    cell.c0r = scale * acc[0].x; cell.c0g = scale * acc[0].y; cell.c0b = scale * acc[0].z;
    cell.c1r = scale * acc[1].x; cell.c1g = scale * acc[1].y; cell.c1b = scale * acc[1].z;
    cell.c2r = scale * acc[2].x; cell.c2g = scale * acc[2].y; cell.c2b = scale * acc[2].z;
    cell.c3r = scale * acc[3].x; cell.c3g = scale * acc[3].y; cell.c3b = scale * acc[3].z;
    cell.c4r = scale * acc[4].x; cell.c4g = scale * acc[4].y; cell.c4b = scale * acc[4].z;
    cell.c5r = scale * acc[5].x; cell.c5g = scale * acc[5].y; cell.c5b = scale * acc[5].z;
    cell.c6r = scale * acc[6].x; cell.c6g = scale * acc[6].y; cell.c6b = scale * acc[6].z;
    cell.c7r = scale * acc[7].x; cell.c7g = scale * acc[7].y; cell.c7b = scale * acc[7].z;
    cell.c8r = scale * acc[8].x; cell.c8g = scale * acc[8].y; cell.c8b = scale * acc[8].z;
}

// ── 多弹射 Neumann 修正段（W-C2b）────────────────────────────────────────────────────
//
// 基准段（fieldIteration == 0）是现行单弹射估计：命中面入射光 = **未遮挡**天空 SH × 环境强度
// + 直接光 + ambient。它把「命中点能看见整片天空」当成事实 ⟹ 封闭室内漏天光，且与天空项
// 可能双计（docs/渲染共享底座_plan.md §9 的 SH9 能量条、docs/ssgi_gtao_plan.md §2.3.2）。
//
// 修正段把它当一个**不动点迭代**（Neumann 级数）：
//     F* = S + T·F*       T = 命中面 Lambert 传输（albedo/π · 场辐照度 · Y(d)）
//                          S = 基准段的一弹射源项（天空经可见性 + 首命中直接光/ambient）
// 基准 F0 = S + T·(E_sky·envIntensity)，所以 Jacobi 第一步是
//     C1 = T·(F0 − E_sky·envIntensity)    （= F0 的「非天空」部分再弹一次）
//     Ck = T·C(k−1)（k ≥ 2），  Fk = F(k−1) + Ck = S + T·F(k−1)
// 🔴 **不写成 C1 = T·F0**：那会把天空在命中面再弹一次，迭代收敛到
// (I−T)⁻¹·T·E_sky ≠ 0（封闭室内收敛到非零漏光），与「场里天空只经烘焙算一次」的 V9 同形判据相反。
// T 只吃**场**在命中点的三线性辐照度，**不加**直接光 / ambient / 未遮挡天空（那三项已在 S 里）
// ⟹ 每轮是纯间接光增量，不双计。
//
// 归一化与基准同一个 `scale = 4π/R`（均匀球面 MC 的无偏估计量）；轮数是宿主循环的 push 常量，
// 本文件不做收敛判定（宿主读回每轮 maxAbs 修正量并落盘）。
//
// ⚠ 已知残差（C3 的 A/B 要量）：`sh9Irradiance` 末尾的 max(·,0) 对**残差场**是非线性的
//   （C_k 可为负，负辐照度被钳成 0 ⟹ 修正偏亮）。这里不另写一份无钳制卷积：SH 约定只准一处
//   （sh9.slang），为一条修正轮造第二份求值式正是本项目反复登记的漂移形态。

/// 场 cell 的第 l 个系数（l = 0..8，顺序 = sh9Basis/irradianceSH 的同一约定）。
/// cell 字段是显式标量（rtgi_probe_grid.slang 的红线），这里按 l 闭式取，不碰字节偏移。
float3 fieldCellCoeff(RtgiProbeGridCell cell, int l)
{
    if (l == 0) return float3(cell.c0r, cell.c0g, cell.c0b);
    if (l == 1) return float3(cell.c1r, cell.c1g, cell.c1b);
    if (l == 2) return float3(cell.c2r, cell.c2g, cell.c2b);
    if (l == 3) return float3(cell.c3r, cell.c3g, cell.c3b);
    if (l == 4) return float3(cell.c4r, cell.c4g, cell.c4b);
    if (l == 5) return float3(cell.c5r, cell.c5g, cell.c5b);
    if (l == 6) return float3(cell.c6r, cell.c6g, cell.c6b);
    if (l == 7) return float3(cell.c7r, cell.c7g, cell.c7b);
    return float3(cell.c8r, cell.c8g, cell.c8b);
}

/// 场在 (P, N) 的 SH9 **辐照度**：先按 C1 契约的 uvw/tap/probeIndex 做手动三线性
/// （compute shader object 映射不了 sampler heap 的已知限制 → rtgi_volume_field.slang 文件头；
/// 这里与 rtgiVolumeFieldIrradiance 同一口径、同一 sh9Irradiance），再余弦卷积一次。
/// 覆盖外：uvw 的 saturate 把 P 钳到格点边界（C1 的边界语义，这里不发明第二套）。
float3 fieldIrradianceAt(float3 P, float3 N)
{
    const uint3 res = push.fieldRes;
    const float3 uvw = sceneRadianceFieldUvw(P, push.fieldOrigin, push.fieldExtent,
        float3(res));
    const SceneRadianceFieldTap tap = sceneRadianceFieldTap(uvw, res);
    // 角序 x 最快、z 最慢（C1 的 tap 权重与 probeIndex 同一条约定）。
    const int3 offsets[8] = { int3(0, 0, 0), int3(1, 0, 0), int3(0, 1, 0), int3(1, 1, 0),
                              int3(0, 0, 1), int3(1, 0, 1), int3(0, 1, 1), int3(1, 1, 1) };
    const float weights[8] = { tap.w000, tap.w100, tap.w010, tap.w110,
                               tap.w001, tap.w101, tap.w011, tap.w111 };
    float3 c[9];
    for (int l = 0; l < 9; ++l)
        c[l] = float3(0.0, 0.0, 0.0);
    for (int k = 0; k < 8; ++k)
    {
        const uint idx = sceneRadianceFieldProbeIndex(tap.base + offsets[k], res);
        const RtgiProbeGridCell cell = g_fieldPrev[idx];
        for (int l = 0; l < 9; ++l)
            c[l] += weights[k] * fieldCellCoeff(cell, l);
    }
    return sh9Irradiance(c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], N);
}

/// 修正段的命中面出射辐亮度：albedo/π · E_field（第 1 轮先减掉基准命中面当时用的
/// 未遮挡天空 × 环境强度，推导见本段头注释）。**不含**直接光 / ambient / 天空加法。
/// @param P 命中点（RT 原点空间）
/// @param hitN 命中点几何法向（已翻向射线来向）
/// @param albedo 命中实例基色（线性域；烘焙只有这一份材质数据 → 残差 A3c）
/// @param skyE 未遮挡天空在 hitN 上的辐照度（**未乘** envIntensity；只在第 1 轮被减）
float3 fieldCorrectionHitRadiance(float3 P, float3 hitN, float3 albedo, float3 skyE)
{
    float3 E = fieldIrradianceAt(P, hitN);
    if (push.fieldIteration == 1u)
        E -= skyE * push.envIntensity;  // 精确抵消基准 F0 的命中面天空项 ⟹ F1 = S + T·F0
    return albedo * (E / kSh9Pi);       // Lambert：1/π 只在 sh9.slang 的 π 出处
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint probe = tid.x;
    if (probe >= push.probeCount)
        return;

    // A3c 收尾：湿面调制参数（单元素 buffer；一次读、全线程复用）+ 共用算式参数。
    const RtgiProbeGridWet wetRec = g_wet[0];
    WetSurfaceParams wetP;
    wetP.strength = wetRec.strength;
    wetP.dark = wetRec.dark;
    wetP.roughLo = wetRec.roughLo;
    wetP.roughHi = wetRec.roughHi;
    wetP.rippleAmp = wetRec.rippleAmp;
    wetP.puddleFreqRadii = wetRec.puddleFreqRadii;
    wetP.ssrGateLo = wetRec.ssrGateLo;
    wetP.ssrGateHi = wetRec.ssrGateHi;
    wetP.sceneRadius = wetRec.sceneRadius;
    const float2 wetAnchorXZ = float2(wetRec.rtToWetAnchorX, wetRec.rtToWetAnchorZ);

    // (4π/R)：均匀球面 MC 的无偏归一化（∫_Ω ≈ 4π/R·Σ）。π 的字面量出处 = sh9.slang（对账钉住）。
    const float scale = 4.0 * kSh9Pi / float(push.raysPerProbe);
    float3 accSurface[9];   // **只含命中面**（判据的紧臂；total − 它 = 天空项）
    float3 accSkyBlocked[9];  // 被遮挡的天空部分（只在命中射线上估，见下）
    float3 acc[9];          // 总传输 = 命中面 + (未遮挡天空 − 被遮挡部分)
    float3 skySH[9];        // 未遮挡天空的 SH9 原值（命中面环境辐照度也吃它：同一张表）
    for (int l = 0; l < 9; ++l)
    {
        accSurface[l] = float3(0.0, 0.0, 0.0);
        accSkyBlocked[l] = float3(0.0, 0.0, 0.0);
        // 未遮挡天空先按「除以 scale 之前」的形状进累加器（末尾统一乘 scale 写盘）。
        const RtgiProbeGridPlaneTexel u = g_skyUnocc[l];
        skySH[l] = float3(u.r, u.g, u.b);
        acc[l] = skySH[l] / scale;  // 写盘时统一乘 scale ⟹ 这里先除回去
    }

    const uint base = probe * push.rayStride;
    for (uint i = 0u; i < push.raysPerProbe; ++i)
    {
        const RtgiProbeRay r = g_rays[base + i];
        RayDesc rd;
        rd.Origin = float3(r.originX, r.originY, r.originZ);
        rd.Direction = float3(r.dirX, r.dirY, r.dirZ);  // CPU 侧已归一化（golden 序列）
        rd.TMin = kGridTMin;
        rd.TMax = push.tMax;

        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_tlas, push.rayFlags, 0xFFu, rd);
        q.Proceed();

        // 命中面着色（下面接受分支里）：albedo × 命中处入射光；越界 index = 不贡献（按 0 计）。
        //
        // 债-172 的天空项**不在 miss 分支里**（这是一次口径修正，理由写在下面）：把天空写进
        // miss 射线 = 「(4π/R)Σ_miss L̄_cell(d_i)Y_l(d_i)」，而这张 env 的太阳是 0.5°、能量
        // 占全图 13%（最亮 10 texel）——1024 条共用方向里"有没有一条落进太阳面"是 ~Poisson 的
        // （实测 75% 的探针一条都没有、25% 的探针吃到整颗太阳的均值）⟹ 逐探针误差 100%+，
        // 且方向集所有探针共用 ⟹ 误差在探针间**不独立**，聚合也消不掉。
        // 改成**天空 = 未遮挡天空 − 被遮挡部分**（减法契约的同一形状）：
        //   ∫ V·L·Y dω = ∫ L·Y dω − ∫ (1−V)·L·Y dω
        // 第一项**确定性地**给（CPU 从同一张 HDR 的精确投影算好，逐探针共享，`g_skyUnocc`）；
        // 第二项只在**命中**射线上估：命中方向 = 被挡方向，而太阳在天上、几乎没有命中射线落
        // 在那里 ⟹ 太阳的方差整个从估计量里消失。全开场景 = 精确的未遮挡 SH（零噪声），
        // 全封闭场景 = 两项相消成 0——两个端点是构造性的。
        float3 Lsurface = float3(0.0, 0.0, 0.0);
        RtgiProbeGridHitRec hitRec;
        hitRec.instPlusOne = 0u;
        float2 uvHit = float2(0.0, 0.0);
        float baryResidual = 0.0;
        // M1b：alpha-test 拒绝后从 t+ε **重打**。ray query 的不透明三角形命中不能原地
        // ignore（Proceed 直接进 Committed），所以用重打循环；上界与 ε 走共享常量
        // （`kRtgiMaskMaxAttempts` / `kRtgiMaskRayEpsilon`，rtgi_probe_grid.slang 是唯一来源），
        // 超过按 miss 处理（`zerot` 不写，hits 读数自然反映；不许把"没找到存活表面"当命中）。
        float tStart = kGridTMin;
        for (uint attempt = 0u; attempt < kRtgiMaskMaxAttempts; ++attempt)
        {
            if (tStart >= rd.TMax)
                break;
            RayDesc rdTry = rd;
            rdTry.TMin = tStart;
            RayQuery<RAY_FLAG_NONE> q;
            q.TraceRayInline(g_tlas, push.rayFlags, 0xFFu, rdTry);
            q.Proceed();
            if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
                break;
            const uint idx = q.CommittedInstanceIndex();
            // 命中点（RT 原点空间，与灯位置同一空间：装配层把灯数组也相对 RT 原点上传）。
            const float3 P = rd.Origin + rd.Direction * q.CommittedRayT();
            float2 uv = float2(0.0, 0.0);
            float resid = 0.0;
            float3 baseColorTint = float3(1.0, 1.0, 1.0);
            float4 baseTexel = float4(1.0, 1.0, 1.0, 1.0);
            if (idx < push.instanceCount)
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
                uv = rtgiHitUv(g_instances, push.instanceCount, idx,
                    q.CommittedPrimitiveIndex(), bc);
                // 🔴 顶点是**局部空间**（BLAS 几何吃模型顶点，世界变换在 TLAS 实例上）——
                // 交点必须经 WorldToObject 转回局部再比，否则残差 = 实例变换尺度。
                const float3 p0 = *(float3*)(uint64_t(vb));
                const float3 p1 = *(float3*)(uint64_t(vb + uint64_t(stride)));
                const float3 p2 = *(float3*)(uint64_t(vb + 2u * uint64_t(stride)));
                const float3 Pl = mul(q.CommittedWorldToObject3x4(), float4(P, 1.0));
                const float3 Pb = (1.0 - bc.x - bc.y) * p0 + bc.x * p1 + bc.y * p2;
                resid = length(Pb - Pl);
                // A3c-4：命中面 baseColor 纹理 tint（UV 采样；无纹理 = 白）。SH9 体场当前只做
                // Lambert，所以只把纹理乘到 diffuseBase（命中面材质光瓣的漫反射分量）。
                const RtgiProbeGridMask m0 = g_masks[idx];
                if (m0.textureId != 0xFFFFFFFFu)
                {
                    // 索引必须 NonUniform（逐 lane 纹理下标；同 MASK 分支理由）。
                    const uint texId = NonUniformResourceIndex(m0.textureId);
                    uint tw = 1u, th = 1u;
                    g_textures[texId].GetDimensions(tw, th);
                    const int2 pix = rtgiMaskTexel(uv, tw, th);
                    baseTexel = g_textures[texId].Load(int3(pix, 0));
                    baseColorTint = baseTexel.rgb;
                }
            }
            // M1b：二值 alpha-test（与光栅 `ObjectDraw::alphaDiscard` 同一语义，判定本体 =
            // `rtgiMaskAccept` 唯一来源）。`Load` 不需要 sampler：光栅用 wrap sampler，
            // 这里走共享的 `rtgiMaskTexel` 手动 frac + clamp。
            bool accept = true;
            if (idx < push.instanceCount)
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
                InterlockedAdd(g_hitCounter[push.maskRejectIndex].hits, 1u);
                tStart = q.CommittedRayT() + kRtgiMaskRayEpsilon;
                continue;
            }
            hitRec.instPlusOne = idx + 1u;
            uvHit = uv;
            baryResidual = resid;
            if (idx < push.instanceCount)
            {
                const RtgiProbeGridColor c = g_colors[idx];
                float3 hitN = rtgiHitNormal(g_instances, push.instanceCount, idx,
                    q.CommittedPrimitiveIndex(), rd.Direction, q.CommittedObjectToWorld3x4());
                float3 diffuseBase
                    = float3(c.diffuseR, c.diffuseG, c.diffuseB) * baseColorTint;
                // A3c 收尾：先 wet_surface 调制 diffuseBase 与 hitN，再算 envE / 直光 / 体场采样。
                // P 住 RT 原点空间 ⟹ 图案自变量 = P + (rtOrigin − wetSceneAnchor)（与 deferred
                // 的 world − anchor 严格等价；double 域做差在 CPU 侧完成）。strength<=0 或干面
                // k<=0 时 applyWetSurface 逐位返回输入 = 精确 no-op。
                WetSurfaceInput hitWetIn;
                hitWetIn.albedo = diffuseBase;
                hitWetIn.roughness = c.roughness;
                hitWetIn.normal = hitN;
                hitWetIn.worldMinusAnchorXZ = P.xz + wetAnchorXZ;
                const WetSurfaceResult hitWet = applyWetSurface(wetP, hitWetIn);
                diffuseBase = hitWet.albedo;
                hitN = hitWet.normal;
                if (push.fieldIteration == 0u)
                {
                    // 基准段：命中面的出射辐亮度 = 材质 albedo × 命中处的实际入射光（债-195
                    // 根因①：不再把 baseColorFactor 当常数发射面）。与 ReSTIR init 同一个函数。
                    // 环境项 = 同一张未遮挡天空 SH9 在命中法向上的辐照度 × 环境强度
                    //（天空表存的是辐亮度原值，intensity 由消费端乘——与出厂 IBL 同口径）。
                    const float3 envE = sh9Irradiance(skySH[0], skySH[1], skySH[2], skySH[3],
                        skySH[4], skySH[5], skySH[6], skySH[7], skySH[8], hitN)
                        * push.envIntensity;
                    // A3c：命中面响应来自逐实例统一派生的静态 diffuseBase（不再是 baseColorFactor-only）。
                    Lsurface = rtgiHitRadiance(diffuseBase, hitN, P,
                        push.sunDirection, push.sunColor, push.ambient, envE);
                    InterlockedAdd(g_hitCounter[push.counterIndex].hits, 1u);
                }
                else
                {
                    // 修正段：命中面入射光 = 上一轮**场**的辐照度（不是未遮挡天空），出射 =
                    // albedo/π·E；直接光/ambient/天空一个都不加（推导见本段头注释）。
                    const float3 skyE = sh9Irradiance(skySH[0], skySH[1], skySH[2],
                        skySH[3], skySH[4], skySH[5], skySH[6], skySH[7], skySH[8], hitN);
                    Lsurface = fieldCorrectionHitRadiance(P, hitN, diffuseBase, skyE);
                }
            }
            if (push.fieldIteration == 0u)
            {
                // 基准段：被遮挡部分 = 该方向"若没有这块几何时的天空辐亮度"（查表）。定位哨兵
                // **必须记账**——静默当 0 = 天空整项消失，正是债-172 要修的形态。
                // 修正段不做这一项：天空已在 S 里，修正只弹场（见本段头注释）。
                const uint cell = skyCellOf(rd.Direction);
                if (cell == kSkyLocateMiss)
                    InterlockedAdd(g_hitCounter[push.skyMissIndex].hits, 1u);
                else
                {
                    const RtgiSkyCell sc = g_skyCells[cell];
                    const float3 Lblocked = float3(sc.meanR, sc.meanG, sc.meanB);
                    const float3 dd = rd.Direction;
                    for (int l = 0; l < 9; ++l)
                        accSkyBlocked[l] += Lblocked * sh9Basis(l, dd);
                }
            }
            break;
        }
        g_hitInst[base + i] = hitRec;
        {
            RtgiProbeGridUV uvRec;  // 命中 = 最终存活命中；miss = 全零（显式写，不依赖 buffer 初始化）
            uvRec.u = uvHit.x;
            uvRec.v = uvHit.y;
            uvRec.baryResidual = baryResidual;
            uvRec.instPlusOne = hitRec.instPlusOne;
            g_uvDebug[base + i] = uvRec;
        }
        const float3 d = rd.Direction;
        for (int l = 0; l < 9; ++l)
            accSurface[l] += Lsurface * sh9Basis(l, d);
    }

    // 修正段：产物只有 accSurface（= (4π/R)Σ L_corr·Y），不写总传输/面/平面/命中表
    //（宿主按轮读回它并累加成 F_k = F0 + C1 + … + Ck；落盘名见 rtgi_bake_dump）。
    if (push.fieldIteration != 0u)
    {
        RtgiProbeGridCell corrCell;
        writeCell(corrCell, accSurface, scale);
        g_grid[probe] = corrCell;
        return;
    }

    // 总传输 = 命中面累加 + 未遮挡天空 − 被遮挡部分（三项同尺度：前两项是 Σ，第三项也是 Σ）
    for (int l = 0; l < 9; ++l)
        acc[l] += accSurface[l] - accSkyBlocked[l];

    RtgiProbeGridCell cell;
    writeCell(cell, acc, scale);
    g_grid[probe] = cell;
    RtgiProbeGridCell cellSurface;
    writeCell(cellSurface, accSurface, scale);
    g_gridSurface[probe] = cellSurface;
    // 平面主序写第二份（纹理平面暂存；映射 = rtgi_probe_grid.slang 文件头：平面 l 每探针一段
    // = (c_l.rgb, 0)，a 恒 0 = "未接消费者"的构造性证据）。
    for (int l = 0; l < 9; ++l)
    {
        RtgiProbeGridPlaneTexel texel;
        texel.r = scale * acc[l].x;
        texel.g = scale * acc[l].y;
        texel.b = scale * acc[l].z;
        texel.a = 0.0;
        g_planes[l * push.probeCount + probe] = texel;
    }
}
