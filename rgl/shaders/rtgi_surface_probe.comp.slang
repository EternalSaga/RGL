// rtgi_surface_probe.comp.slang —— RTGI 表面探针（阶段 1）：启动期一次性**播种** pass。
//
// 一线程一种子：吃 CPU 侧在网格 AABB 内生成（LCG 亚格抖动 + LCG 均匀球面方向）的播种射线，
// ray query 追 `buildSceneTlas` 那枚 TLAS，命中处把三件事写回一条记录：
//  ① 命中点 = origin + t·dir（**RT 原点空间**，与 TLAS 同一空间，债-164——射线由装配层按
//     `rtgi_probe` 的现有做法生成，本文件不做任何原点加法/减法；落盘那份由 C++ 边界加回绝对空间）；
//  ② **几何法向从顶点解**：实例下标（= objectSlot，决定 A 的稠密排布）→ `g_instances` 拿顶点池
//     BDA/步长 → `primitiveIndex × 3` 得去索引展开三角形的顶点基址（与 `rtgi_probe_grid.comp.slang`
//     M1a 读 UV **同一条取法**，只是这里取位置算叉积）→ 局部法向乘 `CommittedObjectToWorld3x4`
//     的线性部分进世界（场景 scale 均匀，与 `scene.slang::worldNormal` 的 mat3 直乘同一条假设）。
//     🔴 朝向 = **翻向射线来向**（dot(n, dir) > 0 ⟹ 取反）：绕序在两侧面命中下给的是"几何外侧"，
//     而探针要的是"种子这一侧的表面朝向"——与 G-buffer 的 frontFace 翻向同义，且确定性。
//  ③ 实例下标（= objectSlot；越界照实记录，CPU 侧对账出声，不在 shader 里静默借法向）。
//
// 🔴 **确定性是判据的前提**（同 rtgi_probe_grid）：一线程一记录、无原子无跨线程依赖 ⟹ 同一输入
// 逐位同结果（落盘 `writeIfChanged` 与"重跑 sha256 相同"的验收才成立）。
//
// VkRayFlagsKHR 权威位图与 TMin 地板：逐字同 `rtgi_probe.comp.slang` 的文件头（NONE=0；
// 1mm 地板是本文件私有的数值地板）。
//
// 布局契约（stride/偏移）只在 `rtgi_surface_probe.slang` + `rtgi_surface_probe_schema.lua` 声明
// 一次，两侧吃反射生成物；本文件里一个字节数都不写。

import rtgi_probe;          // RtgiProbeRay（播种射线元素契约**复用刀 4 那一份**，不另造）
import rtgi_probe_grid;     // RtgiProbeGridInstance（实例几何访问表**复用刀 5 M1 那一份**）
import rtgi_surface_probe;  // RtgiSurfaceProbeHit（本 pass 私有的命中记录契约）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
struct RtgiSurfaceProbePush
{
    uint  probeCount;     // 种子数（dispatch 上界 = 本值；一线程一种子）
    uint  instanceCount;  // 实例表长度（命中 instanceIndex ≥ 本值 = 排布坏了，法向按 0 写、
                          //   CPU 侧的越界计数对账出声——不在 shader 里静默借法向）
    float tMax;           // 射线远界（= camera far，米）
    uint  rayFlags;       // VkRayFlagsKHR 位图（权威值见文件头；恒 0 = NONE，同刀 4 不赌绕序）
};

static const float kSurfaceTMin = 0.001;  // 同 rtgi_probe.comp.slang 的 kProbeTMin（出处在那边）

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RtgiProbeRay> g_rays;
[[vk::binding(2)]] StructuredBuffer<RtgiProbeGridInstance> g_instances;
[[vk::binding(3)]] RWStructuredBuffer<RtgiSurfaceProbeHit> g_hits;

[[vk::push_constant]] RtgiSurfaceProbePush push;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint p = tid.x;
    if (p >= push.probeCount)
        return;

    const RtgiProbeRay r = g_rays[p];
    RayDesc rd;
    rd.Origin = float3(r.originX, r.originY, r.originZ);
    rd.Direction = float3(r.dirX, r.dirY, r.dirZ);  // CPU 侧已归一化 ⟹ CommittedRayT() 即米
    rd.TMin = kSurfaceTMin;
    rd.TMax = push.tMax;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, push.rayFlags, 0xFFu, rd);
    q.Proceed();

    RtgiSurfaceProbeHit o;
    o.posX = 0.0; o.posY = 0.0; o.posZ = 0.0;
    o.normalX = 0.0; o.normalY = 0.0; o.normalZ = 0.0;
    o.instance = 0xFFFFFFFFu;
    o.hitKind = 0u;

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        const uint idx = q.CommittedInstanceIndex();
        const float3 P = rd.Origin + rd.Direction * q.CommittedRayT();
        o.hitKind = 1u;
        o.instance = idx;
        o.posX = P.x; o.posY = P.y; o.posZ = P.z;

        if (idx < push.instanceCount)
        {
            // 顶点基址 = 池 BDA + primitiveIndex·3·stride（去索引展开，triangleCount·3 顶点，
            // 与 rtgi_probe_grid.comp.slang M1a 同一条寻址；顶点是**局部空间**，法向同空间解出
            // 后再乘实例变换）。
            const RtgiProbeGridInstance gi = g_instances[idx];
            const uint64_t vaddr
                = (uint64_t(gi.vertexAddressHi) << 32) | uint64_t(gi.vertexAddressLo);
            const uint stride = gi.vertexStride;
            const uint64_t vb = vaddr + uint64_t(q.CommittedPrimitiveIndex() * 3u)
                * uint64_t(stride);
            const float3 p0 = *(float3*)(uint64_t(vb));
            const float3 p1 = *(float3*)(uint64_t(vb + uint64_t(stride)));
            const float3 p2 = *(float3*)(uint64_t(vb + 2u * uint64_t(stride)));
            // 局部几何法向（叉积；退化三角形给 0 向量，normalize 出 NaN——CPU 侧非有限过滤兜底，
            // 不在 shader 里赌"资产没有退化三角形"）。
            const float3 nl = normalize(cross(p1 - p0, p2 - p0));
            // 局部 → 世界（RT 原点空间）：只吃实例矩阵的线性部分（行收缩，平移列不参与）。
            const float3x4 o2w = q.CommittedObjectToWorld3x4();
            float3 nw = normalize(o2w[0].xyz * nl.x + o2w[1].xyz * nl.y + o2w[2].xyz * nl.z);
            // 🔴 翻向射线来向（文件头第 ② 条的理由）：dot > 0 = 法向背对种子 ⟹ 取反。
            if (dot(nw, rd.Direction) > 0.0)
                nw = -nw;
            o.normalX = nw.x; o.normalY = nw.y; o.normalZ = nw.z;
        }
    }

    g_hits[p] = o;
}
