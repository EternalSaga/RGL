# 图编译器语义边界与训练扩展 plan

> 状态（2027-01-02）：**Stage 0 基线、Stage 1 类型/语义拆分、Stage 2 扩展注册与训练自持、
> Stage 3 pass state / Lua 词表扩展化、Stage 4 view/recipe 目录与编译边界迁移、
> Stage 5 buffer 屏障/附件规格/契约常量迁移、Stage 6 compute 生成物拆分/OFF 零残留判据
> 已完成并验收；Stage 7 未施工**。本文件 = 当前任务文档
> （进度 / 读数 / 分刀记录写在这里）；架构级重构完成后按 `kdx-doc-placement` 收成架构规范，
> 或并入 `docs/引擎分层细化_规范.md`。
>
> 关联债：`docs/还债总账.md` **债-242**；规范：`docs/引擎分层细化_规范.md` §4.3 / §5.1；
> 边界口径：`docs/编辑器运行时边界与API.md`。
>
> 用户已拍板（2027-01-02 讨论）：
> 1. 核心目标 = **图编译器对 trainer 干什么零假设**；编译器只提供中性图/数学机制，
>    training 拥有全部训练语义。
> 2. 同意把 **资源域 / 访问语义的类型拆分** 作为债-242 的前置刀，而不是先按现状大结构
>    做最小搬迁、之后再返工。
> 3. 资源域划分：image 与 buffer / AS 分家；AS 与 buffer 并列成独立薄域（不并成「非 image」）。
> 4. 访问用途是「资源 × pass」的关系，不把 compute 等同于 buffer、render 等同于 image
>    （storage image / compute 读 image / 图形读 buffer 都是合法交叉格）。

## 0. 决策摘要

两条不变量：

1. **编译器只认识图**，不认识任何具体特性或训练器：特性 id、资源/pass/view/recipe 表、
   loss/backprop 形态、plan 脚本、buffer 屏障规则、能力键、pass state 词表里的 training
   条目全部归 `kdxsub_training`。
2. **编译器只提供中性扩展面**：feature 注册、资源声明、访问语义、view/recipe 目录、
   pass-state 词表、plan provider、参数 schema、能力位、外部 buffer 屏障规则、Lua 词表
   扩展。`KDX_TRAINING=OFF` 零训练残留与删除边界白名单是这两条的推论，不是并列目标。

目标模型（三条正交切分）：

- **轴 1：资源域分类型** —— `ImageResource` / `BufferResource` / `AsResource` 各有自己的
  声明字段，只共享 name / 归属 / 生命周期；不共用一个带「仅某 kind 合法」字段的大 struct。
- **轴 2：访问语义与 pass 域** —— 访问语义（sample / storage image / storage buffer /
  transfer / asRead / render attachment）挂在 pass 端口上，按资源域校验合法性；渲染专属
  （loadOp/storeOp/clear/viewport/renderArea）只出现在渲染 pass，dispatch/workgroup/
  sizeFrom/groups 只出现在 compute pass；公共层只留 pass 身份、名字、顺序边。
- **轴 3：编译器内部两层** ——
  - **Vulkan 事实层**：单一映射表 `access -> {stageMask, accessMask, imageLayout?,
    required image/buffer usage}`（`usageInfo` 与 `offgraph_sync::syncUsageMasks` 合流），
    编译器布局链 / barrier / usage 校验只查它；
  - **图策略层**：拓扑/顺序、读前置、history 跨帧、extent 传播、catalog/provenance/hash、
    plan ops、结构化拒绝。不掺 Vulkan 枚举细节、不认识特性名。

保留为中性机制的（不搬给 training）：`backprop` 图级开关、MathRecipe 编译/逆拓扑、
push 打包、Vulkan 语义表、图哈希/编辑 op 机制。training 可经公共入口 `graph_compiler`
（或下沉到契约模块的纯值类型 + 公共函数）消费这些机制，不再直接 import
`math_recipe_compiler` 实现模块。

## 1. 现状与已核实事实

### 1.1 账本在册的 training 元数据（债-242）

- `training_graph_attachments.cppm` 编入 `kdxsub_graph_contracts`：
  `trainingImageAttachmentDescs` / `registerTrainingGraphAttachments`；声明在
  `render_graph.cppm`；`render_graph_contracts.cppm` 的 `kTraining*Name` 常量组。
- `training_view_catalog.cppm`（编译进 `kdxsub_graph_compiler`，由
  `math_view_catalog_impl.cppm` 的 `findImageViewDecl` / `imageViewDeclById` /
  `imageViewSpecVocabulary` 消费）。
- `training_recipe_catalog_mask.cppm` / `training_recipe_catalog_accum.cppm`
  及 `math_recipe_catalog_impl.cppm` 的合并查表。
- `render_graph_features_catalog.cppm::addTrainingImplementation`（`upscale.train`
  16 pass / 25 附件 provides）、`render_graph_features_catalog_config.cppm` 的
  `upscale.train` nodeParams（`loss` 枚举）、feature 门、`seedOrthogonalParams`、
  `builtinIntent` 训练形参与 `state.backprop = trainingActive`。
- `render_graph_features.cppm` 的 `RgCapabilityKey::upscaleTraining`、
  `RgGraphState::backprop` / `RgPlanInput::backprop`。
- `render_graph_feature_compiler_plans.cppm` 的 `planUpscaleTrainProviderRequired`
  （`"upscale.train"` 兜底拒绝）与 plan owner 映射。
- `render_graph_editor_service_impl.cppm` 运行期切 `backprop` 的拒绝文案点名
  `upscale.train` / training 装配。
- `generated/training_contract_types_generated.cppm` 现登记在 kdxbase。
- `training_pass_runtime.cppm` 调 `render_graph` 的 `trainingImageAttachmentDescs`；
  `training_pass_shaders.cppm` 直接 import `math_recipe_compiler`。
- `tools/checks/config.py::GRAPH_COMPILER_TRAINING_ALLOWED_PREFIXES`（仅
  `math_recipe_compiler`）与 `tools/checks/rules_layers.py::graph_compiler_boundary_checks`
  的 training 白名单及正反锚点。

### 1.2 读代码时核出的漏项（施工前必须一起算进范围）

- **`pass_vocabulary.cppm`（kdxbase）带 training**：15 个 `kTraining*State` 常量 +
  `kComputePassStates` 里 15 条 training state。`lua_graph_plan_impl.cppm` 用整张表拼
  `rg.state`，编译器 `.so` 已有这些字符串；`vkrenderer_impl.cppm` 的
  `validateComputePassState` 也吃 `isComputePassState`。
- **生成的 compute 反射数据带 training**：
  `generated/compute_exec_metadata_generated.cppm` 与
  `generated/compute_bindings_generated.cppm` 含全部 `training_*` shader 的元数据/绑定；
  `graph_compiler_recipe_impl.cppm` 直接 import 前者并查后者 ⟹ 即使手写 training 文件全
  搬走，编译器 `.so` 的 `strings` 仍会命中。`generated/compute_push_types_generated.cppm`
  也含 `Training*Push` 结构体（先在 Stage 0 量 OFF 产物实际残留面，再定拆法）。
