--!role experimental doc level
-- 村庄试玩版 doc：与 cell_map.lua 同一张地形/摆布，另加一条宝箱（asset id 11）。
-- 主角不在这张 doc 里：它是 scene.lua 的池实体，由 play 层在刷新时放到出生格 (16,24)，
-- 走动不写 doc、不进撤销栈。宝箱打开同理 = 运行期 AnimationState，不改 doc。
-- asset id = scene.lua 首次出现序：… 9=lamp 10=hero 11=chest。
return {
    cell_map_version = 3,
    terrain_source = "terrain.kdx.lua",
    unit_meters = 0.5,
    level_height = 0.5,
    origin_x = -8.0, origin_z = -8.0, base_y = 0.0,
    width = 32, height = 32,
    placements = {
        { id = 1, asset = 2, x = 5, z = 4, w = 8, d = 10, level = 0, yaw = 0, scale = 1.0 },
        { id = 2, asset = 1, x = 0, z = 7, w = 5, d = 7, level = 0, yaw = 0, scale = 1.0 },
        { id = 3, asset = 1, x = 19, z = 6, w = 5, d = 7, level = 0, yaw = 0, scale = 1.0 },
        { id = 4, asset = 1, x = 26, z = 6, w = 5, d = 7, level = 0, yaw = 0, scale = 1.0 },
        { id = 5, asset = 1, x = 9, z = 19, w = 5, d = 7, level = 0, yaw = 180, scale = 1.0 },
        { id = 6, asset = 3, x = 24, z = 24, w = 5, d = 5, level = 1, yaw = 0, scale = 1.0 },
        { id = 7, asset = 4, x = 15, z = 15, w = 2, d = 2, level = 0, yaw = 0, scale = 0.9 },
        { id = 8, asset = 5, x = 1, z = 19, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0 },
        { id = 9, asset = 5, x = 2, z = 28, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0 },
        { id = 10, asset = 5, x = 6, z = 28, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0 },
        { id = 11, asset = 5, x = 25, z = 1, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0 },
        { id = 12, asset = 5, x = 29, z = 18, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0 },
        { id = 13, asset = 5, x = 1, z = 4, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0 },
        { id = 14, asset = 5, x = 19, z = 19, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0 },
        { id = 15, asset = 9, x = 13, z = 13, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 16, asset = 9, x = 18, z = 13, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 17, asset = 9, x = 13, z = 18, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 18, asset = 9, x = 18, z = 18, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 19, asset = 9, x = 13, z = 10, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 20, asset = 9, x = 18, z = 10, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 21, asset = 8, x = 9, z = 26, w = 2, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 22, asset = 8, x = 11, z = 26, w = 2, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 23, asset = 8, x = 9, z = 27, w = 2, d = 1, level = 0, yaw = 90, scale = 1.0 },
        { id = 24, asset = 8, x = 12, z = 27, w = 2, d = 1, level = 0, yaw = 90, scale = 1.0 },
        { id = 25, asset = 6, x = 10, z = 27, w = 1, d = 1, level = 0, yaw = 0, scale = 0.95 },
        { id = 26, asset = 6, x = 24, z = 12, w = 1, d = 1, level = 0, yaw = 0, scale = 0.95 },
        { id = 27, asset = 6, x = 13, z = 26, w = 1, d = 1, level = 0, yaw = 0, scale = 0.95 },
        { id = 28, asset = 7, x = 11, z = 27, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 29, asset = 7, x = 24, z = 11, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 30, asset = 7, x = 8, z = 19, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0 },
        { id = 31, asset = 11, x = 16, z = 20, w = 2, d = 2, level = 0, yaw = 0, scale = 1.0, script = "data/scripts/chest.lua" },
    },

    portals = {
        {
            id = 1,
            cell = { x = 2, z = 14 },
            level = 0,
            trigger = "interact",
            radius_m = 1.5,
            target_scene = "interior_ground",
            spawn = {
                position = { x = -0.125, y = 1.85, z = 0.875 },
                target = { x = -0.125, y = 1.65, z = -1.125 },
                camera_mode = "fps",
            },
        },
    },
}
