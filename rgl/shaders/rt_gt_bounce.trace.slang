// rt_gt_bounce.trace.slang —— GT 参考路径追踪刀 6-C：**命中面项**（单次弹射）的 RT 三入口。
//
// 【它算什么】
// 每枚探针沿 CPU 生成的 R 条**均匀 golden 方向**各发一条主射线；命中几何 ⟹ 取该实例的
// 常数辐亮度（`baseColor`，与烘焙「常数发射面」模型逐字同义），累加 `L·Y_l`；打空 ⟹ 0。
// 输出与烘焙同布局的 `RtgiProbeGridCell`（108B，`scale = 4π/R`）。
//
// 【为什么与天空项分开一个 pass（不是同一个估计量）】
// 天空项的 pdf ∝ 天空亮度（确定性分层逆 CDF）；天空纯黑的方向 pdf = 0，而那些方向可能正好
// 看得见有发射的面。把命中面塞进同一张采样表会把它们**系统性漏掉**（有偏，不随样本数收敛）。
// ⟹ 两个源项各用各的采样表：天空 = 逆 CDF 表（`rt_gt_sky.trace.slang`），命中面 = 均匀
// golden 表（本文件）。两块按积分线性相加（`rt_gt_cells.bin` = 面 + 天空）。
//
// 【与烘焙的关系（判据的传承）】
// 方向序列、颜色表、`tMin`、`4π/R` 归一化逐字同 `rtgi_probe_grid.comp.slang`；差别只有派发
// 路径（`TraceRay` vs `TraceRayInline`）。于是本 pass 的 cell 应当与烘焙高档
// `rtgi_grid_cells_r1024.bin` 一致到浮点求和级——烘焙那份已由 `imgqa rtgi-grid` 的球面多边形
// 精确积分验过 l=0/l=1 ⟹ 本 pass 传承那条精确判据，同时提供一条独立的派发路径。
//
// 【逐样本命中事实 = 紧累加判据的输入】
// `g_hits` 写 0（miss）/ k+1（实例 k），编码与烘焙 `rtgi_probe_grid.comp.slang` 的 hitRec 逐字
// 相同。CPU 侧吃这份命中事实 + 同一张方向表 + 同一份颜色表重放 cell；任何"取错颜色/取错方向/
// 命中当 miss"都会在重放里当场红（不是看图）。
//
// 命名：文件名带 `.trace.` 点段 = 本仓入口单元约定；类型全部来自可 import 的契约单元。

import rt_gt_sky;        // RtGtSkyProbe（探针坐标）/ RtGtDirection（均匀方向）
import rtgi_probe_grid;  // RtgiProbeGridColor / RtgiProbeGridCell（与烘焙同布局）
import sh9;              // sh9Basis / kSh9Pi（SH 基与 4π 因子唯一声明点）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
struct RtGtBouncePush
{
    uint  probeCount;     // 探针数（dispatch 上界；一线程一探针）
    uint  sampleCount;    // 每探针均匀方向数 R
    uint  instanceCount;  // 颜色表长度（命中 idx ≥ 本值 = 排布坏了：按 miss 计，但命中事实照写）
    float tMax;           // 射线远界（= camera.lua 的 far）
};

[[vk::push_constant]] RtGtBouncePush push;

static const float kGtBounceTMin = 0.001;  // 同 rtgi_probe.comp.slang 的防自交地板

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RtGtSkyProbe> g_probes;
[[vk::binding(2)]] StructuredBuffer<RtGtDirection> g_dirs;
[[vk::binding(3)]] StructuredBuffer<RtgiProbeGridColor> g_colors;
[[vk::binding(4)]] RWStructuredBuffer<RtgiProbeGridCell> g_cells;
[[vk::binding(5)]] RWStructuredBuffer<RtgiProbeGridHitRec> g_hits;  // 逐样本命中事实（探针主序 × R；
                                                                    // 元素契约复用烘焙的 hitRec）

/// 命中事实（8B）：与天空项同一个两条目 payload（hit + TLAS 实例数组下标）。
struct RtGtBouncePayload
{
    uint hit;
    uint instanceIndex;
};

[shader("closesthit")]
void gtBounceClosestHit(inout RtGtBouncePayload payload, BuiltInTriangleIntersectionAttributes attrs)
{
    payload.hit = 1u;
    payload.instanceIndex = InstanceIndex();  // TLAS 实例数组下标（同探针/烘焙语义）
}

[shader("miss")]
void gtBounceMiss(inout RtGtBouncePayload payload)
{
    payload.hit = 0u;
    payload.instanceIndex = 0xFFFFFFFFu;
}

/// 27 个 float 写进一条 cell（与烘焙 `writeCell` 同形：逐字段，无下标算术）。
void writeBounceCell(out RtgiProbeGridCell cell, float3 acc[9], float scale)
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

/// 一线程一探针、线程内按方向序**串行**累加 ⟹ 与烘焙同一条确定性纪律
/// （`writeIfChanged` 的"内容没变不重写"成立）。
[shader("raygeneration")]
void main()
{
    const uint probe = DispatchRaysIndex().x;
    if (probe >= push.probeCount)
        return;

    float3 acc[9];
    for (int l = 0; l < 9; ++l)
        acc[l] = float3(0.0, 0.0, 0.0);

    const RtGtSkyProbe p = g_probes[probe];
    for (uint i = 0u; i < push.sampleCount; ++i)
    {
        const RtGtDirection d = g_dirs[i];
        RayDesc rd;
        rd.Origin = float3(p.x, p.y, p.z);
        rd.Direction = float3(d.x, d.y, d.z);
        rd.TMin = kGtBounceTMin;
        rd.TMax = push.tMax;

        RtGtBouncePayload payload;
        payload.hit = 0u;
        payload.instanceIndex = 0xFFFFFFFFu;
        TraceRay(g_tlas, RAY_FLAG_NONE, 0xFFu, 0u, 0u, 0u, rd, payload);

        uint rec = 0u;
        if (payload.hit != 0u)
        {
            const uint idx = payload.instanceIndex;
            rec = idx + 1u;  // 与烘焙 hitRec 同一编码（越界也照写；颜色只在界内取）
            if (idx < push.instanceCount)
            {
                const RtgiProbeGridColor c = g_colors[idx];
                const float3 L = float3(c.r, c.g, c.b);  // 线性域 baseColor（决定 C）
                for (int l = 0; l < 9; ++l)
                    acc[l] += L * sh9Basis(l, rd.Direction);
            }
        }
        RtgiProbeGridHitRec hitRec;
        hitRec.instPlusOne = rec;
        g_hits[probe * push.sampleCount + i] = hitRec;
    }

    // (4π/R)：均匀方向采样的无偏归一化（π 的出处 = sh9.slang，不另写）。
    const float scale = 4.0 * kSh9Pi / float(push.sampleCount);
    RtgiProbeGridCell cell;
    writeBounceCell(cell, acc, scale);
    g_cells[probe] = cell;
}