- **`math_recipe_catalog_impl.cppm` 的 rcas 反向段**：`rcas` recipe 本身、5 条 `rcas.*`
  BoundaryOpSpec、`lossReductionOps` 三条声明（`training_loss` / `training_loss_reduce` /
  `training_dparams_reduce`）虽住在非 training 命名文件，内容全是 training 语义（引用
  `kTraining*` 视图/pass state），应归 training 扩展。
- **`render_graph_buffers.cppm`** 的 `isGraphPlanSyncedBuffer` 硬编码
  `kTrainingPrevOutDgradAccumName`（图契约目标内）。
- **`render_graph_assembly_buffers.cppm`** 的 `planTrainingGtBufferBarrier` /
  `planTrainingPrevOutAccumBarriers` 硬编码 `"upscale.train"`、训练附件名与 pass 名。
- **Lua 图词表生成链**：`lua_graph_vocabulary.gen.cppm` 的 `kRgNameVocabulary` /
  `kRgFeatureVocabulary` 含训练名与 `"upscale.train"`；`tools/lua_graph_api.py` 从
  `render_graph_contracts.cppm` / `pass_vocabulary.cppm` / `render_graph_features_catalog.cppm`
  扫描生成。搬走后 training 词表必须由扩展注册在运行期补进 prelude，且 `--check` /
  数据档 lint 仍要覆盖 training plan 脚本。
- **app 层透传**：`main_graph.cppm`（`registerTrainingGraphAttachments`、
  `upscale_train_plan.lua` 装载、`trainingActive/trainingTemporalLoss`）、
  `main_scene_world.cppm`、`main_scene_capability.cppm`（`upscaleTraining` 能力位）、
  `main_meshlet_graph.cppm`（`trainingDecorated` 两段编译一致性）、
  `main_contract_graph.cppm` / `main_contract_graph_types.cppm`、
  `subsystem_hooks.cppm` 的 `trainingActive/trainingTemporalLoss` 专用钩子。
- **规则 / 测试面**：`tools/checks/config.py` 的
  `MATH_RECIPE_CATALOGS` / `MATH_RECIPE_VIEW_CATALOGS` / `MATH_RECIPE_CONSTANT_FILES`
  指针；`tests/test_training_graph.cppm`、`tests/test_render_graph_features.cppm`、
  `tests/test_math_view_catalog.cppm`、`tests/test_math_recipe.cppm`、
  `tests/test_lua_graph_plan.cppm` 等直接吃全局静态目录/内置 feature catalog 的写法。

### 1.3 关键消费点（注册时机与影响面）

- 启动顺序：`main_scene_world.cppm` 先 `loadSubsystemConfigs`，之后
  `prepareSceneGraphCapability` → `compileEarlyWorldGraph` →
  `compileEarlyGraph`。`compileEarlyGraph` 内部依次做资源名注册 → 训练 buffer 附件登记
  → `loadPlanProviderOrThrow` → `compileGraphOrThrow`（`loadRenderGraphConfig` +
  `builtinFeatureCatalog` + `builtinIntent` + `assembleGraph`）。
  ⟹ 扩展注册必须发生在 `compileEarlyGraph` 之前（拿到配置后、能力快照/图编译前）。
- `GraphPlan` / `LuaGraphPlanHost::load` 构建 prelude 时读 `pass_vocabulary`、
  `lua_graph_vocabulary.gen.cppm`、`math_view_catalog` 的 `rg.view` 门牌、
  `math_recipe_catalog`（`materialize_recipe_adjoints`）⟹ 这些查询面都要能看见已注册
  扩展；且注册顺序必须确定性（固定相位/表序，无全局构造自注册，重复注册响亮失败）。
- `math_recipe_compiler` 的 `compileMathRecipeBackwardPlanForGraphView` 由
  `training_pass_shaders.cppm` 调用；返回类型/desc 定义现住 `graph_compiler_recipe.cppm`
  （编译器实现模块，受边界禁用）。
- `render_graph_buffers.cppm` 的 buffer 注册表与 `render_graph:buffers` 已是
  `kdxsub_graph_contracts` SHARED 单宿主进程级注册表先例（显式 startup 写、运行期只读）。

## 2. 目标架构（待施工细节）

### 2.1 契约类型（待定名/待落模块）

- 资源声明：`ImageResourceDesc` / `BufferResourceDesc` / `AsResourceDesc`（或等价 typed
  handle + 各自 desc）；禁止「非法字段组合能通过构造」。
- 访问端口：typed `Access`（resource ref + access kind + 渲染写操作字段）；渲染 pass
  与 compute pass 分开声明，公共 `PassHeader { name, kind, order edges }`。
- Vulkan 语义表：`RgVkSemantics`（或等价模块）统一提供 stage/access/layout/usage 推导；
  `usageInfo` 迁移进来；`offgraph_sync::syncUsageMasks` 与其关系写清（同一真相源或明确
  分工，不许两份漂移）。
- 图策略层：继续吃通用 pass/edge/resource 身份，不认识资源域细节与特性名。

### 2.2 扩展注册契约（债-242 主体）

- 单一、显式启动期注册的中性扩展描述符（typed struct + 函数指针，字符串只作名字键，
  不用字符串猜语义）；宿主暂定 `kdxsub_graph_contracts`（单宿主 SHARED；或把纯特征类型
  下沉契约后在 `render_graph_features` 扩，Stage 1 决定）。
- training 扩展自持并注册：
  - feature 实现描述（`upscale.train`）与 nodeParams schema；
  - 训练资源声明/工厂（19 image + 6 buffer）、buffer 字节登记、buffer 屏障规则、
    `providesAttachments` / `providesPasses`；
  - 状态注入（feature 启用、`loss` 参数、`backprop` 值、能力位）；不再由
    `builtinIntent` 接收 `trainingActive/trainingTemporalLoss` 专用形参；
  - plan 脚本（`upscale_train_plan.lua` 的路径与 feature id）与 plan owner 兜底；
  - view 声明表、recipe 目录（含 rcas 反向 recipe / boundary ops / reduction ops）、
    pass state 词表、Lua 词表扩展；
  - 训练节点体登记继续走现有 `RendererFeatureHooks` / `SubsystemHooks` 通用面，把
    training 专用字段收进通用 hook 或扩展描述符。
- 编译器/契约源码删除所有 training 名称、分支与专用能力键；app 只经中性 hook 收集扩展，
  `trainingDecorated` 改为通用「feature applied」查询或等价机制。
- 规则白名单删除；`graph_compiler_boundary_checks` 的合成锚点改为「training 清单
  import `math_recipe_compiler` 也红 / 经公共入口放行」并保持失效自检。

