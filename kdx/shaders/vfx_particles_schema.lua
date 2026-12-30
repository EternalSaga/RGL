--!role schema shader
-- vfx_particles_schema.lua
-- VFX 粒子契约（docs/粒子特效_plan.md §4.2/§5）：vfx_particles.slang 的粒子池元素、
-- 生成指令、逐 emitter 参数表、曲线 LUT 元素经 C API 反射生成 C++ struct
-- （kdx/generated/vfx_particles_types_generated.cppm），C++ 侧只 import 生成物。
--
-- 🔴 本表是「提取清单 + 交叉校验期望值」，**布局真相源 = vfx_particles.slang 的字段声明序**。
-- reflection_tool slang 子命令拿编译器实查的 size/字段偏移/字段类型与本表逐项比对，
-- 不等即 [FAIL] 中止生成（tools/generator.cppm::validateSlangVertexLayout）。
-- 这里的 stride/offset 写错**不会**生成出错位的结构体，只会拒绝生成。
--
-- 为什么元素结构走 vertexLayouts：它们是**平铺字节流条目**（GPU 侧按元素下标整读，不是
-- uniform），同 meshlet_cull_schema.lua 的 MeshletCullItem / scene_forward_schema.lua 的
-- ObjectDraw 口径。
--
-- 为什么**没有** pushConstants 段：push 全局声明必须住在本契约文件里才能被本管线提取，而
-- vfx_particles.slang 被 vfx_spawn.comp / vfx_simulate.comp 同时 import（它们各自声明 push
-- 块，同一模块两个 push constant 块编不过）。三枚 push 的归属因此是：
--   · VfxSpawnPush / VfxSimPush —— compute 入口，由 kdx_reflect_compute_push 提取
--     （cmake/KdxReflection.cmake，产物 compute_push_types_generated.cppm）；
--   · VfxDrawPush —— task 入口，以「类型提取清单」身份登记在下面的 vertexLayouts 里
--     （task shader 的 [[vk::push_constant]] 是唯一全局声明拼写）。
return {
    vertexLayouts = {
        -- 持久粒子池元素（64B；GPU 唯一持有的逐粒子状态，CPU 从不读写）
        {
            name = "VfxParticle",
            stride = 64,
            attributes = {
                { name = "pos",          type = "vec3",  offset = 0 },
                { name = "age",          type = "float", offset = 12 },
                { name = "vel",          type = "vec3",  offset = 16 },
                { name = "lifetime",     type = "float", offset = 28 },
                { name = "color",        type = "vec4",  offset = 32 },
                { name = "size",         type = "float", offset = 48 },
                { name = "spin",         type = "float", offset = 52 },
                { name = "emitterIndex", type = "uint",  offset = 56 },
                { name = "state",        type = "uint",  offset = 60 },
            },
        },
        -- CPU 每帧写的发射指令（80B；一条 = 一段连续目标槽 + 发射器变换 + seed）
        {
            name = "VfxSpawnCommand",
            stride = 80,
            attributes = {
                { name = "dstSlotBase",  type = "uint", offset = 0 },
                { name = "count",        type = "uint", offset = 4 },
                { name = "emitterIndex", type = "uint", offset = 8 },
                { name = "seed",         type = "uint", offset = 12 },
                { name = "c0",           type = "vec4", offset = 16 },
                { name = "c1",           type = "vec4", offset = 32 },
                { name = "c2",           type = "vec4", offset = 48 },
                { name = "c3",           type = "vec4", offset = 64 },
            },
        },
        -- 每帧上传的逐 emitter 参数（96B；spawn/simulate/task/mesh 经粒子的 emitterIndex 读）
        {
            name = "VfxEmitterGpu",
            stride = 96,
            attributes = {
                { name = "gravity",        type = "vec3",  offset = 0 },
                { name = "drag",           type = "float", offset = 12 },
                { name = "spreadDir",      type = "vec3",  offset = 16 },
                { name = "spreadAngleDeg", type = "float", offset = 28 },
                { name = "spreadRadius",   type = "float", offset = 32 },
                { name = "speed",          type = "float", offset = 36 },
                { name = "lifetime",       type = "float", offset = 40 },
                { name = "baseSize",       type = "float", offset = 44 },
                { name = "softDistance",   type = "float", offset = 48 },
                { name = "material",       type = "uint",  offset = 52 },
                { name = "shape",          type = "uint",  offset = 56 },
                { name = "generation",     type = "uint",  offset = 60 },
                { name = "sizeLutOffset",  type = "uint",  offset = 64 },
                { name = "sizeLutCount",   type = "uint",  offset = 68 },
                { name = "colorLutOffset", type = "uint",  offset = 72 },
                { name = "colorLutCount",  type = "uint",  offset = 76 },
                { name = "spinLutOffset",  type = "uint",  offset = 80 },
                { name = "spinLutCount",   type = "uint",  offset = 84 },
                { name = "flags",          type = "uint",  offset = 88 },
                { name = "pad0",           type = "uint",  offset = 92 },
            },
        },
        -- overLife 曲线 LUT 元素（20B；size/spin 只读 v.x，color 读整个 v）
        {
            name = "VfxLutKey",
            stride = 20,
            attributes = {
                { name = "x", type = "float", offset = 0 },
                { name = "v", type = "vec4",  offset = 4 },
            },
        },
        -- draw 的 push 类型（120B）。为什么登记在 vertexLayouts 而不是 pushConstants：
        -- 见本文件头的「没有 pushConstants 段」。task 入口声明
        -- `[[vk::push_constant]] VfxDrawPush vfxDrawPush;`，mesh/frag 经 payload/varying 取。
        {
            name = "VfxDrawPush",
            stride = 120,
            attributes = {
                { name = "vpC0",          type = "vec4",  offset = 0 },
                { name = "vpC1",          type = "vec4",  offset = 16 },
                { name = "vpC2",          type = "vec4",  offset = 32 },
                { name = "vpC3",          type = "vec4",  offset = 48 },
                { name = "cameraRight",   type = "vec4",  offset = 64 },
                { name = "cameraUp",      type = "vec4",  offset = 80 },
                { name = "nearZ",         type = "float", offset = 96 },
                { name = "farZ",          type = "float", offset = 100 },
                { name = "taskBase",      type = "uint",  offset = 104 },
                { name = "particleCount", type = "uint",  offset = 108 },
                { name = "emitterCount",  type = "uint",  offset = 112 },
                { name = "pad0",          type = "uint",  offset = 116 },
            },
        },
    },

    -- ── GPU 粒子规格常量（🔴 唯一声明点；.slang 里的同名字面量由 ─────────────────────
    -- tools/checks/rules_reflection.py 面 3 钉成**相等**，改一侧不改另一侧即构建期点名。
    -- 尺寸关系（schema 不表达关系式，写在 vfx_particles.slang 头注释与这里）：
    --   kVfxTaskGroupParticles × kVfxBillboardVerts = 64 ≤ kVfxMaxOutputVertices
    --   kVfxTaskGroupParticles × kVfxShardVerts     = 192 = kVfxMeshMaxVerts ≤ 256
    --   kVfxTaskGroupParticles × kVfxShardTris      = 64 = kVfxMeshMaxPrims
    --   mesh 的 [numthreads] = kVfxTaskGroupParticles（≤ 设备 maxMeshWorkGroupInvocations 128）
    constants = {
        -- 全局粒子池容量（plan §4.2 建议值）。池是持久化 storage buffer，不逐帧分配。
        { name = "kVfxMaxParticles", value = 32768 },
        -- 每条 overLife 曲线的采样数（线性插值；CPU 启动期按同一规则烘焙）。
        { name = "kVfxLutSamples", value = 16 },
        -- 一个 task 组覆盖的粒子上界（= mesh 组每批处理数）。
        { name = "kVfxTaskGroupParticles", value = 16 },
        -- mesh 的并行度（[numthreads] 的 X）。**不是**"每组处理多少粒子"：两段循环都按
        -- kVfxMeshThreads 跨步覆盖整个 [groupBase, particleEnd)，覆盖集与线程数解耦
        -- （同 meshlet.mesh.slang 的 strided 纪律）。当前取 16 只是性能选择。
        { name = "kVfxMeshThreads", value = 16 },
        -- billboard 几何规格：每粒子 1 四边形 = 4 顶点 2 三角。
        { name = "kVfxBillboardVerts", value = 4 },
        { name = "kVfxBillboardTris", value = 2 },
        -- proc:shard 几何规格：四面体尖晶，去索引发射（每三角 3 私有顶点）⟹ 4 三角 12 顶点。
        { name = "kVfxShardVerts", value = 12 },
        { name = "kVfxShardTris", value = 4 },
        -- mesh 输出声明上限（= 上面关系式的左端，比设备下限保守）。
        { name = "kVfxMeshMaxVerts", value = 192 },
        { name = "kVfxMeshMaxPrims", value = 64 },
        -- 设备下限（三机最小值口径，同 meshlet 的 kMeshletMaxOutputVertices）：mesh 管线
        -- 运行期核对 kVfxMeshMaxVerts/Prims ≤ 设备 maxMeshOutputVertices/Primitives。
        { name = "kVfxMaxOutputVertices", value = 256 },
        -- compute 线程数（spawn 一组一命令，线程沿 count 跨步；simulate 一线程一粒子）。
        { name = "kVfxSpawnThreads", value = 64 },
        { name = "kVfxSimThreads", value = 64 },
        -- 单次直派 task 组数上限（超过由 CPU 按活动实例槽位区间拆多次直派，
        -- plan §4.2 的「单次直派组数设上限常量」；task shader 越界早退）。
        { name = "kVfxMaxTaskGroupsPerDraw", value = 4096 },
        -- 材质白名单（与 C++ vfx_descriptor 的 VfxMaterial 同值；GPU 侧只做图案分支）
        { name = "kVfxMaterialSpark", value = 0 },
        { name = "kVfxMaterialFireCore", value = 1 },
        { name = "kVfxMaterialEmber", value = 2 },
        { name = "kVfxMaterialSmoke", value = 3 },
        { name = "kVfxMaterialFrostMist", value = 4 },
        { name = "kVfxMaterialIceCrystal", value = 5 },
        -- 形状（billboard / mesh(proc:shard)）
        { name = "kVfxShapeBillboard", value = 0 },
        { name = "kVfxShapeShard", value = 1 },
        -- emitter flags 位（VfxEmitterGpu.flags；C++ 写侧与 shader 读侧同吃这一份）
        { name = "kVfxEmitterFlagSoft", value = 1 },
        { name = "kVfxEmitterFlagAlphaBlend", value = 2 },
    },
}
