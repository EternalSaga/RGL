# lua_cpp 试点报告：imgqa 判据表外置 + 数据档解析收敛

> **状态**：现行（2026-11-12 实验完成并已合入主线，合并提交 `dad954c`；下一步阶梯的触发与流程见
> skill `rgl-lua-pilot`，本报告只留读数与裁决依据）。
> 实验位置 = 临时 worktree（已回收）；主线当时在 ReSTIR，本实验没有碰 `rgl/**` 与 ReSTIR 相关文件。
> 机器 = AMD Radeon 8060S / RADV STRIX_HALO（README 口径：跨机先复测再对比）。

## 0. 结论（先看这一段）

1. **判据表外置是成立的**：`tools/imgqa` 的 163 条判据从 25 个 `judgments_table_*.cpp`（3652 非空
   行、~61 秒 CPU / 全量 imgqa）搬进一份 Lua 数据档，`imgqa check` 输出除两处**顺手修掉的过期
   shader 指针**外逐字节一致，`imgqa selftest` 0 失败。
2. **改判据不再重编**：改 `tools/imgqa/data/judgments.lua` 后 `cmake --build build --target imgqa`
   是 no-op（实测 ~1 秒，且那 1 秒是仓库级反射哈希检查，不是编译）；旧形态改一段理由要重编一个
   ~1.5–2.5 秒的 TU。
3. **`rtgi_lua_subset` 这个第二份 Lua 方言可以退役**：它已被 `lua_config`/lua_cpp 取代。真 Lua
   解析器接受长注释/长字符串，不再有「子集外的语法就把坏数据读成缺省值」那条失效面。
4. **发现一条真实的语义边界（不是 lua_cpp 的 bug）**：真 Lua 会把同名键折叠成最后一条。旧子集
   解析器保留重复名，所以 `gi-ab` 的「源里已写 `direct_gt` 再注入 = 两枚同名键」守卫以前能数出 2；
   换成 lua_cpp 后必须回到**文本层**数（`countTableKeyHits`）。这条已在 `rtgi_scene_facts` 与
   `gi_ab_capture` 两处修掉。
5. 本轮**没有发现需要改 lua_cpp 的 bug**。宿主表读取（`LuaTable::size/get/entries/asString`）
   在 275 KB / 163 条数据上行为正确；如果后续撞到真 bug，按用户指示直接在 `third_party/lua_cpp`
   修，不再另造 workaround。

## 1. 调研面与候选矩阵

| 面 | 现状 | lua_cpp 适配度 | 结论 |
|---|---|---|---|
| **imgqa 判据表** | 25 个 C++ TU，纯数据（名字/族/理由/出处） | 高：`embed::LuaTable` 按名读 + 数组保序 | ✅ **本轮试点** |
| **imgqa 数据档解析器** | `rtgi_lua_subset.cpp` 手写 Lua 子集 | 高：lua_cpp 本来就是完整 Lua | ✅ **本轮试点** |
| **imgqa CLI 表** | 21 个 TU、2308 行，纯数据（子命令/flag/默认值/help） | 高，但 `-h`/`args` 输出要逐字节对账 | 下一候选（预计再省 ~14.5 秒 CPU） |
| **imgqa 判据阈值** | 散在各命令的 `constexpr`，与实测读数绑定 | 中：能外置，但「阈值 + 理由 + 变异判据」要一起搬，不能只搬数 | 暂缓，先定 schema |
| **单元测试** | 124 个 TU、517587 断言，运行仅 ~2 秒 | 纯数学/数据表类可迁；entt/JSON/设备类要 C++ 场景适配器 | `tests/test_ddgi_volume.cppm` 是干净的首发候选（24 例、纯 CPU、~2 秒 TU） |
| **rgl 核心动态面** | 配置层已跑 lua_cpp（`rgl/lua_config.cppm`）；procedural preset 已是 Lua 数据；`physics_script` 是首个 typed FFI + 宿主回调消费者 | 配置读取、`LuaFunction`/`State::call`、extern context、严格全局都已就位 | 阶梯 5（热重载 / 指令预算）仍未做；不要为「测 FFI」硬造消费者 |
| **gate lint 规则表** | `rgl/gate_lint.cppm` 的 C++ 谓词表 | 低：规则是 C++ 谓词，Lua 只能读数据、不能回调 C++ | 不是当前候选 |
| **imgqa selftest** | 1234 条断言、多个 TU | 中：适合把**数据表**外置，不适合把 `cv::Mat` 合成场景搬进 Lua | 与 CLI 表同批评估 |

