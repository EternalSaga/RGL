#!/usr/bin/env python3
"""Shader 编译配方清单生成（批 7：CMake 产物声明 → machine-readable manifest）。

stdlib-only（AGENTS.md 工具语言纪律：留在 Python 的工具只准 stdlib）。

## 输入 → 输出

输入 = `cmake/KdxSlang.cmake` 的 `kdx_shader*` 配方在 configure 期写出的基础配方 TSV
（`build/kdx/generated_shaders/shader_recipes.tsv`，由 `kdx_write_shader_recipes()` 生成）：

    #COMMON<TAB><SLANG_FLAGS_STR>        ← 与 CMake SLANG_FLAGS 同源（唯一声明点）
    <src><TAB><out_stem><TAB><extra_flags>

本脚本对每条基础配方：
- `source_rel = <src>.slang`（相对 `--shaders-dir`）；
- `output_rel = generated_shaders/<out_stem>.spv`（相对构建 CWD = build/kdx）；
- `stage` 从源文件名后缀推断：`.mesh.slang`→mesh、`.frag.slang`→frag、`.comp.slang`→comp、
  `.task.slang`→task、`.trace.slang`→trace、其它→unknown；
- `flags = #COMMON 行 + extra_flags`（**不在 Python 里抄一份 SLANG_FLAGS**）；
- `deps` = 主源的 import/include 传递闭包（含主源；相对 shaders-dir 升序，逗号分隔）。
  import/include 解析直接复用 `tools/check_shader_deps.py` 的 `closure_of`（避免维护第二份
  DSL 解析）；该模块的 `SHADERS_DIR` 全局指针在本脚本里指向 `--shaders-dir`。

输出 `shader_manifest.tsv`：`#` 注释头 + 每行 5 列 tab 分隔：
`output_rel\tsource_rel\tstage\tflags\tdeps_comma`（flags 只含空格，不含 tab/换行；
deps 为空也保留列）。排序按 `(source_rel, output_rel)` 稳定，便于 diff。

## 防御（全部非零退出并点名文件/行，不静默写空清单）

recipes 为空 / 缺 `#COMMON` 行 / 配方行格式错 / 重复 out_stem / shaders-dir 不存在 /
主源缺失 / import 闭包解析失败 / 输出 0 条 —— 任一命中：打印原因、不覆盖输出、exit 1。
成功时打印 entry 数 / 源数 / 变体数（extra_flags 非空条目）/ 阶段分布，供构建日志。

用法：
    python3 tools/gen_shader_manifest.py \\
        --recipes build/kdx/generated_shaders/shader_recipes.tsv \\
        --shaders-dir kdx/shaders \\
        --output build/kdx/generated_shaders/shader_manifest.tsv
"""

from __future__ import annotations

import argparse
import sys
from collections import Counter
from pathlib import Path

# 复用 DEP 检查器的 import 解析/闭包实现（单一 DSL 解析，不复制第二份）。
sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_shader_deps as csd  # noqa: E402

STAGE_SUFFIXES = (
    (".mesh.slang", "mesh"),
    (".frag.slang", "frag"),
    (".comp.slang", "comp"),
    (".task.slang", "task"),
    (".trace.slang", "trace"),
)
STAGE_ORDER = ("mesh", "frag", "comp", "task", "trace", "unknown")
COMMON_PREFIX = "#COMMON\t"


def fail(messages: list[str]) -> int:
    """打印全部错误（带前缀）并返回 1。"""
    for msg in messages:
        print(f"\033[1;31m[shader-manifest-ERROR]\033[0m {msg}", file=sys.stderr)
    return 1


def infer_stage(source_rel: str) -> str:
    """从源文件名后缀推断阶段；未知后缀返回 `unknown`。"""
    name = Path(source_rel).name
    for suffix, stage in STAGE_SUFFIXES:
        if name.endswith(suffix):
            return stage
    return "unknown"


