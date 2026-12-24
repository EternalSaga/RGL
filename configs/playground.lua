-- shader_playground 子系统的运行 profile 数据（出厂交互默认 profile + 两个锚点 profile）。
-- 默认场景/机位选择归本文件（shader_playground 声明在 configs/subsystems.lua）；
-- 核心启动流不再指向任何观察场景（configs/scene.lua 的 scene_profile/model 只是空占位真键）。
-- 字段契约见 rgl/base/playground_config.cppm：
--   顶层 profile = 本次启动选中的 profile；
--   profiles.<name>.scene_profile = 要加载的场景档名（scenes/<name>.lua，必填非空）；
--   profiles.<name>.anchor = 锚点 profile 标记（可选 bool，缺省 false；结构性关闭交互相机
--     输入与 shader 热重载，/camera 在锚点 profile 下明确 409）；
--   profiles.<name>.rtgi_di = 可选 bool，启动流真正写进 RuntimeConfig::rtgiDi（仅 anchor_int
--     今天需要，等价旧 `--set rtgi.di=true`；缺省 = 不覆盖 runtime.lua）。
-- 🔴 锚点画面定义、判据与阈值仍只住 docs/画面基线.md 与 tools/rtgi_gate_on.py，本文件不复制。
-- 固定采集帧 64 由门禁命令 `--start-frame 64` 保证（这里不设假的 capture_frame 字段）。
return {
    profile = "default",
    profiles = {
        default = { scene_profile = "bistro_exterior" },
        anchor_ext = { scene_profile = "bistro_exterior_wetground", anchor = true },
        anchor_int = { scene_profile = "bistro_interior", anchor = true, rtgi_di = true },
    },
}
