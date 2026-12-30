--!role experimental config scene
-- village_exterior 场景档：village_play scene.lua 的 entities 原样搬入（顺序 = asset id，
-- 改顺序必须同步 scene.lua 的 play.hero_asset / chest_asset）。
--
-- asset id = 首次出现序（上传去重按 file）：
--   0=terrain 1=house_small 2=inn 3=windmill 4=well 5=tree 6=crate 7=barrel 8=fence 9=lamp
--   10=hero 11=chest
-- 池容量 = 最多同时摆放数 + 余量；摆放数超容量 = apply 整次拒绝（不截断）。
-- 初始 position 全部停在地形板下方 (0,-3,0)：地形顶面 y=0 遮住 ⟹ 首版 doc 发布前画面干净。
-- 摆放的位置/朝向/缩放唯一来源 = data/cell_map_village.lua（terrain_source → terrain.kdx.lua）。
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
        -- village_hero 池 ×1（试玩主角：不写进 doc，play 层在出生格把它从 y=-50 放出来）
        { type = "model", file = "models/village_hero.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
        -- village_chest 池 ×1（试玩宝箱：doc id 31 放在 (16,20) 2×2）
        { type = "model", file = "models/village_chest.glb", position = { 0.0, -3.0, 0.0 }, scale = 1.0 },
    },

    spin = false,
    camera = { mode = "trackball", position = { 2.0, 5.2, 9.5 }, target = { 0.25, 0.5, 2.5 } },

    -- 相对本配置目录：data/cell_map_village.lua（配 data/terrain.kdx.lua）。
    play = { script = "data/scripts/play_village_exterior.lua", hero_asset = 10, chest_asset = 11 },
    cell_map = "data/cell_map_village.lua",
}
