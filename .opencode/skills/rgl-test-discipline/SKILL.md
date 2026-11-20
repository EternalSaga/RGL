---
name: rgl-test-discipline
description: 写/评审单元测试的硬纪律——阳性锚点、反向用例、确定性（Lcg 写死种子）、变异测试与「变异红线」声明、**变异测试的加载机制（lua_cpp / 只重编 entry SPV / Boost.DLL）**、教训「沉淀地址」裁决、断言独立于实现、判据工具自检、modules 环境坑。触发词：写单测、加测试用例、doctest、变异、变异测试、阳性锚点、沉淀地址、断言、测试红、Lcg、测试有效性、变异重编译、Boost.DLL、dlopen、SPV 重编、编译时间。凡在 tests/ 新增或修改用例、给当前任务文档收账教训、给"测试是否有效"下结论前必读。
---

# 写测试的硬纪律

## 断言有效性

- **阳性锚点**：每条断言先问"如果这段代码从未生效，这条断言会绿吗"。会绿 = 无效断言，必须重写。
- **反向用例**：guard / 早退分支必须配一条"不该触发"的用例，否则无法区分"没触发"与"坏掉了"。
- **锚点自己要先回读自证**（2026-10-18 实测）。凡"先铺一个被测动作绝不可能产出的值、再断言结果
  不是它"，**铺完立刻回读并逐字节 REQUIRE**，然后才轮到被测动作——否则锚点失效与"代码是对的"
  长得一模一样。失效方式很隐蔽：`vk::ClearColorValue` 是 **union**，UNORM 格式的 clear 取
  `float32` 成员，写 `uint32 = 255` 会被当成 3.6e-43 的 float ⟹ 实际清成 **0** ⟹ 锚点静默不响
  （首轮变异"红是红了、归因全错、锚点 0 次出声"才露馅）。
- **辅助函数也要有独立判据**，且判据的数值噪声必须**远小于**它要检测的信号。
  测试代码的 bug 和被测代码的 bug **症状一模一样**——曾有 helper 把 `inverse(view*proj)` 写成
  `inverse(proj*view)`，在 `view = identity` 下**恰好正确**（两种顺序此时相同），换真机位才炸；
  而该 helper 的世界空间版在 near/far 比极大时 float32 反投影误差就淹没了信号（判据遂改到视空间做）。
- **断言要照源码写，不照记忆写**：一轮测试里写出过 10 处「我以为的行为」，**全部是错的**
  （段名、枚举拼写、fallback 语义、"有没有某个守卫"都会记错）。**先读实现再写期望**，否则写出来的
  是「测试在教引擎怎么改」而不是「测试在验引擎做了什么」。
- **断言独立于实现**：期望值来源 = 数学契约 / 闭式解 / 实机实测，不来自记忆也**不抄被测码**。
  与上一条不矛盾：照源码写是"先弄清引擎做了什么"，独立于实现是"期望值的**出处**必须是被测码之外的第二判据"。
- **对账伙伴模块：判据必须钉「序/映射」，不能只钉聚合量**（2026-10-12 实测）。CPU 参考实现将来要与
  GPU 版逐元素对账 ⟹ 遍历序本身就是契约的一部分。实测把逐三角载体改成**前插**（全局逆序）：
  `total` / `negative` 两个聚合量**一位不变**，只有逐序列断言能红——若只测聚合量，GPU 对账会
  **逐元素静默错位还报"对上了"**。附带把"输出形态开关"（要不要逐元素载体）也当契约钉住。

## 确定性

- 随机性只用 `tests/test_support.cppm` 的 `Lcg` + 写死种子，禁 `rand()`/`random_device`
  （真随机的失败无法重跑，"上次跑过"≠"这次验的是同一组输入"）。

## 变异与验收

- **验证靠变异测试**：改坏被测数据逐个确认测试变红——**"测试通过"不等于"测试有效"**。
- **每条测试带「变异红线」声明**：文件注释里写清"哪个变异让我红"；答不出 = 摆设，不配进门。
  范例 = `tests/test_frisvad_tangent.cppm`。worker 交付的测试由主 agent **当场变异验红后才入账**，
  且质检变异形态与 worker 所验不同。🔴 **这一条验的是"判据有没有牙"，不是"用例跑没跑过"**——
  两者别混。
