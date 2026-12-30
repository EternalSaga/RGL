--!role config engine
-- 诊断门：只留「headless 出图」所需，其余全关（少关一项就多一个未知量）。
--
-- 本靶的读数**只吃 PNG**：两臂各一次 `POST /shot`（出图名与帧号是请求字段，不在本目录里）。
-- 判据没有别的引擎侧事实要读（覆盖度是像素域的量），但采集通路本身今天就只有 RPC 这一条
-- （git:docs/截图通路收敛_plan.md），所以 rpc 是**承重**门而不是「顺手开着」。
-- picking / imgui 开着会往像素上叠东西，必须关。
return {
    no_vvl = false,         -- VVL 保持开：一次启动的 [error] 计数是干净性背景（人工查日志）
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
    rpc = true,             -- 🔴 承重：本靶唯一的采集通路 = RPC `POST /shot`
      rpc_port = 8788,      --    （只绑 127.0.0.1；imgqa 的单实例纪律下用固定口）                            -- 判据只吃 PNG，但 PNG 就是这条通路给的（POST /shot）。
}
