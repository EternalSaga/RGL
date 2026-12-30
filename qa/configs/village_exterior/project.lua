--!role experimental config project
-- 项目清单（kdx.project.v1）：项目 = 目录 + 本文件，场景是项目内的单位。
-- 严格键表：只写 docs/编辑器通用设计.md §2 定义的字段，未知键报错。
-- 本目录同时仍是旧式 configDir：没有本文件时由 scene.lua 的 scene_profile 推断入口场景；
-- 有本文件只是把同一事实显式化，旧路径（scene_profile / scenes/ 扫描）保持兼容。
-- 场景列表覆盖外景 ↔ 室内一楼 ↔ 室内二楼（portal target_scene 必须落在清单内）。
return {
    format = "kdx.project.v1",
    id = "village_exterior",
    name = "村庄与室内",
    entry_scene = "village_exterior",
    scenes = {
        { id = "village_exterior", label = "村庄 · 外景", kind = "exterior" },
        { id = "interior_ground", label = "室内 · 一楼", kind = "interior" },
        { id = "interior_upper", label = "室内 · 二楼", kind = "interior" },
    },
}
