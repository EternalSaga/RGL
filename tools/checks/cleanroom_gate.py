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

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent

# 被禁词表 = (正则, 报告标签)。三条形态各不相同，为什么不用裸子串见 §"三种形态"。
#
# ## 三种形态（2026-11-13 改准）
#
# 1. **专名**（大小写不敏感子串）：只在某个外部实现的上下文里出现，误伤面为零。
# 2. **同族专名**（同上）。
# 3. **桥接前缀**：`REF_` + **大写开头的标识符**（`REF_AreMaterialsSimilar` 这种）。
#    这一条**必须**带 `\b` 且**区分大小写**：
#    · 裸子串 `REF_` 会命中 `ref_blend` / `ref_j` / `PREF_*` 这类**正常命名**——实测全仓
#      有 135 处，那不是一个"存量"，是把闸门变成噪声；
#    · 不区分大小写就分不出 `ref_blend`（合法）与 `REF_Material`（痕迹）；
#    · 不带 `\b` 会命中 `DOC_POINTER_REF_ROOTS`（前缀前面是下划线）。
BANNED = (
    (r"(?i)refimpl", "REFIMPL"),
    (r"(?i)refris", "REFRIS"),
    # PascalCase 形态：第二个字符也要求小写，把 `REF_SH` / `REF_CAM`（本仓工具里的
    # "参考 SH / 参考机位"变量）这类**全大写缩写**排除掉。历史里真正带过来的是
    # `REF_Material` / `REF_AreMaterialsSimilar` 这种"前缀 + 类型/函数名"。
    (r"\bREF_[A-Z][a-z]", "REF_<PascalCase>"),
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


def _git_bytes(*args: str) -> bytes:
    return subprocess.run(["git", "-C", str(ROOT), *args],
                          check=True, capture_output=True).stdout


def _matches(text: str) -> list[tuple[int, str]]:
    """返回 (字符偏移, 报告标签)，按偏移排序。唯一的匹配入口——调用点不许各写一份。"""
    found: list[tuple[int, str]] = []
    for pattern, label in BANNED:
        for m in re.finditer(pattern, text):
            found.append((m.start(), label))
    return sorted(found)


def _scan_text(text: str, where: str, hits: list[str]) -> None:
    for _, label in _matches(text):
        hits.append(f"{where}: {label}")


def selftest() -> int:
    """闸门自检：每条被禁词都必须能被"文本"与"二进制"两条路径抓到。

    **为什么放进主路径**：2026-11-13 实测这道闸门**曾经恒真**——它把文本转小写之后仍拿
    大写词去 `find`，于是"0 命中"是规则在空跑，不是仓库干净（连一个装着被禁词的探针文件
    都能 rc=0 通过）。护栏失效时不出声，正是本仓吃过最多次亏的那类假绿，所以自检不设开关、
    不设独立子命令，每次扫描前先跑（微秒级）。
    """
    bad: list[str] = []
    # ① 每条形态必须能抓到（大小写两种写法都要）。
    for sample in ("REFIMPL", "refimpl", "Refimpl", "REFRIS", "refris",
                   "REF_Material", "REF_AreMaterialsSimilar"):
        if not _matches(sample):
            bad.append(f"漏掉了应当命中的写法 {sample!r}")
    # ② 合法命名必须**不**命中（假阳性会让闸门被基线豁免掉，等于关掉它）。
    for sample in ("ref_blend", "ref_j", "pref_x", "DOC_POINTER_REF_ROOTS",
                   "transparent_gi", "screen_ref_depth", "REF_SH", "REF_CAM"):
        if _matches(sample):
            bad.append(f"误伤了合法写法 {sample!r}")
    if bad:
        for item in bad:
            print(f"  ERROR [cleanroom] 自检失败：{item}", file=sys.stderr)
        print("[cleanroom] 🔴 闸门自身失效（规则空跑），不给出扫描结论", file=sys.stderr)
        return 1
    return 0


def history_scan(verbose: bool) -> int:
    """扫**对象库与提交信息**，而不只是工作树。

    ## 为什么单独一个模式

    工作树干净不等于仓库干净：旧版本的内容住在 commit / blob 里，`reflog` 与 `stash` 还会
    让"已经删掉的提交"继续可读。这个模式回答的是另一个问题——**这台机器上跑 git 能不能
    把这串字读回来**。它不参与 `just checks`（要遍历全部对象，秒级到分钟级），只在历史
    清理的前后手动跑。

    ## 扫描面

    1. 全部 **blob** 内容（`git cat-file --batch-all-objects`，**含不可达对象**——这正是
       `git fsck` 那类残留）；
    2. 全部 **提交信息**（`git log --all --format`）；
    3. **reflog** 的每条消息；
    4. **stash** 的每条消息。

    二进制 blob 按字节搜（压缩数据里碰巧命中的概率可以忽略）。命中会给出 blob 对应的
    第一个路径，方便定位。
    """
    hits: list[str] = []

    # ── 1. 提交信息 ───────────────────────────────────────────────────────────────
    msgs = _git_bytes("log", "--all", "--format=%H%x1f%s%x1f%b%x1e").decode("utf-8", "replace")
    for rec in msgs.split("\x1e"):
        rec = rec.strip("\n")
        if not rec:
            continue
        sha = rec.split("\x1f", 1)[0]
        _scan_text(rec, f"commit {sha[:12]} message", hits)

    # ── 2. reflog / stash ─────────────────────────────────────────────────────────
    reflog = _git_bytes("reflog", "--all", "--format=%H%x1f%gs").decode("utf-8", "replace")
    for line in reflog.splitlines():
        if line.strip():
            _scan_text(line, f"reflog {line.split(chr(31))[0][:12]}", hits)
    stash = _git_bytes("stash", "list", "--format=%H%x1f%gs").decode("utf-8", "replace")
    for line in stash.splitlines():
        if line.strip():
            _scan_text(line, f"stash {line.split(chr(31))[0][:12]}", hits)

    # ── 3. 全部对象（含不可达） ───────────────────────────────────────────────────
    listing = _git_bytes("cat-file", "--batch-all-objects",
                         "--batch-check=%(objectname) %(objecttype)")
    blob_shas = [ln.split()[0] for ln in listing.splitlines()
                 if ln.endswith(b" blob")]
    if not blob_shas:
        print("error: 对象库里一个 blob 都没有——扫描面为空，零命中会被读成干净", file=sys.stderr)
        return 1

    # blob → 第一个已知路径（只用于报告；同一个 blob 可能有多个路径）
    paths: dict[bytes, str] = {}
    for ln in _git_bytes("rev-list", "--all", "--objects").splitlines():
        parts = ln.split(b" ", 1)
        if len(parts) == 2 and parts[0] not in paths:
            paths[parts[0]] = parts[1].decode("utf-8", "replace")

    blob_hits = 0
    # 🔴 必须**分块**：把上万个 SHA 一次写进 `cat-file --batch` 的 stdin，会在"子进程 stdout
    # 写满 64KB 管道、而父进程还在写 stdin"时死锁（实测挂住 20 分钟）。`communicate` 每次只
    # 喂一小批，读写由它内部交错，内存也被块大小封顶。
    chunk_size = 128
    for start in range(0, len(blob_shas), chunk_size):
        chunk = blob_shas[start:start + chunk_size]
        out = subprocess.run(["git", "-C", str(ROOT), "cat-file", "--batch"],
                             input=b"\n".join(chunk) + b"\n",
                             check=True, capture_output=True).stdout
        off = 0
        for sha in chunk:
            nl = out.find(b"\n", off)
            if nl < 0:
                break
            header = out[off:nl]
            fields = header.split()
            off = nl + 1
            if len(fields) < 3 or fields[1] != b"blob":
                continue
            size = int(fields[2])
            data = out[off:off + size]
            off += size + 1  # 内容后面的 \n
            # 二进制也走同一条匹配入口：`errors="replace"` 不会动 ASCII 字节，
            # 所以"压缩数据里碰巧命中"仍然会被报出来（那是误报，看上下文就能排除）。
            matched = sorted({label for _, label in _matches(data.decode("utf-8", "replace"))})
            if matched:
                blob_hits += 1
                name = paths.get(sha, "(无路径：不可达对象)")
                hits.append(f"blob {sha.decode()[:12]} @ {name}: " + ", ".join(matched))

    print(f"[cleanroom --history] blob {len(blob_shas)} 个（含不可达）/ 提交信息 / reflog / stash；"
          f"含被禁词的 blob {blob_hits} 个")
    if hits:
        for h in hits[:200]:
            print(f"  ERROR {h}")
        if len(hits) > 200:
            print(f"  … 另有 {len(hits) - 200} 条")
        print(f"[cleanroom --history] 🔴 {len(hits)} 处命中。清理路线 → "
              f"git:docs/cleanroom_history_scrub.md（原文已删，见 git 历史）")
        return 1
    return 0


def main() -> int:
    verbose = "-v" in sys.argv[1:]
    # 先自检，再扫描：闸门失效时不许给出"干净"这个结论（失败不出声 = 假绿）。
    self_rc = selftest()
    if self_rc != 0:
        return self_rc
    if "--history" in sys.argv[1:]:
        return history_scan(verbose)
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
        for offset, label in _matches(text):
            line = text.count("\n", 0, offset) + 1
            hits.append(f"{rel}:{line}: {label}")

    if verbose or hits:
        print(f"[cleanroom] 扫描 {scanned} 个文本文件，被禁词 {len(BANNED)} 条（豁免 "
              f"{len(EXEMPT_PREFIXES)} 个目录前缀 + {len(EXEMPT_FILES)} 个文件）")
    if hits:
        for h in hits:
            print(f"  ERROR {h}")
        print(f"[cleanroom] 🔴 {len(hits)} 处命中。这些词是外部派生实现的痕迹，"
              f"规格与判据在 docs/restir_spec.md；改写口径见 git:docs/restir_cleanroom_plan.md")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
