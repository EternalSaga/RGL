"""检查框架自身缓存的护栏（进程内读盘/剥注释/模块解析缓存 + worker 持久缓存）。

动机：source_checks 的提速依赖进程内缓存（fs.read_text、rules_text.strip_comments /
parse_module_file、cmdclean 命令/response token 等）、worker 的解析缓存键与跨 clean
复用的依赖校验条目。缓存一旦“返回陈旧结果”或“键漏了维度”，检查只会更安静地报 0 警告
——恰是本项目最贵的假绿形态。本模块用合成输入（正反各一侧）钉住语义，每次 just checks 都跑：

- read_text：重复读同一路径命中缓存（返回同一对象）；文件内容/尺寸/mtime 变化后必须
  重读出新内容；缺失文件不缓存失败（创建后立即可读）；不同路径互不串内容。
- strip_comments：行注释/块注释剥掉、换行保留（行号不漂）；字符串与字符字面量里的
  `//`、`/*` 不剥；相同输入命中缓存但不同输入结果独立（不串键）。
- parse_module_file：相同输入结果一致；不同模块声明不串键（缓存键覆盖整段源码）。
- worker.cache_key：同输入稳定；源字节 / 编译命令 / 工具链版本 / schema 版本任一变化
  都必须换键——否则增量缓存会在改命令或升级编译器后返回旧指标。
- worker 缓存条目依赖校验：命中需 format/metrics/deps 完整且每个依赖 stat 全等；
  依赖 size/mtime 变化、缺失、JSON 损坏或旧裸 metrics 条目都必须 miss（返回 None）——
  否则持久缓存跨 clean 复用会返回陈旧解析结果。

返回值：空表 = 缓存语义全对；否则逐条 error（进 --strict 棘轮）。
"""

import os
import tempfile
from pathlib import Path

from fs import read_text
from models import Warning
from rules_text import parse_module_file, strip_comments
from worker import (cache_key, load_cache_entry, resolve_dep_records,
                    write_cache_entry)

CACHE_SCOPE_NOTES: dict[str, int] = {}


def _check_read_text_cache() -> list[str]:
    bad: list[str] = []
    with tempfile.TemporaryDirectory(prefix="kdx-checks-cache-") as td:
        p = Path(td) / "probe.txt"
        p.write_text("one\n", encoding="utf-8")
        a = read_text(p)
        b = read_text(p)
        if a != "one\n":
            bad.append(f"首次读盘内容错: {a!r}")
        # 命中缓存（返回同一 str 对象；失败说明缓存没生效，或者每次都重读）
        if a is not b:
            bad.append("同路径重复 read_text 未命中进程内缓存（返回新对象）")
        # 写新内容（尺寸变化）→ mtime/size 键必须失效并读出 "two\n"
        p.write_text("two\n", encoding="utf-8")
        c = read_text(p)
        if c != "two\n":
            bad.append(f"文件改写后 read_text 返回陈旧内容: {c!r}")
        # 同尺寸内容改写 → 强制推进 mtime_ns，仍必须失效
        p.write_text("six\n", encoding="utf-8")
        os.utime(p, ns=(p.stat().st_atime_ns, p.stat().st_mtime_ns + 1_000_000))
        d = read_text(p)
        if d != "six\n":
            bad.append(f"同尺寸改写 + mtime 变化后 read_text 返回陈旧内容: {d!r}")
        # 缺失文件不缓存失败：创建后立即可读
        missing = Path(td) / "new.txt"
        if read_text(missing) is not None:
            bad.append("缺失文件 read_text 应返回 None")
        missing.write_text("fresh\n", encoding="utf-8")
        if read_text(missing) != "fresh\n":
            bad.append("缺失→创建后 read_text 仍返回 None（失败被缓存）")
        # 两个路径互不串内容
        if read_text(p) != "six\n":
            bad.append("不同路径读盘缓存串内容")
    return bad


def _check_strip_comments_cache() -> list[str]:
    bad: list[str] = []
    line = "int a = 1; // comment\nint b = 2;\n"
    got = strip_comments(line)
    if "comment" in got or "int a = 1;" not in got or got.count("\n") != line.count("\n"):
        bad.append(f"strip_comments 行注释/换行语义错: {got!r}")
    block = "a\n/* x\ny */b\n"
    got_b = strip_comments(block)
    if "x" in got_b or "y" in got_b or "a" not in got_b or "b" not in got_b \
            or got_b.count("\n") != block.count("\n"):
        bad.append(f"strip_comments 块注释/行号保真语义错: {got_b!r}")
    # 字符串/字符字面量里的 //、/* 不能进注释态
    lit = 'const char* s = "// not comment"; char c = \'/\'; /* real */ int z;\n'
    got_l = strip_comments(lit)
    if "// not comment" not in got_l or "real" in got_l or "int z;" not in got_l:
        bad.append(f"strip_comments 字面量保护语义错: {got_l!r}")
    # 缓存键按内容区分：同内容重复调用一致，换内容不串结果
    if strip_comments(line) != got or strip_comments(block) == got:
        bad.append("strip_comments 缓存跨输入串结果")
    return bad


