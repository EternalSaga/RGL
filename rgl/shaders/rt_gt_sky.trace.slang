// rt_gt_sky.trace.slang —— GT 参考路径追踪刀 6-B：**探针天空项**的 RT pipeline 三入口。
//
// 【它算什么】
// 每枚探针输出一份 SH9 radiance 投影 `c_l(p) = ∫_{可见天空} L(ω)·Y_l(ω) dω`：
// 一线程一探针，沿 CPU 侧 `env_sh::skyStratifiedSamples` 生成的 R 条**确定性分层逆 CDF**方向
// 各发一条主射线；射线 **miss**（天空可见）⟹ 累加 `contrib·Y_l(dir)`，命中几何 ⟹ 该项作废。
// 方向表由所有探针共用（与烘焙的 golden 射线同构：同一批方向、不同原点）。
//
// 【为什么不是普通均匀 MC】
// §5c 实测：这张 env 图的太阳张角 0.53°（占全空间 5.3e-6），1024 条均匀射线期望命中 0.005 条，
// 而单次命中约等于整枚探针的 400 倍 ⟹ 均匀采样的变异系数 49.7%。采样器与归一化口径 →
// `rt_gt_sky.slang` 文件头 + `rgl/env_sh.cppm` 的 skyStratifiedSamples 头注释。
//
// 【payload 类型跨入口一致由"同一模块"保证】
// 与 `rt_gt.trace.slang` 同理：三入口共享一个 payload struct；拆文件就变成靠人核对。
//
// 【自证通路（无遮挡）】
// push.selfCheck != 0 时：射线带 `RAY_FLAG_SKIP_TRIANGLES` 发出（本仓 TLAS 全是三角形几何，
// 该 flag ⟹ 全部 miss），结果写 `g_cellsUnocc`。它必须逐格等于 CPU 对**同一张采样表**的累加
// （`env_sh::skySamplesToSH9`）——那是本刀的无遮挡自证，也是"GPU 通路有没有接错"的机器判据。
// 真实遮挡走 `g_cells`（同一 raygen，只差 rayFlags 与输出格）。
//
// 命名：文件名带 `.trace.` 点段 = 本仓既有的「入口单元」约定；入口单元里的类型不参与 R4 探针
// （见 `rt_gt_sky.slang` 文件头）。

import rt_gt_sky;        // RtGtSkySample / RtGtSkyProbe（与 CPU 侧同一份反射生成布局）
import rtgi_probe_grid;  // RtgiProbeGridCell（**复用**烘焙的 27×float cell 布局 ⟹ 产物可与
                         //   rtgi_grid_cells_*.bin 逐记录对读，不造第二份落盘格式）
import sh9;              // sh9Basis（SH 基函数引擎侧唯一声明点，决定 A）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
struct RtGtSkyPush
{
    uint  probeCount;   // 探针数（dispatch 上界 = 本值；一线程一探针）
    uint  sampleCount;  // 每探针样本数 R（= 采样表长度；所有探针共用同一张表）
    uint  selfCheck;    // 0 = 真实遮挡写 g_cells；1 = 全 miss 自证写 g_cellsUnocc
    float tMax;         // 射线远界（= camera.lua 的 far，与探针/烘焙同源）
};

[[vk::push_constant]] RtGtSkyPush push;

static const float kGtSkyTMin = 0.001;  // 1mm 防自交地板，逐字同 rtgi_probe.comp.slang

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RtGtSkySample> g_samples;
[[vk::binding(2)]] StructuredBuffer<RtGtSkyProbe> g_probes;
[[vk::binding(3)]] RWStructuredBuffer<RtgiProbeGridCell> g_cells;       // 真实遮挡
[[vk::binding(4)]] RWStructuredBuffer<RtgiProbeGridCell> g_cellsUnocc;  // 全 miss 自证
[[vk::binding(5)]] RWStructuredBuffer<RtgiProbeGridHitRec> g_hits;  // 逐样本命中事实（0 = miss，
                                                      //   k+1 = 实例 k；只由真实遮挡那一遍写，
                                                      //   自证那一遍不碰）。元素类型复用烘焙的
                                                      //   hitRec 契约（4B：instPlusOne）

