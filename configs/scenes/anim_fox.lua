-- 场景档：Khronos Fox 骨骼动画验收（骨骼动画 B2，clip 播放 + 阴影/IZB 蒙皮）。
-- 被 `--set 'scene:scene_profile="anim_fox"'` 选中（configs/scene.lua 的 scene_profile 键）。
-- Fox.glb 的单位是厘米（155 单位长）⟹ scale=0.01 收到 ~1.55 m，机位按此取景。
--
-- 本档**没有地面几何**：B2 试过内建 cube，它在当前图里不出像素；用户确认内建 cube 早已
-- 删除、程序化场景一律走 imgqa ⟹ 这是探测走错了路径，不是引擎缺陷，不记债。地面阴影要验
-- 请在 imgqa 的程序化场景里做。本档阴影蒙皮的证据 = Fox 自阴影/台阶影区 + SPIR-V 接线
-- （shadow.mesh / izb_mask.mesh 均声明 binding 58/59）。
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