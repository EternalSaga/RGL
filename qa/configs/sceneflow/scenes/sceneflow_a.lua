--!role config scene
-- 初始场景 A：地面 + 一枚盒子 + 一枚球，机位在正前方。
-- 与 B 的区别同时在几何（盒 vs 球）、数量与机位上，截图/日志两种判据都分得开。
return {
    entities = {
        { type = "proc_ground", position = { 0.0, -12.0, 0.0 }, scale = 24.0 },
        { type = "proc_box", position = { 0.0, 0.5, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 2.0, 0.5, 0.0 }, scale = 1.0 },
    },
    camera = { mode = "trackball", position = { 0.0, 2.0, 6.0 }, target = { 0.5, 0.5, 0.0 } },
}
