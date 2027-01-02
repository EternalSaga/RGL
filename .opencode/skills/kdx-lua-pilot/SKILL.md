---
name: kdx-lua-pilot
description: Knodax 的 Lua 用法手册——判断一份数据/逻辑该不该用 Lua、什么时候用（逻辑级控制器、场景编排、配置、数据表）什么时候不要用（逐实体热循环、引擎规则、设备/资源生命周期），以及怎么加一个 Lua 脚本宿主（physics_script / play_script 模板）、怎么做纯数据 table 的序列化/反序列化/修改（lua.data / lua.data_embed）：typed FFI、extern context、严格全局、LuaFunction、契约 stub、无头探针、测试与验收。触发词：Lua 控制器、游戏逻辑用 Lua、play_script、physics_script、FFI 宿主、extern context、严格全局、LuaFunction、State::call、apigen、Lua stub、lua-stub-check、数据档外置、判据表搬 Lua、脚本 system、Lua 化、评估脚本化、热重载、指令预算、table 序列化、table 反序列化、lua.data、lua.data_embed、parse_data_source、emit_data_source、from_embed、手拼 Lua 表、编辑器 doc 序列化。只在「要不要用 Lua / 加 Lua 宿主 / 搬数据或逻辑 / 读写或序列化数据表 / 评估边界」时读；只改配置值、读配置、写 shader、建普通模块、写单测时不要读。
---

# Knodax Lua 手册（从数据试点到玩法控制器）

一句话：**Lua 适合「逻辑级、每帧少量跨界调用」的编排；C++ 适合批量 kernel、引擎规则和生命周期。**
不是「逻辑不能写 Lua」，也不是「什么都搬 Lua」——分界线是**每帧跨界次数**和**事实归属**。

## 语言硬事实：lua_cpp 不是标准 Lua，先读这两条

1. **一切索引 0-based。** `t[0]` 是首元素；`#t`、`string.sub/find`、`select`、错误行/列
   全按 0-based 口径（规范 → `third_party/lua_cpp/DIALECT.md`）。写 `for i = 1, #t`
   会漏掉首元素、多走一格。
2. **严格 local/global：每个名字必须显式归属。** 局部要 `local`，全局要先 `global x`
   声明；裸 `x = 1` 或直接读未声明的 `x` = **编译错误**（`variable 'x' not declared`，
   ADR-0011）。唯一例外 = 当前真的装上的 stdlib 全局（`print` / `pairs` / `string` …，
   名单从 VM 推导）与宿主注册的 extern。`_G.x = 1` 这类表索引写不受影响。
   辅助函数一律 `local function`，脚本顶层只写 `local` + `return { ... }`。

## 0. 现状（2027-01-01）

- 配置层：`lua_config`（`kdx/base/config/lua_config.cppm`）已全量跑 lua_cpp；VM 求值后经
  `lua.data_embed::from_embed` 深拷贝到 `lua.data` 纯数据值树，配置句柄不再自造一份值树拷贝。
- 纯数据 table 读写：`lua.data`（值模型 / 反序列化 / 修改 / 规范化序列化）+ `lua.data_embed`
  （VM 值 ↔ 数据值树的显式深拷贝桥）。已接消费方：`project_create`（新项目骨架全部由值树
  `emit_data_source` 写出）、`mesh_cell_map_io::toLuaSource`（CellMap doc 由值树规范化写出）。
  手写 Lua 表字符串/转义/浮点格式化一律不再新长。
