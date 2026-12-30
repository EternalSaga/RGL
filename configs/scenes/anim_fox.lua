--!role config scene
-- 场景档：Khronos Fox 骨骼动画验收（骨骼动画 B2，clip 播放 + 阴影/IZB 蒙皮）。
-- 被 `--set 'playground:profiles.default.scene_profile="anim_fox"'` 选中（configs/playground.lua 的默认 profile）。
-- Fox.glb 的单位是厘米（155 单位长）⟹ scale=0.01 收到 ~1.55 m，机位按此取景。
--
-- 地面 = proc_ground（程序化预设，模型路；与 qa/configs/ao_gt 同源的“正确玩法”）。
-- 预设几何是 ±0.5 的单位盒，scale=8 ⟹ 半边长 4、position.y=-4 ⟹ 上表面 y=0（Fox 脚底约 0，
-- 相机 y=1.2 在盒体上方、不在体积内）。内建 cube 已删，别再走那条路。
return {
    entities = {
        { type = "model", file = "models/Fox.glb", scale = 0.01 },
        { type = "proc_ground", position = { 0, -4.0, 0 }, scale = 8.0 },
    },

    spin = false,  -- 静止便于门开/门关逐像素对拍

    camera = {
        mode = "fps",
        position = { 0.9, 1.2, 2.2 },
        target = { 0.0, 0.6, -0.1 },
    },
}