### 2.3 零残留口径

按强口径：`KDX_TRAINING=OFF` 的 `kdxsub_graph_compiler.so` 与
`kdxsub_graph_contracts.so`（含编译器可达的 kdxbase 静态对象）`nm` / `strings` 无
`training` / `upscale.train` / `kTraining` 训练元数据残留。因此 Stage 6 必须处理
`pass_vocabulary`、compute exec metadata / bindings、`compute_push_types_generated`、
`training_contract_types_generated` 的归属；若 Stage 0 实测出某份生成物不影响实际产物，
以读数决定是否必须拆，不凭感觉扩大或缩小范围。

## 3. 分刀计划（草案，每刀独立可验收；Stage 0 后可调整）

### Stage 0：基线测量与契约定型

- 量 ON / OFF 两构建下编译器与契约 `.so` 的 `nm`/`strings` 训练 token 清单与计数；
  落盘读数（不抄进台账/本文件长期保留，进 `docs/近期实测数据.md` 或删计划时移走）。
- 记录基线：`just test` 两轮用例/断言数、图哈希/目录摘要测试、
  `tests/test_training_graph.cppm` 图形态/哈希、现行截图锚（本改造预期画面零变化）。
- 验证假设：哪些生成物实际进编译器 `.so`；Lua plan 词表/门牌 ID 顺序在运行期注册下能否
  保持逐位不变；测试注册 helper 的形态。
- 决定扩展注册宿主与测试隔离方式（显式注册 / 是否需要 reset；避免测试互相污染）。
- 产出：本文件更新为定稿分刀 + `docs/引擎分层细化_规范.md` §5.1 保持指向尚未施工（结案
  时再收账）。

#### Stage 0 实测记录（2027-01-02，gentoo-9950x）

- 基线构建 ON（`build/`）与单独 OFF 构建（另一构建目录，配置 `-DKDX_TRAINING=OFF`，
  只构建 `kdxsub_graph_compiler` / `kdxsub_graph_contracts`）：
  - `compiler.so`：ON/OFF 4,972,464 B；`strings -a | rg -i 'training|upscale\.train'` = **175 / 175**，
    `nm -C | rg -i ... | wc -l` = **46 / 46**；ON/OFF token 清单 diff 为空。
  - `contracts.so`：ON/OFF 380,536 B；`strings` = **89 / 89**，`nm -C` = **29 / 29**；diff 为空。
  - 结论：**当前 OFF 对这两个 `.so` 的 training 残留零削减**，强口径成立前必须做 Stage 6。
- 归因证据（持久 artifact `2027-01-02_graph_compiler_boundary_stage0` 的
  stage0_off_object_attribution.txt）：
  - compiler 直接对象：`math_view_catalog_training`、`math_view_catalog_impl`、
    `math_recipe_catalog_training_{mask,accum}`、`math_recipe_catalog_impl`、
    `math_recipe_compiler_impl`（承载生成物里的 28 个 training metadata/binding 符号）、
    `render_graph_features_catalog` / `_catalog_config` / `_active` / `_feature_compiler_plans`、
    `lua_graph_plan_impl`。
  - contracts 直接对象：`render_graph_training`、`render_graph_buffers`（硬编码
    `training_prev_out_dgrad_accum` 碎片）。
  - `kdxbase.a` 里有 `compute_{push_types,exec_metadata,bindings}_generated` /
    `training_contract_types_generated` 对象，但当前两个 `.so` 只拉入前两者的符号，不拉
    `training_contract_types_generated` 符号；`cmake/KdxReflection.cmake` 的 training shader 清单
    与 `training_contract.slang` 生成项当前不受 `KDX_TRAINING` 控制，生成的
    reflection_pairs.cmake 还 glob 所有 `shaders/*.slang` ⟹ Stage 6 必须先改生成器/CMake
    清单，不能只删产物。
- 单元基线：`just test` 连续两轮均 **2739 cases / 456047 assertions / 87 skipped**，
  `[test-repeat] 2 轮一致`；`just checks --strict` 0 ERROR；训练图哈希锚
  `activeGraphHash=1569fc17e1b16854`、`attachmentTableHash=adaade30ccafc31f`。
- 运行基线：`python3 tools/smoke.py smoke` PASS，errors=0 warnings=3，RTX 5090，25.0s。
- 持久读数：`~/program/kdx-artifacts/2027-01-02_graph_compiler_boundary_stage0/` 下的
  stage0_on_scan.txt / stage0_off_scan.txt / stage0_off_object_attribution.txt /
  stage0_test_on_{1,2}.log / stage0_smoke_on.log / stage0_commands.txt。

### Stage 1：资源域 / 访问语义 / Vulkan 语义表拆分（前置刀）

- 定义分域资源声明、访问端口、渲染/compute pass 分体声明；构造期拒绝非法组合。
- 合并 `usageInfo` 与 `syncUsageMasks` 到单一 Vulkan 语义表（接口/行为逐项对拍）。
- 用适配器接回现有 `RgGraphDesc` / Lua builder / 编辑 op / 摘要访问器，保证：
  - `just gates` 绿；图哈希、目录摘要、运行行为与画面逐位不变（无重锚）；
  - 既有测试与变异锚点全过；新增类型层正反用例（非法组合编译期/构造期红）。
- 本刀不搬 training；只改契约/编译器内部模型与必要测试。
- 若拆分过大，可子刀：1a 访问/资源类型与校验；1b 语义表合流；1c 摘要/Lua 词表适配。

#### Stage 1 实施记录（2027-01-02）

- 1a 已落地：独立模块 `render_graph_resource_model`（主接口 + `:validate` + `:adapter` 实现分区）
  - `RgImageResourceDesc` / `RgBufferResourceDesc` / `RgAsResourceDesc`（非法字段组合在类型上
    不存在）+ `RgRenderPassDesc` / `RgComputePassDesc`（渲染/compute 专属字段分体）；
  - `RgAccessPort` typed variant 保序承载「资源 × pass」访问语义；`RgAttachmentWriteState`
    只挂 image 写端口；
  - `rgUsageAllowedForDomain` / `rgUsageAllowedForPass` / `rgValidateGraphDecl` 第一道闸；
  - `rgToLegacyGraphDesc` / `rgGraphDeclFromLegacy` 保序适配器（图哈希/附件表哈希往返逐位
    不变；正反用例 = `tests/test_graph_resource_model.cppm`）。
  - 为什么独立模块而非 `render_graph` 新分区：主接口 `export import` 新分区会把所有
    `import render_graph` 单元的闭包 +1（216 个既有单元撞基线）；独立模块让需要新形状的
    扩展/测试显式 `import render_graph_resource_model`，旧消费者零闭包变化。
