--!role schema shader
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
        -- ── 消费端契约（阶段 3）：期望值全部 = "全标量、4B 对齐、零 padding" 的闭式算术 ──
        -- 144 = 6×float + 27×float + 3×float（偏移 0/4/8/12/16/20/24/132）；144 = 16×9 是
        -- 刻意补齐（stride 非 16 倍数会让每条记录起点失去 16B 对齐）。独立判据 =
        -- tests/test_rtgi_surface_consume.cppm（sizeof 与逐字段 offsetof 的期望值手算，不抄本表）。
        {
            name = "RtgiSurfaceProbeRecord",
            stride = 144,
            attributes = {
                { name = "posX",    type = "float", offset = 0 },
                { name = "posY",    type = "float", offset = 4 },
                { name = "posZ",    type = "float", offset = 8 },
                { name = "normalX", type = "float", offset = 12 },
                { name = "normalY", type = "float", offset = 16 },
                { name = "normalZ", type = "float", offset = 20 },
                { name = "sh",      type = "float[27]", offset = 24 },
                { name = "pad",     type = "float[3]",  offset = 132 },
            },
        },
        -- 哈希格扁平表槽（4B）：0xFFFFFFFF = 空槽哨兵住在 CPU 建表侧与 shader 跳过侧。
        {
            name = "RtgiSurfaceCellEntry",
            stride = 4,
            attributes = {
                { name = "probeIndex", type = "uint", offset = 0 },
            },
        },
        -- 哈希格全局参数（48B = 12×uint32 宽度）：数值常量由 rtgi_surface_consume.cppm 的
        -- constexpr 经本块流进 shader（shader 侧一个数都不写死）。
        {
            name = "RtgiSurfaceGridMeta",
            stride = 48,
            attributes = {
                { name = "originX",     type = "float", offset = 0 },
                { name = "originY",     type = "float", offset = 4 },
                { name = "originZ",     type = "float", offset = 8 },
                { name = "cellSize",    type = "float", offset = 12 },
                { name = "dimsX",       type = "uint",  offset = 16 },
                { name = "dimsY",       type = "uint",  offset = 20 },
                { name = "dimsZ",       type = "uint",  offset = 24 },
                { name = "cellStride",  type = "uint",  offset = 28 },
                { name = "maxDistSq",   type = "float", offset = 32 },
                { name = "weightEps",   type = "float", offset = 36 },
                { name = "maxCandidates", type = "uint", offset = 40 },
                { name = "pad0",        type = "uint",  offset = 44 },
            },
        },
        -- 回退计数（debug 读数，fragment 原子和；口径 → rtgi_surface_probe.slang 声明处注释）。
        {
            name = "RtgiSurfaceFallbackStat",
            stride = 4,
            attributes = {
                { name = "count", type = "uint", offset = 0 },
            },
        },
    },
}
