--!role config engine
-- transparent_gi 机位（债-181 颜色判据靶）：**必须与 tools/qa_scenes.py 的 TG_CAM 逐字相同**。
--
-- 视线 forward = normalize(target − position) = (0,0,−1) **精确**，无俯角无偏航
-- ⟹ 世界 x/y 到屏幕 px 是纯线性映射。manifest 的 measure 块给的是世界角点，imgqa 用
-- 同一组相机做针孔投影；这里改一个数，采样区就量到别的几何上，而"比值 ≥ 0.75"照旧可能
-- 成立 —— 假绿。所以 harness 先拿 manifest 的 cameras.transparent_gi 与本文件逐数对账，
-- 不一致直接抛 rc=3（不静默按其中一份跑）。
--
-- 相机 y = 1.0（不是 blend_lit 的 0.0）：红块高 2 m、立在 y=0 地面上，只有抬高视线
-- 才能让它的 4 个世界角点全部落在画内 —— 互斥守卫用的是真实 silhouette，不是外接盒。
return {
    mode = "fps",
    position = { 0.0, 1.0, 6.0 },
    target = { 0.0, 1.0, 0.0 },
    fovDegrees = 45.0,
    near = 0.1,
    far = 100.0,
    trackball = { sensitivity = 0.005, zoom = 0.03 },
    fps = { speed = 0.4, sensitivity = 0.003 },
}
