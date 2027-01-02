# tools/mutation —— 变异工装（Boost.DLL 插件路径）

一句话：**改一处 C++ → 只重编插件这一个 TU → 亚秒到秒级出「哪条断言为哪个变异变红」**。
它是一台**快速 oracle**，用来回答"这条判据抓不抓得住这个错法"，不是回归网。

本目录从已验证的 spike 工装（2026-11-15 那轮实测，未提交的 worktree 目录）搬进来，
改成能进仓库的形态：接进 CMake、接进 `just mutation`，读数规则不变。

## 怎么跑

```bash
just config && just build            # 依赖（boost-dll 已在 vcpkg.json）+ 常规构建
just mutation                        # 9 条示例变异整轮：改→编→跑→还原→复跑基线，逐轮记账
just mutation -- --list              # 列出变异与各自"预期红的 (列, 断言)"
just mutation -- --only M6 --repeat 3    # 只跑模块体变异，取三把读数
just mutation -- --baseline          # 只重编 + 跑基线（怀疑工装自己坏了时用）
```

台账 = `build/tools/mutation/mutation_ledger.tsv`，一行一轮，列里同时有
`red / expected / verdict` 和 `build_ms / host_ms` ⟹ 红绿读数与计时读数同一份文件，
不用跨日志拼。

产物两个（都在 `build/tools/mutation/`）：`kdx_mutation`（宿主）、`libkdx_mutation_taa.so`（插件）。
手动跑一次宿主（`--baseline` 之外的调试路径）：

```bash
SIG=$(python3 tools/mutation/mut_sig.py --sources \
        tools/mutation/plugin_taa_jitter.cpp tools/mutation/mut_iface.hpp kdx/base/render_math/taa_jitter.cppm)
build/tools/mutation/kdx_mutation build/tools/mutation/libkdx_mutation_taa.so "$SIG"; echo rc=$?
```
（不传签名也能跑，但会少掉"跑了旧 .so"那一层保护 —— 宿主会印一行 ⚠ 提醒。）

## 被测的是什么

靶子 = `kdxbase` 的叶子纯模块 `kdx/base/render_math/taa_jitter.cppm`（纯函数、零设备依赖，
主链已有 `tests/test_taa_jitter.cppm` 在守它）。一个 `.so` 里并存**两份被测实现**，
宿主把同一批断言各跑一遍，输出一张矩阵：

| 列 | 被测的是谁 | 变异落点 | 需要重编 |
|---|---|---|---|
| `direct` | `import taa_jitter;` 后调模块里那份（kdxbase 的 `taa_jitter.cppm.o` 链进 .so） | `kdx/base/render_math/taa_jitter.cppm` | 该模块的 BMI + .o + 插件 |
| `mirror` | 插件自带的抄本（`MIRROR BEGIN/END` 段） | 插件这一个 TU | **只有插件** |

于是"哪条断言为哪个变异变红"直接落在台账的 (列, 断言) 两栏；而"镜像变异绝不可能红在
direct 列"是**结构**保证（`mutate.py:mirror_span` 只在 MIRROR 段内替换），不靠人小心。

断言的期望值全部**独立于被测实现**（A1 = 主链测试文件那张 numpy 复算的位型表当外部锚点、
A2 = Halton 定义式手算、A3 = 整数位反写有理式、A4 = FSR vendor **公开头文件**的档位表、
A5 = 除零护栏的反向用例、A6 = 跳切阈值两侧各一条）。

## 为什么快（读数全是这台机器跑出来的，2026-11-15 04:2x–04:3x，24 核）

每台机器/负载不同，这些数**绑本机**。台账 = `build/tools/mutation/mutation_ledger.tsv`
（红绿与 `build_ms`/`host_ms` 同一行），归因对照 = `/tmp/opencode/m6_attribution.log`。
跑时 `/proc/loadavg` 记在下面每组的括号里。

| 环节 | 中位读数 | 出处（怎么复核） |
|---|---|---|
| 宿主：Boost.DLL 加载 + 12 条断言（含 1024×2 对拍） | **1–2 ms** | 台账 `host_ms` 列（11 行，全在 1–2 ms） |
| 插件 TU 编译（把 CMake 那条编译命令原样重跑） | **0.34 s**（0.29/0.34/0.39） | `ninja -C build -t commands tools/mutation/libkdx_mutation_taa.so` 第 269 条 |
| 插件 `.so` 链接 | **0.05 s**（0.04/0.05/0.05） | 同上一条的第 270 条 |
| **镜像变异那一轮**的构建（`--target kdx_mutation_taa`） | **1.42 s**（1392/1411/1419/1424/1426） | 台账 M1–M5 的 `build_ms`（起跑时 load 0.98） |
| **模块体变异那一轮**（重编 taa_jitter 的 BMI+.o → relink kdxbase → 再编插件） | **1.91 s**（1871/1902/1914/1916） | 台账 M6–M9 的 `build_ms`（同一轮） |
| 主链同形对照：**同一条 M6** → 重建 `kdx_tests`（同 worktree、同 `-j8`） | **43.4 s**（还原后重建 42.9 s） | `m6_attribution.log`（load 6.4→4.6） |
| 主链**一轮**口径（改 `kdx/` C++ → 引擎 + `kdx_tests` 两段） | 175.4 s ⟹ 🔴 **不是本次跑的** | 搬运前那轮实测从主树 `build/.ninja_log` 只读摘出（spike 工装里的读数汇总文档，未随本 patch 提交） |