- 渲染图 / 可微训练图（**另一条轨**，不走 typed FFI 脚本 system）：图源统一 Lua plan
  （债-240 已拍板），三类角色（`kdx/lua_roles.lua` 单源 + `just lua-roles`）：
  - `plan base`：`kdx/data/plans/base/*.lua`（如 `builtin_deferred.lua`，内置基础图含无条件 shadow）；
  - `plan stylized`：`kdx/data/plans/stylized/*.lua`（游戏专属风格化图）；
  - `plan render`：`kdx/data/plans/*.lua` 特性/前向/训练 plan（`upscale_own_plan.lua`、
    `upscale_train_plan.lua`、`water_plan.lua`、`vfx_plan.lua`）。
  `LuaGraphPlanHost::load(path, expectedRole, error)` 按用途传期望角色；`LuaBasePlanProvider`
  按 `RgGraphState::preset` 供 base/stylized 源，每次 `assembleGraph` 重新求值（不缓存启动图）；
  `LuaPlanProvider` 按 feature id 持多台 host（`plan render`），门开装载、失败不回落 C++。
  `configs/render_graph.lua` 只显式选路：`return { preset = "builtin_deferred" }` 或
  `return { graph = "stylized/<name>" }`；空表/缺文件/旧 `attachments`/`passes` 数据表 = 结构化拒绝。
  图 plan 只产 `RgEditOp`，**装配/图编辑安全点求值、不逐帧**；有 2M 指令预算
  （`lua_graph_plan_impl.cppm`）、结构化 `RgRefusal` 拒绝、生成词表/绑定 + stub 逐字节对账。
  运行期“热更新”口径 = 特效语义层级的图组合/排布重编译（`RgGraphEditorService` trial/commit →
  `DynamicRenderGraph::recompile`），不监视/热替换脚本源（属另一通道，债-241）。
  图级 `backprop` 单开关（由 `trainingActive` 唯一种入，Lua 用 `g:backprop()` 读）控制训练
  反向子图是否生成；默认推断剪掉训练节点/附件，运行期切换明确 `notRuntimeEditable` 拒绝。
  长期方向（2027-01-01 确认）：剩余 26 个仍由 C++ plan 装配的内置特性（RTGI/DI/SSR/TAA/阴影/
  材质/debug 等，清单 → `docs/数学视图_规范.md` §6）也逐步迁 Lua owner，不急、按改动热点
  逐个迁，不 big-bang。
  训练图另有 `tests/test_training_graph.cppm`、base/选路/重编译有
  `tests/test_render_graph_base_plan.cppm` 等判据。设计边界（Lua 只管图拓扑；GT 上传/逐帧
  dispatch/host 优化器仍在 C++） → `docs/上采样可微训练_规范.md` §3.10。
- typed FFI 两个真实消费者（**脚本 system 入口**轨）：
  - `physics_script`（kdxscene）：物理演示，`on_start` 建世界、`on_frame` 编排投/推/重置。
  - `play_script`（kdxgame）：村庄试玩控制器，每帧读输入/格子、写 `Transform`/`AnimationState`；
    走格、朝向、E 开箱的决策全在 `kdx/data/scripts/play_demo.lua`。
- 契约：`just lua-stub` / `just lua-stub-check` 同时校验 physics/play 两份 FFI
  （各自 `tools/*_api.hpp` + producer + `tools/lua/*_api.lua`）；
  图 plan 走 `just lua-graph-api` / `just lua-graph-api-check`（进 gates）。
- 还没做（仅脚本 system 轨）：play 热重载（跨帧状态归属未定）、三个脚本 system 的每帧指令预算、
  C++ so 的 unload/reload；physics 热重载只覆盖解析期（`on_start` 失败是单向门）。全部 → 债-237。
- 完整读数 → `git:docs/lua_cpp_试点报告.md`；玩法落地面 → `docs/编辑器通用设计.md` §3.4；
  长期分层 → `docs/脚本长期规划.md`。

## 1. 先判：用 Lua 还是 C++

| 场景 | 用哪个 | 理由 |
|---|---|---|
| 配置/数据表（判据、CLI、测试数据） | Lua 数据档 | 改数据零重编；逐字节输出能证明只搬家 |
| 逻辑级控制器（每帧一次/每系统一次，FFI 个位数） | Lua 脚本 | play controller 已验证：输入、格子查询、写位姿/动画、开箱 |
| 场景生成/编排（on_start 摆世界，之后引擎接管） | Lua 脚本 | physics_demo 已验证 |
| 逐实体热循环（每个 entity 每帧跨界） | C++ 批量 kernel | 跨界比批量慢两个数量级；Lua 只发批量调用 |
| 引擎规则/数据结构（CellMap 通行、派生列、ECS 组件） | C++ | 两份真相；脚本只查询，不重抄语义 |
| 设备/资源/生命周期（Vulkan、窗口、刚体世界、State 所有权） | C++ | 不在脚本边界 |
| 需要每帧指令预算/恶意脚本隔离 | 先别上 Lua | 预算层已在（`State::set_budget` + `budget_tripped`），但三个脚本 system 都没接，只有配置装载与图 plan 接 → 债-237 |
| 只在启动时读一次的纯配置 | `lua_config`，不是脚本宿主 | 不需要 VM 句柄/每帧调用 |

**判据一句话**：如果这条逻辑错了只影响手感/关卡，且每帧跨界次数是个位数 → Lua；
如果它错了会影响引擎状态/性能/资源寿命，或每个 entity 都要跨界 → C++。

