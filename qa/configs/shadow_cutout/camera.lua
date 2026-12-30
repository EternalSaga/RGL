--!role config engine
-- shadow_cutout 机位（MASK 阴影镂空靶）：**必须与 tools/qa_scenes.py 的 CUTOUT_CAM 逐字相同**。
--
-- 两张卡片与它们的地面落区全部在画内、屏幕四边形两两不交（生成器 assert ③/④ 在构建期
-- 逐条投影核对）。这里改一个数，判据的区域就框到别的几何上，而「覆盖度比值 ≈ 0.5」照旧
-- 可能成立 —— asset 侧还会先对账 manifest 的 cameras.cutout，不一致即拒跑（不静默按其中
-- 一份跑，同 blend_lit 的先例）。
--
-- 视线 = 从 (0,3,4.5) 看向原点，fov_v = 45°；光向偏移让落区朝 +x/−z 错开，卡片（y=1）
-- 在屏幕上半、落区（y=0）在下半，互不遮挡。
return {
    mode = "fps",
    position = { 0.0, 3.0, 4.5 },
    target = { 0.0, 0.0, 0.0 },
    fovDegrees = 45.0,
    near = 0.1,
    far = 100.0,
    trackball = { sensitivity = 0.005, zoom = 0.03 },
    fps = { speed = 0.4, sensitivity = 0.003 },
}
