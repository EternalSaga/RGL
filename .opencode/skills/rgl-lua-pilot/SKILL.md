---
name: rgl-lua-pilot
description: lua_cpp 逐步引入的裁决与试点流程——判断一份 C++ 数据/逻辑该不该搬到 Lua、怎么搬、怎么验收、哪些边界不能碰。触发词：lua_cpp 试点、Lua 化、数据档外置、判据表搬到 Lua、CLI 表外置、减少重编译、编译时间、测试数据搬 Lua、评估脚本化、FFI 边界、lua_cpp 集成、LuaFunction、State::call、extern context、严格全局、apigen、Lua stub、worktree 试点。只在「搬迁 / 新增 Lua 消费者 / 评估边界」时读；只改配置值、读配置、写 shader、建模块、写单测时不要读。
---

# lua_cpp 逐步试点

只回答「下一份该不该搬、怎么搬、怎么证明没搬坏」。读数 → `docs/lua_cpp_试点报告.md`；
方言 → `third_party/lua_cpp/docs/FFI-方言手册.md`。

宿主已有能力：`LuaFunction` + `State::call`（跨帧持有、类型化实参）· `Extern(name, context, fn)`
（上下文不进脚本签名）· embedding 默认严格全局（ADR-0011）·
`third_party/lua_cpp/tools/ffi/apigen.py` 从 C++ AST 生成 stub。

## 五问（任一为否就停，把原因写下来）

1. **数据还是逻辑？** 数据优先；逻辑要有批量 kernel 形态——逐元素从 Lua 调 C++ 慢两个数量级。
2. **有没有独立验收判据？** 最好一份逐字节输出（`imgqa check` / `-h` / `args` / dump）。
   「能加载」不是判据；没有就先造判据再搬。
3. **在每帧热路径上吗？** 是 → 不搬。脚本层适合「每帧一次 / 每系统一次」。
4. **需要 C++ 持有 Lua 函数 / 宿主上下文吗？** 可以，但边界硬：`State::call` 不许重入、句柄只活到
   State 析构、没有 unregister/热重绑。热重载要先定「帧边界换入 + 旧句柄作废」。
5. **主线忙吗？** 忙 → 独立 worktree，从当前主线切。

## 阶梯（默认从 1 开始）

| 阶梯 | 形态 | 收益 | 风险 |
|---|---|---|---|
| 1 | 纯数据表外置（判据/CLI/测试数据） | 改数据零重编；删 TU | 低：逐字节输出能证明只搬家 |
| 2 | 替换手写 Lua 子集解析器 | 删第二份方言 | 中：同名键/顺序/注释语义会变 |
| 3 | 测试数据外置 | 改用例零重编 | 中：要最小 runner，别先造框架 |
| 4 | typed FFI 消费者（脚本 system 入口） | 打开用户层 Lua | 中高：生命周期、错误通道、沙箱、预算 |
| 5 | 脚本 system / 热重载 | 真动态引擎 | 最高：缺帧边界换入 + 旧句柄作废 + 每帧预算 |

没有真实消费者时不要做 4/5；不要为「测 FFI」写没有产品的合同测试。
**变异测试的数据**优先走阶梯 1/3；C++ 逻辑变异按 `rgl-test-discipline` 的加载机制选 entry SPV /
单 TU / Boost.DLL。

## 试点流程

1. **先录基线**：逐字节输出存一份；记 TU 数、编译时间、`just test` 读数。
2. **开 worktree**；子模块要 `git submodule update --init third_party/lua_cpp`。
3. **搬数据不搬逻辑**：外层用数组保序（打印/声明/slot 序都可能是契约）；命名字段；多行文本用长
   字符串；函数、userdata、nil 根、数组洞继续拒绝。
4. **装载器当场校验 schema**：根非空数组、必填键、枚举值、未知键、重名、空理由；错误带「第 N 条 +
   键名」，不静默回落默认值。
5. **保住文本层判据**：真 Lua 会折叠同名键；「同名键 = 歧义」的守卫必须留在文本层计数。
6. **逐字节对账**：改前/改后 `diff`，只允许登记过的有意差异；再跑 `imgqa selftest` / `just test` /
   `just tools-check` / `checks --strict`。
7. **记读数**：删了几个 TU、编译时间、改数据档后构建是否 no-op、运行期是否变慢 → 当前任务文档。

## 脚本 system（阶梯 4）

1. 入口：脚本 `return { on_start = …, on_frame = … }`，函数用 `local function`。
2. 上下文：`state.Extern("name", context, &fn)`；契约清单只写 `has_context: true`，不要文件静态指针。
3. 严格全局：读/写未声明全局 = 解析错误；已注册 extern 免声明；`--!strict` 只能收紧。
4. stub：契约描述头只给 apigen 读参数名；producer 的语义必须取运行时注册表；`just lua-stub`
   生成、`just lua-stub-check` 逐字节比对。`--out` 写文件，`--stub` 是比对目标。

## 已知坑

同名键折叠 · 命名字段顺序不承重（位置项才承重）· 全 0-based · 数据档路径按 `projectRoot()`，
工具要脱离仓库分发就一起带走 · 装载期成本对一次性工具可忽略、对每帧配置不适用 · 宿主只有
`embed::State`（拿不到 `VM`），宿主帧不要 `noexcept`，Lua `error()` 是 C++ 异常 · 借用 epoch 全局 ·
空借用不是 nil（用 `Result<Borrowed<T>,E>`）· `CallArg` 白名单只有 bool/int64/double/string_view/
LuaValue/LuaTable/LuaFunction（`int`/`float`/`std::string` 编译期失败）· 字段访问 ~100ns/次 ·
值比对对 UAF 失明（用 ASan）· 严格全局下探测不存在全局用 `rawget(_G, "io")`。

## 验收

```bash
cmake --build build --target <tool> --parallel 20
./build/tools/<tool>/<tool> <输出命令> > /tmp/after.txt && diff -u /tmp/before.txt /tmp/after.txt
./build/tools/<tool>/<tool> selftest
just test && just tools-check
python3 tools/checks/main.py --strict
touch <数据档> && cmake --build build --target <tool>   # 应为 no-op
third_party/lua_cpp/build/luacpp -ll <数据档.lua>       # 纯数据档；脚本不适用
just smoke --config-base qa/configs/proc_physics --frames 400   # 要设备
```

怀疑 lua_cpp 本身有 bug：**直接改 `third_party/lua_cpp`**，先在它自己的测试/差分网里复现，
修完跑 `./test.sh full` 与 `./test.sh negctl`；不在 RGL 侧写规避。RGL 侧只留「宿主怎么用」的判据。