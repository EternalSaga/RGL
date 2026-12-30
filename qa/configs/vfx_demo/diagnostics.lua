--!role config engine
-- VFX 验收场景的诊断门：**全部关**（跑交付渲染路径；VVL 保持开）。
--
-- 键集合与 qa/configs/water_proc 逐字相同。`rpc = false` 只是仓库里这份的默认：
-- `just shot`（tools/smoke.py）在 staging 副本里会自动打开 rpc / rpc_port（出图通路 =
-- RPC `POST /shot`），所以这里不需要、也不该预先写 true。
--
-- ⚠ 阴影键不在本文件（住同目录 shadow.lua）；旧键 shadow_pass 在这里出现即启动失败。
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
    picking = false,
    rpc = false,
}
