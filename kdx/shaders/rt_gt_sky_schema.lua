--!role schema shader
-- rt_gt_sky_schema.lua
-- GT 参考路径追踪刀 6-B：探针天空项的两张 buffer 元素契约（rt_gt_sky.slang 的
-- RtGtSkySample / RtGtSkyProbe）经 C API 反射生成 C++ struct
-- （generated/rt_gt_sky_types_generated.cppm）。CPU 侧的采样表打包与探针坐标打包、GPU 侧的
-- raygen 读取，三处共用同一份布局。
--
-- 🔴 **本表是「提取清单 + 交叉校验期望值」，布局真相源 = rt_gt_sky.slang 的字段声明序**。
-- reflection_tool slang 子任务拿编译器实查的 size/字段偏移/字段类型与本表逐项比对，不等即
-- [FAIL] 中止生成（tools/generator.cppm::validateSlangVertexLayout）。写错本表只会拒绝生成，
-- 不会生成出错位的结构体。
--
-- 期望值（24 / 0,4,8,12,16,20 与 12 / 0,4,8）的独立判据在 tests/test_rt_gt_sky.cppm
-- ——那份不抄本表也不抄生成物，出处是"全标量、4B 对齐、零 padding"的闭式算术。
return {
    vertexLayouts = {
        -- 天空采样：方向 + 已加权辐亮度（六个标量 float），24B 零 padding。
        -- 刻意不用 float3——理由见 rt_gt_sky.slang 文件头【为什么字段全是标量】。
        {
            name = "RtGtSkySample",
            stride = 24,
            attributes = {
                { name = "dirX",     type = "float", offset = 0 },
                { name = "dirY",     type = "float", offset = 4 },
                { name = "dirZ",     type = "float", offset = 8 },
                { name = "contribR", type = "float", offset = 12 },
                { name = "contribG", type = "float", offset = 16 },
                { name = "contribB", type = "float", offset = 20 },
            },
        },
        -- 探针坐标：3 个标量 float（世界坐标，绝对空间），12B 零 padding。
        {
            name = "RtGtSkyProbe",
            stride = 12,
            attributes = {
                { name = "x", type = "float", offset = 0 },
                { name = "y", type = "float", offset = 4 },
                { name = "z", type = "float", offset = 8 },
            },
        },
        -- 均匀方向：3 个标量 float（单位向量），12B 零 padding（命中面项的采样表）。
        {
            name = "RtGtDirection",
            stride = 12,
            attributes = {
                { name = "x", type = "float", offset = 0 },
                { name = "y", type = "float", offset = 4 },
                { name = "z", type = "float", offset = 8 },
            },
        },
        -- 逐像素直接辐照度：3 个标量 float（RGB），12B 零 padding（像素 direct pass 的**落盘**
        -- payload；rt_gt_pixel_direct.bin 3 float/像素，工具/A-B 已消费，不许改）。
        {
            name = "RtGtPixelDirect",
            stride = 12,
            attributes = {
                { name = "r", type = "float", offset = 0 },
                { name = "g", type = "float", offset = 4 },
                { name = "b", type = "float", offset = 8 },
            },
        },
        -- 逐像素直接辐照度的 **GPU out buffer 元素**：4 个标量 float（RGBA，a 恒 0），16B 零
        -- padding。与上面 12B 落盘格式分开 = RGBA32F 屏幕纹理（rtgi.direct_gt 门，binding 47）
        -- 要求 16B/纹素块布局，vkCmdCopyBufferToImage 直拷；落盘前 CPU 侧收窄回 3 float。
        {
            name = "RtGtPixelDirectRgba",
            stride = 16,
            attributes = {
                { name = "r", type = "float", offset = 0 },
                { name = "g", type = "float", offset = 4 },
                { name = "b", type = "float", offset = 8 },
                { name = "a", type = "float", offset = 12 },
            },
        },
        -- 同探针直接辐照度的一对读数：6 个标量 float（E_sky RGB + E_bounce RGB），24B 零 padding
        -- （同探针 direct pass `rt_gt_probe_direct.trace.slang` 的输出；分量都落 = 天空子场可比）。
        {
            name = "RtGtProbeDirect",
            stride = 24,
            attributes = {
                { name = "skyR",    type = "float", offset = 0 },
                { name = "skyG",    type = "float", offset = 4 },
                { name = "skyB",    type = "float", offset = 8 },
                { name = "bounceR", type = "float", offset = 12 },
                { name = "bounceG", type = "float", offset = 16 },
                { name = "bounceB", type = "float", offset = 20 },
            },
        },
    },
}