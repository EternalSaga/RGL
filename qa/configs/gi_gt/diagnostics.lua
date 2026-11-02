-- imgqa `gi-gt` 仪器的冻结配置（= qa/configs/ao_gt 的副本）。
--
-- 本目录存在的理由：`imgqa gi-gt` 用 RPC `POST /readback` 取同帧 raw 回读（gbuffer_position /
-- gbuffer_normal），再与启动期落盘的四份 cells（高档 total / 高档 surface / GT total / GT
-- bounce）逐像素比辐照度。配置目录、输出目录、帧号、阈值一律不做 flag —— 能调 = 能调绿。
-- 故这里把采集形态钉死，工具只读不写。
--
-- 与 ao-gt 副本的差异只有 `scene.lua` 的 `ao.strength` 0.5 → 0.0（本仪器不消费 SSAO；
-- 理由 → scene.lua 头注）。`rtgi.enabled = true` + `rtgi.reference = true` 两枚门与网格
-- 参数原样保留——GT 总传输要两枚同时开（"GT 嵌套在主门内"）。本文件保持 `rpc = true`
-- （/readback 端点只在 RPC 门开时存在）。
--
-- **不变**的键：`headless = true`（runtime.lua）、TAA / FSR 全关（逐像素配对要求无时域状态）。
--
-- 诊断门**全部关**（rpc 是唯一例外，见下）：本仪器量的是交付渲染路径的 G-buffer，任何诊断
-- dump 都会改变图或额外占带宽。
--
-- ⚠ 阴影键不在本文件（批 N6b 起住同目录 shadow.lua）；旧键 shadow_pass 在这里出现即启动失败。
return {
    no_vvl = false,
    no_hdr = false,
    no_present = false,
    vtx_canary = false,
    texel_canary = -1,
    dump_gbuf = -1,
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
    -- 差异 ①：`imgqa gi-gt` 必须发 `POST /readback`，故 RPC 门开（proc_scene 是 false）。
    -- 这不是「顺手打开」：/readback 端点只在 diagnostics.rpc 门开时存在，关着仪器根本取不到
    -- 原始回读——那会让 J1/J2/J3/J4 全部失去输入（本工具宁可起不来也不静默降级）。
    rpc = true,
}