- **子 agent 的"执行"与"推导"分开对待**（2026-11-20 用户裁决）：同机、同命令、落盘可查的
  测试执行与读数**信任它、不重跑**（重跑是纯烧时间）；主 agent 的校验对象是**推导与归因**——
  数学、口径、单位、"这个数说明了什么"。本项目实测抓到的错全在这一层：把"5×5 邻域
  `dot>0.5` 占 51%"读成"空间核收得到抽头"（代入引擎真正的 `exp(−(1−dot)²/2σ²), σ=0.05`，
  该点权重是 `exp(−50)≈0`，方向反一个数量级）· 把 yaw 下历史长度中位 8 读成"置信度裁剪到 8 帧"
  （代码里该分支默认 0，8 是法线判据频繁判死后的残留）· 用被 albedo 纹理支配的 32×32 块 std
  判"降噪生效"（上游噪声降 20% 它也能不动）。
- **来源可疑时复核"来源"，不是重跑**：`cp -a` 保留 mtime 导致 ninja 跳过重编、基线二进制配新
  SPV（push 36B vs 40B）在本项目都真发生过，并各自造出过相反结论。一条 `sha256sum` / 命令核对
  几秒钟就够——那是验来源，不是验执行。
- **变异回滚只准文件备份 `cp`，禁用 `git checkout -- <file>`**：本批未 commit 的实现体会被一起
  冲掉（踩过：后续变异全变 MUTATE-FAILED，白跑一轮）。要么先 commit 再 checkout，要么
  `cp f f.bak` → 跑 → `cp f.bak f`。
  **⚠ 同一条防线的三个「陈旧二进制」变体（2026-10-10 实测各踩一次，全都表现为假绿/假红）**：
  ① 备份**别保留 mtime**——`cp -p` / Python `shutil.copy2` 会让回滚后的源文件比构建产物还"旧"，
  ninja 判定无需重编，症状是"回滚了测试仍红"（真相是二进制还是变异那份）；用不带 `-p` 的 `cp`，
  或回滚后 `touch` 一下。🔴 **`mv f.bak f` 还原同样算这一类**（2026-10-25 实测踩到，比 `cp -p`
  更难怀疑）——`mv` 保留的是**备份文件自己的** mtime，而那是变异**之前**的时间戳 ⟹ 源码 grep
  证明已正确还原、测试却仍报变异时的红，`touch` 一下即绿。别凭「`mv` 不改内容，总不会改时间」
  的直觉把它排除掉。
  ② 变异脚本**必须显式建测试目标**——`tests/` 是 `EXCLUDE_FROM_ALL`，`just build` **根本不编**
  `rgl_tests`，拿它跑变异 = 全程旧二进制 = 变异"全绿"。要 `cmake --build build --target rgl_tests`。
  ③ 变异脚本**必须核对构建自身的返回码**——`cmake ... | grep error; echo $?` 拿到的是 **grep 的**
  退出码（恒 0），构建失败会被读成"编译通过 + 测试全绿"（2026-10-10 实测踩过，一条本该红的变异
  被读成绿，差点当成"测试无效"的结论入账）。要么不管道直接取返回码，要么用 `PIPESTATUS`。
  2026-10-18 又一种触发方式：clang 22 在"shader 变更引发大量模块重建"的构建里约 20 次撞 2 次
  **SIGSEGV**（崩在与本任务无关的 TU 上，**原样重跑即过**）——不取返回码，它就是"编译通过 + 全绿"。
  ⚠ **这条随机抖动 = llvm/llvm-project#170099**：2026-11-12 起本机 `clang-22.1.8` **build 3**
  （binhost user patch）已修复（最小复现 20/20 崩 → 20/20 过；读数 →
  `docs/还债实测数据.md` §6）。**下面两种形态（半写 BMI / 陈旧 TU 产物）不是它**，build 3
  不修，仍按原处置；未打补丁的机器仍会撞。
  🔴 **但 SIGSEGV 连续崩同一个 TU 时就不是抖动**（2026-10-25 实测：变异构建中途失败留下**半写
  BMI** ⟹ 之后连 3 次崩在同一个无关测试 TU，`error: clang frontend command failed with exit code 135`）。
  此时**继续重试是白费**，正解 = 先 `just build` 把引擎库 BMI 重建完整，再建测试目标
  （同族先例 = AGENTS 给 `source_checks` 记的「libclang 读半写 BMI 会崩，勿删该 add_dependencies」）。
  **区分办法**：随机抖动（#170099）每次崩的 TU 不同、重跑即过；半写 BMI 每次崩**同一个** TU、重跑必崩。
  第三种形态（2026-10-25 实测，同族但解法不同）：**改某些被大量 TU import 的模块**（实测 =
  `scene_context.cppm`）后，某个固定测试 TU（实测 = `test_render_list_light.cppm`）**必崩**
  （exit 139/135），重跑与重建引擎库都躲不掉 ⟹ 既不是抖动也不是半写 BMI，是那个 TU 自己的
  旧产物与新 BMI 不兼容。**解法 = 删该 TU 的产物再建**：
  `find build -name "test_render_list_light*" \( -name "*.o" -o -name "*.pcm" \) -delete`。
  ⚠ 别把它读成「我的改动有错」——先删产物重试，再判红。
  **补充（2026-11-05）**：改 `render_target_cache.cppm` 后实测触发同形 = `test_taa_cross_frame` /
  `test_view_light_rebase` 两个 TU 确定性 SIGSEGV；删这两个 TU 的 `.o/.pcm`
  （`find build -name "test_taa_cross_frame*" -o -name "test_view_light_rebase*" ... -delete`）再建即过。
  变异工装应把这条并与上面的重试循环一起内置。
  🔴 **`build/checks_cache/` 里同一个源文件有【多代】缓存**（键是内容哈希，不清理）。**跨代取最大值当"当前值"读会读到旧构建的数**
  （2026-10-26 实测：主 agent 这样读出「某文件 488 行、函数 114/102/100/81」并据此派工，真实值是 375 / 63，
  前提整个不成立）。**要当前数字就现算**：`python3 tools/checks/main.py --build-dir build --only style --file-threshold 1 --func-threshold 1`
  （护栏口径 = token 级代码行，去注释去空行，**不是 `wc -l` 也不是 grep**）。
  🔴 **变异工装必须内置「构建失败就重试」的循环**（2026-10-26 实测：一轮里 `just test` 首跑崩 1 次、
  7 条变异中 3 条连崩 3 次）。工装不重试 ⟹ 某条变异读成 BUILD-FAILED，而**它后面那条「还原后基线」
  的构建同样会崩** ⟹ 拿陈旧二进制读基线 = 假红，一整轮变异读数作废。
  🔴 而**在拿到构建 RC=0 之前，任何测试输出都不许读**（本轮主 agent 与两批 worker 各栽一次，
  读到的都是陈旧二进制的假绿）。
  🔴 **`-tc` / `--test-case` 匹配 0 例 = 假绿**（2026-11-15 实测）：用例名写错、或被改名时，
  doctest 以 rc=0 退出并打 `test cases: 0`；工装必须断言**至少 1 例命中**，否则"变异红/绿"
  全是空转。
  🔴 **`echo "[…] rc=$?"` 里同一条命令的 `$(date)` 会先把 `$?` 改掉**：看起来在取上一条命令的
  返回码，实际取的是 `date` 的 0 ⟹ 失败读成成功。先把 rc 存变量（`rc=$?`）再 echo。
  🔴 **同名 `TEST_CASE` 重复 = 用例数静默变多**（2026-11-15 在 `test_restir_gi_algebra.cppm`
  实测两条同名同 op 的 probe 并存）：doctest 不报错、两条都跑；按名字数，不按文件行数数。

  ④ **每条变异还原后必须重跑基线并断言全绿**——①②③ 都是"防"，这条是"测"：未预料到的陈旧产物
  或还原残留，会在还原后的基线重跑里当场现形，而不是把后面一整轮变异读数静默污染。
  （2026-10-12 实测：harness 用 `shutil.copy2` 还原 → 保留旧 mtime → ninja 判定无需重编，
  明明违反了①却没人出声，直到某条变异"该红不红"才追回来。）
