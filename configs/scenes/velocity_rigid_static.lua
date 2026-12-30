--!role config scene
-- 债-212 确定性速度验收的阴性对照：与 velocity_rigid_up.lua 同机位/同几何（球 frame 64 也在
-- y=5），但球**不挂 motion**、每帧 moved=0 ⟹ prepass 零 draw，速度附件里球像素只有全屏 pass
-- 的相机分量。用来代替「aa=fsr + velocity.object_motion=false」那臂——后者在本机触发
-- FSR 深度附件布局漂移（vkrenderer_offgraph.cppm:383，既有问题、与本债无关），拿它做对照臂
-- 会读到 VVL 错误而不是干净的「无物体速度」信号。
return {
    entities = {
        { type = "proc_ground", position = { 0, -8.0, 0 }, scale = 16.0,
          physics = { motion = "static" } },
        { type = "proc_sphere", position = { 0, 5.0, 0 }, scale = 1.0,
          physics = { motion = "static" } },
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
