"""Markdown 表格列数护栏（债-174）：同一张表的每一行必须与表头同列数。

## 为什么需要它

本项目的判据大量以表格形态存在（台账、实测数据、plan 的读数表），而**列数错 = 某一列的
读数被并进邻列**：渲染出来是错的，但读源码的人看不出。债-174 立的时候同一会话内手写文档
弄坏过 3 次，全靠人工数竖线才发现；全量扫 docs/ 时既有损伤远大于自己那三次。

## 判据口径（三条，缺一条都会漏或误报）

① **转义竖线不计入列分隔**：`\\|` 是一个单元内的字面竖线。第一版校验器没排除它，把债-85
   那行「转义后的相机模长记号」误报成坏行——**护栏的判据本身也会错**。
② **只认「表头 + 分隔行」开头的表**：表头行的下一行必须是分隔行（每个单元格形如
   `:?-+:?`）。孤立的竖线行（散文里的 `a | b`）不判。
③ **分隔行本身也参与列数比对**：`docs/相对坐标地基_plan.md` 那处坏在**表头单元格**（一个
   绝对值记号把表头撑开），只比数据行会漏——而它一处坏连带五行读数全错。

补充两条同属本条实测到的静默损坏：

- **代码跨度里的裸竖线**：markdown 先按竖线切列、再解析行内元素，所以 `` `a | b` `` 里的
  竖线**仍然**是列分隔（反斜杠转义在代码跨度里不生效，且不同渲染器行为不一致）。修法不是
  转义，是别让竖线进表格（把「`&` 换成竖线符号」改写成「把按位与换成按位或」）。
- **裸换行拆行**：一行被拆成多行时，每一半的列数都不对，按行报出来（症状 = 行尾停在
  「出厂 =」这种半截句）。

围栏代码块（```` ``` ```` / `~~~`）里的内容不判：那不是表格，是代码。

## 存量与棘轮

既有损伤按文件计数登记在 `config.MD_TABLE_BASELINE_FILE`（机制先例 =
`jargon_baseline.json` / `doc_pointer_baseline.json`）：**只准降不准升**，新增一条即 ERROR。
收账（确认清掉之后）用 `config.MD_TABLE_UPDATE_CMD`。
"""

import json
import re
from pathlib import Path

from config import (MD_TABLE_BASELINE_COMMENT, MD_TABLE_BASELINE_FILE,
                    MD_TABLE_EXAMPLE_FILES, MD_TABLE_UPDATE_CMD, ROOT)
from fs import doc_pointer_files, read_text
from models import Warning

# 围栏代码块的开闭标记（``` 或 ~~~，可带语言名；缩进最多 3 格）。
_FENCE_RX = re.compile(r"^ {0,3}(`{3,}|~{3,})")
# 分隔行单元格：可选对齐冒号 + 至少一个连字符（GFM delimiter row）。
_SEP_CELL_RX = re.compile(r"^:?-+:?$")

# 最近一次扫描的覆盖面读数与逐文件计数（收账命令的输入；取向同 doc_pointer）：
# 一条「什么都没抓到」的规则与一条「扫错了目录」的规则，输出必须不同。
SCAN_MD_TABLE: dict[str, int] = {}
LAST_TABLE_COUNTS: dict[str, int] = {}


def _split_cells(line: str) -> list[str]:
    """按**未转义**竖线切列；首尾管道带来的空单元不算列（`| a | b |` = 2 列，不是 4）。

    转义口径 = 口径 ①：`\\|` 原样留在单元格里，不切。空单元格（`| a || b |`）**算**一列
    ——它是作者写了三列的证据，不能被当成排版噪声吞掉。
    """
    cells: list[str] = []
    cur: list[str] = []
    i = 0
    while i < len(line):
        ch = line[i]
        if ch == "\\" and i + 1 < len(line) and line[i + 1] == "|":
            cur.append("\\|")
            i += 2
            continue
        if ch == "|":
            cells.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
        i += 1
    cells.append("".join(cur))
    if cells and not cells[0].strip():
        cells.pop(0)
    if cells and not cells[-1].strip():
        cells.pop()
    return cells


def _is_separator(line: str) -> bool:
    """口径 ②：分隔行 = 每个单元格都是 `:?-+:?`，且**必须含竖线**。

    含竖线这条是刻意的：`---` 单独一行是 setext 标题下划线，不是单列表格的分隔行。
    """
    if "|" not in line:
        return False
    cells = _split_cells(line.strip())
    return bool(cells) and all(_SEP_CELL_RX.match(c.strip()) for c in cells)


