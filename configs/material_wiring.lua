-- 材质接线表：建模材质风格 × 渲染族 → 管线规格 → SPV。唯一真相源（2026-11-21 收敛刀 1）。
-- 消费方：imgqa wiring（dump 金标准）+ imgqa 合成 profile（本刀）；引擎侧默认集/配置切换在刀 2。
-- 判据：tests/test_material_wiring.cppm（schema 正反向 + 两族成对 + spec 存在 + 文本层重名）。
-- 🔴 数组保序（entries() 是哈希序）；命名字段顺序不承重。重名由装载器当场拒，不靠解析后数。
-- 🔴 本档只写"接线内容"，不写"接线逻辑"（blend 永不查 deferred 族那道护栏在 C++ 的
--    resolvePipelineSpecName 里，结构上不可能绕过——搬进数据档就退化成注释）。
return {
    -- 两族回落值。"pbr" 风格不上 routes：它就是这两枚本身（缺格 → 回落）。
    fallback = {
        deferred = "deferred_geometry",
        transparent = "transparent",
    },

    -- 规格名 → mesh/frag SPV。数组序 = dump 序。
    -- 材质类别收敛：deferred 一份（刀 B）、透明两份（刀 C：base + unlit）——类别都走逐物体
    -- od.materialClass 运行时数据，仅透明 unlit 因偏导早退保守留单独 SPV。
    -- cube 不是材质接线（内建几何），留在 C++ 回落词表，不进本表。
    specs = {
        { name = "deferred_geometry", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/deferred_geometry.frag.spv" },
        { name = "transparent", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/transparent.frag.spv" },
        { name = "transparent_unlit", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/transparent_unlit.frag.spv" },
    },

    -- 风格键 × 族 → 规格名。deferred 族无风格维度；透明族刀 C 后只剩 unlit 一格（veg/lamp 已
    -- 并入 base transparent，靠运行时 od.materialClass 区分）。resolveSpecName 对两族的其它
    -- 风格恒返回各自 fallback。装载器不要求两族成对（见 material_wiring）。
    routes = {
        { style = "unlit", family = "transparent", spec = "transparent_unlit" },
        -- Bistro 室内的透明材质分组（2026-11-21，docs/场景档_plan.md）。今天四格都落到基础
        -- transparent 规格：类别仍走逐物体 od.materialClass（材质类别收敛刀 C 的设计），
        -- **不是**每格需要一份 SPV。分组的意义 = 资产 sidecar 按语义登记（glass / wine /
        -- water / ice），以后真要换专属 SPV 时只改这里的 `spec`，不动资产登记。
        -- 🔴 别把「四格指向同一个 spec」读成半成品：这正是刀 C「透明只留 base + unlit」的
        -- 现状；新增 SPV 必须同时给出它相对 base 的独立语义（例如真透射），否则只是换名的副本。
        { style = "glass", family = "transparent", spec = "transparent" },
        { style = "wine", family = "transparent", spec = "transparent" },
        { style = "water", family = "transparent", spec = "transparent" },
        { style = "ice", family = "transparent", spec = "transparent" },
    },

    -- 退役中的材质名 pattern 兜底（有序）。出厂为空：风格第一来源 = 资产 sidecar 精确名登记
    -- （债-161 批 B）。这一格只为"未登记资产"存在，写它 = 靠名字子串猜分类，能登记就别写。
    patterns = {},
}
