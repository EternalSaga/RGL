#!/usr/bin/env python3
"""slang bwd_diff 跨模块最小复现驱动（stdlib-only）。

用法：
    run.sh --slangc <slangc> [--case repro|control_wrapper]
           [--expect-bug | --expect-fixed] [--work-dir DIR]

流程：slangc -target cpp 生成 C++ → 统一 prelude include（系统 slang 内嵌 prelude 时归一化，
仅工具兼容，不是 bug 定义的一部分）→ g++ 编共享库 → ctypes 调 both() → 判定
direct/indirect 梯度。

退出码：
  0  执行成功且（若有期望）观测状态符合期望
  1  观测状态与 --expect-bug / --expect-fixed 期望不符
  2  生成 / 编译 / 运行失败
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SRC_DIR = Path(__file__).resolve().parent
ROOT = SRC_DIR.parents[2]
X = 2.0
EXPECTED = 4.0  # d/dx (x*x + 1) at x=2
TOL = 1e-6


def find_slangc(arg: str | None) -> Path:
    if arg:
        p = Path(arg)
        if p.is_file():
            return p.resolve()
        q = shutil.which(arg)
        if q:
            return Path(q).resolve()
        raise SystemExit(f"找不到 slangc: {arg}")
    env_dir = os.environ.get("SLANGC_DIR")
    if env_dir:
        q = Path(env_dir) / "slangc"
        if q.is_file():
            return q.resolve()
    info_path = ROOT / "build" / "slang_build_info.txt"
    if info_path.is_file():
        for line in info_path.read_text(encoding="utf-8").splitlines():
            if line.startswith("slangc="):
                p = Path(line.split("=", 1)[1].strip())
                if p.is_file():
                    return p.resolve()
    system_on = os.environ.get("KDX_SLANG_SYSTEM", "ON").strip().upper() not in (
        "OFF", "0", "FALSE", "NO")
    if system_on:
        q = shutil.which("slangc")
        if q:
            return Path(q).resolve()
    prebuilt = ROOT / "build" / "_deps" / "slang-prebuilt-src" / "bin" / "slangc"
    if prebuilt.is_file():
        return prebuilt.resolve()
    raise SystemExit("找不到 slangc；用 --slangc 指定")


def run_logged(cmd: list[str], log: list[str], cwd: Path | None = None) -> subprocess.CompletedProcess:
    log.append("$ " + " ".join(str(c) for c in cmd))
    p = subprocess.run(cmd, cwd=cwd, text=True, capture_output=True)
    if p.stdout:
        log.append(p.stdout.rstrip())
    if p.stderr:
        log.append(p.stderr.rstrip())
    log.append(f"rc={p.returncode}")
    return p


def slang_version(slangc: Path) -> str:
    p = subprocess.run([str(slangc), "-version"], text=True, capture_output=True)
    text = (p.stdout or p.stderr).strip().splitlines()
    return text[0].strip() if text else "unknown"


def normalize_prelude(generated: str, slangc: Path) -> tuple[str, Path]:
    """返回 (可编译 C++ 文本, prelude 头目录)。"""
    m = re.search(r'#include\s+"([^"]*slang-cpp-prelude\.h)"', generated)
    if m:
        p = Path(m.group(1))
        if p.is_file():
            return generated, p.parent
    marker = (
        "#ifdef SLANG_PRELUDE_NAMESPACE\n"
        "using namespace SLANG_PRELUDE_NAMESPACE;\n"
        "#endif"
    )
    idx = generated.find(marker)
    if idx < 0:
        raise RuntimeError("生成 C++ 里找不到 prelude 边界（既无 include 也无 SLANG_PRELUDE_NAMESPACE 标记）")
    candidates = [
        slangc.resolve().parent.parent / "include" / "slang-cpp-prelude.h",
        Path("/usr/include/shader-slang/slang-cpp-prelude.h"),
        Path("/usr/local/include/shader-slang/slang-cpp-prelude.h"),
        ROOT / "build" / "_deps" / "slang-prebuilt-src" / "include" / "slang-cpp-prelude.h",
    ]
    prelude = next((c for c in candidates if c.is_file()), None)
    if prelude is None:
        raise RuntimeError(f"找不到 slang-cpp-prelude.h（候选：{candidates}）")
    body = generated[idx + len(marker):]
    return f'#include "{prelude}"\n{body}', prelude.parent


def main() -> int:
    ap = argparse.ArgumentParser(description="Slang bwd_diff cross-module minimal repro")
    ap.add_argument("--slangc", default=None,
                    help="slangc 路径（默认 SLANGC_DIR → build 配置 info → 系统 PATH → 仓内预构建）")
    ap.add_argument("--case", choices=["repro", "control_wrapper"], default="repro")
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--expect-bug", action="store_true", help="要求观测到 direct=4 / indirect=0")
    g.add_argument("--expect-fixed", action="store_true", help="要求观测到 direct=4 / indirect=4")
    ap.add_argument("--work-dir", default=None, help="产物目录（默认 build/upstream_slang_bwd_diff/<ver>/<case>）")
    args = ap.parse_args()

    slangc = find_slangc(args.slangc)
    version = slang_version(slangc)
    out_dir = (
        Path(args.work_dir).resolve()
        if args.work_dir
        else ROOT / "build" / "upstream_slang_bwd_diff" / f"{version}_{args.case}"
    )
    out_dir.mkdir(parents=True, exist_ok=True)

    src = SRC_DIR / f"{args.case}.slang"
    raw_cpp = out_dir / f"{args.case}.raw.cpp"
    cpp = out_dir / f"{args.case}.cpp"
    so = out_dir / f"lib{args.case}.so"
    log: list[str] = [
        f"slangc={slangc}",
        f"version={version}",
        f"case={args.case}",
        f"source={src}",
    ]

    gen = run_logged([str(slangc), src.name, "-target", "cpp", "-o", str(raw_cpp)], log, cwd=SRC_DIR)
    if gen.returncode != 0:
        (out_dir / "run.log").write_text("\n".join(log) + "\n")
        print(f"[ERROR] slangc 生成 C++ 失败 rc={gen.returncode}，日志 {out_dir / 'run.log'}")
        return 2

    try:
        text, prelude_dir = normalize_prelude(raw_cpp.read_text(), slangc)
    except Exception as e:
        log.append(f"normalize_prelude ERROR: {e}")
        (out_dir / "run.log").write_text("\n".join(log) + "\n")
        print(f"[ERROR] prelude 归一化失败：{e}")
        return 2
    cpp.write_text(text)

    cxx = shutil.which("g++") or shutil.which("c++") or shutil.which("clang++")
    if not cxx:
        print("[ERROR] 找不到 C++ 编译器")
        return 2
    comp = run_logged(
        [cxx, "-std=c++17", "-O2", "-fPIC", "-shared", "-I", str(prelude_dir), str(cpp), "-o", str(so)],
        log,
    )
    if comp.returncode != 0:
        (out_dir / "run.log").write_text("\n".join(log) + "\n")
        print(f"[ERROR] g++ 编译失败 rc={comp.returncode}，日志 {out_dir / 'run.log'}")
        return 2

    lib = ctypes.CDLL(str(so))
    fn = lib.both
    fn.argtypes = [ctypes.c_float, ctypes.POINTER(ctypes.c_float), ctypes.POINTER(ctypes.c_float)]
    fn.restype = None
    g_direct = ctypes.c_float()
    g_indirect = ctypes.c_float()
    fn(X, ctypes.byref(g_direct), ctypes.byref(g_indirect))
    direct = float(g_direct.value)
    indirect = float(g_indirect.value)

    direct_ok = abs(direct - EXPECTED) < TOL
    bug_present = direct_ok and abs(indirect) < TOL
    fixed = direct_ok and abs(indirect - EXPECTED) < TOL
    if bug_present:
        status = "BUG_PRESENT"
    elif fixed:
        status = "FIXED"
    else:
        status = "UNEXPECTED"

    result = {
        "slangc": str(slangc),
        "version": version,
        "case": args.case,
        "source": str(src),
        "generated_cpp": str(cpp),
        "shared_lib": str(so),
        "x": X,
        "direct": direct,
        "indirect": indirect,
        "expected_direct": EXPECTED,
        "expected_indirect": EXPECTED if fixed else None,
        "status": status,
    }
    print(
        f"RESULT version={version} case={args.case} direct={direct:.9g} "
        f"indirect={indirect:.9g} expected={EXPECTED:.9g} status={status}"
    )
    log.append(json.dumps(result, ensure_ascii=False))
    (out_dir / "result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
    (out_dir / "run.log").write_text("\n".join(log) + "\n")

    if args.expect_bug:
        return 0 if bug_present else 1
    if args.expect_fixed:
        return 0 if fixed else 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
