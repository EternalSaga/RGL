--!role experimental doc level
-- interior_ground CellMap（tools/gen_interior_configs.py 生成，勿手改）
-- 网格：32×24 格，unit_meters=0.25，level_height=0.2，
--       origin=(-4.0, -3.0)，base_y=0.15；
--       index = z*width + x（行主序），格心世界坐标 = origin + (格号+0.5)*unit。
-- 一楼：level 0 = 完成面 y=0.15；东侧楼梯 x=27..30 / z=21..7 = level 1..15
-- （level = 22 - z，第 15 级表面 y=3.15，第 16 级 = 二楼面 y=3.35）。
-- flags：室内可走区 x=1..30 / z=1..22 = Walkable(1)，外墙一圈 0；楼梯格同样 1。
-- links：每列 x=27..30 一条从 z=22(level0) 进 z=21(level1) 的 link，
--        再 z=21→20 … z=8→7 逐级相连（共 4×15 = 60 条，kind=stairs）。
-- placements（asset id：2=table 3=chair 4=cabinet 5=vase）：
--   1 table  源中心 (-0.65,-1.55) 1.6×0.86 m → 7×4 格
--   2 chair  源中心 (-0.95,-2.294) → 2×2 格 yaw=0
--   3 chair  源中心 (-0.25,-0.806) → 2×2 格 yaw=180
--   4 cabinet 源中心 (-2.95,-2.6385) → 6×3 格（z 从 0 夹到 1，避开北墙行）
--   5 vase   源在桌面 (-0.62,-1.58)；二维足迹不许重叠 ⟹ 最近空足迹（桌旁地面）
-- portals：1 = 南侧 (15,22) level0 → village_exterior；
--          2 = 楼梯顶 (29,7) level15 → interior_upper。
return {
    cell_map_version = 3,
    unit_meters = 0.25,
    level_height = 0.2,
    origin_x = -4.0,
    origin_z = -3.0,
    base_y = 0.15,
    width = 32,
    height = 24,
    level_runs = { {0, 251}, {15, 4}, {0, 28}, {14, 4}, {0, 28}, {13, 4}, {0, 28}, {12, 4}, {0, 28}, {11, 4}, {0, 28}, {10, 4}, {0, 28}, {9, 4}, {0, 28}, {8, 4}, {0, 28}, {7, 4}, {0, 28}, {6, 4}, {0, 28}, {5, 4}, {0, 28}, {4, 4}, {0, 28}, {3, 4}, {0, 28}, {2, 4}, {0, 28}, {1, 4}, {0, 65} },
    flags_runs = { {0, 33}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 33} },
    terrain_runs = { {0, 768} },
    placements = {
        { id = 1, asset = 2, x = 10, z = 4, w = 7, d = 4, level = 0, yaw = 0, scale = 1.0 },
        { id = 2, asset = 3, x = 11, z = 2, w = 2, d = 2, level = 0, yaw = 0, scale = 1.0 },
        { id = 3, asset = 3, x = 14, z = 8, w = 2, d = 2, level = 0, yaw = 180, scale = 1.0 },
        { id = 4, asset = 4, x = 1, z = 1, w = 6, d = 3, level = 0, yaw = 0, scale = 1.0 },
        { id = 5, asset = 5, x = 13, z = 2, w = 2, d = 2, level = 0, yaw = 0, scale = 1.0 },
    },
    links = {
        { from = 283, from_level = 14, to = 251, to_level = 15, kind = "stairs" },
        { from = 284, from_level = 14, to = 252, to_level = 15, kind = "stairs" },
        { from = 285, from_level = 14, to = 253, to_level = 15, kind = "stairs" },
        { from = 286, from_level = 14, to = 254, to_level = 15, kind = "stairs" },
        { from = 315, from_level = 13, to = 283, to_level = 14, kind = "stairs" },
        { from = 316, from_level = 13, to = 284, to_level = 14, kind = "stairs" },
        { from = 317, from_level = 13, to = 285, to_level = 14, kind = "stairs" },
        { from = 318, from_level = 13, to = 286, to_level = 14, kind = "stairs" },
        { from = 347, from_level = 12, to = 315, to_level = 13, kind = "stairs" },
        { from = 348, from_level = 12, to = 316, to_level = 13, kind = "stairs" },
        { from = 349, from_level = 12, to = 317, to_level = 13, kind = "stairs" },
        { from = 350, from_level = 12, to = 318, to_level = 13, kind = "stairs" },
        { from = 379, from_level = 11, to = 347, to_level = 12, kind = "stairs" },
        { from = 380, from_level = 11, to = 348, to_level = 12, kind = "stairs" },
        { from = 381, from_level = 11, to = 349, to_level = 12, kind = "stairs" },
        { from = 382, from_level = 11, to = 350, to_level = 12, kind = "stairs" },
        { from = 411, from_level = 10, to = 379, to_level = 11, kind = "stairs" },
        { from = 412, from_level = 10, to = 380, to_level = 11, kind = "stairs" },
        { from = 413, from_level = 10, to = 381, to_level = 11, kind = "stairs" },
        { from = 414, from_level = 10, to = 382, to_level = 11, kind = "stairs" },
        { from = 443, from_level = 9, to = 411, to_level = 10, kind = "stairs" },
        { from = 444, from_level = 9, to = 412, to_level = 10, kind = "stairs" },
        { from = 445, from_level = 9, to = 413, to_level = 10, kind = "stairs" },
        { from = 446, from_level = 9, to = 414, to_level = 10, kind = "stairs" },
        { from = 475, from_level = 8, to = 443, to_level = 9, kind = "stairs" },
        { from = 476, from_level = 8, to = 444, to_level = 9, kind = "stairs" },
        { from = 477, from_level = 8, to = 445, to_level = 9, kind = "stairs" },
        { from = 478, from_level = 8, to = 446, to_level = 9, kind = "stairs" },
        { from = 507, from_level = 7, to = 475, to_level = 8, kind = "stairs" },
        { from = 508, from_level = 7, to = 476, to_level = 8, kind = "stairs" },
        { from = 509, from_level = 7, to = 477, to_level = 8, kind = "stairs" },
        { from = 510, from_level = 7, to = 478, to_level = 8, kind = "stairs" },
        { from = 539, from_level = 6, to = 507, to_level = 7, kind = "stairs" },
        { from = 540, from_level = 6, to = 508, to_level = 7, kind = "stairs" },
        { from = 541, from_level = 6, to = 509, to_level = 7, kind = "stairs" },
        { from = 542, from_level = 6, to = 510, to_level = 7, kind = "stairs" },
        { from = 571, from_level = 5, to = 539, to_level = 6, kind = "stairs" },
        { from = 572, from_level = 5, to = 540, to_level = 6, kind = "stairs" },
        { from = 573, from_level = 5, to = 541, to_level = 6, kind = "stairs" },
        { from = 574, from_level = 5, to = 542, to_level = 6, kind = "stairs" },
        { from = 603, from_level = 4, to = 571, to_level = 5, kind = "stairs" },
        { from = 604, from_level = 4, to = 572, to_level = 5, kind = "stairs" },
        { from = 605, from_level = 4, to = 573, to_level = 5, kind = "stairs" },
        { from = 606, from_level = 4, to = 574, to_level = 5, kind = "stairs" },
        { from = 635, from_level = 3, to = 603, to_level = 4, kind = "stairs" },
        { from = 636, from_level = 3, to = 604, to_level = 4, kind = "stairs" },
        { from = 637, from_level = 3, to = 605, to_level = 4, kind = "stairs" },
        { from = 638, from_level = 3, to = 606, to_level = 4, kind = "stairs" },
        { from = 667, from_level = 2, to = 635, to_level = 3, kind = "stairs" },
        { from = 668, from_level = 2, to = 636, to_level = 3, kind = "stairs" },
        { from = 669, from_level = 2, to = 637, to_level = 3, kind = "stairs" },
        { from = 670, from_level = 2, to = 638, to_level = 3, kind = "stairs" },
        { from = 699, from_level = 1, to = 667, to_level = 2, kind = "stairs" },
        { from = 700, from_level = 1, to = 668, to_level = 2, kind = "stairs" },
        { from = 701, from_level = 1, to = 669, to_level = 2, kind = "stairs" },
        { from = 702, from_level = 1, to = 670, to_level = 2, kind = "stairs" },
        { from = 731, from_level = 0, to = 699, to_level = 1, kind = "stairs" },
        { from = 732, from_level = 0, to = 700, to_level = 1, kind = "stairs" },
        { from = 733, from_level = 0, to = 701, to_level = 1, kind = "stairs" },
        { from = 734, from_level = 0, to = 702, to_level = 1, kind = "stairs" },
    },
    portals = {
        {
            id = 1,
            cell = { x = 15, z = 22 },
            level = 0,
            trigger = "interact",
            radius_m = 1.5,
            target_scene = "village_exterior",
            spawn = {
                position = { x = -4.75, y = 1.7, z = 1.25 },
                target = { x = -4.75, y = 1.5, z = -1.75 },
                camera_mode = "fps",
            },
        },
        {
            id = 2,
            cell = { x = 29, z = 7 },
            level = 15,
            trigger = "interact",
            radius_m = 1.2,
            target_scene = "interior_upper",
            spawn = {
                position = { x = 2.125, y = 5.05, z = -1.875 },
                target = { x = 1.125, y = 4.85, z = -1.875 },
                camera_mode = "fps",
            },
        },
    },
}
