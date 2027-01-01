--!role plan render
-- upscale_train_plan.lua —— dev-only 训练图特性（`upscale.train`）的 loss + 反向段生产 plan
-- （阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c/3B-2b-2d/阶段 4 切片 2，2026-12-31 / 2027-01-01）。
--
-- 由 `LuaPlanProvider` 装载（main:graph 只在训练子系统声明且训练模式激活、且 `aa.fsr`
-- 生效时挂 `upscale.train`），挂到 `RgGraphAssemblyContext::planProvider`。本文件是
-- `upscale.train` 图形态的唯一生产 owner；C++ 静态表只留一条结构化拒绝兜底
-- （`planUpscaleTrainProviderRequired`，特性生效而 provider 未装载 = 响亮拒绝）。
--
-- 形状（与 `docs/上采样可微训练_plan.md` 阶段 3B / 阶段 4 切片 2 对齐）：
--  · 形态参数 = `loss`（`rg.param_text`；缺省 `"l2"`）：`"l2"` = 既有 9 pass / 17 附件
--    形态（逐位不变）；`"l2_temporal"` = 追加时域输入上传、temporal dloss 与切片 3a 的
--    时间维 warp 转置 adjoint 三 pass（16 pass / 25 附件，见下）。两种形态互斥（形态与已有图
--    不一致 = `orderConflict` 拒绝）；
--  · 幂等：所需 pass 全已在图里 = 空 ops；只出现一部分 = `orderConflict` 拒绝；
--  · 只追加 loss+反向段，**不复制前向 8 pass**：图里必须有 `upscale_prepare_inputs` /
--    `upscale_rcas` 与前向输出 `upscale_out`，否则 `missingRole` 拒绝；
--  · 锚点：`tonemap` 缺 = `missingAnchor`；八条 pass 依次插在 tonemap 之前（after 目录
--    申报 `aa.fsr` 保证排在整条前向 8 pass 之后）；链头色输入从图事实（前向
--    `upscale_prepare_inputs` 的色输入边）解析，缺 = `missingRole` 结构化拒绝；
--  · 顺序 = forward → loss → reverse：
--      （l2 形态）`training_gt_upload` → `training_loss` → `training_loss_reduce`
--      → `training_rcas_adjoint` → `training_accum_adjoint` → `training_accum_lr_adjoint`
--      → `training_instability_adjoint` → `training_reactivity_adjoint`
--      → `training_dparams_reduce`；帧末追加 `training_prev_out_commit`（仅 temporal）。
--      （l2_temporal 形态）在 `training_gt_upload` 之后追加 `training_prev_gt_upload` /
--      `training_velocity_upload`；`training_loss` 读 prev-out / prev-gt / velocity，写
--      `training_loss_partial` + `training_temporal_diff`（不写 dloss）；`training_loss_reduce`
--      之后插 `training_temporal_dloss`（读 temporal_diff + readout.w=N_valid，写 dloss）；
--      切片 3a 追加 `training_temporal_prev_out_clear` → `training_temporal_prev_out_adjoint`
--      → `training_temporal_prev_out_finalize`（时间维 warp 转置 deterministically 反投，
--      写 `training_prev_out_dgrad` + 定点累加缓冲 `training_prev_out_dgrad_accum`；只产
--      K>1 TBPTT 历史 seed，K=1 无消费者）；其后与 l2 形态相同的反向段；帧末
--      `training_prev_out_commit` blit 把当前 `upscale_out` 拷进 history `training_prev_out`
--      供下一帧用。
--  · 附件 = 基础 14 枚图属 image + 3 枚 buffer（l2）/ 追加 5 枚 image + 3 枚 buffer
--    （l2_temporal，末尾追加不移动既有槽号）；规格与 `trainingImageAttachmentDescs()` 一致；
--  · K=1 prev-out detach：`training_prev_out` 只被 `training_loss` 读、只被帧末 commit
--    写，**没有任何训练 adjoint 边**（图事实由 `tests/test_training_graph.cppm` 反锚钉住）；
--    `training_prev_out_dgrad` 同样无 K=1 消费者、不进 dParams。
--
-- 本文件只产 `RgEditOp`，不碰 Vulkan/资源生命周期/命令/barrier；GT/prev GT/velocity 上传与
-- 逐帧 dispatch 在 `training_pass` 节点体，hostWrite→computeRead 的 upload buffer barrier 由图
-- 计划发（`planTrainingGtBufferBarrier`，锚点 = 各 upload pass）。`training_dparams` 由
-- `training_dparams_reduce` 写、图内无读者（宿主/夹具读 3×1 镜像），不需要图发 buffer barrier。
--
-- loss 口径与梯度单源见 `kdx/shaders/training_loss.comp.slang`（l2）与
-- `kdx/shaders/training_loss_temporal.comp.slang` + `training_temporal_dloss.comp.slang`
-- （l2_temporal）头注释。rcas adjoint 数学/固定梯度代理见
-- `kdx/shaders/training_rcas_adjoint.comp.slang` 头注释。

