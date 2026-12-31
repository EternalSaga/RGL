--!role plan render
-- upscale_train_plan.lua —— dev-only 训练图特性（`upscale.train`）的 loss 段生产 plan
-- （阶段 3B-2a，2026-12-31）。
--
-- 由 `LuaPlanProvider` 装载（main:graph 只在训练子系统声明且训练模式激活、且 `aa.fsr`
-- 生效时挂 `upscale.train`），挂到 `RgGraphAssemblyContext::planProvider`。本文件是
-- `upscale.train` 图形态的唯一生产 owner；C++ 静态表只留一条结构化拒绝兜底
-- （`planUpscaleTrainProviderRequired`，特性生效而 provider 未装载 = 响亮拒绝）。
--
-- 形状（与 `docs/上采样可微训练_plan.md` §3B-2a 对齐）：
--  · 幂等：`training_loss` pass 已在图里 = 空 ops；
--  · 只追加 loss 段，**不复制前向 8 pass**：图里必须有 `upscale_prepare_inputs` /
--    `upscale_rcas` 与前向输出 `upscale_out`，否则 `missingRole` 拒绝；
--  · 锚点：`tonemap` 缺 = `missingAnchor`；三条 pass 依次插在 tonemap 之前（after 目录
--    申报 `aa.fsr` 保证排在整条前向 8 pass 之后）；
--  · 附件 = 4 枚图属 image（`training_gt` / `training_dloss` / `training_loss_partial`
--    输出分辨率 rgba32_sfloat，`training_loss_readout` 1×1 标量镜像；规格与
--    `trainingImageAttachmentDescs()` 一致）+ 2 枚 buffer（`training_gt_buffer` resident
--    hostWrite 上传 + `training_loss_scalar` 图内写 16B 标量）；
--  · pass = 3 条图内 compute，顺序固定：
--      1. `training_gt_upload`（8×8，imageExtent = training_gt）：GT buffer → GT 图；
--      2. `training_loss`（16×16，imageExtent = training_dloss）：读 upscale_out + GT，
--         写 dL/dout 与固定槽位块部分和（training_loss_partial[gx,gy]）；
--      3. `training_loss_reduce`（1×1 bodyOwned）：固定顺序二段归约 → training_loss_scalar
--         buffer + training_loss_readout 1×1 镜像。
--
-- 本文件只产 `RgEditOp`，不碰 Vulkan/资源生命周期/命令/barrier；GT 上传与逐帧 dispatch 在
-- `training_pass` 节点体，hostWrite→computeRead 的 training_gt_buffer barrier 由图计划发
-- （`planTrainingGtBufferBarrier`，锚点 = training_gt_upload）。
--
-- 占位 loss = 线性 HDR RGB 的 L2（alpha 忽略），与正式 loss 设计隔离，可替换；详见
-- `kdx/shaders/training_loss.comp.slang` 头注释。

