--!role experimental config engine
-- 物理演示（qa/configs/proc_physics）的诊断门：**渲染门全关**，跑的就是交付渲染路径；
-- 唯一例外 = `config_reload`（脚本开发场：改 physics_demo.lua 下一帧生效）。
--
-- 键集合沿用 qa/configs/proc_scene（那份是"每一项都关掉好让着色链塌成闭式可解"，
-- 本场景不做闭式对拍，但这些门本来也都不该为"给人看一个物理演示"而打开）。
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
    -- 物理演示是**脚本开发场**：开配置热重载 = 改 `kdx/data/scripts/physics_demo.lua` 下一帧生效
    -- （帧边界换入，on_start 重跑、脚本 spawn 的塔/球先拆；口径 → physics_script::reload）。
    -- 同一条链还会热套 scene/camera/log_level 与 runtime.lua 的 rtgi.denoise 五枚——那些
    -- 字段都是就地改 ctx 活值，不改图形态；本目录的日常用途（看物理）不受影响。
    config_reload = true,
    shader_reload = false,
    picking = false,        -- 不加 picking/highlight pass（图形态保持交付态）
    rpc = false,            -- 本目录不做 RPC 驱动；要驱动就复制副本后改写此键（同 imgqa probe 的做法）
}
