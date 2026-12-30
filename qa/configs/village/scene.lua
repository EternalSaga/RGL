--!role config engine
-- 村庄场景（qa/configs/village/ 草稿）：地形静态实体 + 9 种可摆放资产的启动期固定池。
--
-- asset id = 首次出现序（上传去重按 file）：
--   0=terrain 1=house_small 2=inn 3=windmill 4=well 5=tree 6=crate 7=barrel 8=fence 9=lamp
-- 池容量 = 最多同时摆放数 + 余量；摆放数超容量 = apply 整次拒绝（不截断）。
-- 初始 position 全部停在地形板下方 (0,-3,0)：地形顶面 y=0 遮住 ⟹ 首版 doc 发布前画面干净。
-- （apply 之后闲置槽由 mesh_cell_apply 停到 y=-50，沿用既有先例。）
-- 摆放的位置/朝向/缩放唯一来源 = data/cell_map.lua（terrain_source → terrain.kdx.lua）。
return {
    entities = {
        { type = "model", file = "models/village_terrain.glb", position = { 0.0, 0.0, 0.0 }, scale = 1.0 },
        -- village_house_small 池 ×6
        { type = "model", file = "models/village_house_small.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_house_small.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_house_small.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_house_small.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_house_small.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_house_small.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        -- village_inn 池 ×2
        { type = "model", file = "models/village_inn.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_inn.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        -- village_windmill 池 ×2
        { type = "model", file = "models/village_windmill.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_windmill.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        -- village_well 池 ×2
        { type = "model", file = "models/village_well.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_well.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        -- village_tree 池 ×10
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_tree.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        -- village_crate 池 ×6
        { type = "model", file = "models/village_crate.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_crate.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_crate.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_crate.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_crate.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_crate.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        -- village_barrel 池 ×6
        { type = "model", file = "models/village_barrel.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_barrel.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_barrel.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_barrel.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_barrel.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_barrel.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        -- village_fence 池 ×8
        { type = "model", file = "models/village_fence.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_fence.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_fence.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_fence.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_fence.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_fence.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_fence.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_fence.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        -- village_lamp 池 ×8
        { type = "model", file = "models/village_lamp.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_lamp.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_lamp.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_lamp.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_lamp.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_lamp.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_lamp.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        { type = "model", file = "models/village_lamp.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
    },

    environment = {
        hdr = "env/san_giuseppe_bridge_4k.hdr",
        hdr_size = 2048,
        intensity = 0.15,
    },
    light = {
        direction = { 0.45, -0.80, -0.40 },
        color = { 1.0, 0.98, 0.95 },
        intensity = 8.0,
        ambient = { 0.06, 0.06, 0.07 },
    },
    spin = false,
    exposure = 1.0,
    ao = { strength = 0.0 },
}
