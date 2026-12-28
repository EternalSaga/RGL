"""仓库路径遍历与容错读文件（pathlib；相对路径一律仓库根起 POSIX 串）。

read_text 的 OSError→None 约定（style 非阻断、绝不 uncaught 崩构建）见函数
docstring——纯文本规则与 docs 扫描共用。
"""

from pathlib import Path
from typing import Iterator

from config import (DOC_POINTER_DIRS, DOC_POINTER_EXCLUDE_DIRS, DOC_POINTER_FILES,
                    DOC_POINTER_SUFFIXES, ROOT)


def read_text(path: str | Path) -> str | None:
    """容错读源文件文本：非 UTF-8 字节按 replace 解码（坏字节→U+FFFD，token 匹配无害）。

    纯文本规则在主进程跑，单个畸形文件（二进制/非法编码/读失败）**绝不允许**抛异常崩掉
    整个检查——style_check 非阻断，但 uncaught 异常 exit 1 会让 ninja 误判目标失败、-k1
    stall 整条构建（同 worker BrokenProcessPool 教训）。失败返回 None，调用方跳过该文件。
    """
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return None


def rel_posix(path: Path) -> str:
    """绝对/相对 Path → 仓库根起 POSIX 相对串。"""
    return path.resolve().relative_to(Path(ROOT).resolve()).as_posix()


def kdx_cppm_files() -> list[str]:
    """kdx/ 下全部 .cppm（含 kdxvk，排除 generated/），仓库相对 POSIX 路径。"""
    base = Path(ROOT) / "kdx"
    out = [
        rel_posix(p)
        for p in base.rglob("*.cppm")
        if "generated" not in p.relative_to(base).parts
    ]
    return sorted(out)


def kdx_tree_files(*suffixes: str) -> list[str]:
    """kdx/ 下给定后缀的文件（排除 generated/），仓库相对 POSIX 路径（排序）。"""
    base = Path(ROOT) / "kdx"
    out = [
        rel_posix(p)
        for p in base.rglob("*")
        if p.is_file()
        and p.suffix in suffixes
        and "generated" not in p.relative_to(base).parts
    ]
    return sorted(out)


def project_cppm_files(dirs: tuple[str, ...]) -> list[str]:
    """给定项目根下目录里的全部 `.cppm`（递归，仓库相对 POSIX 路径，排序去重）。

    跨目录扫描面（如 GMF 第三方头白名单覆盖 kdx/tests/tools/plugins/kdxstd/logger）共用；
    不扫仓库外路径，也不把 third_party 子模块算进项目规则面（由调用方的 dirs 明确边界）。
    """
    out: set[str] = set()
    for d in dirs:
        base = Path(ROOT) / d
        if not base.is_dir():
            continue
        for p in base.rglob("*.cppm"):
            if p.is_file():
                out.add(rel_posix(p))
    return sorted(out)


def tests_cppm_files(dirs: tuple[str, ...]) -> tuple[list[str], list[str]]:
    """测试侧扫描面：给定目录下全部 `.cppm` → (可读文件, 读失败文件)。

    读失败**必须带回来**而不是静默跳过：覆盖量具是「数数」的工具，少扫一个文件不是
    「少一条警告」而是**一个偏低的覆盖率**——它读起来像真数（同 rules_reflection
    「扫描面为空必须出声」的纪律，只是这里失效的方向是悄悄少算）。
    """
    ok: list[str] = []
    bad: list[str] = []
    for d in dirs:
        base = Path(ROOT) / d
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*.cppm")):
            if not p.is_file():
                continue
            rel = rel_posix(p)
            (ok if read_text(Path(ROOT) / rel) is not None else bad).append(rel)
    return sorted(ok), sorted(bad)


def docs_markdown_files() -> list[str]:
    """docs/（含子目录）全部 .md，仓库相对 POSIX 路径（排序）。"""
    base = Path(ROOT) / "docs"
    return sorted(rel_posix(p) for p in base.rglob("*.md") if p.is_file())


def doc_pointer_files() -> list[str]:
    """文档指针扫描面：白名单目录 × 白名单后缀 + 散文件（排除生成物/依赖/日志/文献）。

    与 docs_markdown_files 的区别：那条只扫 docs 的 .md，本条要覆盖**代码注释里
    的文档指针**（kdx/*.cppm、tests/、tools/、configs/*.lua 都写着 `docs/….md`）。
    """
    out = []
    for d in DOC_POINTER_DIRS:
        base = Path(ROOT) / d
        if not base.is_dir():
            continue
        for p in base.rglob("*"):
            if not p.is_file() or p.suffix not in DOC_POINTER_SUFFIXES:
                continue
            rel = rel_posix(p)
            if any(rel.startswith(e) for e in DOC_POINTER_EXCLUDE_DIRS):
                continue
            out.append(rel)
    for f in DOC_POINTER_FILES:
        if (Path(ROOT) / f).is_file():
            out.append(f)
    return sorted(set(out))


def iter_read(paths: Iterator[str] | list[str]) -> Iterator[tuple[str, str]]:
    """逐文件 read_text；读失败跳过。"""
    for rel in paths:
        src = read_text(Path(ROOT) / rel)
        if src is not None:
            yield rel, src
