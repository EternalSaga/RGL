--!role config engine
-- 本次启动要加载的子系统清单（受支持子系统完整清单住在 kdx/base/config/subsystem_manifest.cppm）。
-- 格式 = 数组表，每项 { name = "<子系统名>", config = "<相对配置目录的配置路径>" }；
-- 空表 = 零挂载，未声明的子系统即使配置目录里有对应文件也不会挂载。
-- 出厂资源目录当前没有 audio.lua，故不声明 audio；默认运行（playground）走 shader_playground，
-- 它从 playground.lua 的当前 profile 选默认场景档。
return {
    { name = "shader_playground", config = "playground.lua" },
}
