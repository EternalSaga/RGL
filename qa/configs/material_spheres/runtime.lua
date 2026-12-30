--!role config engine
-- material_spheres 运行模式：headless 画幅 = manifest 的 captureSize（1280×720）；
-- aa 关（分桶像素 = 当帧光栅结果，无时域/空间滤波混边）；湿面全局门关（见 scene.lua）。
-- RTGI 实时/分通道尾显式关（本靶图里没有实时链；默认 denoise 两枚为 true 时 intents 不合法）。
return {
    headless = true,
    headless_size = { 1280, 720 },
    win_size = { 800, 600 },
    show_after = -1,
    present_mode = "immediate",
    ui_font = "",
    ui_font_size = 18.0,
    aa = "off",
    wet = {
        strength = 0.0,
    },
    rtgi = {
        denoise_shape = false,
        denoise_split_tail = false,
        reference = false,
    },
}
