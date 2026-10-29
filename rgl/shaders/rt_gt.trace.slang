// rt_gt.trace.slang —— GT 离线参考路径追踪刀 6-A：RT pipeline 派发路径的三入口（一个模块）。
//
// 【本文件存在的唯一理由 = 独立性，不是性能】
// 实时三形式的原语是 `ray_query`（`docs/rtgi_plan.md` 拍板 ⑤，该裁决对实时侧照旧有效）。
// GT 若也走 ray_query，**「原语本身有 bug」这一整类错误对拍是看不见的**——两侧同错、差值恒零、
// 判据永远绿。`docs/rtgi_gt_参考路径追踪.md` §4 把「弹射 / 采样 / MC 权重」列为 🔴 必须独立实现，
// 而派发机制是这套独立性最外层的一环。pipeline（raygen / closest-hit / miss）与 query 在驱动里
// 是两条不同的代码路径，这正是要的交叉验证。
// ⟹ **本文件与 `rtgi_probe.comp.slang` 的关系是「同一批射线、同一份命中事实契约、两条派发路径」**，
// 不是重复实现：射线吃 `rtgi_probe.cppm` 导出的 `probeRayBasis` / `probeRayAt`（CPU 侧同一份函数，
// 两个消费者），命中事实写 `RtgiProbeHit`（同一份反射契约）。
//
// 【为什么一个模块三个入口点，而不是三个文件】
// 三处共享同一个 payload struct（`TraceRay` 的 payload 类型必须在 raygen 与两个 hit 入口之间
// 逐字节一致，否则是未定义行为）。放一个文件里 = 那个一致性由**类型系统**保证；拆三个文件 = 变成
// 三个文件各自 import 同一个契约、靠人核对。合法依据：Vulkan 里「一个模块只能有一个入口点」那条
// VUID 只挂 graphics pipeline（`VUID-VkGraphicsPipelineCreateInfo-module-06758`），
// RT pipeline 的 stage 相关 VUID（03425 / 06899）只约束 stage 位取值，不约束模块入口数。
//
// 【与 plan §8「路由无关签名规矩」的兑现关系】
// 那条规矩要求命中着色只有一份 `.slang`、入参是**命中事实**不是派发上下文。本刀的 closest-hit
// 只写 `RtgiProbeHit` 那四个字段（t / TLAS 实例下标 / BLAS 内三角形序号），**一个材质都不读**——
// 所以它现在就是那份唯一着色，二期接纹理时往 closest-hit 里长，raygen 不动。
//
// 【命名】文件名带 `.trace.` 点段 = 本仓既有的「入口单元」约定（`*.comp.slang` 同族）。
// `tools/check_spirv_stride.py` 的判据是通用的 `if "." in module`（不是枚举 comp/mesh/task），
// 故本文件的 struct 自动落进「探针不可达」那一档，不需要给 checks 开新例外。

import rtgi_probe;  // RtgiProbeRay / RtgiProbeHit（与 ray query 路径同一份契约，不另造）

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 🔴 字段名与 `rtgi_probe.comp.slang` 的 `RtgiProbePush` 同名同义（tMax / rayFlags），
/// 两档派发路径的这些参数必须给同一个值，否则对拍比的就不是同一件事。
struct RtGtTracePush
{
    uint  rayCount;  // 本批射线条数（= dispatch width 上界；超出者本入口不写任何输出）
    float tMax;      // 射线远界（= camera.lua 的 far，与探针同源）
    uint  rayFlags;  // VkRayFlagsKHR 位图（恒 0 = NONE，同探针不赌绕序；逐条传入便于做分辨器）
};

/// `TraceRay` 的 payload（16B）。
/// 🔴 字段序与 `RtgiProbeHit` 一致不是审美：payload 在 hit 入口与 raygen 之间按值传递，
/// 两侧由同一个模块编译 ⟹ 布局一致性免费；写成不同序则没有任何东西会响。
struct RtGtHitPayload
{
    float distanceT;      // miss 时由 miss 入口写 -1
    uint  hitKind;        // 0 = miss，1 = 三角形命中（与 RtgiProbeHit 同哨兵约定）
    uint  instanceIndex;  // TLAS **实例数组下标**（见下方 closest-hit 的 🔴 注释）
    uint  primitiveIndex; // 命中 BLAS 内的三角形序号
};

