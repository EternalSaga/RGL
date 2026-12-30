--!role config engine
-- 运行形态：headless，帧号钉死（出图走 RPC `/shot`）。
--
-- 与 shadow_grain 同形态（headless + 第 8 帧出图）：本靶静态（spin=false），两臂同帧同机位，
-- 帧号是量具的组成部分而不是采集细节。出图名与帧号是 `POST /shot` 的请求字段（每臂一张），
-- 不在本文件里；本文件只钉创建期量。
return {
    headless = true,
    headless_size = { 1280, 720 },
    win_size = { 800, 600 },
    show_after = -1,
    present_mode = "immediate",
    ui_font = "",
    ui_font_size = 18.0,

    aa = "off",             -- 时域滤波会把影缘像素与邻域混合，cov 的区域均值跨帧不稳
    wet = {
        strength = 0.0,     -- 湿面调制只改延迟几何的 albedo/粗糙度，对本靶是纯噪声源
    },

    -- 2026-11-22：62b22322 把 denoise_shape/denoise_split_tail 翻成出厂 true，而本靶图里
    -- 没有实时链（denoise_shape 蕴含 realtime，默认 false）⟹ 不钉就启动即失败。两枚显式关回
    -- 翻转前的值 = 本目录自己的选择，不改交付默认（同 proc_scene/proc_physics）。
    rtgi = {
        denoise_shape = false,
        denoise_split_tail = false,
    },
}
