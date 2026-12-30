--!role doc level
-- CellMap 编辑器 P2b-2a 的首版 doc（stub 发布者，静态模式）。
--
-- 两栋 2×3 符号建筑：asset=1 是 scene.lua 里的 16 枚 proc_box 池
-- （启动日志实际分布 asset=0:1=ground, asset=1:16=box, asset=2:20=sphere）。
-- 一栋 yaw=0、一栋 yaw=90，验证 footprintOf 的宽深交换与按 objectSlot 升序取槽。
-- 资产真实尺寸由 app 侧原型表给 2.2×3.2×3.0，scale=0.30 ⟹ 视觉 0.66×0.96×0.90。
return {
    cell_map_version = 2,
    unit_meters = 0.33,
    level_height = 0.33,
    origin_x = -2.0, origin_z = -2.0, base_y = 0.0,
    width = 12, height = 12,
    level_runs = { {0, 144} },
    flags_runs = { {1, 144} },
    terrain_runs = { {0, 144} },
    placements = {
        { id = 1, asset = 1, x = 3, z = 4, w = 2, d = 3,
          level = 0, yaw = 0, scale = 0.30, interior = 0 },
        { id = 2, asset = 1, x = 8, z = 2, w = 2, d = 3,
          level = 0, yaw = 90, scale = 0.30, interior = 0 },
    },
    links = {},
}
