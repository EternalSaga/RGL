--!role schema shader
-- static_point_shadow_schema.lua
-- 静态点光八面体阴影图集契约（反射管线）：static_point_shadow.slang 的
-- StaticPointShadowEntry → generated/static_point_shadow_types_generated.cppm。
--
-- 🔴 本表是「提取清单 + 交叉校验期望值」，布局真相源 = static_point_shadow.slang 的字段
-- 声明序；reflection_tool 用编译器实查的 size/offset 逐项比对，写错只会拒绝生成。
-- 16B = int + 3×float，scalar layout 4B 紧排零 padding（与 CPU StaticPointShadowMetaCpu
-- 逐字段一致，判据 = tests/test_static_point_shadow.cppm）。
return {
    vertexLayouts = {
        {
            name = "StaticPointShadowEntry",
            stride = 16,
            attributes = {
                { name = "layer",      type = "int",   offset = 0 },
                { name = "normalBias", type = "float", offset = 4 },
                { name = "invRange",   type = "float", offset = 8 },
                { name = "atlasRes",   type = "float", offset = 12 },
            },
        },
        -- 烘焙输出打包深度字（binding 1 的 RWStructuredBuffer 元素；stride 4B，低/高 16 位 = 横向相邻两像素）。
        {
            name = "StaticPointShadowPackedWord",
            stride = 4,
            attributes = {
                { name = "packed", type = "uint", offset = 0 },
            },
        },
    },
}
