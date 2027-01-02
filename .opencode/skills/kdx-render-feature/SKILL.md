---
name: kdx-render-feature
description: 给 Knodax 渲染图添加或修改东西——先裁决住哪一层（内建固定 base / Lua 自定义图 / catalog + plan/ops 特性 / 图外工作 / 启动期），再按资源、barrier、图编译/执行、测试门禁逐项接线；Lua plan 现在走 Borrowed 对象 builder + apigen 生成绑定。触发词：加渲染特性、新 pass、plan/ops、catalog、RgImplementationDesc、providesPasses、providesAttachments、RgPlanInput、compileFeatures、图编辑、渲染图、render_graph.lua、自定义图、Lua 图、Lua plan、water_plan、upscale_own_plan、upscale_train_plan、训练图、LuaPlanProvider、apigen bind、Borrowed builder、字符串政策、加附件、加 buffer、加 AS、resident、offgraph、RTGI、SSR、TAA、FSR、阴影、水面。
---

# 给渲染图加特性

先选形态，再写代码。选错形态的代价不是“多写几行”，而是**同一条东西有两个来源**：
装饰器改真实图、plan 改副本、执行器又按配置猜一次——三份判据里坏一份，画面只是“看起来不对”。

## 0. 先裁决：这东西该住哪一层

Knodax 现在是**三层**，不要混：

1. **基础图（base desc）**：Lua plan 图源——`plan base`（引擎内置，如 `builtin_deferred.lua`）
   或 `plan stylized`（游戏专属风格化图）。只放拓扑和所有图都需要的固定 base 通道（含无条件
   shadow base）；**不是特性开关层**。C++ `deferredRenderGraphDesc` / `buildShadowBasePasses`
   只留测试 oracle，不再做生产图源/回落。
2. **特性层**：catalog + plan/ops + `RgGraphState`。带开关、要运行期编辑、要能力/前置裁决的
   东西住这里；生产特性只能走这里（Lua 生产 plan 角色 = `plan render`）。
3. **执行/图外层**：执行器 + 模块节点体 + `RgGraphNode`/`OffGraphSync`。图外逐帧工作、
   启动期烘焙住这里。

开工前先回答四个问题，按顺序落：

| 你加的是 | 实现位置 | 常见错法 |
|---|---|---|
| 基础拓扑实验 / 自定义 pass / 变体 | Lua `plan base` / `plan stylized` 脚本 + `configs/render_graph.lua` 显式 `preset` / `graph` 选路 | 直接改 C++ oracle desc、空表隐式内建、或把实验 pass 塞进特性层 |
| 所有图都需要的固定 base pass | `kdx/data/plans/base/*.lua`（含无条件 shadow base）经同一 `GraphPlan` 落图；base finalize 只剩 reserved 附件注入 | 给它 catalog + plan 假装可关；或在 C++ `finalizeBaseGraph` 偷偷加拓扑 |
| 带开关、运行期可切、要能力/前置裁决的特性 | catalog + plan/ops + `RgGraphState`（`plan render`） | 直接改 base 脚本 / 新写 `decorateXxx` |
| 逐帧图外工作 / 启动期烘焙 | `RgOffGraphWorkDecl` + `OffGraphSync` / startup module | 塞进 plan 假装图内 pass |

### 0.1 Lua 基础图：显式选路，空表/缺文件不是“内建”

- `configs/render_graph.lua` 只有两种合法形态：`return { preset = "builtin_deferred" }`（`plan base`，
  `kdx/data/plans/base/<preset>.lua`）或 `return { graph = "stylized/<name>" }`（`plan stylized`，
  `kdx/data/plans/stylized/<name>.lua`）。空表 / 缺文件 / 旧 `attachments`/`passes` 数据表 /
  `variant` / 未知键 / 双键 = 启动期结构化拒绝，**不回落 C++ 基图**。
- 三类图 plan 角色（`kdx/lua_roles.lua` 单源，`just lua-roles` 生成）：
  `plan base`（内置基础图）、`plan stylized`（游戏专属风格化图）、`plan render`（特性/前向/训练 plan）。
  `LuaGraphPlanHost::load(path, expectedRole, error)` 按用途传期望角色；错角色/缺头拒绝。
- `kdx/data/plans/base/builtin_deferred.lua` 从空图用 builder 声明 deferred + clear 值 + shadow
  级联（级联数/图集大小/格式/视口由 `RgPlanInput::params` 从 C++ 单源注入，Lua 不抄公式）。
  **clear 值必须显式写**（G-buffer/ao 清黑）；图/附件表哈希当前不含 `clear.*`，测试要逐字段比对。
- **白名单/目录 base 名字**：`builtinFeatureCatalog()` 不再抄 C++ base 名单；装配时由
  `fillCatalogBaseNames` 从本次实际求值的 base desc 派生（provenance / `/graph/catalog` 同源）。
