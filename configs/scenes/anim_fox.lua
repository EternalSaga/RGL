-- 场景档：Khronos Fox 骨骼动画验收（骨骼动画 B1b，绑定姿态）。
-- 被 `--set 'scene:scene_profile="anim_fox"'` 选中（configs/scene.lua 的 scene_profile 键）。
-- Fox.glb 的单位是厘米（155 单位长）⟹ scale=0.01 收到 ~1.55 m，机位按此取景。
-- B1b 只验绑定姿态（animation.enabled=true 仍画绑定姿态；clip 播放留给 B2）。
return {
    entities = {
        { type = "model", file = "models/Fox.glb", scale = 0.01 },
    },

    spin = false,  -- 静止便于门开/门关逐像素对拍

    camera = {
        mode = "fps",
        position = { 0.9, 1.2, 2.2 },
        target = { 0.0, 0.6, -0.1 },
    },
}
