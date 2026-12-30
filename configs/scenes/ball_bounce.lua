--!role experimental config scene
-- 场景档：**近弹性弹跳球**（临时激励，用于目检「非蒙皮刚性运动物体」的时域拖影）。
--
-- ⚠ 本档是 stopgap：测试场景/激励的搭建形态还没统一设计（台账 债-214），所以这里直接写死
-- 几何 + 物理参数。设计落地后本档应改成「引用一条 stimulus + 一条 content 预设」的形态。
--
-- 几何：地面 y=0（proc_ground 是 ±0.5 单位盒，scale=16 ⟹ 半边长 8、position.y=-8 ⟹ 上表面 y=0）；
-- 球 = proc_sphere（预设半径 0.5，scale=1）从 y=3 自由落体。restitution=0.99 ⟹ 每弹一次速度留
-- 99%、弹高留 98%；30 s ≈ 19 次弹跳后仍有 ~68% 的高度，不会停。
-- 摩擦 0 ⟹ 不把平动转成滚动（竖直弹跳保持纯上下，画面里只有一维位移，便于目检拖影）。
--
-- Fox 那枚 model 只为带 assets/Fox.kdx.lua 的 scene 段（天空 HDR + 主光/曝光）——
-- 纯 proc_* 场景没有 sidecar，RTGI 烘焙会因 skyHdrPath 为空拒启动（light_swing 同款做法）。
return {
    entities = {
        { type = "proc_ground", position = { 0, -8.0, 0 }, scale = 16.0,
          physics = { motion = "static" } },
        { type = "proc_sphere", position = { 0, 3.0, 0 }, scale = 1.0,
          physics = { motion = "dynamic", mass = 1.0, friction = 0.0, restitution = 0.99 } },
        { type = "model", file = "models/Fox.glb", position = { 0, 0, -6.5 }, scale = 0.01 },
        -- 债-215 验收激励：静止球，和狐狸同一片地面（y=0.5 = 半径 0.5 的球贴地）。
        -- motion="static"（不是 dynamic，也不吃 dt）⟹ 绝对矩阵逐帧不变，两臂同帧逐字节可比；
        -- proc_* 实体必须有 physics 段才会被当成场景实例注册（否则只当物理模板），所以这里写 static。
        -- 物理弹跳球仍在上面做目检，不参与数值判据。
        { type = "proc_sphere", position = { -2.5, 0.5, -6.5 }, scale = 1.0, physics = { motion = "static" } },
    },

    spin = false,

    camera = {
        mode = "fps",
        position = { 5.2, 3.4, 7.8 },
        target = { 0.0, 1.6, 0.0 },
    },
}