--!role config engine
-- 运行期换场探针（KDX_SCENE_PROBE）的场景档入口。
--
-- 初始场景 = sceneflow_a（场景档选择键）；探针按拍加载 sceneflow_b / 坏档 / 卸载，
-- 判据 = 引擎日志里的 scene: 行（加载/拒绝/卸载/generation）+ 进程正常退出。
-- 实体只用现成预设（proc_box / proc_sphere / proc_ground），不依赖任何外部模型文件。
return {
    scene_profile = "sceneflow_a",
    -- 与 qa/configs/proc_scene 同源的环境光（缺 .hdr 时 uploadEnvironment 走它自己的
    -- 告警+回落口径）。没有它时场景只剩太阳直射，截图几乎全暗、读不出换场效果。
    environment = {
        hdr = "env/san_giuseppe_bridge_4k.hdr",
        hdr_size = 2048,
        intensity = 0.15,
    },
    light = {
        direction = { 0.45, -0.80, -0.40 },
        color = { 1.0, 0.98, 0.95 },
        intensity = 8.0,
        ambient = { 0.06, 0.06, 0.07 },
    },
    exposure = 1.0,
    ao = { strength = 0.0 },
}
