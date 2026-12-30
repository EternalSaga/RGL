--!role config engine
-- VFX 验收场景的固定机位（P1 探针用；轨道/驾驶键保留默认）。
--
-- 取景目标 = 从 caster（−2, 0, 0）到 target（+2, 0, 0）的整段飞行线 + 命中爆发：
--   · 视点 (0, 1.7, 5.2) 看向 (0, 1.0, 0)：距离约 5.3 m，竖向半视场 tan(22.5°)·5.3 ≈ 2.2 m
--     ⟹ 画幅在 z=0 平面上覆盖 y ∈ [−1.2, 3.2]、x ∈ [−3.9, 3.9]（16:9）；
--   · 粒子最高点在 between 空间 offset.y ≈ 1.4 m + 粒子尺寸，两端 x = ±2 ± 扩散半径
--     ⟹ 全段在框内且留边。
-- 换了锚点（main_vfx.cppm 的 QA 固定锚点）必须回来重算这两条，别只看图。
return {
    mode = "fps",
    position = { 0.0, 1.7, 5.2 },
    target = { 0.0, 1.0, 0.0 },
    fovDegrees = 45.0,
    near = 0.1,
    far = 100.0,
    trackball = { sensitivity = 0.005, zoom = 0.03 },
    fps = { speed = 0.4, sensitivity = 0.003 },
}
