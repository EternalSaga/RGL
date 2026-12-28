// rtgi_di_visibility.slang —— ReSTIR DI 可见性射线的**唯一实现**（零绑定纯函数 leaf 模块）。
//
// ## 为什么单独成模块（判据 = 职责边界，不是行数）
//
//   · 本文件只回答「从 origin 沿 dir 追到 tMax，这个样本看不看得见」——纯函数，不声明
//     任何 binding（TLAS 由调用方作参数传入），不认识 pass / reservoir / 策略块。
//   · 两个消费者（`rtgi_di_initial.comp.slang` 的样本有效性射线、`rtgi_di_final.comp.slang`
//     的 final 可见性射线）必须**同源**：两边各写一份的结果是 initial 用 `RAY_FLAG_NONE`
//     且不跳过灯具 ownerSlot，而 final 跳过 —— 首帧约 80% 像素的样本被灯罩自遮挡杀掉，
//     产生剧烈椒盐噪点。收成一份后「跳不跳、怎么跳」只剩这一处。
//
// ## 单步硬件快路径（灯具实例掩码，TLAS 侧过滤）
//
//   · 两种射线掩码与 C++ 侧 `rtgi_tlas_desc.cppm` 的 `kTlasMask*` 同值（SSOT）：
//     `0xFF` = 全部实例；`0xFD`（bit1=0）= 跳过带 bit1 的自发光灯具实例。
//   · 灯具实例（`Light::ownerSlot` 命中的 MeshRef 槽）在 TLAS 里用 `instanceMask = 0x02`
//     （仅 bit1=1）标记 ⟹ 射线掩码 `0xFD` 在**硬件遍历层**直接跳过灯具自身，不必再对全场景
//     开 `RAY_FLAG_FORCE_NO_OPAQUE` 把 ~99% 不透明几何也退化成 shader 候选循环。
//   · 射线 flags = `FORCE_OPAQUE | ACCEPT_FIRST_HIT_AND_END_SEARCH`（0x5）：首个命中即终止、
//     不透明命中照常 commit ⟹ 单步 `q.Proceed()` 足够，删掉 `while (q.Proceed())` 与候选遍历。
//
// 近端 `tMin`、远端 `tMax` 由调用方给（initial 的 `kDiRayTMin` 与 final 的 `kDiRayTMin`
// 同量级；点光 tMax = dist − tMin，方向光 = 1e7）。

static const uint kDiVisibilityMaskAll = 0xFFu;
static const uint kDiVisibilityMaskSkipFixtures = 0xFDu;
static const uint kDiRayFlagsOpaqueTerminate = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH;

/// DI 可见性射线（唯一实现）。
/// @param tlas         要追的加速结构（调用方传入其绑定；本模块零 binding）
/// @param origin       射线起点（TLAS 空间；调用方负责 `sceneToRtSpace(P)`）
/// @param dir          单位方向（指向灯）
/// @param tMin         近端裁剪（自交由它挡）
/// @param tMax         远端（点光到灯位前 − ε；方向光 = 远处假点距离）
/// @param skipInstance 要跳过的实例下标（`0xFFFFFFFFu` = 不跳过、全实例掩码；否则用
///                     `0xFD` 掩码在 TLAS 硬件层跳过自发光灯具实例）
/// @return 1.0 = 可见（未命中遮挡），0.0 = 被遮挡
float diTraceVisibilityRay(RaytracingAccelerationStructure tlas, float3 origin, float3 dir,
    float tMin, float tMax, uint skipInstance)
{
    RayDesc rd;
    rd.Origin = origin;
    rd.Direction = dir;
    rd.TMin = tMin;
    rd.TMax = tMax;
    const uint mask = (skipInstance == 0xFFFFFFFFu)
        ? kDiVisibilityMaskAll
        : kDiVisibilityMaskSkipFixtures;
    RayQuery<kDiRayFlagsOpaqueTerminate> q;
    q.TraceRayInline(tlas, kDiRayFlagsOpaqueTerminate, mask, rd);
    q.Proceed();
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : 1.0;
}
