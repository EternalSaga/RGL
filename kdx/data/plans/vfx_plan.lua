--!role plan render
-- vfx_plan.lua —— VFX 粒子的**生产 plan**（P2 图形侧，2026-12-23）。
--
-- 由 `LuaPlanProvider` 装载（main:graph 按 `runtime.vfx.enabled` 门），挂到
-- `RgGraphAssemblyContext::planProvider`。本特性没有同 id 的 C++ 生产 plan：本文件是唯一
-- owner（需要 oracle 时只进 tests）。
--
-- 本文件只产 `RgEditOp`，不生成 shader、不碰 Vulkan/资源生命周期。图内形状 = 三枚 pass：
--   1. `vfx_copy`（blit）：把 swapchain 色消费者的**当前**色输入整幅拷进 `vfx_out`；
--   2. `vfx_sim`（compute，bodyOwned）：粒子模拟，写 `vfx_particles`、读生成指令 /
--      emitter 参数表 / 曲线 LUT 三张常驻 buffer；
--   3. `vfx_draw`（graphics）：`vfx_out` 图属 colorWrite（load/store）+ depth sampleRead +
--      粒子 / emitter buffer storageRead。
-- 最后把消费者的色输入 redirect 到 `vfx_out`。
--
-- 次序不在本文件判：目录 `vfx.after = {aa.taa, aa.fsr, ssr, ao_apply, water}` +
-- `vfx.before = {bloom}` 由 `checkAdoptionOrder` 保证。这里只按当前工作图解析链头。
--
-- API = 对象模型：`graph_new()` 给 `Borrowed<GraphPlan>`；`g:new_pass` / `g:new_attachment`
-- 给借用 builder。名字不手打：`rg.name.*` / `rg.state.*` / `rg.format.*` / `rg.usage.*` /
-- `rg.pass.*` / `rg.kind.*` 是宿主从 C++ 单一来源生成的常量表。
--
-- 顶层契约：只定义函数 + return { plan = plan }（装载期零副作用）。

local function plan()
    local g = graph_new()

    -- 幂等：vfx_out 已落过 = 空 ops（与 water_plan / C++ planWater 同形）。重编译 / 编辑器
    -- trial 可能在同一张已经应用过的图上再跑一次；不先判会让下面读到自己改过的消费者输入。
    if g:has_attachment(rg.name.vfx_out) then
        return
    end

    -- 形状锚点：swapchain 色消费者 = 图尾那枚「写 swapchain 且读色附件」的 pass。
    -- 锚它（而不是固定 tonemap/scene_hdr）⟹ 内建图与自定义 Lua 图都成立。
    local consumer = g:swapchain_color_consumer()
    if consumer == nil then
        g:refuse(rg.refusal.missingAnchor,
            "图里没有写 swapchain 且读色附件的消费者 pass（vfx 要插在它之前、"
            .. "并 redirect 它的色输入）")
        return
    end
    if not g:has_attachment(rg.name.depth) then
        g:refuse(rg.refusal.missingRole,
            "图里没有 depth 附件（vfx_draw 的 soft particle 要采样场景深度）")
        return
    end
    -- 色输入 = 消费者的当前色输入（后处理链链头产物）。读它而不是固定 scene_hdr：
    -- 固定读 + redirect 会在 TAA/SSR/ao_apply/water 生效时静默旁路那条链。
    local old = g:color_input(consumer)
    if old == nil then
        g:refuse(rg.refusal.missingRole,
            "swapchain 消费者没有 sampleRead 的色输入（vfx 不知道该拷谁）")
        return
    end

    -- ── 附件 ──────────────────────────────────────────────────────────────
    -- vfx_out = offscreen 全分辨率 rgba16_sfloat，**非 storageImage**：它只走渲染/传输角色
    -- （blit 写 / graphics 写 / 消费者采样读）。
    local out = g:new_attachment(rg.name.vfx_out, rg.kind.offscreen, rg.format.rgba16_sfloat)
    g:append(out)

    -- 粒子池：图内生产/消费（sim 写、draw 读）⟹ 非 resident。
    local particles = g:new_attachment(rg.name.vfx_particles, rg.kind.buffer,
        rg.format.inherit)
    g:append(particles)

    -- 生成指令表 / emitter 参数表 / 曲线 LUT：图外生产、图内只读 ⟹ resident
    -- （读前置豁免；句柄与字节数归下一批的 GPU 粒子池，名字/容量契约 = vfx_graph_contracts）。
    local spawn = g:new_attachment(rg.name.vfx_spawn, rg.kind.buffer, rg.format.inherit)
    spawn:resident(true)
    g:append(spawn)

    local emitters = g:new_attachment(rg.name.vfx_emitters, rg.kind.buffer,
        rg.format.inherit)
    emitters:resident(true)
    g:append(emitters)

    local lut = g:new_attachment(rg.name.vfx_lut, rg.kind.buffer, rg.format.inherit)
    lut:resident(true)
    g:append(lut)

    -- ── pass ──────────────────────────────────────────────────────────────
    -- 三枚都锚在同一个 consumer 上，按「copy → sim → draw」的插入序落位：
    -- insert_before 每次紧贴 consumer，故最终线性序 = copy, sim, draw, consumer。
    -- 这个序是判据不是风格：draw 要读 sim 写的粒子池；copy 必须先把旧色拷进 vfx_out，
    -- draw 才能 load 它继续叠。
    local copy = g:new_pass(rg.name.vfx_copy, rg.pass.blit)
    copy:input_ops(old, rg.usage.transferRead, rg.load.clear, rg.store.store)
    copy:output(rg.name.vfx_out, rg.usage.transferWrite, rg.load.clear, rg.store.store)
    g:insert_before(copy, consumer)

    local sim = g:new_pass(rg.name.vfx_sim, rg.pass.compute)
    -- bodyOwned：组数由节点体按活动实例算，图不存组数也不存尺寸来源。workgroup 是
    -- schema 占位（bodyOwned 档不消费）⟹ 写 1×1×1，不在这里抄一份线程数常量。
    sim:state(rg.state.vfx_sim):workgroup(1, 1, 1):body_owned()
    sim:output(rg.name.vfx_particles, rg.usage.storageWrite, rg.load.clear, rg.store.store)
    sim:input(rg.name.vfx_spawn, rg.usage.storageRead)
    sim:input(rg.name.vfx_emitters, rg.usage.storageRead)
    sim:input(rg.name.vfx_lut, rg.usage.storageRead)
    g:insert_before(sim, consumer)

    local draw = g:new_pass(rg.name.vfx_draw, rg.pass.graphics)
    draw:state(rg.state.vfx_draw)
    draw:output(rg.name.vfx_out, rg.usage.colorWrite, rg.load.load, rg.store.store)
    draw:input(rg.name.depth, rg.usage.sampleRead)
    draw:input(rg.name.vfx_particles, rg.usage.storageRead)
    draw:input(rg.name.vfx_emitters, rg.usage.storageRead)
    g:insert_before(draw, consumer)

    -- 链尾接线：消费者改读 vfx_out（与 water/bloom 同一条 redirect 逻辑）。
    g:redirect_input(consumer, old, rg.name.vfx_out, rg.usage.sampleRead)
end

return { plan = plan }
