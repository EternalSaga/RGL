# Lua 描述渲染图：最终形态与剩余开放项

> 状态：**已落地**（2026-12-10）。Lua 是渲染图的类型化前端，生产消费者 = 水面 plan。
> 操作层面「怎么加一个特性」→ skill `rgl-render-feature` §1.6；本文记录设计边界、已定决策与剩余开放项。

## 0. 一句话结论

落地的是**对象模型 builder**：Lua 通过 `Borrowed<GraphPlan>` / `Borrowed<PassBuilder>` /
`Borrowed<AttachmentBuilder>` 逐项设置名字、枚举和标量，产出一份 `RgFeaturePlan`（ops 或 refusal）；
C++ 负责 `applyFeaturePlan`、编译和执行。**没有采用**数据表式命令流
（`{ kind = "appendAttachment", ... }`、`rg.ops{...}`、`g:pass{...}`）。

## 1. 现状：Lua 在图上能做什么（2026-12-10）

| 层 | 现状 | 与渲染图的关系 |
|---|---|---|
| `lua_config`（`rgl/base/lua_config.cppm`） | LuaTable 数据档解析 | `configs/render_graph.lua` 的 attachments/passes 走这里；空表 = 内建图 |
| typed FFI（`physics_script` / `play_script`） | `Extern` 函数、聚合实参、`LuaFunction`、`Result`、严格全局 | 证明 Lua 可以每帧做少量类型化跨界调用，不靠字符串协议 |
| `apigen.py`（`third_party/lua_cpp/tools/ffi`） | libclang 从 C++ AST 取字段名/顺序/参数名；运行时注册表提供语义；生成类型表 + Lua stub；`check` 逐字节对账 | 自动绑定的地基 |
| graph plan 对象模型 | `graph_new()` + `GraphPlan` / `PassBuilder` / `AttachmentBuilder`；绑定胶水全部由 `apigen` 生成 | 图 plan 的最终作者化形态；生产实例 = `rgl/data/plans/water_plan.lua` |

所以“Lua 只能读表”是误读：**配置层用 LuaTable，脚本层用 typed FFI + 对象模型**，两条都成立。

## 2. 最终形态：Lua 是图前端，C++ 是编译器和执行器

```text
Lua（graph_new() 对象 builder / 基础图数据表）
        │  RgFeaturePlan（ops / refusal）
        ▼
C++ applyFeaturePlan → compileRenderGraph → CompiledRenderGraph
        │
        ▼
执行器 / 模块节点体 / barrier
```

硬边界：

- Lua 只产**值**（ops / 参数 / 拒绝），不碰 Vulkan 句柄、不录命令、不发 barrier。
- 所有 Lua 编辑仍走 `applyFeaturePlan` / `compileRenderGraph`，不新增第二条改图路径。
- 一个特性只能有一个 plan 所有者：C++ plan 或 Lua plan；不能两边都写。
- 运行期 `/graph` 仍改 `RgGraphState`；Lua 是启动/创作期前端，写回格式未定。

## 3. 两层作者化

### 3.1 基础图：数据表

`configs/render_graph.lua` 用数据表描述 attachments/passes；空表 = 内建 deferred 图（显式选路）。
没有采用 builder 式的基础图写法。

### 3.2 特性 plan：对象 builder（最终形态）

摘自 `rgl/data/plans/water_plan.lua`（生产 plan）：

```lua
local g = graph_new()
local att = g:new_attachment(rg.name.water_out, rg.kind.offscreen, rg.format.rgba16_sfloat)
att:storage_image(true)
g:append(att)
local pass = g:new_pass(rg.name.water, rg.pass.compute)
pass:state(rg.state.water):workgroup(8, 8, 1):size_from(rg.name.water_out)
pass:input(rg.name.scene_hdr, rg.usage.sampleRead)
pass:output(rg.name.water_out, rg.usage.storageImageWrite, rg.load.clear, rg.store.store)
g:insert_before(pass, rg.name.tonemap)
local old = g:color_input(rg.name.tonemap)
g:redirect_input(rg.name.tonemap, old, rg.name.water_out, rg.usage.sampleRead)
```

`RgPlanInput` 只读暴露 activeFeatures / 参数 / 少量图查询（`has_pass`、`has_attachment`、
`color_input`、`pass_count`）；catalog、能力、residency、拓扑排序仍在 C++。Lua plan 与 C++ plan 返回同一个
`RgFeaturePlan`，走同一个 `applyFeaturePlan`。门开但脚本装载失败 = 拒启动，不回落 C++。

