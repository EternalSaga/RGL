--!role experimental config engine
-- 时间策略数据档（确定性议题二 T1）：全部时间参数只住这里，C++ 不保留同名常量。
return {
    mode = "deterministic",       -- QA 档：1 帧恰好 1 tick，保住「一帧一激励」语义
    fixed_hz = 60,                    -- 物理固定步频率；合法 [10, 1000]
    max_sub_steps = 4,                -- 实时档单帧最多追几步；合法 [1, 16]
    frame_delta_clamp_seconds = 0.1,  -- 帧间 dt 上限（秒）；合法 [0.01, 1]
}
