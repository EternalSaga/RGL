--!role config scene
-- 场景档：Bistro 外景（交互入口 just playground bistro-out）。
-- 与 configs/scenes/bistro_exterior.lua 同实体/机位；资产事实走 bistro_exterior.kdx.lua sidecar。
return {
    entities = {
        { type = "model", file = "models/bistro_exterior.glb" },
    },

    spin = false,

    camera = {
        mode = "fps",
        position = { 110.0, 75.0, 105.0 },
        target = { 14.0, 12.0, 2.0 },
    },
}
