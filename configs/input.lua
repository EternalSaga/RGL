--!role config engine
-- 动作映射（启动期解析；热重载见 main:wiring）。设计稿 docs/输入与相机控制_设计.md §3。
-- 动作 = 一组绑定；同一动作多绑定取 OR / 绝对值最大。绑定语法大小写不敏感：
--   key:<名字>          键盘字母/数字/Space/Enter/Escape/Up/Down/Left/Right/F1..F12
--   mouse:<left|right|middle|x1|x2|motion_x|motion_y>
--   wheel:y             滚轮垂直增量（冲量）
--   pad:<按钮名>         手柄按钮（south/east/west/north/...）
--   pad:<轴名>[+|-]      手柄轴，末位符号定正负（left_x/left_y/right_x/right_y/trigger）
-- 🔴 未知前缀/键名/按钮名/非法死区/actions 非表/重复动作/空动作 = 启动失败，绝不静默回落。
--    缺这份文件才回落内置默认表（WASD/左键/滚轮/F1），warn 一次。
return {
    deadzone = 0.15,  -- 手柄轴径向死区（0..1）；键盘/鼠标不受影响
    actions = {
        -- 相机移动（fps 模式平移）
        camera_forward = { "key:W", "key:Up", "pad:left_y-" },
        camera_back    = { "key:S", "key:Down", "pad:left_y+" },
        camera_left    = { "key:A", "key:Left", "pad:left_x-" },
        camera_right   = { "key:D", "key:Right", "pad:left_x+" },
        -- 视角（orbit 按住时消费鼠标增量；手柄右摇杆配合 right_shoulder）
        look_x         = { "mouse:motion_x", "pad:right_x" },
        look_y         = { "mouse:motion_y", "pad:right_y" },
        orbit          = { "mouse:left", "pad:right_shoulder" },
        zoom           = { "wheel:y", "pad:left_trigger+" },
        -- 调试/交互（interact/confirm/cancel 由 P2/P3 消费）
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
