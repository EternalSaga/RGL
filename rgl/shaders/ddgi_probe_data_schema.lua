-- ddgi_probe_data_schema.lua
-- DDGI（M1-B）探针数据 buffer 的元素契约（ddgi_probe_data.slang 的 DdgiProbeData）经 C API
-- 反射生成 C++ struct（generated/ddgi_probe_data_types_generated.cppm），CPU 侧分配/清零与
-- GPU 三处消费者共用一份布局。
--
-- 🔴 **本表是「提取清单 + 交叉校验期望值」，布局真相源 = ddgi_probe_data.slang 的字段声明序**。
-- reflection_tool slang 子命令拿编译器实查的 size/字段偏移/字段类型与本表逐项比对，不等即
-- [FAIL] 中止生成（tools/generator.cppm::validateSlangVertexLayout）。写错本表只会拒绝生成，
-- 不会生成出错位的结构体。
--
-- 期望值 16 = 4×4 的**独立**判据在 tests/test_ddgi_volume.cppm（全标量、4B 对齐、零 padding 的
-- 闭式算术），不抄本表也不抄生成物。
--
-- 为什么必须走反射管线（而不是手写字节 + static_assert）：R4 闸门要求 StructuredBuffer 的
-- 元素类型在反射生成契约集合内——完整理由 → ddgi_probe_data.slang / rtgi_probe_grid.slang 文件头。
return {
    vertexLayouts = {
        -- 一枚探针的运行时状态：xyz = relocation 偏移（单位 = spacing）、w = 分类状态。
        -- 字段含义 / M1-B 恒零口径 = ddgi_probe_data.slang 文件头（两侧共同契约的原文）。
        {
            name = "DdgiProbeData",
            stride = 16,
            attributes = {
                { name = "offsetX", type = "float", offset = 0 },
                { name = "offsetY", type = "float", offset = 4 },
                { name = "offsetZ", type = "float", offset = 8 },
                { name = "state",   type = "float", offset = 12 },
            },
        },
    },
}