- **运行期重编译/“热更新”口径**：只要求**特效语义层级的图组合/排布**——特效开关、目录
  `after`/`before` 次序、插入/改道/替换节点，经既有 `RgGraphEditorService` trial/commit →
  `DynamicRenderGraph::recompile` → Renderer 安全点；base/stylized/feature plan 每次
  `assembleGraph` 按当前 `RgGraphState` 重新求值（不缓存启动图），失败保留旧 committed 图。
  **不要求**脚本源 watcher/热替换（属 Lua 脚本/工具通道，另有债-241）。
- **训练/推断单开关 `backprop`**：`RgGraphState` / `RgPlanInput` 的 `bool backprop` 由现有
  `trainingActive`（声明 training 子系统 + `training.lua enabled`）唯一种入；Lua 用
  `g:backprop()` 读取；false=推断剪掉 loss/adjoint pass 与训练附件，true=训练反向。运行期切换
  目前由编辑服务按 `notRuntimeEditable` 明确拒绝（训练资源/plan provider 只在启动期装配）。
- 运行期 `/graph` 改的是 `RgGraphState`，**不写回 Lua**；别在 Lua 和 state 之间造第二条真相源。
- 🔴 `lua_cpp` 不是“只能读 `LuaTable`”：配置层只是它的数据档用法。**数据形状不能跨界
  ≠ 只能自由函数**：`Borrowed` / `Owned` / `Shared` 让 Lua 持有宿主对象并调 `Method`。
  图 plan 已走对象模型（`Borrowed<GraphPlan>` / `Borrowed<PassBuilder>` /
  `Borrowed<AttachmentBuilder>` + `Scalar<Enum>` + 生成常量），不要退化成
  `{ kind = "appendAttachment", ... }` 或 `plan_append_attachment("water_out", "offscreen")`
  的字符串命令流。字符串表只适合纯数据档/序列化。
- 绑定胶水**全部生成**：窄 API 头 `tools/lua_graph_plan_api.hpp` → `apigen bind` →
  `kdx/scene/lua_plan/lua_graph_plan_bindings.gen.cppm` + `tools/lua/lua_graph_plan_api.lua` +
  `.meta.json`；手写 `state.Method` 行应为 0。`just lua-graph-api-check` 已进
  `tools-check` = `gates`。
- **裸字符串默认 = error**（`Freeform/Path/ExternalId/Identifier` 四类显式注解放行，
  合法字符串仍打读数）；已知 pass/附件/state/feature/draw 名必须用
  `rg.name/state/feature/draw` 生成常量，枚举必须 `Scalar<Enum>`。
  阶段 3 P2 后格式改强类型：`new_attachment(name, kind)` 不带 format 字符串，用
  `AttachmentBuilder:image_format(rg.image_format.*)` / `depth_format(rg.depth_format.*)`；
  旧 `rg.format` 已删。尺寸用不透明 `ExtentSpec` 工厂 `rg.extent.*`；视图落图用
  `rg.view.*` + `g:materialize_image/buffer/adjoint_image`；句柄用 `ImageId`/`BufferId`/`PassId`
  （`find_*` 返回 `Result`，句柄版连边优先）。完整设计边界 → `git:docs/Lua渲染图_提议 §4/§7`。

### 0.2 “一股脑加 C++”的边界

- 图源统一 Lua 后，**C++ 保留图编译器、资源/条令与检查规则，不保留 C++ 图 owner**。
  `deferredRenderGraphDesc` / `buildShadowBasePasses` 只能是测试 oracle；生产基图改
  `kdx/data/plans/base/*.lua`，风格化图走 `plan stylized`。生产特性加在 catalog/plan/ops。
- 只有“所有图都有、且没有合法关闭形态”的 base 通道才进 base plan；`finalizeBaseGraph` 只留
  非拓扑的 reserved 附件注入，不再偷偷加 pass/附件。
- 若一份东西要“先试试自定义图能不能表达”，先用 Lua 做实验；实验转正时再迁进 base
  （固定 pass）或 catalog（可开关特性），不要两步一起做。
- 新的内置 base pass 必须能回答：为什么必须所有图都有？为什么不能由特性 plan 表达？
  答不出就还在实验层，先放 Lua 特性/风格化图。

## 0.3 形态分类（基础图裁决之后）

| 形态 | 例子 | 实现位置 | 判据 |
|---|---|---|---|
| **image-only 后处理/全屏** | velocity、SSR、TAA、ao_apply、picking、highlight | catalog 登记 + `RgFeaturePlan` 的 ops | 生产路径只经 `applyFeaturePlan`；形状/schema 等价；次序矩阵 |
| **复杂链 plan（形状分区）** | RTGI trace、ReSTIR DI | catalog + `RgFeaturePlan` 的 ops；形状住 `render_graph_feature_compiler_plans_rtgi*.cppm` | 真实 desc 只由 apply 改；plan-only 形状 golden；门矩阵 |
| **无条件 base pass** | shadow（csm/pcss/evssm 的行为档） | `plan base` 脚本（如 `builtin_deferred.lua`）里声明；无开关/无特性 plan | 图形状逐位不变；四档 smoke；与 C++ oracle 逐字段含 clear 对拍 |
| **图外逐帧工作** | GPU culling、TLAS refit、IZB、EVSSM、FSR 上采样 | `RgOffGraphWorkDecl` + `OffGraphSync` 边 | `checkCoverage` + `checkEmission`；写资源有账本 |
| **buffer/AS 资源** | DI 灯 buffer、`scene_tlas`、previous TLAS ring | 资源注册 + 图附件声明（`resident` 视情况）+ 图外读写申报 | 资源名注册在编译图之前；写有 barrier 后继 |
| **启动期/离线** | RTGI bake/probe、资产上传 | 启动期模块，不进帧图 | 不进 `drawFrame` 命令流 |

