--!role meta stub
-- 由 tools/ffi/apigen.py 生成；**不要手改**。
-- 来源：../../tools/lua_graph_plan_api.hpp
-- 重新生成：python3 tools/ffi/apigen.py bind --header ../../tools/lua_graph_plan_api.hpp --stub-out <file>
-- 这是 `---@meta` stub（编辑器补全 / 人读；引擎不加载它）。

---@meta

---@class AttachmentBuilder
--- 独立固定分辨率（仅 offscreen；{0,0} = 跟随）。
---@param width number
---@param height number
---@return AttachmentBuilder
function AttachmentBuilder:extent(width, height) end

--- 跟随的基准 extent（render = 渲染网格；swapchain = 上屏 extent）。
---@param base RgAttachmentExtentBase
---@return AttachmentBuilder
function AttachmentBuilder:extent_base(base) end

--- 跟随窗口的缩放档（0 = 关闭；仅 offscreen）。
---@param scale number
---@return AttachmentBuilder
function AttachmentBuilder:extent_scale(scale) end

--- 跨帧历史附件（TAA 类）。
---@param on boolean
---@return AttachmentBuilder
function AttachmentBuilder:history(on) end

--- 图属 RT 的 mip 层数（≥1）。
---@param levels number
---@return AttachmentBuilder
function AttachmentBuilder:mip_levels(levels) end

--- 预规划占位附件（reserved）。
---@param on boolean
---@return AttachmentBuilder
function AttachmentBuilder:reserved(on) end

--- 常驻附件（AS / buffer 这类不由特性 plan 拥有的资源）。
---@param on boolean
---@return AttachmentBuilder
function AttachmentBuilder:resident(on) end

--- storageImage=true（compute 输出必须置真；仅 offscreen）。
---@param on boolean
---@return AttachmentBuilder
function AttachmentBuilder:storage_image(on) end

--- 多 mip storage 附件规格：usage = STORAGE|SAMPLED（transfer_dst=true 再加 TRANSFER_DST），
--- 描述符链 = 每 mip STORAGE_IMAGE(General) + 末项全 mip SAMPLED_IMAGE(SRO)；mip 数取 mip_levels。
---@param transfer_dst boolean
---@return AttachmentBuilder
function AttachmentBuilder:storage_mip_chain(transfer_dst) end

---@class GraphPlan
--- activeFeatures 里有没有该 id（v0 互斥门在 Lua 侧判；id 词表 = 特性目录）。
---@param feature string
---@return boolean
function GraphPlan:active_feature(feature) end

--- 把附件追加到图末（消费 builder）。
---@param attachment AttachmentBuilder
function GraphPlan:append(attachment) end

--- 给 targetPass 追加一条输入边。
---@param targetPass string
---@param attachment string
---@param usage RgUsage
function GraphPlan:append_input(targetPass, attachment, usage) end

--- 把 pass 追加到图末（消费 builder）。
---@param pass PassBuilder
function GraphPlan:append_pass(pass) end

--- 某 pass 的场景色输入（plan 视角）；找不到 = `(nil, notFound)`。
---@param pass string
---@return string|nil value, PlanLookupError|nil err
function GraphPlan:color_input(pass) end

--- deferred light pass 的名字（kind=drawLight 且 state=kDeferredLightState）。
--- 找不到 = `(nil, notFound)`。
---@return string|nil value, PlanLookupError|nil err
function GraphPlan:deferred_light() end

--- anchor 之前最近一个 depthWrite 输出的附件名；没有 = 规范深度名（rg.name.depth）。
---@param anchor string
---@return string
function GraphPlan:depth_source(anchor) end

--- 图里有没有该附件（base、已 append、或本 plan 建过的 builder）。
---@param attachment string
---@return boolean
function GraphPlan:has_attachment(attachment) end

--- G-buffer 契约表（kGBufferAttachments）的每个通道是否都在附件表里。
---@return boolean
function GraphPlan:has_gbuffer_contract() end

--- pass 是否已有该附件 + usage 的输入边。
---@param targetPass string
---@param attachment string
---@param usage RgUsage
---@return boolean
function GraphPlan:has_input(targetPass, attachment, usage) end

--- 图里有没有该 pass（base 已有或本 plan 将插）。
---@param pass string
---@return boolean
function GraphPlan:has_pass(pass) end

--- 在 anchor 后插入 pass（消费 builder）。
---@param pass PassBuilder
---@param anchor string
function GraphPlan:insert_after(pass, anchor) end