### 为什么先选判据表，而不是测试

- 判据表是**纯数据**：没有 `cv::Mat`、没有 entt、没有设备；失败面只有「读错 schema」，
  而 schema 校验可以当场点名。
- 它有一份**现成的逐字节金标准**：`imgqa check` 的输出就是这 163 条判据的渲染结果。
  改前/改后 `diff` 一次就能证明「只搬了家，没改内容」。
- 收益是**全量构建**的：25 个 TU 不再编译；而测试层单个文件的编译节省通常只有 2–10 秒。

## 2. 试点 A：判据表 → `tools/imgqa/data/judgments.lua`

### 2.1 落地面

- **新增** `tools/imgqa/data/judgments.lua`：外层是数组（顺序 = `imgqa check` 打印序），
  每条 `{ name, family, why, guards }`；多行文本用 Lua 长字符串，便于 diff/编辑。
- **重写** `tools/imgqa/judgments_table.cpp`：只做装载 + schema 校验，不再放数据。
  - 解析器 = `lua_config`（它背后是 lua_cpp 的 `lua.embed`）；
  - 校验：根必须是非空数组、必填键、`family` 四值、未知键 = 抛、空 `name`/`why` = 抛、
    判据名重复 = 抛；
  - 错误消息带「第 N 条 + 键名」，坏档在启动期就点名，不会静默落默认值。
- **`JudgmentInfo` 字段改为拥有字符串**（`std::string name/whyTol`）：数据不再由字面量提供，
  生命周期不能再靠 `const char*`。
- **删除** 25 个 `judgments_table_*.cpp` 与 `judgments_table.h`；`imgqa/CMakeLists.txt` 只留
  `judgments_table.cpp`。
- **静态检查同步**：`tools/checks/config.py` 的 `JUDGMENTS_TABLE_GLOBS` 同时扫旧 C++ 表与
  `data/judgments*.lua`；`rules_text.judgments_pointer_checks` 仍然对账「出处文件 + 锚点」，
  数据档里的 imgqa 源文件指针不会因为搬家而失去护栏。
- **过期指针**：7 篇 docs 与约 40 处 imgqa 注释里指向已删表的路径，机械改成
  `tools/imgqa/data/judgments.lua`。数据档里两条旧 shader 名顺手改成实际存在的
  `ssr_trace.frag.slang`（这是 `imgqa check` 输出唯一的差异）。

### 2.2 验收读数（本机，2026-11-12）

| 判据 | 读数 |
|---|---|
| 判据条数 | **163**（数据档数组长度 == `imgqa check` 的条数） |
| `imgqa check` | 改前/改后**逐字节一致**（把两条旧 shader 名归一成实际存在的 `ssr_trace.frag.slang` 后 `diff` 为空；1864 行） |
| `imgqa selftest` | **0 失败**（改前也是 0；耗时同量级，数据档装载在 `check` 上几乎不可见） |
| `just test` | 1225 用例 / 517587 断言全过 |
| `just tools-check` | 通过（imgqa selftest + meshlet_pack 编译） |
| `just checks --strict` | **0 警告**（反引号指针 73 / 基线 73；工具侧 0） |
| 改数据档后的构建 | `touch data/judgments.lua` + `cmake --build --target imgqa` = **no-op**（~1.0 秒，仓库级反射哈希检查；无 C++ 重编） |
| 被删表的编译量 | 旧 `.ninja_log`：26 个判据表 TU 合计 **60.6 秒 CPU**；新装载器单 TU 串行 **2.5 秒** |
| 全量 imgqa 重建 | 当前 204 个 TU，20 并发 **57.7 秒墙钟**（旧形态 229 个 TU；墙钟差受机器负载影响，不做精确对比） |

