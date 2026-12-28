"""构建格式与 PCM 体积预算护栏（编译峰值内存防复发，§25）。

两条规则（规则本体都是纯函数，合成输入自检直接吃同一实现）：

1. `build_flags_checks`：Clang C++ modules 必须显式 `-fmodules-reduced-bmi`，且走单阶段
   `-fmodule-output`；CMake 源或 compile_commands 里出现 `--precompile` / `-fprecompile*` /
   `-fno-modules-reduced-bmi` 即 error。实测（2026-12-28，clang 23）：`--precompile -o`
   **即使传 reduced-bmi 也产出 Full BMI**（PCM 2.57MB → 26.51MB），所以两阶段不是等价写法。
   失效必须出声：CMake 文件全读不到 / compile_commands 里一个模块单元都没解析出来 → error，
   「零警告」不能被读成「格式正确」。
2. `pcm_budget_checks`：扫描 just build 稳定产出的 `kdx/kdxstd/logger` 三个 CMakeFiles 树，
   对 PCM 单文件大小与总量设绝对预算（抓 Full BMI / 重型第三方头回 GMF）。不做逐文件棘轮
   ——任何代码改动都会改变 PCM 字节数；也不把 tests/tools 树算进总量（是否构建过会漂移）。
"""

import os
import shlex
from pathlib import Path

from config import (BUILD_BANNED_MODULE_FLAGS, BUILD_CMAKE_SCAN_FILES,
                    BUILD_CMAKE_SCAN_GLOBS, BUILD_REDUCED_BMI_FLAG, PCM_BUDGET_DIRS,
                    PCM_SINGLE_MAX_BYTES, PCM_TOTAL_MAX_BYTES, ROOT)
from fs import read_text
from models import Warning
from rules_layers import _strip_cmake_comments

BUILD_FLAGS_SCAN_NOTES: dict[str, int] = {}
PCM_BUDGET_SCAN_NOTES: dict[str, object] = {}


def _banned_token(tok: str) -> str | None:
    for flag in BUILD_BANNED_MODULE_FLAGS:
        if tok == flag or tok.startswith(flag + "="):
            return flag
    return None


def _scan_cmake_sources(files: dict[str, str]) -> list[Warning]:
    """CMake 源码检查（纯函数）：禁两阶段 precompile + 根 CMake 必须显式 reduced-bmi。"""
    warnings: list[Warning] = []
    for rel, src in sorted(files.items()):
        clean = _strip_cmake_comments(src)
        for lineno, line in enumerate(clean.splitlines(), 1):
            for flag in BUILD_BANNED_MODULE_FLAGS:
                if flag in line:
                    warnings.append(Warning(rel, lineno,
                        f"CMake 出现禁用模块标志 {flag}——Clang 必须单阶段 -fmodule-output；"
                        f"`--precompile -o` 即使带 -fmodules-reduced-bmi 也产出 Full BMI"
                        f"（PCM ~10x，见 docs/构建.md）", "error"))
    root = files.get("CMakeLists.txt")
    if root is None:
        warnings.append(Warning("CMakeLists.txt", 0,
            "build_flags: 读不到根 CMakeLists.txt，reduced BMI 规则**未执行**", "error"))
    elif BUILD_REDUCED_BMI_FLAG not in _strip_cmake_comments(root):
        warnings.append(Warning("CMakeLists.txt", 0,
            f"根 CMakeLists.txt 缺少显式 Clang 标志 {BUILD_REDUCED_BMI_FLAG}——"
            f"不能依赖 Clang 默认值（版本/配置变化会悄悄变 Full BMI）", "error"))
    return warnings


def _module_command_warnings(rel: str, tokens: list[str],
                             require_module_output: bool = True) -> list[Warning]:
    """单个 C++ 模块编译命令的 token 级检查（纯函数；锚点直接喂合成命令）。"""
    warnings: list[Warning] = []
    for tok in tokens:
        flag = _banned_token(tok)
        if flag is not None:
            warnings.append(Warning(rel, 0,
                f"模块编译命令含禁用标志 {flag}——必须单阶段 -fmodule-output；"
                f"--precompile -o 会输出 Full BMI（见 docs/构建.md）", "error"))
    if BUILD_REDUCED_BMI_FLAG not in tokens:
        warnings.append(Warning(rel, 0,
            f"模块编译命令缺少 {BUILD_REDUCED_BMI_FLAG}——reduced BMI 未显式启用（防退化成 Full BMI）",
            "error"))
    if require_module_output and not any(t.startswith("-fmodule-output") for t in tokens):
        warnings.append(Warning(rel, 0,
            "模块编译命令缺少 -fmodule-output——CMake 单阶段模块编译形态被改了（两阶段？）",
            "error"))
    return warnings