不确定时先问 owner。不要为了“看起来统一”新造 pass kind / 第二套 descriptor 绑定 / 第二条改图入口。

### 0.4 渲染图不变量（重构收敛，改图前先对）

1. **拓扑与 image 附件状态只走一条来路**：base plan 求值 → `RgGraphDesc` → feature plan/ops → `compileFeatures` → `compileRenderGraph` → `CompiledRenderGraph`；特性编辑不直接改 desc，每次安全点按当前 state 重新求值（不缓存启动图）。
2. **基础图构造不是特性编辑**：`plan base` / `plan stylized` 经同一个 `GraphPlan` builder + `applyFeaturePlan` 求值（含无条件 shadow base）；再经非拓扑 base finalize（reserved 附件注入）；不进 `compileFeatures`，也不得伪装成“可开关特性”。C++ 基图函数只留 oracle。
3. **图拥有资源声明与生命周期意图，池负责分配，模块拥有节点体**：buffer / AS 的 kind、读写边、`resident`/`transient`、期望 barrier 由图声明承载；实际分配归池；compute 节点体 / readback 归模块；barrier 终态 = 图产计划、执行器发。
4. **稳定逻辑槽位是硬约束**：`RenderTargetCache` 槽号、已烘焙 binding、history、图外消费者不参与别名；别名只换底层物理资源（`VK_IMAGE_CREATE_ALIAS_BIT`），image 先于 buffer/AS。
5. **不支持 = 结构化拒绝**：`RgRefusal` 是唯一“这张图接不了”的表达；不许 warn + 继续跑。
6. **生产型 `decorate*Pass` 零入口终态**（`production_decorator_checks`）：不要新造装饰器或第二编辑路径；真实 desc 只由 `applyFeaturePlan` 改。
7. **图外工作必须显式**：每项图外工作有 `RgOffGraphWorkDecl` + `OffGraphSync` 边/应发次数；不许把同步藏进某个装饰器或模块的副作用里。
8. **不做 big-bang**：每步都能独立过 `just gates`、都能回滚到上一步。

## 1. 加一个 image-only 特性（最短路径）

### 1.1 常量与附件名

- 名字、格式、pass 名放进 `kdx/scene/render_graph/render_graph_contracts.cppm`（或该特性自己的契约头），
  不要在 catalog / plan / 执行器各写一份字面量。
- 图附件 kind 默认 `offscreen`；只有 swapchain/depth 等真正特殊的才换 kind。
- 附件尺寸/格式由 `RenderTargetCache::ensure*` 在装配期落槽；图里只写名字。
- `resident` 只给 buffer/AS（图外生产、图内只读）；image 不要设 `resident`（编译期拒）。

### 1.2 catalog 登记

`kdx/scene/render_graph/render_graph_features_catalog.cppm` 加一条 `RgImplementationDesc`：

- `id`：实现名（`ssr`、`aa.taa`、`ao_apply`…），不是显示名。
- `implementationSlot`：属于哪个语义组；正交特性留空。
- `executionMode`：图内 pass = `graphPass`；图外工作 = `offGraphWork`；vendor/独立 CB = `external`；
  启动期 = `startupBake`。
- `switchCost`：hot / graph / device / reload；运行期能不能切由它和 `runtimeEditable` 共同决定。
- `requiresFeatures`：图内前置（例 `aa.fsr` 要 `velocity`）；不满足由 resolver/`computeFeatureActivation` 拒绝。
- `requiresCapabilities`：设备/装配事实（rayTracing、accelerationStructure、rtgiBake…）。
- `requiresResidency`：运行期切换前必须已在场的常驻资源（`RgResidencyKey`）。
- `providesPasses` / `providesAttachments` / `providesAttachmentPrefixes`：**这个实现真的会产出的东西**。
  少报 = 落图时“未申报的 pass/附件”被拒；多报 = 资源表指向不存在的东西。
- `after` / `before`：只写**必要的次序约束**；实际拓扑由 `checkAdoptionOrder`/拓扑序算，不靠手写插入顺序。
- 行为性档（shadow.csm/pcss）填 `structural=false` + `shadowMode`；它们没有 plan。

### 1.3 plan 函数

在 `render_graph_feature_compiler_plans.cppm`（或 `_plans_rtgi.cppm`）写：

```cpp
RgFeaturePlan planXxx(const RgGraphDesc& desc, const RgPlanInput& input);
```

硬规则：

