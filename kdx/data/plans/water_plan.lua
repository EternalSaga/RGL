--!role plan render
-- water_plan.lua —— 水面 v0 的**生产 plan**（W2b，2026-12-10）。
--
-- 由 `LuaPlanProvider` 装载，挂到 `RgGraphAssemblyContext::planProvider`；`featurePlanFunction`
-- 先用 provider，再回落静态 C++ 表。C++ `planWater` 只保留为测试 oracle，不在生产表里。
--
-- 本文件只产 `RgEditOp`，不生成 shader、不碰 Vulkan/资源；参数（水位/颜色/吸收）在
-- scene data 的 WaterParamsBlock 里，由 WaterTuning 每帧填。
--
-- API = 对象模型：`graph_new()` 给 `Borrowed<GraphPlan>`；`g:new_pass` / `g:new_attachment`
-- 给 `Borrowed<PassBuilder>` / `Borrowed<AttachmentBuilder>`；setter 可链式调用。
-- 名字不手打：`rg.name.*` / `rg.state.*` / `rg.image_format.*` 是宿主从 C++ 单一来源
-- （k*Name 常量 / pass 词表 / 格式词表）生成的常量表；枚举走 `rg.kind/pass/usage/...`。
-- 裸字符串字面量会被 `just lua-graph-api-check` 的数据档 lint 拒绝。
--
-- 链尾接线（P1-E1）：水面读 tonemap 的**当前**色输入（scene_hdr / ssr_applied / taa_out /
-- ao_applied，按后处理链解析），插在 tonemap 之前并把它 redirect 到 water_out。次序不在本
-- 文件判：目录 `water.after = {aa.taa, aa.fsr, ssr, ao_apply}` + `checkAdoptionOrder` 保证
-- 水面落在它们之后。真正改不了的边界仍是「相机在水下 / 折射 / 反射」等 E2/E3 算法项。
--
-- 顶层契约：只定义函数 + return { plan = plan }（装载期零副作用）。

local function plan()
    local g = graph_new()

    -- 幂等：water_out 已落过 = 空 ops（与 C++ planWater 同形）。重编译 / 编辑器 trial
    -- 可能在同一张已经应用过的图上再跑一次；不先判会让下面读到自己改过的 tonemap 输入。
    if g:has_attachment(rg.name.water_out) then
        return
    end

    -- W3：参数来自图状态（builtinIntent 从 RuntimeConfig 种入，schema = water 节点）。
    -- 缺参数 = 宿主没接参数面（单测 / 旧调用点）：此时不判，保持与 C++ oracle 同形。
    -- 两条都是「shader 会静默吞掉你的值」的配置，宁可在图解析期点名。
    local foamDepth = g:param_number("foamDepth")
    local foamStrength = g:param_number("foamStrength")
    if foamDepth and foamStrength and foamStrength > 0 and foamDepth <= 0 then
        g:refuse(rg.refusal.invalidEdit,
            "水面参数 foamStrength > 0 但 foamDepth <= 0：shader 会静默不出泡沫；"
            .. "改 foamDepth 或关掉 foamStrength")
        return
    end
    local absorptionDistance = g:param_number("absorptionDistance")
    if absorptionDistance and absorptionDistance <= 0 then
        g:refuse(rg.refusal.invalidEdit,
            "水面参数 absorptionDistance <= 0 会被 shader 静默 clamp 到 1e-4；请给正值")
        return
    end

    -- 形状锚点：缺 tonemap / depth / 色输入 = 结构化拒绝（与 C++ oracle 同三档）。
    if not g:has_pass(rg.name.tonemap) then
        g:refuse(rg.refusal.missingAnchor,
            "图里没有 tonemap pass（水面要插在它之前、并 redirect 它的色输入）")
        return
    end
    if not g:has_attachment(rg.name.depth) then
        g:refuse(rg.refusal.missingRole, "图里没有 depth 附件（水面要从 depth 还原世界坐标）")
        return
    end
    -- 色输入 = tonemap 当前色输入（链头产物）。读它而不是固定 scene_hdr：
    -- 固定读 + redirect 会在 TAA/SSR/ao_apply 生效时静默旁路那条链。
    local old = g:color_input(rg.name.tonemap)
    if old == nil then
        g:refuse(rg.refusal.missingRole, "tonemap 没有 sampleRead 的色输入（水面不知道该替谁）")
        return
    end

    -- 水面读 depth：前驱 depth 写者若 storeOp=dontCare，读到的就是未定义内容。
    -- 找不到前驱就交给图编译拒绝。
    g:patch_depth_store(rg.name.tonemap)

    local att = g:new_attachment(rg.name.water_out, rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
    att:storage_image(true)
    g:append(att)
    local hist = g:new_attachment(rg.name.water_hist, rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
    hist:history(true)
    g:append(hist)

    local pass = g:new_pass(rg.name.water, rg.pass.compute)
    pass:state(rg.state.water):workgroup(8, 8, 1):size_from(rg.name.water_out)
    pass:input(old, rg.usage.sampleRead)
    pass:input(rg.name.depth, rg.usage.sampleRead)
    pass:input(rg.name.water_hist, rg.usage.sampleRead)
    pass:output(rg.name.water_out, rg.usage.storageImageWrite, rg.load.clear, rg.store.store)
    g:insert_before(pass, rg.name.tonemap)

    g:redirect_input(rg.name.tonemap, old, rg.name.water_out, rg.usage.sampleRead)

    local commit = g:new_pass(rg.name.water_commit, rg.pass.blit)
    commit:input_ops(rg.name.water_out, rg.usage.transferRead, rg.load.clear, rg.store.store)
    commit:output(rg.name.water_hist, rg.usage.transferWrite, rg.load.clear, rg.store.store)
    g:append_pass(commit)
end

return { plan = plan }