## 1.5 数据表读写：`lua.data` / `lua.data_embed`

**先选入口，别混用：**

| 情形 | 入口 | 为什么 |
|---|---|---|
| 读/改/写**纯数据** Lua 源码（配置档、项目清单、编辑器 doc、工具数据档） | `import lua.data`：`parse_data_source` / `emit_data_source` + `Value`/`Table` | 不建 VM、不执行、有显式上限；拒绝函数/表达式/语句，错误带 0-based `chunk:line:col` 或 `$.path` |
| 已经用 VM 求值出的任意 Lua table（允许表达式/算术，或要指令/内存上限） | `import lua.data_embed`：`from_embed(const embed::LuaValue&)` / `to_embed(State&, const Value&)` | 显式深拷贝桥；函数/userdata/线程/表键等不可表示值带路径报错，不静默丢字段 |
| Knodax 现有配置装载入口（`scene.lua`/`runtime.lua` 等，允许 `1+2` 表达式） | `lua_config`（`kdx/base/config/lua_config.cppm`） | 内部仍是 `lua.embed` VM 求值 + `from_embed` 落到 `lua.data` 值树；`LuaValue/LuaTable` 是值树视图（0-based） |
| `.lua` 逻辑脚本（函数/闭包/控制器） | 文本 + `lua.embed`（脚本宿主 / 外部编辑器） | 脚本不是数据表，绝不走 `lua.data` 序列化再写出 |

**数据模型与确定性（实现 = `third_party/lua_cpp/src/data/`）：**

- `Value` = `Nil/Bool/Integer/Number/String/Table`；`Table` 把位置数组与显式映射分开保存
  （数组保序、映射保插入序）；重复键**后写覆盖**。
- `emit_data_source` 默认：`return ` 开头、固定 4 空格缩进、LF、无尾随空白、末尾换行；
  空表写 `{}`；浮点用最短往返并补 `.0`（保住 `1.0`/`-0.0`）；NaN/Inf 默认拒绝；
  字符串固定转义、UTF-8 原样；**注释与原作者排版不保留**。
- 修改 API：`Table::get/set/find/erase/append/add/insert/erase_array/entries/array` +
  `find_path/set_path/erase_path/get_bool/get_integer/get_number/get_string/get_table`；
  失败返回 `expected` 且不留下半修改状态。读已有子表用 `find`（`get` 返回拷贝）。
- 解析上限 `ParseLimits`：`max_source_bytes` / `max_depth` / `max_entries` /
  `max_string_bytes`（0 = 该上限关闭）；超限点名。
- 可选 `EmitOptions`：`sort_keys`、`trailing_newline`、`include_return`、
  `allow_non_finite`、`max_depth`。

**Knodax 侧纪律：**

- **不要手拼 Lua 表字符串**（`fmt::format(R"(return { ... })")`、`out += "key = "`、自写
  `luaQuote`/double 格式化）：引号/控制字符/最短往返/`-0.0`/缩进会各处分叉。构造
  `lua::data::Value`/`Table` 后调用 `emit_data_source`；需要自定义布局的 schema writer
  也至少复用 `lua.data` 的标量规则（当前 CellMap/project_create 均直接走标准 emit）。
- `emit_data_source` 不写注释：schema 说明住在 C++ 类型/解析器注释与 `docs/`，不靠生成文件的
  文件头注释承载契约。
- 纯数据工具/编辑器优先 `parse_data_source`，不要为了读一张表建 `embed::State`；需要保留
  Lua 表达式求值或 VM 指令/内存预算才走 `lua_config`/`lua.embed`。
- 判据在 `third_party/lua_cpp/tests/unit/data_test.cpp`（值树/往返/拒绝/上限）与
  `data_bridge_test.cpp`（桥正反用例）；Knodax 消费面由 `test_project_create` /
  `test_mesh_cell_map_io` / `test_lua_config` 钉住。

## 2. 五问（任一为否就停，把原因写下来）

1. **数据还是逻辑？** 数据优先；逻辑要有「每帧一次/每系统一次」的形态，
   逐元素从 Lua 调 C++ 不是这个层。
2. **有没有独立验收判据？** 最好逐字节输出或稳定的无头截图/日志；
   「能加载」不是判据。没有就先造判据。
3. **在每帧热路径上吗？** 是且按实体循环 → 不搬；每帧一次 → 可以。
4. **需要 C++ 持有 Lua 函数/宿主上下文吗？** 可以，但边界硬：`State::call` 不许重入、
   句柄只活到 State 析构、没有 unregister/热重绑；热重载要先定「帧边界换入 + 旧句柄作废」。
