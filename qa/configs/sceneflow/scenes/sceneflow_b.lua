--!role config scene
-- 目标场景 B：地面 + 三枚球排开 + 一枚盒子，机位更近。
-- 探针用出生机位覆盖本档 camera（证明 spawn 一路），所以这里写一份「不加 spawn 时该长什么样」。
return {
    entities = {
        { type = "proc_ground", position = { 0.0, -12.0, 0.0 }, scale = 24.0 },
        { type = "proc_sphere", position = { -2.0, 0.5, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, 0.5, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 2.0, 0.5, 0.0 }, scale = 1.0 },
        { type = "proc_box", position = { 0.0, 0.25, -2.0 }, scale = 0.5 },
    },
    camera = { mode = "trackball", position = { 0.0, 1.5, 5.0 }, target = { 0.0, 0.5, 0.0 } },
}
