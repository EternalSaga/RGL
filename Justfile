#!/usr/bin/env just

# Knodax Project — cross-platform build recipes
#
# 命令全表 = `just --list`；操作细节 → skill `kdx-build`；构建前置 → `docs/构建.md`；
# 机器相关路径 / 环境变量 → `docs/机器档案/README.md`。
# 本文件只放：shell 设置、共享变量、默认配方、门禁；其余配方按域 import。

# Windows 上 just 默认从 PATH 找 sh.exe 执行 backtick 和配方；PowerShell 里 Git for
# Windows 的 usr\bin 通常不在 PATH ⟹ 用绝对路径钉住（Git Bash 里恰好在 PATH）。
set windows-shell := ['C:/Program Files/Git/usr/bin/sh.exe', '-cu']
set shell := ['sh', '-cu']

# 机器相关参数走环境变量（债-29，三机轮换）：VCPKG_ROOT / LLVM_DIR / KDX_DGPU_PROVIDER
# 的默认值与验收 → docs/机器档案/README.md「跑 just 前可设的环境变量」。
WORKSPACE := replace(justfile_directory(), "\\", '/')
BUILD := WORKSPACE / "build"
NPROC := num_cpus()
WSI_LAYER_SRC := WORKSPACE / "third_party" / "vulkan-wsi-layer"
WSI_LAYER_BUILD := BUILD / "wsi-layer"
TESTS_BIN := BUILD / "tests" / "kdx_tests"
IMGQA_BIN := BUILD / "tools" / "imgqa" / "imgqa"
CHECKS_MAIN := WORKSPACE / "tools" / "checks" / "main.py"

# Windows 控制台默认 GBK：构建期 Python 判据打印中文/Unicode 会 UnicodeEncodeError。
# UTF-8 模式在 Linux 上是 no-op。
export PYTHONUTF8 := "1"

import "just/configure.just"
import "just/build.just"
import "just/tests.just"
import "just/qa.just"
import "just/run.just"
import "just/ci.just"

# 配置 CMake：just config [gcc|clang|msvc] [Debug|Release]（裸跑 just = 本条）
config COMPILER="default" BUILD_TYPE="Release":
    @python tools/configure.py "{{ COMPILER }}" "{{ BUILD_TYPE }}"

# 逐条取退出码；别用 `just checks 2>&1 | grep 汇总` 判绿（管道会把失败吞成退出码 0）。
# 🔴 每步**单独留全量日志**（/tmp/kdx_gate_<step>.log）：旧写法共用一份、每步覆盖，失败时只 tail
# 25 行——2026-12-29 一次未复现的测试失败就是这么丢掉现场的（失败断言在 25 行之外，被下一步冲掉）。
# 失败时先 grep 失败点（doctest 的 `ERROR:` / `[test-repeat]` / checks 的 `检查失败`）再 tail。
# 六道门禁一条命令：build → test → tools-check → checks --strict → rtgi-gate-on → velocity-check
gates:
    @echo "[gates] build → test → tools-check → checks --strict → rtgi-gate-on → velocity-check（逐条取退出码，任一红则本条红）"
    @rc=0; for r in build test tools-check "checks --strict" rtgi-gate-on velocity-check; do \
      log="/tmp/kdx_gate_$(echo "$r" | tr ' /' '__').log"; \
      if just $r >"$log" 2>&1; then echo "  ok   just $r"; \
      else echo "  FAIL just $r —— 日志 $log（全量保留；下面是失败点与末 25 行）"; \
           grep -nE "ERROR:|FAILURE!|is NOT correct|\[test-repeat\]|检查失败" "$log" | head -20; \
           tail -25 "$log"; rc=1; fi; \
    done; \
    if [ $rc -eq 0 ]; then echo "[gates] 全绿"; else echo "[gates] 🔴 有门禁红，别 commit"; fi; exit $rc
