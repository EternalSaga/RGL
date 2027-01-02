--!role config engine
-- 独立入口配置：just playground bistro-inner。
-- profile 契约 → kdx/base/config/playground_config.cppm（交互相机 / 热重载保持开启）。
return {
    profile = "default",
    profiles = {
        default = { scene_profile = "bistro_inner", rtgi_di = true },
    },
}
