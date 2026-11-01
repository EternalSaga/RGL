-- 诊断门：只留「headless 自截 + 退出」所需，其余全关（少关一项就多一个未知量）。
--
-- 本靶的读数**只吃 PNG**：两臂各一次 llm_debug 自截（runtime.lua 的 llm_shot），不需要
-- RPC（判据没有引擎侧的事实要读——覆盖度是像素域的量）。picking / imgui 开着会往像素上
-- 叠东西，必须关。
return {
    no_vvl = false,         -- VVL 保持开：一次启动的 [error] 计数是干净性背景（人工查日志）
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
    picking = false,
    rpc = false,            -- 判据只吃 PNG；RPC 门开着只会多一条时序面
}
