-- imgqa `ao-gt` 仪器的冻结配置 = qa/configs/readback 的副本（差异清单 → diagnostics.lua
-- 头注）。本文件在 readback 副本上只改两处：`rtgi.enabled = true` + `rtgi.reference = true`。
--
-- 本目录是 `ao-gt` 的载体：GI 网格烘焙与 GT 天空项都会跑，但仪器**只消费 GT 的
-- `rt_gt_sky_cells*`**（SSAO AO 对 GT 天空可见度）。两类产物在同一个 CWD（build/rgl）
-- 落盘，这是引擎既有布局；仪器起跑前会删掉 GT 三件，跑完再从磁盘读——删除是"这次真跑了"
-- 的唯一可靠证据。
--
-- 🔴 网格**故意沿用 proc_scene 的 GI 网格**（探针在 y ∈ [3.5, 5.5]，场景上方）。这会把
-- SSAO 的 0.5 m 近场与 GT 的全天空可见度放在一起量：两者量的不是同一个物理量。**这是被
-- 测量的定义差，不是 bug**——report-only 只报分布，不设画质阈值；把这条读丢，"差异大"
-- 会被当成 "SSAO 算错了"。
--
-- 其余键不动：TAA / FSR 保持关（逐像素配对要求同一帧、无时域状态）；headless = true 是
-- RPC 驱动的前提；出图与回读都走 RPC 端点（/readback、/shot），配置里没有采集开关。
return {
    -- 差异 ③：仪器由 RPC 驱动、无窗口（proc_scene 是 false）。headless_size 与 J1 的
    -- 尺寸三方对账（manifest / `/state` 的 renderWidth/Height / 容器头）同源。
    headless = true,
    headless_size = { 1280, 720 },

    -- 窗口尺寸（headless 下不生效；保留 proc_scene 的原值，除 headless 外一个键都不动）
    win_size = { 1600, 900 },
    show_after = -1,
    present_mode = "immediate",
    ui_font = "",
    ui_font_size = 18.0,

    -- 湿面 G-buffer 调制**钉死关**（= 恒等旁路）。本场景要看的是"球在地面上投了什么"，
    -- 而湿面调制按粗糙度改写 albedo / 粗糙度端点（球的 roughness = 0.35 正落在它的过渡带里），
    -- 会污染"暗斑外逐位不变"这条差分判据。口径同 qa/configs/analytic。
    wet = {
        strength = 0.0,
    },

    -- RTGI 总门**开**（与 readback / proc_scene 副本不同）：`ao-gt` 要 GT 天空项落盘，
    -- 而引擎明确拒绝 reference 单独开——"GT 嵌套在主门内"，所以两枚一起开。
    -- ⚠ 这会让启动期跑 GI 网格烘焙；仪器**只消费** `rt_gt_sky_cells*`，GI 产物不参与判据。
    rtgi = {
        -- 2026-11-22：62b22322 把 restir/nrd_shape/nrd_split_tail 翻成出厂 true，而本靶
        -- 图里没有实时链（restir 蕴含 realtime，默认 false）⟹ 不钉就启动即失败。三枚
        -- 显式关回翻转前的值 = 本目录自己的选择，不改交付默认（同 proc_scene/proc_physics）。
        restir = false,
        nrd_shape = false,
        nrd_split_tail = false,
        enabled = true,
        -- GT 离线参考路径追踪的门（RTGI GT 刀 6-A/6-B）：开 = 额外启用 VK_KHR_ray_tracing_pipeline
        -- + rayTracingPipeline 特性。独立一枚门而不并进 enabled（理由 → configs/runtime.lua 同键
        -- 注释与 docs/rtgi_gt_参考路径追踪.md §5 前置 2）。本目录**必须**开它才能拿到 GT 天空项。
        reference = true,
        -- SH9 探针网格烘焙参数（RTGI 批 2 刀 5，决定 F；门开后生效）。
        -- 🔴 AABB/分辨率/射线数**显式写死在这里**——`imgqa rtgi-grid` 的闭式侧解析同一份配置
        -- 对账落盘的 probes.bin（任何一侧"自动算包围盒"= 第二个来源，场景一改就漂）。
        -- 版面选择（绑本场景实体，换场景要重算）：
        --  · y ∈ [3.5, 5.5]：全部探针**高于六个物体**（盒顶 0.9 / 球顶 1.0）且离两墙外侧面
        --    ≥ 0.45 m ⟹ **没有探针落在几何体内**（闭式侧的可见集闭式解与逐射线重放都以此为
        --    前提，工具守卫逐探针复核，被未来改场景破坏时当场拒跑）。
        --  · x ∈ [−3.5, 2.5]、z ∈ [−4.5, 1.5]：躲开墙 A（z=−5）与墙 B（x=−4）的板体，
        --    并把三枚球/三枚盒整个罩进下方视野——方向性信号（l=1）正是"墙的反照率往探针上拉"。
        --  · res 8×4×8 = 256 探针；rays 256→1024（高档 262144 条 ray query，启动期量级毫秒，
        --    与刀 4 探针的 9 万条同档）。
        grid = {
            aabb_min = { -3.5, 3.5, -4.5 },
            aabb_max = { 2.5, 5.5, 1.5 },
            res = { 8, 4, 8 },
            rays_per_probe = 256,
        },
    },

}
