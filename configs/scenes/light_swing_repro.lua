--!role experimental config scene
-- ⚠ 本档 = `light_swing` 的**固定机位复现版**（相机 = 用户抓到「点光阴影跟着相机滑」那台，见 `docs/在飞帧_plan.md` §3.3.6e）。它不是新激励场景：验收仍用 `light_swing` / `light_orbit_static*`；本档只用于「会话内移相机 vs 同机位冷启动」的对照。
-- 场景档：**非匀速**圆周运动的点光（docs/在飞帧_plan.md §3.3 的 confidence 实验激励源）。
-- 与 `light_orbit` 同一个圆、同一个平均速度，只是角速度随相位在 0.1×..1.9× 之间摆动
-- （摆动吊灯 / 手持光源那种形态）。为什么不用匀速：匀速时历史里永远存着位置相近的样本，
-- 时域复用误差很小；为什么不用瞬移：瞬移不是常见效果，不适合当验收。
-- 巧处：θ = φ + 0.9·sinφ ⟹ φ 是 π 的整数倍时 θ ≡ 0（灯回到圆上起点、与静止对照组同位），
-- 而 φ = 2πk 处是**快相位**、φ = π(2k+1) 处是**慢相位** ⟹ 同一灯位、两种历史速度可直接对拍。
-- 这是实验用的激励场景，不是交付场景：一盏点光按帧号在 Y 轴-centric 圆上移动，
-- 帧号驱动 ⟹ 同一帧号同一位置，可用 --start-frame 钉帧号做逐张可复现的截图。
-- 移动点光用来给「历史里有没有带进旧光照」这件事提供可观察的激励；本档不改渲染、
-- 不改降噪，只提供几何 + 光源。
return {
    entities = {
        -- proc_ground 与 proc_box 同为 ±0.5 的单位盒。scale=16 ⟹ 半边长 8，
        -- position.y = -8 ⟹ 上表面 y = 0（相机在地面上方，不在盒体内部）。
        { type = "proc_ground", position = { 0, -8.0, 0 }, scale = 16.0 },
        -- 两个盒子一高一矮，给地面投影用；position.y = 各自半高，底面贴 y=0。
        { type = "proc_box", position = { 1.3, 0.7, -0.9 }, scale = 1.4 },
        { type = "proc_box", position = { -1.5, 0.25, 1.0 }, scale = 0.5 },
        -- 这枚 model 只用来带 assets/Fox.kdx.lua 的 scene 段（天空 HDR 回落 + 主光/曝光），
        -- 否则纯 proc_* 场景没有 sidecar，RTGI 烘焙会因 skyHdrPath 为空拒启动（anim_fox 同款做法）。
        -- 放远处、scale 0.01（Fox 原生厘米单位）⟹ 不抢画面，只提供环境。
        { type = "model", file = "models/Fox.glb", position = { 0, 0, -6.5 }, scale = 0.01 },
    },

    -- 只有一盏附加点光（太阳在 index 0）。position 是 orbit 的初始/缺省圆心参考；
    -- 每帧由 animationSystem 用 lightOrbitPosition 改写，帧 0 落在 center+(radius,0,0)。
    lights = {
        {
            type = 1,
            position = { 1.6, 1.2, 0.0 },
            color = { 1.0, 0.93, 0.82 },  -- 暖白
            intensity = 8.0,              -- 先用 8.0/12.0 试，小场景避免爆白
            range = 12.0,
            orbit = {
                center = { 0, 1.2, 0 },
                radius = 1.6,
                degrees_per_frame = 6.0,  -- 平均 60 帧一圈
                wobble = 0.9,             -- 角速度 0.1×..1.9×（θ = φ + 0.9·sinφ）
            },
        },
    },

    spin = false,  -- 静止场景，画面变化只来自绕圈点光

    camera = {
        mode = "fps",
        position = { 4.758497, 2.277003, 9.182177 },
        target = { 0.398320, -0.430763, 0.048455 },
    },
}
