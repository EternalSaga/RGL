// rt_gt_probe_direct.trace.slang —— GT **同探针直接辐照度**的 RT 三入口（bistro 的纯 SH9 截断判据）。
//
// 【它算什么】
// 一线程一 **(probe, normal)** 对（`DispatchRaysIndex().x` 线性展开，probe = pair / normalCount）。
// 每对沿两组**不混合**的方向各发一批主射线，按固定顺序串行累加，**天空与命中面分量分开累加**：
//
//   E_sky    = Σ_i  sky 样本 i:   miss(P,d_i) ? contrib_i · max(0, N·d_i) : 0
//   E_bounce = Σ_j  golden 方向 j: hit(P,d_j)  ? (4π/R)·ρ(slot_j)·max(0, N·d_j) : 0
//
// 与逐像素版（`rt_gt_pixel.trace.slang`）**同一公式、同一批表、同一 TLAS**；只有两处不同：
//  · 位置 `P` 来自 `g_probes`（探针坐标，RT 原点空间——与 GT SH9 pass 同一批 `gridProbePositions`）；
//  · 法向 `N` 来自 `g_normals`（10 条固定法向，数值与顺序的唯一出处 = kdxbase 的
//    `rtgi_l1_normals.cppm`，由 C++ 侧上传——**不在这里写死**，写死 = 给「同一法向集」造第二份）。
// 输出 6 float（E_sky / E_bounce 各 3）：分量都落，工具才能把「天空子场的 SH9 截断」与
// 「总传输的 SH9 截断」分开读（proc 段同探针臂同一条口径）。
//
// 【这条判据为什么必须存在（与逐像素 representation 的分工）】
// 逐像素 direct 在**像素位置**比 E_gt_SH9 vs E_direct，bistro 的网格 y≤1.16、立面 clamp 到顶层
// ⟹ 那条读数混着**探针垂直放置**。本 pass 把位置挪回**探针自己**、法向换成固定集，两侧只剩
// 「同一 SH9 表示 vs 同一采样表的直接积分」——差 = **纯 SH9 截断**（+ 求积方差，同表同序）。
//
// 【两组方向为什么还不混】逐字同 `rt_gt_pixel.trace.slang` 头注释：天空 pdf ∝ 亮度，纯黑方向
// 的 pdf = 0，而那些方向可能正对着有发射的面；混表会系统性漏掉它们。
//
// 类型全部来自可 import 的契约单元（`rt_gt_sky.slang` / `rtgi_probe_grid.slang`）；入口命名
// （`main` / `gtProbeMiss` / `gtProbeClosestHit`）与 `rt_gt_pipeline.cppm` 的常量逐字一致。

import rt_gt_sky;        // RtGtSkySample / RtGtSkyProbe / RtGtDirection / RtGtProbeDirect
import rtgi_probe_grid;  // RtgiProbeGridColor（命中实例的常数辐亮度 = baseColor）
import sh9;              // kSh9Pi（4π 的唯一声明点，不写裸字面量）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated::RtGtProbeDirectPush）。
struct RtGtProbeDirectPush
{
    uint  pairCount;         // 本批 (probe, normal) 对数（dispatch 上界；一线程一对）
    uint  normalCount;       // 法向条数（= 10；probe = pair / normalCount 的除数）
    uint  skySampleCount;    // 天空采样表长度 R_sky
    uint  bounceSampleCount; // 均匀 golden 方向数 R_bounce
    uint  instanceCount;     // 颜色表长度（命中 idx ≥ 本值 = 排布坏了：按 miss 计）
    float tMax;              // 射线远界（= camera.lua 的 far）
};

[[vk::push_constant]] RtGtProbeDirectPush push;

static const float kGtProbeTMin = 0.001;  // 同探针/烘焙/其余 GT 的 1mm 防自交地板

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RtGtSkySample> g_skySamples;   // 方向 + 已加权辐亮度
[[vk::binding(2)]] StructuredBuffer<RtGtDirection> g_dirs;         // 均匀 golden 方向
[[vk::binding(3)]] StructuredBuffer<RtgiProbeGridColor> g_colors;  // 实例常数辐亮度
[[vk::binding(4)]] StructuredBuffer<RtGtSkyProbe> g_probes;        // 探针位置（RT 原点空间）
[[vk::binding(5)]] StructuredBuffer<RtGtDirection> g_normals;      // 10 条固定法向（共享模块上传）
[[vk::binding(6)]] RWStructuredBuffer<RtGtProbeDirect> g_out;      // 逐对辐照度分量（6×float）

