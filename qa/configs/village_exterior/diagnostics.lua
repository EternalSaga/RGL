--!role experimental config engine
-- 程序化场景（qa/configs/proc_scene）的诊断门：**全部关**，跑的就是交付渲染路径。
--
-- 键集合与 qa/configs/analytic 逐字相同（那份是"每一项都关掉好让着色链塌成闭式可解"，
-- 本场景不做闭式对拍，但这些门本来也都不该为"给人看一个程序化场景"而打开）。
-- 保留显式写出的理由与 analytic 同：整目录 KDX_CONFIG_DIR 用法下，缺键 = 回落默认，
-- 而"回落"与"我关掉了它"在画面上可能同形、在归因上完全不同。
--
-- ⚠ 阴影键不在本文件（批 N6b 起住同目录 shadow.lua）；旧键 shadow_pass 在这里出现即启动失败。
return {
    no_vvl = false,
    no_hdr = false,
    no_present = false,
    vtx_canary = false,
    texel_canary = -1,
    style_dist = false,
    tex_dist = false,
    texture_force_size = 0,
    texture_force_white = false,
    texture_force_unorm = false,
    profiler = 0,
    imgui = false,
    config_reload = false,
    shader_reload = false,
    picking = true,         -- 🔴 本目录刻意与 proc_scene 不同：网格编辑器要 highlight pass 进图
                            -- （选中一格亮一格）。picking/highlight 同门，故两者一起开。
                            -- 无选中时 highlight 零 draw，画面不变；选中由 view 快照下发。
    rpc = false,            -- 本目录不做 RPC 驱动；要驱动就复制副本后改写此键（同 imgqa probe 的做法）
}
