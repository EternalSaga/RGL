--!role plan render
-- upscale_train_plan.lua —— dev-only 训练图特性（`upscale.train`）的 loss + 反向段生产 plan
-- （阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c，2026-12-31）。
--
-- 由 `LuaPlanProvider` 装载（main:graph 只在训练子系统声明且训练模式激活、且 `aa.fsr`
-- 生效时挂 `upscale.train`），挂到 `RgGraphAssemblyContext::planProvider`。本文件是
-- `upscale.train` 图形态的唯一生产 owner；C++ 静态表只留一条结构化拒绝兜底
-- （`planUpscaleTrainProviderRequired`，特性生效而 provider 未装载 = 响亮拒绝）。
--
-- 形状（与 `docs/上采样可微训练_plan.md` §3B-2a / 3B-2b-1 / 3B-2b-2b / 3B-2b-2c 对齐）：
--  · 幂等：8 条训练 pass 全已在图里 = 空 ops；只出现其中一部分 = `orderConflict` 拒绝；
--  · 只追加 loss+反向段，**不复制前向 8 pass**：图里必须有 `upscale_prepare_inputs` /
--    `upscale_rcas` 与前向输出 `upscale_out`，否则 `missingRole` 拒绝；
--  · 锚点：`tonemap` 缺 = `missingAnchor`；八条 pass 依次插在 tonemap 之前（after 目录
--    申报 `aa.fsr` 保证排在整条前向 8 pass 之后）；链头色输入从图事实（前向
--    `upscale_prepare_inputs` 的色输入边）解析，缺 = `missingRole` 结构化拒绝；
--  · 顺序 = forward → loss → reverse：
--      `training_gt_upload` → `training_loss` → `training_loss_reduce`
--      → `training_rcas_adjoint` → `training_accum_adjoint` → `training_accum_lr_adjoint`
--      → `training_instability_adjoint` → `training_reactivity_adjoint`
--      → `training_dparams_reduce`。
--    `training_loss_reduce` 是 loss 段收口（标量/readout），与反向段无数据依赖；让 adjoint
--    紧随 loss 段（loss_reduce 先跑完、再读 dloss 进反向）保持「loss 段全完 → reverse」口径。
--    `training_accum_adjoint` 读 `training_rcas_dinput` 种子并写 HR 局部梯度（dmask_local /
--    dluma_local）+ velocity 块部分和；`training_accum_lr_adjoint` 把它们确定性 gather 转置
--    成 LR 邻接（training_accum_dmask/dluma）；`training_instability_adjoint` 消费
--    training_accum_dluma 种子（pass6 图内 adjoint）确定性 gather 转置写
--    training_instability_dmask；`training_reactivity_adjoint` 读
--    training_accum_dmask + training_instability_dmask（固定顺序相加）与前向 pass5 输入
--    重放 4 旋钮梯度 → training_reactivity_partial。
--  · 附件 = 14 枚图属 image（`training_gt` / `training_dloss` / `training_loss_partial` /
--    `training_rcas_dinput` / `training_dparams_partial` / `training_accum_partial` /
--    `training_accum_dmask_local` 输出分辨率 rgba32_sfloat，`training_accum_dluma_local`
--    输出分辨率 r32_sfloat；`training_accum_dmask` / `training_reactivity_partial` /
--    `training_instability_dmask` render 网格 rgba32_sfloat、`training_accum_dluma` render
--    网格 r32_sfloat；`training_loss_readout` 1×1、`training_dparams_readout` 3×1 标量镜像；
--    规格与 `trainingImageAttachmentDescs()` 一致）+ 3 枚 buffer（`training_gt_buffer`
--    resident hostWrite 上传、`training_loss_scalar` 16B 图内写、`training_dparams` 36B
--    图内写）；
--  · pass = 9 条图内 compute：
--      1. `training_gt_upload`（8×8，imageExtent = training_gt）：GT buffer → GT 图；
--      2. `training_loss`（16×16，imageExtent = training_dloss）：读 upscale_out + GT，
--         写 dL/dout 与固定槽位块部分和（training_loss_partial[gx,gy]）；
--      3. `training_loss_reduce`（1×1 bodyOwned）：固定顺序二段归约 → training_loss_scalar
--         buffer + training_loss_readout 1×1 镜像；
--      4. `training_rcas_adjoint`（16×16，imageExtent = training_rcas_dinput）：读
--         training_dloss + 前向 rcas 实际输入相位槽（internal_upscaled_1/2 两相都画边，
--         节点体按共享相位选绑定）+ upscale_param_buffer，写全分辨率邻接
--         training_rcas_dinput 与 dParams 块部分和 training_dparams_partial；
--      5. `training_accum_adjoint`（16×16，imageExtent = training_accum_partial）：读
--         training_rcas_dinput 种子 + 前向 pass7 输入（dilated_reactive_masks /
--         dilated_motion_vectors / farthest_depth_mip1 / intermediate_fp16x1 / 链头色输入 /
--         internal_upscaled_1+2 两相历史边 / upscale_param_buffer），逐 HR 像素 replay 前向
--         链求 velocityFactor 局部梯度 + 采样后 mask/luma 局部导数，写 training_accum_partial
--         与 training_accum_dmask_local / training_accum_dluma_local；
--      6. `training_accum_lr_adjoint`（8×8，imageExtent = training_accum_dmask）：读 HR 局部
--         梯度两图，确定性 gather 转置（前向同款 UV/双线性权重）写 render 网格的
--         training_accum_dmask / training_accum_dluma；
--      7. `training_instability_adjoint`（8×8，imageExtent = training_instability_dmask）：
--         读 training_accum_dluma + 前向 pass6 输入（dilated_reactive_masks /
--         dilated_motion_vectors / luma_1+2 两相边 / luma_history_1+2 两相边；exposure 为
--         external 槽不画边；不画参数缓冲边），gather 转置写 render 网格的
--         training_instability_dmask；
--      8. `training_reactivity_adjoint`（16×16，imageExtent = training_reactivity_partial）：
--         读 training_accum_dmask + training_instability_dmask（固定顺序相加）+ 前向 pass5 输入（reconstructed_prev_nearest_depth /
--         dilated_motion_vectors / dilated_depth / shading_change / accumulation_1+2 两相边 /
--         upscale_param_buffer；默认反应性遮罩为 external 槽），重放参数依赖段并写 16×16 块
--         固定槽位部分和 training_reactivity_partial；
--      9. `training_dparams_reduce`（1×1 bodyOwned）：固定顺序归约
--         training_dparams_partial → training_accum_partial → training_reactivity_partial
--         → training_dparams buffer + training_dparams_readout 3×1 镜像。
--
-- 本文件只产 `RgEditOp`，不碰 Vulkan/资源生命周期/命令/barrier；GT 上传与逐帧 dispatch 在
-- `training_pass` 节点体，hostWrite→computeRead 的 training_gt_buffer barrier 由图计划发
-- （`planTrainingGtBufferBarrier`，锚点 = training_gt_upload）。`training_dparams` 由
-- `training_dparams_reduce` 写、图内无读者（宿主/夹具读 3×1 镜像），不需要图发 buffer barrier。
--
-- 占位 loss = 线性 HDR RGB 的 L2（alpha 忽略），与正式 loss 设计隔离，可替换；详见
-- `kdx/shaders/training_loss.comp.slang` 头注释。rcas adjoint 数学/固定梯度代理见
-- `kdx/shaders/training_rcas_adjoint.comp.slang` 头注释。

