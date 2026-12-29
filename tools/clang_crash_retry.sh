#!/bin/sh
# tools/clang_crash_retry.sh — 编译器**自身崩溃**的重试包装（只挂测试 target，见用法）
#
# ## 为什么存在（这不是"重试掩盖问题"）
# **未打补丁的** clang 22.1.8（本机旧 binpkg build 2）在编译本项目若干
# `tests/test_*.cppm` 时**非确定性地**崩在 LLVM 优化器
# 构造调用图的那一步：`llvm::LazyCallGraph::visitReferences` 沿 `llvm::Constant` 操作数
# 走链时解引用一个坏指针（release 构建里 `cast<Constant>` 不断言，指针恰好未映射才炸）
# → 同一份输入、同一串 flag，重跑就过。实测落点：exit 135(SIGBUS) / 139(SIGSEGV)，
# 栈顶恒为 `LazyCallGraph::visitReferences` ← `LazyCallGraph::LazyCallGraph`，
# pass 上下文是 `cgscc(devirt<4>(inline,…))` 或 `rpo-function-attrs`；被截断的下游
# 落点还有 `AsmPrinter::preprocessXXStructorList`。
#
# 上游同签名 issue：**llvm/llvm-project#170099** "clang: crash in
# LazyCallGraph::visitReferences (using modules)"（labels: clang:modules, crash），
# 其最小复现（GMF 里带动态初始化器的 `inline` 变量 → 被塞进 module initializer）在
# 本机**旧的** clang 22.1.8（binpkg build 2）上 **-O0/-O1/-O2/-Os 以及
# -Xclang -disable-llvm-optzns 下 6/6 必崩** ⟹ 上游修复（PR #186752 "[C++20] [Modules]
# Don't add discardable variables to module initializers"，2026-03-16 合入）不在 build 2 里，
# 且**降优化级别不可能治本**。2026-11-12 安装的 binhost build 3（user patch）已含该修复：
# 最小复现 20/20 通过、全量测试 TU 两轮 0 重试（读数 → git:docs/还债实测数据.md §6）。
# 本脚本保留给**未打补丁的机器**；build 3 上它空转。
#
# ## 为什么是"重试 + 按签名判别"，不是降优化 / 不是 -j1
# - 降优化（-O0/-O1）只改**概率**，压不到 0（实测真实 TU：`-O2` 崩 3/12、`-O1` 崩 4/12、
#   `-O2 -fno-inline` 崩 4/12、`-O2 -Xclang -disable-llvm-optzns` 崩 1/12、`-O0` 崩 1/30；
#   上游最小复现则连 `-O0` 都 6/6），代价却是**改测试 TU 自己的 codegen**：本仓大量断言是
#   逐位（ULP）比较，期望值有一部分就在测试 TU 里现算，换优化级别会换 `-ffp-contract`
#   的合并行为 ⟹ 可能把真回归洗白、或把无关用例红给编译器看。不划算。
#   （计数口径：成功时编译器不输出任何东西 ⟹ **0 字节日志 = 通过**，只数"含 `Stack dump:`
#    的文件"，且必须等批次跑完再数——本表最初把 `-O1` 记成 1/12 就是数早了，实际 4/12。）
# - `-j1` 与本问题无关：崩的时候机器上没有并发构建（引擎 `.pcm` 最后一次写入比崩溃早
#   5 分钟，输入完全静止）。
# - 重试**不改任何 codegen**，因此既不会掩盖真实编译错误，也不会改变测试语义——前提是
#   "什么算编译器崩了"判得准。判据在下面。
#
# ## 判据：只重试"编译器自己炸了"，真实错误一律立刻原样失败
# 命中下列任一签名才算编译器崩溃（clang 崩溃时**固定**打印这三行之一）：
#   `PLEASE submit a bug report to https://github.com/llvm/llvm-project/issues/`
#   `Stack dump:`
#   `clang: error: unable to execute command: Segmentation fault` / `Bus error`
# 没命中 ⟹ 是真编译错误/警告转错误(-Werror) ⟹ **不重试**，把编译器的原文与退出码原样交出去。
# 重试用尽仍崩 ⟹ 说明这一处是**确定性**崩溃（重试治不了）⟹ 非零退出并点名要人介入。
#
# ## 用法
# 由 `CMAKE_CXX_COMPILER_LAUNCHER`（Ninja 的 `RULE_LAUNCH_COMPILE`）调用：
#     clang_crash_retry.sh <compiler> <args…>
# 即"用本脚本包一层再跑真正的编译器"。作用域由设置该变量的 CMake 目录决定，
# 本仓只在 `tests/CMakeLists.txt` 里设 ⟹ 引擎四个库与 kdx 可执行**不经过**本脚本。
#
# ## 代价（明确记录）
# - 每次编译多一次 subshell + 一个临时文件；编译器的诊断由"直写终端"变成"先落文件再吐"
#   ⟹ 颜色丢失（clang 检测不到 tty 就不上色），文本内容不变。
# - 一个真会崩的 TU 最多串跑 KDX_CLANG_RETRY_MAX 次（实测单次约 11s），所以最坏情况下
#   `just test` 的构建会慢几十秒；换来的是"绿不绿不再看运气"。

RETRIES="${KDX_CLANG_RETRY_MAX:-5}"          # 首跑之外再试几次：崩溃率 p 时单文件失败率 p^(RETRIES+1)
for _a in "$@"; do last="$_a"; done           # 只用于报错时点名源文件（不用 ${*##* }，POSIX sh 没有）
TMP="$(mktemp "${TMPDIR:-/tmp}/kdx_crash_retry.XXXXXX")" || exit 1
trap 'rm -f "$TMP"' EXIT INT TERM

attempt=0
limit=$((RETRIES + 1))
while : ; do
    attempt=$((attempt + 1))

    "$@" >"$TMP" 2>&1
    rc=$?

    # 编译器自己的崩溃签名（三条任一）
    if grep -q -e 'PLEASE submit a bug report to <https://github.com/llvm/llvm-project' \
              -e 'PLEASE submit a bug report to https://github.com/llvm/llvm-project' \
              -e 'Stack dump:' \
              -e 'unable to execute command: Segmentation fault' \
              -e 'unable to execute command: Bus error' \
              -e 'unable to execute command: Illegal instruction' "$TMP"; then
        if [ "$attempt" -lt "$limit" ]; then
            # 出声：重试不是静默兜底。把这行留在构建日志里，让人知道这台机器上这个 bug 又咬了一口。
            printf '%s\n' \
                "⚠ [clang-crash-retry] 编译器自身崩溃（LLVM LazyCallGraph::visitReferences，见 llvm/llvm-project#170099）" \
                "    —— 第 ${attempt}/${limit} 次尝试失败，重试同一命令。源文件: $last" >&2
            continue
        fi
        printf '%s\n' \
            "🔴 [clang-crash-retry] 编译器连续 ${limit} 次崩在同一个地方 ⟹ 这是**确定性**崩溃，重试治不了。" \
            "   要么该 TU 撞上了 llvm/llvm-project#170099 的可确定形态（需就地拆/改写法绕开），" \
            "   要么换成含 PR #186752 的 clang（本机 binhost build 3 已含）。下面最后一次诊断原样贴出：" >&2
        cat "$TMP" >&2
        exit "$rc"
    fi

    # 没有崩溃签名 ⟹ 真实编译错误（或 -Werror 抬起来的警告）：一次都不多跑
    cat "$TMP"
    exit "$rc"
done