def _read_cmake_sources() -> dict[str, str]:
    files: dict[str, str] = {}
    for rel in BUILD_CMAKE_SCAN_FILES:
        src = read_text(Path(ROOT) / rel)
        if src is not None:
            files[rel] = src
    for pattern in BUILD_CMAKE_SCAN_GLOBS:
        for p in sorted(Path(ROOT).glob(pattern)):
            if p.is_file():
                rel = p.resolve().relative_to(Path(ROOT).resolve()).as_posix()
                src = read_text(p)
                if src is not None:
                    files[rel] = src
    return files


def _expand_tokens(entry: dict) -> tuple[list[str], bool]:
    """编译命令 + @response（modmap）展开 → (token 表, @response 是否齐全)。"""
    raw: list[str] = []
    complete = True
    for a in shlex.split(str(entry.get("command", "")), posix=os.name != "nt"):
        if a.startswith("@"):
            rf = a[1:]
            if not os.path.isabs(rf):
                rf = os.path.join(str(entry.get("directory", "")), rf)
            if os.path.exists(rf):
                with open(rf, encoding="utf-8") as f:
                    raw.extend(shlex.split(f.read().strip()))
            else:
                complete = False
                raw.append(a)
        else:
            raw.append(a)
    return raw, complete


def _is_module_command(rel: str, tokens: list[str]) -> bool:
    if rel.endswith(".cppm"):
        return True
    for i, tok in enumerate(tokens):
        if tok == "-x" and i + 1 < len(tokens) and tokens[i + 1] == "c++-module":
            return True
        if tok == "-x c++-module":
            return True
    return False


def _is_clang_driver(tokens: list[str]) -> bool:
    if not tokens:
        return False
    base = os.path.basename(tokens[0]).lower()
    return "clang" in base


def build_flags_checks(build_dir: str, by_file: dict[str, dict]) -> list[Warning]:
    """§25：核对 CMake 源与 compile_commands 的模块编译格式（reduced BMI + 单阶段）。"""
    warnings: list[Warning] = []
    cmake_files = _read_cmake_sources()
    warnings.extend(_scan_cmake_sources(cmake_files))

    module_units = 0
    expanded_units = 0
    for full, entry in sorted(by_file.items()):
        tokens, complete = _expand_tokens(entry)
        try:
            rel = Path(full).resolve().relative_to(Path(ROOT).resolve()).as_posix()
        except ValueError:
            rel = full
        if not _is_module_command(rel, tokens):
            continue
        module_units += 1
        if complete:
            expanded_units += 1
        # 非 Clang 驱动不要求 reduced-bmi（该标志是 Clang 专属）；禁用标志仍一律拦
        ws = _module_command_warnings(rel, tokens,
                                      require_module_output=complete)
        if not _is_clang_driver(tokens):
            ws = [w for w in ws if "缺少 " + BUILD_REDUCED_BMI_FLAG not in w.msg]
        warnings.extend(ws)

    BUILD_FLAGS_SCAN_NOTES.clear()
    BUILD_FLAGS_SCAN_NOTES.update({
        "CMake 源": len(cmake_files),
        "模块单元": module_units,
        "展开完整": expanded_units,
    })
    if not cmake_files:
        warnings.append(Warning("CMakeLists.txt", 0,
            "build_flags: 一个 CMake 源文件都读不到，规则**未执行**", "error"))
    if module_units == 0:
        warnings.append(Warning(build_dir, 0,
            "build_flags: compile_commands 里解析出 0 个 C++ 模块单元，模块格式规则**未执行**"
            "——这不是「格式正确」", "error"))
    return warnings