/// `TraceRay` 的 payload（8B）：这条射线有没有命中几何 + 命中的 TLAS 实例下标。
/// 天空项只需要"命中与否"；实例下标是**遮挡臂 CPU 重放**的输入（重放要按同一批命中逐条
/// 复算 `Σ_{miss} contrib·Y_l`，只有命中了哪一枚实例才能与 GPU 侧逐位对账）。
struct RtGtSkyPayload
{
    uint hit;            // 0 = miss（天空可见），1 = 命中几何
    uint instanceIndex;  // 命中的 TLAS 实例数组下标；miss = 0xFFFFFFFF
};

[shader("closesthit")]
void gtSkyClosestHit(inout RtGtSkyPayload payload, BuiltInTriangleIntersectionAttributes attrs)
{
    payload.hit = 1u;
    // 🔴 与探针/烘焙同一语义：InstanceIndex() = TLAS **实例数组下标**（不是 instanceCustomIndex）。
    payload.instanceIndex = InstanceIndex();
}

[shader("miss")]
void gtSkyMiss(inout RtGtSkyPayload payload)
{
    payload.hit = 0u;
    payload.instanceIndex = 0xFFFFFFFFu;
}

/// 把 27 个 float 的累加器写进一条 cell。字段名来自 `rtgi_probe_grid.slang` 的契约声明
/// （逐字段赋值，没有下标算术）；`scale` 由调用方给——本 shader 的 contrib 已含归一化，恒 1。
void writeSkyCell(out RtgiProbeGridCell cell, float3 acc[9], float scale)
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

/// 一线程一探针、线程内按样本序**串行**累加 ⟹ 同一输入逐位同结果（`writeIfChanged` 的
/// "内容没变不重写"成立；原子/分块归约会破坏它——与烘焙同一条确定性纪律）。
[shader("raygeneration")]
void main()
{
    const uint probe = DispatchRaysIndex().x;
    if (probe >= push.probeCount)
        return;

    // 自证模式：TLAS 全是三角形几何 ⟹ SKIP_TRIANGLES 让每条射线都 miss。
    // 用 Slang 的具名常量而不是手写位值（位数是 SPIR-V/GLSL 口径，不在本仓头文件里）。
    const uint rayFlags = push.selfCheck != 0u ? RAY_FLAG_SKIP_TRIANGLES : RAY_FLAG_NONE;

    float3 acc[9];
    for (int l = 0; l < 9; ++l)
        acc[l] = float3(0.0, 0.0, 0.0);

    const RtGtSkyProbe p = g_probes[probe];
    for (uint i = 0u; i < push.sampleCount; ++i)
    {
        const RtGtSkySample s = g_samples[i];
        RayDesc rd;
        rd.Origin = float3(p.x, p.y, p.z);
        rd.Direction = float3(s.dirX, s.dirY, s.dirZ);  // CPU 侧已归一化
        rd.TMin = kGtSkyTMin;
        rd.TMax = push.tMax;

        RtGtSkyPayload payload;
        payload.hit = 0u;
        payload.instanceIndex = 0xFFFFFFFFu;
        TraceRay(g_tlas, rayFlags, 0xFFu, 0u, 0u, 0u, rd, payload);

        // 逐样本命中事实只由**真实遮挡**那一遍写（自证那一遍全是 miss，写了会把真账覆盖掉）。
        // 编码与烘焙 `rtgi_probe_grid.comp.slang` 的 hitRec 逐字相同（0 = miss，k+1 = 实例 k）。
        if (push.selfCheck == 0u)
        {
            RtgiProbeGridHitRec hitRec;
            hitRec.instPlusOne = payload.hit != 0u ? payload.instanceIndex + 1u : 0u;
            g_hits[probe * push.sampleCount + i] = hitRec;
        }

        if (payload.hit == 0u)
        {
            // contrib 已含 1/(R·pdf)（见 rt_gt_sky.slang 文件头），这里只乘基函数。
            const float3 c = float3(s.contribR, s.contribG, s.contribB);
            for (int l = 0; l < 9; ++l)
                acc[l] += c * sh9Basis(l, rd.Direction);
        }
    }

    RtgiProbeGridCell cell;
    writeSkyCell(cell, acc, 1.0);  // 归一化已在采样表里，不再乘 4π/R
    if (push.selfCheck != 0u)
        g_cellsUnocc[probe] = cell;
    else
        g_cells[probe] = cell;
}