5. **主线忙吗？** 忙 → 独立 worktree，从当前主线切。

## 3. 阶梯（默认从 1 开始）

| 阶梯 | 形态 | 收益 | 风险 |
|---|---|---|---|
| 1 | 纯数据表外置（判据/CLI/测试数据） | 改数据零重编；删 TU | 低：逐字节输出能证明只搬家 |
| 2 | 替换手写 Lua 子集解析器 | 删第二份方言 | 中：同名键/顺序/注释语义会变 |
| 3 | 测试数据外置 | 改用例零重编 | 中：要最小 runner，别先造框架 |
| 4 | typed FFI 消费者（脚本 system 入口） | 打开用户层 Lua | 中高：生命周期、错误通道、沙箱、预算 |
| 5 | 脚本 system / 热重载 | 真动态引擎 | 最高：缺帧边界换入 + 旧句柄作废 + 每帧预算 |

**2027-01-01 状态**：本阶梯只量「脚本 system 入口」轨——阶梯 4 已落地两个真实消费者
（physics + play）；physics 的热重载只覆盖到解析期（`on_start` 失败 = 单向门，旧 State / 旧实体不可回）；
play 的热重载和三个 system 的每帧指令预算仍未做；C++ so 的 unload/reload 也未做。全部 → 债-237。
**图 plan 轨不在这张阶梯里**：三类图 plan 角色（`plan base` / `plan stylized` / `plan render`）
已落地，base 图源（`builtin_deferred.lua`）与特性/训练图均走同一 builder + `applyFeaturePlan`；
每次图装配/编辑安全点重新求值（不缓存启动图），带指令预算与结构化拒绝，成熟度不能拿本阶梯衡量。
没有真实消费者时不要做 4/5；不要为「测 FFI」写没有产品的合同测试。

## 4. 怎么加一个 Lua 脚本宿主（play_script 模板）

### 4.1 先选宿主放在哪

按**依赖方向 + 测试可达性**选，不按「哪个文件有空位」：

- 需要物理/场景类型，且 `tests/` 链得到 → `kdxscene`（先例 `physics_script`）。
- 需要编辑器层规则（如 `mesh_play_rules`），且 `tests/` 链得到 → `kdxgame`
  （先例 `play_script`；`main:play` 是入口模块，测试链不到，所以不能放）。
- 只做装配（认池、挂组件、接帧槽）→ `main:*` 分区，薄接线，不含玩法。

### 4.2 宿主类形状

照 `PlayScript` / `PhysicsScript`：

```text
class XxxScript {              // pimpl：Lua 类型不进接口
  bool load(path, registry, targets, error);   // 解析脚本 + 跑 on_start
  bool frame(registry, FrameTime, error);      // 每帧调 on_frame
  bool loaded() const;  std::string_view path() const;
  static std::string ffiContractJson();        // 契约清单（注册表现量 dump）
private:
  struct Impl; std::unique_ptr<Impl> impl;
};
```

Impl 里成员顺序承重：**context 先于 State 构造，State 先于入口句柄析构**。
一个场景一个实例；脚本内部状态（当前格、进度、朝向、开合）由 Lua 自己持有，
C++ 不镜像——镜像了就是第二个真相源。

### 4.3 FFI 只放「查询 + 写状态」原语

- `state.Extern("name", context, &fn)`；context 装进闭包 upvalue，**不进脚本签名**。
- 实参用 `CallArg` 白名单：`bool / int64_t / double / string_view / LuaValue / LuaTable /
  LuaFunction`；`int` / `float` / `std::string` 会编译期失败。
- 可失败用 `lua::ffi::Result<T, E>`；Lua 侧失败是 `(nil, code)`，脚本必须判 nil。
- 不要表跨界：脚本的数组/表只活在 Lua 侧；C++ 只收标量/聚合/借用。
- FFI 名字进 `registerFfi` 的同一张表；这张表就是契约来源，不另写名单。

### 4.4 脚本形状

```lua
-- 顶层零副作用：只定义 local function + return
local function on_start() ... end
local function on_frame(frame, dt, step_index, frame_seconds, frame_driven) ... end
return { on_start = on_start, on_frame = on_frame }
```

- 严格 local/global 与 0-based 见开头「语言硬事实」；`Lib::External` =
  Base|Table|String|Math|Utf8，没有 io/os/debug/package。
