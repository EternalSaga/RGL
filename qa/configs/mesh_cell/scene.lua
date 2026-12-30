--!role config engine
-- CellMap 编辑器的渲染靶：地面 + 可摆放建筑的对象池（场景内容沿用旧 spike 的 16 枚 box）。
--
-- 这一份只提供"池子"：proc_box 的 16 个实例共用一份几何，由 `MeshRef.objectSlot`
-- 的注册序隐式编号。**摆放的位置/朝向/缩放不在这里写死**——唯一来源 =
-- data/cell_map.lua，经 EditorChannel 在帧首 parseCellMap → applyCellMap 写到 primitive
-- transform（装配期先发布一次首版 doc）。旧 4×4 的 4×4 高度图已随 P2b-2c 删除。
--
-- 版面：单位盒 ±0.5；柱高 h 用 scale = h、position.y = h/2 ⟹ 柱底恰在地面 y=0。
-- 地面 = proc_ground（±0.5 单位盒）scale 24、中心 y=-12 ⟹ 顶面 y=0。
return {
    entities = {
        { type = "proc_ground", position = { 0.0, -12.0, 0.0 }, scale = 24.0 },

        -- 4×4 的**几何池**：scale 全 1.0、position.y 全 0.5（doc 没发布前的注册态）。
        -- 没有 authoring id 字段、也没有额外 ECS 组件——内核配置契约不动；
        -- mesh_editor 侧按 (asset 分组数量 == width*height) + objectSlot 升序认出这 16 格。
        { type = "proc_box", position = { -1.5, 0.5, -1.5 }, scale = 1.0 },
        { type = "proc_box", position = { -0.5, 0.5, -1.5 }, scale = 1.0 },
        { type = "proc_box", position = {  0.5, 0.5, -1.5 }, scale = 1.0 },
        { type = "proc_box", position = {  1.5, 0.5, -1.5 }, scale = 1.0 },

        { type = "proc_box", position = { -1.5, 0.5, -0.5 }, scale = 1.0 },
        { type = "proc_box", position = { -0.5, 0.5, -0.5 }, scale = 1.0 },
        { type = "proc_box", position = {  0.5, 0.5, -0.5 }, scale = 1.0 },
        { type = "proc_box", position = {  1.5, 0.5, -0.5 }, scale = 1.0 },

        { type = "proc_box", position = { -1.5, 0.5,  0.5 }, scale = 1.0 },
        { type = "proc_box", position = { -0.5, 0.5,  0.5 }, scale = 1.0 },
        { type = "proc_box", position = {  0.5, 0.5,  0.5 }, scale = 1.0 },
        { type = "proc_box", position = {  1.5, 0.5,  0.5 }, scale = 1.0 },

        { type = "proc_box", position = { -1.5, 0.5,  1.5 }, scale = 1.0 },
        { type = "proc_box", position = { -0.5, 0.5,  1.5 }, scale = 1.0 },
        { type = "proc_box", position = {  0.5, 0.5,  1.5 }, scale = 1.0 },
        { type = "proc_box", position = {  1.5, 0.5,  1.5 }, scale = 1.0 },

        -- 道具池：20 枚 proc_sphere，**启动期固定**（内核没有运行期通用实体创建/销毁 API）。
        -- 初始 position = 地面盒中心 (0,-12,0)：被 y∈[-24,0] 的地面完全遮住 ⟹ 基线画面逐字节不变。
        -- 🔴 为什么不直接写 y=-50：y=-50 落在本场景启动期包围盒之外，会挪动 coordinate.rebase /
        -- 阴影级联的取值，未放道具时也让基线画面变了（实测最多 100 万像素差）。启动期留在
        -- 既有包围盒内、apply 每次仍把闲置槽停到 y=-50（见 mesh_cell_apply），两者不矛盾。
        -- apply 只改这些实体的 Transform 位置，scale/材质一律保留场景给的外观。
        -- 🔴 池按 `MeshRef.asset` 分组、组内按 objectSlot 升序取槽：建筑是 asset=1 的 16 枚
        -- box，这里 20 枚球是另一组容量，不与建筑争槽；旧"数量恰好==16 认地形"的规则已删除。
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
        { type = "proc_sphere", position = { 0.0, -12.0, 0.0 }, scale = 1.0 },
    },

    environment = {
        hdr = "env/san_giuseppe_bridge_4k.hdr",
        hdr_size = 2048,
        intensity = 0.15,
    },
    light = {
        direction = { 0.45, -0.80, -0.40 },
        color = { 1.0, 0.98, 0.95 },
        intensity = 8.0,
        ambient = { 0.06, 0.06, 0.07 },
    },
    spin = false,
    exposure = 1.0,
    ao = { strength = 0.0 },
}
