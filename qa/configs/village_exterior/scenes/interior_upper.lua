--!role experimental config scene
-- interior_upper 场景档（tools/gen_interior_configs.py 生成，勿手改）
-- 严格键集：entities / lights / spin / camera / cutaway / cell_map / play。
-- asset id = entities 的文件首次出现序；play.hero_asset 引用它。
return {
    entities = {
        { type = "model", file = "models/interior_upper_floor.glb", position = { 0.0, 4.8, -0.0125 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/garden_courtyard.glb", position = { 0.0404, 2.9329, -9.0552 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_table.glb", position = { -0.8, 3.73, -2.25 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_chair.glb", position = { -0.85, 3.82, -1.246 }, rotation = { 0.0, 180.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_cabinet.glb", position = { -3.6385, 4.375, -0.2 }, rotation = { 0.0, 90.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_vase.glb", position = { -1.25, 4.4557, -2.2507 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_lamp_pendant.glb", position = { 0.45, 5.81, 0.35 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_lamp_table.glb", position = { -0.25, 4.36, -2.22 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_hero.glb", position = { 0.0, -3.0, 0.0 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
    },
    lights = {
        { type = 1, position = { 0.45, 5.62, 0.35 }, color = { 1.0, 0.78, 0.52 }, intensity = 15.0, range = 7.0 },
        { type = 1, position = { -0.25, 4.51, -2.22 }, color = { 1.0, 0.68, 0.4 }, intensity = 4.6875, range = 4.0 },
    },
    spin = false,
    camera = { mode = "fps", position = { 0.35, 4.86, 2.58 }, target = { -0.56, 4.43, -1.62 }, follow = { enabled = true, height = 2.4, distance = 5.0, yaw = 0.0, pitch = 0.0 } },
    cutaway = { enabled = true, auto = true, hidden_groups = { "ceiling", "pendant" } },
    play = { script = "data/scripts/play_interior_upper.lua", hero_asset = 8 },
    cell_map = "data/cell_map_interior_upper.lua",
}