- **纯函数**：只读 `desc`，返回 `RgFeaturePlan{ops}` 或 `RgFeaturePlan{refusal}`；不原地改图。
- 不读 `RuntimeConfig`、不读全局门；分支门只读 `input.activeFeatures`（它已经是前置闭包后的生效集）。
- 锚点用**名字/state 常量**，不用下标；锚点必须恰好命中一个 pass，缺/多都返回结构化拒绝。
- 用现成 `RgEditOpKind`：`appendAttachment`、`insertPassBefore/After`、`appendPass`、`redirectInput`、
  `appendInput`、`patchStoreOp`、`replacePassIdentity`。表达不了 = 先讨论扩 op，不要绕过 apply 直接改图。
- `redirectInput` 只改图上的输入名；**真正读哪张图由管线条目烘死的 heap 槽决定**。两边必须由同一个
  图事实选择（FSR + `ao_apply` 的黑图事故就是这里：`ssr_applied` 槽无条件常驻，条目按槽存在选，
  而图上 `ao_apply` 读 `scene_hdr`）。改这类链路时，把“图输入名”和“烘槽选择”写成同一个布尔/同一个查询。
- 幂等：形状源可能在同一张 desc 上跑两次（重编译/trial）；重复 append 前先查名字。
- 完成后在 `featurePlanFunction` 里注册 id → plan。
- `RgFeaturePlanFn` 现在是 `std::function`（2026-12-10），`featurePlanFunction(id, provider)`
  先问 provider 再查静态 C++ 表；`compileFeatures` / `adoptFeature` / `adoptIntentSlot`
  多一个可选 `const RgPlanProvider*`，`RgGraphAssemblyContext::planProvider` 用 shared_ptr
  保活。C++ plan 仍可直接返回函数指针（隐式转换）。

### 1.4 落图与撤回

- 生产路径只有 `applyFeaturePlan` / `adoptFeature`（`render_graph.cppm` / `_impl.cppm`）。
- 图编辑服务、trial、commit 也走同一条；`/decorate` 是 DEBUG-ONLY，不是第二条生产路径。
- 撤回测试：同一 intent 换回 off，图应回到基线；附件/资源仍可常驻（S4.5），但 pass/边必须消失。

### 1.5 pass、state、管线条目

- pass 的 `state` 必须在 `pass_vocabulary` 里有名字，并在 `ShaderRegistry` / `main_scene` 里有条目；
  否则构造期抛（这是有意的 fail-fast）。
- 全屏 post pass：`RgPassKind::drawLight` + 对应 state；条目色输入/采样槽在 `main_scene` 烘死。
- 图内 compute：`RgPassKind::compute`；节点体实现 `ComputePassBody`，`ownsDispatch()==true` 时自己录
  dispatch + buffer/AS barrier，执行器不再代发。
- blit/readback：用 `RgPassKind::blit` 或既有 compute 体，不要新造“半渲染半拷贝”的 pass。

### 1.6 Lua plan（对象 builder；生产案例 = 水面 / 自家上采样前向 / 训练 loss+反向）

生产 plan 当前仍允许 C++ 存量（一个特性一个 owner，不能 C++/Lua 双写）；**长期方向（2027-01-01
用户确认）= 剩余 C++ 特性 plan 也逐步迁 Lua 装配**，不急、按改动热点/消费者逐族迁，不做
big-bang；新增/改动到的特性优先直接写 Lua plan。已迁 Lua 生产的：`builtin_deferred.lua`（base）、
`upscale_own_plan.lua`（`aa.fsr` 前向 8 pass）、`upscale_train_plan.lua`（`upscale.train`
loss+反向，l2/l2_temporal 两形态）、`water_plan.lua`、`vfx_plan.lua`；存量 C++ 生产 plan
（26 个 feature id：RTGI/DI/SSR/TAA/阴影/材质/debug 等，详见 `docs/数学视图_规范.md` §6）
迁完一处就从生产静态表移除该 owner（测试 oracle 可留）。Lua plan 在装载/每次重建图安全点
执行（不逐帧），有 2M 指令预算与结构化 `RgRefusal`；装载失败 = 拒启动不回落 C++。

接线顺序：

1. catalog 仍照 §1.2 登记（`providesPasses` / `providesAttachments` 不变）。
2. 要用到的 pass/附件/state/format/feature/draw 名先进 C++ 单一来源
   （`k*Name`、`kAllPassStates` / `kComputePassStates`、格式表、特性目录 `.id`、
   `kAllDrawSources`），再跑 `just lua-graph-api` 生成 `rg.*` 常量。
3. 写 `kdx/data/plans/<feature>_plan.lua`（模板 = `kdx/data/plans/water_plan.lua`，
   复杂链参考 `upscale_train_plan.lua`）：
   顶层只定义函数 + `return { plan = plan }`；用对象 builder，不写字符串命令流。

