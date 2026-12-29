// static_point_shadow_bake.comp.slang —— 静态点光八面体阴影图集的载入期烘焙
// （docs/raster_di_plan.md 阶段 2 批 2A）。
//
// ## 形态（为什么按「横向像素对」dispatch 而不是逐像素 + 原子打包）
// 记录格式 = 每 uint 打包 2 个连续 `uint16` 归一化深度（低 16 位 = 偶像素 `px & ~1`、
// 高 16 位 = 奇像素）。每个线程负责一对横向相邻像素 `(px0 = tid.x * 2, py)`：
// 分别沿八面体方向发射 Ray Query，量化为 `uint16` 后一次 `uint` 写入
// `g_outPackedDepth[layerOffsetWords + py * (atlasRes / 2) + tid.x]`
// ⟹ **彻底免原子操作**（无 `InterlockedOr`/打包竞争，输出逐位确定）。
//
// ## 射线语义
// - 掩码 `0xFB` = `0xFF & ~kTlasMaskTransmissive(0x04)`（C++ `rtgi_tlas_desc.cppm`）：
//   跳过透射玻璃/灯罩，不把透明玻璃烤成全黑实心墙。
// - `FORCE_NO_OPAQUE`（Vulkan `VK_RAY_FLAG_FORCE_NO_OPAQUE = 0x2`）进入候选循环，跳过
//   `push.skipInstance`（自发光灯具所属实例，防灯具自身灯罩自遮挡），其余不透明几何
//   `CommitNonOpaqueTriangleHit()`；命中则 `norm = saturate(CommittedRayT() / range)`，
//   未命中（天空/超出范围）= `1.0`（不遮挡）。
// - 八面体映射与 `static_point_shadow.slang` / `static_point_shadow_math.cppm` 同式。
//
// ## 绑定面
//   0 = g_tlas（RaytracingAccelerationStructure）
//   1 = g_outPackedDepth（RWStructuredBuffer<StaticPointShadowPackedWord>，按 `layerOffsetWords`
//       分段的打包层；元素 stride 4B 走反射契约 ⟨R4⟩ 对账）
//  82/83/84 = import static_point_shadow 带出的图集/采样器/元数据声明面（本 pass 不读，
//            仅复用 `staticPointOctDecode`；烘焙后立即被采样 pass 绑定）。
//  ⚠ 这里刻意复用 `staticPointOctDecode` 而不在入口单元抄第二份八面体数学。

import static_point_shadow;

struct StaticPointShadowBakePush
{
    float3 lightPos;        // 灯位置（与采样侧同空间）
    float range;            // 衰减半径（米；TMax 与深度归一化分母）
    float tMin;             // 射线近端（防灯位处自交）
    uint atlasRes;          // 单层分辨率（偶数；dispatch 按 atlasRes/2 × atlasRes）
    uint layerOffsetWords;  // 本层在 g_outPackedDepth 中的起始 uint 下标
    uint skipInstance;      // 要跳过的 TLAS 实例下标（0xFFFFFFFF = 不跳过；ownerSlot >= 0 时传 uint(ownerSlot)）
};

[[vk::push_constant]] StaticPointShadowBakePush push;

[[vk::binding(0, 0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1, 0)]] RWStructuredBuffer<StaticPointShadowPackedWord> g_outPackedDepth;

// VK_RAY_FLAG_FORCE_NO_OPAQUE = 0x2（与 point_shadow.frag 的数值口径一致：Slang 自带常量
// 是 DXR 命名 `RAY_FLAG_FORCE_NON_OPAQUE`，这里按 Vulkan 位图写字面量）。
static const uint kStaticPointShadowRayFlags = 2u;
// TLAS 实例掩码 bit2=0（跳过 0x04 透射实例；与 C++ kTlasMaskRaySkipTransmissive 同值）。
static const uint kStaticPointShadowRayMask = 0xFBu;

/// 沿单位方向追一条阴影射线，返回归一化深度（命中 = saturate(t/range)，否则 1.0）。
float traceStaticPointShadowNorm(float3 dir)
{
    if (!(push.range > 0.0))
        return 1.0;
    RayDesc rd;
    rd.Origin = push.lightPos;
    rd.Direction = dir;
    rd.TMin = push.tMin;
    rd.TMax = push.range;

    RayQuery<kStaticPointShadowRayFlags> q;
    q.TraceRayInline(g_tlas, kStaticPointShadowRayFlags, kStaticPointShadowRayMask, rd);
    while (q.Proceed())
    {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            continue;
        if (q.CandidateInstanceIndex() == push.skipInstance)
            continue;
        q.CommitNonOpaqueTriangleHit();
        // 🔴 不能 break：RayQuery 的候选三角形**不按距离排序**，CommitNonOpaqueTriangleHit 会把
        // TMax 收紧到当前命中距离，必须让 while (q.Proceed()) 走完才能找到真正最近的遮挡物。
    }
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        return saturate(q.CommittedRayT() / push.range);
    return 1.0;
}

/// 单像素八面体方向 → 归一化深度。
float bakeTexelNorm(uint px, uint py)
{
    const float invRes = 1.0 / float(push.atlasRes);
    const float2 uv = (float2(float(px), float(py)) + 0.5) * invRes;
    return traceStaticPointShadowNorm(staticPointOctDecode(uv));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint px0 = tid.x * 2u;
    const uint py = tid.y;
    if (px0 + 1u >= push.atlasRes || py >= push.atlasRes)
        return;

    const float n0 = bakeTexelNorm(px0, py);
    const float n1 = bakeTexelNorm(px0 + 1u, py);
    const uint lo = uint(round(saturate(n0) * 65535.0)) & 0xFFFFu;
    const uint hi = uint(round(saturate(n1) * 65535.0)) & 0xFFFFu;
    const uint idx = push.layerOffsetWords + py * (push.atlasRes / 2u) + tid.x;
    g_outPackedDepth[idx].packed = lo | (hi << 16u);
}
