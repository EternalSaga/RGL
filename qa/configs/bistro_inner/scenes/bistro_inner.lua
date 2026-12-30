--!role config scene
-- 场景档：Bistro 室内 Wine（交互入口 just playground bistro-inner）。
-- 与 configs/scenes/bistro_interior.lua 同模型/机位；照明走真实自发光灯具 + 窗外天光，
-- 不声明合成点光（`lights` 段缺省 = 不覆盖 sidecar 主光）。资产事实走 bistro_interior_wine.kdx.lua sidecar。
return {
    entities = {
        { type = "model", file = "models/bistro_interior_wine.glb" },
    },

    emissive_fixture_lights = true,
    -- 灯具点光线性衰减范围（米）：`emissive_fixture_lights = true` 时必填（正有限数），
    -- 漏写直接拒启动，无隐式缺省值。
    emissive_fixture_range = 9.0,
    rtgi_emissive_scale = 800.0,
    spin = false,

    camera = {
        mode = "fps",
        position = { 18.0, 3.0, -2.0 },
        target = { 0.0, 2.0, -12.0 },
    },
}
