#!/usr/bin/env python3
"""OFF 训练残留机器判据（Stage 6，债-242；stdlib-only）。

强口径：`KDX_TRAINING=OFF` 的 `libkdxsub_graph_compiler.so` 与
`libkdxsub_graph_contracts.so` 的 `strings -a` 与 `nm -C` 输出里不得再出现
`training` / `upscale.train`（大小写不敏感）任何命中（计数必须为 0）。

## 判据形态（防假绿）

- OFF 两枚 `.so` 必须存在（缺 = 非零失败，不是跳过）；
- `strings` / `nm` 工具缺失 = 响亮失败；
- 可选 `--on-build-dir`：要求 ON 侧 `libkdxsub_training.so`（缺失时回退 ON
  `libkdxsub_graph_compiler.so`）扫描命中 **strings > 0 且 nm > 0** 作阳性锚——工具坏掉/
  扫描面为空时 OFF 的「双 0」是假绿，这个阳性锚就是当场揭穿它的那一半；
- 扫描面为空、目录缺失、工具缺失、ON 阳性锚为零都非零退出；**没有任何白名单**。

输出每枚 `.so` 的 `sha256` 与 `strings` / `nm` 命中计数，便于复核落盘。
"""
from __future__ import annotations

import argparse
import hashlib
import re
import shutil
import subprocess
import sys
from pathlib import Path

PATTERN = re.compile(r"training|upscale\.train", re.IGNORECASE)
OFF_LIBS = ("libkdxsub_graph_compiler.so", "libkdxsub_graph_contracts.so")
ON_TRAINING_LIB = "libkdxsub_training.so"
ON_COMPILER_LIB = "libkdxsub_graph_compiler.so"


class CheckFailure(RuntimeError):
    pass


def _require_tool(name: str) -> str:
    path = shutil.which(name)
    if not path:
        raise CheckFailure(f"缺少工具 '{name}'（PATH 上找不到）——无法扫描，拒绝当作通过")
    return path


def _run_lines(tool: str, argv: list[str], lib: Path) -> list[str]:
    proc = subprocess.run([tool, *argv, str(lib)], capture_output=True)
    if proc.returncode != 0:
        err = proc.stderr.decode("utf-8", "replace").strip()
        raise CheckFailure(f"{tool} {' '.join(argv)} {lib} 失败（rc={proc.returncode}）：{err}")
    return proc.stdout.decode("utf-8", "replace").splitlines()


def scan_lib(lib: Path, strings_tool: str, nm_tool: str) -> dict:
    if not lib.is_file():
        raise CheckFailure(f"缺少扫描目标 {lib}")
    strings_lines = _run_lines(strings_tool, ["-a"], lib)
    nm_lines = _run_lines(nm_tool, ["-C"], lib)
    strings_hits = [line for line in strings_lines if PATTERN.search(line)]
    nm_hits = [line for line in nm_lines if PATTERN.search(line)]
    digest = hashlib.sha256(lib.read_bytes()).hexdigest()
    return {
        "path": str(lib),
        "sha256": digest,
        "strings_hits": len(strings_hits),
        "nm_hits": len(nm_hits),
        "strings_sample": strings_hits[:5],
        "nm_sample": nm_hits[:5],
    }


def _report(tag: str, row: dict) -> None:
    print(f"[training-off-check] {tag} {row['path']} sha256={row['sha256']} "
          f"strings_hits={row['strings_hits']} nm_hits={row['nm_hits']}")
    for sample in row["strings_sample"]:
        print(f"    strings: {sample[:200]}")
    for sample in row["nm_sample"]:
        print(f"    nm     : {sample[:200]}")


def run(off_build: Path, on_build: Path | None) -> int:
    strings_tool = _require_tool("strings")
    nm_tool = _require_tool("nm")

    off_kdx = off_build / "kdx"
    if not off_kdx.is_dir():
        raise CheckFailure(f"OFF 构建目录缺 kdx/：{off_kdx}（先构建 kdxsub_graph_compiler/"
                           "kdxsub_graph_contracts 两目标）")
    for name in OFF_LIBS:
        lib = off_kdx / name
        row = scan_lib(lib, strings_tool, nm_tool)
        _report("OFF", row)
        if row["strings_hits"] != 0 or row["nm_hits"] != 0:
            raise CheckFailure(f"OFF 残留未清零：{lib} strings={row['strings_hits']} "
                               f"nm={row['nm_hits']}（强口径要求双 0）")

    if on_build is not None:
        on_kdx = on_build / "kdx"
        if not on_kdx.is_dir():
            raise CheckFailure(f"--on-build-dir 缺 kdx/：{on_kdx}（阳性锚无法建立）")
        anchor = on_kdx / ON_TRAINING_LIB
        if not anchor.is_file():
            anchor = on_kdx / ON_COMPILER_LIB
        row = scan_lib(anchor, strings_tool, nm_tool)
        _report("ON-positive-anchor", row)
        if row["strings_hits"] <= 0 or row["nm_hits"] <= 0:
            raise CheckFailure(f"ON 阳性锚无效：{anchor} strings={row['strings_hits']} "
                               f"nm={row['nm_hits']}（两项都须 >0；为 0 说明扫描面/工具失效，"
                               "OFF 的双 0 只是假绿）")

    print("[training-off-check] PASS（OFF 两枚 .so 的 strings/nm 训练残留均为 0）")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--off-build-dir", default="build-training-off",
                        help="OFF 构建目录（其下 kdx/ 含 libkdxsub_graph_compiler.so 与 "
                             "libkdxsub_graph_contracts.so；默认 build-training-off）")
    parser.add_argument("--on-build-dir", default=None,
                        help="可选 ON 构建目录（阳性锚：要求其 kdx/libkdxsub_training.so 或 "
                             "kdx/libkdxsub_graph_compiler.so 扫描命中 >0）")
    args = parser.parse_args(argv)
    try:
        return run(Path(args.off_build_dir), Path(args.on_build_dir) if args.on_build_dir else None)
    except CheckFailure as exc:
        print(f"[training-off-check] FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
