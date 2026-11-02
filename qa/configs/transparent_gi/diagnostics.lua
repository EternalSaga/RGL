-- 诊断门：只留「headless 出图」所需，其余全关。
--
-- 与 blend_lit 的唯一实质差别 = `rpc = false`：本靶的判据只吃一张自截图，不需要
-- `GET /state` 的引擎侧读数。imgui/picking 开着会往像素上叠东西，必须关。
--
-- VVL 保持开（no_vvl = false）：本命令虽然不把 `[error]` 计数做成判决线，但 VVL 报错
-- 仍然是排查的第一现场；关掉它只会让 shader/描述符错误静默。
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
    picking = false,
    rpc = false,
}
