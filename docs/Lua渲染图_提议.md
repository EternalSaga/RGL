# Lua 描述渲染图：提议与实验计划

> 状态：**提议，未拍板，不改代码**（2026-12-09）。本文只回答两件事：
> ① Lua 能不能成为渲染图的**类型化前端**（不只是数据表）；② C++→Lua 的自动绑定
> 能不能用 `lua_cpp` 现有的 `apigen` / libclang 能力做，边界在哪。
> 实验入口与判据在 §7；不纳入当前渲染图重构的完成定义。

## 0. 一句话结论

**能。** 但要把它拆成“基础图作者化”和“特性 plan 作者化”两半，并且只自动绑定一个
**窄的图 ABI**（值类型 + 枚举 + 少数构造函数），不要把整个引擎类体系 AST 化。
`lua_cpp` 已经有 typed FFI、`Extern` 函数、`LuaFunction`/`State::call`、聚合值通道、
`Result<T,E>`、严格全局；`apigen.py` 已经用 libclang 从 C++ AST 生成类型表和 Lua stub，
并在闸里做逐字节 `check`。我们缺的是**图 ABI 本身**和**一层图 builder**，不是 VM 能力。

## 1. 现状：Lua 已经能做什么

| 层 | 现状 | 与渲染图的关系 |
|---|---|---|
| `lua_config`（`rgl/base/lua_config.cppm`） | LuaTable 数据档解析 | `configs/render_graph.lua` 的 attachments/passes 走这里；空表 = 内建图 |
| typed FFI（`physics_script` / `play_script`） | `Extern` 函数、聚合实参、`LuaFunction`、`Result`、严格全局 | 证明 Lua 可以每帧做少量类型化跨界调用，不靠字符串协议 |
| `apigen.py`（`third_party/lua_cpp/tools/ffi`） | libclang 从 C++ AST 取字段名/顺序/参数名；运行时注册表提供语义；生成类型表 + Lua stub；`check` 逐字节对账 | 自动绑定的现成地基 |
| graph ops | `RgEditOp`（8 种扁平 op）+ `RgAttachmentDesc`/`RgPassDesc` | 天然适合做小型图 IR；还没有 Lua 绑定 |

所以“Lua 只能读表”是误读：**配置层用 LuaTable，脚本层用 typed FFI**，两条都成立。

## 2. 目标形态：Lua 是图前端，C++ 是编译器和执行器

```text
Lua（类型化 builder / 数据表）
        │  RgGraphDesc + RgFeaturePlan（ops / refusal）
        ▼
C++ applyFeaturePlan → compileRenderGraph → CompiledRenderGraph
        │
        ▼
执行器 / 模块节点体 / barrier
```

硬边界：

- Lua 只产**值**（desc / ops / 参数 / 拒绝），不碰 Vulkan 句柄、不录命令、不发 barrier。
- 所有 Lua 编辑仍走 `applyFeaturePlan` / `compileRenderGraph`，不新增第二条改图路径。
- 一个特性只能有一个 plan 所有者：C++ plan 或 Lua plan；不能两边都写。
- 运行期 `/graph` 仍改 `RgGraphState`；Lua 是启动/创作期前端，写回格式另议。

## 3. 两层作者化

### 3.1 基础图：数据表或 builder

现有 `render_graph.lua` 已经能描述 attachments/passes；建议保留这条数据路线
（纯声明、易 diff），同时提供 typed builder 作为第二条写法：

```lua
local g = rg.graph()
g:add_attachment("scene_hdr", rg.kind.offscreen, rg.format.rgba16_sfloat)
g:add_attachment("swapchain", rg.kind.swapchain)
g:pass{
  name = "tonemap", kind = "drawLight", state = "tonemap",
  inputs = { rg.in("scene_hdr", rg.usage.sampleRead) },
  outputs = { rg.out("swapchain", rg.usage.colorWrite, rg.load.clear) },
}
return g:desc()
```