local function plan()
    local g = graph_new()

    -- 幂等/部分落图：名字是判据（重编译/trial 同一份 desc 可能跑两次）。
    local trainingPasses = {
        rg.state.training_gt_upload,
        rg.state.training_loss,
        rg.state.training_loss_reduce,
        rg.state.training_rcas_adjoint,
        rg.state.training_accum_adjoint,
        rg.state.training_accum_lr_adjoint,
        rg.state.training_instability_adjoint,
        rg.state.training_reactivity_adjoint,
        rg.state.training_dparams_reduce,
    }
    local present = 0
    for _, state in ipairs(trainingPasses) do
        if g:has_pass(state) then present = present + 1 end
    end
    if present == #trainingPasses then
        return
    end
    if present > 0 then
        g:refuse(rg.refusal.orderConflict,
            "训练 loss/反向段图里只有部分 pass（9 条必须同批落图），不能叠加第二份")
        return
    end

    -- 不复制前向：必须有自家 8 pass 的前后锚点与输出，否则前向没落图/被替换 = 拒。
    if not g:has_pass(rg.state.upscale_prepare_inputs)
        or not g:has_pass(rg.state.upscale_rcas) then
        g:refuse(rg.refusal.missingRole,
            "训练 loss+反向段只追加在自家上采样 8 pass 前向之后；图里缺 upscale_prepare_inputs / upscale_rcas")
        return
    end
    if not g:has_attachment(rg.name.upscale_out) then
        g:refuse(rg.refusal.missingRole,
            "训练 loss+反向段读 upscale_out，但图里没有该附件（前向输出缺失）")
        return
    end
    if not g:has_attachment(rg.name.upscale_param_buffer) then
        g:refuse(rg.refusal.missingRole,
            "训练 rcas adjoint 读 upscale_param_buffer，但图里没有该附件（前向参数缓冲缺失）")
        return
    end
    if not g:has_pass(rg.name.tonemap) then
        g:refuse(rg.refusal.missingAnchor,
            "图里没有 tonemap pass（训练 loss/反向段要插在它之前、紧跟前向 8 pass）")
        return
    end
    -- 链头色输入 = 前向 prepare_inputs 的色输入边（forward edge；不硬编码 ao_applied）。
    -- 缺 = 结构化拒绝（pass7 adjoint 要 replay 前向 3×3 链头色采样）。
    local colorInput = g:color_input(rg.state.upscale_prepare_inputs)
    if colorInput == nil then
        g:refuse(rg.refusal.missingRole,
            "前向 upscale_prepare_inputs 没有 sampleRead 的链头色输入（pass7 adjoint 无法 replay 色采样）")
        return
    end

    -- 附件碰撞（同名训练附件已在图里 = 不该叠加第二份训练段）。
    for _, name in ipairs({
        rg.name.training_gt,
        rg.name.training_dloss,
        rg.name.training_loss_partial,
        rg.name.training_loss_readout,
        rg.name.training_rcas_dinput,
        rg.name.training_dparams_partial,
        rg.name.training_accum_partial,
        rg.name.training_accum_dmask_local,
        rg.name.training_accum_dluma_local,
        rg.name.training_accum_dmask,
        rg.name.training_accum_dluma,
        rg.name.training_reactivity_partial,
        rg.name.training_instability_dmask,
        rg.name.training_dparams_readout,
        rg.name.training_gt_buffer,
        rg.name.training_loss_scalar,
        rg.name.training_dparams,
    }) do
        if g:has_attachment(name) then
            g:refuse(rg.refusal.nameCollision,
                "图里已有训练附件 '" .. tostring(name) .. "'（训练段不允许叠加第二份）")
            return
        end
    end

    -- ── 13 枚图属图像附件（规格与 trainingImageAttachmentDescs() 逐字段一致）────────
    local function add_image(name, opts)
        local a = g:new_attachment(name, rg.kind.offscreen,
            opts.format or rg.format.rgba32_sfloat)
        if opts.fixed then
            a:extent(opts.fixed.w, opts.fixed.h)
        elseif opts.renderBase then
            a:extent_base(rg.extentBase.render)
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
    add_image(rg.name.training_rcas_dinput, {})
    add_image(rg.name.training_dparams_partial, {})
    add_image(rg.name.training_dparams_readout, {fixed = {w = 3, h = 1}})
    add_image(rg.name.training_accum_partial, {})
    add_image(rg.name.training_accum_dmask_local, {})
    add_image(rg.name.training_accum_dluma_local, {format = rg.format.r32_sfloat})
    add_image(rg.name.training_accum_dmask, {renderBase = true})
    add_image(rg.name.training_accum_dluma,
        {renderBase = true, format = rg.format.r32_sfloat})
    add_image(rg.name.training_reactivity_partial, {renderBase = true})
    add_image(rg.name.training_instability_dmask, {renderBase = true})

    -- ── 3 枚 buffer 附件（GT 宿主上传 resident；loss 标量/dParams 梯度图内写）─────
    local gtBuffer = g:new_attachment(rg.name.training_gt_buffer, rg.kind.buffer,
        rg.format.inherit)
    gtBuffer:resident(true)
    g:append(gtBuffer)
    local lossScalar = g:new_attachment(rg.name.training_loss_scalar, rg.kind.buffer,
        rg.format.inherit)
    g:append(lossScalar)
    local dparams = g:new_attachment(rg.name.training_dparams, rg.kind.buffer,
        rg.format.inherit)
    g:append(dparams)

    -- ── 9 条图内 compute pass（固定顺序，依次插在 tonemap 之前）────────────────────
    -- 1/9 training_gt_upload（8×8，imageExtent = training_gt）
    local upload = g:new_pass(rg.state.training_gt_upload, rg.pass.compute)
    upload:state(rg.state.training_gt_upload):workgroup(8, 8, 1)
    upload:size_from(rg.name.training_gt)
    upload:input(rg.name.training_gt_buffer, rg.usage.storageRead)
    upload:output(rg.name.training_gt, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(upload, rg.name.tonemap)

    -- 2/6 training_loss（16×16，imageExtent = training_dloss）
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

    -- 3/6 training_loss_reduce（1×1 bodyOwned，固定顺序二段归约）
    local reduce = g:new_pass(rg.state.training_loss_reduce, rg.pass.compute)
    reduce:state(rg.state.training_loss_reduce):workgroup(1, 1, 1):body_owned()
    reduce:input(rg.name.training_loss_partial, rg.usage.sampleRead)
    reduce:output(rg.name.training_loss_readout, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    reduce:output(rg.name.training_loss_scalar, rg.usage.storageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(reduce, rg.name.tonemap)

    -- 4/6 training_rcas_adjoint（16×16，imageExtent = training_rcas_dinput）
    local adjoint = g:new_pass(rg.state.training_rcas_adjoint, rg.pass.compute)
    adjoint:state(rg.state.training_rcas_adjoint):workgroup(16, 16, 1)
    adjoint:size_from(rg.name.training_rcas_dinput)
    adjoint:input(rg.name.training_dloss, rg.usage.sampleRead)
    -- 前向 rcas 输入是 ping-pong 相位别名（internal_upscaled_1/2）；静态图两相都画边，
    -- 节点体按共享相位状态选实际绑定槽（与 upscale_rcas 的相位事实一致）。
    adjoint:input(rg.name.upscale_internal_upscaled_1, rg.usage.sampleRead)
    adjoint:input(rg.name.upscale_internal_upscaled_2, rg.usage.sampleRead)
    adjoint:input(rg.name.upscale_param_buffer, rg.usage.storageRead)
    adjoint:output(rg.name.training_rcas_dinput, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    adjoint:output(rg.name.training_dparams_partial, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(adjoint, rg.name.tonemap)

    -- 5/6 training_accum_adjoint（16×16，imageExtent = training_accum_partial；pass7 replay）
    local accumAdjoint = g:new_pass(rg.state.training_accum_adjoint, rg.pass.compute)
    accumAdjoint:state(rg.state.training_accum_adjoint):workgroup(16, 16, 1)
    accumAdjoint:size_from(rg.name.training_accum_partial)
    accumAdjoint:input(rg.name.training_rcas_dinput, rg.usage.sampleRead)
    accumAdjoint:input(rg.name.upscale_dilated_reactive_masks, rg.usage.sampleRead)
    accumAdjoint:input(rg.name.upscale_dilated_motion_vectors, rg.usage.sampleRead)
    accumAdjoint:input(rg.name.upscale_farthest_depth_mip1, rg.usage.sampleRead)
    accumAdjoint:input(rg.name.upscale_intermediate_fp16x1, rg.usage.sampleRead)
    accumAdjoint:input(colorInput, rg.usage.sampleRead)
    -- 前向 pass7 读上帧 internal_upscaled 相位（Srv）；静态图两相都画边，节点体按共享
    -- 相位状态选与当前写相位相反的那一枚（K=1 history detach，不建 adjoint 边）。
    accumAdjoint:input(rg.name.upscale_internal_upscaled_1, rg.usage.sampleRead)
    accumAdjoint:input(rg.name.upscale_internal_upscaled_2, rg.usage.sampleRead)
    accumAdjoint:input(rg.name.upscale_param_buffer, rg.usage.storageRead)
    accumAdjoint:output(rg.name.training_accum_partial, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    accumAdjoint:output(rg.name.training_accum_dmask_local, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    accumAdjoint:output(rg.name.training_accum_dluma_local, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(accumAdjoint, rg.name.tonemap)

    -- 6/8 training_accum_lr_adjoint（8×8，imageExtent = training_accum_dmask；render 网格）
    local accumLr = g:new_pass(rg.state.training_accum_lr_adjoint, rg.pass.compute)
    accumLr:state(rg.state.training_accum_lr_adjoint):workgroup(8, 8, 1)
    accumLr:size_from(rg.name.training_accum_dmask)
    accumLr:input(rg.name.training_accum_dmask_local, rg.usage.sampleRead)
    accumLr:input(rg.name.training_accum_dluma_local, rg.usage.sampleRead)
    accumLr:output(rg.name.training_accum_dmask, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    accumLr:output(rg.name.training_accum_dluma, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(accumLr, rg.name.tonemap)

    -- 7/9 training_instability_adjoint（8×8，imageExtent = training_instability_dmask；
    -- pass6 adjoint：消费 training_accum_dluma 种子，确定性 gather 转置写 mask 邻接贡献）
    local instabilityAdjoint = g:new_pass(rg.state.training_instability_adjoint,
        rg.pass.compute)
    instabilityAdjoint:state(rg.state.training_instability_adjoint):workgroup(8, 8, 1)
    instabilityAdjoint:size_from(rg.name.training_instability_dmask)
    instabilityAdjoint:input(rg.name.training_accum_dluma, rg.usage.sampleRead)
    instabilityAdjoint:input(rg.name.upscale_dilated_reactive_masks, rg.usage.sampleRead)
    instabilityAdjoint:input(rg.name.upscale_dilated_motion_vectors, rg.usage.sampleRead)
    -- 前向 pass6 读 currentLuma 与 lumaHistory 的 ping-pong 相位（偶 _1 / 奇 _2）；静态图
    -- 两相都画边，节点体按共享相位状态选实际绑定槽（exposure 为 external 槽不画边；
    -- 本 pass 不消费可训练参数，不画参数缓冲边）。
    instabilityAdjoint:input(rg.name.upscale_luma_history_1, rg.usage.sampleRead)
    instabilityAdjoint:input(rg.name.upscale_luma_history_2, rg.usage.sampleRead)
    instabilityAdjoint:input(rg.name.upscale_luma_1, rg.usage.sampleRead)
    instabilityAdjoint:input(rg.name.upscale_luma_2, rg.usage.sampleRead)
    instabilityAdjoint:output(rg.name.training_instability_dmask,
        rg.usage.storageImageWrite, rg.load.load, rg.store.store)
    g:insert_before(instabilityAdjoint, rg.name.tonemap)

    -- 8/9 training_reactivity_adjoint（16×16，imageExtent = training_reactivity_partial）
    local reactivityAdjoint = g:new_pass(rg.state.training_reactivity_adjoint, rg.pass.compute)
    reactivityAdjoint:state(rg.state.training_reactivity_adjoint):workgroup(16, 16, 1)
    reactivityAdjoint:size_from(rg.name.training_reactivity_partial)
    reactivityAdjoint:input(rg.name.training_accum_dmask, rg.usage.sampleRead)
    reactivityAdjoint:input(rg.name.training_instability_dmask, rg.usage.sampleRead)
    reactivityAdjoint:input(rg.name.upscale_reconstructed_prev_nearest_depth,
        rg.usage.sampleRead)
    reactivityAdjoint:input(rg.name.upscale_dilated_motion_vectors, rg.usage.sampleRead)
    reactivityAdjoint:input(rg.name.upscale_dilated_depth, rg.usage.sampleRead)
    reactivityAdjoint:input(rg.name.upscale_shading_change, rg.usage.sampleRead)
    -- 前向 pass5 的 accumulation srv 是 ping-pong 相位别名（偶 _1 / 奇 _2）；静态图两相
    -- 都画边，节点体按共享相位状态选实际绑定槽（默认反应性遮罩为 external 槽，不画边）。
    reactivityAdjoint:input(rg.name.upscale_accumulation_1, rg.usage.sampleRead)
    reactivityAdjoint:input(rg.name.upscale_accumulation_2, rg.usage.sampleRead)
    reactivityAdjoint:input(rg.name.upscale_param_buffer, rg.usage.storageRead)
    reactivityAdjoint:output(rg.name.training_reactivity_partial, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(reactivityAdjoint, rg.name.tonemap)

    -- 9/9 training_dparams_reduce（1×1 bodyOwned，固定顺序归约三块 partial → buffer + 3×1 镜像）
    local dparamsReduce = g:new_pass(rg.state.training_dparams_reduce, rg.pass.compute)
    dparamsReduce:state(rg.state.training_dparams_reduce):workgroup(1, 1, 1):body_owned()
    dparamsReduce:input(rg.name.training_dparams_partial, rg.usage.sampleRead)
    dparamsReduce:input(rg.name.training_accum_partial, rg.usage.sampleRead)
    dparamsReduce:input(rg.name.training_reactivity_partial, rg.usage.sampleRead)
    dparamsReduce:output(rg.name.training_dparams_readout, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    dparamsReduce:output(rg.name.training_dparams, rg.usage.storageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(dparamsReduce, rg.name.tonemap)
end

return { plan = plan }
