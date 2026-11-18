// ddgi_relocate.comp.slang —— DDGI 探针**启动期一次性** relocation + 简化 classification（M3 第一版）。
//
// ## 它治的是什么病（读数 → docs/ddgi_plan.md §8.14 之后的用户机位诊断）
//
// 探针体积是**规则网格**，它不知道几何表面在哪。出厂 16×8×16 的网格里有 101/2048 枚探针
// （4.93%）**整枚辐照度恒 0**，且严格只落在最低三层（层 0 = 22.7%、层 1 = 10.2%、层 2 = 6.6%、
// 层 3 以上 = 0%），成簇贴在贴地机位的脚下与正前方 —— 砖墙下半部「平滑压到全黑」就是三线性
// 插值吃到这批 0 的结果。它们恒 0 的机制是两条叠在一起：
//  · `ddgi_blend_irradiance` 判 `probeInGeometry` 后**整枚跳过**（不写 `g_out`）；
//  · 而「跳过」的语义是「保持历史」，首帧初始化之后历史从 0 起 ⟹ **保持 0 = 永久 0**，
//    这就是为什么它不随帧消退（帧 640 仍在）。
//
// ## 本 pass 做的事：把探针从几何里挪出去，挪不动的就判死
//
// 逐字照参考实现 `RTXGI-DDGI/rtxgi-sdk/shaders/ddgi/ProbeRelocationCS.hlsl:195-225` 的三支，
// 加 `ProbeClassificationCS.hlsl` 的**一条**简化分类（背面比例 → INACTIVE）。两处刻意与参考不同：
//
//  1. **射线自己发**，不读 RayData。参考跑在每帧、吃上一帧的 ray data；本 pass 是**启动期一次性**
//     （场景静态），那时还没有任何 ray data。代价 = 每探针 `iterations+1` 轮 × 32 条固定射线。
//     因此背面距离**直接用 `CommittedRayT()` 的原始 hitT**，不经参考那条 `-hitT*0.2` 的
//     ray data 编码（那条编码是它存进纹理时的有损压缩，读回来要 `*-5` 还原——我们没这一层）。
//  2. **偏移单位 = 一个 spacing**，不是米。本项目 `DdgiProbeData.offsetX/Y/Z` 的契约
//     （`ddgi_probe_data.slang` 头注释）写的是 spacing 单位，采样侧按 `probePos + offset·spacing`
//     还原；参考存的是世界米。所以本文件里读出来先 `·spacing` 变世界量、写回前再 `/spacing`。
//     上限判据 `dot(newOffsetWorld/spacing, …) < maxOffsetSq` 因此**天然就是**参考那条椭球判据。
//
// ## 为什么是启动期一次性、不做成图内 pass
//
// 图预检要求每条 compute pass 至少写一张 **image**，而本 pass 只写 buffer ⟹ 做成图内 pass 要么
// 骗过预检（把判据变成装饰）要么白造一张图。场景静态 ⟹ 启动期跑一次就够（自带 CB + submit +
// waitIdle，先例 `rtgi_bake` / `rtgi_probe_grid`）。**动态几何刷新与 temporal relocation 是另一条债。**
//
// ## 与消费者的接缝
//
//  生产者 = 本 pass（唯一写 `g_probeData` 的地方）；消费者 = `ddgi_trace`（射线原点加偏移，
//  M3 本刀接）、`ddgi_sample` / `ddgi_irradiance_core`（采样侧早就读 offset + 剔 INACTIVE）、
//  `ddgi_blend_*`（INACTIVE 整枚不更新）。三处吃**同一枚** descriptor heap 槽（`Resources::
//  ensureDdgiProbeSlot`），本 pass 不另建第二份 buffer。
//
// ## 第一版**没做**的（别读成已做）
//
//  · 参考的 **voxel-plane 分类**（把 INACTIVE 探针标记成「哪个面片可用」供采样侧回落）没抄
//    ⟹ 某个采样角的 8 枚邻居**全 INACTIVE** 时 `sumW = 0` 仍返回 0，可能留小黑块。先测，
//    残留大再补，不在本刀偷加。
//  · 动态刷新（几何变了不重跑）、temporal relocation（每帧小步挪）都没做。

import ddgi_volume;      // ddgiProbeWorldPos（网格坐标 → RT 原点空间的世界位置）
import ddgi_rays;        // ddgiRayDirection（与 trace / 两条 blend **同一份**方向集）
import ddgi_probe_data;  // DdgiProbeData + kDgiProbeState* 常量