- 1b 已落地：Vulkan 事实表单一来源
  - 共享语义原子/事实类型与声明住 `offgraph_sync` 模块（`VkAccessSemantic` /
    `VkAccessSemantics` / `vkAccessSemantics`），唯一映射实现住
    `offgraph_sync_semantics.cppm`（`:semantics` 分区）；
  - 图侧 `usageInfo` 实现搬到 `render_graph_usage_semantics.cppm`（`:usage_semantics` 分区），
    只做 `RgUsage → VkAccessSemantic` 开关；图外 `syncUsageMasks` 只做
    `RgSyncUsage → VkAccessSemantic` 开关；两边不再各写 stage/access 数值；
  - 为什么表挂 `offgraph_sync` 而非独立 `vk_semantics` 模块：`render_graph:usage` 是既有
    基线单元，新导入一个模块会把闭包 10→11 撞棘轮；挂 `offgraph_sync` 并把 `usageInfo`
    拆到新分区（新单元默认预算）保持现有闭包基线零变更。
  - `isWriteUsage` / `isReadUsage` 定义回流 `render_graph:usage`（声明住 `:model`），
    `UsageInfo` 结构搬 `:model`，避免新模型反向依赖主接口。
- 1c 核对：既有图哈希/摘要/训练图哈希测试逐位通过（`just test` 2741 例 / 456199 断言，
  两轮一致）；`just checks --strict` 0 警告；`smoke` PASS（errors=0 warnings=3）。
- 1b 语义表取值由既有 `tests/test_offgraph_sync.cppm`（全部图外原子逐位）与
  `tests/test_compute_pass.cppm` / `test_attachment_*` / `test_render_graph*`（图侧
  layout/stage/access 行为）共同钉住；旧详细注释暂留在 git 历史，关键不变量注释保留在表内。

### Stage 2：中性扩展注册骨架 + training 自持 feature/资源/plan/状态

- 落扩展描述符 + 注册 API + 启动期注册相位（`main:subsystems` 经通用 hook 收集，
  在 `compileEarlyGraph` 前完成；重复注册响亮失败；固定顺序确定性）。
- `kdxsub_training` 导出自己的扩展描述符：feature、资源规格/buffer 注册、nodeParams、
  状态/能力注入、plan 脚本登记、训练节点体登记适配。
- 删 `builtinIntent` 的 training 专用形参/`backprop` 特化、`RgCapabilityKey::upscaleTraining`
  （改成中性扩展能力或等价机制）、`addTrainingImplementation`、catalog_config 训练分支、
  plan owner training 兜底、`render_graph_editor_service_impl` 点名文案。
- `main_graph` / `main_scene_world` / `main_meshlet_graph` / `main_contract_graph*` 改为
  中性收集与查询；`training_feature_body` 接通用 hook。
- 验收：训练 ON 图形态逐位不变（`test_training_graph` + 图哈希/目录摘要 + 冒烟）；
  未声明/关档/OFF 零注册零训练节点；编译器源码 `rg` 无 training 运行语义（测试/注释
  允许说明边界，字面量不允许）。

#### Stage 2 实施记录（2027-01-02）

- 中性扩展注册面（`render_graph_features` 主接口声明 + `:extensions` 实现分区）：
  - `RgGraphExtensionDesc` = 扩展 id + 共享不透明 context + 窄函数指针（`addImplementations` /
    `addNodeParamSchemas` / `seedIntent` / `planScripts` / `registerResources` /
    `capabilityKey+capabilityAvailable` / `planFunction`）；
  - `registerGraphExtension`（重复 id 抛 `std::runtime_error`）/ `graphExtensions` /
    `graphExtensionPlanScripts` / `applyGraphExtensionCapabilities` /
    `clearGraphExtensionsForTests`；
  - 启动期注册走 `SubsystemHooks::registerGraphExtensions(const SubsystemConfigs&)` 中性回调：
    `main:startup::loadAllConfigs` → `main:subsystems::registerSubsystemGraphExtensions` 遍历
    静态表，训练实现住 `training_graph_extension:impl`（薄接口只声明函数，避免把特性编译器
    闭包带进描述符/组合根）。`subsystem_training` 描述符仅保留 id + 三个回调指针。
- 训练自持（`app/subsystems/training/training_graph_extension{,_impl}.cppm`）：
  - `upscale.train` 的 `RgImplementationDesc`（`requiresCapabilities={fsrUpscaler}` +
    `requiresExtensionCapabilities={"upscaleTraining"}` + 16 pass/25 附件 provides）；
  - `loss` 节点参数 schema、意图种子（`backprop` / `upscale.train` / loss 文本）、
    训练 Lua plan 脚本声明（`aa.fsr` 门）、训练 buffer 资源登记回调、命名能力位、
    provider 缺失结构化拒绝兜底；
  - 测试显式注册 helper（`TrainingExtensionGuard` / 清理隔离）。
- 编译器清理：`render_graph_features*` 不再含 `upscale.train` / `addTrainingImplementation` /
  `RgCapabilityKey::upscaleTraining` / `builtinIntent` 训练形参 / `seedOrthogonalParams` 训练
  分支；`RgCapabilityKey` 移除训练键，`RgCapability` 增加 `extensionAvailable` 命名能力
  map；`RgImplementationDesc` 增加 `requiresExtensionCapabilities`；
  `render_graph_feature_compiler_plans` 改通用扩展 plan 查表 + 扩展兜底。
- app 透传去特化：`main_graph` 用扩展资源回调/plan 脚本/`builtinIntent` 新签名；
  `main_scene_capability` 用 `applyGraphExtensionCapabilities`；`main_meshlet_graph` 用
  `CompiledGraphResult::appliedFeatures` 通用对账；`main_contract_graph` /
  `main_scene_world` / `main_meshlet_graph` 删除 `trainingActive/trainingTemporalLoss`
  形参；`RgGraphAssemblyResult::trainingDecorated` / `CompiledGraphResult::trainingDecorated`
  删除；editor 的 `backprop` 拒绝文案改通用图扩展表述。
- 测试：新增 `tests/test_graph_extensions.cppm`（注册/目录/意图/能力/plan 脚本/资源回调/
  兜底/重复 id/清空隔离/固定注册序）；训练相关测试改显式注册扩展；`test_subsystem_hooks`
  扫描只认 `export SubsystemHooks` 文件；`test_render_graph_features` 去掉编译期训练 schema
  断言并更新基础 schema 计数。
- 验证：`just test` **2743 例 / 456217 断言**两轮一致（训练图哈希仍
  `1569fc17e1b16854` / `adaade30ccafc31f`）；`just checks --strict` 0 警告；`smoke` PASS；
  OFF 构建 `kdx` 目标编译通过（单独 OFF 构建目录）。
- 闭包读数：`main_subsystems` 因新增中性扩展接口传递导入 184→185（只此 1 模块；其余未动），
  已在 `import_closure_baseline.json` 登记并在此记账；`subsystem_training` 仍 ≤60。
