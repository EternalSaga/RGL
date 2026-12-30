--!role config engine
-- 试玩固定机位：从南侧高一点看广场南路口（主角出生 (16,24) 与宝箱 (16,20) 都在画面内）。
-- 实测这组值在 1280×720 下主角与宝箱不互相遮挡；play 层不追相机，WASD 只走主角。
-- mode=trackball：相机键位不做平移，避免和主角抢 WASD；鼠标仍可绕看。
return {
    mode = "trackball",
    position = { 2.0, 5.2, 9.5 },
    target = { 0.25, 0.5, 2.5 },
    fovDegrees = 45.0,
    near = 0.1,
    far = 200.0,
    trackball = { sensitivity = 0.005, zoom = 0.03 },
    fps = { speed = 2.0, sensitivity = 0.003 },
}
