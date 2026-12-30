--!role doc level
-- 村庄 CellMap 首版 doc。地形四列 + links 不在这里：terrain_source 指向
-- 同目录 terrain.kdx.lua（导入期解析 + mesh_hash 对账；表头两文件必须一致）。
-- 摆放表是玩法真相：footprint 作者声明，scale 只改视觉。
-- asset id = scene.lua 首次出现序：1=house_small 2=inn 3=windmill 4=well
-- 5=tree 6=crate 7=barrel 8=fence 9=lamp（启动日志分布核对，不靠猜）。
return {
    cell_map_version = 2,
    terrain_source = "terrain.kdx.lua",
    unit_meters = 0.5,
    level_height = 0.5,
    origin_x = -8.0, origin_z = -8.0, base_y = 0.0,
    width = 32, height = 32,
    placements = {
        { id = 1, asset = 2, x = 5, z = 4, w = 8, d = 10, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 2, asset = 1, x = 0, z = 7, w = 5, d = 7, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 3, asset = 1, x = 19, z = 6, w = 5, d = 7, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 4, asset = 1, x = 26, z = 6, w = 5, d = 7, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 5, asset = 1, x = 9, z = 19, w = 5, d = 7, level = 0, yaw = 180, scale = 1.0, interior = 0 },
        { id = 6, asset = 3, x = 24, z = 24, w = 5, d = 5, level = 1, yaw = 0, scale = 1.0, interior = 0 },
        { id = 7, asset = 4, x = 15, z = 15, w = 2, d = 2, level = 0, yaw = 0, scale = 0.9, interior = 0 },
        { id = 8, asset = 5, x = 1, z = 19, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 9, asset = 5, x = 2, z = 28, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 10, asset = 5, x = 6, z = 28, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 11, asset = 5, x = 25, z = 1, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 12, asset = 5, x = 29, z = 18, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 13, asset = 5, x = 1, z = 4, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 14, asset = 5, x = 19, z = 19, w = 3, d = 3, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 15, asset = 9, x = 13, z = 13, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 16, asset = 9, x = 18, z = 13, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 17, asset = 9, x = 13, z = 18, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 18, asset = 9, x = 18, z = 18, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 19, asset = 9, x = 13, z = 10, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 20, asset = 9, x = 18, z = 10, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 21, asset = 8, x = 9, z = 26, w = 2, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 22, asset = 8, x = 11, z = 26, w = 2, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 23, asset = 8, x = 9, z = 27, w = 2, d = 1, level = 0, yaw = 90, scale = 1.0, interior = 0 },
        { id = 24, asset = 8, x = 12, z = 27, w = 2, d = 1, level = 0, yaw = 90, scale = 1.0, interior = 0 },
        { id = 25, asset = 6, x = 10, z = 27, w = 1, d = 1, level = 0, yaw = 0, scale = 0.95, interior = 0 },
        { id = 26, asset = 6, x = 24, z = 12, w = 1, d = 1, level = 0, yaw = 0, scale = 0.95, interior = 0 },
        { id = 27, asset = 6, x = 13, z = 26, w = 1, d = 1, level = 0, yaw = 0, scale = 0.95, interior = 0 },
        { id = 28, asset = 7, x = 11, z = 27, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 29, asset = 7, x = 24, z = 11, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
        { id = 30, asset = 7, x = 8, z = 19, w = 1, d = 1, level = 0, yaw = 0, scale = 1.0, interior = 0 },
    },
}