- 字符串拼接用 `..`；`string.format` 是 fmtlib 实现，`%d`/`%.2f` 别当 Lua 语义用。
- 顶层不要 spawn/写全局/读外部状态——热重载要靠「解析期无副作用」。
- 时间：截图/帧驱动档用 `frame_seconds`（位置是步号的纯函数）；交互档用 `dt`。

### 4.5 配置与拷贝

- `scene.lua` 顶层加块（照 `physics` / `play`）：
  `{ script = "data/xxx.lua", ...参数... }`；路径 **CWD 相对**（引擎 CWD = `build/kdx/`）。
- 脚本源文件放 `kdx/data/`，由 `cmake/KdxRuntimeAssets.cmake` 拷到 `build/data/`
  （`copy_physics_script` / `copy_play_script` 先例）。
- **参数的唯一来源**：玩法常量（出生格/速度/距离）住脚本顶部；配置只放
  「跑哪份脚本 + 哪两枚资产」这类装配事实。配置再镜像一份 = 两份真相。
- 缺脚本 = 配置点名了却打不开 → 启动期 warn/抛，不静默降级成「没有这个玩法」。

### 4.6 测试与契约

- **真宿主 + 真脚本 + 真数据**：`tests/test_play_script.cppm`（8 例 / 740 断言）/
  `tests/test_physics_script.cppm` 是模板；不要只手测 FFI。
- 纯规则查询另测：`tests/test_mesh_play_rules.cppm`；时间数学另测：
  `tests/test_animation_state.cppm`。
- 变异验红至少三条：删规则守卫、删交互距离、把 loop=false 的末帧夹取改回 wrapTime
  （注意：只读 clip 名的宿主测试抓不到采样问题，必须另测时间数学）。
- 契约三件套：
  1. `XxxScript::ffiContractJson()`（`State::dump_contract()` 现量）；
  2. `tools/xxx_api.hpp`（只给 apigen 读参数名，来自 C++ AST）；
  3. `tools/xxx_ffi_contract_dump.cpp`（producer，链对应层）+ `tools/lua/xxx_api.lua`（stub）。
  然后让 `just lua-stub` 生成、`just lua-stub-check` 逐字节比对（在 gates 的 tools-check 里）。
- 无头探针：探针只写输入替身（`PlayProbeInput` 这类 `shared_ptr` 进 ctx），
  FFI 的 `input_held` / `input_pressed` 把它和真实 `InputActions` **取或**——
  不要把「有探针就只读探针」写成键盘路径的静默失效。

## 5. 玩法逻辑 vs 引擎规则（play_script 的分工）

| 层 | 例子 | 放哪 | 为什么 |
|---|---|---|---|
| 玩法决策 | 何时走、走哪、朝向、E 距离、开/关箱 | Lua 脚本 | 改得最频繁、错了只影响手感 |
| 格子规则 | `cellWalkable` / `canStep` / 层间 link / 摆放 footprint | C++ 规则查询 | 编辑器与玩法共用的事实；搬 Lua = 重抄派生列 |
| 写状态原语 | `set_hero_pose` / `set_*_animation` | C++ FFI | 脚本碰不到 ECS；只给类型化写入口 |
| 装配 | 认池、挂 `AnimationState`、接 postCamera | `main:*` | registry/scene/CellMap 三方在场 |

规则查询不是「游戏逻辑」；控制器决策才是。反过来，如果一条规则是**手感裁决**
（例如斜走优先级、滑步回退），它应该住 Lua，而不是塞进 `canStep`。

## 6. 已知坑（含 play controller 实测补充）

- 同名键折叠 · 命名字段顺序不承重（位置项才承重）· 全 0-based。
- 数据表写回不保留注释/排版；要注释的契约写 C++/docs。`Table::get` 返回拷贝，
  `as_table()` 裸指针只在那个 `Value` 活着期间有效（读已有子表用 `Table::find`）。
- `lua_config` 的 `parseLuaConfig` 会完整求值 Lua 表达式（`1+2+3` 可读）并拒绝函数等
  不可表示值；纯数据源码要拒绝表达式/不建 VM 时用 `lua.data::parse_data_source`。
