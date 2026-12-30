--!role experimental config engine
-- 相机参数（机位由场景档 camera 给；这里只放光学/控制参数，避免机位冲突）。
return {
    fovDegrees = 45.0,
    near = 0.1,
    far = 200.0,
    trackball = { sensitivity = 0.005, zoom = 0.03 },
    fps = { speed = 2.0, sensitivity = 0.003 },
    follow = { rotate = false, sensitivity = 0.004 },
}
