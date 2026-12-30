--!role config engine
return {
    headless = true,
    headless_size = { 1280, 720 },
    win_size = { 800, 600 },
    show_after = -1,
    present_mode = "immediate",
    ui_font = "",
    ui_font_size = 18.0,
    -- 批 15.2B：湿面 G-buffer 调制**钉死关**。本靶的 backdrop 走 deferred_geometry 写 G-buffer，而调制就住在这条路上（闭式混合式的
    -- dst 因此必须是已知量）。闭式解不认识湿面调制 ⟹ 不钉则 albedo 压暗/粗糙度端点改写
    -- 材质观测值，四个判据区一起失准。strength=0 = 恒等旁路（逐位 no-op）。
    -- ⚠ 2026-10-18 本靶切 deferred 后这道门从「双保险」变成**承重**：湿面调制只住在
    -- deferred_geometry.frag.slang（已删除的 forward 路根本不经过该文件），k=0 走恒等旁路分支。
    wet = {
        strength = 0.0,
    },
    -- 2026-11-22：ReSTIR/去噪 出厂默认翻成 true 后本靶启动即失败（restir 蕴含 realtime、
    -- denoise_split_tail 蕴含 denoise_shape，而本靶内建图没有实时链）。闭式解本来就是
    -- RTGI 关态，显式钉回 62b22322 翻转前的三枚默认值（wet_spec_filter 那枚键已随
    -- 债-204 摘链删除，无需再钉）。
    rtgi = {
        denoise_shape = false,
        denoise_split_tail = false,
    },
}
