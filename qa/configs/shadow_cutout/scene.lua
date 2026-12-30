--!role config engine
-- MASK 阴影 alpha 镂空靶（imgqa shadow-cutout 的冻结输入）。
--
-- 两张卡片由 `tools/qa_scenes.py` 的同一个 scene_shadow_cutout() 生成，**只差材质上的
-- alphaMode**：左卡 MASK + cutoff 0.5、右卡不写（OPAQUE），两者共用同一张 4×4 棋盘贴图。
-- 场景本身只装靶；两臂的差别由 imgqa 在**副本**的 shadow.lua 里切 mode=csm/none。
--
-- 光照刻意只留直射项：environment.intensity = 0 + ambient = 0 + ao = 0 ⟹ 两臂的像素差
-- 只剩阴影项（cov 的分母不会被环境光摊薄）。这与 shadow_grain 的合成靶同口径；不是
-- 「省事」——留着 IBL 会把完全遮挡的 cov 从 ~1 压到 0.6 量级，J1 的比值容差随之变松。
return {
    entities = {
        { type = "model", file = "models/shadow_cutout.glb" },
    },

    -- 资产仍须在场（引擎按 environment 段决定是否烘 env cubemap）；intensity=0 是总闸。
    environment = {
        hdr = "env/san_giuseppe_bridge_4k.hdr",
        hdr_size = 2048,
        intensity = 0.0,
    },

    -- 与 configs/scene.lua / tools/qa_scenes.py 的 CUTOUT_SUN 同值（消费时归一化）。
    light = {
        direction = { 0.5, -0.75, -0.45 },
        color = { 1.0, 1.0, 1.0 },
        intensity = 12.0,
        ambient = { 0.0, 0.0, 0.0 },
    },

    spin = false,          -- 静态场景：两臂同帧同机位，cov 才只差阴影项
    exposure = 1.0,
    ao = { strength = 0.0 },  -- AO 与阴影项相乘会污染 cov 比值；关掉（两臂同乘也不行，会摊薄）
}
