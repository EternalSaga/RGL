--!role experimental config engine
-- 本配置显式声明 audio 与 cellmap 子系统（未声明 = 零挂载）。
return {
    { name = "audio", config = "audio.lua" },
    { name = "cellmap" },
}
