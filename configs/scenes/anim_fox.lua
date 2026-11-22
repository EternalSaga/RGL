-- 场景档：Khronos Fox 骨骼动画验收（骨骼动画 B2，clip 播放 + 阴影/IZB 蒙皮）。
-- 被 `--set 'scene:scene_profile="anim_fox"'` 选中（configs/scene.lua 的 scene_profile 键）。
-- Fox.glb 的单位是厘米（155 单位长）⟹ scale=0.01 收到 ~1.55 m，机位按此取景。
--
-- 本档**没有地面几何**：B2 试过内建 cube（scale=4 / 上表面抬到 y=-0.02，相机在外），
-- 实测 draw 已发出（renderList 两条 call：cube pipeline 2 + Fox pipeline 0）但**不产生像素**；
-- 内建 cube 在当前 deferred 图里是否可显示是独立问题，未定性，不阻塞骨骼动画。
-- ⟹ 地面影区在本档不可量；阴影蒙皮的证据走 Fox 自阴影/台阶影区（shadow on/off 差 889 px，
--   两帧之间变化）与 code/SPIR-V 接线（shadow.mesh / izb_mask.mesh 均声明 binding 58/59）。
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