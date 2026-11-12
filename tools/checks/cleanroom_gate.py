#!/usr/bin/env python3
"""净室词表闸门：仓库里**不许再出现**外部派生实现的专名、函数前缀与源码路径。

## 为什么单独一个脚本，而不是并进 `tools/checks/main.py`

那套规则吃 libclang + 编译命令 + 缓存，判定的是 C++ 语义；本闸门只需要
「仓库里有哪些被跟踪的文本」与一次区分大小写的子串扫描。把它塞进 main.py 会让
一条纯文本红线依赖「编译产物就绪」这个前置（`source_checks` 的竞态契约），
修一条注释却要等 BMI——那是把红线挂在错误的门上。

入口 = `just checks` 的第二行（`just gates` 的第四步因此覆盖它）。

## 判据为什么是「零命中」而不是「只准降不准升」

棘轮（`tool_baseline.json` / `jargon_baseline.json` 那种）适合**存量很大且确实改不完**
的面；这里的存量是**一次性清零**的历史包袱，棘轮化等于允许它慢慢长回来。
零命中是唯一不会退化的口径：新增一处 = 红。

## 豁免

- `third_party/`：厂商许可证正文与上游源码注释。改它 = 篡改许可证，比留着危险。
  豁免是**整目录**而不是逐个点名——点名一张名单，名单外的下一个 vendor 就会被漏掉。
- 本文件自身：闸门必须把被禁的词写出来才能扫它们。

## 扫描面

`git ls-files` + 未跟踪但未被 ignore 的文件（`git ls-files --others --exclude-standard`），
即「这个仓库里所有会被人看见的文本」。二进制（UTF-8 解不开）跳过。

    用法：python3 tools/checks/cleanroom_gate.py [-v]
    退出码：0 = 零命中；1 = 有命中或扫描面建立失败（**失败不静默放行**）
"""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent

# 被禁词表。大小写不敏感匹配；`_` 结尾的那几条是函数/宏前缀，避免误伤普通英文单词。
BANNED = (
    "REFIMPL",
    "REF_",
    "REFRIS",
)

# 整目录豁免（前缀匹配，相对仓库根，正斜杠）。
EXEMPT_PREFIXES = (
    "third_party/",
)

# 文件豁免（闸门自身必须能写出被禁词）。
EXEMPT_FILES = (
    "tools/checks/cleanroom_gate.py",
)


def tracked_files() -> list[str]:
    try:
        out = subprocess.run(
            ["git", "-C", str(ROOT), "ls-files", "-z"],
            check=True, capture_output=True).stdout
        others = subprocess.run(
            ["git", "-C", str(ROOT), "ls-files", "-z", "--others", "--exclude-standard"],
            check=True, capture_output=True).stdout
    except (OSError, subprocess.CalledProcessError) as exc:
        print(f"error: 建立扫描面失败（git 不可用或不在仓库内）：{exc}", file=sys.stderr)
        raise SystemExit(1) from exc
    names = {n for n in (out + others).decode("utf-8", "replace").split("\0") if n}
    return sorted(names)


def main() -> int:
    verbose = "-v" in sys.argv[1:]
    files = tracked_files()
    if not files:
        print("error: 扫描面为空（git ls-files 没给出任何文件）——零命中会被读成干净，"
              "实际是规则空跑", file=sys.stderr)
        return 1

    scanned = 0
    hits: list[str] = []
    for rel in files:
        if rel.startswith(EXEMPT_PREFIXES) or rel in EXEMPT_FILES:
            continue
        path = ROOT / rel
        if not path.is_file():
            continue
        try:
            text = path.read_text(encoding="utf-8")
        except (UnicodeDecodeError, OSError):
            continue  # 二进制 / 读不到：不是本闸门的射程
        scanned += 1
        low = text.lower()
        for token in BANNED:
            start = 0
            while (idx := low.find(token, start)) != -1:
                line = text.count("\n", 0, idx) + 1
                hits.append(f"{rel}:{line}: {token}")
                start = idx + len(token)

    if verbose or hits:
        print(f"[cleanroom] 扫描 {scanned} 个文本文件，被禁词 {len(BANNED)} 条（豁免 "
              f"{len(EXEMPT_PREFIXES)} 个目录前缀 + {len(EXEMPT_FILES)} 个文件）")
    if hits:
        for h in hits:
            print(f"  ERROR {h}")
        print(f"[cleanroom] 🔴 {len(hits)} 处命中。这些词是外部派生实现的痕迹，"
              f"规格与判据在 docs/restir_spec.md；改写口径见 docs/restir_cleanroom_plan.md")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
