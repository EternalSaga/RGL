---
name: kdx-test-discipline
description: 写/评审单元测试的硬纪律——阳性锚点、反向用例、确定性（Lcg 写死种子）、变异测试与「变异红线」声明、变异测试的加载机制（lua_cpp / 只重编 entry SPV / Boost.DLL）、断言独立于实现、判据工具自检、modules 环境坑。触发词：写单测、加测试用例、doctest、变异、变异测试、阳性锚点、沉淀地址、断言、测试红、Lcg、测试有效性、变异重编译、Boost.DLL、dlopen、SPV 重编、编译时间。凡在 tests/ 新增或修改用例、给当前任务文档收账教训、给「测试是否有效」下结论前必读。
---

# 写测试的硬纪律

## 断言有效性

- **阳性锚点**：先问「如果这段代码从未生效，这条断言会绿吗」。会绿 = 无效，重写。
- **反向用例**：guard / 早退分支必须有一条「不该触发」的用例。
- **锚点自己要先回读自证**：先铺一个被测动作绝不可能产出的值，**铺完立刻回读并 REQUIRE**，
  再让被测动作跑。否则「锚点失效」和「代码是对的」长得一模一样（`vk::ClearColorValue` 是 union，
  写错成员会静默清成 0）。
- **辅助函数也要有独立判据**，且判据噪声必须**远小于**信号。测试代码的 bug 和被测代码的 bug
  症状一样；helper 在 `view = identity` 下「恰好正确」是典型。
- **断言照源码写，不照记忆写**：先读实现再写期望，否则是「测试在教引擎怎么改」。
- **期望值独立于实现**：来源 = 数学契约 / 闭式解 / 实机实测，不抄被测码。
- **对账伙伴模块要钉「序 / 映射」**，不能只钉聚合量：遍历序变了聚合量可以一位不变，逐元素却已错位。

## 确定性

随机性只用 `tests/test_support.cppm` 的 `Lcg` + 写死种子；禁 `rand()` / `random_device`。

**断言条数也必须可复现**（`just test` 连跑两轮比对用例数/断言数 = `tools/test_repeat.py`）。
两种会把断言吞掉/漂走的真实形态（2026-12-29 实测，两处都已修）：

1. **断言在非主线程执行**：doctest 的断言计数器不是线程安全的。不只是"线程 lambda 里别写
   `CHECK`"——**helper 里的 `REQUIRE` 也算**（`stateA()→baseRuntime()` 的
   `REQUIRE(loaded.has_value())` 就是被写线程每轮调到的，每轮 400 条只记到 240…248 条）。
   修法 = 主线程预建/预判，线程内只记 bool/计数，`join` 之后再断言。
2. **断言写在"迭代次数由调度决定"的循环里**（`while (!stop)` / 线程跑多久我看多久）：条数随
   调度漂移，且会把"这一轮几乎什么都没观测到"藏成绿色。修法 = 循环里只累计违例次数，
   `join` 后一次性断言，并补一条**"至少观测到一次"的前提守卫**（否则零违例是空真）。

⚠ 那条守卫**必须由构造保证，不能靠调度运气**（2026-12-29 实测 1/30 翻车）：加了
`CHECK(observations > 0)` 却发现发布者 300 次 publish（几十微秒）经常整段跑在"读者线程还没被
调度"之前——那一轮不仅观测到 0 次，**连"并发"本身都不存在**（测的是串行）。正确姿势 =
**起点握手 + 首轮观测落在门内**：读者先跑完一轮、再放行写者；写者开工前等这个门。
两条一起才成立：有握手 ⟹ 并发是真的；首轮在门内 ⟹ `observations > 0` 是真值而不是彩票。
（同族先例：`test_render_graph_concurrency` T4 的 `go` 门；那边的问题不在门，在写线程里
间接执行了断言。）

## 变异与验收

- **「测试通过」≠「测试有效」**：改坏被测数据，逐条确认测试变红。
- **每条测试带「变异红线」声明**：文件注释写清「哪个变异让我红」；答不出 = 摆设。
  worker 交付的测试由主 agent **当场变异验红后才入账**，且质检变异形态与 worker 所验不同。
- **子 agent 的执行与推导分开**：同机同命令、落盘可查的执行读数信任它、不重跑；主 agent 校验
  **推导与归因**（数学、口径、单位、这个数说明什么）。→ `kdx-subagent-review`。
- **来源可疑查来源，不重跑**：`cp -a` 保留 mtime、基线二进制配新 SPV 都真造出过相反结论；
  一条 `sha256sum` / 命令行核对几秒就够。
- **回滚只准 `cp f f.bak` → 跑 → `cp f.bak f`**，禁用 `git checkout -- <file>`（冲掉未提交实现）。
  备份**别保留 mtime**（`cp -p` / `copy2` / `mv` 都会让 ninja 跳过重编 ⟹ 假红/假绿）。
