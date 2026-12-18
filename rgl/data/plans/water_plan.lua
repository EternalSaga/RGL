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
-- 名字不手打：`rg.name.*` / `rg.state.*` / `rg.format.*` 是宿主从 C++ 单一来源
-- （k*Name 常量 / pass 词表 / 格式词表）生成的常量表；枚举走 `rg.kind/pass/usage/...`。
-- 裸字符串字面量会被 `just lua-graph-api-check` 的数据档 lint 拒绝。
--
-- v0 形状边界：只读 scene_hdr + depth，插在 tonemap 前；与 TAA/FSR/SSR/ao_apply 互斥
-- （水面尚未接后处理链）。违反 = 结构化 invalidEdit，启动期拒图。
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

    -- v0 互斥门：这些后处理在图上时，水面读 scene_hdr 再 redirect tonemap = 静默旁路
    -- 那条后处理链。拒绝并点名，等 W4 支持后处理链头部插入。
    -- 特性 id 来自特性目录（C++ 侧固定词表，生成成 rg.feature 常量）。
    if g:active_feature(rg.feature.aa_taa) or g:active_feature(rg.feature.aa_fsr)
        or g:active_feature(rg.feature.ssr) or g:active_feature(rg.feature.ao_apply) then
        g:refuse(rg.refusal.invalidEdit,
            "water v0 与 TAA/FSR/SSR/ao_apply 互斥（水面只读 scene_hdr，尚未接后处理链）；"
            .. "先关掉该特性再开水，或等 W4 支持后处理链头部插入")
        return
    end

    -- 水面读 depth：前驱 depth 写者若 storeOp=dontCare，读到的就是未定义内容。
    -- 找不到前驱就交给图编译拒绝。
    g:patch_depth_store(rg.name.tonemap)

    local att = g:new_attachment(rg.name.water_out, rg.kind.offscreen, rg.format.rgba16_sfloat)
    att:storage_image(true)
    g:append(att)

    local pass = g:new_pass(rg.name.water, rg.pass.compute)
    pass:state(rg.state.water):workgroup(8, 8, 1):size_from(rg.name.water_out)
    pass:input(rg.name.scene_hdr, rg.usage.sampleRead)
    pass:input(rg.name.depth, rg.usage.sampleRead)
    pass:output(rg.name.water_out, rg.usage.storageImageWrite, rg.load.clear, rg.store.store)
    g:insert_before(pass, rg.name.tonemap)

    local old = g:color_input(rg.name.tonemap)
    if old == nil then
        g:refuse(rg.refusal.missingRole, "tonemap 没有 sampleRead 的色输入（水面不知道该替谁）")
        return
    end
    if old ~= rg.name.scene_hdr then
        g:refuse(rg.refusal.invalidEdit,
            "water v0 要求 tonemap 的色输入仍是 scene_hdr（当前 = '" .. old
            .. "'）；先关掉 TAA/SSR/ao_apply 再开水")
        return
    end
    g:redirect_input(rg.name.tonemap, old, rg.name.water_out, rg.usage.sampleRead)
end

return { plan = plan }
