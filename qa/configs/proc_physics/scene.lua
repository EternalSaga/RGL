--!role experimental config engine
-- 程序化物理场景（闭式程序场景 + 静态烘焙 GI 线；脚本 system 的第一个真实消费者）。
--
-- ## 场景构成
--
-- - 地面 = 24m 见方的 proc_ground（静态刚体；顶面 y = 0）；
-- - 左侧 1m proc_box = **网格模板**（本身是静态道具；脚本用它的资产 spawn 塔）；
-- - 右侧 1m proc_sphere = **球模板**（动态；C++ 的投球池从它复制）；
-- - 塔由 `data/scripts/physics_demo.lua` 的 `on_start()` 用 FFI `spawn_box` 摆 6 层；
-- - `physics.script` = 脚本 system 入口（缺文件 = 启动期抛）。
--
-- ## 为什么地面/模板留在 scene.lua，而不是全交给脚本
--
-- 1. 地面需要 `Bounds` 组件让 `boundsSystem` 的 SceneBounds 覆盖 24m 地面（脚本 spawn
--    的实体只挂 primitive 组件，不挂 Bounds；全交给脚本 = 自适应 near/far 退回配置值）；
-- 2. 网格/材质资产由上传阶段按 scene.lua 的 entity 决定；脚本只能**复用**已上传资产，
--    不能凭空造一份（`MeshRef` 引用的是资产表下标）。
--
-- 因此分工是：**资产与静态世界在 scene.lua，动态编排在 physics.script**。
--
-- ## 光照/环境
--
-- 沿用 proc_scene 的 look-dev 值（env 0.15 + 太阳 8.0）；静态烘焙 GI 线 = 不出 RTGI，
-- 物理只移动几何，不碰 GI 缓存。ao 关闭：物理演示不叠加 AO 变量。
return {
    entities = {
        -- 地面：scale 24 的大立方体，中心压到 y = -12 ⟹ 顶面恰在 y = 0。
        { type = "proc_ground", position = { 0.0, -12.0, 0.0 }, scale = 24.0,
          physics = { motion = "static" } },

        -- 网格模板（静态道具；脚本 spawn 塔时复用它的 mesh/material/cull 球）。
        { type = "proc_box", position = { -5.0, 0.5, 0.0 }, scale = 1.0 },

        -- 球模板（动态；registerPhysicsBodies 会从它建 8 枚运行时球池）。
        { type = "proc_sphere", position = { 5.0, 0.5, 0.0 }, scale = 1.0,
          physics = { motion = "dynamic", mass = 1.0, friction = 0.5 } },
    },

    -- 脚本 system：on_start 摆塔、on_frame 投球/推塔/重置；FFI 面见脚本头注释。
    physics = {
        script = "data/scripts/physics_demo.lua",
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
