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
    -- 材质类别收敛刀 B：deferred 三类别 wrapper 删除，只剩 deferred_geometry 一份（类别走
    -- 逐物体 od.materialClass 运行时数据，见 material_class.slang）。透明族刀 C 前仍四份。
    -- cube 不是材质接线（内建几何），留在 C++ 回落词表，不进本表。
    specs = {
        { name = "deferred_geometry", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/deferred_geometry.frag.spv" },
        { name = "transparent", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/transparent.frag.spv" },
        { name = "transparent_vegetation", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/transparent_vegetation.frag.spv" },
        { name = "transparent_light", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/transparent_light.frag.spv" },
        { name = "transparent_unlit", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/transparent_unlit.frag.spv" },
    },

    -- 风格键 × 族 → 规格名。刀 B 后 deferred 族**没有风格维度**（一份覆盖所有类别）⟹
    -- 只有 transparent 族有 routes；resolveSpecName 对 deferred 恒返回 fallback.deferred。
    -- pbr 不列出（= fallback）。装载器对"两族同数成对"的校验改成逐族独立（见 material_wiring）。
    routes = {
        { style = "unlit", family = "transparent", spec = "transparent_unlit" },
        { style = "vegetation", family = "transparent", spec = "transparent_vegetation" },
        { style = "light", family = "transparent", spec = "transparent_light" },
    },

    -- 退役中的材质名 pattern 兜底（有序）。出厂为空：风格第一来源 = 资产 sidecar 精确名登记
    -- （债-161 批 B）。这一格只为"未登记资产"存在，写它 = 靠名字子串猜分类，能登记就别写。
    patterns = {},
}
