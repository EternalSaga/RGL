--!role config engine
-- imgqa `readback` 仪器的冻结配置（= qa/configs/proc_scene 的副本，只改三处）。
--
-- 本目录存在的理由：`imgqa readback` 用 RPC `POST /readback` 取同帧 raw 回读并做四条常驻
-- 判据（容器契约 / 8-bit 投影对拍 / AO 阳性锚点 / 两次请求逐字节相同）。配置目录、输出目录、
-- 帧号、阈值一律不做 flag —— 能调 = 能调绿。故这里把采集形态钉死，工具只读不写。
--
-- 与 proc_scene 的三处差异（每处在被改的文件头注里各写一次理由）：
--   1. 本文件 `rpc = true`（仪器要 RPC 驱动；proc_scene 为「人眼看」保持 false）。
--   2. scene.lua 的 `ao.strength = 0.5`（J3 要量到遮蔽量；strength=0 时 shader 早退写全 1）。
--   3. runtime.lua 的 `headless = true`（仪器无窗口；proc_scene 为交互窗保持 false）。
-- 其余键一个不动：TAA / FSR / RTGI 全关是 J4（两次请求逐字节相同）成立的前提——任何时域
-- 状态都会让同一进程内的第二次回读与第一次不同，J4 就变成在量噪声。
--
-- 诊断门**全部关**（rpc 是唯一例外，见下）：`imgqa readback` 量的是交付渲染路径的
-- G-buffer / AO，任何诊断 dump 都会改变图或额外占带宽。
--
-- 保留显式写出的理由与 proc_scene 同：整目录 KDX_CONFIG_DIR 用法下，缺键 = 回落默认，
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
    picking = false,        -- 不加 picking/highlight pass（图形态保持交付态）
    -- 差异 ①：`imgqa readback` 必须发 `POST /readback`，故 RPC 门开（proc_scene 是 false）。
    -- 这不是「顺手打开」：/readback 端点只在 diagnostics.rpc 门开时存在，关着仪器根本取不到
    -- 原始回读——那会让 J1/J2/J3/J4 全部失去输入（本工具宁可起不来也不静默降级）。
    rpc = true,
}
