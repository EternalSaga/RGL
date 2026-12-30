--!role config engine
-- material_spheres 场景（A3d-1 材质标定球）：几何/材质/标定事实全部来自 tools/qa_scenes.py
-- 的 scene_material_spheres() + 同名 glb/sidecar（manifest 的 calibration 块）。
-- 本文件只给运行期载荷并把与标定无关的乘子钉死：
--   · 全局湿面调制在 runtime.lua 的 wet.strength = 0 关掉（sphere_wet 的标定只验证逐资产
--     wet_film overlay）；
--   · shadow.mode = none（同目录 shadow.lua）→ 标定附件是 G-buffer 派生，不依赖阴影；
--   · spin = false → 静态场景，区域归因稳定；
--   · environment 在场（透明段 sphere_glass 的硬前置；intensity 不影响 G-buffer 派生）。
return {
    entities = {
        { type = "model", file = "models/material_spheres.glb" },
    },
    environment = {
        hdr = "env/san_giuseppe_bridge_4k.hdr",
        hdr_size = 2048,
        intensity = 0.2,
    },
    light = {
        direction = { 0.35, -0.55, -0.75 },
        color = { 1.0, 1.0, 1.0 },
        intensity = 6.0,
        ambient = { 0.02, 0.02, 0.02 },
    },
    spin = false,
    exposure = 1.0,
    -- AO 可见度附件（V14）：ao.strength 只决定消费端乘多少，不写进 ao 附件（附件事 = 纯可见度）。
    ao = { strength = 1.0 },
}