[[vk::binding(0)]] RaytracingAccelerationStructure g_tlas;
[[vk::binding(1)]] StructuredBuffer<RtgiProbeRay> g_rays;
[[vk::binding(2)]] RWStructuredBuffer<RtgiProbeHit> g_hits;

[[vk::push_constant]] RtGtTracePush push;

/// 1mm 防自交地板：逐字同 `rtgi_probe.comp.slang::kProbeTMin`（那条射线的 t 起点若从 0 起算，
/// 起点所在的那枚三角形会自己挡住自己）。⚠ 闭式侧从 t=0 起算，这个语义差已在
/// `tools/imgqa/rtgi_closed_form.cpp` 记账，两档派发路径必须共用同一个地板值。
static const float kGtTMin = 0.001;

/// 三角形命中：只写**命中事实**。
/// 🔴 `InstanceIndex()` 取的是 **TLAS 实例数组下标**，与探针侧 `CommittedInstanceIndex()` 同语义
/// （不是 `instanceCustomIndex`——刀 3 把 customIndex 恒置 0，所以两者同值的"误读永远看不出来"
/// 形态被刻意排除，见 `rtgi_probe.comp.slang` 同处注释）。这条是整条对拍的承重墙：
/// 两侧若一个读 TLAS 下标、一个读 customIndex，闭式侧会拿到一个"看起来合理但指错几何"的序号。
[shader("closesthit")]
void gtClosestHit(inout RtGtHitPayload payload, BuiltInTriangleIntersectionAttributes attrs)
{
    payload.distanceT = RayTCurrent();
    payload.hitKind = 1u;
    payload.instanceIndex = InstanceIndex();
    payload.primitiveIndex = PrimitiveIndex();
}

/// 未命中：写与探针完全相同的 miss 哨兵（miss = -1 / 0 / 0xFFFFFFFF / 0xFFFFFFFF）。
/// 🔴 哨兵必须逐位同探针侧——闭式侧判「miss」读的就是这四个值，任一位不同会被读成"两侧对不上"。
[shader("miss")]
void gtMiss(inout RtGtHitPayload payload)
{
    payload.distanceT = -1.0;
    payload.hitKind = 0u;
    payload.instanceIndex = 0xFFFFFFFFu;
    payload.primitiveIndex = 0xFFFFFFFFu;
}

/// 一线程一条射线（与探针的「一线程一探针」同构 ⟹ 确定性：同一输入逐位同结果，
/// `writeIfChanged` 的"内容没变不重写"才成立）。
/// 本刀**不做弹射**：raygen 发一条主射线、把命中事实原样落盘。弹射与 SH 求积是 6-B，
/// 判据也在那一刀（先让"同一批射线、两条派发路径打的命中逐位一致"这件事红或绿，
/// 再往上叠传输模型——否则红了分不清是派发错还是传输错）。
[shader("raygeneration")]
void main()
{
    const uint i = DispatchRaysIndex().x;
    if (i >= push.rayCount)
        return;

    const RtgiProbeRay r = g_rays[i];
    RayDesc rd;
    rd.Origin = float3(r.originX, r.originY, r.originZ);
    rd.Direction = float3(r.dirX, r.dirY, r.dirZ);  // CPU 侧已归一化 ⟹ RayTCurrent() 即米
    rd.TMin = kGtTMin;
    rd.TMax = push.tMax;

    RtGtHitPayload payload;
    payload.distanceT = -1.0;
    payload.hitKind = 0u;
    payload.instanceIndex = 0xFFFFFFFFu;
    payload.primitiveIndex = 0xFFFFFFFFu;

    // SBT 索引：命中组只有 1 条（offset 0）、miss 记录只有 1 条（missIndex 0）。
    // 表本身的布局（三段各自一枚 buffer、region offset 恒 0）的理由 → `rt_gt_impl.cppm` 的 SBT 段。
    TraceRay(g_tlas, RAY_FLAG_NONE, 0xFFu, 0u, 0u, 0u, rd, payload);

    RtgiProbeHit o;
    o.distanceT = payload.distanceT;
    o.hitKind = payload.hitKind;
    o.instanceIndex = payload.instanceIndex;
    o.primitiveIndex = payload.primitiveIndex;
    g_hits[i] = o;
}
