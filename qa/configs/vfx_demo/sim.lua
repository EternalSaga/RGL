--!role config engine
-- 时间策略数据档：deterministic 60 Hz = 一帧一固定步。
-- VFX 帧槽吃 FrameTime.dtSeconds ⟹ 效果时间 = 帧数 / 60，`--start-frame N` 的帧号与效果
-- 时间一一对应（截图验收的读数口径，见 runtime.lua 头注）。
return {
    mode = "deterministic",
    fixed_hz = 60,
    max_sub_steps = 4,
    frame_delta_clamp_seconds = 0.1,
}