这里的关键不是语法，而是**类型**：`rg.kind.*` / `rg.usage.*` 来自 C++ 枚举；
`g:add_attachment` 的参数是类型化聚合；错误在调用点返回 `Result`，不是 Lua 里拼字符串
再让 C++ 二次解析。`g:desc()` 仍只是 `RgGraphDesc`，编译在 C++。

### 3.2 特性 plan：返回 ops

```lua
local function plan_velocity(desc, input)
  if not input:has_pass("light") then
    return rg.refuse("missingAnchor", "velocity", "light", "没有 deferred light")
  end
  return rg.ops{
    rg.append_attachment("velocity", rg.kind.offscreen, rg.format.rgba16_sfloat),
    rg.insert_pass_before("velocity", "light", { ... }),
    rg.redirect_input("light", "scene_hdr", "velocity", rg.usage.sampleRead),
  }
end
return { plan = plan_velocity }
```

`RgPlanInput` 只读暴露 `activeFeatures` / 参数 / 少量图查询（pass/附件是否存在）；
catalog、能力、residency、拓扑排序仍在 C++。Lua plan 与 C++ plan 返回同一个
`RgFeaturePlan`，走同一个 `applyFeaturePlan`。

## 4. 自动 C++→Lua 绑定：只绑窄 ABI

### 4.1 `lua_cpp` 已经有的

- `Extern` 自由函数 + 宿主 context（context 不进脚本签名）；
- extern 实参白名单（代码事实，`lua.ffi.cppm` 的 `supported_impl`）：`bool / int64_t /
  double / string_view`、已注册 enum、≤16B 平凡聚合（>16B 走 `Boxed`）、
  `Borrowed/Owned/Shared`、`Result<T,E>`；`LuaValue / LuaTable / LuaFunction` **不是**
  extern 实参，它们只出现在 `State::call` 的宿主→Lua 调用通道。表不跨界是设计约束，
  不是性能取舍；
- **对象模型不是这条限制的牺牲品**：`Borrowed/Owned/Shared` 让 Lua 持有宿主对象并调
  `Method`。前提「`RgEditOp` / 表 / optional / 数组不能按值跨界」只否定**数据形状**，
  不否定**对象形状**；初稿由此推出「只能自由函数」是错误结论（2026-12-10 更正，
  已落到 `GraphPlan` / `PassBuilder` / `AttachmentBuilder`）。
- `Result<T,E>` → Lua `(nil, code)`；错误永远走返回值；
- 聚合值通道：≤16B 平凡聚合走 `Aggregate`，>16B 走 `Boxed`；借用有 epoch 防护；
- `apigen.py`：libclang 从 AST 取字段名/顺序/参数名；运行时注册表 `--dump-contract`
  提供语义；生成类型表 + Lua stub；`check` 在闸里逐字节比对，缺 `sig_dump` 判红。

### 4.2 不建议做的

- 不要把 `rgl/**.cppm` 的整棵 AST 自动绑出去：`sig_dump` 只接受单个 `.hpp`，参数只有
  `-I/-std/-D`，没有 `-fmodule-file`/`-fmodule-map-file`（`sig_dump.cpp` 的入口），对含
  `import` 的 `.cppm` 不能解析；模板/重载/所有权策略也不是工具能猜的。（原稿曾把这条
  记到 lua_cpp ADR-0015 名下，ADR 里没有这条记录，已按代码现状改写。）
- 不要自动绑 `std::string` / `std::vector` 之类非平凡成员的所有权；图描述用**对象
  builder**（`Borrowed<GraphPlan>` / `Borrowed<PassBuilder>` / `Borrowed<AttachmentBuilder>`）
  逐项设置（名字/枚举/标量）。`LuaTable` 只用于配置层的数据档解析，不能作为 extern
  实参传给 builder。
- 不自动绑**整棵引擎类图**。类方法绑定只限图 plan 的 builder 三件套
  （`GraphPlan` / `PassBuilder` / `AttachmentBuilder`）：API 由
  `tools/lua_graph_plan_api.hpp` 显式声明，`apigen` 只生成绑定胶水
  （`Borrowable` + `Method`）与 `---@meta` stub；builder 的**方法体仍手写**。
  别的引擎类不进生成器。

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
  `g:insert_before` / `g:redirect_input` / `g:refuse`），C++ 按调用序累积
  `RgFeaturePlan`。每次方法调用只收标量/枚举/`string_view`。
