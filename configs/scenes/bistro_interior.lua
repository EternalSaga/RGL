--!role config scene
-- 场景档：Bistro 室内（Wine）。第二个自带默认场景。
-- 语义与裁决 → docs/场景档_plan.md；资产事实 → assets/bistro_interior_wine.kdx.lua。
-- ⚠ 官方 Wine 版没有 analytic light：本档不声明任何合成点光（`lights` 段整段缺省），
-- 室内照明来自场景真实自发光灯具（emissive 烘焙探针场）与窗外天空光（environment 强度 +
-- 逐格可见性进入 GI）。要加灯时只写 type = 1 的点光；太阳（index 0）由 sidecar 的
-- scene.light 给，这里的缺省语义就是「不覆盖 sidecar 主光」。
return {
    entities = {
        { type = "model", file = "models/bistro_interior_wine.glb" },
    },

    -- 真实自发光图元自动导出为点光（位置/色度/半径/通量来自发光几何+emissiveTexture，
    -- 非手写合成灯位）；点光阴影走 shadow.lua 的 rt_ssp（多 SSP 光追）。
    emissive_fixture_lights = true,
    -- 灯具点光线性衰减范围（米）：`emissive_fixture_lights = true` 时必填（正有限数），
    -- 漏写直接拒启动，无隐式缺省值。
    emissive_fixture_range = 9.0,
    -- 本场景自发光场与导出灯具点光的共同辐射亮度倍率（exterior 仍用 runtime.lua 的 1500）。
    -- 2026-12-28：glb 的 5 个自发光材质改为逐材质标定 `emissive_strength`（灯间相对功率
    -- 由资产承载），本场景统一倍率随之 600→800 把整体曝光拉回基准（吧台/餐厅两机位标定）。
    rtgi_emissive_scale = 800.0,
    spin = false,

    camera = {
        mode = "fps",
        position = { 18.0, 3.0, -2.0 },
        target = { 0.0, 2.0, -12.0 },
    },
}