## 4. C++→Lua 绑定：只绑窄 ABI（对象模型）

### 4.1 `lua_cpp` 已经有的

- `Extern` 自由函数 + 宿主 context（context 不进脚本签名）；
- extern 实参白名单（代码事实，`lua.ffi.cppm` 的 `supported_impl`）：`bool / int64_t /
  double / string_view`、已注册 enum、≤16B 平凡聚合（>16B 走 `Boxed`）、
  `Borrowed/Owned/Shared`、`Result<T,E>`；`LuaValue / LuaTable / LuaFunction` **不是**
  extern 实参，它们只出现在 `State::call` 的宿主→Lua 调用通道。表不跨界是设计约束，
  不是性能取舍；
- **数据形状不能跨界 ≠ 只能自由函数**：`Borrowed/Owned/Shared` 让 Lua 持有宿主对象并调
  `Method`。图 plan 已落到 `GraphPlan` / `PassBuilder` / `AttachmentBuilder`。
- `Result<T,E>` → Lua `(nil, code)`；错误永远走返回值；
- 聚合值通道：≤16B 平凡聚合走 `Aggregate`，>16B 走 `Boxed`；借用有 epoch 防护；
- `apigen.py`：libclang 从 AST 取字段名/顺序/参数名；运行时注册表 `--dump-contract`
  提供语义；生成类型表 + Lua stub；`check` 在闸里逐字节比对，缺 `sig_dump` 判红。

### 4.2 不绑整棵引擎 AST

- `sig_dump` 只接受单个 `.hpp`，参数只有 `-I/-std/-D`，没有 `-fmodule-file`/`-fmodule-map-file`
  （`sig_dump.cpp` 的入口），对含 `import` 的 `.cppm` 不能解析；模板/重载/所有权策略也不是
  工具能猜的。
- 不自动绑 `std::string` / `std::vector` 之类非平凡成员的所有权；图描述用对象 builder 逐项
  设置（名字/枚举/标量）。`LuaTable` 只用于配置层的数据档解析，不能作为 extern 实参传给 builder。
- 类方法绑定只限图 plan 的 builder 三件套（`GraphPlan` / `PassBuilder` / `AttachmentBuilder`）：
  API 由 `tools/lua_graph_plan_api.hpp` 显式声明，`apigen` 只生成绑定胶水
  （`Borrowable` + `Method`）与 `---@meta` stub；builder 的**方法体仍手写**。别的引擎类不进生成器。

### 4.3 图 ABI（已落地：`tools/lua_graph_plan_api.hpp`）

窄头文件住在 `tools/`（不是 `rgl/`：风格闸禁 `rgl/` 下的 `.hpp`；同类先例 =
`physics_script_api.hpp` / `play_script_api.hpp`）。**只给生成器读，不被引擎 include**。

- 枚举：`RgAttachmentKind`、`RgUsage`、`RgPassKind`、`RgLoadOp`、`RgStoreOp`、
  `RgRefusalCode`、`PlanLookupError`。脚本侧一律 `Scalar<Enum>` + `rg.*` 常量，
  **不许**用字符串拼枚举（`"compute"` / `"sampleRead"` / `"clear"`）。
- **不要**给 `RgEditOp` / `RgPassDesc` / `RgAttachmentDesc` 做 POD 视图：它们含
  `std::string` / `std::vector` / `std::optional`，不是平凡类型，不能跨 FFI；名字作为
  方法实参的 `string_view` 传入，但必须来自生成常量（`rg.name/state/feature/draw/...`）
  或显式 `external-id`，裸字面量由数据档 lint 判红。
- 宿主侧 builder：`Borrowable<GraphPlan>` / `Borrowable<PassBuilder>` /
  `Borrowable<AttachmentBuilder>` + `Method`（`g:new_pass` / `pass:output` /
  `g:insert_before` / `g:redirect_input` / `g:refuse` 等），C++ 按调用序累积
  `RgFeaturePlan`。每次方法调用只收标量/枚举/`string_view`。
- 句柄生命周期 = **一次 plan 调用**：借用句柄由 lua_cpp 的 epoch 管；plan 结束即失效，
  不支持跨调用保存。这样不需要进程内 id 表，也不会把 C++ 指针交给 Lua。
