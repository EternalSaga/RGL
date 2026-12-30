--!role config engine
-- material_spheres 诊断门：默认 material_debug = "off"（跑起来零额外 pass）。
-- 分桶采集时用 `--set diagnostics:material_debug="\"diffuse_base\""` 等切到四个标定视图；
-- 其余门全关（rpc 开 = `/shot {"attachment":...}` 采集通路；no_vvl 关 = VVL 生效）。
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
    material_debug = "off",
    rpc = true,
    rpc_port = 8788,
}