```lua
local function plan()
  local g = graph_new()
  if g:active_feature(rg.feature.aa_taa) then
    g:refuse(rg.refusal.invalidEdit, "xxx")
    return
  end
  local att = g:new_attachment(rg.name.xxx_out, rg.kind.offscreen)
  att:image_format(rg.image_format.rgba16_sfloat):storage_image(true)
  att:storage_image(true)
  g:append(att)
  local pass = g:new_pass(rg.name.xxx, rg.pass.compute)
  pass:state(rg.state.xxx):workgroup(8, 8, 1):size_from(rg.name.xxx_out)
  pass:input(rg.name.scene_hdr, rg.usage.sampleRead)
  pass:output(rg.name.xxx_out, rg.usage.storageImageWrite, rg.load.clear, rg.store.store)
  g:insert_before(pass, rg.name.tonemap)
  local old = g:color_input(rg.name.tonemap)
  if old == nil then
    g:refuse(rg.refusal.missingRole, "tonemap 没有色输入")
    return
  end
  g:redirect_input(rg.name.tonemap, old, rg.name.xxx_out, rg.usage.sampleRead)
end
return { plan = plan }
```

4. `main` 用 `LuaPlanProvider` 装载（`kdx/data/plans/<feature>_plan.lua`，角色 `plan render`），挂到
   `RgGraphAssemblyContext::planProvider`；provider 用 `shared_ptr` 随 seed 保活。base/stylized
   图源另由 `RgGraphAssemblyContext::basePlanProvider`（`LuaBasePlanProvider`）按
   `RgGraphState::preset` 每次 `assembleGraph` 重新求值；脚本装载/求值失败 = 结构化拒绝，
   **不回落 C++**。`main_graph.cppm::loadPlanProvider` 已按 feature id 装载多张（一个 feature
   一台 host，D 批起支持）：`aa.fsr`→`upscale_own_plan.lua`、`upscale.train`→`upscale_train_plan.lua`
   （仅训练子系统声明且激活）、`water`→`water_plan.lua`、`vfx`→`vfx_plan.lua`；新特性在这张门表
   加一条 `loadOne("id", "file")` 即可，不需要新 loader。
5. 生产静态表里**移除**同一个 feature 的 C++ plan；C++ `planXxx` 只留测试 oracle。
6. 测试：Lua plan 与 C++ oracle 落图哈希/diff 相同；数据档 lint 无裸字面量；
   门开/关截图；`just lua-graph-api-check` 绿。
7. 生成/修改 API 头或词表后必须跑 `just lua-graph-api` 并提交生成物；手写
   `state.Method` 行 = 0，否则 `lua-graph-api-check` 红。

**Shader 单一真相源（硬约束）**：Lua/编辑器**不产 shader**——不生成 shader 文本、entry point、
binding 布局或 pipeline permutation；唯一真相源 = `shaders/*.slang` + schema + `just reflect`
生成物。可自动生成的只有反射 manifest 派生的 Lua 参数 schema/typed setter（字段/偏移仍只有反射
一份，Lua 不手抄 offset）；节点图若未来存在，只能是 build-time 生成器、产物入库，运行时不得再
生成第二套。
四层边界（2026-12-12 拍板）：① 选已注册条目（`rg.entry.*`）做；② 传参数（反射 → typed setter）做；
③ 构建期注册一份带 schema 的 kernel = 边界，暂不扩（组合在算子层、扩展在注册层，不是运行期 JIT）；
④ 运行期交 SPV / shader 源码 = **否决**（图编译器安全链建立在「SPV 声明的 binding ↔ 图声明的边」
机器对账上：`check_shader_deps.py` R1/R5/R6/R7、`bakeBindingMappings`；运行期 SPV 让 barrier 推导、
描述符布局、entry point、DEP 闭包全无出处，还会造第二套真相源）。开放判据 = 变化只影响**风格/场景
观感**还是**引擎语义**；后者（light / geometry / tonemap）不开放，基础光照 operation 仍关闭。

## 2. 复杂链 plan（ReSTIR GI trace / ReSTIR DI 显式 ops）

> 2026-12-09 起 legacy 动态 RTGI 生产段（`rtgi_trace` / `rtgi_skynee` / `rtgi_temporal` /
> `rtgi_history_fix`）已退役；`rtgi.realtime` 开 = **ReSTIR 生产段 + 共享 à-trous/上采样/denoise
> 尾**。本节讲的是 ReSTIR GI / DI 的 plan，不是旧 trace 臂。

- `planRtgiTrace` 直接产出显式 `RgEditOp`（T1 起；旧桥与形状源已随 T2 删除）：附件住
  `render_graph_feature_compiler_plans_rtgi_attach.cppm`、pass 接线住 `..._passes.cppm`、
  denoise 尾与分通道折点住 `..._denoise.cppm`、编排与拒绝面住 `..._rtgi.cppm`。真实 desc 只由
  `applyFeaturePlan` 改。形状 golden = `tests/test_render_graph_feature_rtgi_plan.cppm`。
- `planRtgiDi` 同样直接产出显式 `RgEditOp`（D1b，2026-12-09）：`decorateRtgiDiPass` 与
  `render_graph:decorate_di` 已删。