- 绑定胶水全部生成：`apigen` 从窄头生成
  `rgl/scene/lua_graph_plan_bindings.gen.cppm`（`Borrowable` + `Method`，手写
  `state.Method<&...>` 行 = 0）、`tools/lua/lua_graph_plan_api.lua`（`---@meta`）与
  `tools/lua/lua_graph_plan_api.meta.json`（数据档 lint 元数据）；`just lua-graph-api-check`
  逐字节对账。

**字符串政策**（硬要求）：FFI 面的裸字符串默认 = **error**，只有显式分类注解才放行，
且每一条允许的字符串都打一条读数：

- `@ffi string:freeform`：人类可读文本（日志/错误消息/UI 标签），无机器语义；
- `@ffi string:path`：文件系统路径；
- `@ffi string:external-id <来源>`：外部不透明标识（资产名/场景名/自定义图名），点明来源；
  已知特性 id 不属于这一类——它们有 C++ 目录来源，用下面的 identifier；
- `@ffi string:identifier <常量>`：有限词表标识符。`rg.<表>` = 生成的常量表，
  其它值必须是真实存在的 C++ `k*` 常量（闸核）。

已知的 pass/附件/state/format/feature/draw 名不许手打：prelude 从 C++ 单一来源
（`k*Name` 常量、`kAllPassStates`/`kComputePassStates`、格式表、特性目录 `.id`、
`kAllDrawSources`）生成 `rg.name.*` / `rg.state.*` / `rg.format.*` / `rg.feature.*` /
`rg.draw.*`；`rgl/data/*.lua` 的 builder 调用里字符串字面量必须命中这些表
（`just lua-graph-api-check` 的 lint 判据）。

### 4.4 自动绑定的判据（已落地）

1. libclang 对窄头里的 class / method / const / 返回 / 参数名能稳定给出（`sig_dump` 已认
   `CXXMethod`；前向声明正上方不许有注释，否则 clang 会把重声明注释合并到定义）；
2. `apigen bind` 生成的 `Borrowable/Owned/Shared + Method` 与手写版逐字节/逐方法对拍；
3. `---@meta` 类/方法 stub 与 AST 参数名 / arity 对账；
4. 生成物进 `just lua-graph-api-check`：改头文件、删方法、改参数名、改 catalog id
   不重生成都必须红；
5. 字符串政策 `--strict-strings`：未分类裸字符串、枚举写成字符串、标识符不在生成表
   都必须红；合法 `freeform/path/external-id` 只留读数；
6. 生成代码体积/编译时间可接受；模块 AST 仍走窄头，不直接绑 `.cppm`。

### 4.5 对象模型后续用途（Borrowed/Owned/Shared）

**数据不能跨界 ≠ 只能自由函数。** 三档句柄把“对象形状”的 API 保下来了：

| 档位 | 用途 | 现状 / 后续 |
|---|---|---|
| `Borrowed<T>` | 宿主拥有、零拷贝、epoch 管生命周期；可调 `Method` | 已用于 `GraphPlan` / `PassBuilder` / `AttachmentBuilder`；后续 `ParamBlock` / `Transaction` / 数组视图 |
| `Owned<T>` | VM 拥有、`close`/`__gc` 确定性释放 | 后续：Lua 创建并保留的参数块、数组容器、plan 对象 |
| `Shared<T>` | C++/Lua 共主、引用计数 | 后续：编辑器服务、材质实例、跨帧图会话 |
| `Result<T,E>` / 空 `Borrowed` | 失败 / 缺失，不跨 `optional` | 已用于 `color_input` 等 |

真正的边界只剩两条：**表/函数不能当 extern 实参；非平凡 struct 不能按值跨界。**
数组用 `Owned/Borrowed<Array>` + `length/get/set`，不把 Lua 表塞进 C++；参数块用
typed setter，不按字符串名字查字段。

## 5. 内置图要不要改成 Lua

这是**所有权裁决**，不是绑定技术问题，目前仍未拍板。两条路：

| 方案 | 做法 | 代价 |
|---|---|---|
| A. C++ 仍是内置图 source（现状） | Lua 只做自定义图/特性 plan；`deferredRenderGraphDesc` 不动 | 最稳；Lua 不能“重写内置图” |
| B. Lua 成为内置图 source | 新增一份内置图 Lua 描述（提议名 builtin_deferred.lua，尚未创建）返回完整 desc；C++ desc 降为测试 oracle/fallback | 选路、锚、启动顺序、图哈希都要重立；空表 = 内建图的语义要改 |