- 未动（按分刀）：`training_graph_attachments.cppm` / `kTraining*Name` 常量 / buffer 屏障 /
  `isGraphPlanSyncedBuffer`（Stage 5）；`pass_vocabulary` 训练 state / Lua 词表（Stage 3）；
  `math_view_catalog_training` / recipe 目录 / rcas 反向段（Stage 4）；生成物（Stage 6）。

### Stage 3：pass state 词表、Lua 词表与执行器校验扩展化

- `pass_vocabulary` 去掉 training 常量/`kComputePassStates` 条目；提供中性注册面
  （或扩展描述符托管）供 training 注册自己的 pass states；`vkrenderer_impl` 的
  compute pass state 校验改为查注册词表（或 `ComputeRegistry` 条目 + 释义统一，先读
  `validateComputePassState` / `Registry` 构造期检查再定）。
- `lua_graph_api.py` / `lua_graph_vocabulary.gen.cppm` 不再生成 training 名；prelude 在
  运行期从已注册扩展词表追加 `rg.name` / `rg.state` / `rg.feature`；数据档 lint 与
  `--check` 覆盖扩展词表来源（防止手打裸字面量回潮）。
- 更新 `pass_vocabulary` 相关 static_assert / 单测与文档指针。
- 验收：训练 plan 装载与图哈希不变；OFF 编译器词表无 training token。

#### Stage 3 实施记录（2027-01-02）

- `pass_vocabulary.cppm` 已去掉全部训练常量与 `kComputePassStates` 的 15 条训练项
  （57 → 42 条内建 compute state）；训练 state 名字/数组迁入训练自持的
  `base/upscale_training/training_pass_states.cppm`（`kTrainingComputePassStates` 标记块）。
- 中性扩展词表注册面：
  - `render_graph_features.cppm` 增加 `RgGraphExtensionVocabulary`（names / computePassStates /
    featureIds）与 `RgGraphExtensionDesc::vocabulary` 回调；
  - compute pass state 的进程级单例注册表落在 `render_graph:pass_states`（编入
    `kdxsub_graph_contracts` SHARED，避免 STATIC 多副本；先例 = `render_graph:buffers`），
    主接口 `render_graph` 声明 `registerGraphExtensionComputePassStates` /
    `clearGraphExtensionComputePassStatesForTests` / `isRegisteredComputePassState` /
    `graphExtensionComputePassStates`；
  - `registerGraphExtension` 注册描述符时转发扩展 state 词表，`clearGraphExtensionsForTests`
    同步清空；`vkrenderer_impl` 的 `validateComputePassState` 改查已注册词表（内置 + 扩展），
    不新增 import（`render_graph` 已在闭包内），故 `vkrenderer_impl` 闭包保持 95；
  - `lua_graph_plan_impl` prelude 运行期追加扩展 `name` / `state` / `feature`（拆分
    `collectPrelude*` helper 降认知复杂度）；训练自持词表住
    `app/subsystems/training/training_graph_vocabulary.cppm`（41 名 + 1 feature id），由
    `training_graph_extension_impl` 的 `.vocabulary` 回调注册；`upscale.train` 字面量收口到
    `kTrainingGraphFeatureId`。
- 生成物与工具：
  - `lua_graph_vocabulary.gen.cppm` 只生成内建词表（移除 41 个训练名常量引用与
    `upscale.train`；`rg -i 'training|upscale\.train'` 零命中）；
  - `tools/lua_graph_api.py` 解析扩展源标记块（`// @lua-graph-extension-vocabulary
    names|states|features`），内建生成排除被扩展认领的常量，数据档 lint 允许词表取
    base ∪ extension，防回潮检查拦截未认领训练项；`--negctl` 扩到 18/18；
  - `tools/checks/config.py` / `rules_math_view.py` 让 pass state 词表扫描覆盖
    `training_pass_states.cppm` 的 `k*PassStates` 标识符数组，并把
    `upscale_param_registry_backward.cppm` 纳入反向完备性表对账（符号别名按解析值比较）；
  - 闭包约束处置：`upscale_param_registry` 反向完备性表从 `:impl` 拆到
    `upscale_param_registry:backward` 分区（新单元闭包 5；`:impl` 不涨）；仍暂住
    compiler 的 math recipe 目录与 `training_feature_body` 复用同值 `kTraining*PassName`
    契约常量（Stage 4 迁训练时换回 `training_pass_states`），本轮 **0 条闭包基线上升**
    （`import_closure_baseline.json` 维持 Stage 2 的 `main_subsystems=185`）。
- 测试：`tests/test_graph_extensions.cppm` 增加扩展词表 API + Lua prelude 运行期追加正反用例；
  `tests/test_training_graph.cppm` 增加训练 state 经扩展注册/内置词表零训练项用例；
  `test_compute_pass` 增加内置 compute 词表零训练项负锚；`test_render_feature_hooks` 覆盖对账
  合并扩展 compute state。
- 验证：`just test` **2745 例 / 456328 断言**两轮一致（训练图哈希仍
  `1569fc17e1b16854` / `adaade30ccafc31f`）；`just checks --strict` 0 警告；
  `python3 tools/lua_graph_api.py --check` 67 条读数（扩展词表 names 41 / states 15 /
  features 1）、`--negctl` 18/18；OFF 构建 `kdx` 目标通过；`smoke` PASS（errors=0 warnings=3，
  25.2s）。Stage 3 只保证词表层零训练 token；`contracts` 里的 `kTraining*Name` 与 compiler
  里的训练 recipe/视图目录仍留到 Stage 4/5/6 收口。

### Stage 4：math view / recipe 目录与 recipe 编译边界

- 视图声明（19 image / 6 buffer）与 recipe（含 rcas 反向、`training_{mask,accum}`、
  5+13+6 条 BoundaryOpSpec、3 条 reduction op decl）迁入 training 自持表，经扩展注册
  进目录查询；ViewSpecId / RecipeId 保持原编号与声明序（training 仍排 gbuffer/upscale
  之后，rcas=1 → reactivity=2 → instability=3 → accum=4 → accum_lr=5）。
- 编译器目录查找改为「内置表 + 已注册扩展表」；`lua_graph_plan_builder_recipe` 的
  `materialize_recipe_adjoints` 使用合并目录；`math_recipe_compiler_graph` 的
  `findImageViewDecl/findBufferViewDecl` 自动看见注册视图。
- training `RecipeBackwardBody` 消费编译器能力的路径：纯值类型（`RgComputeExecutionDesc`
  等）下沉中性契约（或由公共入口转出），编译/打包入口经 `graph_compiler` 公共入口暴露；
  `training_pass_shaders` 不再 import `math_recipe_compiler`；删除白名单。
- `rules_math_view.py` / `config.py` 的目录文件指针与对账更新到新 path；
  `tests/test_math_view_catalog.cppm` / `test_math_recipe.cppm` 改显式注册 training 或
  拆成「基础目录」与「training 扩展」两组断言；防止校验器漏扫扩展数据。