- 生产型 `decorateXxx` 已全部退场（T2，2026-12-09 清空 allowlist）：
  `PRODUCTION_DECORATOR_ALLOWLIST` 是空的，规则是「零入口终态」；不要为了让检查过而新造装饰器。
- 新增形状 = 往现有 plan 分区发 `RgEditOp`（或按职责新开分区）；不要再造 `decorate*Pass` 形状源。
- `rtgi.restir_spatial` / `rtgi.denoise_shape` / `rtgi.denoise_split_tail` 仍是 ReSTIR 的可选分支门；
  `rtgi.restir` / `rtgi.sky_nee` / `rtgi.history_fix` 键已删除，不要再写。
- 验收：plan-only 形状 golden（op 计数 / 附件份数 / pass 顺序 / 关键边 / commit 表）、门矩阵、
  撤回、`just rtgi-gate-on` 锚；共享尾/消费者边不能被生产段改动带偏。

## 3. buffer / AS 资源

### 3.1 注册（编译图之前）

- buffer：`registerBufferAttachment(name, [] { return bytes; })`；字节表的唯一真相源是 owner 给的函数。
- AS：`registerAccelerationStructure(name)`；句柄/地址仍归 owner（`RtAssembly` / `RtgiBake`）。
- 执行器按名解析句柄：`registerBufferHandle(name, VkBuffer)`，同名覆盖；未注册 = 明确 error，不静默跳过。
- 注册点必须在 `compileRenderGraph` 之前（图编译是拒绝面消费者）；句柄可在后端装配后、首帧前注册。

### 3.2 图附件声明

- buffer/AS 用 `RgAttachmentDesc{name, kind, resident}`；`resident=true` = 图外生产、图内只读，
  读前置豁免。当前 `transient` 还没有实现，不要发明 lifetime 字段。
- AS 用法只有三档：
  - `asRead`：只准出现在 compute pass 的 inputs（ray query）。
  - `asBuildWrite`：只准出现在图外工作项的 writes（TLAS build/refit）。
  - `asCopyWrite`：只准出现在图外工作项的 writes（previous TLAS ring 的 clone）。
- 同一个 AS 可以同时有 build 写、copy 写、多个读者；启动期 `checkAccelerationStructureCoverage`
  要求每个 AS 附件至少一个读者，动态写必须申报。
- 上一帧 TLAS ring 是一个逻辑 resident AS 名（`scene_tlas_prev`），物理 2 槽由 owner 轮换；
  图不解释 push constant 的槽选择。

### 3.3 barrier 归属（别发第二份）

- **image 布局链**：图产 `RgPassPlan::barriers`，执行器发。
- **AS build → 首个 `asRead` 读者**：图产 `RgMemoryBarrierPlan`，执行器发。
- **DI 灯 buffer copy → 首个 `storageRead` 读者**：图产 `RgBufferBarrierPlan`，执行器按名解析句柄发。
- **其余 buffer/AS 边**：模块经 `OffGraphSync::emit` 发，边表 `RgSyncEdgeId` + `expectedPerFrame` +
  帧末 `checkEmission`。新增一条边 = 边表加行 + 归属模块发一次 + 单测钉死；只加行不发/只发不加行都红。
- 跨帧、图插不进去的边（build→copy、copy reader、实例数组 host write、scratch 复用）继续归模块；
  不要为了“统一”把一条命令拆到两个发射点。

## 4. 图外工作

- 申报 `RgOffGraphWorkDecl{name, anchor, reads, writes}`：
  - anchor = `framePrologue` 或 `beforePass`（passKind + state）；锚点必须恰好一个 pass。
  - `mayBeAbsent` 只给条件工作项（债-128）；`framePrologue + mayBeAbsent` 无意义，build 会拒。
  - reads/writes 只写**跨模块可见**的资源（已注册 buffer/AS）。实例数组、scratch、IZB 私有
    head/nodes、EVSSM 私有矩图不要申报——申报了只是假账。
- 门位：`Renderer::offGraphGateActive(name)` 必须加一条“门与输入”的规则；在册却无规则 = 帧末出声。
- 覆盖：`OffGraphSchedule::checkCoverage` 查“门开 ⟺ 录过”；`OffGraphSync::checkEmission` 查“实发 vs 应发”。
- 应发次数在构造期 `expectCount` 覆写，不要在录制期自己出题自己答。
- 新增写资源时，启动期 barrier 账本（`buildBarrierLedger` / `RgOffGraphWriteCoverage`）必须能查到
  它的后继边；否则拒启动。帧末 `checkOffGraphWriteEmission` 要求证明边真的发过（AS build 还要求
  图内存屏障计数）。

## 5. 测试与门禁（缺一条都别算完）

