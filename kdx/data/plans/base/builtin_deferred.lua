--!role plan base
-- builtin_deferred.lua —— 引擎内置 deferred 基础图的生产 owner（`plan base`，唯一生产图源）。
--
-- 由 `LuaBasePlanProvider`（选路 key = `builtin_deferred`）装载，`assembleGraph` 每次从**空图**
-- 调本 plan 重新求值（不缓存求值结果），经 `applyFeaturePlan` 落图后走同一条
-- compileFeatures → compileRenderGraph 通路。`deferredRenderGraphDesc()` 只保留为测试 oracle，
-- 生产装载/装配不回落 C++ 图；本文件缺失/加载失败/求值拒绝 = 结构化拒绝。
--
-- 形状（与 C++ oracle 逐字段等价，clear 值也必须显式写）：
--   · attachments：swapchain / depth / scene_hdr / ao / 5 张 G-buffer（顺序 = G-buffer 契约表）；
--     若 plan input 带 shadow 参数（assembly 从 scene_data / render_graph 单一来源注入），
--     末尾追加 `shadow_map`（depthOffscreen、独立分辨率、格式/名字来自参数）；
--   · passes：shadow 级联（在 shadow 参数存在时，图首 N 条；名称=段名、分块 viewport 来自参数）
--     → geometry（opaque 段，G-buffer 清黑）→ ao（采 depth 写 ao，清黑）→ light（采 G-buffer/ao/
--     shadow 写 scene_hdr）→ transparent（load scene_hdr + depth、采 ao/shadow）→ tonemap（采
--     scene_hdr/ao 上屏 swapchain）。
--   · 无条件 shadow 段：阴影图与光照读边随 base 图一起求值；光照片条目无条件挂阴影描述槽，
--     可开关的是渲染侧投影体清单（shadow.lua mode），不是图构造。
--   · 图层选择（preset / stylized）与 `backprop` 都不在本文件硬编码；backprop 由脚本经
--     `g:backprop()` 读取（本 base plan 不消费它，推断/训练共用的前向拓扑不变）。
--
-- 本文件只产 `RgEditOp`，不碰 Vulkan/资源生命周期/命令/barrier；顶层契约：只定义函数 +
-- return { plan = plan }（装载期零副作用）。名字/格式/枚举走 `rg.*` 单一来源常量表。

