--!role config scene
-- D 批（债-35 ②）阳性锚激励：Fox 整体刚性平移 + 骨骼姿态冻结。
-- 与 anim_fox 同资产/机位，差别只有：
--   ① entities[1].motion = 每帧 +1 cm（绝对层 X）——RigidMotion 组件按帧号从注册时的 base 重算，
--      骨骼调色板由 runtime.lua 的 animation.speed=0 冻结在 t=0 ⟹ 形变速度恒 0、每个顶点世界
--      位移相同（= 纯刚体平移），掩膜内速度中位数应当收敛到根节点屏幕位移的闭式解。
--   ② 不给这些覆盖，anim_fox + 出厂 animation 配置就是原来的 Walk 形变读数（报告值）。
return {
    entities = {
        { type = "model", file = "models/Fox.glb", scale = 0.01,
          motion = { 0.01, 0.0, 0.0 } },
        { type = "proc_ground", position = { 0, -4.0, 0 }, scale = 8.0 },
    },

    spin = false,  -- 静止便于门开/门关逐像素对拍

    camera = {
        mode = "fps",
        position = { 0.9, 1.2, 2.2 },
        target = { 0.0, 0.6, -0.1 },
    },
}
