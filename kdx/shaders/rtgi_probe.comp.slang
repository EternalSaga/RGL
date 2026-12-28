// rtgi_probe.comp.slang —— RTGI 批 2 刀 4：引擎里第一个真的追射线的 pass（启动期一次性探针）。
//
// 吃刀 3 建好的 TLAS，逐条追 CPU 侧生成的主射线，输出**命中事实**（不是颜色）——
// 范围改判与交付形态 → `git:docs/rtgi批2_场景TLAS.md` §1.7。与夹具 `tests/shaders/rt_hit.comp.slang`
// 的差别只有三处：绑定走引擎的 descriptor heap + shader object（夹具刀 2 已实测该通路，TC4/TC5）、
// 元素类型住可 import 的 `rtgi_probe.slang`（R3 闸门，夹具不在扫描面才躲过）、射线由 CPU 生成
// （射线由 CPU 生成——债-164 起与 TLAS 同在 **RT 原点空间**：装配层减好 rtOrigin 再上传，
// 本文件不做任何原点加法/减法；空间事实 → §1.6，落盘那份由 C++ 边界加回绝对空间）。
//
// 🔴 **VkRayFlagsKHR 的权威值**（本环境的 Vulkan 头**根本不声明**这个枚举，`docs/rtgi批1_加速
// 结构装配.md` §2b 从 slang 侧实测）：NONE=0 / FORCE_OPAQUE=1 / CULL_FRONT=0x20 / CULL_BACK=0x10。
// 位图由 C++ 侧经 push 传入（本文件只当 uint 用）。**把 CULL_BACK 写成 0x1 的症状是"剔除完全
// 没发生"，不报错、不出声**——刀 4 首版取 NONE（两侧面都可命中）：最近命中仍是第一层表面，
// 与绕序约定解耦（探针判"打没打中"，不该同时赌绕序）。
//
// 布局契约（stride/偏移）只在 `rtgi_probe.slang` + `rtgi_probe_schema.lua` 声明一次，两侧吃
// 反射生成物；本文件里一个字节数都不写。

import rtgi_probe;  // RtgiProbeRay / RtgiProbeHit（可 import 的契约单元）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// tMax 与 rayFlags 走 push 而不是编译期常量：换查询深度/换剔除档不需要重编 SPV，而**值**由
/// C++ 侧单点给出（rayFlags 的权威位图见文件头，那份注释是它唯一的"定义"处）。
struct RtgiProbePush
{
    uint  pixelWidth;   // 探针网格宽（射线数组按 row-major 铺，dispatch 上界 = width*height）
    uint  pixelHeight;  // 探针网格高
    float tMax;         // 射线远界（= 相机 far，米）
    uint  rayFlags;     // VkRayFlagsKHR 位图（权威值见文件头；首版恒 0 = NONE）
};

// TMin 是本文件私有的数值地板（防自相交）。CPU 侧不消费它（闭式判据从 t=0 起算），所以它
// **不是**两侧契约常数。
// 🔴 **尺度裁决（本族 10 枚 tMin 的权威位，其余 9 处各带一行指回这里；2026-11-17 世界单位归一
//    到米 + 实测修正，`docs/world_units_plan.md` §6.3）**：判定 = **米（绝对世界长度），取 0.1 m**。
//    这个值不是新拍的：旧 1:100 微缩世界里 `0.001 单位` 的实际物理长度就是 **10 cm**，而那一档的
//    GI 读数（W 机位进尾前 dcr 0.020236 / 交付面 0.018198、beauty 差 0.6%）是本链的调参基准。
//    归一后先按"1 mm 本意"留 0.001，实测**自交**：`rtgi_fixed` dcr 掉到 0.004809（−76%）、
//    面均值 −19%；单变量回 1 cm 只回一半（0.008666），回 10 cm 才逐项回到基线（0.020058 /
//    0.018334，均值 −2.3%）⟹ 1 mm 在 174 m 场景的 float32 顶点/重建精度下挡不住自交，
//    不是"更严格"，是**失效**。
//    ⚠ 为什么不绑 sceneRadius：自交的病因是「射线原点与出发三角共面」，尺度由浮点精度/顶点
//      量化决定（本景 174 m 下约 10 cm 量级）；绑 sceneRadius 会让同精度的大场景地板虚高。
//      对照组 = `rtao.frag` 的 `kAoTMinFraction = 0.05`（防的是远界哨兵，病因不同，别互抄）。
//    🔴 换场景量级（>10×）要重测：判据 = 进尾前 dcr / beauty 与基线一致 + 无贴面黑点/漏光。
static const float kProbeTMin = 0.1;

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RtgiProbeRay> g_rays;
[[vk::binding(2)]] RWStructuredBuffer<RtgiProbeHit> g_hits;

[[vk::push_constant]] RtgiProbePush push;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    const uint p = tid.x;
    if (p >= push.pixelWidth * push.pixelHeight)
        return;

    const RtgiProbeRay r = g_rays[p];
    RayDesc rd;
    rd.Origin = float3(r.originX, r.originY, r.originZ);
    rd.Direction = float3(r.dirX, r.dirY, r.dirZ);  // CPU 侧已归一化 ⟹ CommittedRayT() 即米
    rd.TMin = kProbeTMin;
    rd.TMax = push.tMax;

    // RAY_FLAG_NONE 编译期档 + 逐条 rayFlags 运行时位图（两者按 OR 合并，DXR 语义同款）——
    // 剔除标志**逐条传入**而不是编译期常量：夹具 Q5 的分辨器形态（同一次构建能拿两档对照）。
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_tlas, push.rayFlags, 0xFFu, rd);
    q.Proceed();

    RtgiProbeHit o;
    o.distanceT = -1.0;
    o.hitKind = 0u;
    o.instanceIndex = 0xFFFFFFFFu;
    o.primitiveIndex = 0xFFFFFFFFu;

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        o.hitKind = 1u;
        o.distanceT = q.CommittedRayT();
        // 🔴 CommittedInstanceIndex() 返回的是 **TLAS 实例数组下标**、不是 instanceCustomIndex
        // （夹具 Q3 的分辨器读数；刀 3 因此把 customIndex 恒置 0，两者同值的"误读永远看不出来"
        // 形态被刻意排除）。决定 A ⟹ 本下标就是 objectSlot，可直接查 ObjectDraw。
        o.instanceIndex = q.CommittedInstanceIndex();
        o.primitiveIndex = q.CommittedPrimitiveIndex();
    }

    g_hits[p] = o;
}
