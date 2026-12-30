--!role config engine
-- VFX 验收场景（qa/configs/vfx_demo）：暗背景 + 地面 + 两枚参考物。
--
-- 目的 = 让加色粒子（火球 / 冰锥）在截图里可读、位置和尺度有参照：
--   · 环境强度压到 0.03、平行光 0.6 ⟹ 背景接近黑，add 混合的粒子不被亮背景吞掉；
--   · 地面给"粒子离地多高"一个参照，命中点后方的盒子给尺度参照；
--   · caster 锚点（x = −2）脚下放一枚矮台，便于从图里读出飞行起点。
-- 粒子本身不参与光照/阴影（plan §4.2），这里的灯只影响背景与参考物。
return {
    entities = {
        -- 地面：scale 24 的立方体中心压到 y = −12 ⟹ 顶面恰在 y = 0（同 qa/configs/water_proc）。
        { type = "proc_ground", position = { 0.0, -12.0, 0.0 }, scale = 24.0 },
        -- 命中点（target，x = +2）后方的参考盒：不与 caster→target 飞行线（z = 0）相交。
        { type = "proc_box", position = { 2.0, 0.6, -1.2 }, scale = 1.2 },
        -- 施法者脚下的矮台：读 caster 锚点的地面位置。
        { type = "proc_box", position = { -2.0, 0.15, 0.0 }, scale = 0.3 },
    },
    environment = {
        hdr = "env/san_giuseppe_bridge_4k.hdr",
        hdr_size = 1024,
        intensity = 0.03,   -- 近黑背景（粒子是 HDR 自发光，不吃环境）
    },
    light = {
        direction = { 0.35, -0.85, -0.40 },
        color = { 0.65, 0.70, 0.85 },
        intensity = 0.6,    -- 只够读出地面与参考物，不抬背景
        ambient = { 0.01, 0.01, 0.015 },
    },
    spin = false,           -- 静止场景：帧号差 = 粒子在动，不是场景在转
    exposure = 1.0,
    ao = { strength = 0.0 },
}
