---
name: rgl-lua-pilot
description: lua_cpp 逐步引入的裁决与试点流程——判断一份 C++ 数据/逻辑该不该搬到 Lua、怎么搬、怎么验收、哪些边界不能碰。触发词：lua_cpp 试点、Lua 化、数据档外置、判据表搬到 Lua、CLI 表外置、减少重编译、编译时间、测试数据搬 Lua、评估脚本化、FFI 边界、lua_cpp 集成、LuaFunction、State::call、extern context、严格全局、apigen、Lua stub、worktree 试点。只在「搬迁 / 新增 Lua 消费者 / 评估边界」时读；只是改一份 .lua 配置值、读配置、写 shader、建模块、写单测时不要读（分别用对应 skill 或配置文档）。
---

# lua_cpp 逐步试点

> 2026-11-12 第一次试点（imgqa 判据表 + 数据档解析器）：**纯数据外置已经很稳**。
> 2026-11-17 lua_cpp 追上四件宿主侧能力，脚本 system 那条线从「刻意收窄」变成「有真实消费者」：
>
> - **`LuaFunction` + `State::call`**：宿主跨帧持有一个 Lua 函数，类型化实参直接调（零重解析）；
> - **`Extern(name, context, fn)`**：extern 携带宿主对象，脚本可见签名不含它（不再需要文件静态指针）；
> - **embedding 默认严格全局**（与 CLI 同档，ADR-0011）：未声明的全局 = 解析错误；
> - **`third_party/lua_cpp/tools/ffi/apigen.py`**：从 C++ AST 生成类型表 / Lua `---@meta` stub（语义取运行时契约清单）。
>
> 本 skill 只回答「下一份该不该搬、怎么搬、怎么证明没搬坏」。读数与案例 →
> `docs/lua_cpp_试点报告.md`；方言细节 → `third_party/lua_cpp/docs/FFI-方言手册.md`。

## 先做五问（任一为「否」就停，把原因写下来）

1. **目标是数据还是逻辑？**
   数据（表 / 阈值文本 / 判据理由 / CLI 声明 / 测试用例数据）优先；逻辑先证明它有**批量 kernel**
   形态——逐元素从 Lua 调 C++ 会比 C++ 里跑整个循环慢两个数量级。
2. **有没有独立验收判据？**
   最好是一份**逐字节输出**（`imgqa check`、`imgqa -h`、`imgqa args`、某个 dump）。没有就先造
   判据再搬；「能加载」不是判据。
3. **在每帧热路径上吗？**
   是 → 不搬。脚本层适合「每帧一次 / 每个系统一次」的批量入口，不适合逐实体、逐像素。
4. **需要 C++ 持有 Lua 函数 / 宿主上下文吗？**
   现在**可以**做（见上面四条），但边界仍是硬的：`State::call` **不许重入**（从 extern 里调它
   返回 `not reentrant` 的值通道错误）、句柄只活到 State 析构后失效、没有 unregister/热重绑。
   要热重载得先定「帧边界换入 + 旧句柄作废」的契约——见阶梯 5。
5. **主线忙吗？**
   忙（比如正在做 ReSTIR）→ 用独立 worktree，从当前主线切；不要在主工作树里搬数据。

五问都过，再按下面的阶梯选最小的一刀。

## 候选阶梯（从安全到激进）

| 阶梯 | 形态 | 收益 | 风险 |
|---|---|---|---|
| 1 | **纯数据表外置**（判据表 / CLI 表 / 测试数据） | 改数据零重编；删一批 TU | 低：有逐字节输出就能证明只搬家 |
| 2 | **替换手写 Lua 子集解析器** | 删第二份方言；支持完整 Lua 语法 | 中：同名键/顺序/注释等文本层语义会变，见「已知坑」 |
| 3 | **测试数据外置**（纯 CPU、纯数据测试） | 改用例零重编 | 中：需要最小 runner；不要先造通用框架 |
| 4 | **typed FFI 消费者**（脚本 system 的真实入口） | 打开用户层 Lua | 中高：借用生命周期、错误通道、沙箱、预算。**真实样板 = `physics_script`**（`LuaFunction` + extern context + strict 脚本） |
| 5 | **脚本 system / 热重载** | 真正的动态引擎 | 最高：缺的不是回调（已有），是**帧边界换入 + 旧句柄作废 + 每帧指令预算** |