def scan_md_tables(text: str) -> tuple[int, list[tuple[int, str]]]:
    """一份 markdown 文本 → (识别到的表数, [(1-based 行号, 坏行原因)])。

    坏行 = 与表头列数不同的分隔行或数据行（口径 ③ 把分隔行也算进来）。一行被裸换行拆成
    两半时两半各自报（每半都凑不满表头列数）。
    """
    lines = text.splitlines()
    tables = 0
    bad: list[tuple[int, str]] = []
    fence: str | None = None  # 未闭合围栏的开场标记串（如 '```'）；闭合须同字符且不短于它
    i = 0
    while i < len(lines):
        line = lines[i]
        m = _FENCE_RX.match(line)
        if m:
            mark = m.group(1)
            if fence is None:
                fence = mark
            elif mark[0] == fence[0] and len(mark) >= len(fence):
                fence = None
        if fence is not None or "|" not in line or i + 1 >= len(lines) \
                or not _is_separator(lines[i + 1]):
            i += 1
            continue
        tables += 1
        want = len(_split_cells(line.strip()))
        sep = len(_split_cells(lines[i + 1].strip()))
        if sep != want:
            bad.append((i + 2, f"分隔行 {sep} 列 ≠ 表头 {want} 列"))
        j = i + 2
        while j < len(lines) and lines[j].strip() and "|" in lines[j] \
                and not _FENCE_RX.match(lines[j]):
            got = len(_split_cells(lines[j].strip()))
            if got != want:
                bad.append((j + 1,
                            f"{got} 列 ≠ 表头 {want} 列：{lines[j].strip()[:70]}"))
            j += 1
        i = j
    return tables, bad


# 规则自检锚点：(名字, 文本, 期望坏行行号)。阳性锚点必须报、阴性锚点必须不报。
# 这些样本就是口径本体（①②③ + 代码跨度裸竖线 + 裸换行拆行 + 围栏），改判据先让它们红。
_MD_TABLE_ANCHORS: tuple[tuple[str, str, tuple[int, ...]], ...] = (
    ("合规表：表头/分隔/数据行同列数",
     "| a | b |\n|---|---|\n| 1 | 2 |\n", ()),
    ("口径①：转义竖线不算列分隔",
     "| a | b |\n|---|---|\n| `x \\| y` | 2 |\n", ()),
    ("代码跨度里的裸竖线 = 坏行",
     "| a | b |\n|---|---|\n| `x | y` | 2 |\n", (3,)),
    ("口径③：分隔行列数 ≠ 表头 = 坏行",
     "| a | b |\n|---|\n| 1 | 2 |\n", (2,)),
    ("口径②：没有分隔行 = 不是表",
     "| a | b |\n| 1 | 2 |\n", ()),
    ("围栏代码块里的竖线行不判",
     "```\n| a | b |\n|---|---|\n| 1 | 2 | 3 |\n```\n", ()),
    ("裸换行拆行：两半各缺列，两半都报",
     "| a | b | c | d |\n|---|---|---|---|\n| 1 | 2 |\n3 | 4 |\n", (3, 4)),
)


def load_md_table_baseline() -> tuple[dict[str, int], str | None]:
    """读列数棘轮基线 → ({rel: 允许条数}, 不可用原因)。

    缺失 / 坏 JSON / 格式不符一律返回原因串而不是当「零坏行」用（同
    `load_doc_pointer_baseline`）：把「没数」读成「干净」就是假绿。
    """
    path = Path(ROOT) / MD_TABLE_BASELINE_FILE
    if not path.is_file():
        return {}, f"基线文件不存在：{MD_TABLE_BASELINE_FILE}"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return {}, f"基线文件读不出来：{MD_TABLE_BASELINE_FILE}（{type(e).__name__}: {e}）"
    if not isinstance(data, dict) or not isinstance(data.get("files"), dict):
        return {}, f"基线顶层或缺 `files` 对象（格式不符）：{MD_TABLE_BASELINE_FILE}"
    files = data["files"]
    bad = sorted(str(k) for k, v in files.items()
                 if isinstance(v, bool) or not isinstance(v, int))
    if bad:
        return {}, f"基线 `files` 有非整数条数：{MD_TABLE_BASELINE_FILE} 的 {bad[:3]}"
    return {str(k): int(v) for k, v in files.items()}, None


