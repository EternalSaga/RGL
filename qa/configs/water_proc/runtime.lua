-- 程序化场景的运行模式（RTGI 批 2）。
--
-- 🔴 `headless = false` 是**这条配置存在的理由之一**：本目录首先是给**人**开窗口亲眼看
-- （`just run-procedural`），而 qa/configs/analytic 那份是 headless 的——直接复制过来会开不出窗口
-- （headless 走 VK_EXT_headless_surface，脱开 SDL/compositor，根本没有窗）。
-- 一次性截图不受影响：`just shot --config-base qa/configs/proc_scene` 走 tools/smoke.py，
-- 它在 staging 副本里把 `headless` **改成 true**、并打开 `diagnostics.rpc`/`rpc_port`
-- （键命中数异常会直接报错；采集通路 = RPC `POST /shot`，配置里没有自截开关），
-- 所以仓库里这份保持窗口模式，而截图那条命令照旧出图，两边都不需要"跑完复原"。
--
-- 本目录不做一次性截图：它是给人开窗看的那份（`headless = false` 就是它的存在理由）。
return {
    headless = false,
    headless_size = { 1280, 720 },

    -- 交互窗尺寸（本目录的主用途 = 人眼看，故给一个够大的窗）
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

    -- RTGI 总门（批 2 刀 4 起本目录要跑启动期 ray query 命中探针，`--set rtgi.enabled=true`
    -- 需要键**恰好命中 1 次**——tools/smoke.py::patch_lua 的护栏。默认关：本目录的日常用途
    -- （人眼看 + 逐位差分）不吃 RT，探针只在刀 4 的验收冒烟里显式开门跑。
    rtgi = {
        enabled = false,
        -- GT 离线参考路径追踪的门（RTGI GT 刀 6-A/6-B）：开 = 额外启用 VK_KHR_ray_tracing_pipeline
        -- + rayTracingPipeline 特性。独立一枚门而不并进 enabled（理由 → configs/runtime.lua 同键
        -- 注释与 docs/rtgi_gt_参考路径追踪.md §5 前置 2）。
        -- 本目录是 GT 一期的场景载体：`--set rtgi.reference=true` 时跑相机主射线对拍 + 探针天空项。
        reference = false,
        denoise_shape = false,
        denoise_split_tail = false,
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

    -- 水面 v0 试点档（2026-12-09）：程序化场景 + 屏幕空间 compute 水。
    -- 本目录的用途 = 人眼看水线/折射/吸收/岸线泡沫，并给 `just shot` 一张水档截图。
    -- v0 与 TAA/SSR/ao_apply 互斥（planWater 会拒绝），本目录三档都保持默认关。
    water = {
        enabled = true,
        level = 0.35,
        wave_scale = 2.2,
        wave_speed = 1.4,
        normal_strength = 0.22,
        refraction = 0.006,
        absorption_distance = 1.2,
        absorption_color = { 0.40, 0.16, 0.08 },
        shallow_color = { 0.08, 0.32, 0.34 },
        deep_color = { 0.015, 0.05, 0.09 },
        reflection_color = { 0.50, 0.65, 0.80 },
        f0 = 0.02,
        depth_scale = 2.5,
        foam_depth = 0.18,
        foam_strength = 0.30,
    },

}