### 2.3 为什么没有把阈值也搬进去

阈值（`kMeanTolPermilleValue`、`kBlendTolLsb`、`kContrastBias`…）与「实测地板 / 变异判据 /
容差推导」是绑在一起的。只搬数字会把**推导**留在代码、**数值**留在数据档，出现两份来源；
先定「阈值 + 理由 + 变异判据」的 schema，再搬下一批。这也是判据表只搬 `why/guards` 的原因：
它们本来就是**契约文本**，不是运行期算术。

## 3. 试点 B：`rtgi_lua_subset` → lua_cpp

### 3.1 落地面

- `tools/imgqa/rtgi_lua_subset.{h,cpp}` → `tools/imgqa/imgqa_lua_data.{h,cpp}`；
  实现改为 `parseLuaConfig`（`lua_config`）+ `LuaTable` → 原有 `LuaValue` 树。
- 消费方（`rtgi_scene_facts.cpp`、`gi_ab_capture.cpp`）只改 include，数据消费逻辑不动。
- 边界不放宽：函数 / userdata / 线程 / nil 根 / 非连续数组下标仍然抛；消费方仍逐键严格类型检查。

### 3.2 发现的语义边界（已修）

真 Lua 的表构造器**同名键后者覆盖前者**，解析后的 `LuaTable` 根本数不出「两枚同名键」。旧子集
解析器因为按位置存 `names`，反而保留了重复。受影响的两处：

- `rtgi_scene_facts.cpp` 的 `rtgiDirectGtKeys`：`gi-ab` 用它拒绝「源里已写 `direct_gt` + 工具再注入
  = 哪一臂没有唯一答案」；
- `gi_ab_capture.cpp` 的 `countRtgiKey`：用它检查注入锚 `reference` 是否唯一。

两处都改成 `engine_lua_edit.h::countTableKeyHits`（文本口径，表跨度 + 注释排除，和覆写器同一套
定位规则）。这是**数据档解析器升级必须一起搬的判据**：不搬的话守卫会静默恒绿。

### 3.3 收益与代价

- 删掉 220 行手写解析器；数据档可以用长注释/长字符串/完整 Lua 语法，不再有「子集外语法」这一
  类「读不懂就回落缺省」的失效。
- 代价：数据档装载会走完整 Lua 解析 + 一次值树复制。对 imgqa 这种启动后要跑引擎的工具可忽略；
  对「每帧读配置」的路径不适用（配置层仍然只读一次）。

## 4. 关于 lua_cpp：本轮没有需要改的 bug

- 宿主表 API（`size/get/entries/asString/asDouble`）在 163 条 / 275 KB 数据上行为正确；
  0-based 数组顺序、长字符串、中文、嵌套表都过。
- 同名键折叠是 **Lua 语义**，不是 lua_cpp 缺陷；修法在调用方（文本层计数），不应去改 VM。
- 后续如果撞到真 bug，按用户指示**直接改 `third_party/lua_cpp`**，不在 RGL 侧写第二套规避；
  本报告不预登记未发生的 bug。

## 5. 下一批候选（按性价比）

1. **imgqa CLI 表外置**（21 TU / 2308 行 / ~14.5 秒 CPU）：与判据表同形态；验收金标准 =
   `imgqa -h`、`imgqa -h <命令>`、`imgqa args <命令>` 三份输出逐字节一致。风险 = 默认值/help
   文本是契约，必须逐字节对账，不能只测「能解析」。
