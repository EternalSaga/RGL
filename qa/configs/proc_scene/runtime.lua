-- 程序化场景的运行模式（RTGI 批 2）。
--
-- 🔴 `headless = false` 是**这条配置存在的理由之一**：本目录首先是给**人**开窗口亲眼看
-- （`just run-procedural`），而 qa/configs/analytic 那份是 headless 的——直接复制过来会开不出窗口
-- （headless 走 VK_EXT_headless_surface，脱开 SDL/compositor，根本没有窗）。
-- 一次性截图不受影响：`just shot --config-base qa/configs/proc_scene` 走 tools/smoke.py，
-- 它在 staging 副本里把 headless / llm_debug 两个键**改成 true**（键命中数 ≠ 1 会直接报错），
-- 所以仓库里这份保持窗口模式，而截图那条命令照旧出图，两边都不需要"跑完复原"。
--
-- `llm_debug = false` 同理：为 true 时引擎拍完 delay_frames 帧就退出，人来不及看。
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
    },

    llm_debug = false,
    llm_shot = {
        file = "screenshots/proc_scene.png",
        size = { 1280, 720 },
        delay_frames = 8,
    },
}
