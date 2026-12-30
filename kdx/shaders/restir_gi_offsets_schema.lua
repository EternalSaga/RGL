--!role schema shader
-- restir_gi_offsets_schema.lua
-- ReSTIR GI spatial 的**邻居偏移表**元素契约（restir_gi_offsets.slang 的 RestirNeighborOffset）
-- 经 C API 反射生成 C++ struct（generated/restir_gi_offsets_types_generated.cppm），
-- CPU 侧的表生成/尺寸算式与 GPU 侧的 `StructuredBuffer<RestirNeighborOffset>` 共用一份布局。
--
-- 🔴 **本表是「提取清单 + 交叉校验期望值」，布局真相源 = restir_gi_offsets.slang 的字段声明序**。
-- reflection_tool slang 子命令拿编译器实查的 size/字段偏移/字段类型与本表逐项比对，不等即
-- [FAIL] 中止生成（tools/generator.cppm::validateSlangVertexLayout）。写错本表只会拒绝生成，
-- 不会生成出错位的结构体。
--
-- 期望值 8 = 2×4 的**独立**判据在 tests/test_restir_gi.cppm（邻居偏移表那条用例：逐项读回
-- 两个分量、断言它们都落在单位圆盘内且不在 1/127 网格上 —— 元素若不是 8B 两项，
-- 整张表从第 1 项起就错位，那些断言当场红）。
--
-- 为什么必须走反射管线（而不是手写字节 + static_assert）：R4 闸门要求 StructuredBuffer 的
-- 元素类型在反射生成契约集合内，而 R7 禁新 ByteAddressBuffer ⟹ 进 schema 是唯一合法形态。
-- 完整理由 → restir_gi_offsets.slang 文件头（先例 = rtgi_surface_probe_schema.lua）。
return {
    vertexLayouts = {
        -- 一项邻居偏移：8B = 2×float，4B 对齐零 padding。分量口径（单位圆盘坐标、
        -- 为什么范围是 [−1, 1] 且不做整数量化）→ restir_gi_offsets.slang【字段口径】。
        {
            name = "RestirNeighborOffset",
            stride = 8,
            attributes = {
                { name = "offsetX", type = "float", offset = 0 },
                { name = "offsetY", type = "float", offset = 4 },
            },
        },
    },
}