def _check_parse_module_cache() -> list[str]:
    bad: list[str] = []
    src_a = "module;\n#include <fmt/format.h>\nexport module mod_a;\nimport b;\n"
    src_b = "module;\nexport module mod_b;\nimport c;\nexport import d;\n"
    a1 = parse_module_file(src_a)
    a2 = parse_module_file(src_a)
    b = parse_module_file(src_b)
    if a1.name != "mod_a" or a1.gmf_incs[0][0] != "fmt/format.h":
        bad.append(f"parse_module_file 解析结果错: {a1!r}")
    if a1 != a2:
        bad.append("parse_module_file 同输入两次结果不一致")
    if b.name != "mod_b" or set(b.imps) != {"c", "d"}:
        bad.append(f"parse_module_file 缓存串键（不同源码拿到相同结果？）: {b!r}")
    return bad


def _check_cache_key() -> list[str]:
    bad: list[str] = []
    src = b"export module probe;\n"
    cmd = ["-std=c++23", "-fmodule-file=a=x.pcm"]
    k0 = cache_key(src, cmd, "clang 23.1")
    k1 = cache_key(src, cmd, "clang 23.1")
    if k0 != k1:
        bad.append("cache_key 同输入不稳定（增量缓存会随机失效）")
    if cache_key(src + b" ", cmd, "clang 23.1") == k0:
        bad.append("cache_key 不随源码变化——改文件会命中旧指标")
    if cache_key(src, cmd + ["-O2"], "clang 23.1") == k0:
        bad.append("cache_key 不随编译命令变化——改 flag 会命中旧指标")
    if cache_key(src, cmd, "clang 23.2") == k0:
        bad.append("cache_key 不随工具链版本变化——升级编译器会命中旧指标")
    if cache_key(src, cmd, "clang 23.1", version="v0") == k0:
        bad.append("cache_key 不随 schema 版本变化——结构变更后旧缓存仍被复用")
    return bad


def _check_cache_entry_deps() -> list[str]:
    bad: list[str] = []
    with tempfile.TemporaryDirectory(prefix="kdx-checks-entry-") as td:
        header = Path(td) / "header.hpp"
        module = Path(td) / "mod.pcm"
        header.write_text("int a;\n", encoding="utf-8")
        module.write_bytes(b"pcm")
        metrics = {"total_lines": 1, "functions": [], "fields": [], "decls": []}
        deps = resolve_dep_records(
            [f"-fmodule-file=m={module}"], {str(header), str(Path(td) / "missing.h")})
        by_path = {d[0]: d for d in deps}
        if str(header) not in by_path or str(module) not in by_path:
            bad.append(f"resolve_dep_records 漏了 include/PCM 依赖: {list(by_path)}")
        missing = str(Path(td) / "missing.h")
        if by_path.get(missing, [None, None, None])[1:] != [-1, -1]:
            bad.append("resolve_dep_records 缺失依赖未记 -1（下次校验会误判有效）")
        cache = Path(td) / "entry.json"
        write_cache_entry(str(cache), metrics, [d for d in deps if d[1] != -1])
        if load_cache_entry(str(cache)) != metrics:
            bad.append("合法缓存条目未命中（持久缓存会每次重解析）")
        # 依赖内容/大小变化 → 必须 miss
        header.write_text("int ab;\n", encoding="utf-8")
        if load_cache_entry(str(cache)) is not None:
            bad.append("依赖 size 变化后缓存仍命中（返回陈旧指标）")
        header.write_text("int a;\n", encoding="utf-8")
        write_cache_entry(str(cache), metrics, resolve_dep_records([], {str(header)}))
        os.utime(header, ns=(header.stat().st_atime_ns,
                             header.stat().st_mtime_ns + 1_000_000))
        if load_cache_entry(str(cache)) is not None:
            bad.append("依赖 mtime 变化后缓存仍命中（返回陈旧指标）")
        # 依赖缺失 → miss
        write_cache_entry(str(cache), metrics, resolve_dep_records([], {str(header)}))
        header.unlink()
        if load_cache_entry(str(cache)) is not None:
            bad.append("依赖缺失后缓存仍命中（陈旧指标）")
        # 旧裸 metrics JSON（无 format/deps）→ miss
        cache.write_text('{"total_lines": 1, "functions": []}', encoding="utf-8")
        if load_cache_entry(str(cache)) is not None:
            bad.append("旧裸 metrics 缓存条目被当作新格式命中（缺少依赖校验）")
        # 损坏 JSON → miss
        cache.write_text("{ broken", encoding="utf-8")
        if load_cache_entry(str(cache)) is not None:
            bad.append("损坏缓存 JSON 未按 miss 处理")
    return bad


def cache_scope_checks() -> list[Warning]:
    """运行五组缓存正反自检；失败给 error（缓存失效必须响亮）。"""
    groups = (
        ("read_text", _check_read_text_cache()),
        ("strip_comments", _check_strip_comments_cache()),
        ("parse_module_file", _check_parse_module_cache()),
        ("cache_key", _check_cache_key()),
        ("cache_entry_deps", _check_cache_entry_deps()),
    )
    CACHE_SCOPE_NOTES.clear()
    CACHE_SCOPE_NOTES["组数"] = len(groups)
    CACHE_SCOPE_NOTES["失败"] = sum(len(bad) for _, bad in groups)
    out: list[Warning] = []
    for name, bad in groups:
        for msg in bad:
            out.append(Warning("tools/checks/cache_scope_checks.py", 0,
                               f"检查框架缓存自检失败 [{name}]: {msg}", "error"))
    return out


def cache_scope_readout() -> str:
    """@return 覆盖面读数；空串 = 自检没跑到"""
    n = CACHE_SCOPE_NOTES.get("组数", 0)
    if not n:
        return ""
    return f"{n} 组正反自检 / 失败 {CACHE_SCOPE_NOTES.get('失败', 0)} 组"
