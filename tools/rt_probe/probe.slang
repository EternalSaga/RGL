// RTGI 批 1 定点探针（**不参与构建**，手工编译，见本目录 README.md）。
//
// 要回答的问题只有一个：slang 2026.16 能不能把「compute 内的 ray query」编成项目现有 flags
// 下的 SPIR-V？rtgi_plan.md §8 拍板⑤ 把 ray_query 定为三形式统一原语，整个阶梯 1→3→2 全压在
// 这一条上——编不出来就不是"换个写法"的问题，是路线要重开。
//
// 2026-10-27 实测结论：**能**。用 `SLANG_FLAGS`（cmake/RglSlang.cmake 唯一声明点）原样编译通过，
// 产物含 `OpCapability RayQueryKHR` + `OpExtension "SPV_KHR_ray_query"`，且
// `RaytracingAccelerationStructure` 落成 `OpTypeAccelerationStructureKHR` 的 UniformConstant，
// 带常规 `Binding/DescriptorSet` 装饰 ⟹ 与本项目 shader-object + descriptor heap 的
// 「set → heap 偏移」映射同形（env_prefilter 的 binding 0/1/2 就是这么接的），**不需要新绑定模型**。
//
// ⚠ 本文件刻意不用 `[[vk::binding]]`：探针只验前端与后端能不能过，不验绑定形态。
//   真正接线时按 rgl-shader-contract 的契约走（schema 登记 + 生成物），不在探针里抄配方。

RaytracingAccelerationStructure g_tlas;
RWStructuredBuffer<uint> g_out;

// 命中事实（rtgi_plan.md §8 末「路由无关签名规矩」：入参是命中事实，不是派发上下文。
// query 时代它是手动分发的 callee，pipeline 时代原样成为 closest-hit 的 body。）
struct HitFacts
{
    uint instanceIndex;
    uint geometryIndex;
    uint primitiveIndex;
    float distance;
    float2 barycentrics;
    uint hitKind;   // 0 = miss, 1 = triangle
};

HitFacts traceOne(float3 origin, float3 dir, float tMax)
{
    RayQuery<RAY_FLAG_NONE> q;
    RayDesc rd;
    rd.Origin = origin;
    rd.Direction = dir;
    rd.TMin = 0.001;
    rd.TMax = tMax;
    q.TraceRayInline(g_tlas, RAY_FLAG_CULL_BACK_FACING_TRIANGLES, 0xff, rd);
    q.Proceed();

    HitFacts h;
    h.instanceIndex = 0;
    h.geometryIndex = 0;
    h.primitiveIndex = 0;
    h.distance = 0.0;
    h.barycentrics = float2(0.0, 0.0);
    h.hitKind = 0;
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        h.hitKind = 1;
        h.instanceIndex = q.CommittedInstanceIndex();
        h.geometryIndex = q.CommittedGeometryIndex();
        h.primitiveIndex = q.CommittedPrimitiveIndex();
        h.distance = q.CommittedRayT();
        h.barycentrics = q.CommittedTriangleBarycentrics();
    }
    return h;
}

[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    HitFacts h = traceOne(float3(0.0, 10.0, 0.0), float3(0.0, -1.0, 0.0), 1000.0);
    g_out[tid.x] = h.instanceIndex + h.primitiveIndex + uint(h.distance * 256.0) + h.hitKind;
}
