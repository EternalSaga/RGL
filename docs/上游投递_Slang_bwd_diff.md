# 上游投递计划：Slang 2026.16 跨模块 `bwd_diff` 间接链导数丢 0

> 状态：已入库最小复现包与复现脚本，尚未向 shader-slang/slang 提交 issue。
> 复现包位置：`tools/upstream/slang_bwd_diff_repro/`；英文 issue 草稿见本文 §3。
> 事实基线（2026-12-31 实测）：`2026.16` 复现；`2026.22.1` 不复现（已修复或行为已改变）。
> 平台 Linux x86_64，编译器 g++ 16.2.1，目标 `-target cpp`。

## 0. 结论摘要（含对早先记录的更正）

- **bug 形态**：被 import 的模块 A 里的 `[Differentiable]` 叶子函数 `inner`，与模块 B 里调用它的
  `[Differentiable]` 外层函数 `outer`（B `import` A），在入口模块 C 中同一次编译里既被**直接**
  `bwd_diff(inner)`，又被**间接** `bwd_diff(outer)` 链到 `inner` 时，`outer` 的反向传播函数被
  生成为零桩（只把输出导数置 0，不调用 `s_bwdProp_inner`），导致间接链梯度为 0。
- **最小触发条件需要三个模块**：`inner` 在 A、`outer` 在 B（B import A）、入口在 C（import A 与 B），
  且入口里直接 `bwd_diff(inner)` 出现在间接 `bwd_diff(outer)` **之前**（按声明/生成顺序）。
  标量 `float` 就够，不需要 `float3` / `dot`。
- **版本实测**：`build/_deps/slang-prebuilt-src/bin/slangc`（2026.16）`direct=4 / indirect=0`；
  系统 `/usr/bin/slangc`（2026.22.1，Gentoo）`direct=4 / indirect=4`，**不复现**。
- **对早先记录的更正**：早先记录的「系统 slang 2026.22.1 仍复现」以及「`upscaleRgbToLuma`
  两模块样例 direct=1/indirect=0」不成立。该临时样例把 `outer` 写在入口模块里（不满足上面的
  三模块条件），且当时用 ctypes 的 `c_float * 3` 传 `float3` 按值形参，x86_64 ABI 下实际按指针
  传参而错位读出假的 `indirect=0`。改用 C++ 驱动按结构体传参后，该两模块样例在 2026.16 与
  2026.22.1 都是 `1 / 1`（正确）。
- **本仓规避仍需要**：`cmake/SlangFetch.cmake` 仍 pin `2026.16`，薄包装规避继续保留；切到
  2026.22.1+ 并用本文复现脚本确认 `--expect-fixed` 后再移除（见 §4）。

## 1. 最小触发条件与最小性对照

对照实验（标量 `float`，`inner(x)=x*x`，`outer(x)=inner(x)+1.0`，x=2.0，期望 direct=4、indirect=4；
两版实测结果）：

| 形态 | 2026.16 direct/indirect | 2026.22.1 direct/indirect | 是否复现 |
|---|---|---|---|
| 单文件：inner/outer/入口同文件 | 4 / 4 | 4 / 4 | 否 |
| 两模块：inner+outer 同在模块 B，入口 import B | 4 / 4 | 4 / 4 | 否 |
| 两模块：inner 在 A，outer 写在入口里 | 4 / 4 | 4 / 4 | 否 |
| 三模块，入口先直接 `bwd_diff(inner)` 再 `bwd_diff(outer)` | 4 / 0 | 4 / 4 | **仅 2026.16** |
| 三模块，入口顺序互换（先间接后直接） | 4 / 4 | 4 / 4 | 否 |
| 三模块，入口只有间接 `bwd_diff(outer)` | 0 / 4（direct 未求） | 0 / 4（direct 未求） | 否 |
| 三模块，直接目标改为入口模块的 `[Differentiable]` 薄包装 | 4 / 4 | 4 / 4 | 否 |

生成 C++ 的证据（2026.16，`repro.slang` 的生成物）：

