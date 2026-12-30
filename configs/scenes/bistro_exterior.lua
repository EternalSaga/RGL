--!role config scene
-- 场景档：Bistro 外景（出厂默认场景）。
-- 语义与裁决 → docs/场景档_plan.md。本档只拥有「这一张图里有什么 / 从哪看 / 转不转」：
-- entities / lights（附加点光） / spin / camera。天空、太阳、曝光、AO 强度仍走资产 sidecar
-- （models/bistro_exterior.kdx.lua 的 scene 段）。
-- 被 configs/scene.lua 的 `scene_profile = "bistro_exterior"` 选中。
return {
    entities = {
        { type = "model", file = "models/bistro_exterior.glb" },
    },

    -- 外景没有附加点光：太阳（index 0）由 sidecar 的 scene.light 给。
    -- 真要加灯时只写 type = 1 的点光；type = 0 会让装载器拒启动（太阳是单数）。

    spin = false,  -- 静止便于排查遮挡；时域激励仍用全局 scene:spin_frame_angle

    -- 机位 = 这张图的取景（camera.lua 只管速度/键位/光学）。
    camera = {
        mode = "fps",
        position = { 110.0, 75.0, 105.0 },
        target = { 14.0, 12.0, 2.0 },
    },
}