- 句柄生命周期 = **一次 plan 调用**：借用句柄由 lua_cpp 的 epoch 管；plan 结束即失效，
  不支持跨调用保存。这样不需要进程内 id 表，也不会把 C++ 指针交给 Lua。

**绑定胶水全部生成**（用户 2026-12-10 拍板）：`apigen` 从该头生成
`rgl/scene/lua_graph_plan_bindings.gen.cppm`（`Borrowable` + `Method`，手写
`state.Method<&...>` 行 = 0）、`tools/lua/lua_graph_plan_api.lua`（`---@meta`）与
`tools/lua/lua_graph_plan_api.meta.json`（数据档 lint 元数据）；`just lua-graph-api-check`
逐字节对账。builder 的**方法体仍是手写 C++**（`lua_graph_plan_builder.cppm`）。

**字符串政策**（用户 2026-12-10 拍板，硬要求）：FFI 面的裸字符串默认 = **error**，
只有显式分类注解才放行，且每一条允许的字符串都打一条读数：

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

### 4.5 对象模型还能用到哪（Borrowed/Owned/Shared）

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

这是**所有权裁决**，不是绑定技术问题。两条路：

| 方案 | 做法 | 代价 |
|---|---|---|
| A. C++ 仍是内置图 source | Lua 只做自定义图/实验图；`deferredRenderGraphDesc` 不动 | 最稳；Lua 不能“重写内置图” |
| B. Lua 成为内置图 source | 新增一份 builtin_deferred.lua（提议名，尚未创建）返回完整 desc；C++ desc 降为测试 oracle/fallback | 选路、锚、启动顺序、图哈希都要重立；空表 = 内建图的语义要改 |

建议先做 A 的绑定实验；等 Lua builder 能逐字节复现 `deferredRenderGraphDesc` 的
`CompiledRenderGraph` 哈希，再讨论是否切到 B。切 B 时必须：

- `render_graph.lua` 增加显式 `preset = "builtin_deferred"`（或等价选路），
  不再用“空表 = 内建”；
- 图哈希/截图锚重立，不能“看起来一样”就算；
- C++ desc 只保留 oracle 或 fallback，不能两个都叫出厂图。

## 6. 与 ops 化的关系

- ReSTIR/DI 全部 ops 化是**前置工作**：桥消失后，Lua plan 才有稳定的 ops 词汇。
  **进度（2026-12-09）**：✅ 前置完成——DI（D1b）与 trace（T2）都已是显式 ops，`diffPlans` 桥与
  形状源已删，allowlist 清零。S5 可开工，但**尚未做**（Lua plan 还没有重写任何一条链）。
- 顺序：✅ C++ 显式 ops（trace）已完成 → 下一步把 ops 绑 Lua → 用 ReSTIR/DI 做第一个
  复杂链 Lua plan 实验。
- 不要在桥还在时给 Lua 开一个“调 decorateXxx”的后门；那会把终态桥又变成第二入口。

## 7. 实验计划（每步独立可停）

| 步 | 做什么 | 判据 |
|---|---|---|
| S0 | 读 `lua_cpp` 的 `apigen`/`sig_dump`/FFI 手册；确认 libclang 版本与模块 AST 限制 | 文档结论 + 已知限制清单，不改代码 |
| S1 | 手写窄 ABI + builder，让 Lua 构造一个 2-pass 图；C++ 编译 | ✅ **已完成（2026-12-09）**：`lua_graph_plan` + `test_lua_graph_plan`（6 用例 / 181 断言；预算负例真的被拦）；与 C++ plan 的图/附件表摘要逐位相同、diff 三段为空、两边都能 compile |
| S2 | 用 `apigen` 从窄头文件生成类绑定/stub；与 S1 手写版对拍 | ✅ **已完成（2026-12-10）**：`tools/lua_graph_plan_api.hpp` → `lua_graph_plan_bindings.gen.cppm` + `lua_graph_plan_api.lua` + `.meta.json`；`just lua-graph-api-check` 逐字节；摘方法/改参数名/去字符串注解各自判红 |
| S3 | 用 Lua builder 复现内建 deferred 图 | 图哈希/附件数/pass 顺序/锚与 C++ desc 一致；截图锚不变或按规程重立 |
| S4 | 把一条简单特性（velocity 或 ao_apply）的 plan 写成 Lua | 与 C++ plan 的 ops 等价；refusal 码/锚点一致；`applyFeaturePlan` 路径不分叉 |
| S5 | ReSTIR/DI ops 化后，Lua plan 重写其中一条链 | 前置已完成（T2，2026-12-09）；**S5 可开工但未做**。判据：与 C++ plan 的 ops 等价、画质/锚不变 |