def build_flags_readout() -> str:
    """构建格式规则覆盖面读数；空串 = 没跑过。"""
    if not BUILD_FLAGS_SCAN_NOTES:
        return ""
    return (f"CMake 源 {BUILD_FLAGS_SCAN_NOTES['CMake 源']} 个 / 模块单元 "
            f"{BUILD_FLAGS_SCAN_NOTES['模块单元']} 个（命令完整展开 "
            f"{BUILD_FLAGS_SCAN_NOTES['展开完整']} 个）")


def _pcm_budget_warnings(entries: list[tuple[str, int]]) -> list[Warning]:
    """PCM 预算判据本体（纯函数）：单文件上限 + 稳定目标树总预算。"""
    if not entries:
        return []
    warnings: list[Warning] = []
    for rel, size in sorted(entries, key=lambda x: (-x[1], x[0])):
        if size > PCM_SINGLE_MAX_BYTES:
            warnings.append(Warning(rel, 0,
                f"PCM {size / 1048576:.1f} MiB 超过单文件预算 "
                f"{PCM_SINGLE_MAX_BYTES / 1048576:.0f} MiB——查是否 Full BMI（--precompile -o）"
                f"或重型第三方头回了 GMF（判据见 docs/风格检查规则.md §23/§25）", "error"))
    total = sum(size for _rel, size in entries)
    if total > PCM_TOTAL_MAX_BYTES:
        warnings.append(Warning("build", 0,
            f"稳定目标树 PCM 总量 {total / 1048576:.1f} MiB 超过预算 "
            f"{PCM_TOTAL_MAX_BYTES / 1048576:.0f} MiB（{len(entries)} 个 .pcm）"
            f"——编译峰值内存防复发预算被突破", "error"))
    return warnings


def pcm_budget_checks(build_dir: str) -> list[Warning]:
    """§25：扫 kdx/kdxstd/logger 三个 PCM 树，超单文件/总量预算即 error。"""
    warnings: list[Warning] = []
    entries: list[tuple[str, int]] = []
    scanned_dirs = 0
    for sub in PCM_BUDGET_DIRS:
        base = os.path.join(build_dir, sub)
        if not os.path.isdir(base):
            continue
        scanned_dirs += 1
        for root, _dirs, files in os.walk(base):
            for name in files:
                if not name.endswith(".pcm"):
                    continue
                p = os.path.join(root, name)
                try:
                    size = os.path.getsize(p)
                except OSError:
                    continue
                entries.append((os.path.relpath(p, build_dir), size))
    total = sum(size for _rel, size in entries)
    largest_rel, largest = ("", 0)
    if entries:
        largest_rel, largest = max(entries, key=lambda x: (x[1], x[0]))
    PCM_BUDGET_SCAN_NOTES.clear()
    PCM_BUDGET_SCAN_NOTES.update({
        "树": scanned_dirs,
        "文件": len(entries),
        "总量": total,
        "最大": largest,
        "最大文件": largest_rel,
    })
    warnings.extend(_pcm_budget_warnings(entries))
    return warnings


def pcm_budget_readout() -> str:
    """PCM 预算覆盖面读数；空串 = 没跑过。"""
    if not PCM_BUDGET_SCAN_NOTES:
        return ""
    n = int(PCM_BUDGET_SCAN_NOTES["文件"])
    if n == 0:
        return "0 个 PCM（目标树未构建/clean）"
    return (f"{n} 个 PCM / 合计 {int(PCM_BUDGET_SCAN_NOTES['总量']) / 1048576:.1f} MiB / "
            f"最大 {int(PCM_BUDGET_SCAN_NOTES['最大']) / 1048576:.1f} MiB"
            f"（{PCM_BUDGET_SCAN_NOTES['最大文件']}）/ 预算单文件 "
            f"{PCM_SINGLE_MAX_BYTES / 1048576:.0f} MiB 总 "
            f"{PCM_TOTAL_MAX_BYTES / 1048576:.0f} MiB")