- **谓词类变异要保留参数使用**：`return false` 直接 `-Werror=unused-parameter` 编译红，拿到的是
  「编译失败」而非「测试判据红」——写 `x && false` / `x || true` 才测得到判据本身。
- **对空集合的断言要加前提守卫**：`for (x : all) 断言(x)` 在 `all` 为空时恒真 = 假绿。先钉
  `!all.empty()`（或断言总数）再遍历。
  **同一类错的第二个形态（2026-10-12 一晚犯两次）**：契约类断言长在**被测机制无能为力的输入**上——
  例：钉"`wantPerTriangle=false` ⟹ 输出载体为空"，却把它写在 `count = 0` 的用例里（那时载体本来就空）
  ⟹ 把 `if (flag)` 整个删掉测试仍全绿。**先问"这条断言的输入形态能不能违反这条契约"**，
  不能就换输入（`total > 0` 的那条路径）再断言。
- **变异要测「弱化」，不只测「删除」**：`a != b` 改成 `a > b` 这种"本地正确的另一半"是判据最真实的
  漂移形态，而"摘掉整条判据"的变异**看不见它**（实测：删除版红、弱化版全绿）。推论：**对称判据的
  每一半边各要一条用例**（空洞 / 重叠、上界 / 下界、前缀 / 后缀），一条"半边"用例会被后来人读成
  "整条已验"。
