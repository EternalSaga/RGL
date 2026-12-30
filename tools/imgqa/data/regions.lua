--!role table qa
-- regions.lua —— `imgqa regions` 的**区域规则表**（材质名 → 区域）。
--
-- 口径本体（匹配语义、`other` 的纪律、图例怎么出）在 `tools/imgqa/region_labels.h` 的头注释里，
-- 本文件只是那张表的**数据**，改分类只改这里、不动 C++。
--
-- 三条读表纪律（详细理由在头里，这里只留结论）：
--   1. **顺序承重 = 优先级**：一个材质只进第一条命中它的规则。`Pavement_Cobblestone_Wet_*` 排
--      在 `Pavement_` 之前是必须的，否则湿面被干面吃掉，而图上看不出区别（数字照样"合理"）。
--   2. `match` = **材质名子串**集合，大小写敏感（材质名是 glb 里的原文）。刻意不给正则：正则
--      会把「规则漏了这条材质」与「正则写错了」两种失效混成同一种读法。
--   3. 不命中任何规则的材质自动进 `other`（id = 规则条数 + 1），**不在此表登记**、也不许被
--      悄悄丢掉——`imgqa regions` 每次都会把 `other` 里像素最多的材质名打出来，那就是本表的
--      缺口清单。
--
-- 材质名来源 = `build/kdx/models/bistro_exterior.glb` 的 `materials[].name`（132 条，objectID
-- 经 `parseGlbPrimitives` 映射到这里）。**本轮只按材质分**：`depthBand` 这类几何带不在表里，
-- 写了也没有消费者（宁可不写，也不留"配置里写了、没人读"的空键）。
return {
    -- 湿路面：三条湿材质各是一条独立材质（不是 roughness 的连续量 ⟹ 不需要读材质参数）。
    { name = "pavement_wet", match = { "Pavement_Cobblestone_Wet", "Pavement_Ground_Wet" } },
    -- 干路面：其余全部 `Pavement_*`（Cobblestone_01/02/Small/Big、Brick、Curbstones、Manhole、
    -- Cobble_Leaves）。排在 wet 之后 ⟹ 只吃到没被湿面拿走的 Pavement_。
    { name = "pavement_dry", match = { "Pavement_" } },
    -- 植被：藤/叶/树/绿篱/花（含 .DoubleSided 变体与树干）。
    { name = "foliage",      match = { "Foliage_" } },
    -- 矿物墙：抹灰 / 混凝土 / 砖（含 Balcony_Concrete、MASTER_Concrete*、MASTER_Brick*）。
    -- ⚠ `Brick` 也命中 `Pavement_Brick_*`，但那条已被上面的 `Pavement_` 吃掉（顺序承重）。
    { name = "wall_mineral", match = { "Plaster", "Concrete", "Brick" } },
    -- 木与帆布：彩绘木板 / 遮阳篷布与横梁 / 窗帘 / 门板 / 人行道栏障。
    -- 这一类不是"为了压 other 的数字硬凑"：它们都是**木质或帆布的建筑外装**，与墙（矿物）
    -- 和金属在外观与着色路径上是三种东西。`Plantpots` / `Vespa_*` / `Paris_StreetPivot` 这类
    -- 小道具**刻意不塞进来**（职责不符），它们留在 other 里如实报。
    -- ⚠ `Wood` 也命中 `MASTER_Wood_*_BLENDSHADER` 与 `Balcony_Green_Wood`（阳台绿木板）；
    --   `Awning` 一并收下 `MASTER_Awning_Beams` / `Awnings_Beams`（篷架是木的，跟篷布走）。
    { name = "wood_fabric",  match = { "Wood", "Awning", "Curtain", "MASTER_Doors", "Sidewalkbarrier" } },
    -- 金属：全部 `*Metal*` + 护柱 / 青铜 / 灯链（`Bollards` / `MASTER_Bronze_*` / `*_Chains`）。
    { name = "metal",        match = { "Metal", "Bollards", "Bronze", "Chain" } },
    -- 自发光：名字含 Emissive（路灯 / 灯笼 / 店招 / 聚光灯玻璃）或 StringLights（串灯，含
    -- `Paris_StringLights_01_White_Color` 这条**不带** Emissive 的同族材质）。
    { name = "emissive",     match = { "Emissive", "StringLights" } },
    -- 玻璃 / 瓶：窗玻璃、磨砂玻璃、菜单牌玻璃、里程表玻璃 + 酒瓶（室外先单列，不参与本轮判定）。
    { name = "glass",        match = { "Glass", "LiquorBottle" } },
}