切 B 时必须：

- `render_graph.lua` 增加显式 `preset = "builtin_deferred"`（或等价选路），
  不再用“空表 = 内建”；
- 图哈希/截图锚重立，不能“看起来一样”就算；
- C++ desc 只保留 oracle 或 fallback，不能两个都叫出厂图。

## 6. 与 ops 化的关系

- ReSTIR/DI 全部 ops 化是**前置工作**：桥消失后，Lua plan 才有稳定的 ops 词汇。
  **前置已完成（2026-12-09）**：DI（D1b）与 trace（T2）都已是显式 ops，`diffPlans` 桥与
  形状源已删，allowlist 清零。S5 可开工，但**尚未做**（Lua plan 还没有重写任何一条链）。
- 不要在桥还在时给 Lua 开一个“调 decorateXxx”的后门；那会把终态桥又变成第二入口。

## 7. 实验阶梯与进度

| 步 | 做什么 | 状态 |
|---|---|---|
| S0 | 读 `lua_cpp` 的 `apigen`/`sig_dump`/FFI 手册，确认限制 | ✅ 调研完成 |
| S1 | 手写窄 ABI + builder，让 Lua 构造一个 2-pass 图；C++ 编译 | ✅ 2026-12-09：`lua_graph_plan` + `test_lua_graph_plan`（6 用例 / 181 断言）；与 C++ plan 的摘要逐位相同 |
| S2 | `apigen` 从窄头生成绑定/stub；与 S1 手写版对拍 | ✅ 2026-12-10：绑定全生成，`just lua-graph-api-check` 逐字节 |
| S3 | 用 Lua builder 复现内建 deferred 图 | ✅ 2026-12-12：9 附件 + 5 pass 摘要逐位相同；补 `append_pass`；查询改为 apply 工作副本 |
| S4 | 把一条简单特性（velocity 或 ao_apply）的 plan 写成 Lua | ✅ 2026-12-12：ao_apply；补 `swapchain_color_consumer` |
| S5 | ReSTIR/DI ops 化后，Lua plan 重写其中一条链 | ✅ 2026-12-12：rtgi.di；两档 dynamic_tlas 落图摘要逐位相同，拒绝面同轴 |
| W2b | 水面生产 plan 切 Lua | ✅ 2026-12-10：`water_plan.lua` 生产，C++ `planWater` 仅 oracle |
| Q7 | 已注册条目名进 Lua 词表（`rg.entry.*`） | ✅ 2026-12-12：`entry_state` 只认 `rg.entry`；词表从 `builtinRuntimeResourcePlan` 派生 |
| W3 | 参数块接进 Lua（读侧） | ✅ 2026-12-12：`param_number/bool/text` 读 `RgPlanInput::params`；water schema + `builtinIntent` 种值；编辑器写侧仍推迟 |

S5 的额外产出（2026-12-12）：

- `rg.name` 原来漏了 G-buffer 通道名：它们住叶子模块 `gbuffer_contract.cppm`，而词表生成器
  只扫 `render_graph_contracts`。生成器补扫该模块后 `gbuffer_normal` 等才可用。
- 新原语（都从 C++ 单一来源转发，不在 Lua 侧重算）：`deferred_light`（`rgDeferredLightIndex`）、
  `has_gbuffer_contract`（`rgGBufferContractHeld`）、`depth_source`（前驱 depth 写者名）、
  `has_input`；`input_ops`（显式 load/store）与 `resident`（AS/buffer 附件）。
- 提交 blit 的 pass 名（`rtgi_di_commit_*`）不是 `k*Name` 常量，Lua 只能写字面量；S5 的判据是
  落图等价，所以先这样。生产化前要么把它们变成常量，要么给一条表驱动的 op。
- 顺手修了 S4 留下的两个真 UAF：`color_input` / `swapchain_color_consumer` 返回的
  `string_view` 指向 `planView()` 的局部副本。现在名字先拷进 `GraphPlan::scratchName`。

S3 的额外产出（2026-12-12）：

- `append_pass` 是第一条缺口：ops 词汇里本来就有 `appendPass`，Lua 入口没有。
- 查询此前在 builder 里自己模拟插入顺序与改道重放（第二套 apply 语义）；现在统一成
  「把当前 ops 交给 `applyFeaturePlan` 算一份工作副本再查」，计划求值只在安全点，代价可忽略。