/// relocation 的推送参数。全字段 4B（uint/int/float 混排但同宽）⟹ scalar block layout 下
/// 零 padding；布局由 `compute_push_types_generated` 自带 static_assert 钉住，此处不写数字。
struct DdgiRelocatePush
{
    uint  probeCount;             // 探针总数（= dispatch 上界守卫，也是 g_probeData 长度）
    uint  raysPerProbe;           // 方向集分母（出厂 256）；本 pass 只取前 numRaysFixed 条
    uint  numRaysFixed;           // 固定不旋转的前缀长度（出厂 32）= 本 pass 每轮的射线数
    uint  iterations;             // 移动轮数（参考默认 3）
    float centerRtX;              // 体积中心（**RT 原点空间**，与 TLAS 同原点）
    float centerRtY;
    float centerRtZ;
    float spacingX;               // 格间距（世界单位）；偏移单位就是它，见文件头第 2 条
    float spacingY;
    float spacingZ;
    int   countsX;                // 网格计数（探针线性号 ↔ 网格坐标的换算，同 trace）
    int   countsY;
    int   countsZ;
    float minFrontfaceDistance;   // 探针到正面的最小间距（世界单位）。🔴 尺度见 CPU 侧注释：
                                  //   参考默认 1.0 是**米**，本项目世界半径 1.1626 单位 ≈ 30 m，
                                  //   直接抄 1.0 = 每枚探针都被判「太靠近表面」而狂挪
    float backfaceThreshold;      // 背面射线占比阈值（参考默认 0.25），超过即判在几何体内
    float maxOffsetSq;            // 偏移椭球上限（参考 0.45² = 0.2025，单位 = spacing²）
    float tMax;                   // 射线远界（与 trace 同口径，不用 1e27 哨兵，理由见 trace 文件头）
};

[[vk::binding(0, 0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1, 0)]] RWStructuredBuffer<DdgiProbeData> g_probeData;

[[vk::push_constant]] DdgiRelocatePush push;

/// 自交地板：与 trace `kTraceTMin`、烘焙 `kGridTMin` 同一个 1mm 口径。relocation 面对的正是
/// 「探针在几何体内」这种位置，没有地板会立刻命中自己出发的那个面 ⟹ 每轮都判「背面就在 0.0001」
/// ⟹ 挪不动 + 永远 INACTIVE。
// 🔴 尺度裁决 = **米**（0.001 = 1 mm，本意如此；归一前实际是 10 cm）。判定全文与「为什么不改成 sceneRadius 比例」
//    → `rtgi_probe.comp.slang::kProbeTMin` 那条（本族 10 枚 tMin 的权威位）。
static const float kRelocateTMin = 0.1;   // 本族 tMin = 0.1 m（权威位 rtgi_probe.comp.slang::kProbeTMin）
/// 「本轮没有任何一支射线命中」的哨兵（照参考的 1e27，不用 FLT_MAX：后面要参与加法与比较）。
static const float kRelocateSentinel = 1e27f;

