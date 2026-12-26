-- 场景档：Bistro 室内（Wine）。第二个自带默认场景。
-- 语义与裁决 → docs/场景档_plan.md；资产事实 → assets/bistro_interior_wine.rgl.lua。
-- ⚠ 官方 Wine 版没有 analytic light：本档不声明任何合成点光（`lights` 段整段缺省），
-- 室内照明来自场景真实自发光灯具（emissive 烘焙探针场）与窗外天空光（environment 强度 +
-- 逐格可见性进入 GI）。要加灯时只写 type = 1 的点光；太阳（index 0）由 sidecar 的
-- scene.light 给，这里的缺省语义就是「不覆盖 sidecar 主光」。
return {
    entities = {
        { type = "model", file = "models/bistro_interior_wine.glb" },
    },

    spin = false,

    camera = {
        mode = "fps",
        position = { 18.0, 3.0, -2.0 },
        target = { 0.0, 2.0, -12.0 },
    },
}
