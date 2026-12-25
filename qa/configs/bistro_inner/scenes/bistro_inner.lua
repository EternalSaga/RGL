-- 场景档：Bistro 室内 Wine（交互入口 just playground bistro-inner）。
-- 与 configs/scenes/bistro_interior.lua 同模型/灯光/机位；资产事实走 bistro_interior_wine.rgl.lua sidecar。
return {
    entities = {
        { type = "model", file = "models/bistro_interior_wine.glb" },
    },

    lights = {
        {
            type = 1,
            position = { 13.18, 4.60, 3.24 },
            color = { 1.0, 0.82, 0.60 },
            intensity = 2.0,
            range = 18.0,
        },
        {
            type = 1,
            position = { 5.84, 4.20, -1.42 },
            color = { 1.0, 0.82, 0.60 },
            intensity = 2.0,
            range = 18.0,
        },
    },

    spin = false,

    camera = {
        mode = "fps",
        position = { 18.0, 3.0, -2.0 },
        target = { 0.0, 2.0, -12.0 },
    },
}
