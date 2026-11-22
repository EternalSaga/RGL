-- imgqa `readback` 仪器的冻结配置 = qa/configs/proc_scene 的副本（差异清单 → diagnostics.lua
-- 头注）。本文件只改一处：`headless = true`。
--
-- 差异 ③ 的理由：`imgqa readback` 由 RPC 驱动、无窗口可看，headless 是它的运行形态；
-- proc_scene 那份是给人开窗看的（headless = false 是它存在的理由之一）。除这一处外
-- **一个键都不动**——采集走 `/readback`（RPC 端点，不是配置开关），
-- 以及 TAA / FSR / RTGI 保持关（J4 的可重复性判据依赖无时域状态）。
--
-- 程序化场景的运行模式（RTGI 批 2）——本副本与 proc_scene 的差别只有 `headless`：
-- 本目录由 `imgqa readback` 的 RPC 会话驱动，全程无窗口可看（差异 ③ 的理由见文件头）。
--
-- 🔴 本文件**不是**给人开窗看的那份：`headless = true` 是本目录存在的理由之一（读回口
-- 由 RPC 驱动、无窗口），而 proc_scene 那份是 false + 交互窗。不要照 proc_scene 的
-- 注释把这里改回窗口模式——那会让 `Engine` 的 headless 前提当场不成立。
--
-- 与 proc_scene 同口径：本仪器走 RPC `/readback`，配置里不留任何采集开关。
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

    -- RTGI 总门**保持关**（与 proc_scene 同值）：`imgqa readback` 量的是 G-buffer / AO，
    -- 不吃 RT；而 J4 的可重复性依赖「无时域状态、无启动期探针」。要跑 GT 请用 proc_scene。
    rtgi = {
        -- 2026-11-22：62b22322 把 restir/nrd_shape/nrd_split_tail 翻成出厂 true，而本靶
        -- 图里没有实时链（restir 蕴含 realtime，默认 false）⟹ 不钉就启动即失败。三枚
        -- 显式关回翻转前的值 = 本目录自己的选择，不改交付默认（同 proc_scene/proc_physics）。
        restir = false,
        nrd_shape = false,
        nrd_split_tail = false,
        enabled = false,
        -- GT 离线参考路径追踪的门（RTGI GT 刀 6-A/6-B）：开 = 额外启用 VK_KHR_ray_tracing_pipeline
        -- + rayTracingPipeline 特性。独立一枚门而不并进 enabled（理由 → configs/runtime.lua 同键
        -- 注释与 docs/rtgi_gt_参考路径追踪.md §5 前置 2）。本目录不动它。
        reference = false,
        -- SH9 探针网格烘焙参数（RTGI 批 2 刀 5，决定 F；`--set rtgi.enabled=true` 开门后生效）。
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