# 自检锚点：(名字, 判定类别, 输入, 是否必须报)
_CMAKE_GOOD = "add_compile_options(\"-fmodules-reduced-bmi\")\n"
_CMAKE_ANCHORS: tuple[tuple[str, dict[str, str], bool], ...] = (
    ("根 CMake 带 reduced-bmi 且无禁用标志放行", {"CMakeLists.txt": _CMAKE_GOOD}, False),
    ("CMake 代码里出现 --precompile 必须报（阳性对照）",
     {"CMakeLists.txt": _CMAKE_GOOD + "set(CMAKE_CXX_FLAGS \"${CMAKE_CXX_FLAGS} --precompile\")\n"},
     True),
    ("CMake 代码里出现 -fno-modules-reduced-bmi 必须报",
     {"CMakeLists.txt": _CMAKE_GOOD + "add_compile_options(\"-fno-modules-reduced-bmi\")\n"},
     True),
    ("CMake 注释里的 --precompile 不报（剥注释生效）",
     {"CMakeLists.txt": _CMAKE_GOOD + "# 不要用 --precompile -o\n"}, False),
    ("根 CMake 缺 reduced-bmi 必须报",
     {"CMakeLists.txt": "project(x LANGUAGES CXX)\n"}, True),
)

_CMD_GOOD = ["clang++", "-std=c++23", "-fmodules-reduced-bmi",
             "-fmodule-output=a.pcm", "-c", "a.cppm", "-o", "a.o"]
_CMD_ANCHORS: tuple[tuple[str, list[str], bool, bool], ...] = (
    ("合规模块命令（reduced-bmi + -fmodule-output + -c）放行", _CMD_GOOD, True, False),
    ("模块命令含 --precompile 必须报（阳性对照）",
     ["clang++", "-fmodules-reduced-bmi", "--precompile", "a.cppm", "-o", "a.pcm"],
     True, True),
    ("模块命令缺 -fmodules-reduced-bmi 必须报",
     [t for t in _CMD_GOOD if t != "-fmodules-reduced-bmi"], True, True),
    ("模块命令缺 -fmodule-output（两阶段形态）必须报",
     [t for t in _CMD_GOOD if not t.startswith("-fmodule-output")], True, True),
)

_PCM_ANCHORS: tuple[tuple[str, list[tuple[str, int]], bool], ...] = (
    ("PCM 在预算内放行", [("a.pcm", 10 * 1024 * 1024)], False),
    ("单文件超预算必须报（阳性对照）",
     [("a.pcm", PCM_SINGLE_MAX_BYTES + 1)], True),
    ("总量超预算必须报",
     [(f"f{i}.pcm", 30 * 1024 * 1024) for i in range(0, PCM_TOTAL_MAX_BYTES // (30 * 1024 * 1024) + 1)],
     True),
)


def build_scope_checks() -> list[Warning]:
    """§25 护栏的护栏：CMake/编译命令/PCM 预算三条判据都会真的红，且不误伤合规输入。"""
    out: list[Warning] = []
    for name, files, want in _CMAKE_ANCHORS:
        ws = _scan_cmake_sources(files)
        if want and not ws:
            out.append(Warning("tools/checks/config.py", 0,
                f"构建格式锚点失效：「{name}」没报——CMake 扫描/剥注释被改坏", "error"))
        if not want and ws:
            out.append(Warning("tools/checks/config.py", 0,
                f"构建格式锚点失效：「{name}」误报 {ws[0].msg}——剥注释或判据被改坏", "error"))
    for name, tokens, require_out, want in _CMD_ANCHORS:
        ws = _module_command_warnings("kdx/probe.cppm", tokens, require_module_output=require_out)
        if want and not ws:
            out.append(Warning("tools/checks/config.py", 0,
                f"模块编译命令锚点失效：「{name}」没报——格式判据变成恒真", "error"))
        if not want and ws:
            out.append(Warning("tools/checks/config.py", 0,
                f"模块编译命令锚点失效：「{name}」误报——合规单阶段命令被误伤", "error"))
    for name, entries, want in _PCM_ANCHORS:
        ws = _pcm_budget_warnings(entries)
        if want and not ws:
            out.append(Warning("tools/checks/config.py", 0,
                f"PCM 预算锚点失效：「{name}」没报——预算判据变成恒真", "error"))
        if not want and ws:
            out.append(Warning("tools/checks/config.py", 0,
                f"PCM 预算锚点失效：「{name}」误报——合规体积被误伤", "error"))
    return out
