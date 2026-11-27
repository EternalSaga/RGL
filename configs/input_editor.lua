-- wx 编辑器的动作映射（`--wx` 时优先读本文件；缺它回落 input.lua 并 warn 一次）。
-- 与 input.lua 的唯一差别 = 左键让给编辑器笔画，轨道改到右键；其余动作同名同义。
-- 设计稿 docs/输入与相机控制_设计.md §3；面板/交互驱动见 rgl/app/main_wx.cppm +
-- rgl/app/main_mesh_doc_ui.cppm。
return {
    deadzone = 0.15,
    actions = {
        -- 相机移动（fps 模式平移）
        camera_forward = { "key:W", "key:Up", "pad:left_y-" },
        camera_back    = { "key:S", "key:Down", "pad:left_y+" },
        camera_left    = { "key:A", "key:Left", "pad:left_x-" },
        camera_right   = { "key:D", "key:Right", "pad:left_x+" },
        -- 视角：右键拖 = 轨道；滚轮 = 缩放（左键留给编辑器工具）
        look_x         = { "mouse:motion_x", "pad:right_x" },
        look_y         = { "mouse:motion_y", "pad:right_y" },
        orbit          = { "mouse:right", "pad:right_shoulder" },
        zoom           = { "wheel:y", "pad:left_trigger+" },
        -- 编辑器笔画（交互驱动也直接读左键 level；这条让配置面保持单一来源）
        editor_paint   = { "mouse:left" },
        -- 调试/交互
        debug_log_pose = { "key:F1" },
        interact       = { "key:E", "pad:south" },
        confirm        = { "key:Enter", "pad:south" },
        cancel         = { "key:Escape", "pad:east" },
    },
}