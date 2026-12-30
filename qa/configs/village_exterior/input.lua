--!role experimental config engine
-- 试玩输入映射（无 editor.lua ⟹ 启动读 input.lua；动作名与相机系统共用，
-- 但 trackball 模式不消费 camera_* 平移，所以 WASD 只会被 play 层拿去走主角）。
return {
    deadzone = 0.15,
    actions = {
        camera_forward = { "key:W", "key:Up", "pad:left_y-" },
        camera_back    = { "key:S", "key:Down", "pad:left_y+" },
        camera_left    = { "key:A", "key:Left", "pad:left_x-" },
        camera_right   = { "key:D", "key:Right", "pad:left_x+" },
        look_x         = { "mouse:motion_x", "pad:right_x" },
        look_y         = { "mouse:motion_y", "pad:right_y" },
        orbit          = { "mouse:right", "pad:right_shoulder" },
        zoom           = { "wheel:y", "pad:left_trigger+" },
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