-- 参考臂：手写 training_rcas_adjoint pass（默认路径逐位不变；`rcas_recipe=true` 时改由
-- `g:materialize_recipe_adjoint(rg.recipe.rcas)` 从 MathRecipe 单源生成同一 pass）。
local function emitRcasAdjointHandwritten(g)
    -- 4/9 training_rcas_adjoint（16×16，imageExtent = training_rcas_dinput）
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

end

local function plan()
    local g = graph_new()

    -- 形态参数（builtinIntent 种入；缺省 = l2 既有形态）。
    local lossMode = g:param_text("loss") or "l2"
    local temporal = lossMode == "l2_temporal"
    -- 阶段 3 P3 双轨开关：rcas adjoint 段由 MathRecipe materializer 生成（缺省 false =
    -- 手写参考臂逐位不变；需同步 nodeParams schema）。
    local rcasRecipe = g:param_bool("rcas_recipe") or false

    -- 幂等/部分落图：名字是判据（重编译/trial 同一份 desc 可能跑两次）。
    local basePasses = {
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
    local temporalPasses = {
        rg.state.training_prev_gt_upload,
        rg.state.training_velocity_upload,
        rg.state.training_temporal_dloss,
        rg.state.training_temporal_prev_out_clear,
        rg.state.training_temporal_prev_out_adjoint,
        rg.state.training_temporal_prev_out_finalize,
        rg.name.training_prev_out_commit,
    }
    local presentBase = 0
    for _, state in ipairs(basePasses) do
        if g:has_pass(state) then presentBase = presentBase + 1 end
    end
    local presentTemporal = 0
    for _, state in ipairs(temporalPasses) do
        if g:has_pass(state) then presentTemporal = presentTemporal + 1 end
    end
    if presentBase == #basePasses then
        if temporal then
            if presentTemporal == #temporalPasses then
                return
            end
            g:refuse(rg.refusal.orderConflict,
                "训练段基础 9 pass 已落图但时域段不完整（形态与 loss='l2_temporal' 不一致/半态）")
            return
        end
        if presentTemporal == 0 then
            return
        end
        g:refuse(rg.refusal.orderConflict,
            "训练段已有 l2_temporal 时域 pass（loss='l2' 形态不能叠加/降级到既有图）")
        return
    end
    if presentBase > 0 or presentTemporal > 0 then
        g:refuse(rg.refusal.orderConflict,
            "训练 loss/反向段图里只有部分 pass（基础 9 条必须同批落图），不能叠加第二份")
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
        rg.name.training_prev_out,
        rg.name.training_prev_gt,
        rg.name.training_velocity,
        rg.name.training_temporal_diff,
        rg.name.training_prev_out_dgrad,
        rg.name.training_prev_gt_buffer,
        rg.name.training_velocity_buffer,
        rg.name.training_prev_out_dgrad_accum,
    }) do
        if g:has_attachment(name) then
            g:refuse(rg.refusal.nameCollision,
                "图里已有训练附件 '" .. tostring(name) .. "'（训练段不允许叠加第二份）")
            return
        end
    end

    -- ── 基础 14 枚图属图像附件（规格与 trainingImageAttachmentDescs(false) 逐字段一致）──
    local function add_image(name, opts)
        local a = g:new_attachment(name, rg.kind.offscreen)
            :image_format(opts.format or rg.image_format.rgba32_sfloat)
        if opts.fixed then
            a:extent(opts.fixed.w, opts.fixed.h)
        elseif opts.renderBase then
            a:extent_base(rg.extentBase.render)
        else
            a:extent_base(rg.extentBase.swapchain)
        end
        if opts.history then a:history(true) end
        if opts.storage ~= false then a:storage_image(true) end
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
    add_image(rg.name.training_accum_dluma_local, {format = rg.image_format.r32_sfloat})
    add_image(rg.name.training_accum_dmask, {renderBase = true})
    add_image(rg.name.training_accum_dluma,
        {renderBase = true, format = rg.image_format.r32_sfloat})
    add_image(rg.name.training_reactivity_partial, {renderBase = true})
    add_image(rg.name.training_instability_dmask, {renderBase = true})
    if temporal then
        -- 末尾追加 index 14..17（不移动既有 0..13 槽号）。
        add_image(rg.name.training_prev_out,
            {format = rg.image_format.rgba16_sfloat, history = true, storage = false})
        add_image(rg.name.training_prev_gt, {})
        add_image(rg.name.training_velocity, {renderBase = true})
        add_image(rg.name.training_temporal_diff, {})
    end

    -- ── 基础 3 枚 buffer 附件（GT 宿主上传 resident；loss 标量/dParams 梯度图内写）─────
    local gtBuffer = g:new_attachment(rg.name.training_gt_buffer, rg.kind.buffer)
    gtBuffer:resident(true)
    g:append(gtBuffer)
    local lossScalar = g:new_attachment(rg.name.training_loss_scalar, rg.kind.buffer)
    g:append(lossScalar)
    local dparams = g:new_attachment(rg.name.training_dparams, rg.kind.buffer)
    g:append(dparams)
    if temporal then
        local prevGtBuffer = g:new_attachment(rg.name.training_prev_gt_buffer,
            rg.kind.buffer)
        prevGtBuffer:resident(true)
        g:append(prevGtBuffer)
        local velocityBuffer = g:new_attachment(rg.name.training_velocity_buffer,
            rg.kind.buffer)
        velocityBuffer:resident(true)
        g:append(velocityBuffer)
        -- 阶段 4 切片 3a：切片 3a 的新增附件追加在**整个附件列表末尾**（index 23/24），
        -- 保持既有 l2_temporal 槽号 0..22 不动。dgrad = K>1 历史 seed 输出图像；
        -- accum = 确定性整数定点累加缓冲（GPU-only，非 resident）。
        add_image(rg.name.training_prev_out_dgrad, {})
        local dgradAccum = g:new_attachment(rg.name.training_prev_out_dgrad_accum,
            rg.kind.buffer)
        g:append(dgradAccum)
    end

    -- ── 图内 compute pass（固定顺序，依次插在 tonemap 之前）────────────────────────
    -- 1/9 training_gt_upload（8×8，imageExtent = training_gt）
    local upload = g:new_pass(rg.state.training_gt_upload, rg.pass.compute)
    upload:state(rg.state.training_gt_upload):workgroup(8, 8, 1)
    upload:size_from(rg.name.training_gt)
    upload:input(rg.name.training_gt_buffer, rg.usage.storageRead)
    upload:output(rg.name.training_gt, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(upload, rg.name.tonemap)

    if temporal then
        -- 追加时域输入上传（prev GT 同 training_gt 上传路径形态；velocity 为 render 网格）。
        local prevGtUpload = g:new_pass(rg.state.training_prev_gt_upload, rg.pass.compute)
        prevGtUpload:state(rg.state.training_prev_gt_upload):workgroup(8, 8, 1)
        prevGtUpload:size_from(rg.name.training_prev_gt)
        prevGtUpload:input(rg.name.training_prev_gt_buffer, rg.usage.storageRead)
        prevGtUpload:output(rg.name.training_prev_gt, rg.usage.storageImageWrite,
            rg.load.load, rg.store.store)
        g:insert_before(prevGtUpload, rg.name.tonemap)

        local velocityUpload = g:new_pass(rg.state.training_velocity_upload, rg.pass.compute)
        velocityUpload:state(rg.state.training_velocity_upload):workgroup(8, 8, 1)
        velocityUpload:size_from(rg.name.training_velocity)
        velocityUpload:input(rg.name.training_velocity_buffer, rg.usage.storageRead)
        velocityUpload:output(rg.name.training_velocity, rg.usage.storageImageWrite,
            rg.load.load, rg.store.store)
        g:insert_before(velocityUpload, rg.name.tonemap)
    end

    -- 2/9 training_loss（16×16）
    local loss = g:new_pass(rg.state.training_loss, rg.pass.compute)
    loss:state(rg.state.training_loss):workgroup(16, 16, 1)
    if temporal then
        -- imageExtent = training_loss_partial（输出分辨率）；dloss 由 training_temporal_dloss 写。
        loss:size_from(rg.name.training_loss_partial)
        loss:input(rg.name.upscale_out, rg.usage.sampleRead)
        loss:input(rg.name.training_gt, rg.usage.sampleRead)
        loss:input(rg.name.training_prev_out, rg.usage.sampleRead)
        loss:input(rg.name.training_prev_gt, rg.usage.sampleRead)
        loss:input(rg.name.training_velocity, rg.usage.sampleRead)
        loss:output(rg.name.training_loss_partial, rg.usage.storageImageWrite,
            rg.load.load, rg.store.store)
        loss:output(rg.name.training_temporal_diff, rg.usage.storageImageWrite,
            rg.load.load, rg.store.store)
    else
        loss:size_from(rg.name.training_dloss)
        loss:input(rg.name.upscale_out, rg.usage.sampleRead)
        loss:input(rg.name.training_gt, rg.usage.sampleRead)
        loss:output(rg.name.training_dloss, rg.usage.storageImageWrite,
            rg.load.load, rg.store.store)
        loss:output(rg.name.training_loss_partial, rg.usage.storageImageWrite,
            rg.load.load, rg.store.store)
    end
    g:insert_before(loss, rg.name.tonemap)

    -- 3/9 training_loss_reduce（1×1 bodyOwned，固定顺序二段归约）
    local reduce = g:new_pass(rg.state.training_loss_reduce, rg.pass.compute)
    reduce:state(rg.state.training_loss_reduce):workgroup(1, 1, 1):body_owned()
    reduce:input(rg.name.training_loss_partial, rg.usage.sampleRead)
    reduce:output(rg.name.training_loss_readout, rg.usage.storageImageWrite,
        rg.load.load, rg.store.store)
    reduce:output(rg.name.training_loss_scalar, rg.usage.storageWrite,
        rg.load.load, rg.store.store)
    g:insert_before(reduce, rg.name.tonemap)

    if temporal then
        -- 阶段 4 切片 2：时域梯度 dL/dout = 空间梯度 + λ_T·sign(Δp−Δg)/(3·N_valid)。
        -- 读 temporal_diff（loss 逐像素写）与 readout.w = N_valid；不重采样 velocity。
        local tdloss = g:new_pass(rg.state.training_temporal_dloss, rg.pass.compute)
        tdloss:state(rg.state.training_temporal_dloss):workgroup(16, 16, 1)
        tdloss:size_from(rg.name.training_dloss)
        tdloss:input(rg.name.upscale_out, rg.usage.sampleRead)
        tdloss:input(rg.name.training_gt, rg.usage.sampleRead)
        tdloss:input(rg.name.training_temporal_diff, rg.usage.sampleRead)
        tdloss:input(rg.name.training_loss_readout, rg.usage.sampleRead)
        tdloss:output(rg.name.training_dloss, rg.usage.storageImageWrite,
            rg.load.load, rg.store.store)
        g:insert_before(tdloss, rg.name.tonemap)

        -- 阶段 4 切片 3a：时间维 warp 转置 adjoint 三 pass（确定性整数定点原子 scatter；
        -- 只产 K>1 TBPTT prev-out 历史 seed，K=1 下 dgrad 无消费者、不进 dParams）。
        -- 1) clear：bodyOwned 16×16 清零定点累加缓冲（每帧全量覆写，无跨帧状态）。
        local pClear = g:new_pass(rg.state.training_temporal_prev_out_clear,
            rg.pass.compute)
        pClear:state(rg.state.training_temporal_prev_out_clear):workgroup(16, 16, 1)
            :body_owned()
        pClear:output(rg.name.training_prev_out_dgrad_accum, rg.usage.storageWrite,
            rg.load.load, rg.store.store)
        g:insert_before(pClear, rg.name.tonemap)

        -- 2) adjoint scatter：有效 q 的归一化 sign(diff)·w 按前向 2×2 tap 反投（无浮点原子）。
        local pAdjoint = g:new_pass(rg.state.training_temporal_prev_out_adjoint,
            rg.pass.compute)
        pAdjoint:state(rg.state.training_temporal_prev_out_adjoint):workgroup(16, 16, 1)
            :body_owned()
        pAdjoint:input(rg.name.training_temporal_diff, rg.usage.sampleRead)
        pAdjoint:input(rg.name.training_velocity, rg.usage.sampleRead)
        pAdjoint:input(rg.name.training_loss_readout, rg.usage.sampleRead)
        pAdjoint:output(rg.name.training_prev_out_dgrad_accum, rg.usage.storageWrite,
            rg.load.load, rg.store.store)
        g:insert_before(pAdjoint, rg.name.tonemap)

        -- 3) finalize：读定点累加单元 → 写 dL_temporal/d prev_out（−λ/(3·2^30·B)）。
        local pFinalize = g:new_pass(rg.state.training_temporal_prev_out_finalize,
            rg.pass.compute)
        pFinalize:state(rg.state.training_temporal_prev_out_finalize):workgroup(16, 16, 1)
        pFinalize:size_from(rg.name.training_prev_out_dgrad)
        pFinalize:input(rg.name.training_prev_out_dgrad_accum, rg.usage.storageRead)
        pFinalize:input(rg.name.training_loss_readout, rg.usage.sampleRead)
        pFinalize:output(rg.name.training_prev_out_dgrad, rg.usage.storageImageWrite,
            rg.load.load, rg.store.store)
        g:insert_before(pFinalize, rg.name.tonemap)
    end

    -- 4/9 training_rcas_adjoint：默认手写参考臂；rcas_recipe=true 走 MathRecipe
    -- materializer 生成同一 pass（同名/同边/同附件/图哈希逐位一致，双轨见测试）。
    if rcasRecipe then
        g:materialize_recipe_adjoint(rg.recipe.rcas)
    else
        emitRcasAdjointHandwritten(g)
    end

    -- 5/9 training_accum_adjoint（16×16，imageExtent = training_accum_partial；pass7 replay）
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

    -- 6/9 training_accum_lr_adjoint（8×8，imageExtent = training_accum_dmask；render 网格）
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

    if temporal then
        -- 帧末 commit：当前 upscale_out 拷进 history training_prev_out（供下一帧时域项）。
        local commit = g:new_pass(rg.name.training_prev_out_commit, rg.pass.blit)
        commit:input_ops(rg.name.upscale_out, rg.usage.transferRead,
            rg.load.clear, rg.store.store)
        commit:output(rg.name.training_prev_out, rg.usage.transferWrite,
            rg.load.clear, rg.store.store)
        g:append_pass(commit)
    end
end

return { plan = plan }
