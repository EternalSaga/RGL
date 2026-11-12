// restir_gi_offsets.slang —— ReSTIR GI spatial 的**邻居偏移表**元素契约（8B，可 import 的 `.slang`）。
//
// ## 为什么要有这个文件（而不是直接 `StructuredBuffer<float2>`）
//
// 本项目的闸门 R4（`check_spirv_stride.py`）**逐处**要求 `StructuredBuffer<T>` 的元素类型在
// 反射契约集合内，而 R7 又禁新 `ByteAddressBuffer` ⟹ 合法形态只有「进 schema」这一条
// （原文与三条先例逐字见 `rtgi_probe_grid.slang` 那段【三条"标量记录也要进 schema"的契约】）。
// 本文件就是那条合法形态：字段声明序 = 布局真相源，`restir_gi_offsets_schema.lua` 是提取清单 +
// 交叉校验期望值，C++ 侧的 struct 由 `rgl_reflect_slang` 生成并自带 `sizeof` / 逐字段 `offsetof`
// 的 static_assert（AGENTS 项目哲学第 2 条：人不算偏移）。
//
// 顺带把一件本来会分三处抄的事收成一处：这张表的元素布局此前会同时出现在
// ① shader 的 `StructuredBuffer<float2>`、② C++ 的生成函数返回类型、③ buffer 尺寸算式里的
// `sizeof`。有了生成物，②③ 吃同一个类型，而 R4 现场编探针量 SPIR-V 的 `ArrayStride` 与
// C++ `sizeof` 对账 ⟹ "GPU 从元素 1 起逐元素错位读"那一类静默错有了机器判据。
//
// ## 为什么契约必须住在**可 import** 的 `.slang` 而不是入口单元
//
// R3/R4 探针把契约类型 import 进去查布局，而 slang 的 `import` 把 `.` 当路径分隔符 ⟹
// `*.comp.slang` 这类入口单元**结构性不可达**（同一份理由逐字见 AGENTS §项目哲学第 2 条与
// `cmake/RglReflection.cmake` 里那几条 `rgl_reflect_slang` 的注释）。
//
// ## 为什么只有 struct、没有 `StructuredBuffer` 声明，也没有表本体
//
// 与 `cull_tables.slang` 同一条理由：binding 号属于消费者（本表只被 `restir_spatial.comp.slang`
// 的 binding 13 吃），声明一旦共享就撞不上"以后第二个消费者用别的号"。而**表本体**（8192 项的
// 数值）不住在这里 —— 它是 CPU 侧生成的运行期数据（`rtgi_restir_offsets.cppm::makeRestirNeighborOffsets`），
// 本模块只拥有"一项长什么样"。
//
// ## 🔴 为什么是**两个标量**而不是一个 `float2`
//
// 本仓全量带 `-fvk-use-scalar-layout`，`float2` 在该口径下的 size/align **可**凑出 8B，但那是
// "编译器口径"而不是"契约声明"——一旦 `SLANG_FLAGS` 掉掉 flag（R4 的常驻检测项之一），元素步长
// 就可能换档而构建全绿。显式两个标量把 8B 写进声明本身，掉 flag 时反射会在 schema 交叉校验处
// [FAIL]，而不是静默换布局（先例逐字 = `cull_tables.slang` 的【中心为什么写成三个 float】）。
//
// ## 字段口径
//
// 两个分量都是**归一化圆盘坐标**：由 CPU 侧的 plastic-number 低差异序列生成、按 `int8` 量化
// （= 标准把这张表存成 RG8_SNORM 再让 GPU 除 127 读回来的那个值）。有效范围因此不是 `[-0.5, 0.5]`
// 而是 `[-125/127, 125/127]`（标准那两个常数 `R = 250` 与 `/127` 不配对，圆盘被放大约 2 倍）。
// 完整等价性论证与"为什么不修正它" → `rtgi_restir_offsets.cppm` 的 `makeRestirNeighborOffsets` 文件头。
// 本文件不重述那些，只钉布局。

/// 一项邻居偏移（`g_neighborOffsets` 的元素，8B = 2×float，4B 对齐零 padding）。
/// 消费点：`restir_spatial.comp.slang::neighborPixel` 把它乘 `push.samplingRadius` 后
/// **向零截断**成整数像素下标（截断而非四舍五入 = 标准 `int2(float2 * radius)` 的行为）。
struct RestirNeighborOffset
{
    float offsetX;  // @0 归一化横向偏移（有效范围见文件头【字段口径】）
    float offsetY;  // @4 归一化纵向偏移
};                  // 8B

// ⚠ 本模块**只有布局**，没有表项数 / 掩码这类常量。理由：反射管线只提 struct 布局，
//   `static const` 进不了 C++ ⟹ 在这里写一份就是造出**第三份**声明（shader 的
//   `kNeighborOffsetMask` 与 C++ 的 `kRestirNeighborOffsetMask` 已经是两份，两份的一致性
//   由 `tests/test_restir_gi.cppm` 的源树对账钉住；第三份没有新判据，只有新的漂法）。
