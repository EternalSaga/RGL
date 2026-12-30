--!role experimental doc level
-- interior_upper CellMap（tools/gen_interior_configs.py 生成，勿手改）
-- 网格：32×24 格，unit_meters=0.25，level_height=0.2，
--       origin=(-4.0, -3.0)，base_y=3.35；
--       index = z*width + x（行主序），格心世界坐标 = origin + (格号+0.5)*unit。
-- 二楼：level 0 = 完成面 y=3.35（= 一楼 base_y + 16×0.20）。
-- flags：x=1..30 / z=1..22 Walkable，减去楼梯井洞 x=27..30 / z=8..22（0）；
--        平台 x=27..30 / z=1..7 保持可走。
-- placements（asset id：2=table 3=chair 4=cabinet 5=vase）：
--   1 table  源中心 (-0.80,-2.25) → 7×4 格
--   2 chair  源中心 (-0.85,-1.27) → 2×2 格 yaw=180
--   3 cabinet 源中心 (-3.6385,-0.20) → 6×3 格 yaw=90（足迹 3×6；x 夹到 1）
--   4 vase   源在桌面 (-1.25,-2.28)；二维足迹不许重叠 ⟹ 最近空足迹（桌旁地面）
-- portals：1 = 平台 (29,6) level0 → interior_ground（出生点 = 一楼 (23,4)）。
return {
    cell_map_version = 3,
    unit_meters = 0.25,
    level_height = 0.2,
    origin_x = -4.0,
    origin_z = -3.0,
    base_y = 3.35,
    width = 32,
    height = 24,
    level_runs = { {0, 768} },
    flags_runs = { {0, 33}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 30}, {0, 2}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 6}, {1, 26}, {0, 37} },
    terrain_runs = { {0, 768} },
    placements = {
        { id = 1, asset = 2, x = 9, z = 1, w = 7, d = 4, level = 0, yaw = 0, scale = 1.0 },
        { id = 2, asset = 3, x = 12, z = 6, w = 2, d = 2, level = 0, yaw = 180, scale = 1.0 },
        { id = 3, asset = 4, x = 1, z = 8, w = 6, d = 3, level = 0, yaw = 90, scale = 1.0 },
        { id = 4, asset = 5, x = 7, z = 2, w = 2, d = 2, level = 0, yaw = 0, scale = 1.0 },
    },
    links = {
    },
    portals = {
        {
            id = 1,
            cell = { x = 29, z = 6 },
            level = 0,
            trigger = "interact",
            radius_m = 1.2,
            target_scene = "interior_ground",
            spawn = {
                position = { x = 1.875, y = 1.85, z = -1.875 },
                target = { x = 0.875, y = 1.65, z = -1.875 },
                camera_mode = "fps",
            },
        },
    },
}