**默认从 1 开始。** 没有真实消费者时不要做 4/5；不要为了「测 FFI」而写没有产品的合同测试。

**变异测试的数据/参数**：优先走阶梯 1/3（纯数据 / 测试数据外置），这样改用例数据零编译；
**C++ 逻辑变异不要为了测试给 Lua 加消费者**——按 skill `rgl-test-discipline` 的
「变异测试的加载机制」选 entry SPV / 单 TU / Boost.DLL。

## 试点流程

1. **先录基线**：把判据输出（逐字节）存一份；记下当前 TU 数、编译时间、`just test` 读数。
2. **开 worktree**：`tools.opencode.worktree_create` 或 `git worktree add`；子模块要
   `git submodule update --init third_party/lua_cpp`。主线在忙时必须这么做。
3. **搬数据，不搬逻辑**：
   - 外层用**数组**保序（打印序 / 声明序 / slot 序都可能是契约）；
   - 每条用命名字段；多行文本用 Lua 长字符串，便于 diff；
   - 数据档只放数据；函数、userdata、nil 根、数组洞继续拒绝。
4. **装载器当场校验 schema**：根非空数组、必填键、枚举值、未知键、重名、空理由——错误消息带
   「第 N 条 + 键名」。不要静默回落默认值。
5. **保住文本层判据**：换真 Lua 后，同名键会被折叠；如果原逻辑靠「数出两枚同名键」拒绝歧义
   （如 `gi-ab` 的 `direct_gt`），必须改用文本层计数（`countTableKeyHits` 那一类），不能数
   解析后的表。
6. **逐字节对账**：改前/改后 `diff`；只允许**有意的内容修正**（例如过期文件名），并把差异逐条
   写出来。再做 `imgqa selftest` / `just test` / `just tools-check` / `checks --strict`。
7. **记读数**：删了几个 TU、旧 `.ninja_log` 合计多少 CPU、改数据档后构建是否 no-op、运行期是否
   变慢。读数写进当前任务文档或试点报告，不写进 AGENTS。

### 脚本 system（阶梯 4）的额外步骤

1. **入口形态**：脚本 `return { on_start = …, on_frame = … }`，函数用 `local function` 写
   （严格全局下 `function on_start()` 是未声明全局的写 = 解析错误）。宿主装载期取
   `LuaFunction` 句柄，每帧 `state.call(fn, 类型化实参…)`。
2. **宿主上下文**：`state.Extern("name", context, &fn)`；脚本签名与契约清单的 `arity`/`params`
   **不含 context**，清单里只有 `has_context: true`。不要再放文件静态指针（ECS 全局护栏会点名）。
3. **严格全局是默认**：`embed::State` 与 CLI 同档；脚本里读/写未声明全局都是解析错误。
   宿主已注册的 extern 名字**免声明**（现量推导，不落手写名单）；首行 `--!strict` 只能收紧。
   迁移旧脚本的最小形态：把顶层 `function` 改 `local function`，末尾 `return { … }`。
4. **Lua 骨架生成**（可选但推荐）：
   - 契约描述头（例：`tools/physics_script_api.hpp`）——只给 `apigen` 读参数名，
     **不被任何 TU include**；带 context 的 extern 第一个参数要写 context（工具会扣掉）。
   - producer = 一个能 `--dump-contract` 的可执行文件（例：`build/tools/ffi_contract_dump`）；
     语义**必须**取运行时注册表，不要手写第二份清单。
   - `just lua-stub` 生成 `tools/lua/physics_demo_api.lua`（`---@meta`，引擎不加载）；
     `just lua-stub-check` 重新生成并逐字节比对（已进 `tools-check` = 进 gates）。
   - ⚠ `apigen stub` 写文件用 `--out`（`--stub` 是 `check` 的比对目标）；写绝对路径 producer
     会把机器路径写进 banner ⟹ 用相对名 + 把 `sig_dump` 拷进 `build/`（`just lua-stub` 已封装）。