| 要测什么 | 住哪 |
|---|---|
| plan 形状 / ops 逐字段 / 拒绝码 | `tests/test_render_graph_feature_compiler.cppm`、`tests/test_render_graph.cppm` |
| 目录 resolves / provides / 能力门 | `tests/test_render_graph_features.cppm` 一类 |
| 次序矩阵（after/before、锚点歧义） | `tests/test_render_graph_order.cppm` |
| 装配（compiled graph、附件数、barrier 计划、AS/buffer 账本） | `tests/test_render_graph_assembly.cppm` |
| base/stylized 选路、base plan↔oracle（含 clear）、特效组合重编译、`backprop` | `tests/test_render_graph_base_plan.cppm`、`tests/test_lua_graph_plan.cppm` |
| 资源注册 / 句柄 / 物化 barrier | `tests/test_attachment_buffer.cppm` |
| 图外边表 / 应发次数 / 帧末判据 | `tests/test_offgraph_sync.cppm` |
| 生命周期 / P4a 读数 | `tests/test_render_graph_lifetime.cppm` |

每条行为判据都要有**阳性锚点**（能红）和**反向用例**（换错位置/错 mask 时红）。变异测试至少：
删派生 → 红；锚到错 pass → 红；mask 对调 → 红；恢复 → 重编绿。

命令（仓库根）：

```sh
just build
just test
just checks --strict          # 词表 / 生产装饰器 / doc / 风格
just gates                    # build → test → tools-check → checks --strict → rtgi-gate-on → velocity-check
just smoke --aa fsr           # 画面特性改动：至少跑一个真实帧；FSR 档现在应当是正常画面
just shot --name xxx          # 需要看图时
just reflect                  # 改 shader 契约/schema 时
just lua-graph-api           # 改 tools/lua_graph_plan_api.hpp 或图词表后重新生成绑定/stub
just lua-graph-api-check     # 进 tools-check = gates（逐字节 + 注解 + 数据档 lint）
just lua-roles-check         # 改 kdx/lua_roles.lua 或角色文档后校验生成物/角色/路径
just shot --config-base qa/configs/water_proc  # Lua plan 特性的真实帧
```

- 别用 `just gates 2>&1 | grep 全绿` 判绿：管道会把失败吞成退出码 0。
- 画面特性必须看真实帧；单测只证明图和命令的形状，不证明画面对。
- 性能数字绑机器：先 `hostname`，读 `docs/机器档案/`，跨机先复测再比较。
- 改 shader 契约 / schema / 模板后提交生成物（`just reflect`）。

## 5.5 运行期编辑（S5）

- 生产编辑只有一条路：`RgGraphEditorService` 的 `submitState` / `trial` / `commit`；REST 入口在
  `kdx/frame/debug/debug_rpc_graph*.cppm`。`/decorate` 是 DEBUG-ONLY，不是第二条生产改图路径。
- 内核无历史：undo = 重新提交上一份 `RgGraphState`；trial 在副本上 `adoptFeature`，成功才 commit。
- 图编辑的安全点 = 帧边界 drain；不要在渲染录制中途改图/重建资源。
- **热更新边界**：只做特效语义层级的组合/排布重编译（开关、after/before 次序、插入/改道）；
  trial/commit 失败或坏选路保留旧 committed 图；`basePlanProvider` 每次 `assembleGraph` 重求值
  base plan，不缓存启动图。不做脚本源 watcher/热替换。`backprop` 运行期切换目前按
  `notRuntimeEditable` 拒绝。
- 第二个消费者出现再抽通用 mailbox / ring；现在不要把一条 ticket 通道泛化成总线。
- 新增可变参数：值类型 + `RgNodeParamSchema` + 生效档（hot/graph/device/reload）；热改字段清单
  由 `source_checks` 的每帧热重载覆盖检查管，不要手写第二份名单。

## 6. 常见失效形态

1. **provides 少报**：plan 插了 pass/附件，catalog 没申报 → 落图拒绝（正确）；不要靠“先落图再补申报”。
2. **字面量漂移**：pass 名/state 名/附件名在 plan、catalog、执行器各写一份 → 用契约常量。
3. **锚点歧义**：`before`/`after` 只写意图；锚点命中 0/多 = 结构化拒绝，不要 warn+继续。
4. **同 pass 读写**：同一附件在一条 pass 同时读/写会被拒；拆 pass 或换资源。
5. **读前置**：非 resident 附件被读之前必须已有写者；resident 才豁免。
6. **描述符烘槽与图输入不一致**：改 `redirectInput` 时同步改条目绑定的 heap 槽，且由同一个图事实选择。
7. **plan 读配置**：plan 只吃 `RgPlanInput`；配置在装配层解析成 activeFeatures / 参数。
8. **双份 barrier**：图已经产的边（AS build→读者、DI buffer copy→读者）不要在模块再发一次；
   `OffGraphSync` 只留模块自己发的边。
9. **私有资源进申报**：`RgOffGraphWorkDecl` 只收跨模块可见的 buffer/AS；私有 scratch 不进账本。
10. **只跑单测不看帧**：图绿、命令数绿，画面可能仍是黑/白（FSR + ao_apply 就是这样被发现的）。
11. **Lua plan 写裸字符串 / 枚举字符串**：`lua-graph-api-check` 会红；用 `rg.name/state/
    format/feature/draw` + `rg.usage/...`，不要 `plan_append_attachment("water_out",
    "offscreen")` 或 `pass:state("water")` 手打。
