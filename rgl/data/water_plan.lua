-- water_plan.lua —— 水面 v0 的**生产 plan**（W2b，2026-12-10）。
--
-- 由 `LuaPlanProvider` 装载，挂到 `RgGraphAssemblyContext::planProvider`；`featurePlanFunction`
-- 先用 provider，再回落静态 C++ 表。C++ `planWater` 只保留为测试 oracle，不在生产表里。
--
-- 本文件只产 `RgEditOp`，不生成 shader、不碰 Vulkan/资源；参数（水位/颜色/吸收）在
-- scene data 的 WaterParamsBlock 里，由 WaterTuning 每帧填。
--
-- v0 形状边界：只读 scene_hdr + depth，插在 tonemap 前；与 TAA/FSR/SSR/ao_apply 互斥
-- （水面尚未接后处理链）。违反 = 结构化 invalidEdit，启动期拒图。
--
-- 顶层契约：只定义函数 + return { plan = plan }（装载期零副作用）。

local function plan()
    -- v0 互斥门：这些后处理在图上时，水面读 scene_hdr 再 redirect tonemap = 静默旁路
    -- 那条后处理链。拒绝并点名，等 W4 支持后处理链头部插入。
    if plan_active_feature("aa.taa") or plan_active_feature("aa.fsr")
        or plan_active_feature("ssr") or plan_active_feature("ao_apply") then
        plan_refuse("invalidEdit",
            "water v0 与 TAA/FSR/SSR/ao_apply 互斥（水面只读 scene_hdr，尚未接后处理链）；"
            .. "先关掉该特性再开水，或等 W4 支持后处理链头部插入")
        return
    end

    -- 水面读 depth：前驱 depth 写者若 storeOp=dontCare，读到的就是未定义内容。
    -- 与 C++ planWater 的 priorDepthWriter + patchStoreOp 同形；找不到前驱就交给图编译拒绝。
    plan_patch_depth_store("tonemap")

    plan_append_attachment("water_out", "offscreen", "rgba16_sfloat", true)
    plan_insert_pass_before("water", "compute", "water", "tonemap")
    plan_add_input("water", "scene_hdr", "sampleRead")
    plan_add_input("water", "depth", "sampleRead")
    plan_add_output("water", "water_out", "storageImageWrite", "", "")
    plan_set_compute("water", 8, 8, 1, "water_out")

    local old = plan_color_input("tonemap")
    if old == nil then
        plan_refuse("missingRole", "tonemap 没有 sampleRead 的色输入（水面不知道该替谁）")
        return
    end
    if old ~= "scene_hdr" then
        plan_refuse("invalidEdit",
            "water v0 要求 tonemap 的色输入仍是 scene_hdr（当前 = '" .. old
            .. "'）；先关掉 TAA/SSR/ao_apply 再开水")
        return
    end
    plan_redirect_input("tonemap", old, "water_out", "sampleRead")
end

return { plan = plan }