local function plan()
    local g = graph_new()

    -- 幂等：名字是判据（重编译/trial 同一份 desc 可能跑两次）。
    if g:has_pass(rg.state.training_loss) then
        return
    end
    -- 部分落图（只出现 upload/reduce 而没 loss）= 图的形态已经破坏，响亮拒绝。
    if g:has_pass(rg.state.training_gt_upload) or g:has_pass(rg.state.training_loss_reduce) then
        g:refuse(rg.refusal.orderConflict,
            "训练 loss 段图里只有部分 pass（缺 training_loss），不能叠加第二份")
        return
    end
    -- 不复制前向：必须有自家 8 pass 的前后锚点与输出，否则前向没落图/被替换 = 拒。
    if not g:has_pass(rg.state.upscale_prepare_inputs)
        or not g:has_pass(rg.state.upscale_rcas) then
        g:refuse(rg.refusal.missingRole,
            "训练 loss 段只追加在自家上采样 8 pass 前向之后；图里缺 upscale_prepare_inputs / upscale_rcas")
        return
    end
    if not g:has_attachment(rg.name.upscale_out) then
        g:refuse(rg.refusal.missingRole,
            "训练 loss 段读 upscale_out，但图里没有该附件（前向输出缺失）")
        return
    end
    if not g:has_pass(rg.name.tonemap) then
        g:refuse(rg.refusal.missingAnchor,
            "图里没有 tonemap pass（训练 loss 段要插在它之前、紧跟前向 8 pass）")
        return
    end

    -- 附件碰撞（同名训练附件已在图里 = 不该叠加第二份训练段）。
    for _, name in ipairs({
        rg.name.training_gt,
        rg.name.training_dloss,
        rg.name.training_loss_partial,
        rg.name.training_loss_readout,
        rg.name.training_gt_buffer,
        rg.name.training_loss_scalar,
    }) do
        if g:has_attachment(name) then
            g:refuse(rg.refusal.nameCollision,
                "图里已有训练附件 '" .. tostring(name) .. "'（训练段不允许叠加第二份）")
            return
        end
    end

    -- ── 4 枚图属图像附件（规格与 trainingImageAttachmentDescs() 逐字段一致）────────
    local function add_image(name, opts)
        local a = g:new_attachment(name, rg.kind.offscreen, rg.format.rgba32_sfloat)
        if opts.fixed then
            a:extent(opts.fixed.w, opts.fixed.h)
        else
            a:extent_base(rg.extentBase.swapchain)
        end
        a:storage_image(true)
        g:append(a)
    end
    add_image(rg.name.training_gt, {})
    add_image(rg.name.training_dloss, {})
    add_image(rg.name.training_loss_partial, {})
    add_image(rg.name.training_loss_readout, {fixed = {w = 1, h = 1}})

    -- ── 2 枚 buffer 附件（GT 宿主上传 resident；loss 标量图内写）──────────────────
    local gtBuffer = g:new_attachment(rg.name.training_gt_buffer, rg.kind.buffer,
        rg.format.inherit)
    gtBuffer:resident(true)
    g:append(gtBuffer)
    local lossScalar = g:new_attachment(rg.name.training_loss_scalar, rg.kind.buffer,
        rg.format.inherit)
    g:append(lossScalar)

    -- ── 3 条图内 compute pass（固定顺序，依次插在 tonemap 之前）────────────────────
    -- 1/3 training_gt_upload（8×8，imageExtent = training_gt）
    local upload = g:new_pass(rg.state.training_gt_upload, rg.pass.compute)
    upload:state(rg.state.training_gt_upload):workgroup(8, 8, 1)
    upload:size_from(rg.name.training_gt)
    upload:input(rg.name.training_gt_buffer, rg.usage.storageRead)
    upload:output(rg.name.training_gt, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(upload, rg.name.tonemap)

    -- 2/3 training_loss（16×16，imageExtent = training_dloss）
    local loss = g:new_pass(rg.state.training_loss, rg.pass.compute)
    loss:state(rg.state.training_loss):workgroup(16, 16, 1)
    loss:size_from(rg.name.training_dloss)
    loss:input(rg.name.upscale_out, rg.usage.sampleRead)
    loss:input(rg.name.training_gt, rg.usage.sampleRead)
    loss:output(rg.name.training_dloss, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    loss:output(rg.name.training_loss_partial, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(loss, rg.name.tonemap)

    -- 3/3 training_loss_reduce（1×1 bodyOwned，固定顺序二段归约）
    local reduce = g:new_pass(rg.state.training_loss_reduce, rg.pass.compute)
    reduce:state(rg.state.training_loss_reduce):workgroup(1, 1, 1):body_owned()
    reduce:input(rg.name.training_loss_partial, rg.usage.sampleRead)
    reduce:output(rg.name.training_loss_readout, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    reduce:output(rg.name.training_loss_scalar, rg.usage.storageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(reduce, rg.name.tonemap)
end

return { plan = plan }
