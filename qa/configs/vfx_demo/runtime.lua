--!role config engine
-- VFX P1 真机验收场景（qa/configs/vfx_demo）的运行模式。
--
-- ## 用途与跑法
--
-- headless 固定机位给 `fireball` / `ice_spike` 出关键帧截图（下批 P3 才接 play_script /
-- 编辑器 / marker 事件）。触发 = **环境变量** `KDX_VFX_PROBE=<效果 id>`（P1 QA 探针，
-- 读点在 kdx/app/render_features/main_vfx.cppm；无 env = 空场景，只画地面与背景）。
--
--   KDX_VFX_PROBE=fireball  just shot --config-base qa/configs/vfx_demo --name vfx_fireball_f36 --start-frame 36
--   KDX_VFX_PROBE=ice_spike just shot --config-base qa/configs/vfx_demo --name vfx_ice_f30     --start-frame 30
--
-- ## 帧号 ↔ 效果时间（deterministic 60 Hz，一帧一固定步）
--
-- `--start-frame N`（绝对帧号，1 起）截的是 frameId = N−1 那一帧；VFX 帧槽在每帧
-- preRenderList（renderlist 之前，点光同帧）推进一次、从第 0 帧起每帧 dt = 1/60 s ⟹ 截帧时
-- 效果时间 = N/60 s。
-- 于是 fireball 的 `hit` @0.60 s = `--start-frame 36`，ice_spike 的 `hit` @0.50 s = 30。
--
-- ## 其余键
--
-- `wet.strength = 0`：湿面 G-buffer 调制钉死关（恒等旁路）——本场景量的只是粒子，别让
-- 后处理改写底色口径（同 qa/configs/analytic / water_proc）。
-- `vfx.enabled = true`：创建期门，开 ⟹ 图里落 vfx_copy / vfx_sim / vfx_draw。
-- 水面 / bloom 不写键 = 出厂默认关，不在这里重复。
return {
    headless = true,
    headless_size = { 1280, 720 },
    win_size = { 1280, 720 },
    show_after = -1,
    present_mode = "immediate",
    ui_font = "",
    ui_font_size = 18.0,

    -- 抗锯齿三态显式写出厂值：值不变，但 tools/smoke.py 的 --set 走 patch_lua，要求键
    -- 恰好命中一次 ⟹ 不写这一行就覆写不到（P2 组合验收：--set 'aa="taa"' / 'aa="fsr"'）。
    aa = "off",

    wet = {
        strength = 0.0,
    },

    -- 降噪形状尾两枚出厂默认 true，但它们蕴含实时 GI 链（本场景没有）⟹ 显式关回。
    -- 同 qa/configs/analytic 的注释：不钉就启动即失败（不是本场景选它们，而是它们默认开）。
    rtgi = {
        denoise_shape = false,
        denoise_split_tail = false,
    },

    vfx = {
        enabled = true,
    },
}
