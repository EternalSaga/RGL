--!role experimental config engine
-- 时间策略数据档（确定性议题二 T1）：全部时间参数只住这里，C++ 不保留同名常量。
--
-- 本目录 = 网格编辑器 spike 的无头验收场景：占位探针按帧号驱动（第 5/7/9/11 帧落笔），
-- 所以用 deterministic 档 = 1 渲染帧恰好 1 个模拟 tick，保证同帧号同一画面。
-- 编辑器物理接入后，试玩也复用这一份固定步；倍速只在 realtime 档有效。
return {
    mode = "deterministic",           -- QA 档：1 帧恰好 1 tick，保住「一帧一激励」语义
    fixed_hz = 60,                    -- 物理固定步频率；合法 [10, 1000]
    max_sub_steps = 4,                -- 实时档单帧最多追几步；合法 [1, 16]
    frame_delta_clamp_seconds = 0.1,  -- 帧间 dt 上限（秒）；合法 [0.01, 1]
}