- 数据档路径按 `projectRoot()`；工具脱离仓库分发要一起带走。
- 装载期成本对一次性工具可忽略、对每帧配置不适用（配置层只读一次）。
- 宿主只有 `embed::State`（拿不到 `VM`）；宿主帧不要 `noexcept`；Lua `error()` 是 C++ 异常。
- 借用 epoch 全局；空借用不是 nil（用 `Result<Borrowed<T>,E>`）。
- 字段访问 ~100ns/次；跨界调用仍要钱——批量入口，不要逐实体。
- 值比对对 UAF 失明（用 ASan）；严格全局下探测不存在全局用 `rawget(_G, "io")`。
- `math.atan(y, x)` 就是 atan2（不是 `math.atan2`）。
- `string.format` 是 fmtlib 实现；`%d` / `%.2f` 别当 Lua 原版语义，优先 `..`。
- `Result` 失败在 Lua 侧是 `(nil, code)`；脚本必须判 nil，不能假设成功。
- 换动画 clip 要重置 `AnimationState.startStep`；不重置会让新 clip 从旧 clip 的时间点接着播。
- 无头探针输入与真实输入是**或**；只读探针会让键盘路径静默失效。
- 宿主测试若只读 clip 名/loop 字段，**抓不到**末帧夹取/采样错误；时间数学要单独测。
- 热重载前先定跨帧状态归谁管：play 的当前格/progress 不能照抄 physics 的「换 State 重跑 on_start」。
- 图 plan 的“热更新”不是脚本源热重载：走 `RgGraphState` 语义编辑 + `assembleGraph` 重求值 +
  trial/commit → 安全点 recompile；失败保留旧 committed 图。别给图 plan 加脚本 watcher。
- 图 plan 角色别混：base/stylized/feature 分别 `plan base` / `plan stylized` / `plan render`；
  `LuaGraphPlanHost::load(path, expectedRole, error)` 错角色拒绝（在解析前，候选 State 上裁决）。
- 图/附件表摘要当前不含 `clear.*`：Lua base plan 的 clear 必须显式写并在测试里逐字段比对，
  不能只靠 hash 等价。
- 「每脚本独占 State」是**形态隔离**不是**故障隔离**：三个 system 在同一主机线程顺序调用，且引擎档没发
  指令预算 ⟹ 一句 `while true do end` 挂住整个帧循环。别把它当沙箱（债-237）。
- 不要在 C++ 里先写一个「临时状态机」，再打算以后搬 Lua——用户已经明确拒绝过这个形态。

## 7. 验收模板

```bash
just build
./build/tests/kdx_tests -tc='*play_script*'        # 或 *physics_script*
just test
just lua-stub-check                                 # 两份/多份 FFI 契约
python3 tools/checks/main.py --strict

# 无头玩法（探针只注入输入；同一份 Lua 逻辑）
just shot --config-base qa/configs/village_play --name play_base --start-frame 3000
KDX_EDITOR_PROBE=cell-play-walk just shot --config-base qa/configs/village_play \
    --name play_walk --start-frame 1245
KDX_EDITOR_PROBE=cell-play-open just shot --config-base qa/configs/village_play \
    --name play_open --start-frame 1400
just gates
```

截图判据用 sha256 + 像素差（不同像素数、bbox、平均通道差），不要只看「好像动了」；
旧场景锚用 `cmp` 判逐字节。RPC 就绪帧号会抖，探针动作要留足未来帧余量。

## 8. 数据搬迁试点流程（阶梯 1–3）

1. **先录基线**：逐字节输出存一份；记 TU 数、编译时间、`just test` 读数。
2. **开 worktree**；子模块要 `git submodule update --init third_party/lua_cpp`。
3. **搬数据不搬逻辑**：外层用数组保序（打印/声明/slot 序都可能是契约）；命名字段；
   多行文本用长字符串；函数、userdata、nil 根、数组洞继续拒绝。
4. **装载器当场校验 schema**：根非空数组、必填键、枚举值、未知键、重名、空理由；
   错误带「第 N 条 + 键名」，不静默回落默认值。
5. **保住文本层判据**：真 Lua 会折叠同名键；「同名键 = 歧义」的守卫必须留在文本层计数。
6. **逐字节对账**：改前/改后 `diff`，只允许登记过的有意差异；再跑 `imgqa selftest` /
   `just test` / `just tools-check` / `checks --strict`。
7. **记读数**：删了几个 TU、编译时间、改数据档后构建是否 no-op、运行期是否变慢 → 当前任务文档。

怀疑 lua_cpp 本身有 bug：**直接改 `third_party/lua_cpp`**，先在它自己的测试/差分网里复现，
修完跑 `./test.sh full` 与 `./test.sh negctl`；不在 Knodax 侧写规避。Knodax 侧只留「宿主怎么用」的判据。
