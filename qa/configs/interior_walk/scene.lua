--!role experimental config engine
-- 三场景串联验收（village_exterior → interior_ground → interior_upper）；每个场景档自带 cell_map/play。
return {
    scene_profile = "village_exterior",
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