def parse_recipes(text: str) -> tuple[str | None, list[dict], list[str], list[str]]:
    """解析基础配方 TSV → (COMMON flags, 配方条目, 错误列表, 编译器信息注释行)。"""
    common: str | None = None
    recipes: list[dict] = []
    errors: list[str] = []
    compiler_lines: list[str] = []
    seen_stems: dict[str, int] = {}
    for lineno, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        if line.startswith("#"):
            if line.startswith(COMMON_PREFIX):
                parts = line.split("\t")
                if len(parts) != 2 or not parts[1].strip():
                    errors.append(f"配方文件第 {lineno} 行：#COMMON 行格式错（应为 "
                                  f"`#COMMON<TAB><SLANG_FLAGS_STR>`）")
                elif common is not None:
                    errors.append(f"配方文件第 {lineno} 行：重复的 #COMMON 行")
                else:
                    common = parts[1].strip()
            elif line.startswith("#COMMON"):
                errors.append(f"配方文件第 {lineno} 行：#COMMON 行缺制表符（应为 "
                              f"`#COMMON<TAB><SLANG_FLAGS_STR>`）")
            elif line.startswith(("#SLANGC", "#SLANG_VERSION", "#SLANG_SOURCE")):
                compiler_lines.append(line)
            continue
        fields = line.split("\t")
        if len(fields) != 3:
            errors.append(f"配方文件第 {lineno} 行：期望 3 列 src<TAB>out_stem<TAB>extra_flags，"
                          f"实际 {len(fields)} 列")
            continue
        src, out_stem, extra = fields[0], fields[1], fields[2].strip()
        bad_field = None
        for key, value in (("src", src), ("out_stem", out_stem)):
            if not value:
                bad_field = f"{key} 为空"
            elif any(ch.isspace() for ch in value):
                bad_field = f"{key} 含空白: {value!r}"
            if bad_field:
                errors.append(f"配方文件第 {lineno} 行：{bad_field}")
                break
        if bad_field:
            continue
        if out_stem in seen_stems:
            errors.append(f"配方文件第 {lineno} 行：重复 out_stem '{out_stem}'"
                          f"（首次出现在第 {seen_stems[out_stem]} 行）")
            continue
        seen_stems[out_stem] = lineno
        recipes.append({
            "line": lineno,
            "src": src,
            "out_stem": out_stem,
            "extra_flags": extra,
        })
    return common, recipes, errors, compiler_lines


def shader_rel(path: Path, shaders_dir: Path) -> str:
    """shader 文件 → 相对 shaders-dir 的 posix 路径（失败则给绝对路径用于点名）。"""
    try:
        return path.resolve().relative_to(shaders_dir).as_posix()
    except ValueError:
        return path.resolve().as_posix()


def collect_closure(main: Path, shaders_dir: Path) -> tuple[list[str], list[str]]:
    """主源 → (相对 shaders-dir 升序闭包含主源, 未解析边错误)。"""
    csd.SHADERS_DIR = shaders_dir  # 复用 closure_of 的 import 解析（唯一 DSL 解析）
    files, _parent, unresolved = csd.closure_of(main)
    errors: list[str] = []
    for importer, line, ref in unresolved:
        errors.append(f"{shader_rel(importer, shaders_dir)}:{line}: import '{ref}' 解析不到"
                      f"（shaders-dir 下无对应 .slang）")
    rels: list[str] = []
    for path in files:
        try:
            rel = path.resolve().relative_to(shaders_dir).as_posix()
        except ValueError:
            errors.append(f"闭包文件在 shaders-dir 之外: {path.resolve().as_posix()}")
            continue
        rels.append(rel)
    return sorted(rels), errors


def write_manifest(output: Path, rows: list[dict], compiler_lines: list[str] | None = None) -> None:
    """写带注释头的 5 列 tab 清单（先写临时文件再原子替换）。"""
    header = [
        "# shader_manifest —— 构建期由 tools/gen_shader_manifest.py 生成，勿手改。",
        "# 生成来源：CMake kdx_shader* 配方登记（generated_shaders/shader_recipes.tsv）"
        " + SLANG_FLAGS（#COMMON）+ kdx/shaders import 闭包。",
    ]
    if compiler_lines:
        header.append("# 编译器信息（来自基础配方注释行）：")
        for line in compiler_lines:
            header.append(f"# {line}")
    header += [
        "# 列（5 列 tab 分隔）：output_rel<TAB>source_rel<TAB>stage<TAB>flags<TAB>deps_comma",
        "#   output_rel : 相对构建 CWD（build/kdx）的输出 SPV 路径",
        "#   source_rel : 相对 shaders 目录的主源路径",
        "#   stage      : mesh | frag | comp | task | trace | unknown（源文件名后缀推断）",
        "#   flags      : 完整 slangc flags（公共 flags 空格拼接配方额外 flags）",
        "#   deps_comma : 主源 import/include 传递闭包（含主源，升序逗号分隔；空 = 无依赖）",
    ]
    lines = list(header)
    for row in rows:
        fields = [
            row["output_rel"],
            row["source_rel"],
            row["stage"],
            row["flags"],
            ",".join(row["deps"]),
        ]
        for field in fields:
            if any(ch in field for ch in ("\t", "\n", "\r")):
                raise ValueError(f"输出字段含 tab/换行（破坏 TSV）: {field!r}")
        lines.append("\t".join(fields))
    output.parent.mkdir(parents=True, exist_ok=True)
    tmp = output.with_name(output.name + ".tmp")
    tmp.write_text("\n".join(lines) + "\n", encoding="utf-8")
    tmp.replace(output)