- 读边 `load/store` 由 builder 显式写 `load/store`：编译器不消费这两格，但图摘要含它们。
- lua_cpp 是 **0-based 方言**（`third_party/lua_cpp/DIALECT.md`）：数组构造器首元素是
  `t[0]`、`#t` 也按方言口径。S3 脚本按字面量逐条写，不用 `for i = 1, #t`。

读数口径：Lua 装载时间、单次 FFI 调用耗时（lua_cpp 手册实测 lua→cpp ≈ 92 ns/次，会漂
±20%，不进判据）、生成代码行数、编译时间、错误消息可读性、`just lua-stub-check` 是否稳定。
没有读数就不进生产路径。

## 8. 非目标

- 不在 Lua 里碰 Vulkan 句柄、barrier、资源分配、命令录制。
- 不做整引擎 C++→Lua 自动绑定；只绑图 ABI。
- 不做运行期 Lua→`RgGraphState` 写回；这是另一条线。
- 不在现在做图优化/pass 重排；等 P5 有 profiler 读数再说。
- 不为实验保留“C++ plan + Lua plan 双写”的兼容层；一个特性只能有一个 owner。
- **不生成 shader**：Lua/编辑器只产 plan 和参数，不产 shader 文本、入口、binding 布局或
  运行时 permutation；shader 的唯一真相源是 `shaders/*.slang` + schema + 反射生成物。
  节点图若未来存在，只能是 build-time 生成器，产物入库，运行时不得再生成第二套。

## 9. 开放问题

已定：

- Q2 句柄生命周期 = 一次 plan 调用内有效（不支持跨调用）。
- Q3 `RgGraphDesc` 的非平凡字段 = builder 逐项传入，`LuaTable` 只用于配置层。
- Q6 生成物进仓 + `check` 闸。

仍开放：

1. Q1 内置图最终是 C++ source 还是 Lua source？如果是后者，`preset` 选路怎么表达？（owner 决策）
2. Q4 Lua plan 的源位置/错误行号怎么进 `RgRefusal`？现状 = 宿主函数抛错不带位置，
   需 `xpcall` + traceback 事后取，仍是缺口。
3. Q5 热重载：图编辑在安全点重编译，资源槽/历史怎么办？先不做，留空位。
4. Q7 shader 条目选择：pass 的 shader 身份 = `state` + `entryState`（条目名），不是 SPV 路径。
   `entryState` 的变体名（`tonemap_ssr` / `taa_ssr` / `contact_shadow_rt` …）不在 `rg.state`
   词表里，Lua 现在选不到。合法补法 = 把**已注册条目名**生成成 `rg.entry.*`，仍不开放裸 SPV。

## 10. 文件与命令

- `tools/lua_graph_plan_api.hpp`：窄 API 头（绑定与字符串分类的单一来源）。
- `tools/lua_graph_api.py`：Knodax 侧生成入口（`just lua-graph-api`）。
- `third_party/lua_cpp/tools/ffi/apigen.py`：类型表/stub/bind 生成与 `check`。
- `third_party/lua_cpp/tools/ffi/sig_dump.cpp`：libclang AST 参数名 + class/method。
- `tools/lua_stub.py`：Knodax 侧契约三件套（header/producer/stub）与 `lua-stub-check`。
- `rgl/scene/lua_graph_plan.cppm` / `lua_graph_plan_builder.cppm` / `lua_graph_plan_impl.cppm`：
  Lua 宿主与对象 builder 方法体。
- `rgl/scene/lua_plan_provider.cppm`：`RgPlanProvider` 适配（不 import Lua 的抽象在编译器侧）。
- `rgl/scene/render_graph_model.cppm`：`RgGraphDesc` / `RgEditOp` 的现行类型。
- `rgl/scene/render_graph_config.cppm`：LuaTable 基础图解析。
- `rgl/scene/render_graph_feature_compiler.cppm`：plan/ops/refusal 的 C++ 契约。
- `rgl/data/plans/water_plan.lua`：生产 Lua plan 模板。
- `just lua-graph-api` / `just lua-graph-api-check` / `just lua-stub` / `just lua-stub-check`。

## 11. 下一步

S3/S4/S5 已完成，Q7 与 W3 读侧也已完成。后续小项：Q4 的错误位置、
W3 写侧（编辑器面板 + trial/commit）、W4（水面接后处理链头部插入）。

