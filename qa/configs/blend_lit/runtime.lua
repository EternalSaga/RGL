--!role config engine
return {
    headless = true,
    headless_size = { 1280, 720 },
    win_size = { 800, 600 },
    show_after = -1,
    present_mode = "immediate",
    ui_font = "",
    ui_font_size = 18.0,

    -- 抗锯齿**关**。两条理由，第二条是承重的：
    -- ① TAA/FSR 会把 pane 边界的像素与邻域混合，区域归因（"这块像素属于哪个 pane"）
    --    在边界上失去一一对应；
    -- ② 更关键：透明段**不写深度**（git:docs/透明混合管线_plan.md §4），velocity 因此不可信，
    --    开 TAA 等于给"双臂像素差"这个读数叠一个跨帧历史项 —— 重放时差值会随历史长度漂。
    -- aa="off" 让交付图 = 当帧光栅结果，一次启动一个确定读数。
    aa = "off",

    -- 湿面 G-buffer 调制**钉死关**。调制只住在 deferred_geometry.frag.slang，本靶的
    -- backdrop 与 OPAQUE 臂的三支 pane 都走那条路；strength=0 = 恒等旁路（逐位 no-op）。
    -- 对本靶它是**双保险**（两臂同乘，不会造出假的"双臂不同"），但别删：不钉则
    -- albedo 压暗/粗糙度端点改写材质观测值，"背景板竖条"的读数跨重放就不稳。
    wet = {
        strength = 0.0,
    },

    -- ── 采集形态：本文件只钉**创建期量**（画幅 / aa / 湿面门），出图不在这里 ──────────
    -- 出图名与帧号是 `POST /shot` 的请求字段（`tools/imgqa/blend_lit.cpp` 的 kBlendLitShotFrame
    -- = 2000，原本文件截图段的 delay_frames 同值），透明段条数走 RPC `GET /state` 的
    -- render.transparentDraws。两者由**同一次进程**给出：先热身到目标帧号附近，再读若干回
    -- /state，再 `/shot`，最后 `/quit`。
    -- ⚠ 消费侧仍要求 frame ≥ 2：第 1 帧的读数是装配期默认的空表（见 rpc_schema.lua 注），
    --   与采集通路无关。旧形态（引擎自截后自己退、工具轮询到连接断）把「进程什么时候没」
    --   当成采集完成的信号，窗口宽度受帧率支配——换台慢机器就一条也读不到。
    -- 2026-11-22：62b22322 把 denoise_shape/denoise_split_tail 翻成出厂 true，而本靶图里
    -- 没有实时链（denoise_shape 蕴含 realtime，默认 false）⟹ 不钉就启动即失败。两枚显式关回
    -- 翻转前的值 = 本目录自己的选择，不改交付默认（同 proc_scene/proc_physics）。
    rtgi = {
        denoise_shape = false,
        denoise_split_tail = false,
    },
}