```cpp
static void s_bwdProp_outer_0(float * _S1, float _S2)
{
#line 8
    *_S1 = 0.0f;
#line 8
    return;
}
```

同形态但入口**只**调间接 `bwd_diff(outer)` 时，`s_bwdProp_outer_0` 是完整的：

```cpp
static void s_bwdProp_outer_0(s_bwdCallableCtx_outer_0 * _S5, float * _S6, float _S7)
{
#line 3 "outer_mod.slang"
    s_paramCtx_s_bwdCallableCtx_inner_0 _S8;
    (&_S8)->value0_2 = (&_S5->value0_1)->value0_0;
    float _S9 = 0.0f;
    s_bwdCallableCtx_inner_0 _S10;
    (&_S10)->value0_3 = _S8;
    s_bwdProp_inner_0(&_S10, &_S9, _S7);
    *_S6 = _S9;
    return;
}
```

2026.22.1 的 `s_bwdProp_outer_0` 也是完整体（含 `s_bwdProp_inner_0` 调用）。因此对这次
bug 的准确描述是：**入口模块先实例化了直接 `bwd_diff(inner)` 之后，来自 imported 模块的
`outer` 的反向传播体退化成了只清零输出导数的桩**；内部根因（编译器哪个缓存/查表顺序出错）
未在本次调研中确认，不在 issue 里猜测。

## 2. 最小复现包与验收读数

位置：`tools/upstream/slang_bwd_diff_repro/`（自包含，不依赖本仓 shader）。

- `inner_mod.slang`（模块 A）、`outer_mod.slang`（模块 B，import A）、`repro.slang`（入口 C）。
- `control_wrapper.slang`：阳性对照，入口薄包装作为直接 `bwd_diff` 目标。
- `run.sh` / `run.py`：调 `slangc -target cpp` 生成 C++，归一化 prelude，g++ 编共享库，
  ctypes 调 `both(x, &gDirect, &gIndirect)`，并按 `--expect-bug` / `--expect-fixed` 返回 rc。

复跑命令与实测输出（日志保存在 build/upstream_slang_bwd_diff/，不入库）：

```sh
tools/upstream/slang_bwd_diff_repro/run.sh \
  --slangc build/_deps/slang-prebuilt-src/bin/slangc --case repro --expect-bug
# RESULT version=2026.16 case=repro direct=4 indirect=0 expected=4 status=BUG_PRESENT ; rc=0

tools/upstream/slang_bwd_diff_repro/run.sh \
  --slangc build/_deps/slang-prebuilt-src/bin/slangc --case repro --expect-fixed
# 同上输出 ; rc=1（反锚：脚本能区分 bug 状态）

tools/upstream/slang_bwd_diff_repro/run.sh \
  --slangc build/_deps/slang-prebuilt-src/bin/slangc --case control_wrapper --expect-fixed
# RESULT version=2026.16 case=control_wrapper direct=4 indirect=4 expected=4 status=FIXED ; rc=0

tools/upstream/slang_bwd_diff_repro/run.sh \
  --slangc /usr/bin/slangc --case repro --expect-fixed
# RESULT version=2026.22.1 case=repro direct=4 indirect=4 expected=4 status=FIXED ; rc=0

tools/upstream/slang_bwd_diff_repro/run.sh \
  --slangc /usr/bin/slangc --case repro --expect-bug
# 同上输出 ; rc=1
```

`run.py` 对系统 slang 的内嵌 prelude 做了归一化（见 §6，只是工具兼容，不影响 bug 定义）；
2026.16 生成的 C++ 本来就是 `#include ".../slang-cpp-prelude.h"`。

## 3. 英文 issue 草稿（可直接粘贴）

仓库未找到 `.github/ISSUE_TEMPLATE`（2026-12-31 探测 raw 路径 404）。以下字段参照相邻
Autodiff issue 的常见结构（Summary / Environment / Steps / Expected vs Actual / Additional）。

