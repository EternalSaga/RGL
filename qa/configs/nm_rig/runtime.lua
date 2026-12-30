--!role config engine
-- nm_rig 运行时：headless + RPC 连拍（正文沿用 qa/configs/env_band 同一套，理由见其头注）。
--
-- 为什么走 RPC /shotburst：phase-lock 口径要**同一进程内连续 16 帧**（16 个抖动相位），
-- 单张出图那条做不到。连拍的起始帧走绝对帧锚（/shotburst 的 start_frame，债-89），
-- 帧数与相位对齐由 harness 保证。采集通路只有一条 = RPC（git:docs/截图通路收敛_plan.md）。
--
-- 1280×720 = 与 bistro 报障口径一致（画面角分辨率 45°/720 = 0.0625°/px 是整套闭式预测的
-- 分母，换分辨率要连带重算 manifest.extra.probe，别在这里随手改）。
return {
    headless = true,
    headless_size = { 1280, 720 },
    win_size = { 800, 600 },
    show_after = -1,
    present_mode = "immediate",
    ui_font = "",
    ui_font_size = 18.0,
    -- 批 15.2B：湿面 G-buffer 调制**钉死关**。本靶测的是时域带边/相位锁定（闭式预测表
    -- 是整套判据的分母），湿面调制会改材质观测值、与抖动相位无关地污染连拍差分。
    -- strength=0 = 恒等旁路（逐位 no-op）。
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
