--!role config scene
-- 场景档：Bistro 室内夜景（交互入口 just playground bistro-night）。
-- 模型与两盏吊灯沿用旧 qa/configs/bistro_night/scene.lua 的夜景配置。
return {
    entities = {
        { type = "model", file = "models/bistro_interior_wine.glb" },
    },

    lights = {
        { type = 1, position = { 13.18, 4.60, 3.24 }, color = { 1.0, 0.82, 0.60 }, intensity = 2.0, range = 18.0, radius = 0.35 },
        { type = 1, position = { 5.84, 4.20, -1.42 }, color = { 1.0, 0.82, 0.60 }, intensity = 2.0, range = 18.0, radius = 0.35 },
    },

    spin = false,
}
