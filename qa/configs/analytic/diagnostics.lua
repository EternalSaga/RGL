--!role config engine
-- 分析探针：把非直接光的一切**逐项关掉**，让着色链塌成闭式可解。
-- 每一项对应链上的一环；少关一项，闭式解就少一个已知量。
return {
    no_vvl = false,
    no_hdr = false,
    no_present = false,
    vtx_canary = false,
    texel_canary = -1,
    style_dist = false,
    tex_dist = false,
    texture_force_size = 0,
    texture_force_white = false,
    texture_force_unorm = false,
    profiler = 0,
    imgui = false,
    config_reload = false,
    shader_reload = false,
    picking = false,        -- 不加 picking/highlight pass（图逐位同基线形态）
    rpc = true,             -- 🔴 承重：本靶唯一的采集通路 = RPC `POST /shot`
      rpc_port = 8788,      --    （只绑 127.0.0.1；imgqa 的单实例纪律下用固定口）                            -- 单启动三拍（后缓冲 + gbuf 通道 0/3，2026-10-18 重立，见 probe.cpp 头注）；
                            -- 工具仍会在**副本**上确认这两枚键（ensureRpcProfileForm），写在这里
                            -- 是为了冻结目录本身就是可驱动形态，而不是靠工具救。
    -- 阴影键已迁出（批 N6b）→ 同目录 shadow.lua 的 mode = "none"（= 关键 1：
    -- sampleShadow1Tap 恒 1.0，无遮挡）。旧键 shadow_pass 在本文件出现即启动失败。
    -- 键名坑的教训原样保留：这里曾写 camelCase 的 shadowPass，解析器不认 → 静默回落
    -- 默认 true，靠探针 frag 不采样阴影而恰好无害（两个错误互盖，12.3b 查实改对）。
}
