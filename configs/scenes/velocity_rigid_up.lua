--!role config scene
-- 债-212 确定性速度验收激励：**上行**相位（帧号驱动，零墙钟物理）。
--
-- 为什么单独一档：ball_bounce 的动态球吃 `dt = SDL_GetTicks()` 毫秒分辨率，当前机子上
-- ~3.5 ms/帧 ⟹ 约 3/4 帧 dt=0、球根本没动、prepass 合法地零 draw；在同一帧号读速度会
-- 随进程相位在「13 px」与「0」之间跳，无法做逐位/闭式验收。本档把球换成
-- `entities[].motion`（RigidMotion 按帧号从注册 base 重算 absolute），同帧号跨进程逐位同，
-- 每帧 moved=1。dy=+0.125 m/帧；base y=-3 ⟹ frame 64 到 y=5（视线中心）。
-- 另有 velocity_rigid_down.lua = 同一装置的下行相位（检查速度符号）。
return {
    entities = {
        { type = "proc_ground", position = { 0, -8.0, 0 }, scale = 16.0,
          physics = { motion = "static" } },
        { type = "proc_sphere", position = { 0, -3.0, 0 }, scale = 1.0,
          motion = { 0.0, 0.125, 0.0 }, physics = { motion = "static" } },
        { type = "model", file = "models/Fox.glb", position = { 0, 0, -6.5 }, scale = 0.01 },
        { type = "proc_sphere", position = { -2.5, 0.5, -6.5 }, scale = 1.0,
          physics = { motion = "static" } },
    },
    spin = false,
    camera = {
        mode = "fps",
        position = { 5.2, 3.4, 7.8 },
        target = { 0.0, 1.6, 0.0 },
    },
}
