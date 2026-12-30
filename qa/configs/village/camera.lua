--!role config engine
-- 村庄俯瞰机位：16×16 米全村入画（距离 ~22m，fov 45 ⟹ 视野高 ~18m）。
-- mode/trackball/fps 字段与 mesh_cell 同形（交互面板沿用同一份输入契约）。
-- 🔴 **机位为什么在 (-14,10,-14) 而不是资产侧草稿的 (13,11,13)**（2026-12-06 主 agent 拍板）：
-- 草稿机位从 (+x,+z) 角看进去，doc 里 `id=1` 的 inn（足迹 8×10 格、高 4.96 m，世界
-- (-1.5,-1.5) 一带）正好横在相机与「无头探针的固定落点」= 格 (1,1)（世界 (-7.0,-6.75)）之间。
-- 探针放的是目录首条目 house_small、足迹固定 2×3、scale=fit=min(2×0.5/2.5, 3×0.5/3.5)=0.4
-- ⟹ 只有 1.0 m 高，整栋落进 inn 屋顶的遮挡带：实测 `cell-place`/`cell-edit` 两张与静态出图
-- **逐字节相同**，"place/edit 该有差异"这条永假、连带"undo/delete 退回基线"恒真 = 四探针
-- 判据一起失效。换到对角 (-x,-z) 角后落点直面相机（差 9506 像素、位置与闭式投影对得上）。
-- 归因与四组对照实验的落盘物 = /tmp/opencode/w3/（pngcmp.py 差分 + predict.py 闭式投影 +
-- cfg_* 诊断副本），全文见本文 P3-village 一节「判据 (c) 不成立」段。
-- ⚠ 只改本机 Knodax 侧副本；资产侧 kdx_config_draft/camera.lua 由主 agent 同步。
return {
    mode = "fps",
    position = { -14.0, 10.0, -14.0 },
    target = { 0.0, 0.5, 0.0 },
    fovDegrees = 45.0,
    near = 0.1,
    far = 200.0,
    trackball = { sensitivity = 0.005, zoom = 0.03 },
    fps = { speed = 2.0, sensitivity = 0.003 },
}