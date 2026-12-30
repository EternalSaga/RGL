--!role config engine
return {
    headless = true,
    headless_size = { 1280, 720 },
    win_size = { 800, 600 },
    show_after = -1,
    present_mode = "immediate",
    ui_font = "",
    ui_font_size = 18.0,
    -- 批 15.2B：湿面 G-buffer 调制**钉死关**。本靶测的是闭式解探针（GGX+ACES 逐式转录的
    -- 独立第二实现），它不认识湿面调制 ⟹ 不钉则 albedo 压暗/粗糙度端点改写材质观测值，
    -- 逐字节对拍必红。strength=0 = 恒等旁路（逐位 no-op）。
    -- ⚠ 2026-10-18 本靶切 deferred 后这道门从「双保险」变成**承重**：湿面调制只住在
    -- deferred_geometry.frag.slang（已删除的 forward 路根本不经过该文件），k=0 走恒等旁路分支。
    wet = {
        strength = 0.0,
    },
    -- 2026-11-22：62b22322 把 denoise_shape/denoise_split_tail 翻成出厂 true，而本靶图里
    -- 没有实时链（denoise_shape 蕴含 realtime，默认 false）⟹ 不钉就启动即失败。两枚显式关回
    -- 翻转前的值 = 本目录自己的选择，不改交付默认（同 proc_scene/proc_physics）。
    rtgi = {
        denoise_shape = false,
        denoise_split_tail = false,
    },
}
