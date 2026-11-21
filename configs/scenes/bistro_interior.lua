-- 场景档：Bistro 室内（Wine）。第二个自带默认场景。
-- 语义与裁决 → docs/场景档_plan.md；资产事实 → assets/bistro_interior_wine.rgl.lua。
-- ⚠ 官方 Wine 版**没有** analytic light：它靠 emissive×1000 + 折射材质。下面两盏是**合成**
-- 照明（位置取吊灯灯具几何质心），用于验证 lights 数组与点光照明链，不是复刻官方参考图。
-- 机位 = docs/场景档_plan.md §1.3 实测的吧台机位（p50 78.6 / p95 185.1）。
return {
    entities = {
        { type = "model", file = "models/bistro_interior_wine.glb" },
    },

    -- 点光追加在太阳（index 0）之后；太阳的 sidecar intensity 已是 0。
    lights = {
        {
            type = 1,
            position = { 13.18, 4.60, 3.24 },
            color = { 1.0, 0.82, 0.60 },
            intensity = 2.0,    -- 2026-11-21 标定：点光不再吃太阳 CSM（pbr.slang），120 会过曝；2.0 时 p50 78.6→102.5
            range = 18.0,       -- 米；1280×720 下台面到地板都吃得到
        },
        {
            type = 1,
            position = { 5.84, 4.20, -1.42 },
            color = { 1.0, 0.82, 0.60 },
            intensity = 2.0,
            range = 18.0,
        },
    },

    spin = false,

    camera = {
        mode = "fps",
        position = { 18.0, 3.0, -2.0 },
        target = { 0.0, 2.0, -12.0 },
    },
}