--!role config scene
-- 债-212 确定性速度验收激励：**下行**相位。与 velocity_rigid_up.lua 唯一差别 = dy 符号与
-- base y（base 13 ⟹ frame 64 到 y=5，同机位同帧的可比位置）。存在意义 = 速度符号的反向
-- 用例：闭式 oracle dy<0 时掩膜内中位 vy 必须翻号，否则「读到了某个非零常数」也会假绿。
return {
    entities = {
        { type = "proc_ground", position = { 0, -8.0, 0 }, scale = 16.0,
          physics = { motion = "static" } },
        { type = "proc_sphere", position = { 0, 13.0, 0 }, scale = 1.0,
          motion = { 0.0, -0.125, 0.0 }, physics = { motion = "static" } },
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