- 验收：`rules_math_view` 对账/正向锚点全绿；training graph 形态与 recipe 编译结果
  逐位不变；OFF 编译产物无 training 视图/recipe 名。

#### Stage 4 实施记录（2027-01-02）

- 中性目录扩展注册面（kdxsub_graph_compiler 共享库）：
  - `math_view_catalog` 删训练表声明/实现，新增 `MathViewCatalogExtensionDesc` +
    `registerMathViewCatalogExtension` / `unregisterMathViewCatalogExtension`（进程级注册表，
    空/重复 id 抛 `std::runtime_error`）；查询/门牌/词表按「内建 G-buffer/upscale → 注册序」
    拼接，Image 门牌 1..N、Buffer 段 1024 起不变（内建 30 Image / 1 Buffer 之后接扩展）；
  - `math_recipe_catalog` 删内建 rcas/边界/lossReduction 数据（内建目录为空），新增
    `MathRecipeCatalogExtensionDesc` + `registerMathRecipeCatalogExtension` /
    `unregisterMathRecipeCatalogExtension`；登记/注销后按注册序重建合并缓存，原查询 API
    与 1-based 门牌语义保持。
- 训练自持目录（`app/subsystems/training/`，进 `KDX_SUB_TRAINING_APP_MODULE_SOURCES`）：
  - `training_view_catalog.cppm`：19 Image / 6 Buffer + temporal 两态 span +
    `trainingViewCatalogExtension()`；
  - `training_recipe_catalog_rcas.cppm` / `_mask.cppm` / `_accum.cppm` 三份数据模块
    （保留 `@recipe-data` 标记区与全部数据；pass state 换 `training_pass_states` 自持常量）
    + 顶层 `training_recipe_catalog.cppm` 按 rcas(1)→reactivity(2)→instability(3)→
    accum(4)→accum_lr(5) / 边界 24（5+13+6）/ reduction 3 拼成扩展描述；
  - 旧三份训练视图/recipe 目录文件删除；数据区逐字核对无损（仅常量换名）。
- 扩展生命周期：`RgGraphExtensionDesc` 增加 `onRegister` / `onUnregister`；
  `registerGraphExtension` 推入后依次调 `onRegister` 与词表转发（异常回滚条目并重建扩展
  state 词表）；`clearGraphExtensionsForTests` 逆序调 `onUnregister`（异常不阻断）后清表。
  训练扩展在 onRegister 登记 view/recipe 目录（enabled=false 也登记），onUnregister 反序注销。
- 编译边界公共入口：`math_recipe_compiler*` 模块改名并定位为中性公共入口
  `graph_compiler_recipe`（主接口 + `:impl/:graph/:plan/:push`；文件
  `scene/math/graph_compiler_recipe*.cppm`）；`training_pass_shaders` 与
  `lua_graph_plan_builder_recipe` 改 import 公共入口；删除
  `GRAPH_COMPILER_TRAINING_ALLOWED_PREFIXES` 与 `rules_layers` 的训练白名单分支；
  `tools/checks/config.py` 目录指针更新到训练自持三份数据文件与 `training_view_catalog.cppm`。
- 测试拆分：`test_math_view_catalog.cppm` / `test_math_recipe.cppm` 只留内建表/纯校验器
  （OFF 可编译）；新增 `test_training_math_view_catalog.cppm` /
  `test_training_math_recipe.cppm` 显式注册训练扩展并保留全部训练断言（门牌 31/1026、
  5 recipe/24 边界/3 reduction、编译器逆拓扑与逐项描述）；`test_lua_graph_plan.cppm` 的
  recipe 用例按 `KDX_TRAINING_ENABLED` 守卫并加注册夹具；`test_graph_extensions.cppm` 新增
  生命周期正反锚。
- 验证：`just build` 通过；`just test` **2748 例 / 456927 断言**两轮一致（训练图哈希仍
  `1569fc17e1b16854` / `adaade30ccafc31f`）；`just checks --strict` 0 警告；
  `python3 tools/lua_graph_api.py --check` 67 条读数通过；`just reflect` 无差异；
  `import_closure` 超预算 0（`training_pass_shaders` 保持 59、
  `training_graph_extension_impl` 38）；ON 编译器 `.so` 目录/视图/recipe/state token 清零，
  余 56 个唯一 training token 均来自 compute metadata/bindings/push 生成物（Stage 6 范围）。
  5 份文档旧文件指针随本刀替换为新路径（仅指针，不改语义）。

### Stage 5：buffer 屏障规则、图外注册表与零碎硬编码

- `render_graph_assembly_buffers` 的训练 barrier 规则迁入 training 扩展（通过中性
  「外部 buffer 屏障规则」注册面由装配层调用）；`isGraphPlanSyncedBuffer` 改为注册面/
  扩展声明；`render_graph_training` 附件规格工厂移至 training 自有模块，
  `training_pass_runtime` 调自己的工厂。
- 清理 `render_graph.cppm` / `render_graph_contracts.cppm` 内的 training 声明与常量；
  `training_contract_types_generated.cppm` 从 kdxbase 移至 training 目标（CMake 清单 +
  生成器/reflection 依赖核对）。
- 验收：训练 ON 的 buffer barrier 计划与测试逐项一致；OFF 契约目标无训练符号/字符串。

#### Stage 5 实施记录（2027-01-02）

- 训练附件/名称自持：
  - 新 `frame/upscale/training_graph_attachments.cppm`（进训练 frame 清单）持全部
    `kTraining*Name` / `kTrainingGtFormat` / 训练 pass 名常量与 `trainingImageAttachmentDescs`
    （14/19 枚逐位不变）；只 import `kdxstd` + `render_graph`（不拉生成物/上采样参数闭包）。
  - 新 `app/subsystems/training/training_buffer_registration.cppm` 持
    `registerTrainingGraphAttachments`（6 枚 buffer 字节登记，`upscale_trainable_params` /
    `training_contract_types_generated` 的 sizeof 单源）。
  - `render_graph_contracts.cppm` 删除全部训练常量块；`render_graph.cppm` 删除训练附件声明；
    旧训练分区文件删除；CMake 契约清单与训练清单同步更新。
  - `training_pass_runtime/impl/prev_out` 改经 `training_graph_attachments` 取名字；
    `training_feature_body` 闭包满载不改 import，改经新增的
    `training_pass::trainingGraphHasGtUploadPass` 判定图事实；其它训练目录/vocab/tests 同步。
- 中性扩展面：
  - `RgGraphExtensionDesc` 增加 `externalBufferBarriers` 窄函数指针；
    `planAllExternalBufferBarriers` 在 DI/上采样内建规则后按注册序合并扩展回调（失败原样
    拒绝、组内顺序稳定）；
  - 新 `app/subsystems/training/training_buffer_barriers.cppm` 迁入 GT/prevGt/velocity 上传
    屏障 + accum 三跳屏障（门/文案/拒绝码/顺序逐字保持），经扩展回调注册；
  - `registerGraphPlanSyncedBuffer` / `unregisterGraphPlanSyncedBuffer` /
    `clearGraphPlanSyncedBuffersForTests` 中性名册落 `render_graph:buffers`（共享库单份），
    `isGraphPlanSyncedBuffer` 查表；训练扩展 `onRegister` 登记 accum buffer、`onUnregister`
    注销，`clearGraphExtensionsForTests` 同步清空。
