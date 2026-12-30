--!role experimental config scene
-- interior_ground 场景档（tools/gen_interior_configs.py 生成，勿手改）
-- 严格键集：entities / lights / spin / camera / cutaway / cell_map / play。
-- asset id = entities 的文件首次出现序；play.hero_asset 引用它。
return {
    entities = {
        { type = "model", file = "models/interior_ground_floor.glb", position = { 0.0, 2.0377, -0.03 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/garden_courtyard.glb", position = { 0.0404, 2.9329, -9.0552 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_table.glb", position = { -0.65, 0.53, -1.55 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_chair.glb", position = { -0.95, 0.62, -2.294 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_chair.glb", position = { -0.25, 0.62, -0.806 }, rotation = { 0.0, 180.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_cabinet.glb", position = { -2.95, 1.175, -2.6385 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_vase.glb", position = { -0.62, 1.2557, -1.5507 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_lamp_pendant.glb", position = { -0.65, 2.61, -1.55 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/interior_lamp_table.glb", position = { -0.65, 1.16, -1.55 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_hero.glb", position = { 0.0, -3.0, 0.0 }, rotation = { 0.0, 0.0, 0.0 }, scale = 1.0 },
    },
    lights = {
        { type = 1, position = { -0.65, 2.42, -1.55 }, color = { 1.0, 0.74, 0.48 }, intensity = 11.25, range = 6.0 },
    },
    spin = false,
    camera = { mode = "fps", position = { -2.55, 1.72, 2.35 }, target = { -0.35, 1.35, -1.6 }, follow = { enabled = true, height = 2.4, distance = 5.0, yaw = 0.0, pitch = 0.0 } },
    cutaway = { enabled = true, auto = true, hidden_groups = { "ceiling", "pendant" } },
    play = { script = "data/scripts/play_interior_ground.lua", hero_asset = 8 },
    cell_map = "data/cell_map_interior_ground.lua",
}