```markdown
Title: Imported [Differentiable] callee's backward propagation becomes a zero stub when also directly bwd_diff'd from the entry module

Labels: bug, Autodiff
(Suggested; maintainers may add `reproduced`.)

### Summary

Using `-target cpp`, when a `[Differentiable]` function `inner` lives in imported module A and
another `[Differentiable]` function `outer` in imported module B calls `inner`, then an entry
module C that calls `bwd_diff(inner)` directly *before* `bwd_diff(outer)` generates a zero stub
for `outer`'s backward propagation (it does not call `s_bwdProp_inner`). The direct gradient is
correct; the indirect chain gradient is 0.

### Environment

- OS: Linux x86_64
- C++ compiler: g++ 16.2.1 (used only to compile the generated `-target cpp` output)
- Slang: 2026.16 (GitHub prebuilt `slang-2026.16-linux-x86_64`)
- Also tested: 2026.22.1 (Gentoo `/usr/bin/slangc`) — **does not reproduce** (direct=indirect=4)
- Target: `cpp`
- Flags: none beyond defaults: `slangc repro.slang -target cpp -o repro.cpp`

### Minimal reproduction (3 modules, scalar float)

inner_mod.slang:
```slang
[Differentiable]
float inner(float x) { return x * x; }
```

outer_mod.slang:
```slang
import inner_mod;

[Differentiable]
float outer(float x) { return inner(x) + 1.0; }
```

repro.slang:
```slang
import inner_mod;
import outer_mod;

export __extern_cpp void both(float x, out float gDirect, out float gIndirect)
{
    DifferentialPair<float> d1 = diffPair(x, 0.0);
    bwd_diff(inner)(d1, 1.0);
    gDirect = d1.d;

    DifferentialPair<float> d2 = diffPair(x, 0.0);
    bwd_diff(outer)(d2, 1.0);
    gIndirect = d2.d;
}
```

Build/run: compile `repro.slang` with `-target cpp`, compile the generated C++ into a shared
library, call `both(2.0f, &gDirect, &gIndirect)`.

### Expected vs Actual

Expected (and analytic derivative of `x*x + 1` at x=2): `gDirect = 4`, `gIndirect = 4`.

Actual on 2026.16: `gDirect = 4`, `gIndirect = 0`.

### Generated code evidence (2026.16)

`outer`'s backward prop in the generated C++ is a stub:

```cpp
static void s_bwdProp_outer_0(float * _S1, float _S2)
{
    *_S1 = 0.0f;
    return;
}
```

If the entry module has only the indirect `bwd_diff(outer)` (no direct `bwd_diff(inner)`),
or if the indirect call appears before the direct call, `s_bwdProp_outer_0` is generated with the
full body that calls `s_bwdProp_inner_0`, and the result is 4/4. On 2026.22.1 the full body is
always generated and the result is 4/4.

### Minimal trigger conditions (verified)

- Three modules are required: `inner` in A, `outer` in B (B imports A), entry in C importing both.
  Putting `outer` in the same module as `inner`, or in the entry module, does not reproduce.
- Order matters in 2026.16: the direct `bwd_diff(inner)` must be specialized before the indirect
  `bwd_diff(outer)` in the entry module.
- Scalar `float` is sufficient; a `float3`/`dot` variant behaves identically.

### Workaround

Define a local `[Differentiable]` thin wrapper in the entry module and take `bwd_diff` of the
wrapper instead of calling `bwd_diff` directly on the imported `inner`.

### Additional context

A self-contained reproduction (sources + Python driver + positive-control thin-wrapper variant)
is available; positive control gives 4/4 on both 2026.16 and 2026.22.1, confirming the sample
math is not wrong. Since 2026.22.1 no longer reproduces, this report is specifically for 2026.16.
```

## 4. 本仓规避、移除条件与重开条件

- **当前规避**：`tools/fsr_own_grad/upscale_grad_probe.slang` 与
  `tools/fsr_own_grad/upscale_grad_entry.comp.slang` 用入口本地薄包装，imported 模块的
  `[Differentiable]` 函数只作嵌套被调用方，不作顶层 `bwd_diff` 目标。
