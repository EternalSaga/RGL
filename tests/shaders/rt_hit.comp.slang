// rt_hit.comp.slang —— RTGI 批 1 刀 1：ray query 命中事实探针（**测试专用**，不入引擎 SPV 面）
//
// 存在的目的只有一个：把「RADV + 本引擎的 device 形态上，加速结构能不能建、ray query 能不能打到
// 正确的三角形」从推断变成读数（`git:docs/rtgi批1_加速结构装配.md` §2 的 Q1…Q7）。仓库里此前关于
// ray query 的全部证据只有"slang 能编"（`tools/rt_probe/`），**没有任何一条**跑通过的读数。
//
// 🔴 输出的是**命中事实**（instanceIndex / geometryIndex / primitiveIndex / distance /
// barycentrics），不是颜色。理由 = `rtgi_plan.md` §8 末「路由无关签名规矩」：命中着色必须写成
// `shadeHit(材质, 命中事实, …)`，入参是命中事实而不是派发上下文——query 时代它是手动分发的
// callee，pipeline 时代原样成为 closest-hit 的 body。本探针就是那份"命中事实"的最早载体，
// 从第一天起就不带派发上下文。
//
// 与生产的差异（刀 1 有意为之，刀 2/3 替换载体，语义不变）：
//   · 绑定走**经典 descriptor set**（同 `test_mip_gen_chain` 的测试侧例外），不是引擎真正要用的
//     shader object + descriptor heap —— 刀 2 才换过去，因为刀 1 只想孤立地量"RT 本身行不行"。
//   · 剔除标志是**逐条射线传入**的（不是编译期常量）⟹ 同一次 dispatch 之外还能用另一档标志重跑，
//     Q5（背面剔除与顶点绕序的约定）因此是两侧对照实测，不是注释里的一句话。
//
// 布局契约（**唯一声明点**，测试侧 C++ 按此手写字节并 static_assert，勿再抄第三份）：
//   RayIn  stride 48 = 3×float4
//     [0..11]   origin.xyz        [16..27]  dir.xyz（可未归一化）  [32..35]  tMax(float)
//     [36..39]  rayFlags（uint 位图，用 asfloat/asuint 过 float 槽）
//     ⚠ 每个 float4 只用前 3 或前 1 个分量，**尾部填充是布局的一部分**（两侧都必须按 48 走）。
//   HitOut stride 32 = 8×float 宽度的槽位
//     [0] distanceT(float)  [4] hitKind(uint: 0=miss, 1=triangle)  [8] instanceIndex
//     [12] geometryIndex    [16] primitiveIndex                    [20] baryU(float)
//     [24] baryV(float)     [28] echoFlags(uint，回显本条用的标志)

struct RayIn
{
    float4 originW;      // xyz = 起点
    float4 dirW;         // xyz = 方向（可未归一化），w = tMax
    float4 tMaxFlags;    // x = rayFlags 的位图（asfloat 存），其余未用
};

struct HitOut
{
    float distanceT;     // 命中距离；miss = -1
    uint  hitKind;       // 0 = miss，1 = 三角形命中
    uint  instanceIndex;
    uint  geometryIndex;
    uint  primitiveIndex;
    float baryU;
    float baryV;
    uint  echoFlags;     // 回显：证明"两侧标志不同"不会被读成"命中错了"
};

// TMin 是两侧共享的**契约常数**（CPU 参考实现里同名同值，改一端必须同步另一端）
static const float kTMin = 0.001;

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RayIn> g_rays;
[[vk::binding(2)]] RWStructuredBuffer<HitOut> g_hits;

[[vk::push_constant]] uint g_rayCount;

[shader("compute")]
[numthreads(32, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= g_rayCount)
        return;

    const RayIn r = g_rays[tid.x];
    const uint rayFlags = asuint(r.tMaxFlags.x);

    RayDesc rd;
    rd.Origin = r.originW.xyz;
    rd.Direction = r.dirW.xyz;
    rd.TMin = kTMin;
    rd.TMax = r.dirW.w;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, rayFlags, 0xFFu, rd);
    q.Proceed();

    HitOut o;
    o.distanceT = -1.0;
    o.hitKind = 0;
    o.instanceIndex = 0xFFFFFFFFu;
    o.geometryIndex = 0xFFFFFFFFu;
    o.primitiveIndex = 0xFFFFFFFFu;
    o.baryU = 0.0;
    o.baryV = 0.0;
    o.echoFlags = rayFlags;

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        o.hitKind = 1;
        o.distanceT = q.CommittedRayT();
        o.instanceIndex = q.CommittedInstanceIndex();
        o.geometryIndex = q.CommittedGeometryIndex();
        o.primitiveIndex = q.CommittedPrimitiveIndex();
        const float2 bc = q.CommittedTriangleBarycentrics();
        o.baryU = bc.x;
        o.baryV = bc.y;
    }

    g_hits[tid.x] = o;
}