- 生成物归属：`generated/training_contract_types_generated.cppm` 从 `KDX_BASE_MODULE_SOURCES`
  移至 `KDX_SUB_TRAINING_BASE_MODULE_SOURCES`；`cmake/KdxReflection.cmake` 生成项不 gating
  （保持 ON/OFF reflection manifest write/check 同集合，产物仍全量提交）。
- 非训练边界：`frame_capture_impl` 白名单编译期对账缩到前 20 枚（保留 `size()==34`），
  `test_raw_image` 去训练符号引用；新增 ON 专属 `test_training_raw_readback.cppm` 绑定训练
  14 枚白名单名字/格式与 pass 名 ↔ `training_pass_states` 同值；`tools/lua_graph_api.py`
  新增训练名字常量源 `training_graph_attachments.cppm`（并入扩展常量查找面），
  `tools/checks/config.py` 的 `MATH_RECIPE_CONSTANT_FILES` 同步；4 份文档旧文件名指针最小替换。
- 闭包基线：训练 4 单元各 +1（`training_pass_runtime` 39→40、`shaders` 59→60、
  `impl` 62→63、`prev_out` 56→57，原因是自持名字模块 `training_graph_attachments` 新 import；
  非训练单元零上升，另有 `math_recipe_catalog_impl` 15→5 / `math_view_catalog_impl` 13→12 /
  `upscale_param_registry_impl` 9→8 / `subsystem_training` 60→59 下降；新训练单元
  `training_graph_attachments=10` / `training_buffer_registration=19` /
  `training_buffer_barriers=22`），基线已用 `--update-import-closure-baseline` 收账。
- 验证：`just build` 通过；`just test` **2750 例 / 456965 断言**两轮一致（训练图哈希仍
  `1569fc17e1b16854` / `adaade30ccafc31f`）；`just checks --strict` 0 警告；
  `python3 tools/lua_graph_api.py --check` 67 条读数 + `--negctl` 18/18；`just reflect`
  无差异；OFF 构建两目标通过：`libkdxsub_graph_contracts.so` `strings`/`nm` **0 训练残留**，
  `libkdxsub_graph_compiler.so` 余 56 unique（14 shader 名 + 14 `Training*Push` 类型 +
  28 生成符号，全部来自 compute metadata/bindings/push 生成物，Stage 6 范围）；OFF
  `kdx_tests` 可编译。已知 OFF 测试 1 例失败（`test_render_feature_hooks` 的 hooked 清单仍含
  `upscale.train` 而 OFF 不注册训练扩展）留 Stage 7 收口。

### Stage 6：生成物与 base 残留收口（按 Stage 0 读数裁剪）

- `compute_exec_metadata_generated` / `compute_bindings_generated`：按归属拆生成物或给
  编译器查询加扩展注册（training shader 元数据/绑定归 training 目标）；核对
  `just reflect` 生成物与 SHA1 守卫、rules 对账 JSON/C++ 检查器仍一致。
- `compute_push_types_generated` 里 `Training*Push` 是否必须移出 kdxbase 按 Stage 0
  OFF 产物读数决定（若移动，注意既有 import 方与反射生成器）。
- 目标：OFF 的编译器/契约 `.so`（及编译器可达基础对象）`strings`/`nm` 无 training 残留；
  把该检查落成可复现判据（写入 `just gates`/checks 或至少可复跑命令 + 读数，按
  `kdx-build` 决定放哪；不许只是人工看一眼的假绿）。
- Stage 0 读数要求：先让 `cmake/KdxReflection.cmake` 的 training shader 清单、
  `training_contract` 生成项与生成的 reflection_pairs.cmake glob 受 `KDX_TRAINING` 控制，
  再拆 `compute_*_generated` 的归属（或把 training 查询改成扩展注册）；否则 `just reflect`
  会把 training 数据重新写回 kdxbase。

#### Stage 6 实施记录（2027-01-02）

- 生成物按归属拆分（每枚 compute shader 只反射一次：基础与训练两批 disjoint 14 枚名单）：
  - 基础 `compute_{push_types,exec_metadata,bindings}_generated` 与 JSON 仅含非训练 shader
    （grep `training` 0 命中）；
  - 训练自持 `training_compute_{push_types,exec_metadata,bindings}_generated` +
    `training_compute_{exec_metadata,access}.json` 登记进 `KDX_SUB_TRAINING_BASE_MODULE_SOURCES`
    （OFF 不编译）；符号带 `training*` 唯一前缀（表/查询函数/数组名不与非训练模块二义）；
  - 值类型契约：`ComputePushField`/`ComputeShaderExecMeta` 迁 `base/core/compute_exec_contract.cppm`；
    `RgComputeBinding`/`RgComputeShaderBindings` 并入 `compute_access_log.cppm`（自
    `base/debug` 迁 `base/core` 满足 generated→契约 zone 方向；`shader.cppm` 已依赖该模块，
    避免新增 import 的 121 单元闭包级联）；
  - `cmake/KdxReflection.cmake` 支持 compute-access `SYMBOL_PREFIX=` 与 compute-push
    `META_MODULE=`/`META_JSON=`/`SYMBOL_PREFIX=`；**反射产物始终全量生成**（不做
    `KDX_TRAINING` gating，避免 ON/OFF reflection manifest write/check 集合漂移），OFF 只不编译
    训练 `.cppm`；`just reflect` 二跑生成物 sha256 一致。
- 编译器中性反射查询面：
  - 新 `scene/math/compute_reflection_registry.cppm`（kdxsub_graph_compiler SHARED 单实例）：
    `registerComputeReflectionExtension(id, execMeta, bindingTables)`（空/重复 id 抛）/
    `unregister...` / 查询按「内建基础表 → 扩展注册序」；
  - `graph_compiler_recipe_impl` 去两份生成物 import，改走 registry（拒绝码/顺序/描述字段不变）；
  - `training_graph_extension_impl` 在 `onRegister` 登记训练 exec metadata + binding 表
    （与 view/recipe 同 try/rollback），`onUnregister` 反序注销。
- 运行时训练 binding 查询（不引入静态跨 `.so` 注册）：
  - `shader` / `shader_impl` / `shader_compute` 的 compute 查表 API 增加末尾可选
    `extraTables`（基础行 → extra 表行，未知名/重复名/方向查找统一合并）；
  - `training_pass_shaders` 传 `trainingComputeBindingTableRows()`；训练专用 pass push 类型改
    import `training_compute_push_types_generated`（`training_pass_impl/prev_out`、`fsr_own_oracle` 同步）；
  - 测试拆 `test_training_compute_push_layout.cppm` / `test_training_compute_bindings.cppm`
    （ON 专属；基础 `test_compute_push_layout` 57 锚 / `test_compute_bindings` 54 锚），
    extraTables 查表正反锚（无 extra 报 unknown / 带 training 表解析成功）。