同一批变异总共跑过三把整轮/半轮，绝对值随负载摆动但同形（台账样本批在 `/tmp/opencode/`）：
镜像 1.39 / 1.42 / 1.44 s，模块 1.91 / 1.98 / 2.04 s。

倍率（**同落点才比**）：

- 模块体变异：**1.91 s vs 43.4 s ≈ 23×**（两边都在这个 worktree、都是 `-j8`；我这边 load ≈1、
  对照那次 load 4.6——方向上把倍率算小了，不是算大）。对照口径里**不含** `kdx` 可执行本身
  （它不在 `kdx_tests` 的依赖图里）；含它的是上面那个 175.4 s 的一轮口径 ⟹ **≈92×**。
- 镜像变异：**1.42 s**。与它同形的主链对照是「只改一个测试 TU → relink `kdx_tests`」
  = 7.0 s（🔴 这条**我没跑**，是搬运前那轮从主树 `.ninja_log` 摘的）⟹ **≈5×**。
  别拿 175 s 跟镜像比：那是模块体落点，不同形。

1.42 s 里真正的编译工作只有 0.39 s，剩下的是**每轮固定开销 ≈1 s**（两件事并行，各自实测）：

- CMake 的模块依赖扫描 `clang-scan-deps` = **1.08 s**（单独构建
  `tools/mutation/CMakeFiles/kdx_mutation_taa.dir/CXX.dd`）——它要把 20 MB 的 `kdxstd.pcm` 再读一遍；
- 反射输入哈希检查 = **1.0 s**（`ninja` 空转时只剩这一条边；它挂在 `kdxbase` 上，
  所以任何链 kdxbase 的 target 每次构建都付）。

这两条都不在工装手里（一个是 CMake 的原生模块扫描、一个是引擎构建的护栏）。搬运前那轮手工
脚本没有它们，所以只有 0.47 s/轮；换来的是"用仓库正常的构建配置"，代价说清楚比藏起来好。
想再快一档就得绕开 CMake（手喂 `-fmodule-file=`），那时 `direct` 列吃的就不再是主链同款产物了。

快的原因只有一条，但它很脆，改动本目录前先看清：
**插件 target 只链 `kdxbase`，永远不把 `kdx_tests` / `kdx` 拉进构建图。**
一旦有人"顺手"让它链 `kdx_tests`，这条回路的代价就回到主链量级，而它看起来一模一样能跑。

## 归因与真 `kdx_tests` 的一致性（**已实测一次**，2026-11-15）

同一条 M6（`kdx/base/render_math/taa_jitter.cppm` 里 `i % base` → `i / base`）两边各跑一次：

| | 红什么 | 耗时 |
|---|---|---|
| 变异工装 | 只红 `direct` 列的 A1/A2/A3（mirror 列全绿 ⟹ 被测的确实是模块里那份） | 1.91 s |
| 真 `kdx_tests`（1252 例，gpu 套件除外） | **5 条用例红**（4157 条断言失败）：`haltonSequence 逐项对上定义式` / `haltonDouble：…精度关系` / `taaJitterPixels` ×2 / `批 13.5 静止机位不变量` | 43.4 s |

结论（这就是"能不能进流程"的判据）：**方向一致**（都抓到、都归到 Halton 那几条判据上），
**覆盖面探针更窄**——它没有 `taaJitterPixels` 与"静止机位不变量"这两层（C ABI 里没有那两枚入口）。
所以它当"这条判据抓不抓得住"的快速预检成立，**不能**当回归网：预检绿了不代表 `just test` 绿。


## 四道防"假绿"的机制（在代码里，不在注释里）

1. **构建签名**：`mut_sig.py`（算法唯一实现）按「插件源 + 接口头 + 被测模块源」的内容算哈希，
   CMake 构建期生成 `mut_sig_generated.h` 烧进 `.so`；宿主比对**当场重算**的期望值，
   不符 → 退出码 200 并点名"加载的是旧 .so"。
2. **断言条数钉死**：宿主每列必须执行恰好 6 条断言，否则退出码 201。这是 doctest
   `-tc` 打空（0 例也算绿）那一类假绿的对应物——删一条断言忘了同步常量 = 当场硬失败。
3. **描述符空指针 = 拒载**（退出码 206）：插件"没接上被测实现"时不许退化成"该断言跳过"。
4. **还原后必须复绿**：每轮 `cp` 备份（不保留 mtime）→ 还原 + `touch` → 重编 → 重跑基线；
   基线不是 0 红就 `INTEGRITY-FAIL` 整轮作废。**禁用 `git checkout`** 还原（会冲掉同批未提交实现）。
   另有开工前检查：若存在上一轮 Ctrl-C 留下的 `.mutbak`，直接拒绝起跑（源可能还带着变异）。
   `.mutbak` **刻意不进 `.gitignore`**：它留下来就是"源里可能还有变异"的证据，该被 `git status` 看见。