local function plan()
    local g = graph_new()

    -- ── shadow plan input（assembly 注入；缺省 = 无 shadow，供 S3 无 shadow 等价对拍）──
    local shadow = nil
    local shadowCascades = g:param_number("shadow.cascades")
    if shadowCascades and shadowCascades > 0 then
        local mapSize = g:param_number("shadow.mapSize")
        local columns = g:param_number("shadow.columns")
        local tileSize = g:param_number("shadow.tileSize")
        local format = g:param_text("shadow.format")
        local attName = g:param_text("shadow.attachment")
        local passName = g:param_text("shadow.pass")
        if not (mapSize and columns and tileSize and format and attName and passName) then
            g:refuse(rg.refusal.invalidEdit,
                "builtin_deferred: shadow plan input 不完整（cascades 与 mapSize/columns/"
                .. "tileSize/format/attachment/pass 必须成组提供）")
            return
        end
        shadow = {
            cascades = shadowCascades,
            mapSize = mapSize,
            columns = columns,
            tileSize = tileSize,
            format = format,
            attName = attName,
            passName = passName,
            stateName = rg.state.shadow,
        }
    end

    -- ── attachments（顺序 = deferredRenderGraphDesc：4 固定 + 5 G-buffer；shadow 末尾追加）──
    local function att(name, kind, format)
        local a = g:new_attachment(name, kind)
        if format then a:image_format(format) end
        g:append(a)
    end
    att(rg.name.swapchain, rg.kind.swapchain)
    att(rg.name.depth, rg.kind.depth)
    att(rg.name.scene_hdr, rg.kind.offscreen, rg.image_format.rgba16_sfloat)
    att(rg.name.ao, rg.kind.offscreen, rg.image_format.r8_unorm)
    att(rg.name.gbuffer_albedo, rg.kind.offscreen, rg.image_format.rgba8_srgb)
    att(rg.name.gbuffer_normal, rg.kind.offscreen, rg.image_format.rg16_snorm)
    att(rg.name.gbuffer_position, rg.kind.offscreen, rg.image_format.rgba32_sfloat)
    att(rg.name.gbuffer_metalrough, rg.kind.offscreen, rg.image_format.rgba8_unorm)
    att(rg.name.gbuffer_emissive, rg.kind.offscreen, rg.image_format.rgba16_sfloat)
    if shadow then
        local depthFormat = rg.depth_format[shadow.format]
        if not depthFormat then
            g:refuse(rg.refusal.invalidEdit,
                "builtin_deferred: shadow.format '" .. tostring(shadow.format)
                .. "' 不是 DepthFormat 词表值")
            return
        end
        local a = g:new_attachment(shadow.attName, rg.kind.depthOffscreen)
            :depth_format(depthFormat)
        a:extent(shadow.mapSize, shadow.mapSize)
        g:append(a)
    end

    -- ── shadow 级联 pass（图首；每级分块 viewport，loadOp=clear 只清本块）────────────
    if shadow then
        for c = 0, shadow.cascades - 1 do
            local suffix = c == 0 and "" or tostring(c)
            local pass = g:new_pass(shadow.passName .. suffix, rg.pass.drawMesh)
            pass:state(shadow.stateName):draw_source(shadow.passName .. suffix)
            local col = c % shadow.columns
            local row = (c - col) / shadow.columns
            pass:viewport(col * shadow.tileSize, row * shadow.tileSize, shadow.tileSize,
                shadow.tileSize)
            pass:output(shadow.attName, rg.usage.depthWrite, rg.load.clear, rg.store.store)
            g:append_pass(pass)
        end
    end

    -- ── geometry（opaque 段；G-buffer 清黑，depth 清 1.0）────────────────────────────
    local geometry = g:new_pass(rg.name.geometry, rg.pass.drawMesh)
    geometry:state(rg.state.opaque):draw_source(rg.draw.opaque)
    local gbuffers = {
        rg.name.gbuffer_albedo,
        rg.name.gbuffer_normal,
        rg.name.gbuffer_position,
        rg.name.gbuffer_metalrough,
        rg.name.gbuffer_emissive,
    }
    for _, gb in ipairs(gbuffers) do
        geometry:output(gb, rg.usage.colorWrite, rg.load.clear, rg.store.store)
        geometry:clear_color(gb, 0.0, 0.0, 0.0, 0.0)
    end
    geometry:output(rg.name.depth, rg.usage.depthWrite, rg.load.clear, rg.store.store)
    geometry:clear_depth(rg.name.depth, 1.0)
    if shadow then geometry:input(shadow.attName, rg.usage.sampleRead) end
    g:append_pass(geometry)

    -- ── ao（采 depth 写 ao，清黑）─────────────────────────────────────────────────
    local ao = g:new_pass(rg.name.ao, rg.pass.drawLight)
    ao:state(rg.state.ao)
    ao:output(rg.name.ao, rg.usage.colorWrite, rg.load.clear, rg.store.store)
    ao:clear_color(rg.name.ao, 0.0, 0.0, 0.0, 0.0)
    ao:input(rg.name.depth, rg.usage.sampleRead)
    g:append_pass(ao)

    -- ── light（采 G-buffer + ao + shadow 写 scene_hdr）──────────────────────────────
    local light = g:new_pass(rg.name.light, rg.pass.drawLight)
    light:state(rg.state.light)
    for _, gb in ipairs(gbuffers) do
        light:input(gb, rg.usage.sampleRead)
    end
    light:input(rg.name.ao, rg.usage.sampleRead)
    if shadow then light:input(shadow.attName, rg.usage.sampleRead) end
    light:output(rg.name.scene_hdr, rg.usage.colorWrite, rg.load.clear, rg.store.store)
    g:append_pass(light)

    -- ── transparent（load scene_hdr + depth 借道；采 ao + shadow）────────────────────
    local transparent = g:new_pass(rg.name.transparent, rg.pass.drawMesh)
    transparent:state(rg.state.transparent):draw_source(rg.draw.transparent)
    transparent:output(rg.name.scene_hdr, rg.usage.colorWrite, rg.load.load, rg.store.store)
    transparent:output(rg.name.depth, rg.usage.depthWrite, rg.load.load, rg.store.store)
    transparent:input(rg.name.ao, rg.usage.sampleRead)
    if shadow then transparent:input(shadow.attName, rg.usage.sampleRead) end
    g:append_pass(transparent)

    -- ── tonemap（采 scene_hdr + ao 上屏 swapchain）─────────────────────────────────
    local tonemap = g:new_pass(rg.name.tonemap, rg.pass.drawLight)
    tonemap:state(rg.state.tonemap)
    tonemap:output(rg.name.swapchain, rg.usage.colorWrite, rg.load.clear, rg.store.store)
    tonemap:input(rg.name.scene_hdr, rg.usage.sampleRead)
    tonemap:input(rg.name.ao, rg.usage.sampleRead)
    g:append_pass(tonemap)
end

return { plan = plan }
