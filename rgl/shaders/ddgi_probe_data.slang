// ddgi_probe_data.slang —— DDGI **探针数据** buffer 的元素契约（16B，可 import 的 `.slang`）。
//
// ## 为什么要有这个文件（而不是直接 `StructuredBuffer<float4>`）
//
// 本项目的闸门 R4（`check_spirv_stride.py`）**逐处**要求 `StructuredBuffer<T>` 的元素类型在
// 反射契约集合内，而 R7 又禁新 `ByteAddressBuffer` ⟹ 合法形态只有「进 schema」这一条
// （原文与三条先例逐字见 `rtgi_probe_grid.slang` 那段【三条"标量记录也要进 schema"的契约】）。
// 本文件就是那条合法形态：字段声明序 = 布局真相源，`ddgi_probe_data_schema.lua` 是提取清单 +
// 交叉校验期望值，C++ 侧的 struct 由 `rgl_reflect_slang` 生成并自带 `sizeof`/逐字段 `offsetof`
// 的 static_assert（AGENTS 项目哲学第 2 条：人不算偏移）。
//
// ## 为什么契约必须住在**可 import** 的 `.slang` 而不是入口单元
//
// R3/R4 探针把契约类型 import 进去查布局，而 slang 的 `import` 把 `.` 当路径分隔符 ⟹
// `*.comp.slang` 这类入口单元**结构性不可达**（同一份理由逐字见 AGENTS §项目哲学第 2 条与
// `cmake/RglReflection.cmake` 里那三条 `rgl_reflect_slang` 的注释）。
//
// ## 字段口径（docs/ddgi_plan.md §3 表第三行）
//
//  · `offsetX/Y/Z` = relocation 偏移，**单位 = 一个 spacing**（不是米）。采样面与将来的
//    relocation pass 都按 `probePos + offset · spacing` 还原世界位置，所以偏移与体积一起缩放，
//    换网格分辨率不需要重烘这张表。
//    🔴 **M1-B 恒 0**（不做 relocation），但**读的一侧按偏移存在的形态写** —— M3 接
//    relocation 时只改生产者，采样面一个字不动（任务书红线）。
//  · `state` = 探针分类状态：0 = ACTIVE（会更新、可被采样）、1 = INACTIVE（整枚跳过）。
//    与参考实现 `RTXGI_DDGI_PROBE_STATE_*` 同值。🔴 **M1-B 恒 0**（不做 classification）。
//    存成 float 而不是 int：本 buffer 是 `float4` 形态的存储（图集之外的第二张探针级表），
//    与参考实现的 `probeData` 同型，也让「未初始化 = 0 = ACTIVE」是**安全**的默认。
//
// ## 生产者与消费者
//
//  · 生产者 = `Resources::ensureDdgiProbeSlot`（CPU 分配 + 清零，见 `vkresources_ddgi.cppm`）；
//  · 消费者 = `ddgi_sample.slang`（binding 55，剔除 INACTIVE、加偏移）、
//    `ddgi_blend_irradiance` / `ddgi_blend_distance`（binding 1，INACTIVE 的探针整枚不更新）。
//  三处吃**同一枚** descriptor heap 槽（第二个真相源的形态 = 两处各自分配同一份数据）。

/// 一枚探针的运行时状态。16B = 4×float，4B 对齐零 padding。
struct DdgiProbeData
{
    float offsetX;  // @0  relocation 偏移 / spacing（M1-B 恒 0）
    float offsetY;  // @4
    float offsetZ;  // @8
    float state;    // @12 0 = ACTIVE、1 = INACTIVE（M1-B 恒 0）
};                  // 16B

/// 状态常量（与参考实现 `RTXGI_DDGI_PROBE_STATE_*` 同值）。放这里而不是各 shader 写一遍：
/// 「INACTIVE 到底是几」是**契约**的一部分，三处消费者写错一处 = 那一处永不剔除，画面只是
/// 「探针没关掉」（无声）。
static const float kDdgiProbeStateActive = 0.0;
static const float kDdgiProbeStateInactive = 1.0;