--- 在 anchor 前插入 pass（消费 builder）。
---@param pass PassBuilder
---@param anchor string
function GraphPlan:insert_before(pass, anchor) end

--- 新建一条附件 builder（未落地；`append` 才落地）。
---@param name string
---@param kind RgAttachmentKind
---@param format string
---@return AttachmentBuilder
function GraphPlan:new_attachment(name, kind, format) end

--- 新建一条 pass builder（未落地；`insert_before/after` 才落地）。
---@param name string
---@param kind RgPassKind
---@return PassBuilder
function GraphPlan:new_pass(name, kind) end

--- 本实现的布尔参数；没有 = `(nil, notFound)`。
---@param name string
---@return boolean|nil value, PlanLookupError|nil err
function GraphPlan:param_bool(name) end

--- 本实现的数值参数（`RgPlanInput::params` 按名字取）；没有 = `(nil, notFound)`。
--- 类型由调用方按参数 schema 决定（getter 不判类型）。
---@param name string
---@return number|nil value, PlanLookupError|nil err
function GraphPlan:param_number(name) end

--- 本实现的枚举/文本参数；没有 = `(nil, notFound)`。
---@param name string
---@return string|nil value, PlanLookupError|nil err
function GraphPlan:param_text(name) end

--- base pass 数 + 本 plan 将插的 pass 数。
---@return number
function GraphPlan:pass_count() end

--- 把 anchor 之前最近一个 depthWrite 的 storeOp 补成 store；返回 false = 没找到。
---@param anchor string
---@return boolean
function GraphPlan:patch_depth_store(anchor) end

--- 改别的 pass 的 storeOp（直接 op；applyFeaturePlan 裁决目标是否存在）。
---@param targetPass string
---@param targetAttachment string
---@param usage RgUsage
---@param store RgStoreOp
function GraphPlan:patch_store_op(targetPass, targetAttachment, usage, store) end

--- 把 targetPass 的一条输入从 from 改到 to。
---@param targetPass string
---@param from string
---@param to string
---@param usage RgUsage
function GraphPlan:redirect_input(targetPass, from, to, usage) end

--- 显式拒绝（覆盖此前自动拒绝）。
---@param code RgRefusalCode
---@param message string
function GraphPlan:refuse(code, message) end

--- 写 swapchain 且读一张色附件的 pass 名（图尾消费点；plan 视角）。
--- 找不到 = `(nil, notFound)`。
---@return string|nil value, PlanLookupError|nil err
function GraphPlan:swapchain_color_consumer() end

---@class PassBuilder
--- compute dispatch 交回节点体（bodyOwned 档：groups 全 0、size_from 必须为空）。
---@return PassBuilder
function PassBuilder:body_owned() end

--- 设 FrameDrawList 段名（drawMesh 必填）。
---@param name string
---@return PassBuilder
function PassBuilder:draw_source(name) end

--- 设条目变体名（空 = 用 state；base 条目就是空串，不另列进 rg.entry）。
---@param name string
---@return PassBuilder
function PassBuilder:entry_state(name) end

--- 追加一条读边（load/store 显式写 load/store）。
---@param attachment string
---@param usage RgUsage
---@return PassBuilder
function PassBuilder:input(attachment, usage) end

--- 追加一条读边并显式给 load/store（要默认 clear/store 的形状时用）。
---@param attachment string
---@param usage RgUsage
---@param load RgLoadOp
---@param store RgStoreOp
---@return PassBuilder
function PassBuilder:input_ops(attachment, usage, load, store) end

--- 追加一条写边（load/store 是类型化枚举）。
---@param attachment string
---@param usage RgUsage
---@param load RgLoadOp
---@param store RgStoreOp
---@return PassBuilder
function PassBuilder:output(attachment, usage, load, store) end

--- compute dispatch 尺寸来源（必须命中本 pass 的 storageImageWrite 输出）。
---@param attachment string
---@return PassBuilder
function PassBuilder:size_from(attachment) end

--- 设 RenderState 名。
---@param name string
---@return PassBuilder
function PassBuilder:state(name) end

--- 设 pass 的 viewport/renderArea 子矩形（{0,0,0,0} = 跟随渲染区域）。
---@param x number
---@param y number
---@param w number
---@param h number
---@return PassBuilder
function PassBuilder:viewport(x, y, w, h) end

--- compute 工作组尺寸（三轴 ≥1）。
---@param x number
---@param y number
---@param z number
---@return PassBuilder
function PassBuilder:workgroup(x, y, z) end