- **教训条目带「沉淀地址」**：收账时裁决三选一——`TEST: <路径>`（断言已存在/新增）/
  `GUARD: <机制>`（工具护栏，做不掉就先记债）/ `DOC: <理由>`（硬件观察/决策记录/负知识——
  断言写不出来的才准留纯文档）。文档只记录不阻止，防线是测试和护栏。
  **DOC 的落点 = 当前任务文档**（全局调试历史已删，2026-10-08）；被实测推翻的旧教训**直接删**，
  不留"旧结论 + 更正注记"双层 → skill `rgl-doc-placement` §教训怎么写。

### 变异测试的加载机制（2026-11-14：别把变异做成重编译）

**先按被测目标选机制；"重建整个测试二进制"是最后手段，不是默认。** 判据 = 这个变异要证明
"哪条判据能红"；能红的对象不同，加载方式就不同：

| 变异目标 | 默认机制 | 代价 / 边界 |
|---|---|---|
| 数据 / 参数 / 判据表 | **lua_cpp**（阶梯 1/3 → skill `rgl-lua-pilot`） | 零编译；只搬数据，不为变异给逻辑加 Lua 消费者 |
| **shader 函数体 / 常量** | **只重编消费它的那个 entry 的 SPV** | 一次 slangc + 跑测试二进制；不改 C++、不跑 `just reflect` |
| C++ 纯逻辑 / 模块叶子 | **优先 Boost.DLL 插件**（模块 `.o` 静态链进 `.so`）；否则单 TU 小测试程序 | 实测 15–167×；红的对象是探针，不是 `rgl_tests` |
| 契约 / 绑定 / push 布局 / schema | `just reflect` + 全量构建 | 贵，但这是契约变更，不是变异测试 |

**Slang 没有"只编 import 的那一份再链接"**：每个 entry 把 import 的模块**整体编进自己的
SPIR-V**。`-emit-ir` 只缓存前端，entry 的 codegen 仍然要跑。所以便宜的单元是 **entry**，
不是被 import 的那个文件。

**shader 变异的快速回路**（确切 flags 从 `build/build.ninja` 的 custom command 抄，别手写；
下面是 `tests/shaders/restir_gi_algebra.comp.slang` 的实测形状）：

```bash
cp rgl/shaders/<unit>.slang /tmp/<unit>.bak     # 不带 -p，别保留 mtime
# <改 shader>
slangc tests/shaders/<probe>.comp.slang \
  -target spirv -capability spvDescriptorHeapEXT -profile sm_6_6+spirv_1_6 \
  -fvk-use-scalar-layout -I tests/shaders -I rgl/shaders \
  -o build/tests/generated_shaders/<probe>.comp.spv
sha256sum build/tests/generated_shaders/<probe>.comp.spv   # 必须与变异前不同
build/tests/rgl_tests --test-suite=gpu -tc="<用例名>*"
cp /tmp/<unit>.bak rgl/shaders/<unit>.slang
# <同一条 slangc>；重跑基线断言全绿
```

- 测试二进制在运行时 `ifstream` 读 `RGL_TEST_SHADER_DIR` 下的 SPV（`tests/test_restir_gi_algebra.cppm`），
  所以换 SPV 不需要重编 C++。
- 引擎侧同理：只重编受影响 entry 的 `build/rgl/generated_shaders/*.spv`，再跑 imgqa；
  它的过期守卫按 mtime 比，重编过就放行。
- **只对 body/常量成立**：动绑定/push/schema 会让反射与描述符错位，必须 `just reflect` + 全量。
- 绕过 `just reflect` 时 `rgl/generated/reflection_manifest.txt` 是旧的；测试二进制不读它，所以无害，
  但工装**必须断言 SPV 的哈希/mtime 真的变了**，否则拿旧 SPV 读出假绿。

**Boost.DLL 的实测结论**（`script_spike` + 2026-11-15 独立 worktree 的 `mut_boost_spike` 工装）：

- vcpkg：主树**已经**是 Boost 1.91（安装根里有 `boost-headers_1.91.0` / `boost-program-options_1.91.0`）；
  加 `boost-dll` 的 patch 实测**净增 9 个 port、不升版本**。1.91 默认要链 `boost_filesystem`，
  加 `-DBOOST_DLL_USE_STD_FS` 回到头文件模式。