自检也进台账（`--guards`，默认开）：G1 传错签名必须 rc=200、G2 插件缺失必须 rc=205。
**没被自检覆盖的**：201 / 206 两条码是写出来的判据，本工装没有构造出触发它们的用例
（要造第二个"故意空槽"的插件 target，收益不抵多出来的构建面）——用它们之前知道这一点。

## 边界（**证明了什么 / 没证明什么**）

证明了的：
- 纯 C++ 模块（kdxbase 叶子）经 BMI `import` 编进 `.so`、Boost.DLL 加载、经稳定 C ABI 调用，
  在 clang 22 + `-std=c++23` + CMake 原生模块扫描下可用；`direct` 列的红/绿**确实跟着模块
  源码变**（M6/M8/M9 只红 direct，M1–M4 只红 mirror）。
- 这条回路的耗时，以及它与主链重建的倍率。

没证明的（别当已证明用）：
- 🔴 **主程序进程里那份实现没被替换**。红的对象是这个探针进程，**不是 `kdx_tests`、不是引擎**。
  所以它是"哪条判据抓得住这个变异"的快速 oracle，**不能替代测试文件进门禁**。
- 跨 dlopen 边界的异常 / 生命周期没测（接口面刻意只放 POD + 函数指针，把这个问题挡住）。
- 对 shader 函数体、契约/绑定/schema **不成立**（那些走 entry SPV / `just reflect` + 全量）。
- 被测模块必须是**叶子纯模块**（import 面 ≤ {kdxstd}）；换靶子见下节。
- Windows 路径（`.dll` 命名、PATH 找插件）**未实测**，代码里只按平台换了后缀名。

## 换被测模块要动哪几处（三条，少一条就是半吊子）

1. `CMakeLists.txt` 的 `KDX_MUTATION_TARGET_MODULE`（签名输入 + DEPENDS 都跟着它）。
2. `plugin_taa_jitter.cpp` 的 direct 转调函数 + `mut_iface.hpp` 的描述符字段（换 ABI 就 +1
   `MUT_ABI_VERSION`）。
3. `mutate.py` 的 `SIG_PATHS`（顺序必须与 CMake 的 `--sources` 一致）+ 变异表锚点 +
   宿主断言集。

> 更硬的做法（还没做）：在 `kdx/CMakeLists.txt` 登一份「kdxbase 里 import 面 ≤ {kdxstd} 的
> 模块清单」，工装按清单挑靶子 —— 比注释可靠。现在这份"叶子"性质靠人看。

## 环境依赖与已实测到的坑

- `vcpkg.json` 需要 `boost-dll`（主树 HEAD `88015581` 已引入）。编译必须带
  `-DBOOST_DLL_USE_STD_FS`：boost 1.91 起 boost::dll 默认不再纯头文件，不加就要链
  `boost_filesystem`。加了它**只吃头 + `-ldl`**（CMake 里 = 链 `Boost::headers` + `${CMAKE_DL_LIBS}`）。
- 宿主用 `lib.get<const MutDescV1*(void)>(...)` 取**函数类型**，不是函数指针类型：
  对指针类型 boost::dll 会按"数据符号"解读地址，把函数体首字节当指针调用 → 立刻段错误。
- 🔴 **别为了单独计时去手跑 `ninja -t commands` 打出来的编译/链接命令**：产物会变成 ninja 不再
  预期的状态，实测下一次构建当场断言崩
  （`ninja: src/build.cc:435: Plan::RefreshDyndepDependents: Assertion 'edge && !edge->outputs_ready()' failed`）。
  恢复办法（本次实测有效）= `touch` 源文件再构建。要计时就读台账的 `build_ms`，或整轮
  `ninja -C build tools/mutation/libkdx_mutation_taa.so` 计时（本文那两条 0.34 s / 0.05 s 是这么量的：
  取命令跑完之后必须立刻 touch 源文件重建一次，把记账恢复）。
- **本工装不进 `just gates`、不进 `tools-check`**（用户划的边界）。要让它成为门禁的一部分，
  先回答"红的是探针，谁来看"这个问题，别只加一行 `just mutation`。
- 离线/无网机器上 `just config` 需要 vcpkg registry 可达。本次在 worktree 里的变通（**只读主树**）：
  把主树 `build/vcpkg_installed` reflink 一份到 worktree 的 `build/`，再
  `cmake ... -DVCPKG_MANIFEST_MODE=OFF -DVCPKG_INSTALLED_DIR=<worktree>/build/vcpkg_installed`，
  并用 `SLANGC_DIR=<主树>/build/_deps/slang-prebuilt-src/bin` 跳过 slang 的 FetchContent。
  这只是**开发期绕网**的跑法，不是给 CI 的配方（CI 该有网或有 vcpkg 二进制缓存）。
