--!role config engine
-- CellMap 编辑器（P2b-2a 静态模式）的近景机位：1~3 米范围看清两栋建筑。
--
-- 与 mesh_grid 的俯瞰机位不同：这里 target 对准第一栋建筑的中心高度（y=0.45），
-- position (2.2,1.8,2.2) 从斜上方俯视 origin 附近，fov 45 / near 0.1 / far 200。
-- mode/trackball/fps 字段原样保留（P2b-2b 交互面板沿用同一份输入契约）。
return {
    mode = "fps",
    position = { 2.2, 1.8, 2.2 },
    target = { 0.0, 0.45, 0.0 },
    fovDegrees = 45.0,
    near = 0.1,
    far = 200.0,
    trackball = { sensitivity = 0.005, zoom = 0.03 },
    fps = { speed = 0.4, sensitivity = 0.003 },
}