- 宿主 exe `-Wl,--export-dynamic`；插件经 BMI `import` 模块，导出 `extern "C"` 的 POD 描述符 +
  函数指针；宿主 `boost::dll::shared_library(..., rtld_now | rtld_local).get<...>()` 取符号。
  接口面只放 POD（跨 dlopen 传 C++ 类型 = 绑死两侧 BMI/stdlib），并带 `abi_version` + 源码签名
  （`-DMUT_SIG_STRING`）——防"改了源码但没重编插件"读成假绿。
- **实测倍率**（同机、主链在跑、单线程插件路径；基线从主树 `.ninja_log` 只读摘取）：
  - `rlbase` 模块叶子纯函数一行变异：插件重编 BMI+.o+so = **1.05 s**，基线（重建引擎 +
    `rgl_tests`）= **175.4 s** ⟹ **≈167×**；
  - 测试镜像 / 纯函数探针一行变异：插件单 TU = **0.47 s**，基线（改一个测试 TU + relink）=
    **7.0 s** ⟹ **≈15×**；
  - 宿主加载 + 12 条断言 = **1 ms**。
- 适用面比"函数本来就在可加载单元里"更宽：**模块叶子纯函数**也能走——插件把模块的 `.o`
  静态链进 `.so`，改模块只需重编 BMI + 插件，不碰引擎 / `rgl_tests`。
- **它证明的是"哪条断言抓得住这个变异"，不是"生产里那份代码被改了"**：红的对象是探针进程，
  不是 `rgl_tests`、不是引擎里的符号；所以它不能替代测试文件进门禁，只能替代"为了看断言会
  不会红而重建整个测试二进制"。对 shader 函数体走 entry SPV；对契约 / 绑定 / schema 走
  `just reflect` + 全量。
- 工装（仓库外）：`/home/robin/program/RGL-mutboost/mut_boost_spike/`（`mut_iface.hpp` /
  `mutant.cpp` / `host.cpp` / mutate.py / readings.md——后两个不带反引号：它们是**仓库外**文件，
  裸名进反引号会被反引号指针对账判成悬空指针）；`vcpkg.json` patch = 同目录
  `vcpkg_boost_dll.patch`。落地前要在主树空载时 `just config` 一次并核对 vcpkg 计划；再用一条
  模块变异对 `rgl_tests` 复核归因（探针的 6 组断言与真测试是否同样红）。

**串行独占**：变异工装必须一条链一把锁。两条链同时跑会撞 `just build` 与 `pgrep rgl`，
读数和构建都会作废（2026-11-14 C2 实测两次）。这与上面 ④「还原后重跑基线」是同一条纪律的
两个面。

## 负知识的作用域（登记反模式 / 作废结论）

- **作用域已机制化，别在文档里重述**：imgqa 反模式登记现在是
  `AntiPatternInfo{name, scope, why, stillOpen}`——`scope`（算子/激励/论域/基线）排第 2 位
  **无默认值 ⟹ 漏填是编译错误**；`stillOpen`（**未被否、仍然要做**的部分）由 `imgqa selftest`
  强制非空且必须含反引号包裹的具体命令名。**读反模式必须连 `stillOpen` 一起读**：作用域读宽一格
  就连带冻掉后来真正需要的激励（真发生过：否的是"L1 总量"这个**算子**，被读成"移动机位不值得测"，
  那个激励白冻两天，而后来唯一抓到根因的判据用的正是它）。
- **作废一条结论必须挂重测债编号**，不许只写"已作废"。作废本身往往是对的（读数跑在坏构建上），
  真正的债是修好后没人回去重跑。

## 运行与工具

- 单测结果以 `just test` 为准（它先构建再跑）；**直接跑 `build/tests/rgl_tests` 可能拿到陈旧二进制**。
- 设备级用例写进 `TEST_SUITE("gpu") { … }`（本构建不用 tag 形态），在无设备机器上**必须 FAIL
  不 SKIP**——静默跳过 = 假绿。
- **判据工具自己要有自检**：闭式解探针的 PNG 读图器配了编解码**往返自检**（各 filter 编码 → 读回 →
  逐像素比对）。不测这段，编码器一旦写出非 0 filter，读图器会静默读错像素，而"闭式解不符"会被一路
  归因到着色链上——那是最贵的一种假线索。

## modules 环境坑

- **modules 下 `std::initializer_list` 不从 `import` 带进来**：要用 `for (x : {a, b})` 或
  `extent = {w,h,1}`，本 TU 的 GMF 里**必须有一个真 STL 头**（如 `#include <initializer_list>`），
  只 include doctest 不够。症状很有欺骗性：花括号推不出类型后退化成 void，报
  「ambiguous with void」或「initializer_list was not found」，离真因两跳。
  同目录用 `<cmath>` 的测试文件是**巧合受益者**，不是范例。