2. **`tests/test_ddgi_volume.cppm` 的 Lua 化**：24 个纯 CPU 用例、无 entt/IO，是测试层最干净的
   首发；需要先做一个最小 runner（注册标量/聚合体/Boxed，断言在 Lua）。预期只省 ~2 秒 TU，
   **主要价值是验证「改测试用例零重编」的流程**，不是省编译。
3. **高成本 entt 测试**（`test_view_light_rebase` / `test_camera_absolute_domain` 等，单 TU
   20+ 秒）：不要直接搬 Lua。它们的输入是 registry + system 链，需要 C++ 场景适配器；先证明
   适配器本身可测，再谈迁移。
4. **imgqa 阈值数据化**：等 schema 定案；不要把「实测读数」和「判据阈值」混成一份可以随手改的
   配置——那会把变异判据的推导变成注释。
5. **rgl 核心动态面**：配置层已经吃 lua_cpp；脚本 system 的「C++→Lua 回调/事件」缺口
   **已于 2026-11-17 补齐**（lua_cpp 的 `LuaFunction` / `State::call` / extern context，第一消费者
   = `physics_script`：装载期取入口函数句柄、每帧类型化实参调用、`g_context` 删除、脚本改成
   严格全局 + `return { … }` 形态）。剩下的阶梯 5 缺口不是回调，而是**热重载（帧边界换入 +
   旧句柄作废）+ 每帧指令预算**——需求见 `docs/脚本长期规划.md` §1 第 3 条。

### 5.1 lua_cpp c6fad85：外部字段访问的内联缓存（2026-11-18 升级）

子模块从 `bb524c1` 升到 `c6fad85`。新档给 `GETFIELD` / `GETTABUP` / `SETFIELD` / `SETTABUP`
四条常量键 opcode 各配一格**每指令单态缓存**（类型 id + 偏移 + 字段种类 + 注册表代数），
命中时直接读写宿主内存，不再走 `__index` C 调用与字段名查找；类型变、表重注册、借用过期、
owned/shared 已 close、>16B boxed 字段一律回退通用路径（错误文案与 `skip=` 语义不变）。

RGL 侧**零改动**：缓存由 lua_cpp 在 FFI 建元表时自行安装，`physics_script` 的
`camera_position().x` / `body_position(id).pos.x` 这类读法直接受益。量级（lua_cpp PLAN §0.2m，
同机 A/B）：顶层字段读 89.7→10.9 ns，闭包捕获的字段读 101.3→18.1 ns，嵌套 `b.pos.x`
194→37.7 ns——命中后的外部字段读已与 Lua 表字段同量级。

**边界不变**：变快的是"字段访问"，不是"跨界调用"。`physics_script` 的纪律仍是每帧
O(动作数) 次 FFI 调用、逐实体循环留在 C++ 批量 kernel——现在更没理由为省调用次数去扭曲
脚本形状。

## 6. 复现

```bash
# 在 worktree 根目录（build 已配置）
cmake --build build --target imgqa --parallel 20
./build/tools/imgqa/imgqa check > /tmp/check.txt
./build/tools/imgqa/imgqa selftest
python3 tools/checks/main.py --strict

# 改判据零重编
touch tools/imgqa/data/judgments.lua
cmake --build build --target imgqa --parallel 20   # 应为 no-op

# 负对照：坏 schema 必须在启动期点名（RGL_ROOT 指向临时根，不动仓库数据）
mkdir -p /tmp/fake_root/tools/imgqa/data
printf 'return { { name = "a", family = "wrong", why = "long enough reason text here", guards = { "g" } } }\n' \
  > /tmp/fake_root/tools/imgqa/data/judgments.lua
RGL_ROOT=/tmp/fake_root ./build/tools/imgqa/imgqa check   # rc=3，点名第 0 条 + family
```
