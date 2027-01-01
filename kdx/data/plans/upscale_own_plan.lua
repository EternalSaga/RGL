--!role plan render
-- upscale_own_plan.lua —— 自家上采样（`aa.fsr` 的默认实现 `upscale.fsr_own`）前向
-- 生产 plan（阶段 3A，2026-12-31）。
--
-- 由 `LuaPlanProvider` 装载（main:graph 在 `runtime.aa == fsr` 时挂 `aa.fsr`），挂到
-- `RgGraphAssemblyContext::planProvider`。本文件是 `aa.fsr` 前向形状的**唯一生产 owner**；
-- C++ `planUpscaleOwn` 只保留为测试 oracle。门开但脚本装载失败 = 拒启动，不回落 C++。
--
-- 形状与 C++ oracle 逐项等价（oracle = `render_graph_feature_compiler_plans_upscale_own`）：
--  · 幂等：`upscale_prepare_inputs` pass 已在图里 = 空 ops；
--  · 与 vendor 黑盒互斥：图里已有 `upscale` pass 或 `upscale_out` 附件 = `orderConflict`；
--  · 锚点：tonemap 缺 = `missingAnchor`；tonemap 当前色输入 / depth / velocity 任一缺 =
--    `missingRole`；
--  · 附件 = 23 枚图属 image（22 枚表驱动 + `upscale_out`，字段与
--    `upscaleOwnAttachmentDescs()` 一致：格式/extent 规则/mip/history/reserved/
--    storageImage/SPD 多 mip 描述符链）+ 1 枚参数缓冲 `upscale_param_buffer`
--    （`RgAttachmentKind::buffer` resident，阶段 3B-1）；
--  · pass = 8 条 bodyOwned compute（按 vendor 调度序，依次插在 tonemap 之前），
--    3 组 ping-pong 用 `storageImageReadWrite`（outputs 侧 union 覆盖相位），
--  · 末尾把 tonemap 旧色输入 redirect 到 `upscale_out`（sampleRead）。
--
-- 本文件只产 `RgEditOp`，不碰 Vulkan/资源生命周期/命令/barrier；clear 动作仍在节点体里
-- （首帧/reset 条件是动态量，见 C++ oracle 文件头）。
--
-- API = 对象模型：名字不手打，`rg.name.*` / `rg.state.*` / `rg.image_format.*` /
-- `rg.usage.*` / `rg.pass.*` / `rg.kind.*` / `rg.extentBase.*` 是宿主从 C++ 单一来源生成的
-- 常量表；枚举走强类型 Scalar。顶层契约：只定义函数 + return { plan = plan }。

