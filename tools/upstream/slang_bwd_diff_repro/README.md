# Slang `bwd_diff` 跨模块最小复现包

自包含最小样例 + 驱动脚本，供上游投递（草案与投递计划见
`docs/上游投递_Slang_bwd_diff.md`）。不依赖本仓任何 shader / 生产模块。

## 最小触发条件（2026.16 实测）

需要 **三个模块**，缺一不可：

1. `inner_mod.slang`（模块 A）：定义 `[Differentiable] float inner(float x)`；
2. `outer_mod.slang`（模块 B）：`import inner_mod;` 并定义 `[Differentiable] float outer(float x)`
   （函数体调用 `inner`）；
3. 入口模块 C（`repro.slang`）：`import inner_mod; import outer_mod;`，在同一个模块里
   **先** `bwd_diff(inner)` 触到 imported 的 `inner`，**再** `bwd_diff(outer)` 经模块 B
   间接链到 `inner`。

反例（均不复现，2026.16 与 2026.22.1 都给出 direct=indirect=4）：

- `inner`/`outer`/入口同在一个文件（即使把直接 `bwd_diff(inner)` 与间接 `bwd_diff(outer)`
  放在同一函数）；
- `inner` 与 `outer` 同在模块 B，入口只 `import mod`；
- `inner` 在模块 A、但 `outer` 定义在入口模块里；
- 三模块但入口里间接 `bwd_diff(outer)` 写在直接 `bwd_diff(inner)` **之前**；
- 三模块但没有直接 `bwd_diff(inner)`（只保留间接链）。

## 文件

- `inner_mod.slang` / `outer_mod.slang` / `repro.slang`：三模块最小复现（标量 `float`，
  避免结构体传参 ABI 干扰）。
- `control_wrapper.slang`：阳性对照 —— 入口模块里的 `[Differentiable]` 薄包装作为直接
  `bwd_diff` 目标（仓内 `tools/fsr_own_grad/` 同款规避），两版都应得到 `4 / 4`。
- `run.sh` / `run.py`：生成 C++、归一化 prelude、g++ 编共享库、ctypes 调用并判定状态。

> 注意：驱动只用标量 `float` 形参。不要把 `float3` 用 `ctypes.c_float * 3` 当实参传 ——
> 那会在 x86_64 上把结构体按值传参错配成指针传参，静默读出假的 `indirect = 0`（本仓 2026-12-31
> 的误判就来自这里）。若要用 vector 版，请走 C++ 驱动或正确的 `ctypes.Structure`。

## 运行

```sh
# 仓内 pin 的 2026.16：期望复现 bug
tools/upstream/slang_bwd_diff_repro/run.sh \
  --slangc build/_deps/slang-prebuilt-src/bin/slangc \
  --case repro --expect-bug

# 系统 2026.22.1：期望已修复
tools/upstream/slang_bwd_diff_repro/run.sh \
  --slangc /usr/bin/slangc --case repro --expect-fixed

# 阳性对照（两版都应 fixed）
tools/upstream/slang_bwd_diff_repro/run.sh \
  --slangc build/_deps/slang-prebuilt-src/bin/slangc \
  --case control_wrapper --expect-fixed
```

判定与退出码：

- `repro` + 2026.16：`RESULT version=2026.16 ... direct=4 indirect=0 status=BUG_PRESENT`；
  `--expect-bug` rc=0，`--expect-fixed` rc=1。
- `repro` + 2026.22.1：`RESULT version=2026.22.1 ... direct=4 indirect=4 status=FIXED`；
  `--expect-fixed` rc=0，`--expect-bug` rc=1。
- `control_wrapper` + 两版：`status=FIXED`。

生成物与 `result.json` / `run.log` 默认写到 `build/upstream_slang_bwd_diff/<version>_<case>/`
（不入库，可用 `--work-dir` 覆盖）。
