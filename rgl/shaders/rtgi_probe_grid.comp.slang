// rtgi_probe_grid.comp.slang —— RTGI 批 2 刀 5：世界空间 SH9 辐照度探针网格的启动期一次性烘焙。
//
// 一线程一探针：沿 CPU 侧生成并 dump 的射线（决定 B——闭式侧**重放同一批射线**，两条独立实现
// 不许在采样格子上各错一半再对拍抵消）逐条 ray query 追刀 3 的 TLAS，命中亮度 = 被命中实例的
// baseColor（决定 C：每枚预设是常数发射面；本刀判的是"追交 + 加权 + 归约 + 存储"这套机器，
// **不是**"物理对不对"），按 `sh9.slang` 的基（决定 A：与 scene.slang::irradianceSH 同一约定）
// 累加 radiance 投影系数 `c_l ≈ (4π/R)·Σ L(ω_i)·Y_l(ω_i)`，写回一条 cell。
//
// 🔴 **确定性是判据的前提**（不是风格）：一线程一探针、线程内按射线序串行累加 ⟹ 同一输入
// 逐位同结果（`writeIfChanged` 的"内容没变不重写"才成立；原子/分块归约会破坏它）。
// 探针数 = 网格分辨率（几十~几百），每线程 R~4R 条串行 query：启动期一次性，量级毫秒，
// 不做并行归约（那是逐帧化的事，docs/rtgi批2_场景TLAS.md §1.11.1：本刀不碰纳图）。
//
// 两次烘焙共用本入口（误差单调性判据，决定 D）：push.raysPerProbe 取 R 与 4R 各跑一次，
// 4R 那次吃**同一批射线的前 4R 条**（射线缓冲按探针 × 4R 铺，rayStride = 4R；golden 序列的
// 前缀性质 → rtgi_bake.cppm::gridGoldenRay）——"同一探针、射线数 ×4"里"同一探针"的机器形态。
//
// VkRayFlagsKHR 权威位图与 TMin 地板：逐字同 rtgi_probe.comp.slang 的文件头（NONE=0；
// 1mm 防自交地板是本文件私有的数值地板，闭式侧从 t=0 起算的语义差 → rtgi_closed_form.cpp）。

import rtgi_probe;       // RtgiProbeRay（与刀 4 探针同一份射线元素契约——不另造）
import rtgi_probe_grid;  // RtgiProbeGridCell / RtgiProbeGridColor（落盘布局的声明处）
import sh9;              // sh9Basis（SH 基函数引擎侧唯一声明点）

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
};

static const float kGridTMin = 0.001;  // 同 rtgi_probe.comp.slang 的 kProbeTMin（出处在那边）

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

[[vk::push_constant]] RtgiProbeGridPush push;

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

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint probe = tid.x;
    if (probe >= push.probeCount)
        return;

    float3 acc[9];
    for (int l = 0; l < 9; ++l)
        acc[l] = float3(0.0, 0.0, 0.0);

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

        // 决定 C：命中 = 被命中实例的 baseColor（常数发射面）；miss / 越界 index = 全黑
        // （天空无 radiance——proc 场景"射线会打空"的真实读数第一次有了落点，§1.11.4 第一条）。
        float3 L = float3(0.0, 0.0, 0.0);
        RtgiProbeGridHitRec hitRec;  // 逐射线命中事实（0 = miss；k+1 编码让"打了 0 号实例"可分）
        hitRec.instPlusOne = 0u;
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            const uint idx = q.CommittedInstanceIndex();
            hitRec.instPlusOne = idx + 1u;
            if (idx < push.instanceCount)
            {
                const RtgiProbeGridColor c = g_colors[idx];
                L = float3(c.r, c.g, c.b);
                InterlockedAdd(g_hitCounter[push.counterIndex].hits, 1u);
            }
        }
        g_hitInst[base + i] = hitRec;

        const float3 d = rd.Direction;
        for (int l = 0; l < 9; ++l)
            acc[l] += L * sh9Basis(l, d);
    }

    // (4π/R)：均匀球面 MC 的无偏归一化（∫_Ω ≈ 4π/R·Σ）。π 的字面量出处 = sh9.slang（对账钉住）。
    const float scale = 4.0 * kSh9Pi / float(push.raysPerProbe);
    RtgiProbeGridCell cell;
    writeCell(cell, acc, scale);
    g_grid[probe] = cell;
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