[numthreads(32, 1, 1)]
void main(uint tid : SV_DispatchThreadID)
{
    if (tid.x >= push.probeCount)
        return;
    const int probeIndex = int(tid.x);

    // 探针线性号 → 网格坐标。逐字同 `ddgi_trace`（同一套铺法，两处各写一份就是第二个真相源）。
    const int3 counts = int3(push.countsX, push.countsY, push.countsZ);
    const int band = counts.x * counts.y;
    const int3 coord = int3(probeIndex % counts.x, (probeIndex / counts.x) % counts.y,
        probeIndex / band);
    const float3 centerRt = float3(push.centerRtX, push.centerRtY, push.centerRtZ);
    const float3 spacing = float3(push.spacingX, push.spacingY, push.spacingZ);
    const float3 basePos = ddgiProbeWorldPos(coord, centerRt, spacing, counts);

    // 契约单位换算（文件头第 2 条）：buffer 里是 spacing 单位，三支逻辑要的是世界量。
    DdgiProbeData data = g_probeData[probeIndex];
    float3 offsetWorld = float3(data.offsetX, data.offsetY, data.offsetZ) * spacing;

    // 本 pass 只看固定方向前缀：旋转段每帧变，拿它做启动期判据 = 结论随帧号漂（relocation
    // 必须是确定的）。参考同式：numRays = min(probeNumRays, NUM_FIXED_RAYS)。
    const int numRays = int(min(push.raysPerProbe, push.numRaysFixed));
    const float4 noRotation = float4(0.0, 0.0, 0.0, 1.0);

    // 循环 `iterations` 轮做移动，**再多跑一轮**（it == iterations）只统计不移动 —— 那一轮的
    // 背面占比就是最终位置上的分类依据（任务书口径）。统计代码因此只有一份，不会与移动段漂开。
    float state = kDdgiProbeStateActive;
    for (uint it = 0u; it <= push.iterations; ++it)
    {
        const float3 probePos = basePos + offsetWorld;

        int closestBackfaceIndex = -1;
        int closestFrontfaceIndex = -1;
        int farthestFrontfaceIndex = -1;
        float closestBackfaceDistance = kRelocateSentinel;
        float closestFrontfaceDistance = kRelocateSentinel;
        float farthestFrontfaceDistance = 0.0;
        float backfaceCount = 0.0;

        for (int r = 0; r < numRays; ++r)
        {
            RayDesc rd;
            rd.Origin = probePos;
            rd.Direction = ddgiRayDirection(uint(r), push.raysPerProbe, push.numRaysFixed,
                noRotation);
            rd.TMin = kRelocateTMin;
            rd.TMax = push.tMax;

            RayQuery<RAY_FLAG_NONE> q;
            q.TraceRayInline(g_tlas, 0u, 0xFFu, rd);
            q.Proceed();
            if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
                continue;  // 打空：既不是正面也不是背面，不进任何一支统计

            // 🔴 原始 hitT，不经 ray data 的 `-hitT*0.2` 编码（本 pass 没有 ray data 这一层）。
            const float hitT = q.CommittedRayT();
            if (!q.CommittedRayFrontFace())
            {
                backfaceCount += 1.0;
                if (hitT < closestBackfaceDistance)
                {
                    closestBackfaceDistance = hitT;
                    closestBackfaceIndex = r;
                }
            }
            else if (hitT < closestFrontfaceDistance)
            {
                closestFrontfaceDistance = hitT;
                closestFrontfaceIndex = r;
            }
            else if (hitT > farthestFrontfaceDistance)
            {
                farthestFrontfaceDistance = hitT;
                farthestFrontfaceIndex = r;
            }
        }

        const float backfaceRatio = backfaceCount / float(numRays);
        if (it == push.iterations)
        {
            // 最终位置：只定 state。INACTIVE 的消费者是「blend 整枚不更新 + 采样侧剔除」，
            // 挪不动的探针判死比留着一枚恒 0 的活探针好（后者会被三线性当成 0 混进来）。
            state = backfaceRatio > push.backfaceThreshold ? kDdgiProbeStateInactive
                                                          : kDdgiProbeStateActive;
            break;
        }

        float3 fullOffset = float3(kRelocateSentinel, kRelocateSentinel, kRelocateSentinel);
        if (closestBackfaceIndex != -1 && backfaceRatio > push.backfaceThreshold)
        {
            // ① 认定在几何体内：沿最近背面方向退到那个面之外，再留半个最小正面间距。
            const float3 dir = ddgiRayDirection(uint(closestBackfaceIndex), push.raysPerProbe,
                push.numRaysFixed, noRotation);
            fullOffset = offsetWorld
                + dir * (closestBackfaceDistance + push.minFrontfaceDistance * 0.5);
        }
        else if (closestFrontfaceDistance < push.minFrontfaceDistance)
        {
            // ② 离正面太近：朝**最远**正面方向挪，但先确认那个方向不会把最近正面也拉近。
            if (farthestFrontfaceIndex != -1 && closestFrontfaceIndex != -1)
            {
                const float3 nearDir = ddgiRayDirection(uint(closestFrontfaceIndex),
                    push.raysPerProbe, push.numRaysFixed, noRotation);
                const float3 farDir = ddgiRayDirection(uint(farthestFrontfaceIndex),
                    push.raysPerProbe, push.numRaysFixed, noRotation);
                if (dot(nearDir, farDir) <= 0.0)
                {
                    // 保证不穿过最远那个正面（挪过头会跑到墙另一侧，比原地更糟）。
                    fullOffset = offsetWorld + farDir * min(farthestFrontfaceDistance, 1.0);
                }
            }
        }
        else if (closestFrontfaceDistance > push.minFrontfaceDistance)
        {
            // ③ 哪儿都不挨：往零偏移回退，能回多少回多少（不越过零）。
            const float moveBackMargin = min(closestFrontfaceDistance
                - push.minFrontfaceDistance, length(offsetWorld));
            if (moveBackMargin > 0.0 && length(offsetWorld) > 0.0)
                fullOffset = offsetWorld + normalize(-offsetWorld) * moveBackMargin;
        }

        // 椭球上限（参考同式）：normalized 就是「新偏移换算回 spacing 单位」，所以这条判据
        // 与参考的 `fullOffset / probeSpacing` 逐字同形，无需为本项目的单位口径改写。
        const float3 normalized = fullOffset / spacing;
        if (dot(normalized, normalized) < push.maxOffsetSq)
            offsetWorld = fullOffset;
    }

    // 写回：世界量 → spacing 单位（契约单位，见文件头第 2 条）。
    data.offsetX = offsetWorld.x / spacing.x;
    data.offsetY = offsetWorld.y / spacing.y;
    data.offsetZ = offsetWorld.z / spacing.z;
    data.state = state;
    g_probeData[probeIndex] = data;
}