## 12. Shader 单一真相源（硬约束）

> **Lua/编辑器不产 shader；shader 的唯一真相源是 Slang + 反射生成物。**
> 节点图若未来存在，只能是 build-time 生成器，产物入库，运行时不得再生成第二套。

具体分工：

- **可以自动生成**：从 `just reflect` 的反射 manifest 生成 Lua 侧的参数 schema / typed
  setter——字段名、类型、offset、数组 stride、枚举/位域。Lua 写 CPU 侧 shadow 或 mapped
  staging，C++ 每帧批量上传。布局仍只有反射一份，Lua 不手抄 offset。
- **不许生成**：shader 文本、entry point、binding 布局、pipeline permutation。它们必须来自
  已入库的 `shaders/*.slang` + `*_schema.lua` + `RglReflection.cmake`。
- **材质编辑器的合法形态**：选已注册的 shader entry / pipeline spec、调反射参数、指定贴图/
  材质实例、选注册表里的 render state；不把节点图变成 shader 代码生成器。
- **判据**：改 shader 契约必须走 `just reflect` + 提交生成物；Lua stub 走
  `just lua-stub` / `lua-stub-check`；两边都不得出现第二份字段/偏移清单。

### 12.1 实现族开放的四层边界（2026-12-12 拍板）

用户裁决：**④ 运行期 shader 否决；③ 构建期注册是边界，已经足够**。先做 ① + ②。

| 层 | 形态 | 新 shader 真相源？ | 裁决 |
|---|---|---|---|
| ① 选条目 | Lua 从已注册条目名里选 `entryState`（`rg.entry.*`，Q7） | 无 | **做** |
| ② 传参数 | 反射 manifest → Lua typed setter（W3） | 无 | **做** |
| ③ 构建期注册 | 一份 Slang + schema + 反射产物入库，Lua 按名字引用 | 有，但构建期、入库、过反射 | 边界，暂不扩 |
| ④ 运行期 SPV/源码 | Lua 交文件路径或 shader 文本 | 运行期第二套 | **否决** |

④ 的理由不是保守：图编译器的安全链建立在「SPV 声明了哪些 binding，图就必须声明对应的边」
这条机器对账上（`check_shader_deps.py` 的 R1/R5/R6/R7、`bakeBindingMappings`）。运行期塞任意
SPV = barrier 推导、描述符布局、entry point、DEP 闭包全部没有出处，还会造出第二套 shader
真相源。

开放与否的判据：**变化只影响风格/场景观感，还是引擎语义？** 前者可以开放实现族（水面、材质、
后处理风格），后者不开放（light / geometry / tonemap 的语义）。基础光照 operation 仍关闭。

③ 的形态（将来真需要时）：自定义 operation = 在构建期注册一个**带 schema 的 kernel**，
不是运行期 JIT；组合发生在算子层，扩展发生在注册层。

## 13. 第一个真实消费者：水面 v0（已落地）

水面是“游戏风格”特性的样板：可选、可开关、需要图接线和参数，但不改内核。

- 生产 plan = `rgl/data/plans/water_plan.lua`（W2b）；C++ `planWater` 只留测试 oracle，
  生产静态表里没有它。节点体与 water 着色器仍是模块/注册项。
- v0 形状：只读 `scene_hdr` + depth，插在 tonemap 前，并 redirect tonemap 的色输入；
  与 TAA/FSR/SSR/ao_apply 互斥（水面尚未接后处理链），违反 = 结构化 invalidEdit、启动期拒图。
- 参数：水面 UBO（水位、波速、波幅、法线强度、吸收、折射、泡沫、浅/深色）写进 water 着色器
  契约 struct，`just reflect` 生成 C++/Lua 两侧；编辑器只调值，不生成 shader。
  **W3 现状（2026-12-12）**：读侧已接——`water` 节点参数（标量，默认值取自 `WaterTuning`）
  由 `builtinIntent` 种进图状态，Lua plan 用 `param_number/bool/text` 读 `RgPlanInput::params`；
  水面 plan 已用它拒绝 shader 会静默吞掉的组合。`WaterParamsBlock` 的 `---@meta` stub 与
  编辑器写侧仍待 W3 后续（没有编辑器消费者，先不做装饰性产物）。
- 后续：平面反射/SSR、泡沫、交互（W4 起）。
- 详细任务书 → `docs/Lua渲染管线_水面试点.md`。