- **为什么仍保留**：`cmake/SlangFetch.cmake` 当前 pin `SLANG_VERSION = 2026.16`；该规避在
  2026.16 与 2026.22.1 都通过梯度对拍。
- **移除条件**：切换到 2026.22.1+（或上游确认修复的版本）后，同时满足：
  1. `tools/upstream/slang_bwd_diff_repro/run.sh --slangc <该 slangc> --case repro --expect-fixed` rc=0；
  2. `tools/fsr_own_grad/` 去掉薄包装后 `just upscale-grad-check` 36/36 梯度对拍 PASS、
     反向入口 SPIR-V 编译 rc=0、两个反锚仍被检出；
  3. 记录移除薄包装的 commit 与版本读数。
- **重开条件**：若未来升级到新 pin 后 `run.sh --case repro --expect-bug` 再次 rc=0，按本文
  §2 的读数与生成码证据重开，恢复薄包装并在 `docs/上采样可微训练_plan.md` 记录。

## 5. 投递步骤（shader-slang/slang）

1. **先确认是否仍需要提交**：本次实测 2026.22.1 已修复。提交前先看最新 release / master
   是否仍可复现（用同一脚本 `--expect-bug`）。若最新版已不复现，issue 定性为 2026.16
   版本的既有缺陷（或与维护者确认是否已被 autodiff 重构修掉，不要声称 2026.22.1 仍坏）。
2. **附件/正文材料**：
   - 三个 `.slang`（`inner_mod.slang`、`outer_mod.slang`、`repro.slang`）与阳性对照
     `control_wrapper.slang`；
   - `run.sh` / `run.py` 及两版本 `result.json` / `run.log` 输出；
   - 2026.16 vs 2026.22.1 的 `s_bwdProp_outer_0` 生成码片段对比（见 §1）；
   - §1 的最小性对照表。
   - 实测产物在本机不随仓库分发，提交时用
     `run.sh --slangc ... --case repro --expect-bug --work-dir <目录>` 重新生成并附上。
3. **标签与标题**：标题用 §3 草稿；标签建议 `bug`、`Autodiff`（`reproduced` 由维护者加）。
4. **预期响应与跟催**：若维护者要求最小 SPIR-V 而非 `-target cpp`，当前**尚未验证** SPIR-V
   target 的数值行为（未做 GPU 运行/反汇编对照），需另行补一个 compute 入口的最小案例；不要
   在补充前声称已验证。若一周无回复，可附上 2026.22.1 已修复的对照结果追问是否已有对应
   PR/commit。
5. **可选关联**：上游搜索结果里 Autodiff 重构 issue #9808 描述了新增
   `cross-module-differentiable` 测试；是否就是本 bug 的修复来源**未验证**，仅作线索，不写进
   「根因」断言。

## 6. 可选附录：系统 slang 2026.22.1 `-target cpp` 的 prelude 兼容问题

事实记录（未单独提 issue，不扩本次任务）：

- 2026.16 生成的 C++ 开头是 `#include ".../slang-cpp-prelude.h"`；
- 系统 2026.22.1 生成的 C++ 会把整份 prelude 内嵌进输出（本次样例约 437 KB），且
  `SLANG_PRELUDE_STD` 在文件内先定义为 `std::` 后又空定义；
- 用 g++ 16.2.1 直接编译内嵌版失败（实测报错含 `__issignalingf`、`__issignalingl`、
  `__issignalingf128`、`__iseqsigf` 未声明）；
- `run.py` 的规避：检测到内嵌 prelude 时，从 `#ifdef SLANG_PRELUDE_NAMESPACE` 标记处截断，
  改为 `#include <slang-cpp-prelude.h>` 再编。该处理仅属于 dev 工具兼容，不写进 bug 定义。
- 如果上游认为这是独立问题，可另立一条：`-target cpp` 输出的内嵌 prelude 在较新 libstdc++
  下不能直接编译。
