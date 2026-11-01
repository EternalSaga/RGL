-- 运行形态：headless + 自截自退，帧号钉死。
--
-- 与 shadow_grain 同形态（llm_shot.delay_frames = 8、不走 RPC）：本靶静态（spin=false），
-- 两臂同帧同机位，帧号是量具的组成部分而不是采集细节。imgqa 只改副本的
-- llm_shot.file（每臂一张），其余键由本文件钉死。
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

    llm_debug = true,       -- 引擎在第 delay_frames 帧自截后退出（imgqa 只读 PNG）
    llm_shot = {
        file = "screenshots/shadow_cutout.png",
        size = { 1280, 720 },
        delay_frames = 8,
    },
}
