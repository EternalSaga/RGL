--!role schema shader
-- rtgi_probe_schema.lua
-- RTGI 批 2 刀 4：启动期 ray query 命中探针的两张 buffer 元素契约
-- （rtgi_probe.slang 的 RtgiProbeRay / RtgiProbeHit）经 C API 反射生成 C++ struct
-- （generated/rtgi_probe_types_generated.cppm），CPU 射线生成与 GPU 命中读回两侧共用一份布局。
--
-- 🔴 **本表是「提取清单 + 交叉校验期望值」，布局真相源 = rtgi_probe.slang 的字段声明序**。
-- reflection_tool slang 子命令拿编译器实查的 size/字段偏移/字段类型与本表逐项比对，不等即
-- [FAIL] 中止生成（tools/generator.cppm::validateSlangVertexLayout）。写错本表只会拒绝生成，
-- 不会生成出错位的结构体。
--
-- 期望值（24 / 0,4,8,12,16,20 与 16 / 0,4,8,12）的**独立**判据在 tests/test_rtgi_probe.cppm
-- ——那份不抄本表也不抄生成物，出处是"全标量、4B 对齐、零 padding"的闭式算术。
--
-- 为什么必须走这条反射管线（而不是像 tests/shaders/rt_hit.comp.slang 那样手写字节 +
-- static_assert）：R3 闸门要求 StructuredBuffer 的元素类型在反射生成契约集合内，而入口单元
-- 里的类型被放行面刻意排除——完整理由 → rtgi_probe.slang 文件头与 check_shader_deps.py R3/R7 段。
return {
    vertexLayouts = {
        -- 主射线：6 个标量 float（origin + dir，绝对空间），24B 零 padding。
        -- 刻意不用 float3——理由见 rtgi_probe.slang 文件头【为什么字段全是标量】。
        {
            name = "RtgiProbeRay",
            stride = 24,
            attributes = {
                { name = "originX", type = "float", offset = 0 },
                { name = "originY", type = "float", offset = 4 },
                { name = "originZ", type = "float", offset = 8 },
                { name = "dirX",    type = "float", offset = 12 },
                { name = "dirY",    type = "float", offset = 16 },
                { name = "dirZ",    type = "float", offset = 20 },
            },
        },
        -- 命中事实：float + 3×uint，16B 零 padding。miss 形态 = distanceT -1 / 三个 uint 全
        -- 0xFFFFFFFF（哨兵住在 shader 侧，见 rtgi_probe.comp.slang）。
        {
            name = "RtgiProbeHit",
            stride = 16,
            attributes = {
                { name = "distanceT",      type = "float", offset = 0 },
                { name = "hitKind",        type = "uint",  offset = 4 },
                { name = "instanceIndex",  type = "uint",  offset = 8 },
                { name = "primitiveIndex", type = "uint",  offset = 12 },
            },
        },
    },
}
