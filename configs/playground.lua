--!role config engine
-- shader_playground 子系统的运行 profile 数据（出厂交互默认 profile + 两个高画质锚点 profile
-- + 两个纯光栅 profile）。
-- 默认场景/机位选择归本文件（shader_playground 声明在 configs/subsystems.lua）；
-- 核心启动流不再指向任何观察场景（configs/scene.lua 的 scene_profile/model 只是空占位真键）。
-- 字段契约见 kdx/base/config/playground_config.cppm：
--   顶层 profile = 本次启动选中的 profile；
--   profiles.<name>.scene_profile = 要加载的场景档名（scenes/<name>.lua，必填非空）；
--   profiles.<name>.anchor = 锚点 profile 标记（可选 bool，缺省 false；结构性关闭交互相机
--     输入与 shader 重载，/camera 在锚点 profile 下明确 409）；
--   profiles.<name>.rtgi_di = 可选 bool，启动流真正写进 RuntimeConfig::rtgiDi（仅 anchor_int
--     今天需要，等价旧 `--set rtgi.di=true`；缺省 = 不覆盖 runtime.lua）；
--   profiles.<name>.di_producer / gi_producer / ao_producer / point_shadows = 可选枚举覆盖，
--     显式写进 RuntimeConfig / ShadowConfig（纯光栅 profile 靠这四枚逐键表达，不建全局 tier）。
-- 🔴 锚点画面定义、判据与阈值仍只住 docs/画面基线.md 与 tools/rtgi_gate_on.py，本文件不复制。
-- 固定采集帧 64 由门禁命令 `--start-frame 64` 保证（这里不设假的 capture_frame 字段）。
return {
    profile = "default",
    profiles = {
        default = { scene_profile = "bistro_exterior" },
        anchor_ext = { scene_profile = "bistro_exterior_wetground", anchor = true },
        anchor_int = { scene_profile = "bistro_interior", anchor = true, rtgi_di = true },
        -- 纯光栅低档（无逐帧 RT pass）：光栅直接光 + SSGI + GTAO；静态点光走启动期八面体
        -- 图集、动态点光走 EVSSM（point_shadows = "evssm" 不再走逐帧 RT 射线）。
        raster_ext = {
            scene_profile = "bistro_exterior_wetground",
            anchor = true,
            di_producer = "raster",
            gi_producer = "ssgi",
            ao_producer = "gtao",
            point_shadows = "evssm",
        },
        raster_int = {
            scene_profile = "bistro_interior",
            anchor = true,
            di_producer = "raster",
            gi_producer = "ssgi",
            ao_producer = "gtao",
            point_shadows = "evssm",
        },
    },
}
