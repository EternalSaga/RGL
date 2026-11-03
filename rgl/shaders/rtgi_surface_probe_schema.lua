-- rtgi_surface_probe_schema.lua
-- RTGI 表面探针（阶段 1）：播种 pass 的命中记录契约（rtgi_surface_probe.slang 的
-- RtgiSurfaceProbeHit）经 C API 反射生成 C++ struct（generated/rtgi_surface_probe_types_generated.cppm），
-- GPU 写侧与 CPU 读回/去重两侧共用一份布局。
--
-- 🔴 **本表是「提取清单 + 交叉校验期望值」，布局真相源 = rtgi_surface_probe.slang 的字段声明序**。
-- reflection_tool slang 子命令拿编译器实查的 size/字段偏移/字段类型与本表逐项比对，不等即
-- [FAIL] 中止生成（tools/generator.cppm::validateSlangVertexLayout）。写错本表只会拒绝生成，
-- 不会生成出错位的结构体。
--
-- 期望值（32 = 6×float + 2×uint，偏移 0/4/8/12/16/20/24/28）的**独立**判据在
-- tests/test_rtgi_surface_probe.cppm——那份不抄本表也不抄生成物，出处是"全标量、4B 对齐、
-- 零 padding"的闭式算术。
--
-- 为什么必须走反射管线（而不是手写字节 + static_assert）：R3 闸门要求 StructuredBuffer 的
-- 元素类型在反射生成契约集合内——完整理由 → rtgi_probe.slang / rtgi_surface_probe.slang 文件头。
return {
    vertexLayouts = {
        -- 一条播种射线的命中记录：pos(3f) + normal(3f) + instance/hitKind(2×u32)，32B 零 padding。
        -- miss 哨兵（全 0 + 0xFFFFFFFF）住在 shader 侧，见 rtgi_surface_probe.comp.slang。
        {
            name = "RtgiSurfaceProbeHit",
            stride = 32,
            attributes = {
                { name = "posX",    type = "float", offset = 0 },
                { name = "posY",    type = "float", offset = 4 },
                { name = "posZ",    type = "float", offset = 8 },
                { name = "normalX", type = "float", offset = 12 },
                { name = "normalY", type = "float", offset = 16 },
                { name = "normalZ", type = "float", offset = 20 },
                { name = "instance", type = "uint", offset = 24 },
                { name = "hitKind",  type = "uint", offset = 28 },
            },
        },
    },
}
