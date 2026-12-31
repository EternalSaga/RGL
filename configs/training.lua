--!role config engine
-- configs/training.lua — dev-only 训练子系统配置模板（阶段 3B-2a）。
-- 出厂 configs/subsystems.lua **不声明** training ⟹ 本文件即使在场也零挂载；
-- 只有 dev 配置目录在 subsystems.lua 里显式加
--   { name = "training", config = "training.lua" }
-- 才会装载。训练子系统本身不新增 fsr.tunables 键（sharpness 键为 3B-2b-1 夹具加入，
-- 默认 0.2 不变）；交付默认画面/参数不受影响。
return {
    -- 训练模式激活门（false = 声明了也不增强化/能力位/图特性）。
    enabled = false,
    -- gt-dynamic-seq-v1 数据集目录（enabled=true 时必填非空；GT 帧 = 输出分辨率线性 HDR
    -- rgba32_sfloat KDXRAW01，来自 manifest frames[frame_index].gt）。
    -- dataset = "path/to/build/gt_dataset/<seq>",
    -- manifest frames 下标（默认 0）。
    frame_index = 0,
    -- 占位 loss 口径（当前只支持线性 HDR RGB L2；正式 loss 后续替换）。
    loss = "l2",
}
