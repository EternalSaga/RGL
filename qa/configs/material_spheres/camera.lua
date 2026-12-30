--!role config engine
-- material_spheres 机位（A3d-1 材质标定球靶）：**必须与 tools/qa_scenes.py 的
-- MATERIAL_SPHERES_CAM 逐字相同**（屏幕区域与闭式标定按同一组数投影；换一个数 = 量到别的几何上）。
-- 视线沿 −Z 精确正视（无俯角/偏航）⟹ 世界 x/y → 屏幕 px 是纯线性映射；6 颗球同深度同半径、
-- 屏幕区域互不重叠（manifest 的 calibration.screenRegion 是唯一分桶依据）。
return {
    mode = "fps",
    position = { 0.0, 0.0, 8.0 },
    target = { 0.0, 0.0, 0.0 },
    fovDegrees = 45.0,
    near = 0.1,
    far = 100.0,
    trackball = { sensitivity = 0.005, zoom = 0.03 },
    fps = { speed = 0.4, sensitivity = 0.003 },
}
