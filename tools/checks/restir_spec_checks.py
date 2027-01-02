#!/usr/bin/env python3
"""ReSTIR 规格 ↔ 实现对账闸门：查三个 agent 之间的**三条边**，不是查代码风格。

## 为什么要有它

`docs/restir_spec.md` 是「读实现转述」那一站的产出，也是之后所有人读 ReSTIR 的唯一真相源。
这条产线的隔离形态（见 `git:docs/restir_cleanroom_plan.md` §1）决定了两件事：

- 写代码的人**不许**读外部实现 ⟹ 他没法判断「这一行是刻意不同还是没做对」；
- 读实现的人**没人复核** ⟹ 他漏掉一个常量，下游谁也看不见。

隔离省掉的是交叉污染，丢掉的正是互相验证。所以每一条被丢掉的验证，都要换成一条机械判据：

1. **规格不透迹**（读实现 → 规格 这条边）：规格里不许出现外部实现的着色器扩展名
   （`.hlsl` / `.hlsli`；本仓用 `.slang`）、API 族名（`GetDefault*Params` 这类）、
   或 `file:line` 指针。规格头部自称"不含外部专名"，这条让那句话不只是个声明。
2. **§ 引用落地**（规格 → 注释 这条边）：把规格当真相源的代码里，`规格 §N` 必须能在
   规格里找到那一节。挡的是「引用了不存在的节」——悬空指针的 § 版本。改章节号时
   不会有人替你回头看 66 个单元。
3. **常量双向覆盖**（规格 ↔ 代码 这条边，两个方向各挡一种事故）：
   - 着色器里每个具名 `static const` 的**值**必须在规格里出现过 ⟹ 挡「转述漏了一个常量」；
   - 规格 §5 表里的每个数值必须能在实现里找到**同值** ⟹ 挡「规格里造了一个值」。

    两个方向都按**值**对、不按名字：规格用的是参数名（`numSamples`（spatial）），代码用的是
    `kNormalThreshold` 这类标识符，两套命名本来就不该互相绑架。

**做不到的**：运算顺序、控制流、浮点结合的等价性——这三条只能靠 SPIR-V 逐位比对
（计划 §2 第 2 条），本脚本不假装能查。另一个已知盲区：**值恰好与别处重合的漏项**
（漏掉的常量如果等于 8、0.5 这种到处都有的数）本脚本抓不到；这是「按值对」交换来的
假阴性，比按名字对换来的 50 条噪声划算。

## 为什么单独一个脚本

与 `cleanroom_gate.py` 同理：纯文本对账不该挂在「编译产物就绪」这个前置上。

## 扫描面

判据 1 = `docs/restir_spec.md` 单文件；判据 2 = `kdx/` `configs/` `tests/` 下的
`.slang` / `.cppm` / `.cpp` / `.lua`；判据 3 的实现侧 = `kdx/shaders/(restir|rtgi_di)*`、
`configs/runtime.lua`、`kdx/base/config/runtime_config*.cppm`。`third_party/` 全部跳过。

    用法：python3 tools/checks/restir_spec_checks.py [-v]
    退出码：0 = 三条全过；1 = 有命中或扫描面建立失败（**失败不静默放行**）
"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
SPEC = "docs/restir_spec.md"

# ── 判据 1：规格正文不许携带的来源痕迹（每条给一句"挡什么"） ────────────────
SPEC_LEAKS = (
    # 外部实现的着色器扩展名。本仓只有 .slang，出现 .hlsl 必是转述带回来的。
    (re.compile(r"\.(?:hlsl|hlsli)\b"), "外部实现的着色器扩展名（本仓用 .slang）"),
    # 外部实现的默认参数函数族。
    (re.compile(r"\bGetDefault\*?[A-Za-z]*Params\b"), "外部实现的默认参数函数族名"),
    # 指向一个不在本仓的文件的具体行号。
    (re.compile(r"(?<![\w/])(?:[\w.-]+/)*[\w.-]+\.(?:cpp|hpp|h|hlsl|hlsli|cs):\d+"),
     "指向仓库外文件的 file:line 指针"),
)

# ── 判据 2：把规格当真相源的代码 ────────────────────────────────────
# 别名 `规格` 只对**文件名带 restir / rtgi_di 的单元**生效：整个仓库里「规格」是个通用词
# （`rtgi_realtime.cppm` 用它指自己的计划文档、`scene.slang` 指布局规范），按词全局匹配会把
# 十几条别的文档的 § 抓成悬空。范围外的单元只认显式路径 `restir_spec.md`。
SPEC_ALIAS = re.compile(r"规格|restir_spec\.md")
ALIAS_SCOPE = re.compile(r"^kdx/.*(?:restir|rtgi_di)")
SECTION_REF = re.compile(r"§\s*(\d+(?:\.\d+)*)")
DEP_SCAN_DIRS = ("kdx/", "configs/", "tests/")
DEP_SCAN_EXT = (".slang", ".cppm", ".cpp", ".lua")

# ── 判据 3：实现侧文件面与常量/数值提取 ────────────────────────────────
IMPL_SHADER = re.compile(r"^kdx/shaders/(?:restir|rtgi_di)[^/]*\.slang$")
IMPL_EXTRA = re.compile(r"^(?:configs/runtime\.lua|kdx/base/config/runtime_config[^/]*\.cppm)$")
STATIC_CONST = re.compile(
    r"static\s+const\s+[\w<>:]+\s+(k\w+)\s*=\s*"
    r"(0[xX][0-9a-fA-F]+|\d+(?:\.\d+)?(?:[eE]-?\d+)?)[uUfF]?\s*;")
NUMBER = re.compile(r"(?<![\w.])(0[xX][0-9a-fA-F]+|\d+(?:\.\d+)?(?:[eE]-?\d+)?)[uUfF]?")


def tracked_files() -> list[str]:
    try:
        out = subprocess.run(
            ["git", "-C", str(ROOT), "ls-files", "-z"],
            check=True, capture_output=True).stdout
    except (OSError, subprocess.CalledProcessError) as exc:
        print(f"error: 建立扫描面失败（git 不可用或不在仓库内）：{exc}", file=sys.stderr)
        raise SystemExit(1) from exc
    return sorted(n for n in out.decode("utf-8", "replace").split("\0") if n)


def read(rel: str) -> str | None:
    path = ROOT / rel
    if not path.is_file():
        return None
    try:
        return path.read_text(encoding="utf-8")
    except (UnicodeDecodeError, OSError):
        return None


def line_of(text: str, idx: int) -> int:
    return text.count("\n", 0, idx) + 1


def numbers_in(text: str) -> set[float]:
    """把文本里的数值字面量收成一个集合（十六进制按整数值算，`0.2f` 与 `0.2` 同值）。"""
    out: set[float] = set()
    for m in NUMBER.finditer(text):
        try:
            out.add(literal_value(m.group(1)))
        except ValueError:
            pass
    return out


def literal_value(lit: str) -> float:
    """`0x3fffu` / `0.2f` / `1e-4` → 可比对的 float。"""
    return float(int(lit, 16)) if lit[:2].lower() == "0x" else float(lit)


def spec_section_heads(spec: str) -> set[str]:
    return set(re.findall(r"^#{2,4}\s+(\d+(?:\.\d+)*)", spec, flags=re.M))


def spec_default_values(spec: str) -> list[tuple[str, str, float]]:
    """§5 两张默认值表的「值」列 → [(参数名, 原始字面量, 值)]。"""
    body = spec.split("## 5. 默认参数表", 1)[1].split("## 6.", 1)[0]
    out: list[tuple[str, str, float]] = []
    for line in body.splitlines():
        if not line.startswith("|") or re.match(r"\|\s*-", line):
            continue
        cells = [c.strip() for c in line.strip("|").split("|")]
        if len(cells) < 3:
            continue
        for m in NUMBER.finditer(cells[1]):
            lit = m.group(1)
            try:
                out.append((cells[0], lit, literal_value(lit)))
            except ValueError:
                pass
    return out


def main() -> int:
    verbose = "-v" in sys.argv[1:]
    files = tracked_files()
    spec = read(SPEC)
    if spec is None:
        print(f"error: 读不到 {SPEC}——规格是这条产线的交付物，缺了下面三条判据全是空跑",
              file=sys.stderr)
        return 1

    hits: list[str] = []

    # ── 判据 1 ────────────────────────────────────────────────
    for pattern, why in SPEC_LEAKS:
        for m in pattern.finditer(spec):
            hits.append(f"{SPEC}:{line_of(spec, m.start())}: 携带来源痕迹「{m.group(0)}」"
                        f"（{why}）")

    # ── 判据 2 ────────────────────────────────────────────────
    heads = spec_section_heads(spec)
    refs_checked = 0
    for rel in files:
        if not (rel.startswith(DEP_SCAN_DIRS) and rel.endswith(DEP_SCAN_EXT)):
            continue
        text = read(rel)
        if text is None or "§" not in text:
            continue
        lines = text.splitlines()
        alias_scope = bool(ALIAS_SCOPE.match(rel))
        for i, line in enumerate(lines):
            if "§" not in line:
                continue
            # 别名按行生效，且只在 alias_scope 里生效（理由见上面 ALIAS_SCOPE 的注释）。
            names_spec = ("restir_spec.md" in line
                          or (alias_scope and SPEC_ALIAS.search(line) is not None))
            # 折行的句子：上一行点名了规格、这一行接着写 §。
            continues = bool(i) and "restir_spec.md" in lines[i - 1]
            if not (names_spec or continues):
                continue
            for m in SECTION_REF.finditer(line):
                refs_checked += 1
                if m.group(1) not in heads:
                    hits.append(f"{rel}:{i + 1}: 引用了 {SPEC} 不存在的节 §{m.group(1)}")

    # ── 判据 3a：着色器具名常量必须在规格里露名 ────────────────
    impl_texts: dict[str, str] = {}
    for rel in files:
        if IMPL_SHADER.match(rel) or IMPL_EXTRA.match(rel):
            text = read(rel)
            if text is not None:
                impl_texts[rel] = text
    if not impl_texts:
        print("error: 实现侧一个文件都没扫到（路径模式漂了？）——零命中的绿是假的",
              file=sys.stderr)
        return 1

    consts_checked = 0
    spec_values = numbers_in(spec)
    for rel, text in impl_texts.items():
        if not IMPL_SHADER.match(rel):
            continue
        for m in STATIC_CONST.finditer(text):
            consts_checked += 1
            if literal_value(m.group(2)) not in spec_values:
                hits.append(f"{rel}:{line_of(text, m.start())}: 常量 `{m.group(1)} = "
                            f"{m.group(2)}` 的值规格里没有（转述漏项，或它是本仓自造而规格没写）")

    # ── 判据 3b：规格 §5 的数值必须能在实现里找到同值 ──────────
    impl_values: set[float] = set()
    for text in impl_texts.values():
        impl_values |= numbers_in(text)
    defaults = spec_default_values(spec)
    if len(defaults) < 20:
        print(f"error: 从规格 §5 只抽到 {len(defaults)} 个数值（表格格式变了？）——"
              f"判据会静默变成恒真", file=sys.stderr)
        return 1
    for name, lit, value in defaults:
        if value not in impl_values:
            hits.append(f"{SPEC} §5: `{name}` 的值 {lit} 在实现里找不到同值"
                        f"（规格造了一个数，或实现侧没落地）")

    if verbose or hits:
        print(f"[restir-spec] 判据 1：{len(SPEC_LEAKS)} 条痕迹模式；判据 2：核对 {refs_checked} "
              f"处 § 引用；判据 3：{consts_checked} 个具名常量 / {len(defaults)} 个 §5 数值")
    if hits:
        for h in hits:
            print(f"  ERROR {h}")
        print(f"[restir-spec] 🔴 {len(hits)} 处。三条判据各自挡什么、为什么做不到的由 SPIR-V "
              f"比对兜底 → git:docs/restir_cleanroom_plan.md §2 第 2 / 5 条")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