读数口径：Lua 装载时间、单次 FFI 调用耗时（lua_cpp 手册实测 lua→cpp ≈ 92 ns/次，会漂
±20%，不进判据；170 ns 是旧口径，已废弃）、生成代码行数、编译时间、错误消息可读性、
`just lua-stub-check` 是否稳定。没有读数就不进生产路径。

> **W2 现状（2026-12-10，W2b 已完成）**：water 的生产 plan 已切 Lua：
>  - `RgFeaturePlanFn` 改为 `std::function`；编译器新增 `RgPlanProvider` 抽象接口，
>    不 import Lua。`compileFeatures` / `adoptFeature` / `adoptIntentSlot` 多一个可选
>    `const RgPlanProvider*`，`RgGraphAssemblyContext` 用 `shared_ptr` 保活。
>  - `LuaPlanProvider`（`lua_plan_provider` 模块）把 `LuaGraphPlanHost` 适配成 provider；
>    `main` 在 water 门开时装载 `rgl/data/water_plan.lua`，装载失败 = 拒启动，不回落 C++。
>  - builder 补了 `plan_active_feature` / `plan_patch_depth_store`；生产脚本与 C++ oracle
>    的落图摘要、水档截图 PNG 哈希都逐位相同。
>  - 一个 owner：生产表里**没有** `planWater`；C++ `planWater` 仅测试 oracle。
>
> **W0 现状**：反射已产 C++ `WaterParamsBlock`；Lua `---@meta` stub / typed setter 未接
> （没有编辑器消费者，W3 再做，不在 W0 造假绿）。

## 8. 非目标

- 不在 Lua 里碰 Vulkan 句柄、barrier、资源分配、命令录制。
- 不做整引擎 C++→Lua 自动绑定；只绑图 ABI。
- 不做运行期 Lua→`RgGraphState` 写回；这是另一条线。
- 不在现在做图优化/pass 重排；等 P5 有 profiler 读数再说。
- 不为实验保留“C++ plan + Lua plan 双写”的兼容层；一个特性只能有一个 owner。
- **不生成 shader**：Lua/编辑器只产 plan 和参数，不产 shader 文本、入口、binding 布局或
  运行时 permutation；shader 的唯一真相源是 `shaders/*.slang` + schema + 反射生成物。
  节点图若未来存在，只能是 build-time 生成器，产物入库，运行时不得再生成第二套。

## 9. 开放问题（拍板前必须回答）

1. 内置图最终是 C++ source 还是 Lua source？如果是后者，`preset` 选路怎么表达？
2. 图 builder 的句柄生命周期：一次脚本调用内有效，还是允许跨调用？跨调用就要句柄表/世代。
3. `RgGraphDesc` 里的 `std::string`/`std::vector` 用 `LuaTable` 数据档，还是 builder
   逐项传入？两者能否混用（建议不能，选一条）。
4. Lua plan 的源位置/错误行号怎么进 `RgRefusal`？
5. 热重载：图编辑在安全点重编译，资源槽/历史怎么办？先不做，但要在提议里留空位。
6. 自动生成物进不进仓？建议进仓 + `check` 闸，和 `apigen` 现有口径一致。