/// 两条目 payload（8B）：与 `rt_gt_sky` / `rt_gt_bounce` / `rt_gt_pixel` 同语义。
///   hit = 0 = miss；instanceIndex = 命中的 TLAS 实例数组下标，miss = 0xFFFFFFFF。
struct RtGtProbePayload
{
    uint hit;
    uint instanceIndex;
};

[shader("closesthit")]
void gtProbeClosestHit(inout RtGtProbePayload payload, BuiltInTriangleIntersectionAttributes attrs)
{
    payload.hit = 1u;
    payload.instanceIndex = InstanceIndex();  // TLAS 实例数组下标（与探针/烘焙同一语义）
}

[shader("miss")]
void gtProbeMiss(inout RtGtProbePayload payload)
{
    payload.hit = 0u;
    payload.instanceIndex = 0xFFFFFFFFu;
}

/// 两条目 payload 的一次主射线。返回 `hit ? instanceIndex : -1`。
int traceProbe(RayDesc rd)
{
    RtGtProbePayload payload;
    payload.hit = 0u;
    payload.instanceIndex = 0xFFFFFFFFu;
    TraceRay(g_tlas, RAY_FLAG_NONE, 0xFFu, 0u, 0u, 0u, rd, payload);
    return payload.hit != 0u ? int(payload.instanceIndex) : -1;
}

/// 一线程一对、线程内**按固定顺序**串行累加（确定性，与其余 GT 同一条纪律）。
/// 累加顺序与逐像素版逐字相同（先天空后命中面、各自表序）——同一公式的两次派发，
/// 差只许来自位置与法向，不许来自求和序。
[shader("raygeneration")]
void main()
{
    const uint pair = DispatchRaysIndex().x;
    if (pair >= push.pairCount)
        return;
    const uint probeIdx = pair / push.normalCount;
    const uint normalIdx = pair % push.normalCount;

    const RtGtSkyProbe p = g_probes[probeIdx];
    const RtGtDirection n = g_normals[normalIdx];
    const float3 N = float3(n.x, n.y, n.z);

    float3 sky = float3(0.0, 0.0, 0.0);
    float3 bounce = float3(0.0, 0.0, 0.0);

    RayDesc rd;
    rd.Origin = float3(p.x, p.y, p.z);
    rd.TMin = kGtProbeTMin;
    rd.TMax = push.tMax;

    // ── ① 天空项：miss 才可见；contrib 已含 pdf 归一化，这里只乘余弦。──
    for (uint i = 0u; i < push.skySampleCount; ++i)
    {
        const RtGtSkySample s = g_skySamples[i];
        rd.Direction = float3(s.dirX, s.dirY, s.dirZ);
        if (traceProbe(rd) >= 0)
            continue;  // 命中几何 ⟹ 天空被挡
        const float cosTheta = max(0.0, dot(N, rd.Direction));
        sky += float3(s.contribR, s.contribG, s.contribB) * cosTheta;
    }

    // ── ② 命中面项：hit 才贡献；均匀方向采样的归一化 = 4π/R。──
    const float scale = 4.0 * kSh9Pi / float(push.bounceSampleCount);
    for (uint j = 0u; j < push.bounceSampleCount; ++j)
    {
        const RtGtDirection d = g_dirs[j];
        rd.Direction = float3(d.x, d.y, d.z);
        const int idx = traceProbe(rd);
        if (idx < 0 || uint(idx) >= push.instanceCount)
            continue;
        const RtgiProbeGridColor c = g_colors[uint(idx)];
        const float cosTheta = max(0.0, dot(N, rd.Direction));
        bounce += float3(c.r, c.g, c.b) * (scale * cosTheta);
    }

    RtGtProbeDirect outValue;
    outValue.skyR = sky.x;
    outValue.skyG = sky.y;
    outValue.skyB = sky.z;
    outValue.bounceR = bounce.x;
    outValue.bounceG = bounce.y;
    outValue.bounceB = bounce.z;
    g_out[pair] = outValue;
}
