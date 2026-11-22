-- transparent_gi 的采集形态（债-181）。
--
-- 与 blend_lit 的根本差别：那边要 RPC 读透明段条数，本靶**只吃一张图**（`POST /shot`，
-- 第 ≥8 帧）。静止场景（spin=false）+ aa=off ⟹ 该帧可重放、无时域历史项。
return {
    headless = true,
    headless_size = { 1280, 720 },
    win_size = { 800, 600 },
    show_after = -1,
    present_mode = "immediate",
    ui_font = "",
    ui_font_size = 18.0,

    -- 抗锯齿关：pane 边界/红块轮廓的区域归因要一一对应（同 blend_lit 的①）；更关键的是
    -- TAA/FSR 会给"这张图的色相"叠跨帧历史，而本靶是单帧判据。
    aa = "off",

    -- 湿面调制恒等旁路（同 blend_lit）：它按粗糙度改写 albedo，会污染区域颜色。
    wet = {
        strength = 0.0,
    },

    -- 🔴 RTGI 总门：**必须显式写 true**。QA profile 的日常默认是不写这个键（= 关），
    -- 而本靶的整条判据测的就是「GI 可消费时透明段的漫反射改吃 rtgiDiffuse」。
    -- 门关 ⟹ `rtgiGridReady()` 恒 false ⟹ 判据会读到旧形态而把靶判红（正确），
    -- 但本文件的职责是让**被测行为在场**，所以显式开门并在 imgqa 侧自检这个键。
    rtgi = {
        -- 2026-11-22：62b22322 把 restir/nrd_shape/nrd_split_tail 翻成出厂 true，而本靶
        -- 图里没有实时链（restir 蕴含 realtime，默认 false）⟹ 不钉就启动即失败。三枚
        -- 显式关回翻转前的值 = 本目录自己的选择，不改交付默认（同 proc_scene/proc_physics）。
        restir = false,
        nrd_shape = false,
        nrd_split_tail = false,
        enabled = true,
        reference = false,
        -- SH9 探针网格 AABB：覆盖**被测表面（z=1 的板/ref/neutral 条）及其 +Z 前半球**
        -- （z 1.0..4.5、x ±6、y −0.5..4.5）。两条为什么不在盒内的东西：
        --  · z=−2 的 unlit 背景板：它不吃 GI，不是被测表面；探针无需落在那儿。
        --  · z=9 的红色发射板：它是**光源**，不是采样目标。射线从探针出发照样打到它；
        --    把探针放进它内部反而会让起始点落在几何体里。
        -- 🔴 z 下界 = 1.0（不是 −2.5）是实测逼出来的：z<1 的探针在板**背后**，+Z 射线先
        -- 打到半透板本身（RTGI 把 BLEND 当不透明命中面，发射色 = 板 baseColor 中性），
        -- 三线性插值把板自己的 GI 稀释成中性；实测 J3（OPAQUE 板/ref）比值从 1.05 掉到 0.76。
        -- res 16×8×16 / rays 256 与出厂 bistro 同档（bistro 实测 256 射线已收敛）。
        grid = {
            aabb_min = { -6.0, -0.5, 1.0 },
            aabb_max = { 6.0, 4.5, 4.5 },
            res = { 16, 8, 16 },
            rays_per_probe = 256,
        },
    },

    -- 采集帧号 = 8（同 shadow_cutout/blend_sort 的档），它是 `POST /shot` 的请求字段，
    -- 不在本文件里；blend_lit 要 2000 帧是因为它还要在同一次进程里读 /state。
}
