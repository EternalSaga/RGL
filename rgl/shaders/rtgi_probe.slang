// rtgi_probe.slang —— RTGI 批 2 刀 4：启动期 ray query 命中探针的**元素契约**（可 import 的契约单元）。
//
// 【为什么单独一个文件，而不是把 struct 留在 rtgi_probe.comp.slang 里】
// 探针的输出 buffer 是 `RWStructuredBuffer<RtgiProbeHit>`——R3 闸门（`tools/check_shader_deps.py`）
// 要求任何 `StructuredBuffer<T>` 的元素类型 T **必须在反射生成契约类型集合内**，而入口单元
// （`*.comp.slang`）里的类型被 R3 的放行面**刻意排除**（导不进去 ⟹ R4 的 ArrayStride 探针结构性
// 不可达，见该脚本 R3 段「放行面 = 生成物 − 入口单元类型」）。唯一出路 = 契约 struct 住可 import
// 的 `.slang` + schema 登记 + 两侧吃生成物——样板 = `cull_tables.slang`，本文件逐字照那个形态走。
// 🔴 测试夹具 `tests/shaders/rt_hit.comp.slang` 用裸 struct 没撞上 R3，**不代表引擎侧能撞**：
// `tests/shaders/` 根本不在扫描面内。
//
// 【为什么字段全是标量而不是 float3 / float4】
// 同 `cull_tables.slang` 文件头【中心】那条：本仓全量 `-fvk-use-scalar-layout`，`float3` 的
// 尺寸/对齐是"编译器口径"而不是"契约声明"——一旦 SLANG_FLAGS 掉 flag，布局静默漂。显式标量把
// 24B / 16B 写进声明本身，掉 flag 时反射在 schema 交叉校验处 [FAIL]，而不是静默换布局。
//
// 【布局期望值的独立判据】
// 24 = 6×float、16 = float + 3×uint，全部 4B 对齐零 padding——期望值由
// `tests/test_rtgi_probe.cppm` 独立钉住（不抄 schema 也不抄生成物）。schema 只是提取清单 +
// 交叉校验：写错不会生成出错位的结构体，只会拒绝生成。

/// 一条主射线（24B，绝对空间）。origin 与 dir 都是**探针 CPU 侧生成**的（刀 4 的射线不来自
/// 光栅的 eyePos——🔴 TLAS 住绝对空间、光栅住相对空间的硬约束 → `docs/rtgi批2_场景TLAS.md` §1.6，
/// 刀 4b 吃光栅那份时才咬人）。dir 归一化 ⟹ 命中距离就是米。
struct RtgiProbeRay
{
    float originX;  // @0
    float originY;  // @4
    float originZ;  // @8
    float dirX;     // @12
    float dirY;     // @16
    float dirZ;     // @20
};

/// 一条射线的**命中事实**（16B）。🔴 这里只有命中事实、没有任何派发上下文/材质分支——
/// `docs/rtgi_plan.md` §8 末「路由无关签名规矩」：query 时代它是手动分发的 callee，
/// pipeline 时代原样成为 closest-hit 的 body（夹具 `rt_hit.comp.slang` 的 HitOut 同族形态，
/// 本探针砍掉刀 4 用不上的 geometryIndex / barycentrics / echoFlags）。
struct RtgiProbeHit
{
    float distanceT;      // @0 命中距离（dir 归一化 ⟹ 米）；miss = -1
    uint  hitKind;        // @4 0 = miss，1 = 三角形命中
    uint  instanceIndex;  // @8 TLAS **实例数组下标**（决定 A：= objectSlot；miss = 0xFFFFFFFF）
    uint  primitiveIndex; // @12 命中 BLAS 内的三角形序号（miss = 0xFFFFFFFF）
};