local function plan()
    local g = graph_new()

    -- 幂等：名字是判据（同一份 desc 可能被重编译/trial 跑两次）。
    if g:has_pass(rg.state.upscale_prepare_inputs) then
        return
    end
    -- 与 vendor 黑盒实现互斥：不许在同一张图里混两套 upscale 节点/输出。
    if g:has_pass(rg.state.upscale) or g:has_attachment(rg.name.upscale_out) then
        g:refuse(rg.refusal.orderConflict,
            "图里已有 vendor upscale 节点或 upscale_out 附件（两实现互斥，不能混图）")
        return
    end
    -- 锚点（次序与 C++ oracle 一致）：tonemap → 色输入 → depth → velocity。
    if not g:has_pass(rg.name.tonemap) then
        g:refuse(rg.refusal.missingAnchor,
            "图里没有 tonemap pass（upscale.fsr_own 要插在它之前、并 redirect 它的色输入）")
        return
    end
    local old = g:color_input(rg.name.tonemap)
    if old == nil then
        g:refuse(rg.refusal.missingRole,
            "tonemap 没有 sampleRead 的色输入（自家 upscale 不知道该从哪张链头取色）")
        return
    end
    if not g:has_attachment(rg.name.depth) then
        g:refuse(rg.refusal.missingRole, "图里没有 depth 附件（上采样要读深度）")
        return
    end
    if not g:has_attachment(rg.name.velocity) then
        g:refuse(rg.refusal.missingRole, "图里没有 velocity 附件（时域上采样要读速度场）")
        return
    end

    -- ── 23 枚图属附件（顺序 = upscale_tables 资源表：19 内部 + 4 共享）─────────────
    -- opts: fixed={w=,h=} / scale / swapchain / history / reserved / storage / mips / mipChain
    local function add_att(name, format, opts)
        local a = g:new_attachment(name, rg.kind.offscreen):image_format(format)
        if opts.fixed then a:extent(opts.fixed.w, opts.fixed.h) end
        if opts.scale then a:extent_scale(opts.scale) end
        if opts.swapchain then a:extent_base(rg.extentBase.swapchain) end
        if opts.history then a:history(true) end
        if opts.reserved then a:reserved(true) end
        if opts.storage then a:storage_image(true) end
        if opts.mips then a:mip_levels(opts.mips) end
        if opts.mipChain ~= nil then a:storage_mip_chain(opts.mipChain) end
        g:append(a)
    end

    -- 内部 19 个（按 identifierId 升序）
    add_att(rg.name.upscale_new_locks, rg.image_format.r8_unorm,
        {swapchain = true, storage = true})
    add_att(rg.name.upscale_lanczos_lut, rg.image_format.r16_snorm,
        {fixed = {w = 128, h = 1}, reserved = true})
    add_att(rg.name.upscale_spd_atomic, rg.image_format.r32_uint,
        {fixed = {w = 1, h = 1}, storage = true})
    add_att(rg.name.upscale_accumulation_1, rg.image_format.r8_unorm,
        {history = true, storage = true})
    add_att(rg.name.upscale_accumulation_2, rg.image_format.r8_unorm,
        {history = true, storage = true})
    add_att(rg.name.upscale_internal_upscaled_1, rg.image_format.rgba16_sfloat,
        {swapchain = true, history = true, storage = true})
    add_att(rg.name.upscale_internal_upscaled_2, rg.image_format.rgba16_sfloat,
        {swapchain = true, history = true, storage = true})
    add_att(rg.name.upscale_default_reactivity_mask, rg.image_format.r8_unorm,
        {fixed = {w = 1, h = 1}, reserved = true})
    add_att(rg.name.upscale_dilated_reactive_masks, rg.image_format.rgba8_unorm,
        {storage = true})
    add_att(rg.name.upscale_spd_mips, rg.image_format.rg16_sfloat,
        {scale = 0.5, mips = 8, mipChain = true})
    add_att(rg.name.upscale_default_exposure, rg.image_format.rg32_sfloat,
        {fixed = {w = 1, h = 1}, reserved = true})
    add_att(rg.name.upscale_frame_info, rg.image_format.rgba32_sfloat,
        {fixed = {w = 1, h = 1}, storage = true})
    add_att(rg.name.upscale_luma_history_1, rg.image_format.rgba16_sfloat,
        {history = true, storage = true})
    add_att(rg.name.upscale_luma_history_2, rg.image_format.rgba16_sfloat,
        {history = true, storage = true})
    add_att(rg.name.upscale_luma_1, rg.image_format.r16_sfloat,
        {history = true, storage = true})
    add_att(rg.name.upscale_luma_2, rg.image_format.r16_sfloat,
        {history = true, storage = true})
    add_att(rg.name.upscale_shading_change, rg.image_format.r8_unorm,
        {scale = 0.5, storage = true})
    add_att(rg.name.upscale_farthest_depth_mip1, rg.image_format.r16_sfloat,
        {scale = 0.5, storage = true})
    add_att(rg.name.upscale_intermediate_fp16x1, rg.image_format.r16_sfloat,
        {storage = true})
    -- 共享 4 个（按 manifest shared.* 名升序）
    add_att(rg.name.upscale_dilated_depth, rg.image_format.r32_sfloat, {storage = true})
    add_att(rg.name.upscale_dilated_motion_vectors, rg.image_format.rg16_sfloat,
        {storage = true})
    add_att(rg.name.upscale_reconstructed_prev_nearest_depth, rg.image_format.r32_uint,
        {storage = true})
    -- 输出：规格与 C++ 单源 `upscaleOutAttachmentDesc()` 一致（上屏 extent）。
    add_att(rg.name.upscale_out, rg.image_format.rgba16_sfloat,
        {swapchain = true, storage = true})

    -- 阶段 3B-1：可训练参数缓冲（buffer 档 resident；尺寸由 owner 经生成契约 sizeof 登记）。
    -- GPU 实际消费值 = 5 旋钮 + rcasConfig（sharpness 主机 exp2 单源）；enableSharpening 不进缓冲。
    local params = g:new_attachment(rg.name.upscale_param_buffer, rg.kind.buffer)
    params:resident(true)
    g:append(params)

    -- ── 8 条 bodyOwned compute pass（vendor 调度序；依次插在 tonemap 之前）────────────
    local function new_pass(state, wgx, wgy, wgz)
        local p = g:new_pass(state, rg.pass.compute)
        p:state(state):workgroup(wgx, wgy, wgz):body_owned()
        return p
    end
    -- 读边（compute 采样读）：load/store 沿用样张约定（load/store）。
    local function srv(p, name)
        p:input(name, rg.usage.sampleRead)
    end
    -- 写边（storage image 写）：loadOp 无执行效果，与 oracle 同形（load/store）。
    local function uav(p, name)
        p:output(name, rg.usage.storageImageWrite, rg.load.load, rg.store.store)
    end
    -- ping-pong union：outputs 侧一次引用同时覆盖读+写。
    local function rw(p, name)
        p:output(name, rg.usage.storageImageReadWrite, rg.load.load, rg.store.store)
    end

    -- 1/8 prepare_inputs
    local p = new_pass(rg.state.upscale_prepare_inputs, 8, 8, 1)
    uav(p, rg.name.upscale_dilated_motion_vectors)
    uav(p, rg.name.upscale_dilated_depth)
    uav(p, rg.name.upscale_reconstructed_prev_nearest_depth)
    uav(p, rg.name.upscale_intermediate_fp16x1)
    uav(p, rg.name.upscale_luma_1)
    uav(p, rg.name.upscale_luma_2)
    srv(p, old)
    srv(p, rg.name.velocity)
    srv(p, rg.name.depth)
    g:insert_before(p, rg.name.tonemap)

    -- 2/8 luma_pyramid
    p = new_pass(rg.state.upscale_luma_pyramid, 256, 1, 1)
    uav(p, rg.name.upscale_spd_atomic)
    uav(p, rg.name.upscale_frame_info)
    uav(p, rg.name.upscale_spd_mips)
    uav(p, rg.name.upscale_farthest_depth_mip1)
    srv(p, rg.name.upscale_luma_1)
    srv(p, rg.name.upscale_luma_2)
    srv(p, rg.name.upscale_intermediate_fp16x1)
    g:insert_before(p, rg.name.tonemap)

    -- 3/8 shading_change_pyramid
    p = new_pass(rg.state.upscale_shading_change_pyramid, 256, 1, 1)
    uav(p, rg.name.upscale_spd_atomic)
    uav(p, rg.name.upscale_spd_mips)
    srv(p, rg.name.upscale_luma_1)
    srv(p, rg.name.upscale_luma_2)
    srv(p, rg.name.upscale_dilated_motion_vectors)
    g:insert_before(p, rg.name.tonemap)

    -- 4/8 shading_change
    p = new_pass(rg.state.upscale_shading_change, 8, 8, 1)
    uav(p, rg.name.upscale_shading_change)
    srv(p, rg.name.upscale_spd_mips)
    g:insert_before(p, rg.name.tonemap)

    -- 5/8 prepare_reactivity
    p = new_pass(rg.state.upscale_prepare_reactivity, 8, 8, 1)
    uav(p, rg.name.upscale_dilated_reactive_masks)
    uav(p, rg.name.upscale_new_locks)
    rw(p, rg.name.upscale_accumulation_1)
    rw(p, rg.name.upscale_accumulation_2)
    srv(p, rg.name.upscale_reconstructed_prev_nearest_depth)
    srv(p, rg.name.upscale_dilated_motion_vectors)
    srv(p, rg.name.upscale_dilated_depth)
    srv(p, rg.name.upscale_shading_change)
    srv(p, rg.name.upscale_luma_1)
    srv(p, rg.name.upscale_luma_2)
    p:input(rg.name.upscale_param_buffer, rg.usage.storageRead)
    g:insert_before(p, rg.name.tonemap)

    -- 6/8 luma_instability
    p = new_pass(rg.state.upscale_luma_instability, 8, 8, 1)
    rw(p, rg.name.upscale_luma_history_1)
    rw(p, rg.name.upscale_luma_history_2)
    uav(p, rg.name.upscale_intermediate_fp16x1)
    srv(p, rg.name.upscale_dilated_reactive_masks)
    srv(p, rg.name.upscale_dilated_motion_vectors)
    srv(p, rg.name.upscale_luma_1)
    srv(p, rg.name.upscale_luma_2)
    g:insert_before(p, rg.name.tonemap)

    -- 7/8 accumulate_sharpen
    p = new_pass(rg.state.upscale_accumulate_sharpen, 8, 8, 1)
    rw(p, rg.name.upscale_internal_upscaled_1)
    rw(p, rg.name.upscale_internal_upscaled_2)
    uav(p, rg.name.upscale_new_locks)
    srv(p, rg.name.upscale_dilated_reactive_masks)
    srv(p, rg.name.upscale_dilated_motion_vectors)
    srv(p, rg.name.upscale_farthest_depth_mip1)
    srv(p, rg.name.upscale_intermediate_fp16x1)
    srv(p, old)
    p:input(rg.name.upscale_param_buffer, rg.usage.storageRead)
    g:insert_before(p, rg.name.tonemap)

    -- 8/8 rcas
    p = new_pass(rg.state.upscale_rcas, 64, 1, 1)
    uav(p, rg.name.upscale_out)
    srv(p, rg.name.upscale_internal_upscaled_1)
    srv(p, rg.name.upscale_internal_upscaled_2)
    p:input(rg.name.upscale_param_buffer, rg.usage.storageRead)
    g:insert_before(p, rg.name.tonemap)

    -- tonemap 旧色输入 → upscale_out（sampleRead）。
    g:redirect_input(rg.name.tonemap, old, rg.name.upscale_out, rg.usage.sampleRead)
end

return { plan = plan }
