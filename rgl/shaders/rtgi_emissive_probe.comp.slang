// rtgi_emissive_probe.comp.slang —— 自发光发射面 → 独立 SH9 探针网格（启动期一次性）。
//
// 输入 = 装配层按面积从材质 emissive 非零的网格表面采出的 `RtgiEmissiveSample`；
// 输出 = 与 `rtgi_probe_grid.comp.slang` 同探针布局的 9 系数 SH9 radiance 投影。
// 不把自发光面当成运行期面积光：每个样本只在烘焙时对每探针做一次解析面积-辐亮度贡献求和
// （带面积正则项的圆盘上界立体角 Ω = A·|cosθ|/(r² + A/π)：远场退化为 A·|cosθ|/r²，近场严格
// 有界 ≤ π，避免 Neumann 多弹射近场奇异爆表；π 取 `sh9.slang::kSh9Pi` 唯一声明点），可见性由
// 一条 ray query 查 TLAS（不透明命中即遮挡）。双面发射 =
// `abs(dot(n, -dir))`；`range > 0` 时加权平滑截断 `(1-(d/range)²)²`，`0` = 物理平方反比不截断。
//
// 确定性：一线程一探针、样本按 CPU 顺序串行累加，无原子/随机数 ⟹ 同输入逐位同结果。

import rtgi_probe_grid;  // RtgiProbeGridCell / RtgiEmissiveSample / RtgiProbeGridPlaneTexel
import sh9;              // sh9Basis / kSh9Pi（SH 基与 π 的唯一声明点）

struct RtgiEmissiveProbePush
{
    uint  probeCount;
    uint  resX;
    uint  resY;
    uint  resZ;
    uint  emitterCount;
    uint  rayFlags;
    float scale;
    float range;
    float3 aabbMin;
    float3 aabbExt;
};

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RtgiEmissiveSample> g_emitters;
[[vk::binding(2)]] RWStructuredBuffer<RtgiProbeGridCell> g_grid;
[[vk::binding(3)]] RWStructuredBuffer<RtgiProbeGridPlaneTexel> g_planes;

[[vk::push_constant]] RtgiEmissiveProbePush push;

static const float kEmissiveTMin = 0.02;
static const float kEmissiveEndMargin = 0.02;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint probe = tid.x;
    if (probe >= push.probeCount)
        return;

    const uint ix = probe % push.resX;
    const uint iy = (probe / push.resX) % push.resY;
    const uint iz = probe / (push.resX * push.resY);
    // 与主网格同口径：探针位于格单元中心 t=(i+0.5)/res（不是含端点 i/(res−1)）。
    const float3 t = float3((float(ix) + 0.5) / float(push.resX),
        (float(iy) + 0.5) / float(push.resY), (float(iz) + 0.5) / float(push.resZ));
    const float3 P = push.aabbMin + push.aabbExt * t;

    float3 acc[9];
    for (int l = 0; l < 9; ++l)
        acc[l] = float3(0.0, 0.0, 0.0);

    for (uint i = 0u; i < push.emitterCount; ++i)
    {
        const RtgiEmissiveSample e = g_emitters[i];
        const float3 ep = float3(e.posX, e.posY, e.posZ);
        const float3 delta = ep - P;
        const float dist2 = dot(delta, delta);
        if (dist2 <= 1e-6)
            continue;
        const float dist = sqrt(dist2);
        if (push.range > 0.0 && dist >= push.range)
            continue;
        const float3 dir = delta / dist;
        const float3 en = float3(e.normalX, e.normalY, e.normalZ);
        const float cosEmit = abs(dot(en, -dir));
        if (cosEmit <= 1e-6)
            continue;
        const float tEnd = dist - kEmissiveEndMargin;
        if (tEnd <= kEmissiveTMin)
            continue;

        RayDesc rd;
        rd.Origin = P;
        rd.Direction = dir;
        rd.TMin = kEmissiveTMin;
        rd.TMax = tEnd;
        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(g_tlas, push.rayFlags, 0xFFu, rd);
        q.Proceed();
        if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            continue;

        float falloff = 1.0;
        if (push.range > 0.0)
        {
            const float n = dist / push.range;
            const float w = max(0.0, 1.0 - n * n);
            falloff = w * w;
        }
        const float omega = e.area * cosEmit / (dist2 + e.area / kSh9Pi);
        const float3 L = float3(e.colorR, e.colorG, e.colorB) * max(0.0, push.scale) * falloff;
        for (int l = 0; l < 9; ++l)
            acc[l] += L * omega * sh9Basis(l, dir);
    }

    RtgiProbeGridCell cell;
    cell.c0r = acc[0].x; cell.c0g = acc[0].y; cell.c0b = acc[0].z;
    cell.c1r = acc[1].x; cell.c1g = acc[1].y; cell.c1b = acc[1].z;
    cell.c2r = acc[2].x; cell.c2g = acc[2].y; cell.c2b = acc[2].z;
    cell.c3r = acc[3].x; cell.c3g = acc[3].y; cell.c3b = acc[3].z;
    cell.c4r = acc[4].x; cell.c4g = acc[4].y; cell.c4b = acc[4].z;
    cell.c5r = acc[5].x; cell.c5g = acc[5].y; cell.c5b = acc[5].z;
    cell.c6r = acc[6].x; cell.c6g = acc[6].y; cell.c6b = acc[6].z;
    cell.c7r = acc[7].x; cell.c7g = acc[7].y; cell.c7b = acc[7].z;
    cell.c8r = acc[8].x; cell.c8g = acc[8].y; cell.c8b = acc[8].z;
    g_grid[probe] = cell;
    for (int l = 0; l < 9; ++l)
    {
        RtgiProbeGridPlaneTexel texel;
        texel.r = acc[l].x;
        texel.g = acc[l].y;
        texel.b = acc[l].z;
        texel.a = 0.0;
        g_planes[l * push.probeCount + probe] = texel;
    }
}
