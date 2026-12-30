--!role schema shader
-- lights_schema.lua
-- 多灯数据契约（反射管线）：lights.slang + 本 schema → lights_types_generated.cppm
--（GpuLight struct + kGpuLightStride 常量）。P2-I I1 起灯数组容量由运行期 storage buffer
-- 决定，不再有编译期槽上限 / LightArrayBlock；GpuLight 仍是前向、DI、烘焙共用的一份元素契约。
return {
    -- binding 24 = lights.slang 的 `StructuredBuffer<GpuLight> lightArray`（灯数据运行期
    -- storage buffer，槽号由 Resources::forwardLightSlot 领取；反射端只发类型/形状对账）。
    descriptorSlots = {
        { name = "lightArray", index = 24, shape = "storageBuffer" },
        { name = "diTileLightBuffer", index = 81, shape = "storageBuffer" },
    },

    -- 元素契约常量（C++ 侧与 GpuLight 布局对账）。灯数上限已删除（运行期容量，见 Resources）。
    constants = {
        { name = "kGpuLightStride", value = 64 },
    },

    -- GpuLight struct（stride 64，4×vec4 packed；生成 C++ struct + static_assert(sizeof==64)）
    vertexLayouts = {
        {
            name = "GpuLight",
            stride = 64,
            attributes = {
                { name = "direction", type = "vec4", offset = 0 },
                { name = "position",  type = "vec4", offset = 16 },  -- .w = mobility (0=Static, 1=Dynamic)
                { name = "color",     type = "vec4", offset = 32 },
                { name = "params",    type = "vec4", offset = 48 },  -- .x=range .y=type(0 dir/1 point) .z=radius
            },
        },
        -- 点光可见度打包字（binding 63 的 storage buffer 元素：每 uint 4 盏灯 × 8-bit）。
        {
            name = "PointShadowWord",
            stride = 4,
            attributes = {
                { name = "packed", type = "uint", offset = 0 },
            },
        },
        -- Tiled 光源剔除列表字（binding 81 的 storage buffer 元素：头部 4 字 + 每 tile 64 字）。
        {
            name = "DiTileWord",
            stride = 4,
            attributes = {
                { name = "packed", type = "uint", offset = 0 },
            },
        },
    },
}