## 已知坑（都是实测撞过的）

- **同名键折叠**：真 Lua 表构造器后者覆盖前者，`LuaTable` 上数不出重复键。所有「同名键 = 歧义」
  的守卫都要留在文本层。
- **命名字段顺序不承重，位置项顺序承重**：`entries()` 是哈希序；需要声明序就用数组，别靠命名字段。
- **0-based**：数组、字符串下标、`select` 都是 0 起；跨侧语料不要写 `t[1]` 习惯。
- **数据档路径**：按 `projectRoot()` / 源码树读；如果工具要脱离仓库分发，数据档必须一起带走。
- **装载期成本**：完整 Lua 解析 + 值树复制对「启动一次、跑几秒」的工具可忽略；对每帧读配置的
  路径不适用（配置层仍然只读一次）。
- **宿主入口只有 `embed::State`**：拿到 `State` 也拿不到 `VM`；宿主帧不要标 `noexcept`；
  Lua 的 `error()` 是 C++ 异常。`State::call` **v1 不许重入**（extern 里再调 = 值通道错误）。
- **借用 epoch 是全局的**：从宿主进 Lua 时推进；跨帧引擎引用需要改机制，不是加个字段。
- **空借用不是 nil**：`if b then` 恒真；用 `Result<Borrowed<T>,E>` 表达「没有」。
- **`CallArg` 白名单**：`bool` / `int64_t` / `double` / `string_view` / `LuaValue` / `LuaTable` /
  `LuaFunction`；`int` / `float` / `std::string` **编译期失败**（int 两义、string 会分配）。
- **字段访问 ~100ns/次**：批量逻辑写 C++ kernel，Lua 只调一次。
- **值比对对 UAF 天生失明**：怀疑生命周期时用 ASan 构建，不要只加 CHECK。
- **严格全局改变「探测全局不存在」的写法**：`io == nil` 现在是解析错误；要探测用
  `rawget(_G, "io")`（ADR-0011 的推论）。

## 验收清单

```bash
cmake --build build --target <tool> --parallel 20
./build/tools/<tool>/<tool> <逐字节输出命令> > /tmp/after.txt
diff -u /tmp/before.txt /tmp/after.txt          # 只允许登记过的有意差异
./build/tools/<tool>/<tool> selftest            # 或对应自检
just test                                       # 含 tests/test_physics_script.cppm 那类无设备判据
just tools-check                                # 含 just lua-stub-check（改动 FFI 面后必跑）
python3 tools/checks/main.py --strict

# 改数据档零重编
touch <数据档>
cmake --build build --target <tool> --parallel 20   # 应为 no-op

# 纯数据档的严格语法检查（luacpp 编译器模式默认严格档）。
# ⚠ 脚本不是这一类：宿主 extern 名字（log/spawn_box/…）不在 CLI 的免声明名单里，
#   脚本的严格性由 tests/test_physics_script.cppm + 冒烟档判。
third_party/lua_cpp/build/luacpp -ll <数据档.lua>
just smoke --config-base qa/configs/proc_physics --frames 400   # 真实脚本跑帧（要设备）
```

## 如果怀疑是 lua_cpp 的 bug

按用户拍板：**直接改 `third_party/lua_cpp`**，不在 RGL 侧写第二套规避。先在 lua_cpp 自己的
测试/差分网里复现（它已有八张单元网 + 多张差分网 + 负对照），修完跑 `./test.sh full` 与
`./test.sh negctl`。RGL 侧只保留「宿主怎么用」的判据。

## 不该触发本 skill 的场景

- 只是改一个 `.lua` 配置值 / 加一个配置键 → 看 `rgl/lua_config.cppm` 与对应 loader。
- 只是读配置、查某个键的默认值 → 同上。
- 改 shader / schema / 生成物 → skill `rgl-shader-contract`。
- 新建或拆 `.cppm` → skill `rgl-new-module`。
- 写单测 / 变异验证 → skill `rgl-test-discipline`。
- 跑引擎、截图、回归 → skill `rgl-verify`。