12. **C++ plan 和 Lua provider 同时拥有一个 feature**：两个 plan owner；生产静态表必须移除
    同 id 的 C++ plan，C++ 只留测试 oracle。
13. **provider 生命周期短于装配**：`RgGraphAssemblyContext::planProvider` 必须是 shared_ptr
    并随 seed/编辑器服务保活；临时对象会在编辑器重编译时悬空。
14. **prelude 枚举常量用裸整数**：Lua 侧会报 "RgPassKind expected, got number"；必须走
    `rg_kind/rg_pass/...` 包装器（生成器已处理，别手写第二份 prelude）。
15. **拿图/附件表哈希当 clear 等价锚**：当前摘要不含 `clear.*`；G-buffer/ao 清黑必须显式写
    `clear_color/clear_depth` 并在测试里逐字段比对，否则默认 0.1 灰会静默漏过。
16. **空表/缺文件当内建图**：已废弃；必须显式 `preset` / `graph = "stylized/<name>"`，失败不回落 C++。
17. **把基图结果缓存成启动常量**：`base/stylized/feature plan` 每次 `assembleGraph` 逐次求值；
    失败保留旧 committed 图，不能半改或回落 oracle。

## 7. 文件地图

| 职责 | 文件 |
|---|---|
| 特性描述 / 目录 / 能力 / residency | `kdx/scene/render_graph/render_graph_features.cppm`、`render_graph_features_catalog.cppm` |
| plan 函数 / ops / apply | `render_graph_feature_compiler.cppm`、`_impl.cppm`、`render_graph_feature_compiler_plans*.cppm` |
| 图模型 / 编译 / 外部锚点 | `render_graph_model.cppm`、`render_graph.cppm`、`render_graph_impl.cppm`、`render_graph_external.cppm` |
| 装配 / base plan 求值 / finalize / 账本 | `render_graph_assembly.cppm`、`_impl.cppm`、`render_graph_assembly_base.cppm`、`render_graph_builtin.cppm`（oracle） |
| 图选路 / 角色 / base provider | `render_graph_config.cppm`、`_impl.cppm`、`kdx/lua_roles.lua`、`lua_plan_provider.cppm`（`LuaBasePlanProvider`） |
| RTGI 形状（显式 plan 分区） | `render_graph_feature_compiler_plans_rtgi.cppm`、`_plans_rtgi_attach.cppm`、`_plans_rtgi_passes.cppm`、`_plans_rtgi_denoise.cppm` |
| 资源名 / 字节表 / 句柄表 | `render_graph_contracts.cppm`、`render_graph_buffers.cppm` |
| 图外工作申报 / 同步边 | `kdx/scene/render_graph/offgraph_contract.cppm`、`kdx/gfx/sync/offgraph_sync.cppm`、`offgraph_sync_edges.cppm` |
| 执行器 / 图外编舞 | `kdx/frame/renderer/vkrenderer_passrec.cppm`、`vkrenderer.cppm`、`vkrenderer_offgraph*.cppm` |
| 管线条目 / 装配层 | `kdx/app/runtime/main_scene.cppm`、`main_impl.cppm`、`main_graph.cppm` |
| Lua plan 宿主 / 对象 builder | `kdx/scene/lua_plan/lua_graph_plan.cppm`、`lua_graph_plan_builder.cppm`、`lua_graph_plan_impl.cppm`、`lua_plan_provider.cppm`（脚本整读走 `kdx/base/core/file_io.cppm` 的 `readText`——原 lua_script_source 模块已随 IO 收口删除） |
| Lua plan 生成器 / 生成物 | `tools/lua_graph_plan_api.hpp`、`tools/lua_graph_api.py`、`kdx/scene/lua_plan/lua_graph_plan_bindings.gen.cppm`、`lua_graph_vocabulary.gen.cppm`、`tools/lua/lua_graph_plan_api.lua` |
| 生产 Lua plan | `kdx/data/plans/{upscale_own,upscale_train,water,vfx}_plan.lua`（`plan render`；新特性照 `water_plan.lua` 写，复杂链参考 `upscale_train_plan.lua`）；`kdx/data/plans/base/*.lua`（`plan base`，如 `builtin_deferred.lua`）；`kdx/data/plans/stylized/*.lua`（`plan stylized`） |
| shader 契约 | `kdx/shaders/*.slang`、`just reflect` 生成物、`docs/风格检查规则.md` |

## 8. 一句话验收

形状对（plan/ops 与 golden）、拒绝对（缺锚点/缺资源/错序都结构化拒）、次序对（目录边 + 矩阵）、
真实帧对（smoke/截图）、门禁绿（`just gates` 六步逐条取退出码）。只做到其中一条，不算加完特性。

若走 Lua plan：再加三条——Lua 与 C++ oracle 的落图摘要/截图逐位相同；生产静态表里没有
同一个 feature 的 C++ plan（一个 owner）；`just lua-graph-api-check` 绿且数据档没有裸标识符。