- **变异工装的四条硬要求**：
  1. 显式建 `kdx_tests`（`tests/` 是 `EXCLUDE_FROM_ALL`，`just build` 不编它）。
  2. **取构建自己的返回码**，别让管道 / `$(date)` / `grep` 的 0 顶替；拿到 RC=0 前不读任何测试输出。
  3. **只在命中 clang 崩溃横幅时重试**（`Stack dump:` / `PLEASE submit a bug report`），真编译错误
     （含 `-Werror`）一次都不多跑。clang 22 有随机 SIGSEGV（llvm#170099，build 3 已修）；**区分**：
     随机抖动每次崩不同 TU、重跑即过；半写 BMI 崩同一 TU，先 `just build` 重建引擎库；改大模块后
     固定某 TU 崩，删该 TU 的 `.o/.pcm` 再建。
  4. **每条变异还原后重跑基线并断言全绿**。
- **`-tc` / `--test-case` 匹配 0 例 = 假绿**（doctest rc=0 并打 `test cases: 0`）：工装必须断言
  至少 1 例命中。同名 `TEST_CASE` 重复则静默多跑，按名字数不按行数数。
- **`build/checks_cache/` 同一源文件有多代缓存**（键 = 内容哈希）：要当前数字就现算
  `python3 tools/checks/main.py --build-dir build --only style --file-threshold 1 --func-threshold 1`。
- **谓词变异要保留参数使用**（`x && false` 而非 `return false`），否则拿到的是编译失败而非判据红。
- **空集合断言要加前提守卫**；契约断言要落在「能违反该契约」的输入上。
- **变异要测弱化，不只测删除**：`!=` → `>` 这类「本地正确的另一半」删除版看不见；对称判据的每半边
  各要一条用例。
- **教训带沉淀地址**：`TEST: <路径>` / `GUARD: <机制>` / `DOC: <理由>`。DOC 落点 = 当前任务文档；
  被推翻的旧教训直接删。→ `kdx-doc-placement`。

### 变异测试的加载机制（别把变异做成重编译）

| 变异目标 | 默认机制 | 边界 |
|---|---|---|
| 数据 / 参数 / 判据表 | **lua_cpp**（阶梯 1/3 → `kdx-lua-pilot`） | 零编译；只搬数据 |
| shader 函数体 / 常量 | **只重编消费它的 entry 的 SPV** | 一次 slangc + 跑测试二进制；不改 C++、不跑 `just reflect` |
| C++ 纯逻辑 / 模块叶子 | **Boost.DLL 插件**（模块 `.o` 静态链进 `.so`），否则单 TU 小测试程序 | 实测 15–167×；红的是探针，不是 `kdx_tests` |
| 契约 / 绑定 / push 布局 / schema | `just reflect` + 全量 | 这是契约变更，不是变异测试 |

- Slang 每个 entry 把 import 的模块整体编进自己的 SPIR-V ⟹ 便宜的单元是 **entry**，不是被 import 的文件。
- shader 快速回路（flags 从 `build/build.ninja` 抄）：备份 → 改 → `slangc` 出
  `build/tests/generated_shaders/<probe>.comp.spv` → **断言哈希变了** → `kdx_tests -tc=...` →
  还原 → 同一条 slangc → 重跑基线。测试二进制运行时读 SPV，换 SPV 不用重编 C++。
- Boost.DLL：接口面只放 POD + `abi_version` + 源码签名；宿主 `-Wl,--export-dynamic`；
  它证明「哪条断言抓得住这个变异」，不能替代测试进门禁。
- **串行独占**：变异工装一条链一把锁；两条链同时跑会撞 `just build` 与 `pgrep kdx`。

## 负知识的作用域

反模式登记 = `AntiPatternInfo{name, scope, why, stillOpen}`：`scope` 无默认值（漏填编译错），
`stillOpen` 由 `imgqa selftest` 强制非空。**读反模式必须连 `stillOpen` 一起读**（作用域读宽一格
就会冻掉后来真正需要的激励）。作废一条结论必须挂重测债编号。

## 运行与工具

- 单测以 `just test` 为准（先构建再跑）；直接跑 `build/tests/kdx_tests` 可能拿到陈旧二进制。
- 设备级用例写进 `TEST_SUITE("gpu")`，无设备时**必须 FAIL 不 SKIP**。
- **判据工具自己要有自检**：闭式解探针的 PNG 读图器配编解码往返自检；否则编码器写错 filter 会
  静默读错像素，而「闭式解不符」会被归因到着色链上。

## modules 环境坑

`std::initializer_list` 不从 `import` 带进来：用 `for (x : {a, b})` 或 `extent = {w,h,1}` 时，
本 TU 的 GMF 必须有真 STL 头（如 `#include <initializer_list>`），只 include doctest 不够。
症状是「ambiguous with void」/「initializer_list was not found」，离真因两跳。