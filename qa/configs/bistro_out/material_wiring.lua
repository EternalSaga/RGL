--!role config engine
-- 材质接线表：数值渲染模式（RenderMode）× 渲染族 → 管线规格 → SPV。唯一真相源。
-- 消费方：imgqa wiring（dump 金标准）+ imgqa 合成 profile + 引擎 loadSceneConfig（同目录覆盖）。
-- 判据：tests/test_material_wiring.cppm（schema 正反向 + spec 存在 + mode 值域 + 文本层重名）。
-- 🔴 数组保序（entries() 是哈希序）；命名字段顺序不承重。重名由装载器当场拒，不靠解析后数。
-- 🔴 本档只写"接线内容"，不写"接线逻辑"（blend 永不查 deferred 族那道护栏在 C++ 的
--    resolvePipelineSpecName 里，结构上不可能绕过——搬进数据档就退化成注释）。
-- 🔴 运行期查表按数值 RenderMode；本档的 `mode = "..."` 是给人看的 canonical 显示名，
--    装载边界一次转成数值枚举（未知名 / 旧 style 字符串移出 = 拒启动）。
return {
    -- 两族回落值。OpaquePbr 不上 routes：它就是这两枚本身（缺格 → 回落）。
    fallback = {
        deferred = "deferred_geometry",
        transparent = "transparent",
    },

    -- 规格名 → mesh/frag SPV。数组序 = dump 序。
    -- 材质类别收敛：deferred 一份（刀 B）、透明两份（刀 C：base + unlit）——类别都走逐物体
    -- od.materialClass 运行时数据，仅透明 unlit 因偏导早退保守留单独 SPV。
    specs = {
        { name = "deferred_geometry", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/deferred_geometry.frag.spv" },
        -- 零贴图程序化材质（kdx/shaders/procedural_geometry.frag.slang）：每个图案一份特化 SPV。
        -- 资产侧只登记数值 render_mode = 对应枚举（不再用 style 字符串决定管线）；图案参数
        -- （颜色/粗糙度/金属度）仍走 glb 材质因子。
        { name = "proc_brick", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_brick.frag.spv" },
        { name = "proc_wood", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_wood.frag.spv" },
        { name = "proc_stone", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_stone.frag.spv" },
        { name = "proc_rock", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_rock.frag.spv" },
        { name = "proc_grass", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_grass.frag.spv" },
        { name = "proc_thatch", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_thatch.frag.spv" },
        { name = "proc_leather", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_leather.frag.spv" },
        { name = "proc_metal", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_metal.frag.spv" },
        { name = "proc_leaf", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_leaf.frag.spv" },
        { name = "proc_paint", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_paint.frag.spv" },
        { name = "proc_tile", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_tile.frag.spv" },
        { name = "proc_water", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_water.frag.spv" },
        { name = "proc_waterweed", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/proc_waterweed.frag.spv" },
        { name = "transparent", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/transparent.frag.spv" },
        { name = "transparent_unlit", mesh = "generated_shaders/model.mesh.spv",
          frag = "generated_shaders/transparent_unlit.frag.spv" },
    },

    -- 数值渲染模式 × 族 → 规格名。deferred 族无默认模式维度（OpaquePbr 恒回落 deferred_geometry）；
    -- 透明族只剩 UnlitEmissive 一格（veg/lamp 已并入 base transparent，靠运行时 od.materialClass 区分）。
    -- 玻璃/酒/水/冰等自然语义只作显示标签（style），不再各自占一格：它们默认渲染模式都是
    -- OpaquePbr，透明族缺格回落 transparent 本体（行为逐位等价）。
    routes = {
        { mode = "unlit_emissive", family = "transparent", spec = "transparent_unlit" },
        -- 零贴图程序化材质：deferred 族按数值 RenderMode 选图案 SPV。
        { mode = "proc_brick", family = "deferred", spec = "proc_brick" },
        { mode = "proc_wood", family = "deferred", spec = "proc_wood" },
        { mode = "proc_stone", family = "deferred", spec = "proc_stone" },
        { mode = "proc_rock", family = "deferred", spec = "proc_rock" },
        { mode = "proc_grass", family = "deferred", spec = "proc_grass" },
        { mode = "proc_thatch", family = "deferred", spec = "proc_thatch" },
        { mode = "proc_leather", family = "deferred", spec = "proc_leather" },
        { mode = "proc_metal", family = "deferred", spec = "proc_metal" },
        { mode = "proc_leaf", family = "deferred", spec = "proc_leaf" },
        { mode = "proc_paint", family = "deferred", spec = "proc_paint" },
        { mode = "proc_tile", family = "deferred", spec = "proc_tile" },
        { mode = "proc_water", family = "deferred", spec = "proc_water" },
        { mode = "proc_waterweed", family = "deferred", spec = "proc_waterweed" },
    },
}
