--!role experimental config scene
-- 场景档：**跳变**点光（docs/在飞帧_plan.md §3.2 的 confidence 实验激励源，第二代）。
-- 与 `light_orbit` 的区别：灯不匀速转，而是在第 120 个帧号钟单位时**瞬移** 90°。
-- 为什么换激励：匀速绕圈时历史里永远存着位置相近的样本，时域复用误差很小
-- （2026-11-23 实测无能量损失）。跳变才是「灯变了、历史该不该作废」的事件。
-- 对照组 = `light_step_ref.lua`（灯一开始就在跳变后的位置）。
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
            intensity = 8.0,
            range = 12.0,
            -- 帧号钟到 120 时瞬移到圆上 90° 处（(0,1.2,1.6)），之后不动。
            step = {
                frame = 120,
                position = { 0.0, 1.2, 1.6 },
            },
        },
    },

    spin = false,  -- 静止场景，画面变化只来自绕圈点光

    camera = {
        mode = "fps",
        position = { 5.0, 3.2, 6.0 },
        target = { 0.0, 0.6, 0.0 },
    },
}