> 调研结论（2026-12-09）：Q2 已定 = 句柄只在一次 plan 调用内有效；Q3 已定 = builder
> 逐项传入，`LuaTable` 只用于配置层；Q4 现状 = 宿主函数抛错不带位置，需 `xpcall` +
> traceback 事后取，仍是缺口；Q5 推迟；Q6 进仓 + check。Q1 仍是 owner 决策。

## 10. 文件与命令（实验时用）

- `third_party/lua_cpp/tools/ffi/apigen.py`：类型表/stub 生成与 `check`。
- `third_party/lua_cpp/tools/ffi/sig_dump.cpp`：libclang AST 参数名。
- `tools/lua_stub.py`：RGL 侧契约三件套（header/producer/stub）与 `lua-stub-check`。
- `rgl/scene/render_graph_model.cppm`：`RgGraphDesc` / `RgEditOp` 的现行类型。
- `rgl/scene/render_graph_config.cppm`：现有 LuaTable 基础图解析。
- `rgl/scene/render_graph_feature_compiler.cppm`：plan/ops/refusal 的 C++ 契约。
- `just lua-stub` / `just lua-stub-check`：契约漂移闸。

## 11. 建议的下一步

先做 **S0 + S1**（只读调研 + 手写窄 ABI 的两 pass 图），不要一上来改
`deferredRenderGraphDesc`。S1 如果能让 Lua 图与 C++ 图的 `CompiledRenderGraph`
逐位相同，再讨论 S2 自动绑定；如果 S1 都做不到，自动绑定没有意义。

## 12. Shader 单一真相源（硬约束，2026-12-09）

> **Lua/编辑器不产 shader；shader 的唯一真相源是 Slang + 反射生成物。**
> 节点图若未来存在，只能是 build-time 生成器，产物入库，运行时不得再生成第二套。

这条边界比“Lua 能不能描述图”更重要。具体分工：

- **可以自动生成**：从 `just reflect` 的反射 manifest 生成 Lua 侧的参数 schema / typed
  setter——字段名、类型、offset、数组 stride、枚举/位域。Lua 写 CPU 侧 shadow 或 mapped
  staging，C++ 每帧批量上传。布局仍只有反射一份，Lua 不手抄 offset。
- **不许生成**：shader 文本、entry point、binding 布局、pipeline permutation。它们必须来自
  已入库的 `shaders/*.slang` + `*_schema.lua` + `RglReflection.cmake`。
- **材质编辑器的合法形态**：选已注册的 shader entry / pipeline spec、调反射参数、指定贴图/
  材质实例、选注册表里的 render state；不把节点图变成 shader 代码生成器。
- **判据**：改 shader 契约必须走 `just reflect` + 提交生成物；Lua stub 走
  `just lua-stub` / `lua-stub-check`；两边都不得出现第二份字段/偏移清单。

## 13. 第一个真实消费者：水面 v0

水面是“游戏风格”特性的理想样板：可选、可开关、需要图接线和参数，但**不需要改内核**。

- 形态：catalog 加 `water` feature；`planWater` 只发 ops（插在 opaque 之后、tonemap 之前，
  读 depth/scene color，写 `water_out` 或 redirect 消费者输入）；节点体与 water 着色器（计划名 water.slang）
  仍是模块/注册项。
- 参数：水面 UBO（水位、波速、波幅、法线强度、吸收、折射、泡沫、浅/深色）写进
  water 着色器（计划名 water.slang） 的契约 struct，`just reflect` 生成 C++/Lua 两侧；编辑器只调值，不生成 shader。
- v0 范围：先做**全屏/屏幕空间风格水**（深度重建水面 + Fresnel + 折射 scene color +
  程序化法线），不先上平面反射/SSR；等 plan/参数/编辑器闭环跑通，再加反射、泡沫、交互。
- 编辑器：加 `water` 开关、暴露反射参数、trial/commit 走 `RgGraphEditorService`；改 shader
  仍要 reload，不在本层伪装热重载。
- 验收：`just reflect` + `lua-stub-check`；plan 与 C++ golden 等价；默认/水档截图与
  `errors=0`；不改 kernel 主接口。v0 的详细任务书 → `docs/Lua渲染管线_水面试点.md`。