def build_rows(common: str, recipes: list[dict], shaders_dir: Path) -> tuple[list[dict], list[str]]:
    """逐条配方展开为 manifest 行 → (rows, errors)。"""
    rows: list[dict] = []
    errors: list[str] = []
    for recipe in recipes:
        src = recipe["src"]
        out_stem = recipe["out_stem"]
        source_rel = f"{src}.slang"
        main = shaders_dir / source_rel
        if not main.is_file():
            errors.append(f"配方文件第 {recipe['line']} 行：主源不存在: "
                          f"{(shaders_dir / source_rel).as_posix()}")
            continue
        deps, closure_errors = collect_closure(main, shaders_dir)
        if closure_errors:
            for ce in closure_errors:
                errors.append(f"配方 {src}（第 {recipe['line']} 行）闭包解析失败: {ce}")
            continue
        extra = recipe["extra_flags"]
        flags = common if not extra else f"{common} {extra}"
        rows.append({
            "output_rel": f"generated_shaders/{out_stem}.spv",
            "source_rel": source_rel,
            "stage": infer_stage(source_rel),
            "flags": flags,
            "extra_flags": extra,
            "deps": deps,
        })
    rows.sort(key=lambda r: (r["source_rel"], r["output_rel"]))
    return rows, errors


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="生成 shader 编译配方清单（基础配方 TSV + import 闭包 → shader_manifest.tsv）")
    ap.add_argument("--recipes", required=True, metavar="PATH",
                    help="基础配方 TSV（kdx_write_shader_recipes 产物）")
    ap.add_argument("--shaders-dir", required=True, metavar="DIR",
                    help="shader 源目录（kdx/shaders）")
    ap.add_argument("--output", required=True, metavar="PATH",
                    help="输出 manifest TSV（build/kdx/generated_shaders/shader_manifest.tsv）")
    args = ap.parse_args(argv)

    errors: list[str] = []
    recipes_path = Path(args.recipes)
    if not recipes_path.is_file():
        return fail([f"基础配方文件不存在: {recipes_path}"])
    try:
        recipes_text = recipes_path.read_text(encoding="utf-8")
    except OSError as exc:
        return fail([f"基础配方文件读不出: {recipes_path}（{exc}）"])
    common, recipes, parse_errors, compiler_lines = parse_recipes(recipes_text)
    errors.extend(parse_errors)
    if common is None:
        errors.append(f"基础配方缺少 `#COMMON<TAB><SLANG_FLAGS_STR>` 行（{recipes_path}）——"
                      "公共 flags 必须来自 CMake 单一来源，不能在 Python 里补默认值")
    if not recipes and not parse_errors:
        errors.append(f"基础配方为空（0 条 kdx_shader* 配方）: {recipes_path}")

    shaders_dir = Path(args.shaders_dir).resolve()
    if not shaders_dir.is_dir():
        errors.append(f"shaders 目录不存在: {shaders_dir}")
    if errors:
        return fail(errors)

    rows, row_errors = build_rows(common, recipes, shaders_dir)
    errors.extend(row_errors)
    if errors:
        return fail(errors)
    if not rows:
        return fail([f"生成的清单 0 条（基础配方 {len(recipes)} 条全部无有效条目）"])

    output = Path(args.output)
    try:
        write_manifest(output, rows, compiler_lines)
    except (OSError, ValueError) as exc:
        return fail([f"写 manifest 失败: {output}（{exc}）"])

    stage_counts = Counter(row["stage"] for row in rows)
    stage_dist = ", ".join(f"{s}={stage_counts[s]}" for s in STAGE_ORDER if stage_counts[s])
    unique_sources = len({row["source_rel"] for row in rows})
    variants = sum(1 for row in rows if row["extra_flags"])
    print(f"[shader-manifest] entries={len(rows)} sources={unique_sources} "
          f"variants={variants} stages: {stage_dist} -> {output}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
