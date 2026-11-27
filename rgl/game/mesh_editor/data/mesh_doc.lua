-- 网格编辑器 spike 的最小 doc（stub 编辑器发布的第一版）。
--
-- 这是**画面高度的唯一来源**：qa/configs/mesh_grid/scene.lua 的 16 根 proc_box 只是几何池
-- （scale 全 1.0，无作者 id 字段）；mesh_doc_apply 按同 asset 组 + objectSlot 升序认出
-- 16 格，再按 id = row*4+col 把高度写进 primitive 的 Transform。改本文件 → 重跑
-- （stub 在装配期发布一次）→ 画面跟着变；配置里没有第二份高度。
--
-- 版面：origin_x/z = -2，spacing = 1 ⟹ 16 格中心 x/z ∈ {-1.5,-0.5,0.5,1.5}（与基线同）。
-- heights[0] = row0,col0；索引 = row*width+col。0 = 空格（primitive 挪到 y=-50，不 scale 0）。
-- 图案 = 逐格不同的高度（远排高、近排低，保证机位看得到每格顶面）+ 末格 0。
-- 🔴 为什么不是"每排等高"的阶梯：排内等高时，行/列索引写反、顺序反了都仍然像阶梯，
-- 截图分辨不出绑定是否真的按 row*width+col 落位。逐格不同 ⟹ 错一格的映射会立刻破坏图案。
-- 🔴 为什么 spacing(1.6) > 单位盒边长(1)：
-- 柱子贴在一起时，等高相邻面会连成一整块，截图看不出"这是 16 格"；留 0.6m 缝后
-- 每根柱子各自有轮廓，一眼能数格子，逐格高度也各自可读。同时它也证明**布局由 doc 定**
--（origin/spacing 来自 doc，qa 配置里那 16 条 proc_box 的坐标只当池子占位）。
-- 末格 0 同时钉住"空格 = 挪到 y=-50 且 scale 不归零"。
return {
    width = 4,
    height = 4,
    origin_x = -3.2,
    origin_z = -3.2,
    spacing = 1.6,
    heights = {
        4, 3, 4, 3,
        3, 4, 2, 3,
        2, 3, 1, 2,
        3, 1, 2, 0,
    },
    -- 道具池 asset = 2（qa/configs/mesh_grid/scene.lua 里预注册的 20 枚 proc_sphere）。
    -- props 缺省 = 没有任何道具：闲置槽由 apply 停到 y=-50，基线画面不变。
    -- 放置探针会在运行期通过会话把 props 写进 doc，再经通道发布。
    prop_asset = 2,
}