def write_md_table_baseline(counts: dict[str, int]) -> str:
    """按当前条数重写棘轮基线（收账）；返回写入路径。"""
    files = {k: int(v) for k, v in sorted(counts.items()) if v > 0}
    path = Path(ROOT) / MD_TABLE_BASELINE_FILE
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(
        {"_comment": MD_TABLE_BASELINE_COMMENT,
         "total": sum(files.values()), "files": files},
        ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return MD_TABLE_BASELINE_FILE


def md_table_readout() -> str:
    """最近一次扫描的覆盖面读数；空串 = 扫描面没跑起来（收账命令据此拒绝落笔）。"""
    if not SCAN_MD_TABLE:
        return ""
    return " / ".join(f"{k} {v}" for k, v in SCAN_MD_TABLE.items())


def md_table_counts() -> dict[str, int]:
    """最近一次扫描的逐文件坏行数（收账命令的输入；未跑过 = 空表）。"""
    return dict(LAST_TABLE_COUNTS)


def md_table_checks() -> list[Warning]:
    """债-174 护栏本体：锚点自检 → 全量扫描 → 与棘轮基线比对。

    失效必须出声（error 级）：扫描面为空 / 一张表都没识别到 / 基线不可用 ⟹ 本次未做任何对账，
    绝不把「零警告」读成「表格都对齐」。
    """
    out: list[Warning] = []
    # 先自检规则本体：阳性样本必须报、阴性样本必须不报。
    for name, text, want in _MD_TABLE_ANCHORS:
        _tables, bad = scan_md_tables(text)
        got = tuple(line for line, _why in bad)
        if got != want:
            out.append(Warning("tools/checks/md_table_checks.py", 0,
                f"表格列数规则自检失败：「{name}」期望坏行 {want}，实得 {got}",
                "error"))
    files = [f for f in doc_pointer_files()
             if f.endswith(".md") and f not in MD_TABLE_EXAMPLE_FILES]
    SCAN_MD_TABLE.clear()
    if not files:
        return out + [Warning("tools/checks/config.py", 0,
            "表格列数检查**未执行**：扫描面为空（doc_pointer_files 里没有 .md）"
            "——「零警告」不是「表格都对齐」", "error")]
    counts: dict[str, int] = {}
    hits: dict[str, list[tuple[int, str]]] = {}
    tables = 0
    for rel in files:
        src = read_text(Path(ROOT) / rel)
        if src is None:
            continue
        n, bad = scan_md_tables(src)
        tables += n
        if bad:
            counts[rel] = len(bad)
            hits[rel] = bad
    LAST_TABLE_COUNTS.clear()
    LAST_TABLE_COUNTS.update(counts)
    total = sum(counts.values())
    SCAN_MD_TABLE.update({"文件": len(files), "表": tables, "坏行": total})
    if tables == 0:
        return out + [Warning("tools/checks/config.py", 0,
            "表格列数检查**未执行**：扫了 "
            f"{len(files)} 个 .md 却一张表都没识别到（表头+分隔行的判据坏了？）"
            "——「零警告」不是「表格都对齐」", "error")]
    baseline, bad_base = load_md_table_baseline()
    if bad_base:
        return out + [Warning(MD_TABLE_BASELINE_FILE, 0,
            f"表格列数棘轮**本次未做任何对账**：{bad_base}（当前命中 {total} 条未比对）"
            "——先修基线文件，别把「没数」读成「零坏行」", "error")]
    SCAN_MD_TABLE["基线"] = sum(baseline.values())
    for rel in sorted(set(counts) | set(baseline)):
        cur, base = counts.get(rel, 0), baseline.get(rel, 0)
        if rel not in counts:
            if base > 0:
                out.append(Warning(rel, 0,
                    f"表格列数基线仍记 {base} 条但该文件已不在扫描面上（或已清零）"
                    f"——用 `{MD_TABLE_UPDATE_CMD}` 收账"))
            continue
        if cur > base:  # 未登记按 base=0 处理，同样进这一支
            for line, why in hits[rel]:
                out.append(Warning(rel, line,
                    f"表格列数不一致（债-174）：{why}。处置 = 修表（别让竖线进表格："
                    "改散文或删掉那半截），不是来基线登记额度", "error"))
            if rel not in baseline:
                out.append(Warning(rel, 0,
                    f"表格列数基线未登记：当前 {cur} 条（新文件要显式登记进 "
                    f"{MD_TABLE_BASELINE_FILE}——但**先确认**这些表本该修好，"
                    "新增一条的处置是修表）", "error"))
            else:
                out.append(Warning(rel, 0,
                    f"表格列数基线上升 {cur} > {base}——处置是修表，"
                    f"**不是**改基线（基线只准降；确实清了才用 `{MD_TABLE_UPDATE_CMD}`）",
                    "error"))
        elif cur < base:
            out.append(Warning(rel, 0,
                f"表格列数可下调 {cur} < {base}——用 `{MD_TABLE_UPDATE_CMD}` 收账"
                "（悄悄漂移等于没有基线）"))
    return out
