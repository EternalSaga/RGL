--!role config engine
-- wx 编辑器的动作映射（`--wx` 时优先读本文件；缺它回落 input.lua 并 warn 一次）。
-- 与 input.lua 的唯一差别 = 左键让给编辑器工具，轨道改到右键；其余动作同名同义。
-- 设计稿 docs/输入与相机控制_设计.md §3；面板/交互驱动见 kdx/app/main_cell_panel.cppm +
-- kdx/app/subsystems/cellmap/main_cell_map_ui.cppm（左键 level 直接读，不经过 action 名）。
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
        -- 调试/交互
        debug_log_pose = { "key:F1" },
        interact       = { "key:E", "pad:south" },
        confirm        = { "key:Enter", "pad:south" },
        cancel         = { "key:Escape", "pad:east" },
        -- 编辑器撤销/重做：走动作层（wx 不再特判 Ctrl+Z/Y）。点号动作名在 Lua 里必须用
        -- ["..."] 方括号键；带修饰键的绑定精确匹配（ctrl+shift+z 不会同时触发 ctrl+z）。
        ["editor.undo"] = { "key:ctrl+z" },
        ["editor.redo"] = { "key:ctrl+y", "key:ctrl+shift+z" },
        ["editor.save"] = { "key:ctrl+s" },
        -- 物理演示：F/G/R 迁成动作（遗留 InputEvents 已删）
        ["physics.throw"] = { "key:F" },
        ["physics.push"]  = { "key:G" },
        ["physics.reset"] = { "key:R" },
    },
}