- 工具与 OFF 机器判据：
  - `rules_math_view.py` 合并读基础+训练 metadata JSON 与 bindings cppm（解析训练符号前缀），
    `config.py` 增训练产物指针；`rules_text.py` 兼容只 `export import` 契约的生成物，
    `generated_init` 19/19 保持；
  - 新 `tools/training_off_residual_check.py`（stdlib-only：OFF 两 `.so` 的 `strings`/`nm`
    训练命中必须双 0，ON `libkdxsub_training.so` 双 >0 阳性锚，缺目录/缺工具/空扫描面非零）
    + `just training-off-check`（`tools/configure.py` 增可选 `--build-dir`/`--define`；
    OFF 目录 `build-training-off/` 入 gitignore；不进 gates 六步）。
- 验证：`just build` / `just gates` 六步全绿；`just reflect` 二跑无差异；`just test`
  **2754 例 / 457014 断言**两轮一致（训练图哈希仍 `1569fc17e1b16854` / `adaade30ccafc31f`）；
  `just checks --strict` 0 警告；`lua_graph_api.py --check` 67 条 + `--negctl` 18/18；
  `fsr_own_oracle` 编译通过；OFF 两目标构建 + 残留脚本 PASS：
  `libkdxsub_graph_compiler.so` sha256 `75d2c1cf7e7c1f9b87084d3e5c80e371c76344bb181083ae29270b826937fda8`
  strings=0 / nm=0，`libkdxsub_graph_contracts.so` sha256
  `f9a38366f59db29d5b3db80c3da83633ee2b9226a3e3877c3da55482558de587` strings=0 / nm=0；
  ON 阳性锚 `libkdxsub_training.so` strings=698 / nm=243。闭包基线收账：新增
  `compute_access_log`(2，自 debug 迁 core)/`compute_exec_contract`(3)/三个训练生成物
  (3/4/3)/`compute_reflection_registry`(7)；存量仅 8 项上升：
  `compute_bindings_generated 2→3`、`rt_gt_bindings_generated 2→3`、
  `compute_exec_metadata_generated 3→4`、`graph_compiler_recipe_impl 22→25`、
  `training_graph_extension_impl 48→54`、`training_pass_impl 63→65`、
  `training_pass_prev_out 57→58`、`training_pass_shaders 60→61`（其余 0 变化）。

### Stage 7：收账、文档与门禁

- 删除 `GRAPH_COMPILER_TRAINING_ALLOWED_PREFIXES` 与白名单正反锚点里的 training 特例；
  合成锚点改「training 清单直连实现也红」。
- 更新 `docs/引擎分层细化_规范.md` §4.3 / §5.1（债-242 结案或重开条件）、
  `docs/还债总账.md` 债-242（终态 + 指针）、`docs/架构.md` training 行、
  `docs/编辑器运行时边界与API.md` training 行。
- 验证清单：`just gates` 六步、`just smoke`、ON/OFF 两构建、`just test` 两轮一致、
  `just reflect` 无非预期差异、training 图测试/冒烟、lua graph api check、
  ON 画面/图哈希/目录摘要与基线逐位一致（预期零画面变化）、OFF `nm`/`strings` 零残留读数。
- 按 `kdx-doc-placement` 决定本计划文档去留（架构级重构 → 转规范或并入现有规范；
  流水账删，读数进 `docs/近期实测数据.md`）。

## 4. 风险与回退

- 图哈希 / 目录摘要 / Lua 词表门牌顺序变化是本改造最大假红来源：训练在目录里的插入位置
  与声明序必须与现状一致；每刀单列、逐刀对拍，哈希变更只允许在明确单列 commit 中重锚。
- 全局注册表引入测试顺序耦合：必须设计显式注册 helper 与确定性重置（或测试内隔离）；
  禁止 temp/全局构造自注册。
- `math_view_catalog` / `math_recipe_catalog` / `lua_graph_plan` / `pass_vocabulary` 的
  扩展化会改 import 闭包与规则扫描面（`import_closure_baseline.json`、id 门牌、Python
  校验器）；每刀跑 `--only style --strict` / `--only doc --strict` 与对应定向测试。
- 生成物拆分影响 `just reflect`、CMake 唯一性闸门、SHA1 守卫与规则 JSON/C++ 对账；
  Stage 6 开始前先读生成器与规则，不可只改产物。
- 回退：按刀独立提交；Stage 1 类型拆分用适配器保证旧行为，任何一刀可单独 revert；
  Stage 6 生成物拆分若发现收益不足，按 Stage 0 读数保留中性注册面而把 OFF 强口径降级，
  需用户再拍板并更新债-242 的重开条件。

## 5. 待验证假设 / 未决点

- [ ] Stage 0：OFF 编译器/契约 `.so` 实际含哪些 training token（是否只有手写文件，
      还是包含 `pass_vocabulary` / 生成 metadata / bindings / push types）。
- [ ] 扩展注册宿主：`kdxsub_graph_contracts` vs `render_graph_features`（取决于 Stage 1
      类型下沉位置与 import 闭包读数）。
- [ ] 测试如何显式注册 training 扩展而不污染其它用例（是否需要 `resetGraphExtensions`
      仅测试用，或按 fixture 构造作用域注册对象）。
- [ ] 能力位机制：`upscaleTraining` 换成哪种中性能力（命名能力 id 注册 / 扩展声明谓词），
      以及 `RgCapability` 存储形状。
- [ ] compute pass state 校验是改为注册词表查询还是统一到 `ComputeRegistry` 条目；
      需先复核 `vkrenderer_impl.cppm` 构造期 entry 检查与 `compute_registry` 注册时机。
- [ ] `backprop` 拒绝文案与 editor service 如何保持「通用图开关」表述且不丢失可读性
      （测试是否逐字匹配旧文案）。
- [ ] `tools/lua_graph_api.py` 的数据档 lint 如何覆盖运行期注册的 training 词表，同时
      保持 `--check` 逐字节稳定（不能靠生成物里留 training 字面量）。
- [ ] 强口径 OFF 检查的机器宿主（`just gates` 某步 / `tools/checks` 规则 / 独立命令）。

## 6. 重开 / 不做边界

- 本计划不覆盖：运行期 dlopen 插件边界、`backprop` 语义改造（仍是通用图开关）、
  training 自身优化器/数据集/节点体算法变化、图编辑器运行期热插拔扩展。
- 若后续出现第二个子系统需要同类图扩展，应直接复用本扩展注册面而不是再长专用分支；
  这正是本改造的重开/验收价值。
