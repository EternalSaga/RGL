--!role config engine
-- configs/training.lua — dev-only 训练子系统配置模板（阶段 3B-2a / 3B-2b-4）。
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
    -- loss 口径：`"l2"` = 线性 HDR RGB 的 L2 占位原语（既有路径逐位不变）；
    -- `"l2_temporal"` = 空间 L2 + 时域 L1 warp（K=1 prev-out detach，论文 eq.3 口径，
    -- 需要 frame_index >= 1 且有上一帧 GT 与当前帧 velocity 输入）。
    loss = "l2",
    -- 时域项权重 λ_T（仅 loss="l2_temporal" 合法；缺省 0.05；有限且 ∈ [0, 1e6]；
    -- loss="l2" 时出现该键 = fail-fast）。
    -- temporal_weight = 0.05,
    -- 阶段 3B-2b-4 dev-only host 优化器（GPU 优化器 pass 未做；默认关闭零影响）。
    -- optimizer = "none" | "sgd" | "adam"（缺省 none；非 none 时要求 enabled=true，
    -- 且参数写者被优化器接管：训练中 fsr.tunables 热重载不静默覆盖，需显式重置/重启）。
    optimizer = "none",
    -- 学习率：有限且 ∈ [0, 1e6]；optimizer 非 none 时必填且 > 0（缺省 0 仅 none 合法）。
    -- learning_rate = 0.0,
    -- 优化器总步数上限：0 / 缺省 = 不限（每完成一帧可步进一次）；正数 = 达上限后停止
    -- 更新（参数保持、不再改参数缓冲/不再写候选文件）。夹具用 1。
    steps = 0,
    -- 候选参数文本文件输出路径：optimizer 非 none 时必填非空，文件名不得为 runtime.lua；
    -- 候选参数另落文件，绝不自动改 runtime.lua / 交付默认。
    -- candidate_path = "build/training_candidate.lua",
}
