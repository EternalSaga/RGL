--!role experimental config engine
-- 物理演示机位：看塔（原点，6 层 0.5m 立方）为主，左右模板道具入画。
--
-- 塔顶 y = 3.0m；机位 (6,4,8) → 目标 (0,1.5,0) 的俯角约 15°，塔在画面中央偏上，
-- 地面占下半幅，投出的球从相机前方沿视线飞向塔。左右模板（x = ±5）在画面两侧。
return {
    mode = "fps",
    position = { 6.0, 4.0, 8.0 },
    target = { 0.0, 1.5, 0.0 },
    fovDegrees = 45.0,
    near = 0.1,
    far = 200.0,
    trackball = { sensitivity = 0.005, zoom = 0.03 },
    fps = { speed = 0.4, sensitivity = 0.003 },
}
